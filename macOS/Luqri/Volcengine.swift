import CryptoKit
import Foundation

enum VolcengineError: LocalizedError {
    case response(Int)
    case service(String, String)
    case emptyResult
    case invalidBillingResult

    var errorDescription: String? {
        switch self {
        case .response(let status): "火山引擎请求失败（HTTP \(status)）。"
        case .service(let code, let message): "火山引擎返回 \(code) · \(message)"
        case .emptyResult: "火山引擎未返回译文。"
        case .invalidBillingResult: "火山引擎返回的账单明细无法计算用量。"
        }
    }
}

struct VolcengineResponseMetadata: Decodable {
    struct APIError: Decodable {
        let Code: String
        let Message: String
    }

    let Error: APIError?
}

enum Volcengine {
    static let translationQuota = MonthlyQuota(.volcengineTranslation, query: queryTranslationUsage)
    static let imageQuota = MonthlyQuota(.volcengineImageTranslation, query: queryImageTranslationUsage)

    struct Operation: Sendable {
        static let translation = Operation(
            host: "translate.volcengineapi.com", query: "Action=TranslateText&Version=2020-06-01",
            service: "translate", contentType: "application/json"
        )
        static let translateImage = Operation(
            host: "translate.volcengineapi.com", query: "Action=TranslateImage&Version=2020-07-01",
            service: "translate", contentType: "application/json"
        )
        static let multilingualOCR = Operation(
            host: "visual.volcengineapi.com", query: "Action=MultiLanguageOCR&Version=2022-08-31",
            service: "cv", contentType: "application/x-www-form-urlencoded"
        )
        static let ocrAudit = Operation(
            host: "open.volcengineapi.com", query: "Action=LookupEvents&Version=2021-09-01",
            service: "cloud_trail", contentType: "application/json"
        )
        static let billingDetails = Operation(
            host: "open.volcengineapi.com", query: "Action=ListBillDetail&Version=2022-01-01",
            service: "billing", contentType: "application/json"
        )

        let host: String
        let query: String
        let service: String
        let contentType: String
        let endpoint: URL

        private init(host: String, query: String, service: String, contentType: String) {
            self.host = host
            self.query = query
            self.service = service
            self.contentType = contentType
            endpoint = URL(string: "https://\(host)/?\(query)")!
        }
    }

    private static let region = "cn-north-1"
    private static let timestampStyle = Date.ISO8601FormatStyle(
        dateSeparator: .omitted, timeSeparator: .omitted, timeZoneSeparator: .omitted
    )

    private struct RequestBody: Encodable {
        let sourceLanguage: String?
        let targetLanguage: String
        let text: [String]

        enum CodingKeys: String, CodingKey {
            case sourceLanguage = "SourceLanguage"
            case targetLanguage = "TargetLanguage"
            case text = "TextList"
        }
    }

    private struct ResponseBody: Decodable {
        struct Translation: Decodable {
            let Translation: String
            let DetectedSourceLanguage: String?
        }

        let ResponseMetadata: VolcengineResponseMetadata?
        let TranslationList: [Translation]?
    }

    static func translate(_ job: TranslationJob) async throws -> String {
        try Task.checkCancellation()
        let credentials = try CloudAccount.volcengine.load()
        let encoder = JSONEncoder()
        var translated = ""
        var source = job.source?.cloudCode
        for chunk in CloudText.chunks(of: job.text, limit: 5_000) {
            try Task.checkCancellation()
            guard let range = CloudText.trimmedRange(in: chunk) else {
                translated += chunk
                continue
            }

            let content = String(chunk[range])
            let body = RequestBody(sourceLanguage: source, targetLanguage: job.target.cloudCode, text: [content])
            let payload = try encoder.encode(body)
            let translation = try await translationQuota.send(credentials, amount: content.utf16.count) {
                let request = signedRequest(payload: payload, credentials: credentials, date: .now)
                let (data, status) = try await CloudHTTP.send(request)
                let result = try? JSONDecoder().decode(ResponseBody.self, from: data)
                try validateResponse(status, metadata: result?.ResponseMetadata)
                guard let translation = result?.TranslationList?.first, !translation.Translation.isEmpty else {
                    throw VolcengineError.emptyResult
                }
                return translation
            }
            if source == nil { source = translation.DetectedSourceLanguage }
            translated.append(contentsOf: chunk[..<range.lowerBound])
            translated += translation.Translation
            translated.append(contentsOf: chunk[range.upperBound...])
        }
        return translated
    }

    static func validateResponse(_ status: Int, metadata: VolcengineResponseMetadata?) throws {
        if let error = metadata?.Error {
            throw CloudRejected(error: VolcengineError.service(error.Code, error.Message))
        }
        guard (200..<300).contains(status) else {
            let error = VolcengineError.response(status)
            if (400..<500).contains(status) { throw CloudRejected(error: error) }
            throw error
        }
    }

    private struct ImageRequestBody: Encodable {
        let image: String
        let sourceLanguage: String?
        let targetLanguage: String

        enum CodingKeys: String, CodingKey {
            case image = "Image"
            case sourceLanguage = "SourceLanguage"
            case targetLanguage = "TargetLanguage"
        }
    }

    private struct ImageResponseBody: Decodable {
        struct Nested: Decodable {
            let Image: String?
            let TranslateImage: String?
        }

        let ResponseMetadata: VolcengineResponseMetadata?
        let Image: String?
        let TranslateImage: String?
        let Result: Nested?

        var encodedImage: String? {
            for candidate in [Image, TranslateImage, Result?.Image, Result?.TranslateImage] {
                if let value = candidate, !value.isEmpty { return value }
            }
            return nil
        }
    }

    private struct OCRProbeResponse: Decodable {
        let code: Int?
        let status: Int?
        let message: String?
        let ResponseMetadata: VolcengineResponseMetadata?
    }

    static func translateImage(jpegData: Data, source: Language?, target: Language) async throws -> Data {
        guard !jpegData.isEmpty else { throw CloudFailure("无效的截图数据。") }
        try Task.checkCancellation()
        let credentials = try CloudAccount.volcengine.load()
        let body = ImageRequestBody(
            image: jpegData.base64EncodedString(),
            sourceLanguage: source?.cloudCode,
            targetLanguage: target.cloudCode
        )
        let payload = try JSONEncoder().encode(body)

        let base64: String = try await imageQuota.send(credentials, amount: 1) {
            let request = signedRequest(
                payload: payload, credentials: credentials, date: .now,
                operation: .translateImage, timeout: 45
            )
            let (data, status) = try await CloudHTTP.send(request)
            let result = try? JSONDecoder().decode(ImageResponseBody.self, from: data)
            try validateResponse(status, metadata: result?.ResponseMetadata)
            guard let encoded = result?.encodedImage else {
                throw CloudFailure("火山引擎未返回翻译后的图片。")
            }
            return encoded
        }

        guard let decoded = Data(base64Encoded: base64, options: .ignoreUnknownCharacters), !decoded.isEmpty else {
            throw CloudFailure("无法解码火山引擎返回的图片数据。")
        }
        return decoded
    }

    static func checkCapabilities() async throws -> ProviderCapabilities {
        let credentials = try CloudAccount.volcengine.load()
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

        // 1. Probe Text Translation first to short-circuit invalid credentials cleanly.
        let textProbe = try await probe {
            let payload = Data(#"{"TargetLanguage":"en","TextList":[]}"#.utf8)
            let request = signedRequest(payload: payload, credentials: credentials, date: .now, operation: .translation, timeout: 15)
            let (data, status) = try await CloudHTTP.send(request)
            let resp = try? JSONDecoder().decode(ResponseBody.self, from: data)
            try validateResponse(status, metadata: resp?.ResponseMetadata)
        }
        caps.textTranslate = textProbe.item

        if textProbe.authFailed {
            caps.ocr.service = .disabled
            caps.ocr.detail = "访问密钥无效或签名不匹配"
            caps.imageTranslate.service = .disabled
            caps.imageTranslate.detail = "访问密钥无效或签名不匹配"
            return caps
        }

        // 2 & 3. Probe OCR and Image Translation concurrently.
        async let ocrProbe = probe {
            let payload = Data("image_base64=".utf8)
            let request = signedRequest(payload: payload, credentials: credentials, date: .now, operation: .multilingualOCR, timeout: 15)
            let (data, status) = try await CloudHTTP.send(request)
            let resp = try? JSONDecoder().decode(OCRProbeResponse.self, from: data)
            try validateResponse(status, metadata: resp?.ResponseMetadata)
            if let resp, let code = [resp.code, resp.status].compactMap({ $0 }).first(where: { $0 != 10000 }) {
                throw VolcengineError.service(String(code), resp.message ?? "OCR 请求失败。")
            }
        }
        async let imageProbe = probe {
            let payload = Data(#"{"TargetLanguage":"en","Image":""}"#.utf8)
            let request = signedRequest(payload: payload, credentials: credentials, date: .now, operation: .translateImage, timeout: 15)
            let (data, status) = try await CloudHTTP.send(request)
            let resp = try? JSONDecoder().decode(ImageResponseBody.self, from: data)
            try validateResponse(status, metadata: resp?.ResponseMetadata)
        }
        caps.ocr = try await ocrProbe.item
        caps.imageTranslate = try await imageProbe.item

        // 4 & 5. Probe Billing (text & image translation) and CloudTrail (OCR) usage concurrently.
        enum BillingProbeResult: Sendable {
            case ok(text: Decimal, image: Decimal, checkedAt: Date)
            case failed(state: CapabilityState, message: String)
        }
        enum OCRUsageProbeResult: Sendable {
            case ok(used: Decimal, note: String?, checkedAt: Date)
            case failed(state: CapabilityState, message: String)
        }

        async let billingResult: BillingProbeResult = {
            do {
                let now = Date.now
                let (textUsed, imageUsed) = try await queryBillingUsage(credentials: credentials, now: now)
                return .ok(text: textUsed, image: imageUsed, checkedAt: now)
            } catch is CancellationError {
                throw CancellationError()
            } catch {
                let msg = error.localizedDescription
                let state: CapabilityState = CloudCapabilityClassifier.isServiceDisabled(msg) ? .disabled : .unknown
                return .failed(state: state, message: msg)
            }
        }()

        async let ocrUsageResult: OCRUsageProbeResult = {
            do {
                let now = Date.now
                let result = try await VolcengineOCR.usage.read(credentials, forceRefresh: false, persistCheckpoint: true)
                return .ok(used: result.used, note: result.note, checkedAt: now)
            } catch is CancellationError {
                throw CancellationError()
            } catch {
                let msg = error.localizedDescription
                let state: CapabilityState = CloudCapabilityClassifier.isServiceDisabled(msg) ? .disabled : .unknown
                return .failed(state: state, message: msg)
            }
        }()

        switch try await billingResult {
        case .ok(let textUsed, let imageUsed, let checkedAt):
            caps.textTranslate.usage = .enabled
            caps.textTranslate.used = textUsed
            caps.textTranslate.checkedAt = checkedAt
            caps.imageTranslate.usage = .enabled
            caps.imageTranslate.used = imageUsed
            caps.imageTranslate.checkedAt = checkedAt
        case .failed(let state, let msg):
            caps.textTranslate.usage = state
            caps.imageTranslate.usage = state
            if caps.textTranslate.detail.isEmpty { caps.textTranslate.detail = "用量查询失败：\(msg)" }
            if caps.imageTranslate.detail.isEmpty { caps.imageTranslate.detail = "用量查询失败：\(msg)" }
        }

        switch try await ocrUsageResult {
        case .ok(let used, let note, let checkedAt):
            caps.ocr.usage = .enabled
            caps.ocr.used = used
            caps.ocr.checkedAt = checkedAt
            caps.ocr.note = note
        case .failed(let state, let msg):
            caps.ocr.usage = state
            if caps.ocr.detail.isEmpty { caps.ocr.detail = "用量查询失败：\(msg)" }
        }

        return caps
    }

    static func signedRequest(
        payload: Data, credentials: CloudCredentials, date: Date,
        operation: Operation = .translation, timeout: TimeInterval = 20
    ) -> URLRequest {
        let timestamp = date.formatted(timestampStyle)
        let day = String(timestamp.prefix(8))
        let contentHash = CloudDigest.hex(SHA256.hash(data: payload))
        let scopeParts = [day, region, operation.service, "request"]
        let scope = scopeParts.joined(separator: "/")
        let headers = [
            ("content-type", operation.contentType),
            ("host", operation.host),
            ("x-content-sha256", contentHash),
            ("x-date", timestamp)
        ]
        let canonicalHeaders = headers.map { "\($0.0):\($0.1)\n" }.joined()
        let signedHeaders = headers.map(\.0).joined(separator: ";")
        let canonicalRequest = ["POST", "/", operation.query, canonicalHeaders, signedHeaders, contentHash].joined(separator: "\n")
        let requestHash = CloudDigest.hex(SHA256.hash(data: Data(canonicalRequest.utf8)))
        let stringToSign = ["HMAC-SHA256", timestamp, scope, requestHash].joined(separator: "\n")

        let signingKey = scopeParts.reduce(Data(credentials.secretKey.utf8)) {
            mac($1, key: $0)
        }
        let signature = CloudDigest.hex(mac(stringToSign, key: signingKey))
        let authorization = "HMAC-SHA256 Credential=\(credentials.accessKey)/\(scope), SignedHeaders=\(signedHeaders), Signature=\(signature)"

        var request = URLRequest(url: operation.endpoint)
        request.httpMethod = "POST"
        request.timeoutInterval = timeout
        request.httpBody = payload
        for (name, value) in headers { request.setValue(value, forHTTPHeaderField: name) }
        request.setValue(authorization, forHTTPHeaderField: "Authorization")
        return request
    }

    private static func mac(_ value: String, key: Data) -> Data {
        Data(HMAC<SHA256>.authenticationCode(for: Data(value.utf8), using: SymmetricKey(data: key)))
    }
}

extension Volcengine {
    private struct BillingRequest: Encodable {
        let BillPeriod: String
        let GroupTerm = 0
        let GroupPeriod = 1
        let IgnoreZero = 0
        let Limit: Int
        let Offset: Int
    }

    private struct BillingResponse: Decodable {
        struct Page: Decodable {
            let List: [BillingRow]?
        }

        let ResponseMetadata: VolcengineResponseMetadata?
        let Result: Page?
    }

    struct BillingRow: Decodable {
        enum CodingKeys: String, CodingKey {
            case ProductZh, Product, Element, ConfigName, Unit, Count
        }

        private static func compactLowercased(_ text: String) -> String {
            var out = ""
            out.reserveCapacity(text.utf8.count)
            for scalar in text.lowercased().unicodeScalars {
                switch scalar.value {
                case 0x20, 0x09, 0x0A, 0x0D, 0x2D, 0x5F: continue // whitespace, '-', '_'
                default: out.unicodeScalars.append(scalar)
                }
            }
            return out
        }

        private static func isImageTranslationLabel(_ text: String) -> Bool {
            guard !text.isEmpty else { return false }
            if text.contains("图片翻译") { return true }
            let compact = compactLowercased(text)
            return compact.contains("translateimage") || compact.contains("imagetranslation")
        }

        private static func isTextTranslationLabel(_ text: String) -> Bool {
            guard !text.isEmpty else { return false }
            if text.contains("文本翻译") { return true }
            let compact = compactLowercased(text)
            return compact.contains("texttranslation") || compact.contains("translatetext")
        }

        let characters: Decimal
        let imageCalls: Decimal

        init(from decoder: Decoder) throws {
            let container = try decoder.container(keyedBy: CodingKeys.self)
            let image = try Self.imageTranslationCalls(in: container)
            if image > 0 {
                imageCalls = image
                characters = 0
            } else {
                imageCalls = 0
                characters = try Self.translationCharacters(in: container)
            }
        }

        private static func imageTranslationCalls(in row: KeyedDecodingContainer<CodingKeys>) throws -> Decimal {
            func label(_ field: CodingKeys) throws -> String {
                try row.decodeIfPresent(String.self, forKey: field)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            }

            let labels = [try label(.ProductZh), try label(.Product), try label(.ConfigName), try label(.Element)]
            guard labels.contains(where: Self.isImageTranslationLabel) else {
                return 0
            }

            let unit = try label(.Unit)
            let multiplier: Decimal = switch unit {
            case "千张", "千次": 1_000
            case "万张", "万次": 10_000
            default: 1
            }

            guard row.contains(.Count), try !row.decodeNil(forKey: .Count) else { return 0 }
            let count: Decimal?
            if let value = try? label(.Count) {
                guard !value.isEmpty, value != "-" else { return 0 }
                count = Decimal(string: value, locale: Locale(identifier: "en_US_POSIX"))
            } else {
                count = try? row.decode(Decimal.self, forKey: .Count)
            }
            guard let count, count >= 0 else { return 0 }
            return count * multiplier
        }

        private static func translationCharacters(in row: KeyedDecodingContainer<CodingKeys>) throws -> Decimal {
            func label(_ field: CodingKeys) throws -> String {
                try row.decodeIfPresent(String.self, forKey: field)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            }

            let productName = try label(.ProductZh)
            let product = try label(.Product)
            let element = try label(.Element)
            let configuration = try label(.ConfigName)
            let unit = try label(.Unit)
            let multiplier: Decimal? = switch unit {
            case "字符", "字符数": 1
            case "千字符", "千字符数": 1_000
            case "万字符", "万字符数": 10_000
            case "百万字符", "百万字符数": 1_000_000
            case "" where element == "百万字符数": 1_000_000
            default: nil
            }

            let products = [productName, product]
            let labels = products + [element, configuration]
            guard (products + [configuration]).contains("机器翻译接口服务")
                    || labels.contains(where: Self.isTextTranslationLabel)
                    || (products.contains("机器翻译") && (element == "百万字符数" || multiplier != nil)) else {
                return 0
            }

            guard row.contains(.Count), try !row.decodeNil(forKey: .Count) else { return 0 }
            let count: Decimal?
            if let value = try? label(.Count) {
                guard !value.isEmpty, value != "-" else { return 0 }
                count = Decimal(string: value, locale: Locale(identifier: "en_US_POSIX"))
            } else {
                count = try? row.decode(Decimal.self, forKey: .Count)
            }
            guard let count, let multiplier else { throw VolcengineError.invalidBillingResult }
            return count * multiplier
        }
    }

    private static func queryBillingUsage(credentials: CloudCredentials, now: Date) async throws -> (text: Decimal, image: Decimal) {
        let month = CloudBilling.period(at: now)
        let pageSize = 100
        let encoder = JSONEncoder()
        let decoder = JSONDecoder()
        var offset = 0
        var usedCharacters: Decimal = 0
        var usedImages: Decimal = 0
        while true {
            try Task.checkCancellation()
            let body = BillingRequest(BillPeriod: month, Limit: pageSize, Offset: offset)
            let request = signedRequest(
                payload: try encoder.encode(body), credentials: credentials, date: .now, operation: .billingDetails
            )
            let (data, status) = try await CloudHTTP.send(request)
            let response = try? decoder.decode(BillingResponse.self, from: data)
            try validateResponse(status, metadata: response?.ResponseMetadata)
            guard let result = response?.Result else {
                throw VolcengineError.invalidBillingResult
            }
            let rows = result.List ?? []
            for row in rows {
                usedCharacters += row.characters
                usedImages += row.imageCalls
            }
            if rows.count < pageSize { return (max(0, usedCharacters), max(0, usedImages)) }
            offset += rows.count
        }
    }

    private static func queryTranslationUsage(credentials: CloudCredentials, now: Date) async throws -> Decimal {
        try await queryBillingUsage(credentials: credentials, now: now).text
    }

    private static func queryImageTranslationUsage(credentials: CloudCredentials, now: Date) async throws -> Decimal {
        try await queryBillingUsage(credentials: credentials, now: now).image
    }
}
