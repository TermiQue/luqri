import CryptoKit
import Foundation
import Observation
import os

enum UpdatePhase: String, Codable, Equatable, Sendable {
    case idle
    case checking
    case upToDate
    case available
    case downloading
    case verifying
    case readyToInstall
    case updated
    case failed
}

struct UpdatePackageTarget: Codable, Equatable, Sendable {
    let version: String
    let filename: String
    let size: Int64
    let sha256: String
    let downloadURL: String
    let releaseURL: String
}

struct UpdateStatus: Codable, Equatable, Sendable {
    var phase: UpdatePhase = .idle
    var currentVersion: String = UpdateChecker.currentVersion
    var target: UpdatePackageTarget? = nil
    var downloadedBytes: Int64 = 0
    var totalBytes: Int64 = 0
    var stagedDMGPath: String? = nil
    var updatedFromVersion: String? = nil
    var error: String? = nil

    var latestVersion: String? { target?.version }
    var hasActiveNotice: Bool {
        switch phase {
        case .available, .downloading, .verifying, .readyToInstall: true
        default: false
        }
    }
    var isBusy: Bool {
        phase == .checking || phase == .downloading || phase == .verifying
    }

    var progress: Double? {
        guard totalBytes > 0 else { return nil }
        return min(1, max(0, Double(downloadedBytes) / Double(totalBytes)))
    }

    var resolvedReleaseURL: URL {
        if let raw = target?.releaseURL,
           UpdateChecker.isAllowedURL(raw, allowLoopback: false),
           let url = URL(string: raw) {
            return url
        }
        return URL(string: UpdateChecker.defaultReleasePageURL)!
    }

    var manualDownloadURL: URL {
        URL(string: UpdateChecker.defaultReleasePageURL)!
    }
}

@MainActor
@Observable
final class UpdateState {
    var status = UpdateStatus()
}

struct ReleaseVersion: Comparable, Equatable, Sendable, CustomStringConvertible {
    let major: UInt32
    let minor: UInt32
    let patch: UInt32

    var description: String { "\(major).\(minor).\(patch)" }

    /// Parses a strict release version `major.minor.patch` with no `v` prefix,
    /// no prerelease or build metadata, and no leading zeros except `0`.
    static func parse(_ raw: String) -> ReleaseVersion? {
        guard !raw.isEmpty, raw.utf8.allSatisfy({ $0 < 128 }) else { return nil }
        let parts = raw.split(separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 3,
              let major = parseSegment(parts[0]),
              let minor = parseSegment(parts[1]),
              let patch = parseSegment(parts[2]) else { return nil }
        return ReleaseVersion(major: major, minor: minor, patch: patch)
    }

    static func < (lhs: ReleaseVersion, rhs: ReleaseVersion) -> Bool {
        if lhs.major != rhs.major { return lhs.major < rhs.major }
        if lhs.minor != rhs.minor { return lhs.minor < rhs.minor }
        return lhs.patch < rhs.patch
    }

    private static func parseSegment(_ token: Substring) -> UInt32? {
        let bytes = token.utf8
        guard !bytes.isEmpty, bytes.count <= 10 else { return nil }
        if bytes.count > 1 && bytes.first == UInt8(ascii: "0") { return nil }
        var value: UInt64 = 0
        for byte in bytes {
            guard byte >= UInt8(ascii: "0") && byte <= UInt8(ascii: "9") else { return nil }
            value = value * 10 + UInt64(byte - UInt8(ascii: "0"))
            if value > UInt64(UInt32.max) { return nil }
        }
        return UInt32(value)
    }
}

enum UpdateArchitecture: String, Sendable {
    case arm64
    case unsupported

    static var current: Self {
        #if arch(arm64)
        .arm64
        #else
        .unsupported
        #endif
    }

    func macOSPackageFilename(for version: String) -> String? {
        switch self {
        case .arm64: UpdateManifest.macOSArm64Package(for: version)
        case .unsupported: nil
        }
    }
}

struct UpdateManifest: Equatable, Sendable {
    struct Package: Equatable, Sendable {
        let size: Int64
        let sha256: String
    }

    static let supportedSchemaVersion: Int64 = 2
    static func macOSArm64Package(for version: String) -> String { "Luqri-\(version)-macOS-arm64.dmg" }
    static func windowsX64Package(for version: String) -> String { "Luqri-\(version)-Setup-Windows-x64.exe" }
    static func windowsArm64Package(for version: String) -> String { "Luqri-\(version)-Setup-Windows-arm64.exe" }
    static func requiredPackages(for version: String) -> Set<String> {
        [macOSArm64Package(for: version), windowsX64Package(for: version), windowsArm64Package(for: version)]
    }

    let schemaVersion: Int
    let version: ReleaseVersion
    let packages: [String: Package]

    static func parse(data: Data) throws -> UpdateManifest {
        let root = try StrictJSONParser.parse(data: data)
        guard case .object(let topEntries) = root else {
            throw UpdateFailure.invalidManifest("更新清单根节点无效。")
        }
        guard topEntries.count == 3 else {
            throw UpdateFailure.invalidManifest("更新清单字段数量不符合规范。")
        }
        let top = Dictionary(uniqueKeysWithValues: topEntries)
        guard case .integer(let schemaVersion) = top["schemaVersion"],
              schemaVersion == supportedSchemaVersion else {
            throw UpdateFailure.invalidManifest("不支持的更新清单版本，请手动下载最新版本。")
        }
        guard case .string(let versionString) = top["version"],
              let version = ReleaseVersion.parse(versionString) else {
            throw UpdateFailure.invalidManifest("更新清单版本号格式无效。")
        }
        let expectedPackages = requiredPackages(for: version.description)
        guard case .object(let packageEntries) = top["packages"],
              packageEntries.count == expectedPackages.count else {
            throw UpdateFailure.invalidManifest("更新清单安装包列表不完整或包含额外字段。")
        }

        var packages: [String: Package] = [:]
        packages.reserveCapacity(packageEntries.count)
        for (name, value) in packageEntries {
            guard expectedPackages.contains(name) else {
                throw UpdateFailure.invalidManifest("更新清单包含未知安装包项。")
            }
            guard case .object(let fields) = value, fields.count == 2 else {
                throw UpdateFailure.invalidManifest("更新清单安装包字段不符合规范。")
            }
            let dict = Dictionary(uniqueKeysWithValues: fields)
            guard case .integer(let size) = dict["size"], size > 0 else {
                throw UpdateFailure.invalidManifest("更新清单安装包大小无效。")
            }
            guard case .string(let sha256) = dict["sha256"],
                  UpdateChecker.isValidSHA256(sha256) else {
                throw UpdateFailure.invalidManifest("更新清单 SHA-256 摘要格式无效。")
            }
            packages[name] = Package(size: size, sha256: sha256)
        }
        guard Set(packages.keys) == expectedPackages else {
            throw UpdateFailure.invalidManifest("更新清单缺少必需的安装包条目。")
        }
        return UpdateManifest(schemaVersion: Int(schemaVersion), version: version, packages: packages)
    }
}

enum UpdateFailure: LocalizedError, Equatable, Sendable {
    case invalidManifest(String)
    case unsupportedArchitecture
    case invalidURL
    case insecureRedirect
    case httpStatus(Int)
    case network(String)
    case sizeMismatch
    case checksumMismatch
    case fileSystem(String)

    var errorDescription: String? {
        switch self {
        case .invalidManifest(let detail): detail
        case .unsupportedArchitecture: "当前设备架构不支持自动更新，请前往发布页手动下载。"
        case .invalidURL: "更新地址无效。"
        case .insecureRedirect: "更新连接发生了非 HTTPS 重定向，已停止更新。"
        case .httpStatus(let code): "更新服务器返回异常状态（HTTP \(code)）。"
        case .network(let detail): detail
        case .sizeMismatch: "下载的安装包大小与清单不符，已清理临时文件。"
        case .checksumMismatch: "下载的安装包 SHA-256 校验失败，已清理临时文件。"
        case .fileSystem(let detail): detail
        }
    }
}

struct PendingUpdateRecord: Codable, Equatable, Sendable {
    let fromVersion: String
    let targetVersion: String
    let createdAt: Date
}

enum UpdateChecker {
    static let repositoryURL = "https://github.com/TermiQue/luqri"
    static let defaultManifestURL = "\(repositoryURL)/releases/latest/download/latest.json"
    static let defaultReleasePageURL = "\(repositoryURL)/releases/latest"
    static let issuesURL = "\(repositoryURL)/issues"
    static let autoCheckKey = "autoCheckUpdates"
    static let pendingUpdateKey = "pendingUpdateRecord"
    private static let maxManifestBytes = 256 * 1024
    private static let pendingRecordTTL: TimeInterval = 7 * 86_400

    static var currentVersion: String {
        (Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String)
            .flatMap { let t = $0.trimmingCharacters(in: .whitespacesAndNewlines); return t.isEmpty ? nil : t }
            ?? "1.0.5"
    }

    static var updatesDirectory: URL {
        let base = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first
            ?? FileManager.default.temporaryDirectory
        let bundleID = Bundle.main.bundleIdentifier ?? "com.termique.luqri"
        return base.appendingPathComponent(bundleID, isDirectory: true)
            .appendingPathComponent("Updates", isDirectory: true)
    }

    static func isAutoCheckEnabled(in defaults: UserDefaults = .standard) -> Bool {
        if defaults.object(forKey: autoCheckKey) == nil { return true }
        return defaults.bool(forKey: autoCheckKey)
    }

    static func setAutoCheckEnabled(_ enabled: Bool, in defaults: UserDefaults = .standard) {
        defaults.set(enabled, forKey: autoCheckKey)
    }

    static var hasDebugURLOverride: Bool {
        debugOverrideURL != nil
    }

    private static var debugOverrideURL: String? {
        let raw = ProcessInfo.processInfo.environment["LUQRI_UPDATE_URL"]?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        return raw.isEmpty ? nil : raw
    }

    private static var debugBaseURLOverride: String? {
        let raw = ProcessInfo.processInfo.environment["LUQRI_UPDATE_BASE_URL"]?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        return raw.isEmpty ? nil : raw
    }

    static func isValidSHA256(_ value: String) -> Bool {
        let bytes = value.utf8
        guard bytes.count == 64 else { return false }
        return bytes.allSatisfy { ($0 >= UInt8(ascii: "0") && $0 <= UInt8(ascii: "9")) || ($0 >= UInt8(ascii: "a") && $0 <= UInt8(ascii: "f")) }
    }

    static func isAllowedURL(_ raw: String, allowLoopback: Bool) -> Bool {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let url = URL(string: trimmed) else { return false }
        return isAllowedURL(url, allowLoopback: allowLoopback)
    }

    static func isAllowedURL(_ url: URL, allowLoopback: Bool) -> Bool {
        guard let components = URLComponents(url: url, resolvingAgainstBaseURL: false),
              let scheme = components.scheme?.lowercased(),
              let host = components.host?.lowercased(), !host.isEmpty else {
            return false
        }
        if scheme == "https" { return true }
        if allowLoopback && scheme == "http" {
            return host == "127.0.0.1" || host == "localhost" || host == "::1"
        }
        return false
    }

    static func releaseTagURL(for version: String) -> String {
        "\(repositoryURL)/releases/tag/v\(version)"
    }

    static func packageDownloadURL(
        for version: String,
        filename: String,
        repositoryBaseURL: String? = nil
    ) -> String {
        let base = (repositoryBaseURL ?? debugBaseURLOverride ?? repositoryURL)
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .trimmingCharacters(in: CharacterSet(charactersIn: "/"))
        return "\(base)/releases/download/v\(version)/\(filename)"
    }

    static func formatByteCount(_ bytes: Int64) -> String {
        ByteCountFormatter.string(fromByteCount: max(0, bytes), countStyle: .file)
    }

    // MARK: - Startup Cleanup & Post-Restart Verification

    static func recordPendingUpdate(
        from fromVersion: String,
        target targetVersion: String,
        now: Date = .now,
        in defaults: UserDefaults = .standard
    ) {
        let record = PendingUpdateRecord(fromVersion: fromVersion, targetVersion: targetVersion, createdAt: now)
        if let data = try? JSONEncoder().encode(record) {
            defaults.set(data, forKey: pendingUpdateKey)
        }
    }

    static func clearPendingUpdate(in defaults: UserDefaults = .standard) {
        defaults.removeObject(forKey: pendingUpdateKey)
    }

    static func startupStatus(
        currentVersion: String = UpdateChecker.currentVersion,
        now: Date = .now,
        defaults: UserDefaults = .standard,
        updatesDirectory: URL = UpdateChecker.updatesDirectory
    ) -> UpdateStatus {
        cleanupPartialFiles(in: updatesDirectory)
        if let running = ReleaseVersion.parse(currentVersion) {
            cleanupCachedVersions(atOrBelow: running, in: updatesDirectory)
        }

        guard let data = defaults.data(forKey: pendingUpdateKey),
              let record = try? JSONDecoder().decode(PendingUpdateRecord.self, from: data) else {
            return UpdateStatus(phase: .idle, currentVersion: currentVersion)
        }

        guard let running = ReleaseVersion.parse(currentVersion),
              let from = ReleaseVersion.parse(record.fromVersion),
              let target = ReleaseVersion.parse(record.targetVersion) else {
            clearPendingUpdate(in: defaults)
            return UpdateStatus(phase: .idle, currentVersion: currentVersion)
        }

        if running >= target && running > from {
            clearPendingUpdate(in: defaults)
            return UpdateStatus(
                phase: .updated,
                currentVersion: currentVersion,
                updatedFromVersion: record.fromVersion
            )
        }

        if now.timeIntervalSince(record.createdAt) > pendingRecordTTL {
            clearPendingUpdate(in: defaults)
        }
        return UpdateStatus(phase: .idle, currentVersion: currentVersion)
    }

    static func cleanupPartialFiles(in directory: URL = UpdateChecker.updatesDirectory) {
        guard let entries = try? FileManager.default.contentsOfDirectory(
            at: directory, includingPropertiesForKeys: nil
        ) else { return }
        for entry in entries where entry.pathExtension == "part" {
            try? FileManager.default.removeItem(at: entry)
        }
    }

    static func cleanupCachedVersions(
        atOrBelow version: ReleaseVersion,
        in directory: URL = UpdateChecker.updatesDirectory
    ) {
        guard let entries = try? FileManager.default.contentsOfDirectory(
            at: directory, includingPropertiesForKeys: nil
        ) else { return }
        for entry in entries {
            let name = entry.lastPathComponent
            guard name.hasPrefix("v"),
                  let cached = ReleaseVersion.parse(String(name.dropFirst())),
                  cached <= version else { continue }
            try? FileManager.default.removeItem(at: entry)
        }
    }

    // MARK: - Manifest Check

    static func check(
        currentVersion: String = UpdateChecker.currentVersion,
        architecture: UpdateArchitecture = .current,
        manifestURLOverride: String? = nil,
        repositoryBaseURLOverride: String? = nil
    ) async -> UpdateStatus {
        let override = manifestURLOverride?.trimmingCharacters(in: .whitespacesAndNewlines)
        let resolvedOverride = (override?.isEmpty == false) ? override : debugOverrideURL
        let allowLoopback = resolvedOverride != nil
        let targetURLString = resolvedOverride ?? defaultManifestURL

        var failed = UpdateStatus(phase: .failed, currentVersion: currentVersion)
        guard isAllowedURL(targetURLString, allowLoopback: allowLoopback),
              let url = URL(string: targetURLString) else {
            failed.error = UpdateFailure.invalidURL.errorDescription
            return failed
        }

        var request = URLRequest(url: url)
        request.httpMethod = "GET"
        request.cachePolicy = .reloadIgnoringLocalAndRemoteCacheData
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        request.setValue("no-cache", forHTTPHeaderField: "Cache-Control")
        request.setValue("Luqri/\(currentVersion) (macOS)", forHTTPHeaderField: "User-Agent")

        do {
            let (data, statusCode) = try await UpdateHTTP.fetchData(
                request,
                maxBytes: maxManifestBytes,
                allowLoopback: allowLoopback
            )
            try Task.checkCancellation()
            guard (200..<300).contains(statusCode) else {
                failed.error = UpdateFailure.httpStatus(statusCode).errorDescription
                return failed
            }
            return parseManifest(
                data: data,
                currentVersion: currentVersion,
                architecture: architecture,
                repositoryBaseURL: repositoryBaseURLOverride,
                allowLoopback: allowLoopback
            )
        } catch is CancellationError {
            return UpdateStatus(phase: .idle, currentVersion: currentVersion)
        } catch let failure as UpdateFailure {
            failed.error = failure.errorDescription
            return failed
        } catch {
            failed.error = "无法连接更新服务器，请检查网络后重试。"
            return failed
        }
    }

    static func parseManifest(
        data: Data,
        currentVersion: String,
        architecture: UpdateArchitecture = .current,
        repositoryBaseURL: String? = nil,
        allowLoopback: Bool = false
    ) -> UpdateStatus {
        var result = UpdateStatus(phase: .failed, currentVersion: currentVersion)
        guard let localVersion = ReleaseVersion.parse(currentVersion) else {
            result.error = "当前应用版本号格式无效。"
            return result
        }

        let manifest: UpdateManifest
        do {
            manifest = try UpdateManifest.parse(data: data)
        } catch let failure as UpdateFailure {
            result.error = failure.errorDescription
            return result
        } catch {
            result.error = "更新清单格式无效。"
            return result
        }

        // Strict numerical major.minor.patch comparison; never downgrade.
        guard manifest.version > localVersion else {
            result.phase = .upToDate
            return result
        }

        let versionString = manifest.version.description
        guard let filename = architecture.macOSPackageFilename(for: versionString),
              let package = manifest.packages[filename] else {
            result.error = UpdateFailure.unsupportedArchitecture.errorDescription
            return result
        }

        let downloadURL = packageDownloadURL(
            for: versionString,
            filename: filename,
            repositoryBaseURL: repositoryBaseURL
        )
        guard isAllowedURL(downloadURL, allowLoopback: allowLoopback) else {
            result.error = UpdateFailure.invalidURL.errorDescription
            return result
        }

        result.phase = .available
        result.target = UpdatePackageTarget(
            version: versionString,
            filename: filename,
            size: package.size,
            sha256: package.sha256,
            downloadURL: downloadURL,
            releaseURL: releaseTagURL(for: versionString)
        )
        result.totalBytes = package.size
        return result
    }

    // MARK: - Download & Verification

    static func downloadAndVerify(
        target: UpdatePackageTarget,
        updatesDirectory: URL = UpdateChecker.updatesDirectory,
        allowLoopback: Bool = UpdateChecker.hasDebugURLOverride,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void,
        onVerifying: @escaping @Sendable () -> Void
    ) async throws -> URL {
        try Task.checkCancellation()
        guard target.size > 0, isValidSHA256(target.sha256),
              isAllowedURL(target.downloadURL, allowLoopback: allowLoopback),
              let url = URL(string: target.downloadURL) else {
            throw UpdateFailure.invalidURL
        }

        let manager = FileManager.default
        do {
            try manager.createDirectory(
                at: updatesDirectory,
                withIntermediateDirectories: true,
                attributes: [.posixPermissions: 0o700]
            )
        } catch {
            throw UpdateFailure.fileSystem("无法创建更新缓存目录：\(error.localizedDescription)")
        }

        let partURL = updatesDirectory.appendingPathComponent("\(target.filename).\(UUID().uuidString).part")
        var promoted = false
        defer {
            if !promoted {
                try? manager.removeItem(at: partURL)
            }
        }

        var request = URLRequest(url: url)
        request.httpMethod = "GET"
        request.cachePolicy = .reloadIgnoringLocalAndRemoteCacheData
        request.setValue("Luqri/\(currentVersion) (macOS)", forHTTPHeaderField: "User-Agent")

        try await UpdateHTTP.downloadFile(
            request,
            to: partURL,
            expectedSize: target.size,
            allowLoopback: allowLoopback,
            onProgress: onProgress
        )

        try Task.checkCancellation()
        onVerifying()

        try await verifyPackageFile(at: partURL, expectedSize: target.size, expectedSHA256: target.sha256)
        try Task.checkCancellation()

        // Stage verified DMG cleanly under v{version}/{filename}, removing stale version folders first.
        let versionDir = updatesDirectory.appendingPathComponent("v\(target.version)", isDirectory: true)
        let stagedURL = versionDir.appendingPathComponent(target.filename)
        do {
            if let existing = try? manager.contentsOfDirectory(at: updatesDirectory, includingPropertiesForKeys: nil) {
                for item in existing where item != partURL && item.lastPathComponent.hasPrefix("v") {
                    try? manager.removeItem(at: item)
                }
            }
            try manager.createDirectory(
                at: versionDir,
                withIntermediateDirectories: true,
                attributes: [.posixPermissions: 0o700]
            )
            if manager.fileExists(atPath: stagedURL.path) {
                try manager.removeItem(at: stagedURL)
            }
            try manager.moveItem(at: partURL, to: stagedURL)
            promoted = true
            return stagedURL
        } catch {
            throw UpdateFailure.fileSystem("无法保存已校验的安装包：\(error.localizedDescription)")
        }
    }

    static func verifyPackageFile(
        at url: URL,
        expectedSize: Int64,
        expectedSHA256: String
    ) async throws {
        try await Task.detached(priority: .utility) {
            try verifyPackageFileSync(at: url, expectedSize: expectedSize, expectedSHA256: expectedSHA256)
        }.value
    }

    static func verifyPackageFileSync(
        at url: URL,
        expectedSize: Int64,
        expectedSHA256: String
    ) throws {
        try Task.checkCancellation()
        guard expectedSize > 0, isValidSHA256(expectedSHA256) else {
            throw UpdateFailure.checksumMismatch
        }
        let attributes: [FileAttributeKey: Any]
        do {
            attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        } catch {
            throw UpdateFailure.fileSystem("找不到已下载的安装包文件。")
        }
        guard let fileSize = (attributes[.size] as? NSNumber)?.int64Value, fileSize == expectedSize else {
            throw UpdateFailure.sizeMismatch
        }

        let handle: FileHandle
        do {
            handle = try FileHandle(forReadingFrom: url)
        } catch {
            throw UpdateFailure.fileSystem("无法读取安装包进行校验。")
        }
        defer { try? handle.close() }

        var hasher = SHA256()
        var totalRead: Int64 = 0
        while true {
            try Task.checkCancellation()
            let chunk: Data
            do {
                chunk = try handle.read(upToCount: 256 * 1024) ?? Data()
            } catch {
                throw UpdateFailure.fileSystem("读取安装包校验数据失败。")
            }
            if chunk.isEmpty { break }
            totalRead += Int64(chunk.count)
            hasher.update(data: chunk)
        }
        guard totalRead == expectedSize else {
            throw UpdateFailure.sizeMismatch
        }
        let digest = CloudDigest.hex(hasher.finalize())
        guard digest == expectedSHA256 else {
            throw UpdateFailure.checksumMismatch
        }
    }
}

// MARK: - HTTPS-Only Transport & Streaming Downloader

private enum UpdateHTTP {
    static func fetchData(
        _ request: URLRequest,
        maxBytes: Int,
        allowLoopback: Bool
    ) async throws -> (Data, Int) {
        let delegate = DataFetchDelegate(maxBytes: maxBytes, allowLoopback: allowLoopback)
        let configuration = ephemeralConfiguration(requestTimeout: 20, resourceTimeout: 30)
        let session = URLSession(configuration: configuration, delegate: delegate, delegateQueue: nil)
        let task = session.dataTask(with: request)

        return try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                delegate.start(task: task, session: session, continuation: continuation)
            }
        } onCancel: {
            delegate.cancel()
        }
    }

    static func downloadFile(
        _ request: URLRequest,
        to fileURL: URL,
        expectedSize: Int64,
        allowLoopback: Bool,
        onProgress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws {
        let delegate = FileDownloadDelegate(
            fileURL: fileURL,
            expectedSize: expectedSize,
            allowLoopback: allowLoopback,
            onProgress: onProgress
        )
        let configuration = ephemeralConfiguration(requestTimeout: 30, resourceTimeout: 300)
        let session = URLSession(configuration: configuration, delegate: delegate, delegateQueue: nil)
        let task = session.dataTask(with: request)

        try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                delegate.start(task: task, session: session, continuation: continuation)
            }
        } onCancel: {
            delegate.cancel()
        }
    }

    private static func ephemeralConfiguration(
        requestTimeout: TimeInterval,
        resourceTimeout: TimeInterval
    ) -> URLSessionConfiguration {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.urlCache = nil
        configuration.requestCachePolicy = .reloadIgnoringLocalAndRemoteCacheData
        configuration.httpCookieStorage = nil
        configuration.httpShouldSetCookies = false
        configuration.waitsForConnectivity = false
        configuration.timeoutIntervalForRequest = requestTimeout
        configuration.timeoutIntervalForResource = resourceTimeout
        return configuration
    }

    private final class DataFetchDelegate: NSObject, URLSessionDataDelegate, @unchecked Sendable {
        private struct State {
            var data = Data()
            var statusCode = 0
            var failure: UpdateFailure?
            var cancelled = false
            var task: URLSessionDataTask?
            var session: URLSession?
            var continuation: CheckedContinuation<(Data, Int), any Error>?
        }

        private let maxBytes: Int
        private let allowLoopback: Bool
        private let state = OSAllocatedUnfairLock(initialState: State())

        init(maxBytes: Int, allowLoopback: Bool) {
            self.maxBytes = maxBytes
            self.allowLoopback = allowLoopback
        }

        func start(
            task: URLSessionDataTask,
            session: URLSession,
            continuation: CheckedContinuation<(Data, Int), any Error>
        ) {
            let shouldResume = state.withLock { s -> Bool in
                if s.cancelled {
                    s.session = nil
                    return false
                }
                s.task = task
                s.session = session
                s.continuation = continuation
                return true
            }
            if shouldResume {
                task.resume()
            } else {
                session.invalidateAndCancel()
                continuation.resume(throwing: CancellationError())
            }
        }

        func cancel() {
            let (task, session, continuation) = state.withLock { s -> (URLSessionDataTask?, URLSession?, CheckedContinuation<(Data, Int), any Error>?) in
                s.cancelled = true
                let t = s.task
                let ses = s.session
                let cont = s.continuation
                s.task = nil
                s.session = nil
                s.continuation = nil
                return (t, ses, cont)
            }
            task?.cancel()
            session?.invalidateAndCancel()
            continuation?.resume(throwing: CancellationError())
        }

        func urlSession(
            _ session: URLSession,
            task: URLSessionTask,
            willPerformHTTPRedirection response: HTTPURLResponse,
            newRequest request: URLRequest,
            completionHandler: @escaping (URLRequest?) -> Void
        ) {
            if let url = request.url, UpdateChecker.isAllowedURL(url, allowLoopback: allowLoopback) {
                completionHandler(request)
            } else {
                state.withLock { $0.failure = .insecureRedirect }
                completionHandler(nil)
                task.cancel()
            }
        }

        func urlSession(
            _ session: URLSession,
            dataTask: URLSessionDataTask,
            didReceive response: URLResponse,
            completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
        ) {
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            state.withLock { $0.statusCode = status }
            if response.expectedContentLength > Int64(maxBytes) {
                state.withLock { $0.failure = .invalidManifest("更新清单体积超出限制。") }
                completionHandler(.cancel)
                return
            }
            completionHandler(.allow)
        }

        func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
            let exceeded = state.withLock { s -> Bool in
                if s.data.count + data.count > maxBytes {
                    s.failure = .invalidManifest("更新清单体积超出限制。")
                    return true
                }
                s.data.append(data)
                return false
            }
            if exceeded { dataTask.cancel() }
        }

        func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: (any Error)?) {
            let outcome = state.withLock { s -> (CheckedContinuation<(Data, Int), any Error>?, URLSession?, Result<(Data, Int), any Error>) in
                let cont = s.continuation
                let ses = s.session
                s.continuation = nil
                s.task = nil
                s.session = nil
                if s.cancelled {
                    return (cont, ses, .failure(CancellationError()))
                }
                if let failure = s.failure {
                    return (cont, ses, .failure(failure))
                }
                if let error {
                    if (error as? URLError)?.code == .cancelled {
                        return (cont, ses, .failure(CancellationError()))
                    }
                    return (cont, ses, .failure(UpdateFailure.network("无法连接更新服务器，请检查网络后重试。")))
                }
                return (cont, ses, .success((s.data, s.statusCode)))
            }
            outcome.1?.finishTasksAndInvalidate()
            outcome.0?.resume(with: outcome.2)
        }
    }

    private final class FileDownloadDelegate: NSObject, URLSessionDataDelegate, @unchecked Sendable {
        private struct State {
            var fileHandle: FileHandle?
            var writtenBytes: Int64 = 0
            var lastProgressReport = ContinuousClock.now - .seconds(1)
            var failure: UpdateFailure?
            var cancelled = false
            var task: URLSessionDataTask?
            var session: URLSession?
            var continuation: CheckedContinuation<Void, any Error>?
        }

        private let fileURL: URL
        private let expectedSize: Int64
        private let allowLoopback: Bool
        private let onProgress: @Sendable (Int64, Int64) -> Void
        private let state = OSAllocatedUnfairLock(initialState: State())

        init(
            fileURL: URL,
            expectedSize: Int64,
            allowLoopback: Bool,
            onProgress: @escaping @Sendable (Int64, Int64) -> Void
        ) {
            self.fileURL = fileURL
            self.expectedSize = expectedSize
            self.allowLoopback = allowLoopback
            self.onProgress = onProgress
        }

        func start(
            task: URLSessionDataTask,
            session: URLSession,
            continuation: CheckedContinuation<Void, any Error>
        ) {
            let shouldResume = state.withLock { s -> Bool in
                if s.cancelled {
                    s.session = nil
                    return false
                }
                s.task = task
                s.session = session
                s.continuation = continuation
                return true
            }
            if shouldResume {
                task.resume()
            } else {
                session.invalidateAndCancel()
                continuation.resume(throwing: CancellationError())
            }
        }

        func cancel() {
            let (task, session, handle, continuation) = state.withLock { s -> (URLSessionDataTask?, URLSession?, FileHandle?, CheckedContinuation<Void, any Error>?) in
                s.cancelled = true
                let t = s.task
                let ses = s.session
                let h = s.fileHandle
                let cont = s.continuation
                s.task = nil
                s.session = nil
                s.fileHandle = nil
                s.continuation = nil
                return (t, ses, h, cont)
            }
            task?.cancel()
            session?.invalidateAndCancel()
            try? handle?.close()
            continuation?.resume(throwing: CancellationError())
        }

        func urlSession(
            _ session: URLSession,
            task: URLSessionTask,
            willPerformHTTPRedirection response: HTTPURLResponse,
            newRequest request: URLRequest,
            completionHandler: @escaping (URLRequest?) -> Void
        ) {
            if let url = request.url, UpdateChecker.isAllowedURL(url, allowLoopback: allowLoopback) {
                completionHandler(request)
            } else {
                state.withLock { $0.failure = .insecureRedirect }
                completionHandler(nil)
                task.cancel()
            }
        }

        func urlSession(
            _ session: URLSession,
            dataTask: URLSessionDataTask,
            didReceive response: URLResponse,
            completionHandler: @escaping (URLSession.ResponseDisposition) -> Void
        ) {
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            guard (200..<300).contains(status) else {
                state.withLock { $0.failure = .httpStatus(status) }
                completionHandler(.cancel)
                return
            }
            let contentLength = response.expectedContentLength
            if contentLength > 0 && contentLength != expectedSize {
                state.withLock { $0.failure = .sizeMismatch }
                completionHandler(.cancel)
                return
            }

            let created = FileManager.default.createFile(
                atPath: fileURL.path,
                contents: nil,
                attributes: [.posixPermissions: 0o600]
            )
            guard created, let handle = try? FileHandle(forWritingTo: fileURL) else {
                state.withLock { $0.failure = .fileSystem("无法创建临时安装包文件。") }
                completionHandler(.cancel)
                return
            }

            let accepted = state.withLock { s -> Bool in
                if s.cancelled { return false }
                s.fileHandle = handle
                return true
            }
            if !accepted {
                try? handle.close()
                completionHandler(.cancel)
                return
            }
            onProgress(0, expectedSize)
            completionHandler(.allow)
        }

        func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
            let report: (Int64, Int64)? = state.withLock { s in
                guard !s.cancelled, s.failure == nil, let handle = s.fileHandle else { return nil }
                let nextSize = s.writtenBytes + Int64(data.count)
                if nextSize > expectedSize {
                    s.failure = .sizeMismatch
                    return nil
                }
                do {
                    try handle.write(contentsOf: data)
                } catch {
                    s.failure = .fileSystem("写入临时安装包失败：\(error.localizedDescription)")
                    return nil
                }
                s.writtenBytes = nextSize
                let now = ContinuousClock.now
                if nextSize == expectedSize || s.lastProgressReport.duration(to: now) >= .milliseconds(100) {
                    s.lastProgressReport = now
                    return (nextSize, expectedSize)
                }
                return nil
            }
            let hasFailure = state.withLock { $0.failure != nil || $0.cancelled }
            if hasFailure {
                dataTask.cancel()
                return
            }
            if let (written, total) = report {
                onProgress(written, total)
            }
        }

        func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: (any Error)?) {
            let outcome = state.withLock { s -> (CheckedContinuation<Void, any Error>?, URLSession?, FileHandle?, Result<Void, any Error>) in
                let cont = s.continuation
                let ses = s.session
                let handle = s.fileHandle
                s.continuation = nil
                s.task = nil
                s.session = nil
                s.fileHandle = nil

                if s.cancelled {
                    return (cont, ses, handle, .failure(CancellationError()))
                }
                if let failure = s.failure {
                    return (cont, ses, handle, .failure(failure))
                }
                if let error {
                    if (error as? URLError)?.code == .cancelled {
                        return (cont, ses, handle, .failure(CancellationError()))
                    }
                    return (cont, ses, handle, .failure(UpdateFailure.network("下载安装包失败，请检查网络后重试。")))
                }
                if s.writtenBytes != expectedSize {
                    return (cont, ses, handle, .failure(UpdateFailure.sizeMismatch))
                }
                return (cont, ses, handle, .success(()))
            }
            try? outcome.2?.close()
            outcome.1?.finishTasksAndInvalidate()
            outcome.0?.resume(with: outcome.3)
        }
    }
}

// MARK: - Strict RFC 8259 JSON Parser (Rejects BOM, Duplicate Keys, and Non-Integer Numbers)

private enum StrictJSONValue {
    case object([(String, StrictJSONValue)])
    case string(String)
    case integer(Int64)
    case other
}

private struct StrictJSONParser {
    private static let maxDepth = 16
    private let bytes: [UInt8]
    private var index = 0

    static func parse(data: Data) throws -> StrictJSONValue {
        let bytes = Array(data)
        if bytes.count >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF {
            throw UpdateFailure.invalidManifest("更新清单必须使用无 BOM 的 UTF-8 编码。")
        }
        guard String(bytes: bytes, encoding: .utf8) != nil else {
            throw UpdateFailure.invalidManifest("更新清单不是有效的 UTF-8 编码。")
        }
        var parser = StrictJSONParser(bytes: bytes)
        let value = try parser.parseValue(depth: 0)
        parser.skipWhitespace()
        guard parser.index == parser.bytes.count else {
            throw UpdateFailure.invalidManifest("更新清单包含多余的尾部内容。")
        }
        return value
    }

    private mutating func parseValue(depth: Int) throws -> StrictJSONValue {
        guard depth <= Self.maxDepth else {
            throw UpdateFailure.invalidManifest("更新清单嵌套层级过深。")
        }
        skipWhitespace()
        guard index < bytes.count else {
            throw UpdateFailure.invalidManifest("更新清单内容不完整。")
        }
        switch bytes[index] {
        case UInt8(ascii: "{"):
            return try parseObject(depth: depth + 1)
        case UInt8(ascii: "["):
            try skipArray(depth: depth + 1)
            return .other
        case UInt8(ascii: "\""):
            return .string(try parseString())
        case UInt8(ascii: "t"):
            try expectLiteral("true")
            return .other
        case UInt8(ascii: "f"):
            try expectLiteral("false")
            return .other
        case UInt8(ascii: "n"):
            try expectLiteral("null")
            return .other
        case UInt8(ascii: "-"), UInt8(ascii: "0")...UInt8(ascii: "9"):
            return try parseNumber()
        default:
            throw UpdateFailure.invalidManifest("更新清单 JSON 语法无效。")
        }
    }

    private mutating func parseObject(depth: Int) throws -> StrictJSONValue {
        index += 1 // '{'
        skipWhitespace()
        var entries: [(String, StrictJSONValue)] = []
        var seen = Set<String>()
        if index < bytes.count && bytes[index] == UInt8(ascii: "}") {
            index += 1
            return .object(entries)
        }
        while true {
            skipWhitespace()
            guard index < bytes.count && bytes[index] == UInt8(ascii: "\"") else {
                throw UpdateFailure.invalidManifest("更新清单对象键格式无效。")
            }
            let key = try parseString()
            guard seen.insert(key).inserted else {
                throw UpdateFailure.invalidManifest("更新清单包含重复字段：\(key)。")
            }
            skipWhitespace()
            guard index < bytes.count && bytes[index] == UInt8(ascii: ":") else {
                throw UpdateFailure.invalidManifest("更新清单缺少键值分隔符。")
            }
            index += 1
            let value = try parseValue(depth: depth)
            entries.append((key, value))
            skipWhitespace()
            guard index < bytes.count else {
                throw UpdateFailure.invalidManifest("更新清单对象未闭合。")
            }
            if bytes[index] == UInt8(ascii: ",") {
                index += 1
                continue
            }
            if bytes[index] == UInt8(ascii: "}") {
                index += 1
                return .object(entries)
            }
            throw UpdateFailure.invalidManifest("更新清单对象分隔符无效。")
        }
    }

    private mutating func skipArray(depth: Int) throws {
        index += 1 // '['
        skipWhitespace()
        if index < bytes.count && bytes[index] == UInt8(ascii: "]") {
            index += 1
            return
        }
        while true {
            _ = try parseValue(depth: depth)
            skipWhitespace()
            guard index < bytes.count else {
                throw UpdateFailure.invalidManifest("更新清单数组未闭合。")
            }
            if bytes[index] == UInt8(ascii: ",") {
                index += 1
                continue
            }
            if bytes[index] == UInt8(ascii: "]") {
                index += 1
                return
            }
            throw UpdateFailure.invalidManifest("更新清单数组分隔符无效。")
        }
    }

    private mutating func parseString() throws -> String {
        index += 1 // opening '"'
        var out: [UInt8] = []
        while index < bytes.count {
            let byte = bytes[index]
            if byte == UInt8(ascii: "\"") {
                index += 1
                guard let string = String(bytes: out, encoding: .utf8) else {
                    throw UpdateFailure.invalidManifest("更新清单包含无效 UTF-8 字符串。")
                }
                return string
            }
            if byte < 0x20 {
                throw UpdateFailure.invalidManifest("更新清单字符串包含未转义控制字符。")
            }
            if byte == UInt8(ascii: "\\") {
                index += 1
                guard index < bytes.count else {
                    throw UpdateFailure.invalidManifest("更新清单字符串转义不完整。")
                }
                switch bytes[index] {
                case UInt8(ascii: "\""): out.append(UInt8(ascii: "\"")); index += 1
                case UInt8(ascii: "\\"): out.append(UInt8(ascii: "\\")); index += 1
                case UInt8(ascii: "/"): out.append(UInt8(ascii: "/")); index += 1
                case UInt8(ascii: "b"): out.append(0x08); index += 1
                case UInt8(ascii: "f"): out.append(0x0C); index += 1
                case UInt8(ascii: "n"): out.append(0x0A); index += 1
                case UInt8(ascii: "r"): out.append(0x0D); index += 1
                case UInt8(ascii: "t"): out.append(0x09); index += 1
                case UInt8(ascii: "u"):
                    index += 1
                    let unit = try parseHex4()
                    let scalar: UnicodeScalar
                    if (0xD800...0xDBFF).contains(unit) {
                        guard index + 2 <= bytes.count,
                              bytes[index] == UInt8(ascii: "\\"),
                              bytes[index + 1] == UInt8(ascii: "u") else {
                            throw UpdateFailure.invalidManifest("更新清单包含不完整的代理项转义。")
                        }
                        index += 2
                        let low = try parseHex4()
                        guard (0xDC00...0xDFFF).contains(low) else {
                            throw UpdateFailure.invalidManifest("更新清单包含无效的低代理项。")
                        }
                        let combined = 0x10000 + ((UInt32(unit) - 0xD800) << 10) + (UInt32(low) - 0xDC00)
                        guard let s = UnicodeScalar(combined) else {
                            throw UpdateFailure.invalidManifest("更新清单包含无效 Unicode 标量。")
                        }
                        scalar = s
                    } else {
                        guard let s = UnicodeScalar(unit) else {
                            throw UpdateFailure.invalidManifest("更新清单包含无效 Unicode 标量。")
                        }
                        scalar = s
                    }
                    out.append(contentsOf: String(scalar).utf8)
                default:
                    throw UpdateFailure.invalidManifest("更新清单包含未知转义序列。")
                }
            } else {
                out.append(byte)
                index += 1
            }
        }
        throw UpdateFailure.invalidManifest("更新清单字符串未闭合。")
    }

    private mutating func parseHex4() throws -> UInt16 {
        guard index + 4 <= bytes.count else {
            throw UpdateFailure.invalidManifest("更新清单 Unicode 转义长度不足。")
        }
        var value: UInt16 = 0
        for offset in 0..<4 {
            let b = bytes[index + offset]
            let digit: UInt16
            switch b {
            case UInt8(ascii: "0")...UInt8(ascii: "9"): digit = UInt16(b - UInt8(ascii: "0"))
            case UInt8(ascii: "a")...UInt8(ascii: "f"): digit = UInt16(b - UInt8(ascii: "a") + 10)
            case UInt8(ascii: "A")...UInt8(ascii: "F"): digit = UInt16(b - UInt8(ascii: "A") + 10)
            default: throw UpdateFailure.invalidManifest("更新清单 Unicode 转义包含非法字符。")
            }
            value = (value << 4) | digit
        }
        index += 4
        return value
    }

    private mutating func parseNumber() throws -> StrictJSONValue {
        let start = index
        if bytes[index] == UInt8(ascii: "-") {
            index += 1
            guard index < bytes.count else {
                throw UpdateFailure.invalidManifest("更新清单数字格式无效。")
            }
        }
        if bytes[index] == UInt8(ascii: "0") {
            index += 1
            if index < bytes.count && (UInt8(ascii: "0")...UInt8(ascii: "9")).contains(bytes[index]) {
                throw UpdateFailure.invalidManifest("更新清单数字不允许前导零。")
            }
        } else if (UInt8(ascii: "1")...UInt8(ascii: "9")).contains(bytes[index]) {
            index += 1
            while index < bytes.count && (UInt8(ascii: "0")...UInt8(ascii: "9")).contains(bytes[index]) {
                index += 1
            }
        } else {
            throw UpdateFailure.invalidManifest("更新清单数字格式无效。")
        }

        var isFloatOrExp = false
        if index < bytes.count && bytes[index] == UInt8(ascii: ".") {
            isFloatOrExp = true
            index += 1
            let fracStart = index
            while index < bytes.count && (UInt8(ascii: "0")...UInt8(ascii: "9")).contains(bytes[index]) {
                index += 1
            }
            guard index > fracStart else {
                throw UpdateFailure.invalidManifest("更新清单小数格式无效。")
            }
        }
        if index < bytes.count && (bytes[index] == UInt8(ascii: "e") || bytes[index] == UInt8(ascii: "E")) {
            isFloatOrExp = true
            index += 1
            if index < bytes.count && (bytes[index] == UInt8(ascii: "+") || bytes[index] == UInt8(ascii: "-")) {
                index += 1
            }
            let expStart = index
            while index < bytes.count && (UInt8(ascii: "0")...UInt8(ascii: "9")).contains(bytes[index]) {
                index += 1
            }
            guard index > expStart else {
                throw UpdateFailure.invalidManifest("更新清单科学计数法格式无效。")
            }
        }

        if !isFloatOrExp,
           let token = String(bytes: bytes[start..<index], encoding: .utf8),
           let integer = Int64(token) {
            return .integer(integer)
        }
        return .other
    }

    private mutating func expectLiteral(_ literal: StaticString) throws {
        let expected = Array(literal.description.utf8)
        guard index + expected.count <= bytes.count else {
            throw UpdateFailure.invalidManifest("更新清单字面量不完整。")
        }
        for offset in 0..<expected.count where bytes[index + offset] != expected[offset] {
            throw UpdateFailure.invalidManifest("更新清单字面量无效。")
        }
        index += expected.count
    }

    private mutating func skipWhitespace() {
        while index < bytes.count {
            switch bytes[index] {
            case 0x20, 0x09, 0x0A, 0x0D: index += 1
            default: return
            }
        }
    }
}
