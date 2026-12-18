import Foundation
import NaturalLanguage
import SwiftUI
import Translation

/// Apple Translation engine aligned with Apple's Translation framework guidance:
/// - Preflights language availability with `LanguageAvailability` before launching a session.
/// - Uses `TranslationSession(installedSource:target:)` on macOS 26+ when language assets are already installed,
///   falling back seamlessly to SwiftUI `.translationTask(configuration)` (with `canRequestDownloads == true`)
///   when downloads are required or on macOS 15.
/// - Propagates task cancellation directly to `TranslationSession.cancel()` on macOS 26+ without retaining
///   a session outside its task scope.
/// - Batches multi-line text with `session.translations(from:)` and `clientIdentifier` mapping to preserve
///   exact line breaks and improve throughput on Apple Silicon.
/// - Infers likely source languages for short auto-detected text when Apple's automatic language identifier
///   throws `.unableToIdentifyLanguage` (Apple recommends 20+ chars for automatic identification).
enum AppleTranslation {
    private static let batchChunkSize = 64

    enum Plan: Sendable, Equatable {
        case direct(source: Locale.Language, target: Locale.Language)
        case sessionTask(source: Locale.Language?, target: Locale.Language)
        case unsupported(String)
    }

    struct SessionRequest: Equatable, Sendable {
        let id: UUID
        let source: Locale.Language?
        let target: Locale.Language
    }

    struct LineSegment: Equatable, Sendable {
        let leadingWhitespace: String
        let core: String
        let trailingWhitespace: String
        let separator: String

        var isTranslatable: Bool { !core.isEmpty }
    }

    // MARK: - Availability Preflight & Source Inference

    static func resolvePlan(
        sampleText: String,
        source: Language?,
        target: Language
    ) async -> Plan {
        let availability = LanguageAvailability()
        let targetLocale = target.locale

        if let source {
            if source == target {
                return .unsupported("原文和译文语言相同，请选择其他语言。")
            }
            if source.isChinese && target.isChinese {
                return .unsupported("Apple 翻译暂不支持简繁体中文互译，请更换原文语言或译文语言，或使用其他翻译服务。")
            }
            let status = await availability.status(from: source.locale, to: targetLocale)
            return plan(for: status, source: source.locale, target: targetLocale)
        }

        let sample = String(sampleText.prefix(1024))
        do {
            let status = try await availability.status(for: sample, to: targetLocale)
            switch status {
            case .installed:
                #if compiler(>=6.2)
                if #available(macOS 26.0, *),
                   let inferred = await inferSourceLanguage(for: sample, target: target, availability: availability),
                   !isSameLanguage(inferred, targetLocale),
                   await availability.status(from: inferred, to: targetLocale) == .installed {
                    return .direct(source: inferred, target: targetLocale)
                }
                #endif
                return .sessionTask(source: nil, target: targetLocale)
            case .supported:
                return .sessionTask(source: nil, target: targetLocale)
            case .unsupported:
                if let inferred = await inferSourceLanguage(for: sample, target: target, availability: availability) {
                    if isSameLanguage(inferred, targetLocale) {
                        return .unsupported("原文和译文语言相同，请选择其他语言。")
                    }
                    if isChineseLocale(inferred) && target.isChinese {
                        return .unsupported("Apple 翻译暂不支持简繁体中文互译，请更换原文语言或译文语言，或使用其他翻译服务。")
                    }
                }
                return .unsupported("Apple 翻译暂不支持当前语言组合，请更换原文语言或译文语言。")
            @unknown default:
                return .sessionTask(source: nil, target: targetLocale)
            }
        } catch TranslationError.unableToIdentifyLanguage {
            guard let inferred = await inferSourceLanguage(for: sample, target: target, availability: availability) else {
                return .unsupported("无法识别原文语言，请手动选择原文语言。")
            }
            if isSameLanguage(inferred, targetLocale) {
                return .unsupported("原文和译文语言相同，请选择其他语言。")
            }
            if isChineseLocale(inferred) && target.isChinese {
                return .unsupported("Apple 翻译暂不支持简繁体中文互译，请更换原文语言或译文语言，或使用其他翻译服务。")
            }
            let status = await availability.status(from: inferred, to: targetLocale)
            return plan(for: status, source: inferred, target: targetLocale)
        } catch {
            return .unsupported(errorMessage(for: error))
        }
    }

    private static func plan(
        for status: LanguageAvailability.Status,
        source: Locale.Language,
        target: Locale.Language
    ) -> Plan {
        switch status {
        case .installed:
            #if compiler(>=6.2)
            if #available(macOS 26.0, *) {
                return .direct(source: source, target: target)
            }
            #endif
            return .sessionTask(source: source, target: target)
        case .supported:
            return .sessionTask(source: source, target: target)
        case .unsupported:
            return .unsupported("Apple 翻译暂不支持当前语言组合，请更换原文语言或译文语言。")
        @unknown default:
            return .sessionTask(source: source, target: target)
        }
    }

    static func inferSourceLanguage(
        for text: String,
        target: Language,
        availability: LanguageAvailability = LanguageAvailability()
    ) async -> Locale.Language? {
        let supported = await availability.supportedLanguages
        guard let candidate = inferSourceLanguageSync(for: text, target: target, supportedLanguages: supported) else {
            return nil
        }
        if isChineseLocale(candidate), !target.isChinese {
            return await preferredInstalledChineseVariant(
                candidate: candidate,
                target: target.locale,
                availability: availability
            )
        }
        return candidate
    }

    /// Pure deterministic source-language heuristic used when Apple's auto-identifier needs assistance
    /// on short text (single words, UI labels) or to resolve installed sessions on macOS 26+.
    static func inferSourceLanguageSync(
        for text: String,
        target: Language,
        supportedLanguages: [Locale.Language] = Language.allCases.map(\.locale)
    ) -> Locale.Language? {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }

        var kanaCount = 0
        var hangulCount = 0
        var cyrillicCount = 0
        var arabicCount = 0
        var thaiCount = 0
        var devanagariCount = 0
        var hanCount = 0
        var latinCount = 0

        for scalar in trimmed.unicodeScalars {
            let v = scalar.value
            switch v {
            case 0x3040...0x30FF, 0x31F0...0x31FF:
                kanaCount += 1
            case 0xAC00...0xD7AF, 0x1100...0x11FF, 0x3130...0x318F:
                hangulCount += 1
            case 0x0400...0x04FF, 0x0500...0x052F:
                cyrillicCount += 1
            case 0x0600...0x06FF, 0x0750...0x077F:
                arabicCount += 1
            case 0x0E00...0x0E7F:
                thaiCount += 1
            case 0x0900...0x097F:
                devanagariCount += 1
            case 0x3400...0x4DBF, 0x4E00...0x9FFF, 0xF900...0xFAFF, 0x20000...0x323AF:
                hanCount += 1
            case 0x0041...0x005A, 0x0061...0x007A, 0x00C0...0x024F:
                latinCount += 1
            default:
                break
            }
        }

        if kanaCount > 0 && (kanaCount + hanCount) >= latinCount {
            return Locale.Language(identifier: "ja")
        }
        if hangulCount > 0 && hangulCount >= latinCount {
            return Locale.Language(identifier: "ko")
        }
        if arabicCount > 0 && arabicCount >= latinCount {
            return Locale.Language(identifier: "ar")
        }
        if thaiCount > 0 && thaiCount >= latinCount {
            return Locale.Language(identifier: "th")
        }
        if devanagariCount > 0 && devanagariCount >= latinCount {
            return Locale.Language(identifier: "hi")
        }

        if cyrillicCount > 0 && cyrillicCount >= latinCount {
            let recognizer = NLLanguageRecognizer()
            recognizer.languageConstraints = [.russian, .ukrainian]
            recognizer.processString(trimmed)
            if recognizer.dominantLanguage == .ukrainian {
                return Locale.Language(identifier: "uk")
            }
            return Locale.Language(identifier: "ru")
        }

        if hanCount > 0 && hanCount >= latinCount {
            let recognizer = NLLanguageRecognizer()
            recognizer.languageConstraints = [.simplifiedChinese, .traditionalChinese]
            recognizer.processString(trimmed)
            if recognizer.dominantLanguage == .traditionalChinese {
                return Locale.Language(identifier: "zh-Hant")
            }
            return Locale.Language(identifier: "zh-Hans")
        }

        guard latinCount > 0 else { return nil }

        let constraints = nlConstraints(from: supportedLanguages)
        let recognizer = NLLanguageRecognizer()
        if !constraints.isEmpty {
            recognizer.languageConstraints = constraints
        }
        recognizer.processString(trimmed)
        let top = recognizer.languageHypotheses(withMaximum: 1).first

        let isPureASCII = trimmed.utf8.allSatisfy { $0 < 128 }
        if isPureASCII {
            if let top, top.value >= 0.65, let locale = localeLanguage(from: top.key) {
                return locale
            }
            if let top, top.key == .english {
                return Locale.Language(identifier: "en")
            }
            if target != .english {
                return Locale.Language(identifier: "en")
            }
            if let top, top.value >= 0.35, let locale = localeLanguage(from: top.key) {
                return locale
            }
            return Locale.Language(identifier: "en")
        }

        if let top, top.value >= 0.30, let locale = localeLanguage(from: top.key) {
            return locale
        }
        return nil
    }

    private static func preferredInstalledChineseVariant(
        candidate: Locale.Language,
        target: Locale.Language,
        availability: LanguageAvailability
    ) async -> Locale.Language {
        if await availability.status(from: candidate, to: target) == .installed {
            return candidate
        }
        let alternate = candidate.script == .hanTraditional
            ? Locale.Language(identifier: "zh-Hans")
            : Locale.Language(identifier: "zh-Hant")
        if await availability.status(from: alternate, to: target) == .installed {
            return alternate
        }
        return candidate
    }

    private static func nlConstraints(from supported: [Locale.Language]) -> [NLLanguage] {
        var result: [NLLanguage] = []
        var seen = Set<String>()
        for lang in supported {
            guard let nl = nlLanguage(from: lang), seen.insert(nl.rawValue).inserted else { continue }
            result.append(nl)
        }
        if result.isEmpty {
            return [
                .simplifiedChinese, .traditionalChinese, .english, .japanese, .korean,
                .french, .german, .spanish, .italian, .portuguese, .russian, .arabic
            ]
        }
        return result
    }

    private static func nlLanguage(from locale: Locale.Language) -> NLLanguage? {
        guard let code = locale.languageCode?.identifier else { return nil }
        if code == "zh" {
            return locale.script == .hanTraditional ? .traditionalChinese : .simplifiedChinese
        }
        let candidate = NLLanguage(rawValue: code)
        return candidate == .undetermined ? nil : candidate
    }

    private static func localeLanguage(from nl: NLLanguage) -> Locale.Language? {
        switch nl {
        case .undetermined: return nil
        case .simplifiedChinese: return Locale.Language(identifier: "zh-Hans")
        case .traditionalChinese: return Locale.Language(identifier: "zh-Hant")
        default: return Locale.Language(identifier: nl.rawValue)
        }
    }

    static func isSameLanguage(_ lhs: Locale.Language, _ rhs: Locale.Language) -> Bool {
        guard let leftCode = lhs.languageCode?.identifier,
              let rightCode = rhs.languageCode?.identifier,
              leftCode == rightCode else { return false }
        if leftCode == "zh" {
            let leftScript = lhs.script ?? .hanSimplified
            let rightScript = rhs.script ?? .hanSimplified
            return leftScript == rightScript
        }
        return true
    }

    static func isChineseLocale(_ locale: Locale.Language) -> Bool {
        locale.languageCode?.identifier == "zh"
    }

    // MARK: - Direct Execution (macOS 26+)

    #if compiler(>=6.2)
    @available(macOS 26.0, *)
    static func translateDirect(
        text: String,
        installedSource source: Locale.Language,
        target: Locale.Language
    ) async throws -> String {
        try Task.checkCancellation()
        let session = TranslationSession(installedSource: source, target: target)
        guard await session.isReady else {
            throw TranslationError.notInstalled
        }
        return try await translateText(text, using: session)
    }

    @available(macOS 26.0, *)
    static func translateBatchDirect(
        texts: [String],
        installedSource source: Locale.Language,
        target: Locale.Language
    ) async throws -> [String] {
        try Task.checkCancellation()
        let session = TranslationSession(installedSource: source, target: target)
        guard await session.isReady else {
            throw TranslationError.notInstalled
        }
        return try await translateBatch(texts, using: session)
    }
    #endif

    // MARK: - Session Execution & Cancellation

    private final class SessionCanceller: @unchecked Sendable {
        private let lock = NSLock()
        private var session: TranslationSession?
        private var cancelled = false

        func attach(_ session: TranslationSession) -> Bool {
            lock.lock()
            defer { lock.unlock() }
            if cancelled { return false }
            self.session = session
            return true
        }

        func clear() {
            lock.lock()
            session = nil
            lock.unlock()
        }

        func cancel() {
            lock.lock()
            cancelled = true
            let active = session
            session = nil
            lock.unlock()
            #if compiler(>=6.2)
            if #available(macOS 26.0, *) {
                active?.cancel()
            }
            #endif
        }
    }

    private static func withCancellableSession<T: Sendable>(
        _ session: TranslationSession,
        isolation: isolated (any Actor)? = #isolation,
        operation: () async throws -> T
    ) async throws -> T {
        let canceller = SessionCanceller()
        return try await withTaskCancellationHandler {
            try Task.checkCancellation()
            guard canceller.attach(session) else { throw CancellationError() }
            defer { canceller.clear() }
            return try await operation()
        } onCancel: {
            canceller.cancel()
        }
    }

    /// Translates text using Apple's recommended batch API for multi-line content so line breaks are preserved
    /// verbatim and translation completes faster on Apple Silicon.
    static func translateText(
        _ text: String,
        using session: TranslationSession,
        isolation: isolated (any Actor)? = #isolation
    ) async throws -> String {
        try Task.checkCancellation()
        let segments = splitPreservingSeparators(text)
        let translatableIndices = segments.indices.filter { segments[$0].isTranslatable }
        guard !translatableIndices.isEmpty else {
            throw TranslationError.nothingToTranslate
        }

        // Single-line input: call session.translate(_:) directly without batch overhead.
        if segments.count == 1 {
            return try await withCancellableSession(session) {
                let response = try await session.translate(text)
                return response.targetText
            }
        }

        // Multi-line input with only one non-empty line: preserve surrounding blank lines and whitespace.
        if translatableIndices.count == 1, let idx = translatableIndices.first {
            let translated = try await withCancellableSession(session) {
                let response = try await session.translate(segments[idx].core)
                return response.targetText
            }
            return reassembleSegments(segments, translations: [idx: translated])
        }

        // Multi-line input: batch non-empty lines via session.translations(from:) with clientIdentifier mapping.
        do {
            var translatedByIndex: [Int: String] = [:]
            translatedByIndex.reserveCapacity(translatableIndices.count)

            var offset = 0
            while offset < translatableIndices.count {
                try Task.checkCancellation()
                let end = min(offset + batchChunkSize, translatableIndices.count)
                let slice = Array(translatableIndices[offset..<end])
                let requests = slice.map { idx in
                    TranslationSession.Request(sourceText: segments[idx].core, clientIdentifier: String(idx))
                }
                let responses = try await withCancellableSession(session) {
                    try await session.translations(from: requests)
                }
                for response in responses {
                    if let id = response.clientIdentifier, let idx = Int(id) {
                        translatedByIndex[idx] = response.targetText
                    }
                }
                offset = end
            }
            return reassembleSegments(segments, translations: translatedByIndex)
        } catch {
            if isFatalError(error) {
                throw error
            }
            // Non-fatal batch failure (e.g. mixed-script or noisy line): safely fall back to whole-text translation.
            return try await withCancellableSession(session) {
                let response = try await session.translate(text)
                return response.targetText
            }
        }
    }

    /// Translates an array of independent strings (such as OCR blocks in image translation) using
    /// `session.translations(from:)` mapped via `clientIdentifier`, with safe per-item fallback.
    static func translateBatch(
        _ texts: [String],
        using session: TranslationSession,
        isolation: isolated (any Actor)? = #isolation
    ) async throws -> [String] {
        try Task.checkCancellation()
        guard !texts.isEmpty else { return [] }
        if texts.count == 1 {
            let trimmed = texts[0].trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty else { return texts }
            let response = try await withCancellableSession(session) {
                try await session.translate(trimmed)
            }
            let out = response.targetText.trimmingCharacters(in: .whitespacesAndNewlines)
            return [out.isEmpty ? texts[0] : out]
        }

        var ordered = texts
        do {
            var offset = 0
            while offset < texts.count {
                try Task.checkCancellation()
                let end = min(offset + batchChunkSize, texts.count)
                let requests = (offset..<end).compactMap { idx -> TranslationSession.Request? in
                    let trimmed = texts[idx].trimmingCharacters(in: .whitespacesAndNewlines)
                    guard !trimmed.isEmpty else { return nil }
                    return TranslationSession.Request(sourceText: trimmed, clientIdentifier: String(idx))
                }
                if !requests.isEmpty {
                    let responses = try await withCancellableSession(session) {
                        try await session.translations(from: requests)
                    }
                    ordered = reassembleBatch(originals: ordered, responses: responses)
                }
                offset = end
            }
            return ordered
        } catch {
            if isFatalError(error) {
                throw error
            }
            // Retry per-block when a single noisy OCR token fails a batch, while propagating fatal pairing/install errors.
            var anySucceeded = false
            var lastError: (any Error)?
            for (idx, text) in texts.enumerated() {
                try Task.checkCancellation()
                let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
                guard !trimmed.isEmpty else { continue }
                do {
                    let response = try await withCancellableSession(session) {
                        try await session.translate(trimmed)
                    }
                    let out = response.targetText.trimmingCharacters(in: .whitespacesAndNewlines)
                    if !out.isEmpty { ordered[idx] = out }
                    anySucceeded = true
                } catch {
                    if isFatalError(error) { throw error }
                    lastError = error
                }
            }
            if !anySucceeded, let lastError { throw lastError }
            return ordered
        }
    }

    // MARK: - Line Splitting & Reassembly Helpers

    static func splitPreservingSeparators(_ text: String) -> [LineSegment] {
        guard !text.isEmpty else { return [] }
        var segments: [LineSegment] = []
        var lineStart = text.startIndex
        var i = text.startIndex

        while i < text.endIndex {
            let ch = text[i]
            if ch == "\n" || ch == "\r" || ch == "\r\n" {
                let lineEnd = i
                var sepEnd = text.index(after: i)
                while sepEnd < text.endIndex,
                      text[sepEnd] == "\n" || text[sepEnd] == "\r" || text[sepEnd] == "\r\n" {
                    sepEnd = text.index(after: sepEnd)
                }
                segments.append(makeLineSegment(
                    line: text[lineStart..<lineEnd],
                    separator: String(text[lineEnd..<sepEnd])
                ))
                lineStart = sepEnd
                i = sepEnd
            } else {
                i = text.index(after: i)
            }
        }

        if lineStart < text.endIndex {
            segments.append(makeLineSegment(line: text[lineStart..<text.endIndex], separator: ""))
        }
        return segments
    }

    private static func makeLineSegment(line: Substring, separator: String) -> LineSegment {
        guard let trimmedRange = CloudText.trimmedRange(in: line) else {
            return LineSegment(
                leadingWhitespace: String(line),
                core: "",
                trailingWhitespace: "",
                separator: separator
            )
        }
        return LineSegment(
            leadingWhitespace: String(line[line.startIndex..<trimmedRange.lowerBound]),
            core: String(line[trimmedRange]),
            trailingWhitespace: String(line[trimmedRange.upperBound..<line.endIndex]),
            separator: separator
        )
    }

    static func reassembleSegments(_ segments: [LineSegment], translations: [Int: String]) -> String {
        var result = ""
        for (idx, seg) in segments.enumerated() {
            result += seg.leadingWhitespace
            if seg.isTranslatable {
                result += translations[idx] ?? seg.core
            }
            result += seg.trailingWhitespace
            result += seg.separator
        }
        return result
    }

    static func reassembleBatch(
        originals: [String],
        responses: [TranslationSession.Response]
    ) -> [String] {
        var ordered = originals
        for response in responses {
            guard let id = response.clientIdentifier,
                  let idx = Int(id),
                  idx >= 0, idx < ordered.count else { continue }
            let trimmed = response.targetText.trimmingCharacters(in: .whitespacesAndNewlines)
            if !trimmed.isEmpty {
                ordered[idx] = trimmed
            }
        }
        return ordered
    }

    // MARK: - Error Classification & Localized Messages

    static func isNotInstalledError(_ error: any Error) -> Bool {
        guard let err = error as? TranslationError else { return false }
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            switch err {
            case .notInstalled: return true
            default: break
            }
        }
        #endif
        return false
    }

    static func isFatalError(_ error: any Error) -> Bool {
        if error is CancellationError { return true }
        guard let err = error as? TranslationError else { return false }
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            switch err {
            case .notInstalled, .alreadyCancelled: return true
            default: break
            }
        }
        #endif
        switch err {
        case .unsupportedLanguagePairing, .unsupportedSourceLanguage, .unsupportedTargetLanguage:
            return true
        default:
            return false
        }
    }

    static func errorMessage(for error: any Error) -> String {
        if error is CancellationError { return "翻译已取消。" }
        guard let translationError = error as? TranslationError else { return error.localizedDescription }
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            switch translationError {
            case .notInstalled: return "请先下载 Apple 翻译所需的语言包。"
            case .alreadyCancelled: return "Apple 翻译已取消。"
            default: break
            }
        }
        #endif
        switch translationError {
        case .nothingToTranslate:
            return "未找到可翻译的文字。"
        case .unsupportedLanguagePairing:
            return "Apple 翻译暂不支持当前语言组合，请更换原文语言或译文语言。"
        case .unsupportedSourceLanguage:
            return "Apple 翻译不支持当前原文语言，请更换原文语言。"
        case .unsupportedTargetLanguage:
            return "Apple 翻译不支持当前译文语言，请更换译文语言。"
        case .unableToIdentifyLanguage:
            return "无法识别原文语言，请手动选择原文语言。"
        case .internalError:
            return "Apple 翻译服务内部错误，请重试。"
        default:
            return "Apple 翻译未完成，请重试。"
        }
    }
}

/// Persistent SwiftUI host for `.translationTask(_:action:)` following Apple's documented lifecycle:
/// keeps one stable view instance, uses `configuration.invalidate()` to re-run on the same language pair,
/// replaces `configuration` when languages change, and sets `configuration = nil` on explicit cancellation.
struct AppleTranslationHost: View {
    let request: AppleTranslation.SessionRequest?
    let cancelToken: Int
    let action: @MainActor (UUID, TranslationSession) async -> Void

    @State private var configuration: TranslationSession.Configuration?
    @State private var activeRequestID: UUID?

    var body: some View {
        Color.clear
            .frame(width: 0, height: 0)
            .allowsHitTesting(false)
            .onAppear { syncRequest(request) }
            .onChange(of: request?.id) { _, _ in syncRequest(request) }
            .onChange(of: cancelToken) { _, _ in
                if request == nil {
                    activeRequestID = nil
                    configuration = nil
                }
            }
            .translationTask(configuration) { session in
                guard let id = activeRequestID else { return }
                await action(id, session)
            }
    }

    private func syncRequest(_ request: AppleTranslation.SessionRequest?) {
        guard let request else {
            activeRequestID = nil
            return
        }
        activeRequestID = request.id
        if configuration?.source == request.source && configuration?.target == request.target {
            configuration?.invalidate()
        } else {
            configuration = TranslationSession.Configuration(source: request.source, target: request.target)
        }
    }
}
