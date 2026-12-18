import Foundation
import os

enum CloudAccount: String, CaseIterable, Identifiable, Codable, Sendable {
    case volcengine, aliyun

    var id: Self { self }
    var title: String { self == .volcengine ? "火山引擎" : "阿里云" }
    var file: URL { CloudCredentials.directory.appendingPathComponent(rawValue + ".json") }
    var imageTranslationMeter: CloudMeter {
        self == .volcengine ? .volcengineImageTranslation : .aliyunImageTranslation
    }

    func load() throws -> CloudCredentials {
        guard let credentials = try CloudCredentials.load(from: file) else {
            throw CloudFailure("请在设置中填写\(title)访问密钥。")
        }
        return credentials
    }
}

struct CloudFailure: LocalizedError {
    let message: String
    init(_ message: String) { self.message = message }
    var errorDescription: String? { message }
}

struct CloudRejected: LocalizedError {
    let error: any LocalizedError
    var errorDescription: String? { error.errorDescription }
}

struct CloudCredentials: Codable, Equatable, Sendable {
    let accessKey: String
    let secretKey: String

    static let directory = URL.applicationSupportDirectory.appendingPathComponent("Luqri", isDirectory: true)

    static func load(from url: URL) throws -> Self? {
        do {
            let data = try Data(contentsOf: url)
            return try JSONDecoder().decode(Self.self, from: data)
        } catch CocoaError.fileReadNoSuchFile {
            return nil
        }
    }

    func save(to url: URL) throws {
        try Self.write(JSONEncoder().encode(self), to: url)
    }

    static func write(_ data: Data, to url: URL) throws {
        let manager = FileManager.default
        let directory = url.deletingLastPathComponent()
        try manager.createDirectory(at: directory, withIntermediateDirectories: true,
                                    attributes: [.posixPermissions: 0o700])
        try manager.setAttributes([.posixPermissions: 0o700], ofItemAtPath: directory.path)
        try data.write(to: url, options: .atomic)
        try manager.setAttributes([.posixPermissions: 0o600], ofItemAtPath: url.path)
    }

    static func remove(from url: URL) throws {
        do {
            try FileManager.default.removeItem(at: url)
        } catch CocoaError.fileNoSuchFile {
            return
        }
    }
}

enum CloudHTTP {
    private static let session: URLSession = {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.urlCache = nil
        configuration.requestCachePolicy = .reloadIgnoringLocalCacheData
        configuration.httpCookieStorage = nil
        configuration.httpShouldSetCookies = false
        configuration.waitsForConnectivity = false
        configuration.timeoutIntervalForRequest = 20
        configuration.timeoutIntervalForResource = 90
        return URLSession(configuration: configuration)
    }()

    static func send(_ request: URLRequest) async throws -> (Data, Int) {
        let (data, response) = try await session.data(for: request)
        return (data, (response as? HTTPURLResponse)?.statusCode ?? 0)
    }

    static func download(_ url: URL, maxBytes: Int = 16 * 1024 * 1024, timeout: TimeInterval = 45) async throws -> (Data, Int) {
        guard let scheme = url.scheme?.lowercased(), scheme == "https" || scheme == "http" else {
            throw CloudFailure("返回的图片链接无效。")
        }
        try Task.checkCancellation()
        var request = URLRequest(url: url)
        request.httpMethod = "GET"
        request.timeoutInterval = timeout
        let delegate = BoundedDownloadDelegate(maxBytes: maxBytes)
        let task = session.dataTask(with: request)
        task.delegate = delegate

        return try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                delegate.start(task: task, continuation: continuation)
            }
        } onCancel: {
            delegate.cancel()
        }
    }

    private final class BoundedDownloadDelegate: NSObject, URLSessionDataDelegate, @unchecked Sendable {
        private struct State {
            var data = Data()
            var statusCode = 0
            var exceededLimit = false
            var cancelled = false
            var task: URLSessionDataTask?
            var continuation: CheckedContinuation<(Data, Int), any Error>?
        }

        private let maxBytes: Int
        private let state = OSAllocatedUnfairLock(initialState: State())

        init(maxBytes: Int) {
            self.maxBytes = maxBytes
        }

        func start(task: URLSessionDataTask, continuation: CheckedContinuation<(Data, Int), any Error>) {
            let shouldResume = state.withLock { s -> Bool in
                if s.cancelled { return false }
                s.task = task
                s.continuation = continuation
                return true
            }
            if shouldResume {
                task.resume()
            } else {
                task.cancel()
                continuation.resume(throwing: CancellationError())
            }
        }

        func cancel() {
            let (task, continuation) = state.withLock { s -> (URLSessionDataTask?, CheckedContinuation<(Data, Int), any Error>?) in
                s.cancelled = true
                let t = s.task
                let c = s.continuation
                s.task = nil
                s.continuation = nil
                return (t, c)
            }
            task?.cancel()
            continuation?.resume(throwing: CancellationError())
        }

        func urlSession(
            _ session: URLSession,
            dataTask: URLSessionDataTask,
            didReceive response: URLResponse,
            completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
        ) {
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            let expected = response.expectedContentLength
            let exceeded = state.withLock { s -> Bool in
                s.statusCode = status
                if expected > Int64(maxBytes) {
                    s.exceededLimit = true
                    return true
                }
                if expected > 0 && expected <= Int64(maxBytes) {
                    s.data.reserveCapacity(Int(expected))
                }
                return false
            }
            completionHandler(exceeded ? .cancel : .allow)
        }

        func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
            let shouldCancel = state.withLock { s -> Bool in
                guard !s.cancelled, !s.exceededLimit else { return true }
                if s.data.count + data.count > maxBytes {
                    s.exceededLimit = true
                    s.data = Data()
                    return true
                }
                s.data.append(data)
                return false
            }
            if shouldCancel { dataTask.cancel() }
        }

        func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: (any Error)?) {
            let (continuation, result) = state.withLock { s -> (CheckedContinuation<(Data, Int), any Error>?, Result<(Data, Int), any Error>) in
                let c = s.continuation
                s.continuation = nil
                s.task = nil
                if s.cancelled {
                    s.data = Data()
                    return (c, .failure(CancellationError()))
                }
                if s.exceededLimit {
                    s.data = Data()
                    return (c, .failure(CloudFailure("返回的图片体积超过限制。")))
                }
                if let error {
                    s.data = Data()
                    if (error as? URLError)?.code == .cancelled {
                        return (c, .failure(CancellationError()))
                    }
                    return (c, .failure(error))
                }
                let body = s.data
                s.data = Data()
                return (c, .success((body, s.statusCode)))
            }
            continuation?.resume(with: result)
        }
    }
}

enum CloudCapabilityClassifier {
    private static let authTokens = [
        "InvalidAccessKey", "SignatureDoesNotMatch", "AccessKeyNotFound",
        "InvalidCredential", "AuthFailure", "IncompleteSignature",
        "InvalidSecurityToken", "密钥无效"
    ]

    private static let disabledTokens = [
        "ServiceNotOpen", "ocrServiceNotOpen", "NotOpened", "not open",
        "AccountNotActivated", "Unsubscribed", "AccessDenied",
        "Unauthorized", "Forbidden", "NoPermission", "NotAuthorized",
        "Arrearage", "Arrears", "InvalidAccountStatus",
        "10010", "10013", "50200", "50400",
        "未开通", "尚未开通", "无权限", "未授权", "欠费"
    ]

    static func isAuthFailure(_ message: String) -> Bool {
        authTokens.contains { message.localizedCaseInsensitiveContains($0) }
    }

    static func isServiceDisabled(_ message: String) -> Bool {
        disabledTokens.contains { message.localizedCaseInsensitiveContains($0) }
    }

    static func isNetworkError(_ error: any Error) -> Bool {
        error is URLError
    }
}

enum CloudDigest {
    private static let hexDigits = Array("0123456789abcdef".utf8)

    static func hex(_ bytes: some Sequence<UInt8>) -> String {
        var utf8: [UInt8] = []
        utf8.reserveCapacity(64)
        for byte in bytes {
            utf8.append(hexDigits[Int(byte >> 4)])
            utf8.append(hexDigits[Int(byte & 0x0f)])
        }
        return String(decoding: utf8, as: UTF8.self)
    }
}

enum CloudText {
    static let whitespacesAndNewlines = CharacterSet.whitespacesAndNewlines
    static let urlQueryAllowed = CharacterSet(
        charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~"
    )

    static func urlQueryEncode(_ value: String) -> String {
        value.addingPercentEncoding(withAllowedCharacters: urlQueryAllowed) ?? value
    }

    static func chunks(of text: String, limit: Int) -> some Sequence<Substring> {
        let units = text.utf16
        return sequence(state: Optional(units.startIndex)) { start -> Substring? in
            guard let first = start else { return nil }
            guard let ceiling = units.index(first, offsetBy: limit, limitedBy: units.endIndex), ceiling < units.endIndex else {
                start = nil
                return text[first...]
            }

            var end = ceiling
            if (0xDC00...0xDFFF).contains(units[end]) { end = units.index(before: end) }
            let lowerBound = units.index(first, offsetBy: limit / 2)
            if let separator = units[lowerBound..<end].lastIndex(where: isBoundary) {
                end = units.index(after: separator)
            }
            start = end
            return text[first..<end]
        }
    }

    static func trimmedRange(in text: Substring) -> Range<String.Index>? {
        let scalars = text.unicodeScalars
        let whitespace = whitespacesAndNewlines
        guard let start = scalars.firstIndex(where: { !whitespace.contains($0) }),
              let last = scalars.lastIndex(where: { !whitespace.contains($0) }) else { return nil }
        return start..<scalars.index(after: last)
    }

    private static func isBoundary(_ unit: UInt16) -> Bool {
        switch unit {
        case 10, 13, 32, 0x3002, 0xFF01, 0xFF1F: true
        default: false
        }
    }
}
