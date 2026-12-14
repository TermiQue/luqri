import AppKit
import Translation

@main
struct AppleServicesTests {
    @MainActor
    static func main() async throws {
        let suite = "LuqriTests.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let model = TranslationModel(defaults: defaults) { _ in fatalError("Unexpected cloud request") }
        precondition(model.enabledProviders == [.apple])
        precondition(OCRProvider.selected(in: defaults) == .appleVision)

        model.begin(with: "This request will be superseded.")
        model.begin(with: "这是一个中文翻译测试。")
        try await waitForJob(model)
        precondition(model.appleJob?.target == .english)
        precondition(model.appleJob?.text == model.text)
        model.begin(with: "  Good morning.  ")
        try await waitForJob(model)
        precondition(model.appleJob?.target == .simplifiedChinese)
        precondition(model.appleJob?.text == "Good morning.")
        model.begin(with: "Cancel on reset")
        model.reset()
        precondition(model.appleJob == nil && !model.isTranslating)
        model.begin(with: "Cancel on disable")
        model.setEnabled(false, for: .apple)
        model.setEnabled(true, for: .apple)
        await Task.yield()
        precondition(model.appleJob == nil && model.output(for: .apple) == .idle)

        model.source = .english
        model.target = .english
        model.begin(with: "Good morning.")
        guard case .failed = model.output(for: .apple) else { fatalError("Same language") }
        precondition(!model.isTranslating && model.appleJob == nil)
        model.target = .simplifiedChinese
        model.translate()
        #if compiler(>=6.2)
        let job = model.appleJob!
        if #available(macOS 26, *),
           await LanguageAvailability().status(from: Language.english.locale, to: job.target.locale) == .installed {
            let session = TranslationSession(installedSource: Language.english.locale, target: job.target.locale)
            await model.appleAction(for: job)(session)
            guard case .translated(let text, .simplifiedChinese) = model.output(for: .apple),
                  text.hasNonWhitespace, text != job.text else { fatalError("Translation failed") }
            print("Translation:", text)
        } else {
            print("Skipped live translation (requires macOS 26 and installed English/Chinese models)")
        }
        #endif

        model.reset()
        let cancelled = Task {
            return try await OCRProvider.appleVision.recognize(image("Cancelled"))
        }
        cancelled.cancel()
        do {
            _ = try await cancelled.value
            fatalError("Cancelled OCR returned text")
        } catch is CancellationError {}

        let supported = ["en-US", "zh-Hant", "zh-Hans", "pt-BR"]
        precondition(ScreenOCR.recognitionLanguages(for: .simplifiedChinese, supported: supported) == ["zh-Hans", "en-US"])
        precondition(ScreenOCR.recognitionLanguages(for: .portuguese, supported: supported) == ["pt-BR", "en-US"])
        precondition(ScreenOCR.recognitionLanguages(for: .arabic, supported: supported).isEmpty)
        for (source, expected) in [(Language?.none, "Good morning"), (.simplifiedChinese, "你好世界")] {
            let result = try await OCRProvider.appleVision.recognize(image(expected), source: source)
            print("Vision:", result)
            precondition(result.replacingOccurrences(of: " ", with: "").contains(expected.replacingOccurrences(of: " ", with: "")))
        }
        do {
            _ = try await OCRProvider.appleVision.recognize(image(""))
            fatalError("Blank image")
        } catch OCRFailure.noText {}
        print("Apple services passed")
    }

    @MainActor
    static func waitForJob(_ model: TranslationModel) async throws {
        for _ in 0..<500 {
            if model.appleJob != nil { return }
            try await Task.sleep(for: .milliseconds(10))
        }
        fatalError("Language detection timed out")
    }

    @MainActor
    static func image(_ text: String) -> CGImage {
        let rect = NSRect(x: 0, y: 0, width: 520, height: 110)
        let image = NSImage(size: rect.size, flipped: false) { bounds in
            NSColor.white.setFill()
            bounds.fill()
            (text as NSString).draw(at: NSPoint(x: 24, y: 24), withAttributes: [
                .font: NSFont.systemFont(ofSize: 48), .foregroundColor: NSColor.black
            ])
            return true
        }
        return image.cgImage(forProposedRect: nil, context: nil, hints: nil)!
    }
}
