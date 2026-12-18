import Foundation
import NaturalLanguage
import Observation
import Translation

enum Language: String, CaseIterable, Identifiable, Codable, Sendable {
    case simplifiedChinese = "zh-Hans"
    case traditionalChinese = "zh-Hant"
    case english = "en"
    case japanese = "ja"
    case korean = "ko"
    case french = "fr"
    case german = "de"
    case spanish = "es"
    case italian = "it"
    case portuguese = "pt"
    case russian = "ru"
    case arabic = "ar"

    var id: Self { self }

    var title: String {
        switch self {
        case .simplifiedChinese: "简体中文"
        case .traditionalChinese: "繁體中文"
        case .english: "英语"
        case .japanese: "日语"
        case .korean: "韩语"
        case .french: "法语"
        case .german: "德语"
        case .spanish: "西班牙语"
        case .italian: "意大利语"
        case .portuguese: "葡萄牙语"
        case .russian: "俄语"
        case .arabic: "阿拉伯语"
        }
    }

    var locale: Locale.Language { Locale.Language(identifier: rawValue) }

    var cloudCode: String { self == .simplifiedChinese ? "zh" : rawValue }

    var isChinese: Bool { self == .simplifiedChinese || self == .traditionalChinese }
}

struct TranslationJob: Sendable {
    let id = UUID()
    let text: String
    let supplier: SupplierConfig
    let source: Language?
    let target: Language

    var supplierID: String { supplier.id }
}

enum TranslationOutput: Equatable {
    case idle, translating, translated(String, language: Language), failed(String)
}

@MainActor
@Observable
final class TranslationModel {
    private enum InputStatus: Equatable {
        case idle, loading, failed(String)
    }

    private struct SourceInput {
        var text = ""
        var hasText = false
        var status = InputStatus.idle
    }

    private let defaults: UserDefaults
    @ObservationIgnored private let translateCloud: (TranslationJob) async throws -> String

    private var input = SourceInput()
    var text: String { input.text }
    var hasText: Bool { input.hasText }
    var source: Language? {
        didSet { if source != oldValue { changeLanguages() } }
    }
    var target: Language? {
        didSet { if target != oldValue { changeLanguages() } }
    }

    @Observable
    fileprivate final class OutputSlot {
        var value = TranslationOutput.idle
    }

    private(set) var suppliers: [SupplierConfig]
    private(set) var credentialFlags: [String: Bool]
    private var enabledIDs: Set<String>
    private var outputs: [String: OutputSlot]
    @ObservationIgnored private var activeJobs: [String: UUID] = [:]
    private(set) var isTranslating = false
    private(set) var appleJob: TranslationJob?
    private(set) var appleSessionRequest: AppleTranslation.SessionRequest?
    private(set) var appleCancelToken = 0
    @ObservationIgnored private var appleTask: Task<Void, Never>?
    @ObservationIgnored private var detectionTask: Task<Void, Never>?
    @ObservationIgnored private var inputTask: Task<Void, Never>?
    @ObservationIgnored private var cloudTasks: [String: Task<Void, Never>] = [:]

    /// Only suppliers with valid credentials (or keyless/built-in) and enabled capability appear in translation selection.
    var configuredTranslationSuppliers: [SupplierConfig] {
        suppliers.filter { $0.isTextTranslationEnabled && isConfigured($0) }
    }

    var enabledSuppliers: [SupplierConfig] {
        configuredTranslationSuppliers.filter { enabledIDs.contains($0.id) }
    }

    /// Only OCR providers whose supplier is added, configured, and enabled appear in OCR selection.
    var availableOCRProviders: [OCRProvider] {
        suppliers.compactMap { supplier in
            guard supplier.isOCREnabled, let ocr = supplier.ocrProvider, isConfigured(supplier) else { return nil }
            return ocr
        }
    }

    /// Only native image translation accounts whose supplier is added, configured, and enabled appear in native mode.
    var availableImageTranslateAccounts: [CloudAccount] {
        suppliers.compactMap { supplier in
            guard supplier.isImageTranslationEnabled, let account = supplier.cloudAccount, isConfigured(supplier) else { return nil }
            return account
        }
    }

    var isLoadingInput: Bool { input.status == .loading }
    var inputError: String? {
        if case .failed(let message) = input.status { return message }
        return nil
    }

    init(defaults: UserDefaults = .standard, translateCloud: @escaping (TranslationJob) async throws -> String) {
        self.defaults = defaults
        self.translateCloud = translateCloud
        let loaded = SupplierStore.load(from: defaults)
        suppliers = loaded.suppliers
        var flags: [String: Bool] = [:]
        flags.reserveCapacity(loaded.suppliers.count)
        for supplier in loaded.suppliers {
            flags[supplier.id] = supplier.hasStoredCredential()
        }
        credentialFlags = flags
        enabledIDs = Set(loaded.enabledIDs)
        outputs = Dictionary(uniqueKeysWithValues: loaded.suppliers.map { ($0.id, OutputSlot()) })
        source = Language(rawValue: defaults.string(forKey: "sourceLanguage") ?? "")
        target = Language(rawValue: defaults.string(forKey: "targetLanguage") ?? "")
    }

    func hasCredential(for supplierID: String) -> Bool {
        credentialFlags[supplierID] ?? false
    }

    func isConfigured(_ supplier: SupplierConfig) -> Bool {
        supplier.isConfigured(hasCredential: hasCredential(for: supplier.id))
    }

    func isEnabled(_ supplierID: String) -> Bool {
        enabledIDs.contains(supplierID)
    }

    func canAdd(_ kind: SupplierKind) -> Bool {
        !kind.isSingleton || !suppliers.contains(where: { $0.kind == kind })
    }

    @discardableResult
    func addSupplier(_ kind: SupplierKind) -> SupplierConfig? {
        guard canAdd(kind) else { return nil }
        let created = SupplierConfig.make(kind, existing: suppliers)
        let hasCred = created.hasStoredCredential()
        suppliers.append(created)
        credentialFlags[created.id] = hasCred
        outputs[created.id] = OutputSlot()
        if created.supportsTextTranslation && created.isConfigured(hasCredential: hasCred) {
            enabledIDs.insert(created.id)
        }
        persistSuppliers()
        return created
    }

    func updateSupplier(_ updated: SupplierConfig, autoEnableIfNewlyConfigured: Bool = false) {
        guard let index = suppliers.firstIndex(where: { $0.id == updated.id }) else { return }
        let wasConfigured = isConfigured(suppliers[index])
        suppliers[index] = updated
        let hasCred = updated.hasStoredCredential()
        credentialFlags[updated.id] = hasCred
        let nowConfigured = updated.isConfigured(hasCredential: hasCred)
        if !nowConfigured {
            enabledIDs.remove(updated.id)
            cancelJob(for: updated.id)
        } else if autoEnableIfNewlyConfigured && !wasConfigured && updated.supportsTextTranslation {
            enabledIDs.insert(updated.id)
        }
        persistSuppliers()
    }

    /// Refreshes cached credential flags from disk, pruning unconfigured selections and returning an OCR fallback if needed.
    @discardableResult
    func refreshCredentials(
        autoEnableIfNewlyConfigured supplierID: String? = nil,
        currentOCR: OCRProvider? = nil
    ) -> OCRProvider? {
        var flags: [String: Bool] = [:]
        flags.reserveCapacity(suppliers.count)
        var changedEnabled = false

        for supplier in suppliers {
            let wasConfigured = isConfigured(supplier)
            let hasCred = supplier.hasStoredCredential()
            flags[supplier.id] = hasCred
            let nowConfigured = supplier.isConfigured(hasCredential: hasCred)
            if !nowConfigured {
                if enabledIDs.remove(supplier.id) != nil { changedEnabled = true }
                cancelJob(for: supplier.id)
            } else if supplier.id == supplierID && !wasConfigured && supplier.supportsTextTranslation {
                if enabledIDs.insert(supplier.id).inserted { changedEnabled = true }
            }
        }
        credentialFlags = flags
        if changedEnabled { persistSuppliers() }

        if let currentOCR, !availableOCRProviders.contains(currentOCR) {
            return availableOCRProviders.first ?? .appleVision
        }
        return nil
    }

    /// Removes a user-added supplier, cleans up stored secrets, and returns a fallback OCR provider if needed.
    @discardableResult
    func removeSupplier(id: String, currentOCR: OCRProvider) -> (removedAccount: CloudAccount?, fallbackOCR: OCRProvider?) {
        guard let index = suppliers.firstIndex(where: { $0.id == id }), suppliers[index].canDelete else {
            return (nil, nil)
        }
        let removed = suppliers.remove(at: index)
        cancelJob(for: id)
        enabledIDs.remove(id)
        credentialFlags.removeValue(forKey: id)
        outputs.removeValue(forKey: id)
        persistSuppliers()

        if let account = removed.cloudAccount {
            try? CloudCredentials.remove(from: account.file)
        } else if removed.kind == .openAICompatible {
            try? SupplierAPIKey.remove(for: removed.id)
        }

        let fallbackOCR: OCRProvider?
        if let ocr = removed.ocrProvider, ocr == currentOCR {
            fallbackOCR = availableOCRProviders.first ?? .appleVision
        } else {
            fallbackOCR = nil
        }
        return (removed.cloudAccount, fallbackOCR)
    }

    func supplier(for account: CloudAccount) -> SupplierConfig? {
        suppliers.first { $0.cloudAccount == account }
    }

    func resetCapabilities(for account: CloudAccount) {
        guard let index = suppliers.firstIndex(where: { $0.cloudAccount == account }) else { return }
        guard suppliers[index].capabilities != ProviderCapabilities() else { return }
        suppliers[index].capabilities = ProviderCapabilities()
        persistSuppliers()
    }

    @discardableResult
    func applyCapabilities(
        _ capabilities: ProviderCapabilities,
        for account: CloudAccount,
        autoEnableOnFirstConfig: Bool,
        currentOCR: OCRProvider
    ) -> OCRProvider? {
        guard let index = suppliers.firstIndex(where: { $0.cloudAccount == account }) else { return nil }
        suppliers[index].capabilities = capabilities
        let supplierID = suppliers[index].id

        if capabilities.textTranslate.service == .disabled {
            enabledIDs.remove(supplierID)
            cancelJob(for: supplierID)
        } else if autoEnableOnFirstConfig,
                  capabilities.textTranslate.service == .enabled,
                  isConfigured(suppliers[index]) {
            enabledIDs.insert(supplierID)
            if outputs[supplierID] == nil { outputs[supplierID] = OutputSlot() }
        }
        persistSuppliers()

        if capabilities.ocr.service == .disabled,
           suppliers[index].ocrProvider == currentOCR {
            return availableOCRProviders.first ?? .appleVision
        }
        return nil
    }

    func setEnabled(_ enabled: Bool, for supplierID: String) {
        guard let supplier = suppliers.first(where: { $0.id == supplierID }),
              enabledIDs.contains(supplierID) != enabled else { return }
        if enabled {
            guard supplier.isTextTranslationEnabled, isConfigured(supplier) else { return }
            enabledIDs.insert(supplierID)
            if outputs[supplierID] == nil { outputs[supplierID] = OutputSlot() }
        } else {
            enabledIDs.remove(supplierID)
            cancelJob(for: supplierID)
        }
        persistSuppliers()
    }

    func output(for supplierID: String) -> TranslationOutput {
        outputs[supplierID]?.value ?? .idle
    }

    func begin(with input: String) {
        edit(input)
        translate()
    }

    func loadInput(_ load: @escaping () async throws -> String) {
        inputTask?.cancel()
        inputTask = nil
        input.status = .loading
        inputTask = Task(priority: .userInitiated) { [weak self] in
            do {
                try Task.checkCancellation()
                let input = try await load()
                guard let self, !Task.isCancelled else { return }
                self.inputTask = nil
                if self.text == input { self.input.status = .idle }
                self.begin(with: input)
            } catch {
                guard let self, !Task.isCancelled else { return }
                self.inputTask = nil
                let message = (error as? LocalizedError)?.errorDescription ?? "无法读取原文，请重试。"
                self.input.status = error is CancellationError ? .idle : .failed(message)
            }
        }
    }

    func translate() {
        let active = enabledSuppliers
        guard !active.isEmpty,
              !isTranslating || !active.allSatisfy({ output(for: $0.id) != .idle }) else { return }
        guard hasText, let range = CloudText.trimmedRange(in: text[...]) else { return }
        let input = range == text.startIndex..<text.endIndex ? text : String(text[range])
        clearResults()
        isTranslating = true
        for supplier in active {
            slot(for: supplier.id).value = .translating
        }
        if let target {
            startJobs(input, destination: target)
        } else if let source {
            startJobs(input, destination: source.isChinese ? .english : .simplifiedChinese)
        } else {
            detectionTask = Task(priority: .userInitiated) { [weak self] in
                guard !Task.isCancelled else { return }
                let destination = await Self.automaticTarget(for: input)
                guard let self, !Task.isCancelled else { return }
                self.detectionTask = nil
                self.startJobs(input, destination: destination)
            }
        }
    }

    private func startJobs(_ input: String, destination: Language) {
        for supplier in enabledSuppliers where output(for: supplier.id) == .translating {
            if supplier.kind == .apple {
                if source == destination {
                    slot(for: supplier.id).value = .failed("原文和译文语言相同，请选择其他语言。")
                    continue
                }
                if source?.isChinese == true && destination.isChinese {
                    slot(for: supplier.id).value = .failed("Apple 翻译暂不支持简繁体中文互译，请更换原文语言或译文语言，或使用其他翻译服务。")
                    continue
                }
            }
            let job = TranslationJob(text: input, supplier: supplier, source: source, target: destination)
            activeJobs[supplier.id] = job.id
            if supplier.kind == .apple {
                startAppleJob(job)
                continue
            }
            cloudTasks[supplier.id] = Task { [weak self] in
                guard let translateCloud = self?.translateCloud else { return }
                do {
                    let translation = try await translateCloud(job)
                    self?.finish(job, with: .success(translation))
                } catch {
                    self?.finish(job, with: .failure(error))
                }
            }
        }
        if activeJobs.isEmpty { isTranslating = false }
    }

    private func startAppleJob(_ job: TranslationJob) {
        appleTask?.cancel()
        appleTask = nil
        appleJob = job
        appleSessionRequest = nil

        appleTask = Task(priority: .userInitiated) { [weak self] in
            guard let self else { return }
            let plan = await AppleTranslation.resolvePlan(
                sampleText: job.text,
                source: job.source,
                target: job.target
            )
            guard !Task.isCancelled, self.activeJobs[job.supplierID] == job.id else { return }

            switch plan {
            case .unsupported(let message):
                self.finish(job, with: .failure(CloudFailure(message)))
            case .direct(let installedSource, let targetLocale):
                #if compiler(>=6.2)
                if #available(macOS 26.0, *) {
                    do {
                        let translated = try await AppleTranslation.translateDirect(
                            text: job.text,
                            installedSource: installedSource,
                            target: targetLocale
                        )
                        guard !Task.isCancelled, self.activeJobs[job.supplierID] == job.id else { return }
                        self.finish(job, with: .success(translated))
                    } catch is CancellationError {
                        return
                    } catch where AppleTranslation.isNotInstalledError(error) {
                        guard !Task.isCancelled, self.activeJobs[job.supplierID] == job.id else { return }
                        self.appleTask = nil
                        self.appleSessionRequest = AppleTranslation.SessionRequest(
                            id: job.id,
                            source: installedSource,
                            target: targetLocale
                        )
                    } catch {
                        guard !Task.isCancelled, self.activeJobs[job.supplierID] == job.id else { return }
                        self.finish(job, with: .failure(error))
                    }
                    return
                }
                #endif
                self.appleTask = nil
                self.appleSessionRequest = AppleTranslation.SessionRequest(
                    id: job.id,
                    source: installedSource,
                    target: targetLocale
                )
            case .sessionTask(let resolvedSource, let targetLocale):
                self.appleTask = nil
                self.appleSessionRequest = AppleTranslation.SessionRequest(
                    id: job.id,
                    source: resolvedSource,
                    target: targetLocale
                )
            }
        }
    }

    func runAppleSession(jobID: UUID, session: TranslationSession) async {
        guard let job = appleJob, job.id == jobID, !Task.isCancelled else { return }
        await executeAppleSession(for: job, session: session)
    }

    private func executeAppleSession(for job: TranslationJob, session: TranslationSession) async {
        guard appleJob?.id == job.id, !Task.isCancelled else { return }
        do {
            let translated = try await AppleTranslation.translateText(job.text, using: session)
            guard !Task.isCancelled else { return }
            finish(job, with: .success(translated))
        } catch is CancellationError {
            return
        } catch {
            finish(job, with: .failure(error))
        }
    }

    nonisolated func appleAction(for job: TranslationJob) -> @MainActor (TranslationSession) async -> Void {
        { session in
            await self.executeAppleSession(for: job, session: session)
        }
    }

    func edit(_ input: String) {
        guard text != input else { return }
        inputTask?.cancel()
        inputTask = nil
        clearResults()
        self.input = SourceInput(text: input, hasText: input.hasNonWhitespace)
    }

    func reset() {
        if text.isEmpty {
            inputTask?.cancel()
            inputTask = nil
            if input.status != .idle { input.status = .idle }
        } else {
            edit("")
        }
    }

    private func slot(for supplierID: String) -> OutputSlot {
        if let existing = outputs[supplierID] { return existing }
        let created = OutputSlot()
        outputs[supplierID] = created
        return created
    }

    private func cancelJob(for supplierID: String) {
        activeJobs[supplierID] = nil
        if appleJob?.supplierID == supplierID {
            cancelAppleTranslation()
        }
        outputs[supplierID]?.value = .idle
        cloudTasks.removeValue(forKey: supplierID)?.cancel()
        if !outputs.values.contains(where: { $0.value == .translating }) {
            detectionTask?.cancel()
            detectionTask = nil
            isTranslating = false
        }
    }

    private func cancelAppleTranslation() {
        appleTask?.cancel()
        appleTask = nil
        let hadActiveSession = appleSessionRequest != nil || appleJob != nil
        appleJob = nil
        appleSessionRequest = nil
        if hadActiveSession {
            appleCancelToken &+= 1
        }
    }

    private func persistSuppliers() {
        let orderedEnabled = suppliers.map(\.id).filter(enabledIDs.contains)
        SupplierStore.save(suppliers: suppliers, enabledIDs: orderedEnabled, to: defaults)
    }

    nonisolated static func automaticTarget(for input: String) async -> Language {
        let sample = String(input.prefix(512))
        let bytes = sample.utf8
        if bytes.count <= 16, bytes.allSatisfy({ $0 < 128 }), sample.containsASCIILetter {
            return .simplifiedChinese
        }
        let detected = NLLanguageRecognizer.dominantLanguage(for: sample)
        if detected == .simplifiedChinese || detected == .traditionalChinese { return .english }
        if detected == nil, sample.containsHan {
            return .english
        }
        return .simplifiedChinese
    }

    private func changeLanguages() {
        defaults.set(source?.rawValue, forKey: "sourceLanguage")
        defaults.set(target?.rawValue, forKey: "targetLanguage")
        clearResults()
    }

    private func clearResults() {
        detectionTask?.cancel()
        detectionTask = nil
        activeJobs.removeAll()
        if isTranslating { isTranslating = false }
        cancelAppleTranslation()
        for task in cloudTasks.values { task.cancel() }
        cloudTasks.removeAll()
        for slot in outputs.values where slot.value != .idle { slot.value = .idle }
    }

    private func finish(_ job: TranslationJob, with outcome: Result<String, any Error>) {
        guard activeJobs[job.supplierID] == job.id else { return }
        activeJobs[job.supplierID] = nil
        if activeJobs.isEmpty { isTranslating = false }
        if job.supplier.kind == .apple {
            appleTask = nil
            appleJob = nil
            appleSessionRequest = nil
        }
        cloudTasks[job.supplierID] = nil
        switch outcome {
        case .success(let translation):
            slot(for: job.supplierID).value = .translated(translation, language: job.target)
        case .failure(let error):
            slot(for: job.supplierID).value = .failed(Self.message(for: error))
        }
    }

    static func message(for error: any Error) -> String {
        AppleTranslation.errorMessage(for: error)
    }
}

extension String {
    var hasNonWhitespace: Bool {
        for scalar in unicodeScalars {
            let value = scalar.value
            if value < 128 {
                if value != 0x20 && value != 0x09 && value != 0x0A && value != 0x0D && value != 0x0B && value != 0x0C {
                    return true
                }
            } else if !CloudText.whitespacesAndNewlines.contains(scalar) {
                return true
            }
        }
        return false
    }

    var containsASCIILetter: Bool {
        utf8.contains { ($0 >= 65 && $0 <= 90) || ($0 >= 97 && $0 <= 122) }
    }

    var containsHan: Bool {
        unicodeScalars.contains { scalar in
            switch scalar.value {
            case 0x3400...0x4DBF, 0x4E00...0x9FFF, 0xF900...0xFAFF, 0x20000...0x323AF: true
            default: false
            }
        }
    }
}
