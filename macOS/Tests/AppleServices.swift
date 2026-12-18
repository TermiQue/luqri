import AppKit
import Carbon
import CryptoKit
import Network
import os
import Translation

@main
struct AppleServicesTests {
    @MainActor
    static func main() async throws {
        try await testTranslationModelAndVision()
        try await testAppleTranslationEngine()
        testSuppliersAndMigration()
        testOpenAICompatibleHelpers()
        testEnhancedShortcuts()
        testImageTranslationPreferencesAndCapabilities()
        testImageEncodingAndClipboard()
        try await testImageTranslatorEngineAndVisionLines()
        try await testUpdateCheckerV2()
        try await testCloudHTTPDownload()
        testSharedTextHelpers()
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
        try await waitForAppleOutcome(model)
        if let job = model.appleJob {
            precondition(job.target == .english)
            precondition(job.text == model.text)
        } else {
            guard case .translated(let text, .english) = model.output(for: SupplierConfig.appleID),
                  text.hasNonWhitespace else { fatalError("Expected direct zh->en Apple translation") }
        }
        model.begin(with: "  Good morning.  ")
        try await waitForAppleOutcome(model)
        if let job = model.appleJob {
            precondition(job.target == .simplifiedChinese)
            precondition(job.text == "Good morning.")
        } else {
            guard case .translated(let text, .simplifiedChinese) = model.output(for: SupplierConfig.appleID),
                  text.hasNonWhitespace else { fatalError("Expected direct en->zh Apple translation") }
        }
        model.begin(with: "Cancel on reset")
        model.reset()
        precondition(model.appleJob == nil && model.appleSessionRequest == nil && !model.isTranslating)
        model.begin(with: "Cancel on disable")
        model.setEnabled(false, for: SupplierConfig.appleID)
        model.setEnabled(true, for: SupplierConfig.appleID)
        await Task.yield()
        precondition(model.appleJob == nil && model.appleSessionRequest == nil && model.output(for: SupplierConfig.appleID) == .idle)

        model.source = .english
        model.target = .english
        model.begin(with: "Good morning.")
        guard case .failed = model.output(for: SupplierConfig.appleID) else { fatalError("Same language") }
        precondition(!model.isTranslating && model.appleJob == nil)

        model.source = .simplifiedChinese
        model.target = .traditionalChinese
        model.begin(with: "简体中文测试")
        guard case .failed(let zhPairErr) = model.output(for: SupplierConfig.appleID),
              zhPairErr.contains("简繁体") else { fatalError("Expected zh-Hans->zh-Hant unsupported error") }

        model.source = .english
        model.target = .simplifiedChinese
        model.begin(with: "Good morning.")
        #if compiler(>=6.2)
        if #available(macOS 26, *),
           await LanguageAvailability().status(from: Language.english.locale, to: Language.simplifiedChinese.locale) == .installed {
            try await waitForAppleSettled(model)
            guard case .translated(let text, .simplifiedChinese) = model.output(for: SupplierConfig.appleID),
                  text.hasNonWhitespace, text != "Good morning." else { fatalError("Direct Apple translation failed") }
            print("Translation:", text)

            // Verify explicit appleAction(for:) session path too (used by .translationTask on macOS 15 / download fallback).
            model.begin(with: "Good evening.")
            if let job = model.appleJob {
                let session = TranslationSession(installedSource: Language.english.locale, target: job.target.locale)
                await model.appleAction(for: job)(session)
            } else {
                try await waitForAppleSettled(model)
            }
            guard case .translated(let evening, .simplifiedChinese) = model.output(for: SupplierConfig.appleID),
                  evening.hasNonWhitespace else { fatalError("Apple session action failed") }

            // Verify short auto-detected words do not fail with unableToIdentifyLanguage.
            model.source = nil
            model.target = nil
            model.begin(with: "Apple")
            try await waitForAppleSettled(model)
            guard case .translated(let appleZh, .simplifiedChinese) = model.output(for: SupplierConfig.appleID),
                  appleZh.hasNonWhitespace else { fatalError("Short word auto-detect Apple translation failed") }
            print("Short word Apple ->", appleZh)

            model.begin(with: "早上好")
            try await waitForAppleSettled(model)
            guard case .translated(let morningEn, .english) = model.output(for: SupplierConfig.appleID),
                  morningEn.hasNonWhitespace else { fatalError("Short Chinese auto-detect Apple translation failed") }
            print("Short Chinese 早上好 ->", morningEn)

            // Verify multi-line text preserves single \n and double \n\n verbatim.
            model.source = .english
            model.target = .simplifiedChinese
            model.begin(with: "First line.\nSecond line.\n\nThird paragraph.")
            try await waitForAppleSettled(model)
            guard case .translated(let multiOut, .simplifiedChinese) = model.output(for: SupplierConfig.appleID) else {
                fatalError("Multi-line Apple translation failed")
            }
            precondition(multiOut.contains("\n\n"), "Expected paragraph separator preserved: \(multiOut)")
            let paragraphParts = multiOut.components(separatedBy: "\n\n")
            precondition(paragraphParts.count == 2, "Expected exactly 2 paragraphs without doubling single newlines: \(multiOut.debugDescription)")
            precondition(paragraphParts[0].components(separatedBy: "\n").count == 2, "Expected 2 lines in first paragraph: \(multiOut.debugDescription)")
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
        // Default macOS shortcuts preserved + image translate shortcut.
        precondition(Command.translate.defaultShortcut.label == "⌥D")
        precondition(Command.recognize.defaultShortcut.label == "⌥W")
        precondition(Command.screenshotTranslate.defaultShortcut.label == "⌥E")
        precondition(Command.imageTranslate.defaultShortcut.label == "⌥S")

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

    @MainActor
    static func testImageTranslationPreferencesAndCapabilities() {
        let suite = "LuqriTests.ImageTranslate.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }

        // Default preferences match Windows v1.0.5 defaults (stitched mode, original hidden by default).
        let def = ImageTranslatePreferences.load(from: defaults)
        precondition(def.mode == .stitched)
        precondition(def.nativeProvider == .aliyun)
        precondition(!def.showOriginal)
        precondition(def.stitchOCRProvider == .appleVision)
        precondition(def.stitchTranslationID.isEmpty)

        var edited = def
        edited.mode = .native
        edited.nativeProvider = .volcengine
        edited.showOriginal = true
        edited.stitchOCRProvider = .aliyun
        edited.stitchTranslationID = SupplierConfig.bilibiliID
        edited.save(to: defaults)

        let reloaded = ImageTranslatePreferences.load(from: defaults)
        precondition(reloaded == edited)
        precondition(reloaded.activeNativeProvider(available: [.aliyun]) == .aliyun)
        precondition(reloaded.activeNativeProvider(available: []) == nil)
        precondition(reloaded.activeStitchOCRProvider(available: [.appleVision], fallback: .appleVision) == .appleVision)

        // Legacy SupplierConfig JSON without capabilities must decode cleanly.
        let legacyJSON = #"{"id":"aliyun","kind":"aliyun","name":"阿里云","baseURL":"","model":"","allowKeyless":false,"userAgent":""}"#
        let decodedLegacy = try! JSONDecoder().decode(SupplierConfig.self, from: Data(legacyJSON.utf8))
        precondition(decodedLegacy.supportsImageTranslation)
        precondition(!decodedLegacy.capabilities.hasChecked)
        precondition(decodedLegacy.isTextTranslationEnabled && decodedLegacy.isOCREnabled && decodedLegacy.isImageTranslationEnabled)

        // Capability gating on SupplierConfig.
        var ali = SupplierConfig.aliyun()
        ali.capabilities = ProviderCapabilities(
            textTranslate: CapabilityCheckItem(service: .enabled, usage: .enabled, used: 1200),
            ocr: CapabilityCheckItem(service: .disabled, detail: "ocrServiceNotOpen"),
            imageTranslate: CapabilityCheckItem(service: .enabled, usage: .enabled, used: 5),
            hasChecked: true,
            checkedAt: .now
        )
        let encodedAli = try! JSONEncoder().encode(ali)
        let decodedAli = try! JSONDecoder().decode(SupplierConfig.self, from: encodedAli)
        precondition(decodedAli.capabilities.hasChecked)
        precondition(decodedAli.isTextTranslationEnabled)
        precondition(!decodedAli.isOCREnabled)
        precondition(decodedAli.isImageTranslationEnabled)

        // Unified 100 calls/month quota for both cloud image translation providers.
        precondition(CloudMeter.volcengineImageTranslation.limit == 100)
        precondition(CloudMeter.aliyunImageTranslation.limit == 100)
        precondition(CloudMeter.aliyunImageTranslation.unit == "次")
        precondition(CloudMeter.aliyunImageTranslation.detail(12) == "12 / 100 次")

        // Error classifier checks.
        precondition(CloudCapabilityClassifier.isAuthFailure("SignatureDoesNotMatch"))
        precondition(CloudCapabilityClassifier.isAuthFailure("InvalidAccessKeyId"))
        precondition(!CloudCapabilityClassifier.isAuthFailure("10004 InvalidParameter"))
        precondition(CloudCapabilityClassifier.isServiceDisabled("ocrServiceNotOpen"))
        precondition(CloudCapabilityClassifier.isServiceDisabled("阿里云返回 10010 · 未开通"))
        precondition(!CloudCapabilityClassifier.isServiceDisabled("10004 Missing SourceText"))

        // Volcengine billing row parsing for text vs image translation.
        let textRowJSON = #"{"ProductZh":"机器翻译","Element":"文本翻译","Unit":"千字符","Count":"12.5"}"#
        let textRow = try! JSONDecoder().decode(Volcengine.BillingRow.self, from: Data(textRowJSON.utf8))
        precondition(textRow.characters == 12_500 && textRow.imageCalls == 0)

        let imgRowJSON = #"{"ProductZh":"机器翻译","ConfigName":"图片翻译","Unit":"次","Count":"17"}"#
        let imgRow = try! JSONDecoder().decode(Volcengine.BillingRow.self, from: Data(imgRowJSON.utf8))
        precondition(imgRow.imageCalls == 17 && imgRow.characters == 0)

        let imgThousandJSON = #"{"Product":"TranslateImage","Unit":"千张","Count":"0.05"}"#
        let imgThousand = try! JSONDecoder().decode(Volcengine.BillingRow.self, from: Data(imgThousandJSON.utf8))
        precondition(imgThousand.imageCalls == 50 && imgThousand.characters == 0)
    }

    @MainActor
    static func testImageEncodingAndClipboard() {
        // 1. Small image padding transform round-trip.
        let small = solidColorImage(width: 100, height: 50, color: .white)
        let (prepared, transform) = try! CloudOCRImage.prepareWithTransform(small)
        precondition(prepared.width == 256 && prepared.height == 256)
        let paddedBox = CGRect(x: transform.padLeft + 10, y: transform.padTop + 5, width: 40, height: 20)
        let mapped = transform.mapBackTopDown(paddedBox)
        precondition(abs(mapped.minX - 10) < 0.5 && abs(mapped.minY - 5) < 0.5)
        precondition(abs(mapped.width - 40) < 0.5 && abs(mapped.height - 20) < 0.5)

        // 2. EncodeJpegNoPad preserves aspect & dimensions without 256px padding.
        let jpeg = try! CloudOCRImage.encodeJpegNoPad(small)
        let decodedJpeg = try! CloudOCRImage.decodeCGImage(from: jpeg)
        precondition(decodedJpeg.width == 100 && decodedJpeg.height == 50)

        // 3. PNG round-trip.
        let png = try! CloudOCRImage.encodePNG(small)
        let decodedPng = try! CloudOCRImage.decodeCGImage(from: png)
        precondition(decodedPng.width == 100 && decodedPng.height == 50)

        // 4. Clipboard image write using isolated pasteboard (does not clobber user clipboard).
        let pb = NSPasteboard.withUniqueName()
        defer { pb.releaseGlobally() }
        precondition(Clipboard.writeImage(small, to: pb))
        precondition(pb.data(forType: .png) != nil)
        precondition(pb.data(forType: .tiff) != nil)
    }

    @MainActor
    static func testImageTranslatorEngineAndVisionLines() async throws {
        // 1. Verify top-down RawRGBAImage pixel coordinate convention (top = red, bottom = blue).
        let splitImg = makeTopRedBottomBlueImage(width: 80, height: 60)
        let rawSplit = try RawRGBAImage(cgImage: splitImg)
        let topPx = rawSplit.readPixel(x: 40, y: 10)
        let botPx = rawSplit.readPixel(x: 40, y: 50)
        precondition(topPx.r > 220 && topPx.b < 60, "Expected top pixel red, got \(topPx)")
        precondition(botPx.b > 220 && botPx.r < 60, "Expected bottom pixel blue, got \(botPx)")

        // 2. Verify Vision OCR recognizeLines produces valid top-down bounds.
        let sampleImg = image("Hello World")
        let ocrLines = try await ScreenOCR.recognizeLines(sampleImg, source: .english)
        precondition(!ocrLines.isEmpty)
        precondition(ocrLines[0].text.lowercased().contains("hello"))
        precondition(ocrLines[0].bounds.minX >= 0 && ocrLines[0].bounds.minY >= 0)
        precondition(ocrLines[0].bounds.maxX <= CGFloat(sampleImg.width) + 1 && ocrLines[0].bounds.maxY <= CGFloat(sampleImg.height) + 1)

        // 3. Verify line grouping: paragraph merging, list separation, colon stop, background discontinuity.
        let syntheticLines = [
            ImageOCRLine(text: "First line of paragraph", bounds: CGRect(x: 20, y: 20, width: 220, height: 18)),
            ImageOCRLine(text: "second line continues here", bounds: CGRect(x: 20, y: 42, width: 215, height: 18)),
            ImageOCRLine(text: "1. First list item", bounds: CGRect(x: 20, y: 66, width: 160, height: 18)),
            ImageOCRLine(text: "2. Second list item", bounds: CGRect(x: 20, y: 88, width: 170, height: 18)),
            ImageOCRLine(text: "Label:", bounds: CGRect(x: 20, y: 120, width: 60, height: 18)),
            ImageOCRLine(text: "Value line", bounds: CGRect(x: 20, y: 142, width: 120, height: 18))
        ]
        let grouped = ImageTranslator.groupOcrLines(syntheticLines)
        precondition(grouped.count == 5, "Expected 5 grouped blocks, got \(grouped.count)")
        precondition(grouped[0].sourceText == "First line of paragraph second line continues here" && grouped[0].lineCount == 2)
        precondition(grouped[1].sourceText == "1. First list item")
        precondition(grouped[2].sourceText == "2. Second list item")
        precondition(grouped[3].sourceText == "Label:")
        precondition(grouped[4].sourceText == "Value line")

        // Background boundary prevents merging across red top banner and blue bottom pane.
        let bgSplitLines = [
            ImageOCRLine(text: "Header", bounds: CGRect(x: 10, y: 8, width: 60, height: 16)),
            ImageOCRLine(text: "Body", bounds: CGRect(x: 10, y: 34, width: 60, height: 16))
        ]
        let bgGrouped = ImageTranslator.groupOcrLines(bgSplitLines, source: rawSplit)
        precondition(bgGrouped.count == 2)

        // 4. Verify batch join & split.
        let joined = ImageTranslator.joinForBatch(grouped)
        let splitOk = ImageTranslator.splitBatchResult(joined + "\n", expectedCount: grouped.count)
        precondition(splitOk?.count == grouped.count)
        precondition(ImageTranslator.splitBatchResult("only one line", expectedCount: grouped.count) == nil)

        // 5. End-to-end Coons-patch inpainting & CoreText redrawing on light + dark accent button + striped background.
        let uiCard = makeCompositeTestCard(width: 480, height: 220)
        var cardBlocks = [
            ImageTextBlock(
                bounds: CGRect(x: 24, y: 20, width: 220, height: 28),
                sourceText: "Welcome Back",
                translatedText: "欢迎回来",
                avgLineHeight: 26,
                lineCount: 1,
                centered: false
            ),
            ImageTextBlock(
                bounds: CGRect(x: 190, y: 92, width: 100, height: 24),
                sourceText: "Continue",
                translatedText: "继续",
                avgLineHeight: 22,
                lineCount: 1,
                centered: true
            ),
            ImageTextBlock(
                bounds: CGRect(x: 24, y: 158, width: 320, height: 26),
                sourceText: "Striped background text",
                translatedText: "条纹背景上的译文",
                avgLineHeight: 24,
                lineCount: 1,
                centered: false
            )
        ]
        let rendered = try ImageTranslator.renderTranslatedImage(source: uiCard, blocks: cardBlocks)
        precondition(rendered.width == 480 && rendered.height == 220)
        // Verify accent button area retains blue pixels around the re-rendered centered text.
        let rawRendered = try RawRGBAImage(cgImage: rendered)
        let btnCorner = rawRendered.readPixel(x: 166, y: 104)
        precondition(btnCorner.b > 200 && btnCorner.r < 60, "Button blue background should stay intact, got \(btnCorner)")
        // Verify original text box was modified (inpainted & redrawn).
        let rawOrig = try RawRGBAImage(cgImage: uiCard)
        var diffCount = 0
        for y in 20..<48 {
            for x in 24..<244 {
                if ImageTranslator.colorDistSq(rawOrig.readPixel(x: x, y: y), rawRendered.readPixel(x: x, y: y)) > 300 {
                    diffCount += 1
                }
            }
        }
        precondition(diffCount > 50, "Expected translated text region to be inpainted and redrawn")
        cardBlocks.removeAll()
    }

    @MainActor
    static func solidColorImage(width: Int, height: Int, color: NSColor) -> CGImage {
        let cs = CGColorSpace(name: CGColorSpace.sRGB)!
        let ctx = CGContext(
            data: nil, width: width, height: height, bitsPerComponent: 8,
            bytesPerRow: 0, space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )!
        let srgb = color.usingColorSpace(.sRGB) ?? color
        ctx.setFillColor(red: srgb.redComponent, green: srgb.greenComponent, blue: srgb.blueComponent, alpha: srgb.alphaComponent)
        ctx.fill(CGRect(x: 0, y: 0, width: width, height: height))
        return ctx.makeImage()!
    }

    @MainActor
    static func makeTopRedBottomBlueImage(width: Int, height: Int) -> CGImage {
        let cs = CGColorSpace(name: CGColorSpace.sRGB)!
        let ctx = CGContext(
            data: nil, width: width, height: height, bitsPerComponent: 8,
            bytesPerRow: 0, space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )!
        // CGContext origin is bottom-left: fill bottom half blue, top half red.
        let half = CGFloat(height) * 0.5
        ctx.setFillColor(red: 0, green: 0, blue: 1, alpha: 1)
        ctx.fill(CGRect(x: 0, y: 0, width: CGFloat(width), height: half))
        ctx.setFillColor(red: 1, green: 0, blue: 0, alpha: 1)
        ctx.fill(CGRect(x: 0, y: half, width: CGFloat(width), height: CGFloat(height) - half))
        return ctx.makeImage()!
    }

    @MainActor
    static func makeCompositeTestCard(width: Int, height: Int) -> CGImage {
        let cs = CGColorSpace(name: CGColorSpace.sRGB)!
        let ctx = CGContext(
            data: nil, width: width, height: height, bitsPerComponent: 8,
            bytesPerRow: 0, space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        )!
        ctx.translateBy(x: 0, y: CGFloat(height))
        ctx.scaleBy(x: 1, y: -1)
        let nsCtx = NSGraphicsContext(cgContext: ctx, flipped: true)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = nsCtx
        defer { NSGraphicsContext.restoreGraphicsState() }

        let bounds = NSRect(x: 0, y: 0, width: width, height: height)
        NSColor.white.setFill()
        bounds.fill()
        ("Welcome Back" as NSString).draw(at: NSPoint(x: 24, y: 20), withAttributes: [
            .font: NSFont.boldSystemFont(ofSize: 22),
            .foregroundColor: NSColor(srgbRed: 0.1, green: 0.1, blue: 0.12, alpha: 1)
        ])
        NSColor(srgbRed: 0, green: 0.48, blue: 1, alpha: 1).setFill()
        NSBezierPath(roundedRect: NSRect(x: 160, y: 84, width: 160, height: 40), xRadius: 8, yRadius: 8).fill()
        ("Continue" as NSString).draw(at: NSPoint(x: 196, y: 92), withAttributes: [
            .font: NSFont.systemFont(ofSize: 18, weight: .semibold),
            .foregroundColor: NSColor.white
        ])
        for x in stride(from: 0, to: width, by: 8) {
            let c = (x / 8).isMultiple(of: 2)
                ? NSColor(srgbRed: 0.90, green: 0.92, blue: 0.96, alpha: 1)
                : NSColor(srgbRed: 0.72, green: 0.78, blue: 0.88, alpha: 1)
            c.setFill()
            NSRect(x: x, y: 144, width: 8, height: 64).fill()
        }
        ("Striped background text" as NSString).draw(at: NSPoint(x: 24, y: 158), withAttributes: [
            .font: NSFont.systemFont(ofSize: 20),
            .foregroundColor: NSColor.black
        ])
        return ctx.makeImage()!
    }

    static func testUpdateCheckerV2() async throws {
        // 1. Strict ReleaseVersion parsing and numeric comparison.
        precondition(ReleaseVersion.parse("1.0.4")! > ReleaseVersion.parse("1.0.3")!)
        precondition(ReleaseVersion.parse("1.10.0")! > ReleaseVersion.parse("1.2.9")!)
        precondition(ReleaseVersion.parse("0.0.0")! < ReleaseVersion.parse("0.0.1")!)
        precondition(ReleaseVersion.parse("v1.0.4") == nil)
        precondition(ReleaseVersion.parse("1.0") == nil)
        precondition(ReleaseVersion.parse("1.0.4.0") == nil)
        precondition(ReleaseVersion.parse("01.0.4") == nil)
        precondition(ReleaseVersion.parse("1.0.4-beta.1") == nil)
        precondition(ReleaseVersion.parse("1.0.4+build.1") == nil)
        precondition(ReleaseVersion.parse(" 1.0.4") == nil)

        // 2. Strict schemaVersion 2 manifest validation (versioned package filenames per docs/auto-update.md).
        let validManifestJSON = """
        {
          "schemaVersion": 2,
          "version": "1.1.0",
          "packages": {
            "Luqri-1.1.0-macOS-arm64.dmg": {
              "size": 1142682,
              "sha256": "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df"
            },
            "Luqri-1.1.0-Setup-Windows-x64.exe": {
              "size": 2505837,
              "sha256": "326920a3cae336a0ff4e56e7aa93e50e2fbab5dd8ff49a103939e9bee9d511be"
            },
            "Luqri-1.1.0-Setup-Windows-arm64.exe": {
              "size": 2463113,
              "sha256": "e008dcd551b71fe4c0b87f91d9154f3d1d532c16df10ce7e296cb3592cd74017"
            }
          }
        }
        """
        let validData = Data(validManifestJSON.utf8)

        let available = UpdateChecker.parseManifest(data: validData, currentVersion: "1.0.5", architecture: .arm64)
        precondition(available.phase == .available)
        precondition(available.latestVersion == "1.1.0")
        precondition(available.target?.filename == "Luqri-1.1.0-macOS-arm64.dmg")
        precondition(available.target?.size == 1142682)
        precondition(available.target?.sha256 == "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df")
        precondition(available.target?.downloadURL == "https://github.com/TermiQue/luqri/releases/download/v1.1.0/Luqri-1.1.0-macOS-arm64.dmg")
        precondition(available.target?.releaseURL == "https://github.com/TermiQue/luqri/releases/tag/v1.1.0")

        // Equal or lower remote version must not downgrade.
        let upToDate = UpdateChecker.parseManifest(data: validData, currentVersion: "1.1.0", architecture: .arm64)
        precondition(upToDate.phase == .upToDate && upToDate.target == nil)
        let noDowngrade = UpdateChecker.parseManifest(data: validData, currentVersion: "1.2.0", architecture: .arm64)
        precondition(noDowngrade.phase == .upToDate && noDowngrade.target == nil)

        // Unsupported architecture must fail cleanly without target.
        let unsupportedArch = UpdateChecker.parseManifest(data: validData, currentVersion: "1.0.5", architecture: .unsupported)
        precondition(unsupportedArch.phase == .failed && unsupportedArch.target == nil)

        // UTF-8 BOM rejected.
        var bomData = Data([0xEF, 0xBB, 0xBF])
        bomData.append(validData)
        precondition(UpdateChecker.parseManifest(data: bomData, currentVersion: "1.0.5", architecture: .arm64).phase == .failed)

        // Invalid manifests: wrong schemaVersion, float schemaVersion, duplicate keys, extra fields,
        // unversioned/mismatched package names, missing package, bad sha256/size.
        let invalidManifests: [String] = [
            validManifestJSON.replacingOccurrences(of: "\"schemaVersion\": 2", with: "\"schemaVersion\": 1"),
            validManifestJSON.replacingOccurrences(of: "\"schemaVersion\": 2", with: "\"schemaVersion\": 2.0"),
            validManifestJSON.replacingOccurrences(of: "\"schemaVersion\": 2", with: "\"schemaVersion\": true"),
            validManifestJSON.replacingOccurrences(of: "\"version\": \"1.1.0\"", with: "\"version\": \"v1.1.0\""),
            validManifestJSON.replacingOccurrences(of: "\"version\": \"1.1.0\"", with: "\"version\": \"1.1.0\", \"notes\": \"extra\""),
            validManifestJSON.replacingOccurrences(of: "\"version\": \"1.1.0\"", with: "\"version\": \"1.1.0\", \"version\": \"1.1.0\""),
            validManifestJSON.replacingOccurrences(of: "Luqri-1.1.0-macOS-arm64.dmg", with: "Luqri-macOS-arm64.dmg"),
            validManifestJSON.replacingOccurrences(of: "Luqri-1.1.0-macOS-arm64.dmg", with: "Luqri-1.0.9-macOS-arm64.dmg"),
            validManifestJSON.replacingOccurrences(of: "\"size\": 1142682", with: "\"size\": 0"),
            validManifestJSON.replacingOccurrences(of: "\"size\": 1142682", with: "\"size\": 1142682.0"),
            validManifestJSON.replacingOccurrences(of: "\"size\": 1142682", with: "\"size\": 1142682, \"url\": \"https://example.com/a.dmg\""),
            validManifestJSON.replacingOccurrences(of: "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df",
                                                   with: "BCA8E368295BFC09E894FF4EBABAFC18B8BB8F826D8D2D318EE7A4FDFD2089DF"),
            validManifestJSON.replacingOccurrences(of: "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df",
                                                   with: "sha256:bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df"),
            """
            {
              "schemaVersion": 2,
              "version": "1.1.0",
              "packages": {
                "Luqri-1.1.0-macOS-arm64.dmg": {
                  "size": 1142682,
                  "sha256": "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df"
                }
              }
            }
            """
        ]
        for bad in invalidManifests {
            let status = UpdateChecker.parseManifest(data: Data(bad.utf8), currentVersion: "1.0.5", architecture: .arm64)
            precondition(status.phase == .failed, "Expected invalid manifest to fail: \(bad)")
        }

        // 3. HTTPS URL validation.
        precondition(UpdateChecker.isAllowedURL("https://github.com/TermiQue/luqri/releases/latest", allowLoopback: false))
        precondition(!UpdateChecker.isAllowedURL("http://github.com/TermiQue/luqri/releases/latest", allowLoopback: false))
        precondition(!UpdateChecker.isAllowedURL("http://127.0.0.1:8080/latest.json", allowLoopback: false))
        precondition(UpdateChecker.isAllowedURL("http://127.0.0.1:8080/latest.json", allowLoopback: true))
        precondition(!UpdateChecker.isAllowedURL("http://example.com/latest.json", allowLoopback: true))

        // 4. End-to-end download, verification, mismatch cleanup, and startup verification.
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("LuqriUpdateTests.\(UUID())", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: tempDir) }

        let payload = Data("Luqri-v1.1.0-verified-dmg-payload".utf8)
        let digest = CloudDigest.hex(SHA256.hash(data: payload))

        let server = try LoopbackHTTPServer(routes: [
            "/releases/download/v1.1.0/Luqri-1.1.0-macOS-arm64.dmg": .body(200, payload),
            "/releases/download/v1.1.0/bad-hash.dmg": .body(200, Data("corrupted-dmg-bytes-same-length!!".utf8)),
            "/releases/download/v1.1.0/bad-size.dmg": .body(200, Data("short".utf8)),
            "/releases/download/v1.1.0/insecure-redirect.dmg": .redirect("http://example.com/Luqri-1.1.0-macOS-arm64.dmg")
        ])
        defer { server.stop() }
        let baseURL = "http://127.0.0.1:\(server.port)"

        let goodTarget = UpdatePackageTarget(
            version: "1.1.0",
            filename: "Luqri-1.1.0-macOS-arm64.dmg",
            size: Int64(payload.count),
            sha256: digest,
            downloadURL: "\(baseURL)/releases/download/v1.1.0/Luqri-1.1.0-macOS-arm64.dmg",
            releaseURL: UpdateChecker.releaseTagURL(for: "1.1.0")
        )
        let staged = try await UpdateChecker.downloadAndVerify(
            target: goodTarget,
            updatesDirectory: tempDir,
            allowLoopback: true,
            onProgress: { _, _ in },
            onVerifying: {}
        )
        precondition(FileManager.default.fileExists(atPath: staged.path))
        try UpdateChecker.verifyPackageFileSync(at: staged, expectedSize: Int64(payload.count), expectedSHA256: digest)

        // Checksum mismatch must fail and delete the .part file.
        let badTarget = UpdatePackageTarget(
            version: "1.1.0",
            filename: "Luqri-1.1.0-macOS-arm64.dmg",
            size: Int64(payload.count),
            sha256: digest,
            downloadURL: "\(baseURL)/releases/download/v1.1.0/bad-hash.dmg",
            releaseURL: UpdateChecker.releaseTagURL(for: "1.1.0")
        )
        var failedChecksum = false
        do {
            _ = try await UpdateChecker.downloadAndVerify(
                target: badTarget,
                updatesDirectory: tempDir,
                allowLoopback: true,
                onProgress: { _, _ in },
                onVerifying: {}
            )
        } catch let err as UpdateFailure where err == .checksumMismatch {
            failedChecksum = true
        }
        precondition(failedChecksum)

        // Size mismatch must fail and delete the .part file.
        let badSizeTarget = UpdatePackageTarget(
            version: "1.1.0",
            filename: "Luqri-1.1.0-macOS-arm64.dmg",
            size: Int64(payload.count),
            sha256: digest,
            downloadURL: "\(baseURL)/releases/download/v1.1.0/bad-size.dmg",
            releaseURL: UpdateChecker.releaseTagURL(for: "1.1.0")
        )
        var failedSize = false
        do {
            _ = try await UpdateChecker.downloadAndVerify(
                target: badSizeTarget,
                updatesDirectory: tempDir,
                allowLoopback: true,
                onProgress: { _, _ in },
                onVerifying: {}
            )
        } catch let err as UpdateFailure where err == .sizeMismatch {
            failedSize = true
        }
        precondition(failedSize)

        // Insecure HTTP redirect to non-loopback host must be rejected.
        let redirectTarget = UpdatePackageTarget(
            version: "1.1.0",
            filename: "Luqri-1.1.0-macOS-arm64.dmg",
            size: Int64(payload.count),
            sha256: digest,
            downloadURL: "\(baseURL)/releases/download/v1.1.0/insecure-redirect.dmg",
            releaseURL: UpdateChecker.releaseTagURL(for: "1.1.0")
        )
        var failedRedirect = false
        do {
            _ = try await UpdateChecker.downloadAndVerify(
                target: redirectTarget,
                updatesDirectory: tempDir,
                allowLoopback: true,
                onProgress: { _, _ in },
                onVerifying: {}
            )
        } catch let err as UpdateFailure where err == .insecureRedirect {
            failedRedirect = true
        }
        precondition(failedRedirect)

        let leftoverParts = (try? FileManager.default.contentsOfDirectory(at: tempDir, includingPropertiesForKeys: nil))?
            .filter { $0.pathExtension == "part" } ?? []
        precondition(leftoverParts.isEmpty)

        // Post-restart pending update verification.
        let suite = "LuqriTests.Update.\(UUID())"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }

        UpdateChecker.recordPendingUpdate(from: "1.0.4", target: "1.1.0", in: defaults)
        // Running old version must NOT show updated.
        let stillOld = UpdateChecker.startupStatus(currentVersion: "1.0.4", defaults: defaults, updatesDirectory: tempDir)
        precondition(stillOld.phase == .idle)
        // Running target version MUST show updated, clean cached DMG, and clear pending record.
        let upgraded = UpdateChecker.startupStatus(currentVersion: "1.1.0", defaults: defaults, updatesDirectory: tempDir)
        precondition(upgraded.phase == .updated && upgraded.updatedFromVersion == "1.0.4")
        precondition(!FileManager.default.fileExists(atPath: staged.path))
        // Subsequent launch returns idle.
        let nextLaunch = UpdateChecker.startupStatus(currentVersion: "1.1.0", defaults: defaults, updatesDirectory: tempDir)
        precondition(nextLaunch.phase == .idle)
    }

    static func testCloudHTTPDownload() async throws {
        let blob = Data(repeating: 0x5A, count: 128 * 1024)
        let server = try LoopbackHTTPServer(routes: [
            "/img.bin": .body(200, blob),
            "/missing": .body(404, Data("not found".utf8))
        ])
        defer { server.stop() }
        let base = "http://127.0.0.1:\(server.port)"

        // Chunked download succeeds within maxBytes.
        let (downloaded, status) = try await CloudHTTP.download(URL(string: "\(base)/img.bin")!, maxBytes: 256 * 1024, timeout: 10)
        precondition(status == 200 && downloaded == blob)

        // Non-200 status is returned cleanly to caller.
        let (_, notFoundStatus) = try await CloudHTTP.download(URL(string: "\(base)/missing")!, maxBytes: 1024, timeout: 10)
        precondition(notFoundStatus == 404)

        // Exceeding maxBytes is rejected immediately.
        var rejectedLimit = false
        do {
            _ = try await CloudHTTP.download(URL(string: "\(base)/img.bin")!, maxBytes: 32 * 1024, timeout: 10)
        } catch is CloudFailure {
            rejectedLimit = true
        }
        precondition(rejectedLimit, "Expected CloudHTTP.download to reject payloads exceeding maxBytes")

        // Non-HTTP(S) schemes are rejected.
        var rejectedScheme = false
        do {
            _ = try await CloudHTTP.download(URL(string: "file:///etc/hosts")!, maxBytes: 1024, timeout: 5)
        } catch is CloudFailure {
            rejectedScheme = true
        }
        precondition(rejectedScheme, "Expected CloudHTTP.download to reject non-HTTP schemes")
    }

    @MainActor
    static func testAppleTranslationEngine() async throws {
        // 1. Line splitting & separator/whitespace preservation
        let single = AppleTranslation.splitPreservingSeparators("Hello world")
        precondition(single.count == 1 && single[0].core == "Hello world" && single[0].separator.isEmpty)

        let formatted = "  - First \n  - Second\r\n\r\nThird line  "
        let segs = AppleTranslation.splitPreservingSeparators(formatted)
        precondition(segs.count == 3)
        precondition(segs[0].leadingWhitespace == "  " && segs[0].core == "- First" && segs[0].trailingWhitespace == " " && segs[0].separator == "\n")
        precondition(segs[1].leadingWhitespace == "  " && segs[1].core == "- Second" && segs[1].separator == "\r\n\r\n")
        precondition(segs[2].core == "Third line" && segs[2].trailingWhitespace == "  " && segs[2].separator.isEmpty)
        let rebuilt = AppleTranslation.reassembleSegments(segs, translations: [0: "- 第一", 1: "- 第二", 2: "第三行"])
        precondition(rebuilt == "  - 第一 \n  - 第二\r\n\r\n第三行  ", "Unexpected rebuilt text: \(rebuilt.debugDescription)")

        let blankOnly = AppleTranslation.splitPreservingSeparators("   \n\t\n ")
        precondition(!blankOnly.contains(where: \.isTranslatable))

        // 2. Out-of-order batch response reassembly via clientIdentifier
        let en = Locale.Language(identifier: "en")
        let zh = Locale.Language(identifier: "zh-Hans")
        let outOfOrderResponses = [
            TranslationSession.Response(sourceLanguage: en, targetLanguage: zh, sourceText: "Cancel", targetText: "取消", clientIdentifier: "2"),
            TranslationSession.Response(sourceLanguage: en, targetLanguage: zh, sourceText: "Settings", targetText: "设置", clientIdentifier: "0"),
            TranslationSession.Response(sourceLanguage: en, targetLanguage: zh, sourceText: "OK", targetText: "好", clientIdentifier: "1")
        ]
        let reassembled = AppleTranslation.reassembleBatch(originals: ["Settings", "OK", "Cancel"], responses: outOfOrderResponses)
        precondition(reassembled == ["设置", "好", "取消"])

        // 3. Short-text source language inference
        precondition(AppleTranslation.inferSourceLanguageSync(for: "OK", target: .simplifiedChinese)?.languageCode?.identifier == "en")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "Apple", target: .simplifiedChinese)?.languageCode?.identifier == "en")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "hello", target: .simplifiedChinese)?.languageCode?.identifier == "en")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "Bonjour", target: .simplifiedChinese)?.languageCode?.identifier == "fr")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "Danke", target: .simplifiedChinese)?.languageCode?.identifier == "de")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "ありがとう", target: .simplifiedChinese)?.languageCode?.identifier == "ja")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "안녕하세요", target: .simplifiedChinese)?.languageCode?.identifier == "ko")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "Привет", target: .simplifiedChinese)?.languageCode?.identifier == "ru")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "مرحبا", target: .simplifiedChinese)?.languageCode?.identifier == "ar")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "繁體中文", target: .english)?.script == .hanTraditional)
        precondition(AppleTranslation.inferSourceLanguageSync(for: "In Japanese, ありがとう means thank you.", target: .simplifiedChinese)?.languageCode?.identifier == "en")
        precondition(AppleTranslation.inferSourceLanguageSync(for: "12345", target: .simplifiedChinese) == nil)

        // 4. Language equivalence helpers
        precondition(AppleTranslation.isSameLanguage(Locale.Language(identifier: "zh-Hans"), Locale.Language(identifier: "zh-CN")))
        precondition(!AppleTranslation.isSameLanguage(Locale.Language(identifier: "zh-Hans"), Locale.Language(identifier: "zh-Hant")))
        precondition(AppleTranslation.isSameLanguage(Locale.Language(identifier: "en"), Locale.Language(identifier: "en-GB")))
        precondition(AppleTranslation.isSameLanguage(Locale.Language(identifier: "ar"), Locale.Language(identifier: "ar-AE")))

        // 5. Complete TranslationError message mapping
        precondition(AppleTranslation.errorMessage(for: CancellationError()).contains("取消"))
        precondition(AppleTranslation.errorMessage(for: TranslationError.nothingToTranslate).contains("未找到"))
        precondition(AppleTranslation.errorMessage(for: TranslationError.unsupportedLanguagePairing).contains("语言组合"))
        precondition(AppleTranslation.errorMessage(for: TranslationError.unsupportedSourceLanguage).contains("原文语言"))
        precondition(AppleTranslation.errorMessage(for: TranslationError.unsupportedTargetLanguage).contains("译文语言"))
        precondition(AppleTranslation.errorMessage(for: TranslationError.unableToIdentifyLanguage).contains("无法识别"))
        precondition(AppleTranslation.errorMessage(for: TranslationError.internalError).contains("内部错误"))
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            precondition(AppleTranslation.errorMessage(for: TranslationError.notInstalled).contains("语言包"))
            precondition(AppleTranslation.errorMessage(for: TranslationError.alreadyCancelled).contains("取消"))
            precondition(AppleTranslation.isNotInstalledError(TranslationError.notInstalled))
            precondition(AppleTranslation.isFatalError(TranslationError.notInstalled))
            precondition(AppleTranslation.isFatalError(TranslationError.alreadyCancelled))
        }
        #endif

        // 6. Live LanguageAvailability preflight & direct batch translation (macOS 26+)
        if case .unsupported(let sameMsg) = await AppleTranslation.resolvePlan(sampleText: "Hello", source: .english, target: .english) {
            precondition(sameMsg.contains("相同"))
        } else {
            fatalError("Expected same-language unsupported plan")
        }
        if case .unsupported(let zhMsg) = await AppleTranslation.resolvePlan(sampleText: "你好", source: .simplifiedChinese, target: .traditionalChinese) {
            precondition(zhMsg.contains("简繁体"))
        } else {
            fatalError("Expected zh-Hans->zh-Hant unsupported plan")
        }
        #if compiler(>=6.2)
        if #available(macOS 26.0, *),
           await LanguageAvailability().status(from: en, to: zh) == .installed {
            let shortPlan = await AppleTranslation.resolvePlan(sampleText: "Apple", source: nil, target: .simplifiedChinese)
            guard case .direct(let src, _) = shortPlan, src.languageCode?.identifier == "en" else {
                fatalError("Expected direct en->zh plan for short word Apple, got \(shortPlan)")
            }
            let batchOut = try await AppleTranslation.translateBatchDirect(
                texts: ["Settings", "OK", "Cancel"],
                installedSource: en,
                target: zh
            )
            precondition(batchOut.count == 3 && batchOut.allSatisfy(\.hasNonWhitespace))
            print("Apple batch UI labels:", batchOut.joined(separator: " / "))
        }
        #endif
    }

    static func testSharedTextHelpers() {
        precondition(!"   \n\t\r  ".hasNonWhitespace)
        precondition("  a ".hasNonWhitespace)
        precondition("你好".hasNonWhitespace)
        precondition(CloudText.urlQueryEncode("a b+c/d") == "a%20b%2Bc%2Fd")
    }

    @MainActor
    static func waitForAppleOutcome(_ model: TranslationModel) async throws {
        for _ in 0..<500 {
            if model.appleJob != nil || model.output(for: SupplierConfig.appleID) != .translating { return }
            try await Task.sleep(for: .milliseconds(10))
        }
        fatalError("Apple translation start timed out")
    }

    @MainActor
    static func waitForAppleSettled(_ model: TranslationModel) async throws {
        for _ in 0..<500 {
            if model.output(for: SupplierConfig.appleID) != .translating { return }
            try await Task.sleep(for: .milliseconds(10))
        }
        fatalError("Apple translation completion timed out")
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

private final class LoopbackHTTPServer: @unchecked Sendable {
    enum Route: Sendable {
        case body(Int, Data)
        case redirect(String)
    }

    private let listener: NWListener
    private let queue = DispatchQueue(label: "com.termique.luqri.test-http")
    private let routes: [String: Route]
    let port: UInt16

    init(routes: [String: Route]) throws {
        self.routes = routes
        let params = NWParameters.tcp
        params.requiredLocalEndpoint = NWEndpoint.hostPort(host: .ipv4(.loopback), port: .any)
        let listener = try NWListener(using: params)
        self.listener = listener

        let ready = DispatchSemaphore(value: 0)
        let readyPort = OSAllocatedUnfairLock<UInt16>(initialState: 0)
        let queue = self.queue
        listener.stateUpdateHandler = { state in
            if case .ready = state {
                let bound = listener.port?.rawValue ?? 0
                readyPort.withLock { $0 = bound }
                ready.signal()
            } else if case .failed = state {
                ready.signal()
            }
        }
        listener.newConnectionHandler = { connection in
            Self.handle(connection, on: queue, routes: routes)
        }
        listener.start(queue: queue)
        ready.wait()
        let boundPort = readyPort.withLock { $0 }
        guard boundPort > 0 else { fatalError("Failed to bind loopback test HTTP server") }
        self.port = boundPort
    }

    func stop() {
        listener.cancel()
    }

    private static func handle(_ connection: NWConnection, on queue: DispatchQueue, routes: [String: Route]) {
        connection.start(queue: queue)
        connection.receive(minimumIncompleteLength: 1, maximumLength: 8192) { [routes] data, _, _, _ in
            let requestLine = data.flatMap { String(data: $0, encoding: .utf8) }?
                .split(separator: "\r\n", maxSplits: 1).first ?? ""
            let parts = requestLine.split(separator: " ")
            let path = parts.count >= 2 ? String(parts[1]) : "/"
            let response: Data
            switch routes[path] ?? .body(404, Data()) {
            case .body(let status, let body):
                let header = "HTTP/1.1 \(status) OK\r\nContent-Length: \(body.count)\r\nConnection: close\r\n\r\n"
                var buf = Data(header.utf8)
                buf.append(body)
                response = buf
            case .redirect(let location):
                let header = "HTTP/1.1 302 Found\r\nLocation: \(location)\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                response = Data(header.utf8)
            }
            connection.send(content: response, completion: .contentProcessed { _ in
                connection.cancel()
            })
        }
    }
}
