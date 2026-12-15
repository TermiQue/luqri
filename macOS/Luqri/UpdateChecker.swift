import Foundation
import Observation

enum UpdatePhase: String, Codable, Equatable, Sendable {
    case idle
    case checking
    case upToDate
    case available
    case failed
}

struct UpdateStatus: Codable, Equatable, Sendable {
    var phase: UpdatePhase = .idle
    var currentVersion: String = UpdateChecker.currentVersion
    var latestVersion: String? = nil
    var releaseURL: String? = nil
    var downloadURL: String? = nil
    var notes: String? = nil
    var error: String? = nil

    var hasUpdate: Bool { phase == .available }

    var resolvedReleaseURL: URL {
        if let releaseURL, let url = URL(string: releaseURL),
           UpdateChecker.isAllowedURL(releaseURL, allowLoopback: false) {
            return url
        }
        return URL(string: UpdateChecker.defaultReleasePageURL)!
    }

    var resolvedDownloadURL: URL {
        if let downloadURL, let url = URL(string: downloadURL),
           UpdateChecker.isAllowedURL(downloadURL, allowLoopback: false) {
            return url
        }
        return resolvedReleaseURL
    }
}

@MainActor
@Observable
final class UpdateState {
    var status = UpdateStatus()
}

struct SemVer: Comparable, Equatable, Sendable {
    let major: UInt32
    let minor: UInt32
    let patch: UInt32
    let prerelease: String

    static func parse(_ raw: String) -> SemVer? {
        var s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if s.hasPrefix("v") || s.hasPrefix("V") {
            s.removeFirst()
        }
        guard !s.isEmpty else { return nil }
        if let plus = s.firstIndex(of: "+") {
            s = String(s[..<plus])
        }
        let core: Substring
        let pre: String
        if let dash = s.firstIndex(of: "-") {
            core = s[..<dash]
            let afterDash = s[s.index(after: dash)...]
            guard !afterDash.isEmpty else { return nil }
            pre = String(afterDash)
        } else {
            core = s[...]
            pre = ""
        }
        let parts = core.split(separator: ".", omittingEmptySubsequences: false)
        guard parts.count >= 2 && parts.count <= 4 else { return nil }
        guard let major = parseUInt32(parts[0]),
              let minor = parseUInt32(parts[1]) else { return nil }
        let patch: UInt32
        if parts.count >= 3 {
            guard let p = parseUInt32(parts[2]) else { return nil }
            patch = p
        } else {
            patch = 0
        }
        return SemVer(major: major, minor: minor, patch: patch, prerelease: pre)
    }

    static func < (lhs: SemVer, rhs: SemVer) -> Bool {
        if lhs.major != rhs.major { return lhs.major < rhs.major }
        if lhs.minor != rhs.minor { return lhs.minor < rhs.minor }
        if lhs.patch != rhs.patch { return lhs.patch < rhs.patch }
        return comparePrerelease(lhs.prerelease, rhs.prerelease) < 0
    }

    private static func parseUInt32(_ token: Substring) -> UInt32? {
        guard !token.isEmpty, token.count <= 9, token.allSatisfy(\.isASCII),
              token.allSatisfy({ $0 >= "0" && $0 <= "9" }) else { return nil }
        return UInt32(token)
    }

    private static func comparePrerelease(_ a: String, _ b: String) -> Int {
        if a.isEmpty && b.isEmpty { return 0 }
        if a.isEmpty { return 1 }  // Stable release > prerelease
        if b.isEmpty { return -1 }

        let partsA = a.split(separator: ".", omittingEmptySubsequences: false)
        let partsB = b.split(separator: ".", omittingEmptySubsequences: false)
        let count = min(partsA.count, partsB.count)
        for i in 0..<count {
            let ta = partsA[i]
            let tb = partsB[i]
            let ua = parseUInt32(ta)
            let ub = parseUInt32(tb)
            if let ua, let ub {
                if ua != ub { return ua < ub ? -1 : 1 }
            } else if ua != nil {
                return -1
            } else if ub != nil {
                return 1
            } else if ta != tb {
                return ta < tb ? -1 : 1
            }
        }
        if partsA.count != partsB.count {
            return partsA.count < partsB.count ? -1 : 1
        }
        return 0
    }
}

enum UpdateChecker {
    static let defaultManifestURL = "https://github.com/TermiQue/luqri/releases/latest/download/latest.json"
    static let defaultReleasePageURL = "https://github.com/TermiQue/luqri/releases/latest"
    static let repositoryURL = "https://github.com/TermiQue/luqri"
    static let issuesURL = "https://github.com/TermiQue/luqri/issues"
    static let autoCheckKey = "autoCheckUpdates"

    static var currentVersion: String {
        (Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String)
            .flatMap { let t = $0.trimmingCharacters(in: .whitespacesAndNewlines); return t.isEmpty ? nil : t }
            ?? "1.0.3"
    }

    static func isAutoCheckEnabled(in defaults: UserDefaults = .standard) -> Bool {
        if defaults.object(forKey: autoCheckKey) == nil { return true }
        return defaults.bool(forKey: autoCheckKey)
    }

    static func setAutoCheckEnabled(_ enabled: Bool, in defaults: UserDefaults = .standard) {
        defaults.set(enabled, forKey: autoCheckKey)
    }

    static var hasDebugURLOverride: Bool {
        let override = ProcessInfo.processInfo.environment["LUQRI_UPDATE_URL"]?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        return !override.isEmpty
    }

    static func isAllowedURL(_ raw: String, allowLoopback: Bool) -> Bool {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        let lower = trimmed.lowercased()
        if lower.hasPrefix("https://"), trimmed.count > 10 { return true }
        if allowLoopback {
            if lower.hasPrefix("http://127.0.0.1:") || lower.hasPrefix("http://127.0.0.1/") ||
                lower.hasPrefix("http://localhost:") || lower.hasPrefix("http://localhost/") {
                return true
            }
        }
        return false
    }

    private struct Manifest: Decodable {
        struct Asset: Decodable {
            let url: String?
        }

        struct MacOSArch: Decodable {
            let dmg: Asset?
            let url: String?
        }

        struct MacOSSection: Decodable {
            let universal: MacOSArch?
            let arm64: MacOSArch?
            let x64: MacOSArch?
            let dmg: Asset?
            let url: String?
        }

        let version: String?
        let releaseUrl: String?
        let notes: String?
        let macos: MacOSSection?
    }

    static func check(currentVersion: String = UpdateChecker.currentVersion, manifestURLOverride: String? = nil) async -> UpdateStatus {
        let envOverride = ProcessInfo.processInfo.environment["LUQRI_UPDATE_URL"]?.trimmingCharacters(in: .whitespacesAndNewlines)
        let rawOverride = manifestURLOverride?.trimmingCharacters(in: .whitespacesAndNewlines)
        let overrideURL = (rawOverride?.isEmpty == false ? rawOverride : (envOverride?.isEmpty == false ? envOverride : nil))
        let allowLoopback = overrideURL != nil
        let targetURLString = overrideURL ?? defaultManifestURL

        var base = UpdateStatus(phase: .failed, currentVersion: currentVersion)
        guard isAllowedURL(targetURLString, allowLoopback: allowLoopback),
              let url = URL(string: targetURLString) else {
            base.error = "更新清单地址无效。"
            return base
        }

        var request = URLRequest(url: url)
        request.httpMethod = "GET"
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        request.setValue("Luqri/\(currentVersion) (macOS)", forHTTPHeaderField: "User-Agent")

        do {
            let (data, statusCode) = try await CloudHTTP.send(request)
            try Task.checkCancellation()
            guard (200..<300).contains(statusCode) else {
                base.error = "检查更新失败（HTTP \(statusCode)）。"
                return base
            }
            return parseManifest(data: data, currentVersion: currentVersion, allowLoopback: allowLoopback)
        } catch is CancellationError {
            return UpdateStatus(phase: .idle, currentVersion: currentVersion)
        } catch {
            base.error = "无法连接更新服务器，请检查网络后重试。"
            return base
        }
    }

    static func parseManifest(data: Data, currentVersion: String, allowLoopback: Bool = false) -> UpdateStatus {
        var result = UpdateStatus(phase: .failed, currentVersion: currentVersion)
        guard let manifest = try? JSONDecoder().decode(Manifest.self, from: data),
              let rawVersion = manifest.version?.trimmingCharacters(in: .whitespacesAndNewlines),
              let remoteVer = SemVer.parse(rawVersion),
              let localVer = SemVer.parse(currentVersion) else {
            result.error = "更新清单格式无效。"
            return result
        }

        let normalizedVersion = rawVersion.hasPrefix("v") || rawVersion.hasPrefix("V")
            ? String(rawVersion.dropFirst())
            : rawVersion
        let releaseURL: String? = manifest.releaseUrl.flatMap { candidate in
            let trimmed = candidate.trimmingCharacters(in: .whitespacesAndNewlines)
            return isAllowedURL(trimmed, allowLoopback: allowLoopback) ? trimmed : nil
        }
        let downloadURL = extractMacOSDownloadURL(from: manifest.macos, allowLoopback: allowLoopback)
        let notes = manifest.notes?.trimmingCharacters(in: .whitespacesAndNewlines)

        result.latestVersion = normalizedVersion
        result.releaseURL = releaseURL ?? defaultReleasePageURL
        result.downloadURL = downloadURL
        result.notes = (notes?.isEmpty == true) ? nil : notes

        if remoteVer > localVer {
            result.phase = .available
        } else {
            result.phase = .upToDate
        }
        return result
    }

    private static func extractMacOSDownloadURL(from section: Manifest.MacOSSection?, allowLoopback: Bool) -> String? {
        guard let section else { return nil }
        #if arch(arm64)
        let preferredArch = section.arm64
        #else
        let preferredArch = section.x64
        #endif
        let candidates: [String?] = [
            section.universal?.dmg?.url,
            section.universal?.url,
            preferredArch?.dmg?.url,
            preferredArch?.url,
            section.dmg?.url,
            section.url
        ]
        for candidate in candidates {
            if let raw = candidate?.trimmingCharacters(in: .whitespacesAndNewlines),
               isAllowedURL(raw, allowLoopback: allowLoopback) {
                return raw
            }
        }
        return nil
    }
}
