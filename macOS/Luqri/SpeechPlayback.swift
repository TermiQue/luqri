import AVFoundation
import NaturalLanguage
import Observation

@MainActor
@Observable
final class SpeechPlayback: NSObject, AVSpeechSynthesizerDelegate {
    enum Item: Equatable {
        case source, translation(String)
    }

    private(set) var playing: Item?
    private(set) var error: String?
    @ObservationIgnored private var synthesizer: AVSpeechSynthesizer?
    @ObservationIgnored private var utteranceID: ObjectIdentifier?
    @ObservationIgnored private var voiceCache: [Language: AVSpeechSynthesisVoice] = [:]

    func toggle(_ item: Item, text: String, language: Language?) {
        let wasPlaying = playing == item
        stop()
        guard !wasPlaying, text.hasNonWhitespace else { return }
        guard let language = language ?? Self.detectLanguage(text), language == .english || language.isChinese else {
            error = "离线朗读支持中文和英语。"
            return
        }
        guard let voice = resolvedVoice(for: language) else {
            error = "未找到本机的\(language.title)语音，请在系统设置的「朗读与发声」中检查。"
            return
        }

        let utterance = AVSpeechUtterance(string: text)
        utterance.voice = voice
        let engine = AVSpeechSynthesizer()
        engine.delegate = self
        synthesizer = engine
        utteranceID = ObjectIdentifier(utterance)
        playing = item
        engine.speak(utterance)
    }

    func stop() {
        synthesizer?.delegate = nil
        synthesizer?.stopSpeaking(at: .immediate)
        clearPlayback()
        if error != nil { error = nil }
    }

    nonisolated func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didFinish utterance: AVSpeechUtterance) {
        complete(ObjectIdentifier(utterance))
    }

    nonisolated func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer, didCancel utterance: AVSpeechUtterance) {
        complete(ObjectIdentifier(utterance))
    }

    private nonisolated func complete(_ finishedUtterance: ObjectIdentifier) {
        Task { @MainActor [weak self] in
            guard let self, self.utteranceID == finishedUtterance else { return }
            self.clearPlayback()
        }
    }

    private func clearPlayback() {
        synthesizer = nil
        utteranceID = nil
        if playing != nil { playing = nil }
    }

    private static func detectLanguage(_ text: String) -> Language? {
        let sample = String(text.prefix(512))
        let bytes = sample.utf8
        if bytes.count <= 16, bytes.allSatisfy({ $0 < 128 }), sample.containsASCIILetter {
            return .english
        }
        if let detected = NLLanguageRecognizer.dominantLanguage(for: sample), detected != .undetermined {
            return Language(rawValue: detected.rawValue)
        }
        if sample.containsHan { return .simplifiedChinese }
        if sample.containsASCIILetter { return .english }
        return nil
    }

    private func resolvedVoice(for language: Language) -> AVSpeechSynthesisVoice? {
        if let cached = voiceCache[language] { return cached }
        guard let voice = Self.localVoice(for: language) else { return nil }
        voiceCache[language] = voice
        return voice
    }

    private static func localVoice(for language: Language) -> AVSpeechSynthesisVoice? {
        let locale = switch language {
        case .english: "en-US"
        case .traditionalChinese: "zh-TW"
        default: "zh-CN"
        }
        let prefix = language.isChinese ? "zh-" : "en-"
        var best: AVSpeechSynthesisVoice?
        var bestRank = Int.max
        for voice in AVSpeechSynthesisVoice.speechVoices()
        where voice.voiceTraits.isEmpty && voice.language.hasPrefix(prefix) {
            let id = voice.identifier
            // Skip Siri neural bundles which may require extra daemon resources or fail in ad-hoc builds.
            if id.contains("gryphon-neural") || id.contains(".siri.") { continue }
            let exactLocale = voice.language == locale
            let rank: Int
            if exactLocale {
                if id.hasPrefix("com.apple.voice.premium.") { return voice }
                else if id.hasPrefix("com.apple.voice.enhanced.") { rank = 1 }
                else if id.hasPrefix("com.apple.voice.compact.") { rank = 2 }
                else if id.hasPrefix("com.apple.voice.super-compact.") { rank = 3 }
                else if voice.quality == .default { rank = 4 }
                else { continue }
            } else {
                if id.hasPrefix("com.apple.voice.premium.") { rank = 5 }
                else if id.hasPrefix("com.apple.voice.enhanced.") { rank = 6 }
                else if voice.quality == .default { rank = 7 }
                else { continue }
            }
            if rank < bestRank {
                best = voice
                bestRank = rank
            }
        }
        return best
    }
}
