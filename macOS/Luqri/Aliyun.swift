import CoreGraphics
import CryptoKit
import Foundation

enum Aliyun {
    private struct Operation: Equatable {
        let host: String
        let action: String
        let version: String

        static let translation = Self(host: "mt.aliyuncs.com", action: "TranslateGeneral", version: "2018-10-12")
        static let translateImage = Self(host: "mt.aliyuncs.com", action: "TranslateImage", version: "2018-10-12")
        static let report = Self(host: "mt.aliyuncs.com", action: "GetTranslateReport", version: "2018-10-12")
        static let ocr = Self(host: "ocr-api.cn-hangzhou.aliyuncs.com", action: "RecognizeAllText", version: "2021-07-07")
        static let audit = Self(host: "actiontrail.cn-hangzhou.aliyuncs.com", action: "LookupEvents", version: "2020-07-06")
    }

    private struct Envelope<Value: Decodable>: Decodable {
        enum CodingKeys: String, CodingKey { case data = "Data" }
        let code: String?
        let data: Value?

        init(from decoder: Decoder) throws {
            let status = try Status(from: decoder)
            code = status.code
            if let code, !code.isEmpty, code != "200", code != "Success" { throw rejection(status, code: code) }
            let values = try decoder.container(keyedBy: CodingKeys.self)
            if let encoded = try? values.decode(String.self, forKey: .data) {
                data = try JSONDecoder().decode(Value.self, from: Data(encoded.utf8))
            } else {
                data = try values.decodeIfPresent(Value.self, forKey: .data)
            }
        }
    }

    private struct Translation: Decodable, Sendable { let Translated: String }
    private struct ImageTranslationData: Decodable, Sendable { let FinalImageUrl: String? }

    private struct Report: Decodable {
        struct Row: Decodable {
            enum CodingKeys: String, CodingKey { case total }
            let total: Decimal

            init(from decoder: Decoder) throws {
                let values = try decoder.container(keyedBy: CodingKeys.self)
                if let number = try? values.decode(Decimal.self, forKey: .total) {
                    total = number
                } else {
                    let text = try values.decode(String.self, forKey: .total)
                    guard let number = Decimal(string: text, locale: Locale(identifier: "en_US_POSIX")) else {
                        throw CloudFailure("阿里云返回的翻译报表无法计算用量。")
                    }
                    total = number
                }
                guard total >= 0 else { throw CloudFailure("阿里云返回的翻译报表无法计算用量。") }
            }
        }

        let result: [Row]
    }

    private struct OCRResult: Decodable, Sendable {
        struct SubImage: Decodable, Sendable {
            struct Blocks: Decodable, Sendable {
                struct Block: Decodable, Sendable {
                    struct Point: Decodable, Sendable { let X: Double; let Y: Double }
                    let BlockContent: String?
                    let BlockPoints: [Point]?

                    func line(imageHeight: Int) -> OCRLine? {
                        let text = BlockContent?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                        guard !text.isEmpty else { return nil }
                        guard let points = BlockPoints, points.count == 4 else {
                            return OCRLine(text: text, bounds: .zero)
                        }
                        let x = points.map(\.X), y = points.map(\.Y)
                        let left = x.min()!, bottom = y.max()!
                        return OCRLine(text: text, bounds: CGRect(
                            x: left, y: Double(imageHeight) - bottom,
                            width: x.max()! - left, height: bottom - y.min()!
                        ))
                    }

                    func imageLine(transform: CloudOCRImage.CanvasTransform) -> ImageOCRLine? {
                        let text = BlockContent?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                        guard !text.isEmpty, let points = BlockPoints, points.count == 4 else { return nil }
                        let xs = points.map(\.X), ys = points.map(\.Y)
                        guard let left = xs.min(), let right = xs.max(),
                              let top = ys.min(), let bottom = ys.max(),
                              right > left, bottom > top else { return nil }
                        let mapped = transform.mapBackTopDown(CGRect(
                            x: left, y: top, width: right - left, height: bottom - top
                        ))
                        guard !mapped.isEmpty else { return nil }
                        return ImageOCRLine(text: text, bounds: mapped)
                    }
                }

                let BlockDetails: [Block]?
            }

            let BlockInfo: Blocks?
        }

        let Content: String?
        let SubImages: [SubImage]?
    }

    private struct AuditPage: Decodable {
        struct Event: Decodable {
            let eventName: String?
            let errorCode: String?
            let requestId: String?
            let eventId: String?
        }

        let Events: [Event]
        let NextToken: String?
    }

    static let translationQuota = MonthlyQuota(.aliyunTranslation, query: queryTranslationUsage)
    static let ocrQuota = MonthlyQuota(.aliyunOCR, query: queryOCRUsage)
    static let imageQuota = MonthlyQuota(.aliyunImageTranslation, query: queryImageTranslationUsage)
    private static let algorithm = "ACS3-HMAC-SHA256"
    private static let reportTimeStyle = Date.VerbatimFormatStyle(
        format: "\(year: .padded(4))-\(month: .twoDigits)-\(day: .twoDigits) \(hour: .twoDigits(clock: .twentyFourHour, hourCycle: .zeroBased)):\(minute: .twoDigits):\(second: .twoDigits)",
        locale: Locale(identifier: "en_US_POSIX"),
        timeZone: CloudBilling.zone,
        calendar: Calendar(identifier: .gregorian)
    )

    static func translate(_ job: TranslationJob) async throws -> String {
        let credentials = try CloudAccount.aliyun.load()
        let source = job.source.map(languageCode) ?? "auto"
        let target = languageCode(job.target)
        if (source == "zh-tw" && target != "zh" && target != "zh-tw")
            || (target == "zh-tw" && source != "zh" && source != "zh-tw") {
            let simplified = try await translate(job.text, from: source, to: "zh", credentials: credentials)
            return try await translate(simplified, from: "zh", to: target, credentials: credentials)
        }
        return try await translate(job.text, from: source, to: target, credentials: credentials)
    }

    private static func languageCode(_ language: Language) -> String {
        language == .traditionalChinese ? "zh-tw" : language.cloudCode
    }

    private static func translate(_ text: String, from source: String, to target: String,
                                  credentials: CloudCredentials) async throws -> String {
        guard source != target else { return text }
        var result = ""
        for chunk in CloudText.chunks(of: text, limit: 4_999) {
            try Task.checkCancellation()
            guard let range = CloudText.trimmedRange(in: chunk) else {
                result += chunk
                continue
            }
            let content = String(chunk[range])
            let body = Data(parameters([
                "FormatType": "text", "Scene": "general", "SourceLanguage": source,
                "TargetLanguage": target, "SourceText": content
            ]).utf8)
            let translation = try await translationQuota.send(credentials, amount: content.utf16.count) {
                let data = try await send(.translation, body: body, contentType: "application/x-www-form-urlencoded",
                                          credentials: credentials)
                let value: Translation = try decode(data, requiresCode: true)
                guard !value.Translated.isEmpty else { throw CloudFailure("阿里云未返回译文。") }
                return value.Translated
            }
            result += chunk[..<range.lowerBound]
            result += translation
            result += chunk[range.upperBound...]
        }
        return result
    }

    static func recognize(_ image: consuming CGImage) async throws -> String {
        let credentials = try CloudAccount.aliyun.load()
        let (body, height, _) = try encodeImage(consume image)
        let result: OCRResult = try await ocrQuota.send(credentials, amount: 1) {
            let data = try await send(.ocr, query: [
                "Type": "MultiLang", "MultiLanConfig": #"{"Languages":"chn,eng,ja,kor,lading,rus,tai,mys,idn,viet,ukr"}"#,
                "OutputCoordinate": "points", "OutputOricoord": "true"
            ], body: body, contentType: "application/octet-stream", credentials: credentials)
            return try decode(data)
        }
        try Task.checkCancellation()
        let lines = (result.SubImages ?? []).lazy
            .flatMap { $0.BlockInfo?.BlockDetails ?? [] }
            .compactMap { $0.line(imageHeight: height) }
        let paragraphs = OCRLine.paragraphs(from: lines)
        let text = paragraphs.isEmpty ? (result.Content ?? "").trimmingCharacters(in: .whitespacesAndNewlines) : paragraphs
        guard !text.isEmpty else { throw OCRFailure.noText }
        return text
    }

    static func recognizeLines(_ image: consuming CGImage) async throws -> [ImageOCRLine] {
        let credentials = try CloudAccount.aliyun.load()
        let (body, _, transform) = try encodeImage(consume image)
        let result: OCRResult = try await ocrQuota.send(credentials, amount: 1) {
            let data = try await send(.ocr, query: [
                "Type": "MultiLang", "MultiLanConfig": #"{"Languages":"chn,eng,ja,kor,lading,rus,tai,mys,idn,viet,ukr"}"#,
                "OutputCoordinate": "points", "OutputOricoord": "true"
            ], body: body, contentType: "application/octet-stream", credentials: credentials)
            return try decode(data)
        }
        try Task.checkCancellation()
        let lines = (result.SubImages ?? [])
            .flatMap { $0.BlockInfo?.BlockDetails ?? [] }
            .compactMap { $0.imageLine(transform: transform) }
        guard !lines.isEmpty else { throw OCRFailure.noText }
        return lines
    }

    static func translateImage(jpegData: Data, source: Language?, target: Language) async throws -> Data {
        guard !jpegData.isEmpty else { throw CloudFailure("无效的截图数据。") }
        try Task.checkCancellation()
        let credentials = try CloudAccount.aliyun.load()
        let sourceCode = source.map(languageCode) ?? "auto"
        let targetCode = languageCode(target)
        let body = Data(parameters([
            "Field": "general",
            "SourceLanguage": sourceCode,
            "TargetLanguage": targetCode,
            "ImageBase64": jpegData.base64EncodedString()
        ]).utf8)

        let finalURLString: String = try await imageQuota.send(credentials, amount: 1) {
            let data = try await send(.translateImage, body: body, contentType: "application/x-www-form-urlencoded",
                                      credentials: credentials, timeout: 45)
            let value: ImageTranslationData = try decode(data, requiresCode: true)
            let url = (value.FinalImageUrl ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
            guard !url.isEmpty else { throw CloudFailure("阿里云未返回翻译后的图片链接。") }
            return url
        }

        guard let finalURL = URL(string: finalURLString) else {
            throw CloudFailure("阿里云返回的图片链接格式无效。")
        }
        let (downloaded, status) = try await CloudHTTP.download(finalURL, maxBytes: 16 * 1024 * 1024, timeout: 45)
        guard (200..<300).contains(status), !downloaded.isEmpty else {
            throw CloudFailure("无法下载阿里云翻译后的图片（HTTP \(status)）。")
        }
        return downloaded
    }

    static func checkCapabilities() async throws -> ProviderCapabilities {
        let credentials = try CloudAccount.aliyun.load()
        var caps = ProviderCapabilities(hasChecked: true, checkedAt: .now)

        @Sendable
        func probe(_ work: @Sendable () async throws -> Void) async throws -> (item: CapabilityCheckItem, authFailed: Bool) {
            var item = CapabilityCheckItem()
            do {
                try await work()
                item.service = .enabled
                return (item, false)
            } catch is CancellationError {
                throw CancellationError()
            } catch {
                if CloudCapabilityClassifier.isNetworkError(error) {
                    item.service = .unknown
                    item.detail = error.localizedDescription
                    return (item, false)
                }
                let msg = error.localizedDescription
                if CloudCapabilityClassifier.isAuthFailure(msg) {
                    item.service = .disabled
                    item.detail = "访问密钥无效或签名不匹配"
                    return (item, true)
                } else if CloudCapabilityClassifier.isServiceDisabled(msg) {
                    item.service = .disabled
                    item.detail = msg
                } else {
                    // Parameter validation errors confirm the API is authorized & enabled.
                    item.service = .enabled
                }
                return (item, false)
            }
        }

        // 1. Probe Text Translation first to short-circuit invalid credentials before extra probes.
        let textProbe = try await probe {
            let body = Data(parameters([
                "FormatType": "text", "Scene": "general",
                "SourceLanguage": "zh", "TargetLanguage": "en", "SourceText": ""
            ]).utf8)
            let data = try await send(.translation, body: body, contentType: "application/x-www-form-urlencoded",
                                      credentials: credentials, timeout: 15)
            let _: Translation = try decode(data, requiresCode: true)
        }
        caps.textTranslate = textProbe.item

        if textProbe.authFailed {
            caps.ocr.service = .disabled
            caps.ocr.detail = "访问密钥无效或签名不匹配"
            caps.imageTranslate.service = .disabled
            caps.imageTranslate.detail = "访问密钥无效或签名不匹配"
            return caps
        }

        // 2 & 3. Probe OCR and Image Translation concurrently (0 billable calls).
        async let ocrProbe = probe {
            let data = try await send(.ocr, query: ["Type": "MultiLang"], body: Data(),
                                      contentType: "application/octet-stream", credentials: credentials, timeout: 15)
            if let status = try? JSONDecoder().decode(Status.self, from: data),
               let code = status.code, !code.isEmpty, code != "200", code != "Success" {
                throw rejection(status, code: code)
            }
        }
        async let imageProbe = probe {
            let body = Data(parameters([
                "Field": "general", "SourceLanguage": "zh", "TargetLanguage": "en", "ImageBase64": ""
            ]).utf8)
            let data = try await send(.translateImage, body: body, contentType: "application/x-www-form-urlencoded",
                                      credentials: credentials, timeout: 15)
            let _: ImageTranslationData = try decode(data, requiresCode: true)
        }
        caps.ocr = try await ocrProbe.item
        caps.imageTranslate = try await imageProbe.item

        // 4. Probe all three usage endpoints concurrently.
        @Sendable
        func queryUsage(_ query: @Sendable () async throws -> Decimal) async throws -> (state: CapabilityState, used: Decimal?, checkedAt: Date?, errorDetail: String?) {
            do {
                let now = Date.now
                let used = try await query()
                return (.enabled, used, now, nil)
            } catch is CancellationError {
                throw CancellationError()
            } catch {
                let msg = error.localizedDescription
                let state: CapabilityState = CloudCapabilityClassifier.isServiceDisabled(msg) ? .disabled : .unknown
                return (state, nil, nil, "用量查询失败：\(msg)")
            }
        }

        let now = Date.now
        async let textUsage = queryUsage { try await queryTranslationUsage(credentials, now) }
        async let ocrUsage = queryUsage { try await queryOCRUsage(credentials, now) }
        async let imageUsage = queryUsage { try await queryImageTranslationUsage(credentials, now) }

        func apply(
            _ result: (state: CapabilityState, used: Decimal?, checkedAt: Date?, errorDetail: String?),
            to item: inout CapabilityCheckItem
        ) {
            item.usage = result.state
            item.used = result.used
            item.checkedAt = result.checkedAt
            if let detail = result.errorDetail, item.detail.isEmpty { item.detail = detail }
        }

        apply(try await textUsage, to: &caps.textTranslate)
        apply(try await ocrUsage, to: &caps.ocr)
        apply(try await imageUsage, to: &caps.imageTranslate)

        return caps
    }

    private static func encodeImage(_ image: consuming CGImage) throws -> (Data, Int, CloudOCRImage.CanvasTransform) {
        try autoreleasepool {
            let (prepared, transform) = try CloudOCRImage.prepareWithTransform(image)
            for quality in CloudOCRImage.jpegQualities {
                let jpeg = try CloudOCRImage.jpeg(prepared, quality: quality)
                if jpeg.count <= 10_000_000 { return (jpeg, prepared.height, transform) }
            }
            throw CloudFailure("截图超过阿里云 OCR 的大小限制，请缩小选区。")
        }
    }

    private static func queryTranslateReport(apiName: String, credentials: CloudCredentials, now: Date) async throws -> Decimal {
        let data = try await send(.report, query: [
            "ApiName": apiName, "Group": "day",
            "BeginTime": reportTimeStyle.format(CloudBilling.monthStart(at: now)),
            "EndTime": reportTimeStyle.format(now)
        ], credentials: credentials)
        let report: Report = try decode(data, requiresCode: true)
        return report.result.reduce(0) { $0 + $1.total }
    }

    private static func queryTranslationUsage(_ credentials: CloudCredentials, _ now: Date) async throws -> Decimal {
        try await queryTranslateReport(apiName: "translate_standard", credentials: credentials, now: now)
    }

    private static func queryImageTranslationUsage(_ credentials: CloudCredentials, _ now: Date) async throws -> Decimal {
        try await queryTranslateReport(apiName: "it_general", credentials: credentials, now: now)
    }

    private static func queryOCRUsage(_ credentials: CloudCredentials, _ now: Date) async throws -> Decimal {
        let end = Date(timeIntervalSince1970: floor(now.timeIntervalSince1970))
        var begin = CloudBilling.monthStart(at: now)
        var ids = Set<String>()
        while begin < end {
            let until = min(begin.addingTimeInterval(30 * 86_400), end)
            try await addOCREvents(from: begin, to: until, credentials: credentials, ids: &ids)
            if until == end { break }
            // Overlap the boundary because the provider may exclude the end second.
            begin = until.addingTimeInterval(-1)
            try await Task.sleep(for: .seconds(1))
        }
        return Decimal(ids.count)
    }

    private static func addOCREvents(from begin: Date, to end: Date, credentials: CloudCredentials,
                                     ids: inout Set<String>) async throws {
        var query = [
            "StartTime": begin.ISO8601Format(), "EndTime": end.ISO8601Format(), "MaxResults": "50",
            "LookupAttribute.1.Key": "EventName", "LookupAttribute.1.Value": Operation.ocr.action
        ]
        var cursors = Set<String>()
        let decoder = JSONDecoder()
        while true {
            let data = try await send(.audit, query: query, credentials: credentials)
            let page = try decoder.decode(AuditPage.self, from: data)
            for event in page.Events where event.eventName == Operation.ocr.action && (event.errorCode ?? "").isEmpty {
                guard let id = event.requestId ?? event.eventId, !id.isEmpty else {
                    throw CloudFailure("阿里云 OCR 审计事件缺少请求编号。")
                }
                ids.insert(id)
            }
            guard let cursor = page.NextToken, !cursor.isEmpty else { return }
            guard cursors.insert(cursor).inserted else { throw CloudFailure("阿里云 OCR 审计返回重复分页。") }
            query["NextToken"] = cursor
            try await Task.sleep(for: .seconds(1))
        }
    }

    private static func decode<Value: Decodable>(_ body: Data, requiresCode: Bool = false) throws -> Value {
        let response = try JSONDecoder().decode(Envelope<Value>.self, from: body)
        guard (!requiresCode || response.code == "200"), let data = response.data else {
            throw CloudFailure("阿里云返回格式异常，请重试。")
        }
        return data
    }

    private struct Status: Decodable {
        enum CodingKeys: String, CodingKey { case code = "Code", message = "Message" }
        let code: String?
        let message: String?

        init(from decoder: Decoder) throws {
            let values = try decoder.container(keyedBy: CodingKeys.self)
            code = (try? values.decode(String.self, forKey: .code))
                ?? (try? values.decode(Int.self, forKey: .code)).map(String.init)
            message = try values.decodeIfPresent(String.self, forKey: .message)
        }
    }

    private static func rejection(_ status: Status, code: String) -> CloudRejected {
        let message: String
        if code.caseInsensitiveCompare("ocrServiceNotOpen") == .orderedSame {
            message = "阿里云 OCR 统一识别尚未开通。请在文字识别控制台的「服务管理与开通」中开通此服务。"
        } else if code == "10010" || code == "10013" || code.caseInsensitiveCompare("ServiceNotOpen") == .orderedSame {
            message = "阿里云对应服务尚未开通或已欠费停用，请在阿里云控制台确认开通状态。"
        } else {
            message = "阿里云返回 \(code) · \(status.message ?? "请求失败。")"
        }
        return CloudRejected(error: CloudFailure(message))
    }

    private static func send(_ operation: Operation, query: [String: String] = [:], body: Data = Data(),
                             contentType: String? = nil, credentials: CloudCredentials,
                             timeout: TimeInterval = 20) async throws -> Data {
        try Task.checkCancellation()
        var request = signedRequest(operation, query: parameters(query), body: body, contentType: contentType,
                                    credentials: credentials)
        request.timeoutInterval = timeout
        let (data, status) = try await CloudHTTP.send(request)
        guard !(200..<300).contains(status) else { return data }
        if let detail = try? JSONDecoder().decode(Status.self, from: data), let code = detail.code, !code.isEmpty {
            if operation == .audit, ["NoPermission", "Forbidden", "NotAuthorized"].contains(code) {
                throw CloudFailure("请为当前 RAM 用户授予 actiontrail:LookupEvents 只读权限。")
            }
            throw rejection(detail, code: code)
        }
        let error = CloudFailure("阿里云请求失败（HTTP \(status)）。")
        if (400..<500).contains(status) { throw CloudRejected(error: error) }
        throw error
    }

    private static func parameters(_ values: [String: String]) -> String {
        return values.map { (CloudText.urlQueryEncode($0.key), CloudText.urlQueryEncode($0.value)) }
            .sorted { $0.0 < $1.0 }
            .map { "\($0.0)=\($0.1)" }.joined(separator: "&")
    }

    private static func signedRequest(_ operation: Operation, query: String, body: Data, contentType: String?,
                                      credentials: CloudCredentials) -> URLRequest {
        let hash = CloudDigest.hex(SHA256.hash(data: body))
        var headers = [
            "host": operation.host,
            "x-acs-action": operation.action,
            "x-acs-content-sha256": hash,
            "x-acs-date": Date.now.ISO8601Format(),
            "x-acs-signature-nonce": UUID().uuidString.replacingOccurrences(of: "-", with: ""),
            "x-acs-version": operation.version
        ]
        headers["content-type"] = contentType
        let names = headers.keys.sorted()
        let canonicalHeaders = names.map { "\($0):\(headers[$0]!)\n" }.joined()
        let signedHeaders = names.joined(separator: ";")
        let canonical = ["POST", "/", query, canonicalHeaders, signedHeaders, hash].joined(separator: "\n")
        let digest = CloudDigest.hex(SHA256.hash(data: Data(canonical.utf8)))
        let key = SymmetricKey(data: Data(credentials.secretKey.utf8))
        let signature = CloudDigest.hex(HMAC<SHA256>.authenticationCode(for: Data("\(algorithm)\n\(digest)".utf8), using: key))

        let suffix = query.isEmpty ? "" : "?\(query)"
        var request = URLRequest(url: URL(string: "https://\(operation.host)/\(suffix)")!)
        request.httpMethod = "POST"
        if contentType != nil { request.httpBody = body }
        for (name, value) in headers { request.setValue(value, forHTTPHeaderField: name) }
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        request.setValue("\(algorithm) Credential=\(credentials.accessKey),SignedHeaders=\(signedHeaders),Signature=\(signature)",
                         forHTTPHeaderField: "Authorization")
        return request
    }
}
