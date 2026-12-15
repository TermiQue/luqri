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
        testSuppliersAndMigration()
        testOpenAICompatibleHelpers()
        testEnhancedShortcuts()
        try await testUpdateCheckerV2()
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

        // 2. Strict schemaVersion 2 manifest validation.
        let validManifestJSON = """
        {
          "schemaVersion": 2,
          "version": "1.1.0",
          "packages": {
            "Luqri-macOS-arm64.dmg": {
              "size": 1142682,
              "sha256": "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df"
            },
            "Luqri-Setup-Windows-x64.exe": {
              "size": 2505837,
              "sha256": "326920a3cae336a0ff4e56e7aa93e50e2fbab5dd8ff49a103939e9bee9d511be"
            },
            "Luqri-Setup-Windows-arm64.exe": {
              "size": 2463113,
              "sha256": "e008dcd551b71fe4c0b87f91d9154f3d1d532c16df10ce7e296cb3592cd74017"
            }
          }
        }
        """
        let validData = Data(validManifestJSON.utf8)

        let available = UpdateChecker.parseManifest(data: validData, currentVersion: "1.0.4", architecture: .arm64)
        precondition(available.phase == .available)
        precondition(available.latestVersion == "1.1.0")
        precondition(available.target?.filename == "Luqri-macOS-arm64.dmg")
        precondition(available.target?.size == 1142682)
        precondition(available.target?.sha256 == "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df")
        precondition(available.target?.downloadURL == "https://github.com/TermiQue/luqri/releases/download/v1.1.0/Luqri-macOS-arm64.dmg")
        precondition(available.target?.releaseURL == "https://github.com/TermiQue/luqri/releases/tag/v1.1.0")

        // Equal or lower remote version must not downgrade.
        let upToDate = UpdateChecker.parseManifest(data: validData, currentVersion: "1.1.0", architecture: .arm64)
        precondition(upToDate.phase == .upToDate && upToDate.target == nil)
        let noDowngrade = UpdateChecker.parseManifest(data: validData, currentVersion: "1.2.0", architecture: .arm64)
        precondition(noDowngrade.phase == .upToDate && noDowngrade.target == nil)

        // Unsupported architecture must fail cleanly without target.
        let unsupportedArch = UpdateChecker.parseManifest(data: validData, currentVersion: "1.0.4", architecture: .unsupported)
        precondition(unsupportedArch.phase == .failed && unsupportedArch.target == nil)

        // UTF-8 BOM rejected.
        var bomData = Data([0xEF, 0xBB, 0xBF])
        bomData.append(validData)
        precondition(UpdateChecker.parseManifest(data: bomData, currentVersion: "1.0.4", architecture: .arm64).phase == .failed)

        // Invalid manifests: wrong schemaVersion, float schemaVersion, duplicate keys, extra fields, missing package, bad sha256/size.
        let invalidManifests: [String] = [
            validManifestJSON.replacingOccurrences(of: "\"schemaVersion\": 2", with: "\"schemaVersion\": 1"),
            validManifestJSON.replacingOccurrences(of: "\"schemaVersion\": 2", with: "\"schemaVersion\": 2.0"),
            validManifestJSON.replacingOccurrences(of: "\"schemaVersion\": 2", with: "\"schemaVersion\": true"),
            validManifestJSON.replacingOccurrences(of: "\"version\": \"1.1.0\"", with: "\"version\": \"v1.1.0\""),
            validManifestJSON.replacingOccurrences(of: "\"version\": \"1.1.0\"", with: "\"version\": \"1.1.0\", \"notes\": \"extra\""),
            validManifestJSON.replacingOccurrences(of: "\"version\": \"1.1.0\"", with: "\"version\": \"1.1.0\", \"version\": \"1.1.0\""),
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
                "Luqri-macOS-arm64.dmg": {
                  "size": 1142682,
                  "sha256": "bca8e368295bfc09e894ff4ebabafc18b8bb8f826d8d2d318ee7a4fdfd2089df"
                }
              }
            }
            """
        ]
        for bad in invalidManifests {
            let status = UpdateChecker.parseManifest(data: Data(bad.utf8), currentVersion: "1.0.4", architecture: .arm64)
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
            "/releases/download/v1.1.0/Luqri-macOS-arm64.dmg": .body(200, payload),
            "/releases/download/v1.1.0/bad-hash.dmg": .body(200, Data("corrupted-dmg-bytes-same-length!!".utf8)),
            "/releases/download/v1.1.0/bad-size.dmg": .body(200, Data("short".utf8)),
            "/releases/download/v1.1.0/insecure-redirect.dmg": .redirect("http://example.com/Luqri-macOS-arm64.dmg")
        ])
        defer { server.stop() }
        let baseURL = "http://127.0.0.1:\(server.port)"

        let goodTarget = UpdatePackageTarget(
            version: "1.1.0",
            filename: "Luqri-macOS-arm64.dmg",
            size: Int64(payload.count),
            sha256: digest,
            downloadURL: "\(baseURL)/releases/download/v1.1.0/Luqri-macOS-arm64.dmg",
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
            filename: "Luqri-macOS-arm64.dmg",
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
            filename: "Luqri-macOS-arm64.dmg",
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
            filename: "Luqri-macOS-arm64.dmg",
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

    static func testSharedTextHelpers() {
        precondition(!"   \n\t\r  ".hasNonWhitespace)
        precondition("  a ".hasNonWhitespace)
        precondition("你好".hasNonWhitespace)
        precondition(CloudText.urlQueryEncode("a b+c/d") == "a%20b%2Bc%2Fd")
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
