import AppKit
import Carbon
import Translation

@main
struct AppleServicesTests {
    @MainActor
    static func main() async throws {
        try await testTranslationModelAndVision()
        testSuppliersAndMigration()
        testOpenAICompatibleHelpers()
        testEnhancedShortcuts()
        testUpdateCheckerAndSemVer()
        print("All macOS tests passed")
    }

    @MainActor
    static func testTranslationModelAndVision() async throws {
        let suite = "LuqriTests.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        // Force clean supplier state independent of host credential files.
        SupplierStore.save(suppliers: [.apple()], enabledIDs: [SupplierConfig.appleID], to: defaults)

        let model = TranslationModel(defaults: defaults) { _ in fatalError("Unexpected cloud request") }
        precondition(model.enabledSuppliers.map(\.id) == [SupplierConfig.appleID])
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
        model.setEnabled(false, for: SupplierConfig.appleID)
        model.setEnabled(true, for: SupplierConfig.appleID)
        await Task.yield()
        precondition(model.appleJob == nil && model.output(for: SupplierConfig.appleID) == .idle)

        model.source = .english
        model.target = .english
        model.begin(with: "Good morning.")
        guard case .failed = model.output(for: SupplierConfig.appleID) else { fatalError("Same language") }
        precondition(!model.isTranslating && model.appleJob == nil)
        model.target = .simplifiedChinese
        model.translate()
        #if compiler(>=6.2)
        let job = model.appleJob!
        if #available(macOS 26, *),
           await LanguageAvailability().status(from: Language.english.locale, to: job.target.locale) == .installed {
            let session = TranslationSession(installedSource: Language.english.locale, target: job.target.locale)
            await model.appleAction(for: job)(session)
            guard case .translated(let text, .simplifiedChinese) = model.output(for: SupplierConfig.appleID),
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
    }

    @MainActor
    static func testSuppliersAndMigration() {
        let suite = "LuqriTests.Suppliers.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }

        SupplierStore.save(suppliers: [.apple()], enabledIDs: [SupplierConfig.appleID], to: defaults)
        let model = TranslationModel(defaults: defaults) { _ in "" }

        // Built-in Apple cannot be deleted.
        precondition(model.suppliers.count == 1 && model.suppliers[0].kind == .apple)
        precondition(!model.suppliers[0].canDelete && !model.suppliers[0].isExpandable)
        _ = model.removeSupplier(id: SupplierConfig.appleID, currentOCR: .appleVision)
        precondition(model.suppliers.count == 1)

        // Singleton enforcement for bilibili, Google, Edge, Volcengine, Aliyun.
        precondition(model.canAdd(.bilibili))
        let bili = model.addSupplier(.bilibili)!
        precondition(!model.canAdd(.bilibili))
        precondition(model.addSupplier(.bilibili) == nil)
        precondition(model.isEnabled(bili.id))

        // OpenAI compatible allows multiple instances with auto-numbered names.
        // Unconfigured OpenAI compatible must NOT appear in translation selection or enabledSuppliers.
        let oa1 = model.addSupplier(.openAICompatible)!
        let oa2 = model.addSupplier(.openAICompatible)!
        precondition(oa1.id != oa2.id)
        precondition(oa1.name == "OpenAI 兼容")
        precondition(oa2.name == "OpenAI 兼容 2")
        precondition(!model.configuredTranslationSuppliers.contains(where: { $0.id == oa1.id }))
        precondition(!model.isEnabled(oa1.id))

        // Enabling allowKeyless makes it configured and selectable (and auto-enables when requested).
        var oa1Configured = oa1
        oa1Configured.allowKeyless = true
        model.updateSupplier(oa1Configured, autoEnableIfNewlyConfigured: true)
        precondition(model.configuredTranslationSuppliers.contains(where: { $0.id == oa1.id }))
        precondition(model.isEnabled(oa1.id))

        // Unconfigured cloud suppliers must report isConfigured == false.
        precondition(!SupplierConfig.volcengine().isConfigured(hasCredential: false))
        precondition(SupplierConfig.volcengine().isConfigured(hasCredential: true))
        precondition(!SupplierConfig.aliyun().isConfigured(hasCredential: false))
        precondition(SupplierConfig.aliyun().isConfigured(hasCredential: true))
        precondition(SupplierConfig.bilibili().isConfigured(hasCredential: false))

        // Removing Volcengine always cleans up and falls back to Apple Vision if active.
        let volc = model.addSupplier(.volcengine)!
        let removal = model.removeSupplier(id: volc.id, currentOCR: .volcengine)
        precondition(removal.removedAccount == .volcengine)
        precondition(removal.fallbackOCR == .appleVision)
        precondition(!model.availableOCRProviders.contains(.volcengine))
    }

    static func testOpenAICompatibleHelpers() {
        let url1 = try! OpenAICompatibleTranslator.resolveCompletionsURL(rawBaseURL: "https://api.openai.com", serviceName: "OpenAI")
        precondition(url1.absoluteString == "https://api.openai.com/v1/chat/completions")

        let url2 = try! OpenAICompatibleTranslator.resolveCompletionsURL(rawBaseURL: "https://api.deepseek.com/v1/", serviceName: "DeepSeek")
        precondition(url2.absoluteString == "https://api.deepseek.com/v1/chat/completions")

        let url3 = try! OpenAICompatibleTranslator.resolveCompletionsURL(rawBaseURL: "https://example.com/custom/endpoint#", serviceName: "Custom")
        precondition(url3.absoluteString == "https://example.com/custom/endpoint")

        let url4 = try! OpenAICompatibleTranslator.resolveCompletionsURL(rawBaseURL: "https://api.example.com/v1/chat/completions", serviceName: "Custom")
        precondition(url4.absoluteString == "https://api.example.com/v1/chat/completions")

        let stripped = OpenAICompatibleTranslator.stripThinkingBlock("<think>reasoning here</think>\n你好世界")
        precondition(stripped == "你好世界")
        let unchanged = OpenAICompatibleTranslator.stripThinkingBlock("普通译文")
        precondition(unchanged == "普通译文")
    }

    static func testEnhancedShortcuts() {
        // Default macOS shortcuts preserved.
        precondition(Command.translate.defaultShortcut.label == "⌥D")
        precondition(Command.recognize.defaultShortcut.label == "⌥W")
        precondition(Command.screenshotTranslate.defaultShortcut.label == "⌥S")

        // Reserved single-press Cmd+C vs valid double-tap Cmd+C.
        let singleCopy = Shortcut(keyCode: UInt32(kVK_ANSI_C), modifiers: UInt32(cmdKey), key: "c", doubleTap: false)
        precondition(singleCopy.isReservedApplicationShortcut)
        let doubleCopy = singleCopy.withDoubleTap
        precondition(!doubleCopy.isReservedApplicationShortcut)
        precondition(doubleCopy.isValid && doubleCopy.isDoubleTapCopy && doubleCopy.needsEventTap)
        precondition(doubleCopy.label == "双击 ⌘C")

        // Modifier-only shortcuts.
        precondition(Shortcut.modifierChord(UInt32(optionKey), doubleTap: false) == nil)
        let doubleOpt = Shortcut.modifierChord(UInt32(optionKey), doubleTap: true)!
        precondition(doubleOpt.label == "双击 ⌥" && doubleOpt.needsEventTap)
        let ctrlOpt = Shortcut.modifierChord(UInt32(controlKey | optionKey), doubleTap: false)!
        precondition(ctrlOpt.label == "⌃⌥" && ctrlOpt.needsEventTap)

        // Mouse shortcuts.
        precondition(Shortcut.mouse(.middle, modifiers: 0) == nil)
        precondition(Shortcut.mouse(.middle, modifiers: UInt32(optionKey))?.label == "⌥鼠标中键")
        precondition(Shortcut.mouse(.xButton1, modifiers: 0)?.label == "鼠标侧键1")

        // Backwards-compatible decoding of legacy Shortcut JSON (without new fields).
        let legacyJSON = #"{"keyCode":2,"modifiers":2048,"key":"d"}"#.data(using: .utf8)!
        let decoded = try! JSONDecoder().decode(Shortcut.self, from: legacyJSON)
        precondition(decoded.usesSameKeys(as: Command.translate.defaultShortcut))
        precondition(decoded.isStandardCarbonHotKey && !decoded.doubleTap && !decoded.modifierOnly && decoded.mouseButton == .none)
    }

    static func testUpdateCheckerAndSemVer() {
        precondition(SemVer.parse("1.0.3")! > SemVer.parse("1.0.2")!)
        precondition(SemVer.parse("v1.1.0")! > SemVer.parse("1.1.0-beta.2")!)
        precondition(SemVer.parse("1.1.0-beta.2")! > SemVer.parse("1.1.0-beta.1")!)
        precondition(SemVer.parse("1.0.2")! == SemVer.parse("v1.0.2+build.9")!)

        let manifestJSON = """
        {
          "schemaVersion": 1,
          "version": "1.1.0",
          "tag": "v1.1.0",
          "releaseUrl": "https://github.com/TermiQue/luqri/releases/tag/v1.1.0",
          "notes": "1. 支持多供应商\\n2. 优化设置界面",
          "macos": {
            "universal": {
              "dmg": {
                "url": "https://github.com/TermiQue/luqri/releases/download/v1.1.0/Luqri-1.1.0-universal.dmg"
              }
            }
          }
        }
        """.data(using: .utf8)!
        let available = UpdateChecker.parseManifest(data: manifestJSON, currentVersion: "1.0.2")
        precondition(available.phase == .available)
        precondition(available.latestVersion == "1.1.0")
        precondition(available.downloadURL == "https://github.com/TermiQue/luqri/releases/download/v1.1.0/Luqri-1.1.0-universal.dmg")
        precondition(available.notes?.contains("支持多供应商") == true)

        let upToDate = UpdateChecker.parseManifest(data: manifestJSON, currentVersion: "1.1.0")
        precondition(upToDate.phase == .upToDate)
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
