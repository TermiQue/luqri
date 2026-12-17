import Foundation

enum CapabilityState: Int, Codable, Equatable, Hashable, Sendable {
    case unknown = 0
    case enabled = 1
    case disabled = 2
}

struct CapabilityCheckItem: Codable, Equatable, Hashable, Sendable {
    var service: CapabilityState = .unknown
    var usage: CapabilityState = .unknown
    var detail: String = ""
    var used: Decimal? = nil
    var checkedAt: Date? = nil
    var note: String? = nil
}

struct ProviderCapabilities: Codable, Equatable, Hashable, Sendable {
    var textTranslate = CapabilityCheckItem()
    var ocr = CapabilityCheckItem()
    var imageTranslate = CapabilityCheckItem()
    var hasChecked: Bool = false
    var checkedAt: Date? = nil
}

enum ImageTranslateMode: String, CaseIterable, Identifiable, Codable, Sendable {
    case stitched
    case native

    var id: Self { self }

    var title: String {
        switch self {
        case .stitched: "拼接"
        case .native: "原生"
        }
    }

    var subtitle: String {
        switch self {
        case .stitched: "本地 OCR 识别并重绘原图"
        case .native: "云端直接返回译后图片"
        }
    }
}

struct ImageTranslatePreferences: Equatable, Codable, Sendable {
    static let modeKey = "imageTranslateMode"
    static let providerKey = "imageTranslateProvider"
    static let showOriginalKey = "imageTranslateShowOriginal"
    static let stitchOCRProviderKey = "imageStitchOCRProvider"
    static let stitchTranslationIDKey = "imageStitchTranslationID"

    var mode: ImageTranslateMode = .stitched
    var nativeProvider: CloudAccount = .aliyun
    var showOriginal: Bool = false
    var stitchOCRProvider: OCRProvider = .appleVision
    var stitchTranslationID: String = ""

    static func load(from defaults: UserDefaults = .standard) -> Self {
        var prefs = Self()
        if let rawMode = defaults.string(forKey: modeKey), let mode = ImageTranslateMode(rawValue: rawMode) {
            prefs.mode = mode
        }
        if let rawProvider = defaults.string(forKey: providerKey), let account = CloudAccount(rawValue: rawProvider) {
            prefs.nativeProvider = account
        }
        prefs.showOriginal = defaults.bool(forKey: showOriginalKey)
        if let rawOCR = defaults.string(forKey: stitchOCRProviderKey), let ocr = OCRProvider(rawValue: rawOCR) {
            prefs.stitchOCRProvider = ocr
        }
        prefs.stitchTranslationID = defaults.string(forKey: stitchTranslationIDKey) ?? ""
        return prefs
    }

    func save(to defaults: UserDefaults = .standard) {
        defaults.set(mode.rawValue, forKey: Self.modeKey)
        defaults.set(nativeProvider.rawValue, forKey: Self.providerKey)
        defaults.set(showOriginal, forKey: Self.showOriginalKey)
        defaults.set(stitchOCRProvider.rawValue, forKey: Self.stitchOCRProviderKey)
        if stitchTranslationID.isEmpty {
            defaults.removeObject(forKey: Self.stitchTranslationIDKey)
        } else {
            defaults.set(stitchTranslationID, forKey: Self.stitchTranslationIDKey)
        }
    }

    func activeNativeProvider(available: [CloudAccount]) -> CloudAccount? {
        guard !available.isEmpty else { return nil }
        return available.contains(nativeProvider) ? nativeProvider : available.first
    }

    func activeStitchOCRProvider(available: [OCRProvider], fallback: OCRProvider) -> OCRProvider {
        if available.contains(stitchOCRProvider) { return stitchOCRProvider }
        if available.contains(fallback) { return fallback }
        return available.first ?? .appleVision
    }

    func activeStitchTranslationSupplier(
        configured: [SupplierConfig], enabled: [SupplierConfig]
    ) -> SupplierConfig? {
        guard !configured.isEmpty else { return nil }
        if !stitchTranslationID.isEmpty, let matched = configured.first(where: { $0.id == stitchTranslationID }) {
            return matched
        }
        return enabled.first ?? configured.first
    }
}

enum SupplierKind: String, CaseIterable, Codable, Identifiable, Sendable {
    case apple
    case bilibili
    case openAICompatible
    case google
    case edge
    case volcengine
    case aliyun

    var id: Self { self }

    /// Catalog of user-addable suppliers in the "+ 添加供应商" menu.
    static let addableCatalog: [SupplierKind] = [
        .openAICompatible, .bilibili, .google, .edge, .volcengine, .aliyun
    ]

    var defaultName: String {
        switch self {
        case .apple: "Apple"
        case .bilibili: "bilibili"
        case .openAICompatible: "OpenAI 兼容"
        case .google: "Google 翻译"
        case .edge: "Edge 翻译"
        case .volcengine: "火山引擎"
        case .aliyun: "阿里云"
        }
    }

    var iconName: String {
        switch self {
        case .apple: "languages"
        case .bilibili: "tv"
        case .openAICompatible: "sparkles"
        case .google: "globe"
        case .edge: "compass"
        case .volcengine: "flame"
        case .aliyun: "languages"
        }
    }

    var isSingleton: Bool { self != .openAICompatible }
    var isBuiltInDefault: Bool { self == .apple }
    var canDelete: Bool { self != .apple }
    var isExpandable: Bool { self != .apple }
    var supportsTextTranslation: Bool { true }
    var supportsOCR: Bool { self == .apple || self == .volcengine || self == .aliyun }
    var supportsImageTranslation: Bool { self == .volcengine || self == .aliyun }

    var translationMeter: CloudMeter? {
        switch self {
        case .volcengine: .volcengineTranslation
        case .aliyun: .aliyunTranslation
        default: nil
        }
    }

    var imageTranslationMeter: CloudMeter? {
        switch self {
        case .volcengine: .volcengineImageTranslation
        case .aliyun: .aliyunImageTranslation
        default: nil
        }
    }

    var ocrProvider: OCRProvider? {
        switch self {
        case .apple: .appleVision
        case .volcengine: .volcengine
        case .aliyun: .aliyun
        default: nil
        }
    }

    var cloudAccount: CloudAccount? {
        switch self {
        case .volcengine: .volcengine
        case .aliyun: .aliyun
        default: nil
        }
    }
}

struct SupplierConfig: Codable, Equatable, Hashable, Identifiable, Sendable {
    static let appleID = "apple"
    static let bilibiliID = "bilibili"
    static let googleID = "google"
    static let edgeID = "edge"
    static let volcengineID = "volcengine"
    static let aliyunID = "aliyun"

    static let bilibiliBaseURL = "https://index-translate.bilibili.com/v1"
    static let bilibiliModel = "Index-Translate-35B-A3B"
    static let bilibiliUserAgent = "Index-Translate-Client/1.0"

    let id: String
    let kind: SupplierKind
    var name: String
    var baseURL: String
    var model: String
    var allowKeyless: Bool
    var userAgent: String
    var capabilities: ProviderCapabilities

    private enum CodingKeys: String, CodingKey {
        case id, kind, name, baseURL, model, allowKeyless, userAgent, capabilities
    }

    init(
        id: String,
        kind: SupplierKind,
        name: String,
        baseURL: String = "",
        model: String = "",
        allowKeyless: Bool = false,
        userAgent: String = "",
        capabilities: ProviderCapabilities = ProviderCapabilities()
    ) {
        self.id = id
        self.kind = kind
        self.name = name
        self.baseURL = baseURL
        self.model = model
        self.allowKeyless = allowKeyless
        self.userAgent = userAgent
        self.capabilities = capabilities
    }

    init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        id = try container.decode(String.self, forKey: .id)
        kind = try container.decode(SupplierKind.self, forKey: .kind)
        name = try container.decode(String.self, forKey: .name)
        baseURL = try container.decodeIfPresent(String.self, forKey: .baseURL) ?? ""
        model = try container.decodeIfPresent(String.self, forKey: .model) ?? ""
        allowKeyless = try container.decodeIfPresent(Bool.self, forKey: .allowKeyless) ?? false
        userAgent = try container.decodeIfPresent(String.self, forKey: .userAgent) ?? ""
        if kind.cloudAccount != nil {
            capabilities = try container.decodeIfPresent(ProviderCapabilities.self, forKey: .capabilities) ?? ProviderCapabilities()
        } else {
            capabilities = ProviderCapabilities()
        }
    }

    func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encode(id, forKey: .id)
        try container.encode(kind, forKey: .kind)
        try container.encode(name, forKey: .name)
        try container.encode(baseURL, forKey: .baseURL)
        try container.encode(model, forKey: .model)
        try container.encode(allowKeyless, forKey: .allowKeyless)
        try container.encode(userAgent, forKey: .userAgent)
        if kind.cloudAccount != nil && capabilities.hasChecked {
            try container.encode(capabilities, forKey: .capabilities)
        }
    }

    var displayTitle: String {
        let trimmed = name.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? kind.defaultName : trimmed
    }

    var cardTitle: String {
        kind == .apple ? "Apple 翻译" : displayTitle
    }

    var settingsTitle: String {
        kind == .apple ? "Apple" : displayTitle
    }

    var iconName: String { kind.iconName }
    var isBuiltInDefault: Bool { kind.isBuiltInDefault }
    var canDelete: Bool { kind.canDelete }
    var isExpandable: Bool { kind.isExpandable }
    var supportsTextTranslation: Bool { kind.supportsTextTranslation }
    var supportsOCR: Bool { kind.supportsOCR }
    var supportsImageTranslation: Bool { kind.supportsImageTranslation }
    var translationMeter: CloudMeter? { kind.translationMeter }
    var imageTranslationMeter: CloudMeter? { kind.imageTranslationMeter }
    var ocrProvider: OCRProvider? { kind.ocrProvider }
    var cloudAccount: CloudAccount? { kind.cloudAccount }

    var isTextTranslationEnabled: Bool {
        guard supportsTextTranslation else { return false }
        if cloudAccount != nil, capabilities.hasChecked, capabilities.textTranslate.service == .disabled {
            return false
        }
        return true
    }

    var isOCREnabled: Bool {
        guard supportsOCR else { return false }
        if cloudAccount != nil, capabilities.hasChecked, capabilities.ocr.service == .disabled {
            return false
        }
        return true
    }

    var isImageTranslationEnabled: Bool {
        guard supportsImageTranslation else { return false }
        if cloudAccount != nil, capabilities.hasChecked, capabilities.imageTranslate.service == .disabled {
            return false
        }
        return true
    }

    static func apple() -> Self {
        SupplierConfig(id: appleID, kind: .apple, name: SupplierKind.apple.defaultName, allowKeyless: true)
    }

    static func bilibili() -> Self {
        SupplierConfig(
            id: bilibiliID,
            kind: .bilibili,
            name: SupplierKind.bilibili.defaultName,
            baseURL: bilibiliBaseURL,
            model: bilibiliModel,
            allowKeyless: true,
            userAgent: bilibiliUserAgent
        )
    }

    static func google() -> Self {
        SupplierConfig(id: googleID, kind: .google, name: SupplierKind.google.defaultName, allowKeyless: true)
    }

    static func edge() -> Self {
        SupplierConfig(id: edgeID, kind: .edge, name: SupplierKind.edge.defaultName, allowKeyless: true)
    }

    static func volcengine() -> Self {
        SupplierConfig(id: volcengineID, kind: .volcengine, name: SupplierKind.volcengine.defaultName)
    }

    static func aliyun() -> Self {
        SupplierConfig(id: aliyunID, kind: .aliyun, name: SupplierKind.aliyun.defaultName)
    }

    static func openAICompatible(existing: [SupplierConfig]) -> Self {
        let count = existing.filter { $0.kind == .openAICompatible }.count
        let label = count == 0 ? SupplierKind.openAICompatible.defaultName : "\(SupplierKind.openAICompatible.defaultName) \(count + 1)"
        let token = UUID().uuidString.replacingOccurrences(of: "-", with: "").prefix(8).lowercased()
        return SupplierConfig(
            id: "openai-\(token)",
            kind: .openAICompatible,
            name: label,
            baseURL: "",
            model: "",
            allowKeyless: false,
            userAgent: ""
        )
    }

    static func make(_ kind: SupplierKind, existing: [SupplierConfig]) -> Self {
        switch kind {
        case .apple: apple()
        case .bilibili: bilibili()
        case .google: google()
        case .edge: edge()
        case .volcengine: volcengine()
        case .aliyun: aliyun()
        case .openAICompatible: openAICompatible(existing: existing)
        }
    }

    func hasStoredCredential() -> Bool {
        switch kind {
        case .openAICompatible:
            return SupplierAPIKey.exists(for: id)
        case .volcengine, .aliyun:
            guard let account = cloudAccount else { return false }
            return (try? CloudCredentials.load(from: account.file)) != nil
        default:
            return false
        }
    }

    func isConfigured(hasCredential: Bool) -> Bool {
        switch kind {
        case .apple, .bilibili, .google, .edge:
            return true
        case .openAICompatible:
            return allowKeyless || hasCredential
        case .volcengine, .aliyun:
            return hasCredential
        }
    }

    func statusLabel(hasCredential: Bool) -> String {
        switch kind {
        case .apple:
            return "默认"
        case .bilibili, .google, .edge:
            return "免费"
        case .openAICompatible:
            if hasCredential { return "已配置密钥" }
            return allowKeyless ? "免费" : "未配置密钥"
        case .volcengine, .aliyun:
            return hasCredential ? "已配置密钥" : "未配置密钥"
        }
    }
}

enum SupplierAPIKey {
    static func fileURL(for supplierID: String) -> URL {
        let safe = supplierID.unicodeScalars.map { scalar -> Character in
            let v = scalar.value
            if (0x30...0x39).contains(v) || (0x41...0x5A).contains(v) || (0x61...0x7A).contains(v) || v == 0x2D || v == 0x5F {
                return Character(scalar)
            }
            return "_"
        }
        return CloudCredentials.directory.appendingPathComponent("key-\(String(safe)).txt")
    }

    static func load(for supplierID: String) throws -> String? {
        let url = fileURL(for: supplierID)
        do {
            let data = try Data(contentsOf: url)
            let key = String(decoding: data, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
            return key.isEmpty ? nil : key
        } catch CocoaError.fileReadNoSuchFile {
            return nil
        }
    }

    static func exists(for supplierID: String) -> Bool {
        (try? load(for: supplierID)) != nil
    }

    static func save(_ key: String, for supplierID: String) throws {
        let trimmed = key.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            try remove(for: supplierID)
            return
        }
        try CloudCredentials.write(Data(trimmed.utf8), to: fileURL(for: supplierID))
    }

    static func remove(for supplierID: String) throws {
        try CloudCredentials.remove(from: fileURL(for: supplierID))
    }
}

enum SupplierStore {
    static let suppliersKey = "suppliers"
    static let enabledSupplierIDsKey = "enabledSupplierIDs"
    private static let legacyEnabledProvidersKey = "enabledTranslationProviders"
    private static let legacyProviderKey = "provider"

    static func load(from defaults: UserDefaults = .standard) -> (suppliers: [SupplierConfig], enabledIDs: [String]) {
        if let data = defaults.data(forKey: suppliersKey),
           let decoded = try? JSONDecoder().decode([SupplierConfig].self, from: data) {
            let normalized = ensureBuiltIns(decoded)
            let validIDs = Set(normalized.map(\.id))
            let enabled: [String]
            if let savedEnabled = defaults.stringArray(forKey: enabledSupplierIDsKey) {
                enabled = savedEnabled.filter(validIDs.contains)
            } else {
                enabled = [SupplierConfig.appleID]
            }
            return (normalized, enabled)
        }

        // First-time migration from legacy fixed-provider preferences.
        var migrated: [SupplierConfig] = [.apple()]
        let legacyEnabled: [String]
        if let enabled = defaults.stringArray(forKey: legacyEnabledProvidersKey) {
            legacyEnabled = enabled
        } else if let single = defaults.string(forKey: legacyProviderKey), !single.isEmpty {
            legacyEnabled = [single]
        } else {
            legacyEnabled = [SupplierConfig.appleID]
        }
        let legacyOCR = OCRProvider.selected(in: defaults)
        let hasVolcCreds = (try? CloudCredentials.load(from: CloudAccount.volcengine.file)) != nil
        let hasAliyunCreds = (try? CloudCredentials.load(from: CloudAccount.aliyun.file)) != nil

        if legacyEnabled.contains("volcengine") || legacyOCR == .volcengine || hasVolcCreds {
            migrated.append(.volcengine())
        }
        if legacyEnabled.contains("aliyun") || legacyOCR == .aliyun || hasAliyunCreds {
            migrated.append(.aliyun())
        }

        let validIDs = Set(migrated.map(\.id))
        let enabledIDs = legacyEnabled.filter(validIDs.contains)
        return (migrated, enabledIDs)
    }

    static func save(suppliers: [SupplierConfig], enabledIDs: [String], to defaults: UserDefaults = .standard) {
        let normalized = ensureBuiltIns(suppliers)
        if let data = try? JSONEncoder().encode(normalized) {
            defaults.set(data, forKey: suppliersKey)
        }
        let validIDs = Set(normalized.map(\.id))
        let ordered = normalized.map(\.id).filter { enabledIDs.contains($0) && validIDs.contains($0) }
        defaults.set(ordered, forKey: enabledSupplierIDsKey)
    }

    static func ensureBuiltIns(_ suppliers: [SupplierConfig]) -> [SupplierConfig] {
        var result: [SupplierConfig] = []
        var seenIDs = Set<String>()
        var seenSingletons = Set<SupplierKind>()

        // Built-in Apple supplier is always pinned first and non-deletable.
        result.append(.apple())
        seenIDs.insert(SupplierConfig.appleID)
        seenSingletons.insert(.apple)

        for var supplier in suppliers {
            if supplier.kind == .apple { continue }
            if supplier.kind.isSingleton {
                guard seenSingletons.insert(supplier.kind).inserted else { continue }
            }
            guard !supplier.id.isEmpty, seenIDs.insert(supplier.id).inserted else { continue }
            if supplier.kind == .bilibili {
                supplier.baseURL = SupplierConfig.bilibiliBaseURL
                supplier.model = SupplierConfig.bilibiliModel
                supplier.allowKeyless = true
                supplier.userAgent = SupplierConfig.bilibiliUserAgent
            }
            result.append(supplier)
        }
        return result
    }
}
