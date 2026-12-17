import AppKit
import Darwin
import ImageIO
import SwiftUI

@main
@MainActor
enum LuqriApp {
    static func loadAppIcon(size: NSSize) -> NSImage? {
        guard let iconFile = Bundle.main.object(forInfoDictionaryKey: "CFBundleIconFile") as? String,
              let url = Bundle.main.url(forResource: iconFile, withExtension: nil),
              let source = CGImageSourceCreateWithURL(url as CFURL, nil) else { return nil }
        let pixelSize = max(1, Int(ceil(max(size.width, size.height) * 2)))
        var index = 0
        var bestWidth = Int.max
        for candidate in 0..<CGImageSourceGetCount(source) {
            guard let properties = CGImageSourceCopyPropertiesAtIndex(source, candidate, nil) as? [CFString: Any],
                  let width = properties[kCGImagePropertyPixelWidth] as? Int,
                  width >= pixelSize, width < bestWidth else { continue }
            index = candidate
            bestWidth = width
        }
        let options = [kCGImageSourceCreateThumbnailFromImageAlways: true,
                       kCGImageSourceThumbnailMaxPixelSize: pixelSize] as CFDictionary
        guard let image = CGImageSourceCreateThumbnailAtIndex(source, index, options) else { return nil }
        return NSImage(cgImage: image, size: size)
    }

    static let brandIcon: NSImage? = {
        if let url = Bundle.main.url(forResource: "LuqriBrandIcon", withExtension: "png"),
           let image = NSImage(contentsOf: url) {
            return image
        }
        return loadAppIcon(size: NSSize(width: 32, height: 32))
    }()

    static let aboutAppIcon: NSImage? = loadAppIcon(size: NSSize(width: 40, height: 40))

    static func main() {
        signal(SIGPIPE, SIG_IGN)
        let application = NSApplication.shared
        let frontend = CommandLine.arguments.dropFirst().first == WindowProcess.launchArgument
        let channel = frontend ? WindowChannel(input: .standardInput, output: .standardOutput) : nil
        let delegate = AppController(frontendChannel: channel)
        application.delegate = delegate
        application.setActivationPolicy(.accessory)
        withExtendedLifetime(delegate) { application.run() }
    }
}

@MainActor
final class AppController: NSObject, NSApplicationDelegate, NSWindowDelegate, NSMenuDelegate, NSMenuItemValidation {
    private let frontendChannel: WindowChannel?
    private lazy var model = TranslationModel { [weak self] job in
        guard let self else { throw CancellationError() }
        let reply = try await self.request(.translate(text: job.text, supplier: job.supplier,
                                                       source: job.source, target: job.target))
        guard let text = reply.text else { throw CloudFailure("翻译服务未返回译文。") }
        return text
    }
    private lazy var screenshotCapture = ScreenshotCapture()
    private lazy var settingsPermissions = SettingsPermissions()
    private lazy var updateState = UpdateState()
    private lazy var settingsNavigation = SettingsNavigation()
    private lazy var selectedOCR = OCRProvider.selected()
    private lazy var imageSettings = ImageTranslateSettings()
    private var frontendProcess: WindowProcess?
    private var frontendRequests: [UUID: CheckedContinuation<WindowResult, any Error>] = [:]
    private var coreRequests: [UUID: Task<Void, Never>] = [:]
    private var pendingOCR: (id: UUID, provider: OCRProvider, screenshot: Screenshot)?
    private var frontendExiting = false
    private var frontendIsIdle: Bool {
        translationWindow == nil && imageTranslationWindow == nil && settingsWindow == nil
    }
    private var statusItem: NSStatusItem?
    private var updateMenuItem: NSMenuItem?
    private var updateStatus = UpdateStatus()
    private var updateTask: Task<Void, Never>?
    private var updateScheduleTask: Task<Void, Never>?
    private var shortcuts: GlobalShortcuts?
    private var applicationKeyMonitor: Any?
    private var ocrUsageTracking: Task<Void, Never>?
    private var translationPanel: UtilityPanel?
    private var translationWindow: (panel: UtilityPanel, hosting: NSHostingController<TranslationView>)?
    private lazy var translationPresentation = TranslationPresentation()
    private var translationScreenshot: UUID?
    private var translationResize: Task<Void, Never>?
    private var pendingTranslationSize: CGSize?
    private var translationHasTakenFocus = false
    private var imageTranslationPanel: ImageTranslationPanel?
    private var imageTranslationWindow: (panel: ImageTranslationPanel, hosting: NSHostingController<ImageTranslationView>)?
    private lazy var imageTranslationState = ImageTranslationState()
    private var imageTranslationHasTakenFocus = false
    private var imageFocusTask: Task<Void, Never>?
    private var imageTranslationTask: Task<Void, Never>?
    private var lastImageAnchor: CGPoint?
    private var temporarilyHiddenPanels: [NSPanel] = []
    private var settingsWindow: NSWindow?
    private weak var settingsAwaitingFocus: NSWindow?
    private var settingsRaiseTask: Task<Void, Never>?
    private var feedbackPanel: NSPanel?
    private var feedbackTask: Task<Void, Never>?
    private var work: Task<Void, Never>?
    private var permissionPrompt: PermissionPrompt?

    init(frontendChannel: WindowChannel?) {
        self.frontendChannel = frontendChannel
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        buildApplicationMenu()
        applicationKeyMonitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { [weak self] event in
            guard let self else { return event }
            return self.handleApplicationKey(event)
        }

        if let frontendChannel {
            shortcuts = GlobalShortcuts(action: { _ in }, sendEdit: { [weak frontendChannel] edit in
                frontendChannel?.send(.shortcutEdit(edit))
            })
            frontendChannel.start(receive: { [weak self] message in
                self?.handleFrontendMessage(message)
            }, disconnect: { [weak self] in
                self?.exitFrontend()
            })
        } else {
            let shortcuts = GlobalShortcuts(
                action: { [weak self] trigger in self?.perform(trigger) },
                onChange: { [weak self] in self?.shortcutsChanged() }
            )
            self.shortcuts = shortcuts
            shortcuts.install()
            buildMenu()
            updateStatus = UpdateChecker.startupStatus()
            refreshUpdateMenuItem()
            scheduleOCRUsageTracking()
            scheduleUpdateChecks()
            if updateStatus.phase == .updated {
                openSettings(section: .about)
            }
        }
    }

    private func openFrontend(_ message: WindowMessage, id: UUID) {
        do {
            let session: WindowProcess
            if let frontendProcess {
                session = frontendProcess
            } else {
                guard let executable = Bundle.main.executableURL else {
                    throw CloudFailure("找不到 Luqri 界面程序。")
                }
                session = try WindowProcess(executable: executable)
                frontendProcess = session
                session.channel.start(receive: { [weak self, weak session] message in
                    guard let self, let session, self.frontendProcess === session else { return }
                    self.handleCoreMessage(message, session: session)
                }, disconnect: { [weak self, weak session] in
                    guard let self, let session else { return }
                    self.frontendDisconnected(session)
                })
                if let shortcuts { session.channel.send(.shortcuts(shortcuts.snapshot)) }
                sendPermissionStatus(to: session)
                session.channel.send(.updateStatus(updateStatus))
            }
            session.opening.append((id, message))
            if !session.closing {
                switch message {
                case .showSettings, .showImageTranslation:
                    yieldActivationToFrontend(session)
                default:
                    break
                }
                session.channel.send(message)
            }
        } catch {
            pendingOCR = nil
            showOCRError("无法打开 Luqri 界面。\(error.localizedDescription)", at: NSEvent.mouseLocation)
        }
    }

    private func frontendDisconnected(_ session: WindowProcess) {
        guard frontendProcess === session else { return }
        frontendProcess = nil
        session.channel.close()
        for task in coreRequests.values { task.cancel() }
        coreRequests.removeAll()
        shortcuts?.resumeAfterRemoteRecording()

        if session.closing, session.mayRetryOpening, !session.opening.isEmpty {
            for opening in session.opening { openFrontend(opening.message, id: opening.id) }
            frontendProcess?.mayRetryOpening = false
        } else {
            pendingOCR = nil
            if !session.opening.isEmpty {
                showOCRError("无法打开 Luqri 界面，请重试。", at: NSEvent.mouseLocation)
            }
        }
    }

    private func handleCoreMessage(_ message: WindowMessage, session: WindowProcess) {
        switch message {
        case .opened(let id): session.opening.removeAll { $0.id == id }
        case .requestFocus: yieldActivationToFrontend(session)
        case .closing: session.closing = true
        case .discardScreenshot(let id):
            if pendingOCR?.id == id { pendingOCR = nil }
        case .quit: quit()
        case .shortcutEdit(let edit): shortcuts?.perform(edit)
        case .refreshPermissions:
            shortcuts?.reinstallIfNeeded()
            sendPermissionStatus(to: session)
        case .requestPermission(let permission): showPermissionPrompt(permission)
        case .credentialsChanged(let account):
            Task { await CloudMeter.invalidate(account) }
            if account == .volcengine { scheduleOCRUsageTracking() }
            if selectedOCR.meter?.account == account, (try? account.load()) == nil {
                selectedOCR = .appleVision
                UserDefaults.standard.set(OCRProvider.appleVision.rawValue, forKey: OCRProvider.preferenceKey)
            }
        case .ocrChanged(let provider): selectedOCR = provider
        case .imagePreferencesChanged: break
        case .checkForUpdates: checkForUpdates()
        case .startUpdateDownload: startUpdateDownload()
        case .cancelUpdateDownload: cancelUpdateDownload()
        case .reopenUpdateInstaller: reopenUpdateInstaller()
        case .autoCheckUpdatesChanged(let enabled):
            UpdateChecker.setAutoCheckEnabled(enabled)
            scheduleUpdateChecks()
        case .request(let id, let operation):
            guard coreRequests[id] == nil else { return }
            coreRequests[id] = Task { [weak self, weak session] in
                guard let self else { return }
                let reply: WindowResult
                do {
                    reply = try await self.perform(operation)
                } catch {
                    reply = WindowResult(error: error.localizedDescription)
                }
                guard !Task.isCancelled, let session, self.frontendProcess === session else { return }
                self.coreRequests[id] = nil
                session.channel.send(.result(id, reply))
            }
        case .cancel(let id): coreRequests.removeValue(forKey: id)?.cancel()
        default: break
        }
    }

    private func perform(_ operation: WindowOperation) async throws -> WindowResult {
        try Task.checkCancellation()
        switch operation {
        case .translate(let text, let supplier, let source, let target):
            let job = TranslationJob(text: text, supplier: supplier, source: source, target: target)
            switch supplier.kind {
            case .volcengine: return WindowResult(text: try await Volcengine.translate(job))
            case .aliyun: return WindowResult(text: try await Aliyun.translate(job))
            case .bilibili, .openAICompatible: return WindowResult(text: try await OpenAICompatibleTranslator.translate(job))
            case .google: return WindowResult(text: try await GoogleTranslator.translate(job))
            case .edge: return WindowResult(text: try await EdgeTranslator.translate(job))
            case .apple: throw CloudFailure("Apple 翻译需要翻译窗口。")
            }
        case .recognize(let id, let source):
            guard let pendingOCR, pendingOCR.id == id else { throw CancellationError() }
            self.pendingOCR = nil
            let text = try await pendingOCR.provider.recognize(pendingOCR.screenshot.takeImage(), source: source)
            return WindowResult(text: text)
        case .recognizeLines(let provider, let imagePNG, let source):
            let cgImage = try CloudOCRImage.decodeCGImage(from: imagePNG)
            let lines = try await provider.recognizeLines(cgImage, source: source)
            return WindowResult(ocrLines: lines)
        case .translateImage(let account, let jpegData, let source, let target):
            let data: Data = switch account {
            case .aliyun: try await Aliyun.translateImage(jpegData: jpegData, source: source, target: target)
            case .volcengine: try await Volcengine.translateImage(jpegData: jpegData, source: source, target: target)
            }
            return WindowResult(imageData: data)
        case .usage(let meter, let forceRefresh):
            let usage = try await meter.read(meter.account.load(), forceRefresh: forceRefresh)
            return WindowResult(used: usage.used, note: usage.note)
        case .checkCapabilities(let account):
            let caps: ProviderCapabilities = switch account {
            case .aliyun: try await Aliyun.checkCapabilities()
            case .volcengine: try await Volcengine.checkCapabilities()
            }
            return WindowResult(capabilities: caps)
        }
    }

    private func handleFrontendMessage(_ message: WindowMessage) {
        guard !frontendExiting else { return }
        switch message {
        case .showSettings(let id, let section):
            openSettings(section: section.flatMap(SettingsSection.init(rawValue:)))
            frontendChannel?.send(.opened(id))
        case .showTranslation(let id, let input, let screenshot):
            if let screenshot {
                showTranslation(appearance: NSAppearance(named: .aqua), screenshot: screenshot) { [weak self] in
                    guard let self else { throw CancellationError() }
                    let reply = try await self.request(.recognize(screenshot, source: self.model.source))
                    guard let text = reply.text else { throw OCRFailure.noText }
                    return text
                }
            } else {
                showTranslation(input)
            }
            frontendChannel?.send(.opened(id))
        case .showImageTranslation(let id, let imagePNG, let anchorX, let anchorY):
            restoreTemporarilyHiddenPanels()
            showImageTranslation(imagePNG: imagePNG, anchor: CGPoint(x: anchorX, y: anchorY))
            frontendChannel?.send(.opened(id))
        case .closeTranslation: closeTranslation()
        case .closeImageTranslation: closeImageTranslation()
        case .prepareForCapture: prepareFrontendForCapture()
        case .finishCapture: restoreTemporarilyHiddenPanels()
        case .quit: exitFrontend()
        case .shortcuts(let snapshot): shortcuts?.update(from: snapshot)
        case .permissions(let granted, let loginItem):
            settingsPermissions.granted = granted
            settingsPermissions.loginItem = loginItem
        case .updateStatus(let status):
            updateState.status = status
        case .result(let id, let result):
            guard let pending = frontendRequests.removeValue(forKey: id) else { return }
            if let error = result.error { pending.resume(throwing: CloudFailure(error)) }
            else { pending.resume(returning: result) }
        default: break
        }
    }

    private func request(_ operation: WindowOperation) async throws -> WindowResult {
        guard let frontendChannel, !frontendExiting else { throw CancellationError() }
        let id = UUID()
        return try await withTaskCancellationHandler {
            try Task.checkCancellation()
            return try await withCheckedThrowingContinuation { continuation in
                frontendRequests[id] = continuation
                frontendChannel.send(.request(id, operation))
            }
        } onCancel: {
            Task { @MainActor [weak self] in
                guard let self, let pending = self.frontendRequests.removeValue(forKey: id) else { return }
                pending.resume(throwing: CancellationError())
                self.frontendChannel?.send(.cancel(id))
            }
        }
    }

    private func yieldActivationToFrontend(_ session: WindowProcess) {
        let pid = session.process.processIdentifier
        guard pid > 0, let app = NSRunningApplication(processIdentifier: pid) else { return }
        NSApp.yieldActivation(to: app)
        app.activate()
    }

    private func sendPermissionStatus(to session: WindowProcess) {
        session.channel.send(.permissions(Set(AppPermission.privacyPermissions.filter(\.isGranted)), loginItem: .current))
    }

    private func shortcutsChanged() {
        refreshMenuShortcuts()
        if let shortcuts { frontendProcess?.channel.send(.shortcuts(shortcuts.snapshot)) }
    }

    private func exitFrontendIfIdle() {
        guard frontendChannel != nil, frontendIsIdle else { return }
        Task { @MainActor [weak self] in
            guard let self, self.frontendIsIdle else { return }
            self.exitFrontend()
        }
    }

    private func exitFrontend() {
        guard let frontendChannel, !frontendExiting else { return }
        frontendExiting = true
        for continuation in frontendRequests.values { continuation.resume(throwing: CancellationError()) }
        frontendRequests.removeAll()
        frontendChannel.send(.closing)
        frontendChannel.close {
            NSApp.terminate(nil)
        }
    }

    private func scheduleOCRUsageTracking() {
        ocrUsageTracking?.cancel()
        ocrUsageTracking = nil
        guard let credentials = try? CloudAccount.volcengine.load() else { return }
        ocrUsageTracking = Task(priority: .utility) {
            let clock = ContinuousClock()
            while !Task.isCancelled {
                _ = try? await VolcengineOCR.usage.read(credentials)
                try? await clock.sleep(for: .seconds(3_600), tolerance: .seconds(60))
            }
        }
    }

    private func scheduleUpdateChecks() {
        updateScheduleTask?.cancel()
        updateScheduleTask = nil
        guard frontendChannel == nil, UpdateChecker.isAutoCheckEnabled() else { return }
        let initialDelay: Duration = UpdateChecker.hasDebugURLOverride ? .milliseconds(500) : .seconds(8)
        updateScheduleTask = Task(priority: .utility) { [weak self] in
            let clock = ContinuousClock()
            try? await clock.sleep(for: initialDelay)
            while !Task.isCancelled {
                await MainActor.run { self?.checkForUpdates(silent: true) }
                try? await clock.sleep(for: .seconds(6 * 3_600), tolerance: .seconds(300))
            }
        }
    }

    private func checkForUpdates(silent: Bool = false) {
        guard frontendChannel == nil else {
            frontendChannel?.send(.checkForUpdates)
            return
        }
        if updateTask != nil { return }
        if silent && (updateStatus.isBusy || updateStatus.phase == .readyToInstall) { return }
        if !silent {
            var checking = UpdateStatus(phase: .checking, currentVersion: updateStatus.currentVersion)
            checking.target = updateStatus.target
            publishUpdateStatus(checking)
        }
        updateTask = Task(priority: .utility) { [weak self] in
            let result = await UpdateChecker.check()
            await MainActor.run {
                guard let self else { return }
                self.updateTask = nil
                guard !Task.isCancelled else { return }
                if silent {
                    if result.phase == .failed {
                        // Keep prior state quiet on background network failures.
                        return
                    }
                    if self.updateStatus.phase == .updated && result.phase == .upToDate {
                        // Preserve post-restart update confirmation banner until user acts.
                        return
                    }
                }
                self.publishUpdateStatus(result)
            }
        }
    }

    private func startUpdateDownload() {
        guard frontendChannel == nil else {
            frontendChannel?.send(.startUpdateDownload)
            return
        }
        guard updateTask == nil, let pinnedTarget = updateStatus.target else { return }

        let downloading = UpdateStatus(
            phase: .downloading,
            currentVersion: updateStatus.currentVersion,
            target: pinnedTarget,
            downloadedBytes: 0,
            totalBytes: pinnedTarget.size
        )
        publishUpdateStatus(downloading)

        updateTask = Task(priority: .utility) { [weak self] in
            do {
                let stagedURL = try await UpdateChecker.downloadAndVerify(
                    target: pinnedTarget,
                    onProgress: { [weak self] downloaded, total in
                        Task { @MainActor [weak self] in
                            guard let self,
                                  self.updateStatus.phase == .downloading,
                                  self.updateStatus.target == pinnedTarget else { return }
                            var progress = self.updateStatus
                            progress.downloadedBytes = downloaded
                            progress.totalBytes = total
                            self.publishUpdateStatus(progress)
                        }
                    },
                    onVerifying: { [weak self] in
                        Task { @MainActor [weak self] in
                            guard let self,
                                  self.updateStatus.phase == .downloading,
                                  self.updateStatus.target == pinnedTarget else { return }
                            var verifying = self.updateStatus
                            verifying.phase = .verifying
                            verifying.downloadedBytes = pinnedTarget.size
                            verifying.totalBytes = pinnedTarget.size
                            self.publishUpdateStatus(verifying)
                        }
                    }
                )
                await MainActor.run {
                    guard let self else { return }
                    self.updateTask = nil
                    guard !Task.isCancelled else { return }
                    if NSWorkspace.shared.open(stagedURL) {
                        UpdateChecker.recordPendingUpdate(
                            from: self.updateStatus.currentVersion,
                            target: pinnedTarget.version
                        )
                        let ready = UpdateStatus(
                            phase: .readyToInstall,
                            currentVersion: self.updateStatus.currentVersion,
                            target: pinnedTarget,
                            downloadedBytes: pinnedTarget.size,
                            totalBytes: pinnedTarget.size,
                            stagedDMGPath: stagedURL.path
                        )
                        self.publishUpdateStatus(ready)
                    } else {
                        let failed = UpdateStatus(
                            phase: .failed,
                            currentVersion: self.updateStatus.currentVersion,
                            target: pinnedTarget,
                            totalBytes: pinnedTarget.size,
                            error: "安装包已通过校验，但无法打开 DMG，请重试或前往发布页手动下载。"
                        )
                        self.publishUpdateStatus(failed)
                    }
                }
            } catch is CancellationError {
                await MainActor.run {
                    guard let self else { return }
                    self.updateTask = nil
                    let restored = UpdateStatus(
                        phase: .available,
                        currentVersion: self.updateStatus.currentVersion,
                        target: pinnedTarget,
                        downloadedBytes: 0,
                        totalBytes: pinnedTarget.size
                    )
                    self.publishUpdateStatus(restored)
                }
            } catch {
                let message = (error as? LocalizedError)?.errorDescription ?? "下载或校验安装包失败，请重试。"
                await MainActor.run {
                    guard let self else { return }
                    self.updateTask = nil
                    let failed = UpdateStatus(
                        phase: .failed,
                        currentVersion: self.updateStatus.currentVersion,
                        target: pinnedTarget,
                        totalBytes: pinnedTarget.size,
                        error: message
                    )
                    self.publishUpdateStatus(failed)
                }
            }
        }
    }

    private func cancelUpdateDownload() {
        guard frontendChannel == nil else {
            frontendChannel?.send(.cancelUpdateDownload)
            return
        }
        guard updateStatus.phase == .downloading || updateStatus.phase == .verifying else { return }
        updateTask?.cancel()
    }

    private func reopenUpdateInstaller() {
        guard frontendChannel == nil else {
            frontendChannel?.send(.reopenUpdateInstaller)
            return
        }
        guard updateTask == nil,
              let pinnedTarget = updateStatus.target,
              let stagedPath = updateStatus.stagedDMGPath else { return }
        let url = URL(fileURLWithPath: stagedPath)
        updateTask = Task(priority: .utility) { [weak self] in
            do {
                try await UpdateChecker.verifyPackageFile(
                    at: url,
                    expectedSize: pinnedTarget.size,
                    expectedSHA256: pinnedTarget.sha256
                )
                await MainActor.run {
                    guard let self else { return }
                    self.updateTask = nil
                    guard !Task.isCancelled else { return }
                    if !NSWorkspace.shared.open(url) {
                        let failed = UpdateStatus(
                            phase: .failed,
                            currentVersion: self.updateStatus.currentVersion,
                            target: pinnedTarget,
                            totalBytes: pinnedTarget.size,
                            error: "无法打开已校验的 DMG，请重试或前往发布页手动下载。"
                        )
                        self.publishUpdateStatus(failed)
                    }
                }
            } catch {
                try? FileManager.default.removeItem(at: url)
                await MainActor.run {
                    guard let self else { return }
                    self.updateTask = nil
                    let failed = UpdateStatus(
                        phase: .failed,
                        currentVersion: self.updateStatus.currentVersion,
                        target: pinnedTarget,
                        totalBytes: pinnedTarget.size,
                        error: "已下载的安装包已失效或被改动，请点击重试重新下载。"
                    )
                    self.publishUpdateStatus(failed)
                }
            }
        }
    }

    private func publishUpdateStatus(_ status: UpdateStatus) {
        updateStatus = status
        refreshUpdateMenuItem()
        frontendProcess?.channel.send(.updateStatus(status))
    }

    private func handleApplicationKey(_ event: NSEvent) -> NSEvent? {
        guard shortcuts?.recording == nil else { return event }
        if Shortcut.isSettingsEvent(event) {
            if !event.isARepeat { showSettings() }
            return nil
        }
        let window = event.window ?? NSApp.keyWindow
        if permissionPrompt?.containsWindow(window) == true, Shortcut.isEscapeEvent(event) {
            if !event.isARepeat { permissionPrompt?.dismiss() }
            return nil
        }
        if let key = Shortcut.commandKey(for: event) {
            switch key {
            case "w" where canClose(window):
                if !event.isARepeat { closeWindow(window) }
                return nil
            case "m" where window != nil && window === settingsWindow:
                if !event.isARepeat { window?.performMiniaturize(nil) }
                return nil
            case "h":
                if !event.isARepeat { NSApp.hide(nil) }
                return nil
            case "q":
                if !event.isARepeat { quit() }
                return nil
            default: break
            }
        }
        if let window, window === settingsWindow {
            if Shortcut.isEscapeEvent(event) {
                if !event.isARepeat { window.performClose(nil) }
                return nil
            }
            if Shortcut.isPasteEvent(event), let editor = window.firstResponder as? NSTextView, editor.isEditable {
                if !event.isARepeat, !Clipboard.pasteCredential(into: editor) { NSSound.beep() }
                return nil
            }
        }
        if let panel = imageTranslationPanel, window === panel, !panel.isContextMenuOpen, Shortcut.isEscapeEvent(event) {
            if !event.isARepeat { closeImageTranslation() }
            return nil
        }
        return event
    }

    func applicationWillTerminate(_ notification: Notification) {
        ocrUsageTracking?.cancel()
        updateScheduleTask?.cancel()
        updateTask?.cancel()
        if frontendChannel == nil {
            UpdateChecker.cleanupPartialFiles()
        }
        if let session = frontendProcess {
            session.channel.send(.quit)
            session.channel.close()
        }
        shortcuts?.uninstall()
        if let applicationKeyMonitor { NSEvent.removeMonitor(applicationKeyMonitor) }
    }

    func applicationDidChangeScreenParameters(_ notification: Notification) {
        if frontendChannel == nil { screenshotCapture.invalidateContentFilter() }
    }

    func applicationDidBecomeActive(_ notification: Notification) {
        shortcuts?.reinstallIfNeeded()
        if let window = settingsAwaitingFocus {
            window.makeKeyAndOrderFront(nil)
            if window.isKeyWindow {
                if window.firstResponder == nil || window.firstResponder === window,
                   let target = window.initialFirstResponder {
                    window.makeFirstResponder(target)
                }
                finishSettingsRaise(window)
            }
        }
        if let panel = translationPanel, !translationHasTakenFocus {
            panel.makeKeyAndOrderFront(nil)
            if panel.isKeyWindow { translationHasTakenFocus = true }
        }
        if let panel = imageTranslationPanel, !imageTranslationHasTakenFocus {
            panel.makeKeyAndOrderFront(nil)
            if panel.isKeyWindow {
                if panel.firstResponder == nil || panel.firstResponder === panel,
                   let target = panel.initialFirstResponder {
                    panel.makeFirstResponder(target)
                }
                imageTranslationHasTakenFocus = true
                cancelImageFocusRaise()
            }
        }
    }

    func applicationDidResignActive(_ notification: Notification) {
        shortcuts?.cancelRecording()
        dismissUnpinnedTranslation()
        dismissUnpinnedImageTranslation()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        if frontendChannel == nil {
            showSettings()
            return false
        }
        if translationPanel != nil, !translationHasTakenFocus { return false }
        if imageTranslationPanel != nil, !imageTranslationHasTakenFocus { return false }
        guard let window = settingsWindow else { return true }
        focusSettings(window)
        return false
    }

    private enum StatusMenuIcon {
        case lucide(String)
    }

    private func buildMenu() {
        let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.image = LucideIcon.menuImage("languages", size: 18)
        item.button?.toolTip = "Luqri"
        item.button?.setAccessibilityLabel("Luqri")
        let menu = NSMenu()
        menu.autoenablesItems = false
        menu.delegate = self
        for command in Command.allCases {
            let iconName: String = switch command {
            case .translate: "languages"
            case .recognize: "scan-text"
            case .screenshotTranslate: "scan-search"
            case .imageTranslate: "image"
            }
            addItem(command.title, icon: .lucide(iconName), action: #selector(runCommand(_:)), to: menu) { entry in
                entry.tag = Int(command.rawValue)
            }
        }
        menu.addItem(.separator())
        addItem("设置…", icon: .lucide("settings-2"), action: #selector(showSettings), to: menu)
        addItem("退出 Luqri", icon: .lucide("log-out"), action: #selector(quit), to: menu)
        item.menu = menu
        statusItem = item
        refreshMenuShortcuts()
    }

    func menuNeedsUpdate(_ menu: NSMenu) {
        for item in menu.items {
            guard let icon = item.representedObject as? StatusMenuIcon else { continue }
            switch icon {
            case .lucide(let name):
                item.image = LucideIcon.menuImage(name, size: 16)
            }
            item.representedObject = nil
        }
        menu.delegate = nil
    }

    private func refreshUpdateMenuItem() {
        guard let menu = statusItem?.menu else { return }
        let title: String? = switch updateStatus.phase {
        case .available: updateStatus.latestVersion.map { "发现新版本 v\($0)" }
        case .downloading: updateStatus.latestVersion.map { "正在下载更新 v\($0)…" }
        case .verifying: updateStatus.latestVersion.map { "正在校验更新 v\($0)…" }
        case .readyToInstall: updateStatus.latestVersion.map { "安装包已就绪 v\($0)" }
        default: nil
        }
        var changed = false
        if let title {
            if let existing = updateMenuItem {
                if existing.title != title {
                    existing.title = title
                    changed = true
                }
            } else {
                let item = NSMenuItem(title: title, action: #selector(showUpdateSettings), keyEquivalent: "")
                item.target = self
                item.image = LucideIcon.menuImage("circle-arrow-up", size: 16)
                let insertIndex = max(0, menu.items.count - 1)
                menu.insertItem(item, at: insertIndex)
                updateMenuItem = item
                changed = true
            }
        } else if let existing = updateMenuItem {
            menu.removeItem(existing)
            updateMenuItem = nil
            changed = true
        }
        if changed {
            refreshMenuShortcuts()
        }
    }

    @objc private func showUpdateSettings() {
        openSettings(section: .about)
    }

    private func refreshMenuShortcuts() {
        guard let shortcuts, let menu = statusItem?.menu else { return }
        let titleFont = NSFont.menuFont(ofSize: 0)
        let badgeFont = NSFont.monospacedSystemFont(ofSize: 12, weight: .regular)
        let titleAttributes: [NSAttributedString.Key: Any] = [.font: titleFont]
        let badgeAttributes: [NSAttributedString.Key: Any] = [
            .font: badgeFont,
            .foregroundColor: NSColor.secondaryLabelColor
        ]

        var maxCommandTitleWidth: CGFloat = 0
        var maxBadgeWidth: CGFloat = 0
        var maxOtherTitleWidth: CGFloat = 0
        for item in menu.items where !item.isSeparatorItem {
            if let command = Command(rawValue: UInt32(item.tag)) {
                let titleWidth = (command.title as NSString).size(withAttributes: titleAttributes).width
                maxCommandTitleWidth = max(maxCommandTitleWidth, titleWidth)
                if !shortcuts.failed.contains(command) {
                    let badge = shortcuts.binding(for: command).label
                    let badgeWidth = (badge as NSString).size(withAttributes: badgeAttributes).width
                    maxBadgeWidth = max(maxBadgeWidth, badgeWidth)
                }
            } else {
                let titleWidth = (item.title as NSString).size(withAttributes: titleAttributes).width
                maxOtherTitleWidth = max(maxOtherTitleWidth, titleWidth)
            }
        }

        let tabLocation = max(144, ceil(maxCommandTitleWidth + 24 + maxBadgeWidth), ceil(maxOtherTitleWidth))
        let paragraphStyle = NSMutableParagraphStyle()
        paragraphStyle.tabStops = [NSTextTab(textAlignment: .right, location: tabLocation)]

        for item in menu.items {
            guard let command = Command(rawValue: UInt32(item.tag)) else { continue }
            item.keyEquivalent = ""
            item.keyEquivalentModifierMask = []
            if shortcuts.failed.contains(command) {
                item.attributedTitle = nil
                item.title = command.title
            } else {
                let binding = shortcuts.binding(for: command)
                let title = NSMutableAttributedString(string: command.title, attributes: titleAttributes)
                title.append(NSAttributedString(string: "\t\(binding.label)", attributes: badgeAttributes))
                title.addAttribute(.paragraphStyle, value: paragraphStyle, range: NSRange(location: 0, length: title.length))
                item.attributedTitle = title
            }
        }
    }

    private func buildApplicationMenu() {
        let menu = NSMenu()
        let appItem = NSMenuItem()
        let appMenu = NSMenu(title: "Luqri")
        let about = NSMenuItem(title: "关于 Luqri", action: #selector(showUpdateSettings), keyEquivalent: "")
        about.target = self
        appMenu.addItem(about)
        appMenu.addItem(.separator())
        let settings = NSMenuItem(title: "设置…", action: #selector(showSettings), keyEquivalent: ",")
        settings.target = self
        appMenu.addItem(settings)
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "隐藏 Luqri", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h").target = NSApp
        let hideOthers = appMenu.addItem(
            withTitle: "隐藏其他", action: #selector(NSApplication.hideOtherApplications(_:)), keyEquivalent: "h"
        )
        hideOthers.keyEquivalentModifierMask = [.command, .option]
        hideOthers.target = NSApp
        appMenu.addItem(withTitle: "全部显示", action: #selector(NSApplication.unhideAllApplications(_:)), keyEquivalent: "").target = NSApp
        appMenu.addItem(.separator())
        appMenu.addItem(withTitle: "退出 Luqri", action: #selector(quit), keyEquivalent: "q").target = self
        appItem.submenu = appMenu
        menu.addItem(appItem)

        let fileItem = NSMenuItem()
        let fileMenu = NSMenu(title: "文件")
        fileMenu.addItem(withTitle: "关闭", action: #selector(closeFrontWindow), keyEquivalent: "w").target = self
        fileItem.submenu = fileMenu
        menu.addItem(fileItem)

        let editItem = NSMenuItem()
        let editMenu = NSMenu(title: "编辑")
        editMenu.addItem(withTitle: "撤销", action: Selector(("undo:")), keyEquivalent: "z")
        let redo = editMenu.addItem(withTitle: "重做", action: Selector(("redo:")), keyEquivalent: "z")
        redo.keyEquivalentModifierMask = [.command, .shift]
        editMenu.addItem(.separator())
        editMenu.addItem(withTitle: "剪切", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
        editMenu.addItem(withTitle: "复制", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
        editMenu.addItem(withTitle: "粘贴", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
        editMenu.addItem(withTitle: "全选", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
        editItem.submenu = editMenu
        menu.addItem(editItem)

        let windowItem = NSMenuItem()
        let windowMenu = NSMenu(title: "窗口")
        windowMenu.addItem(withTitle: "最小化", action: #selector(minimizeSettings), keyEquivalent: "m").target = self
        windowMenu.addItem(withTitle: "缩放", action: #selector(zoomSettings), keyEquivalent: "").target = self
        windowItem.submenu = windowMenu
        menu.addItem(windowItem)
        NSApp.mainMenu = menu
        NSApp.windowsMenu = windowMenu
    }

    func validateMenuItem(_ menuItem: NSMenuItem) -> Bool {
        let window = NSApp.keyWindow
        switch menuItem.action {
        case #selector(closeFrontWindow): return canClose(window)
        case #selector(minimizeSettings), #selector(zoomSettings): return window != nil && window === settingsWindow
        default: return true
        }
    }

    private func canClose(_ window: NSWindow?) -> Bool {
        guard let window, window.attachedSheet == nil else { return false }
        return window === settingsWindow
            || window === translationPanel
            || window === imageTranslationPanel
            || permissionPrompt?.containsWindow(window) == true
    }

    private func closeWindow(_ window: NSWindow?) {
        guard let window else { return }
        if window === translationPanel { closeTranslation() }
        else if window === imageTranslationPanel { closeImageTranslation() }
        else if window === settingsWindow { window.performClose(nil) }
        else if permissionPrompt?.containsWindow(window) == true { permissionPrompt?.dismiss() }
    }

    @objc private func closeFrontWindow() { closeWindow(NSApp.keyWindow) }

    @objc private func minimizeSettings() {
        if let window = NSApp.keyWindow, window === settingsWindow { window.performMiniaturize(nil) }
    }

    @objc private func zoomSettings() {
        if let window = NSApp.keyWindow, window === settingsWindow { window.performZoom(nil) }
    }

    private func addItem(
        _ title: String, icon: StatusMenuIcon, action: Selector, to menu: NSMenu,
        configure: (NSMenuItem) -> Void = { _ in }
    ) {
        let item = NSMenuItem(title: title, action: action, keyEquivalent: "")
        item.representedObject = icon
        item.target = self
        configure(item)
        menu.addItem(item)
    }

    @objc private func runCommand(_ sender: NSMenuItem) {
        if let command = Command(rawValue: UInt32(sender.tag)) {
            perform(ShortcutTrigger(command: command))
        }
    }

    @objc private func quit() {
        if let frontendChannel { frontendChannel.send(.quit) }
        else { NSApp.terminate(nil) }
    }

    private func perform(_ trigger: ShortcutTrigger) {
        cancelWork()
        switch trigger.command {
        case .translate:
            translateSelection(preCopyPasteboardChangeCount: trigger.preCopyPasteboardChangeCount)
        case .recognize:
            captureForOCR { provider, screenshot in
                let text = try await provider.recognize(screenshot.takeImage())
                try Task.checkCancellation()
                Clipboard.write(text)
            }
        case .screenshotTranslate:
            captureForOCR(keepsFocus: true) { [weak self] provider, screenshot in
                guard let self else { return }
                let id = UUID()
                self.pendingOCR = (id, provider, screenshot)
                self.openFrontend(.showTranslation(id, input: nil, screenshot: id), id: id)
            }
        case .imageTranslate:
            captureForImageTranslation()
        }
    }

    private func cancelWork() {
        work?.cancel()
        work = nil
        pendingOCR = nil
        screenshotCapture.cancelSelection()
        clearFeedback()
    }

    private func translateSelection(preCopyPasteboardChangeCount: Int? = nil) {
        guard AppPermission.accessibility.isGranted else {
            showPermissionPrompt(.accessibility) { [weak self] in self?.showTranslation() }
            return
        }
        closePermissionPrompt()
        guard let pid = NSWorkspace.shared.frontmostApplication?.processIdentifier,
              pid != ProcessInfo.processInfo.processIdentifier,
              pid != frontendProcess?.process.processIdentifier else {
            showTranslation()
            return
        }
        let mouse = NSEvent.mouseLocation
        let top = NSScreen.screens.first?.frame.maxY ?? CGDisplayBounds(CGMainDisplayID()).height
        let point = CGPoint(x: mouse.x, y: top - mouse.y)
        work = Task(priority: .userInitiated) { [weak self] in
            let text: String?
            switch await SelectedText.read(from: pid, at: point) {
            case let .text(selection): text = selection
            case .unavailable:
                if let preCopyPasteboardChangeCount {
                    text = await Clipboard.readRecentPhysicalCopy(since: preCopyPasteboardChangeCount, from: pid)
                } else {
                    text = await Clipboard.copySelection(from: pid)
                }
            case .protected: text = nil
            }
            guard let self, !Task.isCancelled else { return }
            self.work = nil
            let selection = NSWorkspace.shared.frontmostApplication?.processIdentifier == pid ? text : nil
            self.showTranslation(selection)
        }
    }

    private func captureForOCR(
        keepsFocus: Bool = false, process: @escaping (OCRProvider, Screenshot) async throws -> Void
    ) {
        guard AppPermission.screenRecording.isGranted else {
            showPermissionPrompt(.screenRecording)
            return
        }
        closePermissionPrompt()
        let previousApp = keepsFocus ? NSWorkspace.shared.frontmostApplication : nil
        frontendProcess?.channel.send(.prepareForCapture)
        let provider = selectedOCR
        work = Task(priority: .userInitiated) { [weak self] in
            guard let self else { return }
            var anchor = NSEvent.mouseLocation
            defer {
                self.frontendProcess?.channel.send(.finishCapture)
                if !Task.isCancelled { self.work = nil }
            }
            do {
                guard let screenshot = try await self.screenshotCapture.capture(
                    keepsFocus: keepsFocus, maximumPixelDimension: provider.maximumCaptureDimension,
                    excluding: self.frontendProcess?.process.processIdentifier
                ) else { return }
                try Task.checkCancellation()
                anchor = screenshot.anchor
                try await process(provider, screenshot)
            } catch ScreenshotCapture.Failure.permissionDenied {
                if !Task.isCancelled { self.showPermissionPrompt(.screenRecording) }
            } catch is CancellationError {
                if !Task.isCancelled { ScreenshotCapture.restoreFocus(to: previousApp) }
            } catch {
                guard !Task.isCancelled else { return }
                ScreenshotCapture.restoreFocus(to: previousApp)
                let message = (error as? LocalizedError)?.errorDescription ?? "截图或识别失败，请重新框选。"
                self.showOCRError(message, at: anchor)
            }
        }
    }

    private func captureForImageTranslation() {
        guard AppPermission.screenRecording.isGranted else {
            showPermissionPrompt(.screenRecording)
            return
        }
        closePermissionPrompt()
        let previousApp = NSWorkspace.shared.frontmostApplication
        frontendProcess?.channel.send(.prepareForCapture)

        let imgPrefs = ImageTranslatePreferences.load()
        let loadedSuppliers = SupplierStore.load().suppliers
        let availableOCR: [OCRProvider] = loadedSuppliers.compactMap { supplier in
            guard supplier.isOCREnabled, let ocr = supplier.ocrProvider,
                  supplier.isConfigured(hasCredential: supplier.hasStoredCredential()) else { return nil }
            return ocr
        }
        let stitchOCR = imgPrefs.activeStitchOCRProvider(available: availableOCR, fallback: selectedOCR)
        let maxDim: Int? = (imgPrefs.mode == .stitched && stitchOCR == .appleVision)
            ? nil : CloudOCRImage.maximumDimension

        work = Task(priority: .userInitiated) { [weak self] in
            guard let self else { return }
            var anchor = NSEvent.mouseLocation
            defer {
                self.frontendProcess?.channel.send(.finishCapture)
                if !Task.isCancelled { self.work = nil }
            }
            do {
                guard let screenshot = try await self.screenshotCapture.capture(
                    keepsFocus: true, maximumPixelDimension: maxDim,
                    excluding: self.frontendProcess?.process.processIdentifier
                ) else { return }
                try Task.checkCancellation()
                anchor = screenshot.anchor
                let cgImage = screenshot.takeImage()
                let pngData = try await Task.detached(priority: .userInitiated) {
                    try CloudOCRImage.encodePNG(cgImage)
                }.value
                try Task.checkCancellation()
                let id = UUID()
                self.openFrontend(
                    .showImageTranslation(id, imagePNG: pngData, anchorX: Double(anchor.x), anchorY: Double(anchor.y)),
                    id: id
                )
            } catch ScreenshotCapture.Failure.permissionDenied {
                if !Task.isCancelled { self.showPermissionPrompt(.screenRecording) }
            } catch is CancellationError {
                if !Task.isCancelled { ScreenshotCapture.restoreFocus(to: previousApp) }
            } catch {
                guard !Task.isCancelled else { return }
                ScreenshotCapture.restoreFocus(to: previousApp)
                let message = (error as? LocalizedError)?.errorDescription ?? "无法截取选区，请重新框选。"
                self.showOCRError(message, at: anchor)
            }
        }
    }

    private func showPermissionPrompt(_ permission: AppPermission, onLater: (() -> Void)? = nil) {
        if let prompt = permissionPrompt, prompt.permission == permission {
            if let onLater { prompt.onLater = onLater }
            prompt.present()
            return
        }
        closePermissionPrompt()
        let prompt = PermissionPrompt(permission: permission)
        prompt.onLater = onLater
        prompt.onDismiss = { [weak self] in self?.permissionPrompt = nil }
        permissionPrompt = prompt
        prompt.present()
    }

    private func closePermissionPrompt() {
        permissionPrompt?.close()
        permissionPrompt = nil
    }

    private func showTranslation(
        _ input: String? = nil, appearance: NSAppearance? = nil, screenshot: UUID? = nil,
        loadInput: (() async throws -> String)? = nil
    ) {
        guard frontendChannel != nil else {
            let id = UUID()
            openFrontend(.showTranslation(id, input: input, screenshot: nil), id: id)
            return
        }
        let screen = NSScreen.main ?? NSScreen.screens.first
        if let window = settingsAwaitingFocus { finishSettingsRaise(window) }
        closeTranslation(checkForExit: false)
        let window = translationWindow ?? makeTranslationWindow()
        translationWindow = window
        let panel = window.panel
        translationPresentation.availableHeight = screen?.visibleFrame.insetBy(dx: 8, dy: 8).height ?? .greatestFiniteMagnitude
        panel.appearance = appearance
        panel.level = .floating
        panel.prepareEditorForOpening()
        if let loadInput {
            model.loadInput(loadInput)
        } else if let input, input.hasNonWhitespace {
            model.begin(with: input)
        }
        let size = window.hosting.sizeThatFits(in: CGSize(width: TranslationView.preferredWidth, height: 0))
        if let screen {
            panel.setFrame(translationFrame(contentSize: size, screen: screen.frame, visible: screen.visibleFrame), display: false)
        } else {
            panel.setContentSize(size)
            panel.center()
        }
        translationPanel = panel
        translationScreenshot = screenshot
        panel.orderFrontRegardless()
        panel.makeKeyAndOrderFront(nil)
    }

    private func makeTranslationWindow() -> (panel: UtilityPanel, hosting: NSHostingController<TranslationView>) {
        let panel = UtilityPanel(
            contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel, .fullSizeContentView],
            backing: .buffered, defer: false
        )
        panel.collectionBehavior = [.moveToActiveSpace, .fullScreenAuxiliary, .ignoresCycle]
        panel.backgroundColor = .clear
        panel.isOpaque = false
        panel.hasShadow = true
        panel.animationBehavior = .none
        panel.isReleasedWhenClosed = false
        panel.isRestorable = false
        panel.hidesOnDeactivate = false
        panel.isMovable = true
        panel.delegate = self
        panel.title = "Luqri 翻译"
        panel.onEscape = { [weak self] in self?.closeTranslation() }
        panel.onEditorReturn = { [weak model = model] in
            guard let model, !model.enabledSuppliers.isEmpty,
                  model.hasText else { return false }
            model.translate()
            return true
        }
        let view = TranslationView(
            model: model, presentation: translationPresentation,
            focusEditor: { [weak panel] in panel?.focusSourceEditor() },
            close: { [weak self] in self?.closeTranslation() },
            openSettings: { [weak self] in
                guard let self else { return }
                self.closeTranslation(checkForExit: false)
                self.showSettings()
            },
            setPinned: { [weak panel] pinned in
                panel?.level = pinned ? .floating : .normal
            },
            resize: { [weak self, weak panel] size in
                guard let panel else { return }
                self?.scheduleTranslationResize(panel, size: size)
            }
        )
        let hosting = NSHostingController(rootView: view)
        hosting.sizingOptions = []
        panel.contentViewController = hosting
        return (panel, hosting)
    }

    private func translationFrame(contentSize: CGSize, screen: CGRect, visible: CGRect) -> CGRect {
        let available = visible.insetBy(dx: 8, dy: 8)
        let size = CGSize(width: min(contentSize.width, available.width), height: min(contentSize.height, available.height))
        let x = (screen.midX - size.width / 2).rounded()
        let y = (screen.midY + screen.height * 0.12 - size.height / 2).rounded()
        return CGRect(
            x: min(max(x, available.minX), available.maxX - size.width),
            y: min(max(y, available.minY), available.maxY - size.height),
            width: size.width, height: size.height
        )
    }

    private func scheduleTranslationResize(_ panel: UtilityPanel, size: CGSize) {
        if let translationPanel, translationPanel !== panel { return }
        pendingTranslationSize = size
        guard translationResize == nil else { return }
        translationResize = Task { @MainActor [weak self, weak panel] in
            guard !Task.isCancelled, let self else { return }
            self.translationResize = nil
            let size = self.pendingTranslationSize
            self.pendingTranslationSize = nil
            guard let panel, let size, self.translationPanel === panel else { return }
            self.resizeTranslation(panel, contentSize: size)
        }
    }

    private func resizeTranslation(_ panel: UtilityPanel, contentSize: CGSize) {
        guard contentSize.height > 0, abs(panel.frame.height - contentSize.height) >= 1 else { return }
        let frame = panel.frame
        let visible = panel.screen?.visibleFrame.insetBy(dx: 8, dy: 8)
        let height = min(contentSize.height, visible?.height ?? contentSize.height)
        let top = min(frame.maxY, visible?.maxY ?? frame.maxY)
        let bottom = max(top - height, visible?.minY ?? top - height)
        guard abs(frame.height - height) >= 1 else { return }
        panel.setFrame(CGRect(x: frame.minX, y: bottom, width: frame.width, height: height), display: false)
        panel.contentView?.layoutSubtreeIfNeeded()
    }

    private func closeTranslation(checkForExit: Bool = true) {
        translationResize?.cancel()
        translationResize = nil
        pendingTranslationSize = nil
        let panel = translationPanel
        translationPanel = nil
        if let translationScreenshot {
            frontendChannel?.send(.discardScreenshot(translationScreenshot))
            self.translationScreenshot = nil
        }
        translationHasTakenFocus = false
        if let panel {
            panel.orderOut(nil)
            model.reset()
            translationPresentation.reset()
            if UserDefaults.standard.bool(forKey: TranslationPresentation.lightweightModeKey) {
                discardTranslationWindow()
            }
        }
        if checkForExit { exitFrontendIfIdle() }
    }

    private func discardTranslationWindow() {
        guard let panel = translationWindow?.panel else { return }
        translationWindow = nil
        panel.delegate = nil
        panel.initialFirstResponder = nil
        panel.close()
        panel.contentViewController = nil
    }

    private func updateLightweightMode(_ enabled: Bool) {
        guard enabled else { return }
        if translationPanel == nil { discardTranslationWindow() }
        if imageTranslationPanel == nil { discardImageTranslationWindow() }
        exitFrontendIfIdle()
    }

    private func prepareFrontendForCapture() {
        if let panel = translationPanel {
            if translationPresentation.pinned {
                panel.alphaValue = 0
                if !temporarilyHiddenPanels.contains(where: { $0 === panel }) {
                    temporarilyHiddenPanels.append(panel)
                }
            } else {
                closeTranslation(checkForExit: false)
            }
        }
        if let panel = imageTranslationPanel {
            if imageTranslationState.pinned {
                panel.alphaValue = 0
                if !temporarilyHiddenPanels.contains(where: { $0 === panel }) {
                    temporarilyHiddenPanels.append(panel)
                }
            } else {
                closeImageTranslation(checkForExit: false)
            }
        }
    }

    private func restoreTemporarilyHiddenPanels() {
        for panel in temporarilyHiddenPanels {
            panel.alphaValue = 1
        }
        temporarilyHiddenPanels.removeAll()
    }

    private func showImageTranslation(imagePNG: Data, anchor: CGPoint) {
        guard let cgImage = try? CloudOCRImage.decodeCGImage(from: imagePNG) else { return }
        if let window = settingsAwaitingFocus { finishSettingsRaise(window) }

        imageTranslationTask?.cancel()
        imageTranslationTask = nil
        imageSettings.reload()
        model.refreshCredentials()

        let window = imageTranslationWindow ?? makeImageTranslationWindow()
        imageTranslationWindow = window
        let panel = window.panel
        let sequence = imageTranslationState.begin(source: cgImage, showOriginal: imageSettings.showOriginal)
        lastImageAnchor = anchor

        panel.level = .floating
        panel.alphaValue = 1
        panel.centerAndResize(
            source: cgImage,
            translated: nil,
            showOriginal: imageTranslationState.showOriginal,
            anchor: anchor
        )
        imageTranslationPanel = panel
        imageTranslationHasTakenFocus = false
        focusImageTranslation(panel)

        startImageTranslationJob(source: cgImage, sourcePNG: imagePNG, sequence: sequence)
    }

    private func focusImageTranslation(_ panel: ImageTranslationPanel) {
        cancelImageFocusRaise()
        frontendChannel?.send(.requestFocus)
        activateImageTranslationPanel(panel)
        imageFocusTask = Task { @MainActor [weak self, weak panel] in
            for delay in [30, 80, 180] {
                try? await Task.sleep(for: .milliseconds(delay))
                guard !Task.isCancelled, let self, let panel, self.imageTranslationPanel === panel else { return }
                if NSApp.isActive && panel.isKeyWindow {
                    self.imageTranslationHasTakenFocus = true
                    self.imageFocusTask = nil
                    return
                }
                self.frontendChannel?.send(.requestFocus)
                self.activateImageTranslationPanel(panel)
            }
            guard !Task.isCancelled, let self, let panel, self.imageTranslationPanel === panel else { return }
            self.imageFocusTask = nil
            if panel.isKeyWindow { self.imageTranslationHasTakenFocus = true }
        }
    }

    private func activateImageTranslationPanel(_ panel: ImageTranslationPanel) {
        panel.orderFrontRegardless()
        NSApp.activate()
        NSRunningApplication.current.activate()
        panel.makeKeyAndOrderFront(nil)
        if panel.isKeyWindow {
            if panel.firstResponder == nil || panel.firstResponder === panel,
               let target = panel.initialFirstResponder {
                panel.makeFirstResponder(target)
            }
            if NSApp.isActive {
                imageTranslationHasTakenFocus = true
                cancelImageFocusRaise()
            }
        }
    }

    private func cancelImageFocusRaise() {
        imageFocusTask?.cancel()
        imageFocusTask = nil
    }

    private func makeImageTranslationWindow() -> (panel: ImageTranslationPanel, hosting: NSHostingController<ImageTranslationView>) {
        let panel = ImageTranslationPanel(
            contentRect: CGRect(x: 0, y: 0, width: 480, height: 360),
            styleMask: [.borderless, .fullSizeContentView, .resizable],
            backing: .buffered,
            defer: false
        )
        panel.collectionBehavior = [.moveToActiveSpace, .fullScreenAuxiliary, .ignoresCycle]
        panel.backgroundColor = .clear
        panel.isOpaque = false
        panel.hasShadow = true
        panel.animationBehavior = .none
        panel.isReleasedWhenClosed = false
        panel.isRestorable = false
        panel.hidesOnDeactivate = false
        panel.becomesKeyOnlyIfNeeded = false
        panel.isMovable = true
        panel.minSize = ImageTranslationPanel.minimumSize
        panel.delegate = self
        panel.title = "Luqri 图片翻译"
        panel.onEscape = { [weak self] in self?.closeImageTranslation() }
        panel.onCopyResult = { [weak self] in self?.copyImageTranslationResult() }
        panel.onCopySource = { [weak self] in self?.copyImageTranslationSource() }
        panel.onToggleOriginal = { [weak self] in self?.toggleImageTranslationOriginal() }
        panel.canCopyResult = { [weak self] in self?.imageTranslationState.canCopyResult ?? false }
        panel.canCopySource = { [weak self] in self?.imageTranslationState.canCopySource ?? false }
        panel.isShowingOriginal = { [weak self] in self?.imageTranslationState.showOriginal ?? false }

        let view = ImageTranslationView(
            state: imageTranslationState,
            onToggleOriginal: { [weak self] in self?.toggleImageTranslationOriginal() },
            onCopyResult: { [weak self] in self?.copyImageTranslationResult() },
            onTogglePin: { [weak self] in self?.toggleImageTranslationPin() },
            onOpenSettings: { [weak self] in
                guard let self else { return }
                if !self.imageTranslationState.pinned {
                    self.closeImageTranslation(checkForExit: false)
                }
                self.openSettings(section: .imageTranslation)
            },
            onClose: { [weak self] in self?.closeImageTranslation() },
            onRetry: { [weak self] in self?.retryImageTranslation() }
        )
        let hosting = NSHostingController(rootView: view)
        hosting.sizingOptions = []
        panel.contentViewController = hosting
        panel.initialFirstResponder = hosting.view
        return (panel, hosting)
    }

    private func toggleImageTranslationOriginal() {
        let next = !imageTranslationState.showOriginal
        imageTranslationState.showOriginal = next
        imageSettings.showOriginal = next
        imageSettings.save()
        frontendChannel?.send(.imagePreferencesChanged(imageSettings.preferences))
        imageTranslationPanel?.centerAndResize(
            source: imageTranslationState.sourceImage,
            translated: imageTranslationState.translatedImage,
            showOriginal: next,
            anchor: nil
        )
    }

    private func toggleImageTranslationPin() {
        imageTranslationState.pinned.toggle()
        imageTranslationPanel?.level = imageTranslationState.pinned ? .floating : .normal
    }

    private func copyImageTranslationResult() {
        guard imageTranslationState.canCopyResult, let img = imageTranslationState.translatedImage else { return }
        if Clipboard.writeImage(img) {
            imageTranslationState.flashCopied()
        }
    }

    private func copyImageTranslationSource() {
        guard let img = imageTranslationState.sourceImage else { return }
        Clipboard.writeImage(img)
    }

    private func retryImageTranslation() {
        guard let source = imageTranslationState.sourceImage else { return }
        imageSettings.reload()
        model.refreshCredentials()
        let seq = imageTranslationState.begin(source: source, showOriginal: imageSettings.showOriginal)
        imageTranslationPanel?.centerAndResize(
            source: source,
            translated: nil,
            showOriginal: imageTranslationState.showOriginal,
            anchor: lastImageAnchor
        )
        startImageTranslationJob(source: source, sourcePNG: nil, sequence: seq)
    }

    private func startImageTranslationJob(source: CGImage, sourcePNG: Data?, sequence: Int) {
        imageTranslationTask?.cancel()
        imageTranslationTask = nil

        let prefs = imageSettings.preferences
        let sourceLang = model.source
        let targetLang = model.target

        if prefs.mode == .native {
            guard let activeAccount = prefs.activeNativeProvider(available: model.availableImageTranslateAccounts) else {
                imageTranslationState.fail("请先在设置「供应商」中配置并开通阿里云或火山引擎的图片翻译服务。", sequence: sequence)
                return
            }
            let destination = targetLang ?? (sourceLang?.isChinese == true ? .english : .simplifiedChinese)
            imageTranslationTask = Task(priority: .userInitiated) { [weak self] in
                guard let self else { return }
                do {
                    let jpeg = try await Task.detached(priority: .userInitiated) {
                        try CloudOCRImage.encodeJpegNoPad(source)
                    }.value
                    try Task.checkCancellation()
                    let reply = try await self.request(.translateImage(
                        account: activeAccount, jpegData: jpeg, source: sourceLang, target: destination
                    ))
                    try Task.checkCancellation()
                    guard let data = reply.imageData, !data.isEmpty else {
                        throw CloudFailure("未返回翻译后的图片。")
                    }
                    let decoded = try await Task.detached(priority: .userInitiated) {
                        try CloudOCRImage.decodeCGImage(from: data)
                    }.value
                    try Task.checkCancellation()
                    self.imageTranslationState.complete(image: decoded, sequence: sequence)
                } catch is CancellationError {
                    return
                } catch {
                    guard !Task.isCancelled else { return }
                    self.imageTranslationState.fail(TranslationModel.message(for: error), sequence: sequence)
                }
            }
            return
        }

        // Stitched mode: selected OCR (with bounds) -> selected translation -> Coons-patch inpaint & redraw
        let fallbackOCR = OCRProvider.selected()
        let ocrProvider = prefs.activeStitchOCRProvider(available: model.availableOCRProviders, fallback: fallbackOCR)
        guard let transSupplier = prefs.activeStitchTranslationSupplier(
            configured: model.configuredTranslationSuppliers,
            enabled: model.enabledSuppliers
        ) else {
            imageTranslationState.fail("请先在设置「供应商」中配置可用的翻译服务。", sequence: sequence)
            return
        }

        imageTranslationTask = Task(priority: .userInitiated) { [weak self] in
            guard let self else { return }
            do {
                // 1. OCR with bounding boxes
                self.imageTranslationState.updateStatus("正在识别文字", sequence: sequence)
                let lines: [ImageOCRLine]
                if ocrProvider == .appleVision {
                    lines = try await ScreenOCR.recognizeLines(source, source: sourceLang)
                } else {
                    let png: Data
                    if let sourcePNG {
                        png = sourcePNG
                    } else {
                        png = try await Task.detached(priority: .userInitiated) {
                            try CloudOCRImage.encodePNG(source)
                        }.value
                    }
                    try Task.checkCancellation()
                    let reply = try await self.request(.recognizeLines(
                        provider: ocrProvider, imagePNG: png, source: sourceLang
                    ))
                    lines = reply.ocrLines ?? []
                }
                try Task.checkCancellation()

                let rawSource = try await Task.detached(priority: .userInitiated) {
                    try RawRGBAImage(cgImage: source)
                }.value
                var blocks = await Task.detached(priority: .userInitiated) {
                    ImageTranslator.groupOcrLines(lines, source: rawSource)
                }.value
                guard !blocks.isEmpty else { throw OCRFailure.noText }
                try Task.checkCancellation()

                // 2. Translate grouped text blocks
                self.imageTranslationState.updateStatus("正在翻译文字", sequence: sequence)
                let destination: Language
                if let targetLang {
                    destination = targetLang
                } else if let sourceLang {
                    destination = sourceLang.isChinese ? .english : .simplifiedChinese
                } else {
                    let combined = blocks.map(\.sourceText).joined(separator: "\n")
                    destination = await TranslationModel.automaticTarget(for: combined)
                }
                try Task.checkCancellation()

                if transSupplier.kind == .apple {
                    if sourceLang == destination {
                        throw CloudFailure("原文和译文语言相同，请选择其他语言。")
                    }
                    let translated = try await self.imageTranslationState.runAppleBatchTranslation(
                        texts: blocks.map(\.sourceText),
                        source: sourceLang,
                        target: destination
                    )
                    for i in blocks.indices where i < translated.count {
                        blocks[i].translatedText = translated[i]
                    }
                } else {
                    func translateText(_ text: String) async throws -> String {
                        try Task.checkCancellation()
                        let reply = try await self.request(.translate(
                            text: text, supplier: transSupplier, source: sourceLang, target: destination
                        ))
                        return (reply.text ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
                    }

                    if blocks.count == 1 {
                        blocks[0].translatedText = try await translateText(blocks[0].sourceText)
                    } else {
                        let joined = ImageTranslator.joinForBatch(blocks)
                        let batchResp = try await translateText(joined)
                        if let split = ImageTranslator.splitBatchResult(batchResp, expectedCount: blocks.count) {
                            for i in blocks.indices {
                                blocks[i].translatedText = split[i]
                            }
                        } else {
                            for i in blocks.indices {
                                blocks[i].translatedText = try await translateText(blocks[i].sourceText)
                            }
                        }
                    }
                }
                try Task.checkCancellation()

                // 3. Render translated image locally
                self.imageTranslationState.updateStatus("正在合成图片", sequence: sequence)
                let finalBlocks = blocks
                let rendered = try await Task.detached(priority: .userInitiated) {
                    try ImageTranslator.renderTranslatedImage(raw: rawSource, blocks: finalBlocks)
                }.value
                try Task.checkCancellation()
                self.imageTranslationState.complete(image: rendered, sequence: sequence)
            } catch is CancellationError {
                return
            } catch {
                guard !Task.isCancelled else { return }
                self.imageTranslationState.fail(TranslationModel.message(for: error), sequence: sequence)
            }
        }
    }

    private func closeImageTranslation(checkForExit: Bool = true) {
        cancelImageFocusRaise()
        imageTranslationTask?.cancel()
        imageTranslationTask = nil
        imageTranslationState.cancelAppleJob()
        let panel = imageTranslationPanel
        imageTranslationPanel = nil
        imageTranslationHasTakenFocus = false
        if let panel {
            temporarilyHiddenPanels.removeAll { $0 === panel }
            panel.orderOut(nil)
            imageTranslationState.reset()
            if UserDefaults.standard.bool(forKey: TranslationPresentation.lightweightModeKey) {
                discardImageTranslationWindow()
            }
        }
        if checkForExit { exitFrontendIfIdle() }
    }

    private func discardImageTranslationWindow() {
        guard let panel = imageTranslationWindow?.panel else { return }
        imageTranslationWindow = nil
        panel.delegate = nil
        panel.initialFirstResponder = nil
        panel.close()
        panel.contentViewController = nil
    }

    private func dismissUnpinnedTranslation() {
        guard translationHasTakenFocus, !translationPresentation.pinned, translationPanel?.attachedSheet == nil else { return }
        closeTranslation()
    }

    private func dismissUnpinnedImageTranslation() {
        guard imageTranslationHasTakenFocus,
              !imageTranslationState.pinned,
              imageTranslationPanel?.attachedSheet == nil,
              imageTranslationPanel?.isContextMenuOpen != true else { return }
        closeImageTranslation()
    }

    func windowDidBecomeKey(_ notification: Notification) {
        guard let window = notification.object as? NSWindow else { return }
        if window === translationPanel { translationHasTakenFocus = true }
        if window === imageTranslationPanel && NSApp.isActive {
            imageTranslationHasTakenFocus = true
            cancelImageFocusRaise()
        }
        if NSApp.isActive { finishSettingsRaise(window) }
    }

    func windowDidResignKey(_ notification: Notification) {
        guard let window = notification.object as? NSWindow else { return }
        if window === translationPanel { dismissUnpinnedTranslation() }
        else if window === imageTranslationPanel { dismissUnpinnedImageTranslation() }
    }

    func windowDidMove(_ notification: Notification) {
        if (notification.object as? NSWindow) === imageTranslationPanel {
            imageTranslationPanel?.handleUserGeometryChange()
        }
    }

    func windowWillStartLiveResize(_ notification: Notification) {
        if (notification.object as? NSWindow) === imageTranslationPanel {
            imageTranslationPanel?.handleUserGeometryChange()
        }
    }

    @objc private func showSettings() {
        openSettings(section: nil)
    }

    private func openSettings(section: SettingsSection?) {
        guard let frontendChannel else {
            let id = UUID()
            openFrontend(.showSettings(id, section: section?.rawValue), id: id)
            return
        }
        guard let shortcuts else { return }
        if let section {
            settingsNavigation.requestedSection = section
        }
        let pointer = NSEvent.mouseLocation
        let screen = NSScreen.screens.first(where: { $0.frame.contains(pointer) }) ?? NSScreen.main
        let window: NSWindow
        if let settingsWindow {
            window = settingsWindow
        } else {
            window = autoreleasepool {
                let controller = NSHostingController(rootView: SettingsView(
                    model: model,
                    imageSettings: imageSettings,
                    shortcuts: shortcuts,
                    updateState: updateState, navigation: settingsNavigation,
                    credentialsChanged: { frontendChannel.send(.credentialsChanged($0)) },
                    ocrChanged: { frontendChannel.send(.ocrChanged($0)) },
                    imagePreferencesChanged: { [weak self] prefs in
                        frontendChannel.send(.imagePreferencesChanged(prefs))
                        guard let self, let panel = self.imageTranslationPanel,
                              self.imageTranslationState.showOriginal != prefs.showOriginal else { return }
                        self.imageTranslationState.showOriginal = prefs.showOriginal
                        panel.centerAndResize(
                            source: self.imageTranslationState.sourceImage,
                            translated: self.imageTranslationState.translatedImage,
                            showOriginal: prefs.showOriginal,
                            anchor: nil
                        )
                    },
                    checkForUpdates: { frontendChannel.send(.checkForUpdates) },
                    startUpdateDownload: { frontendChannel.send(.startUpdateDownload) },
                    cancelUpdateDownload: { frontendChannel.send(.cancelUpdateDownload) },
                    reopenUpdateInstaller: { frontendChannel.send(.reopenUpdateInstaller) },
                    quitApp: { [weak self] in self?.quit() },
                    autoCheckUpdatesChanged: { frontendChannel.send(.autoCheckUpdatesChanged($0)) },
                    permissions: settingsPermissions,
                    refreshPermissions: { frontendChannel.send(.refreshPermissions) },
                    requestPermission: { frontendChannel.send(.requestPermission($0)) },
                    lightweightModeChanged: { [weak self] enabled in self?.updateLightweightMode(enabled) },
                    readUsage: { [weak self] meter, forceRefresh in
                        guard let self else { throw CancellationError() }
                        let reply = try await self.request(.usage(meter, forceRefresh: forceRefresh))
                        guard let used = reply.used else { throw CloudFailure("云服务未返回用量。") }
                        return (used, reply.note)
                    },
                    checkCapabilities: { [weak self] account in
                        guard let self else { throw CancellationError() }
                        let reply = try await self.request(.checkCapabilities(account))
                        guard let capabilities = reply.capabilities else { throw CloudFailure("未返回功能检测结果。") }
                        return capabilities
                    }
                ))
                controller.sizingOptions = []
                let window = NSWindow(
                    contentRect: CGRect(origin: .zero, size: SettingsView.preferredSize),
                    styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                    backing: .buffered, defer: true
                )
                window.contentViewController = controller
                window.initialFirstResponder = controller.view
                window.title = "Luqri 设置"
                window.titleVisibility = .hidden
                window.titlebarAppearsTransparent = true
                window.minSize = SettingsView.minimumSize
                window.tabbingMode = .disallowed
                window.isRestorable = false
                window.collectionBehavior = [.managed, .primary, .moveToActiveSpace]
                window.isReleasedWhenClosed = false
                window.delegate = self
                return window
            }
            settingsWindow = window
            let frame = screen.map { settingsFrame(for: window, screen: $0.frame, visible: $0.visibleFrame) }
            if let frame {
                window.setFrame(frame, display: false)
            } else {
                window.center()
            }
        }
        focusSettings(window)
    }

    private func focusSettings(_ window: NSWindow) {
        cancelSettingsRaise()
        settingsAwaitingFocus = window
        window.level = .floating
        if NSApp.activationPolicy() != .regular { NSApp.setActivationPolicy(.regular) }
        if window.isMiniaturized { window.deminiaturize(nil) }
        frontendChannel?.send(.requestFocus)
        activateSettingsWindow(window)
        settingsRaiseTask = Task { @MainActor [weak self, weak window] in
            for delay in [40, 100, 460] {
                try? await Task.sleep(for: .milliseconds(delay))
                guard !Task.isCancelled, let self, let window, self.settingsAwaitingFocus === window else { return }
                if NSApp.isActive && window.isKeyWindow {
                    self.finishSettingsRaise(window)
                    return
                }
                if delay < 460 {
                    self.frontendChannel?.send(.requestFocus)
                    self.activateSettingsWindow(window)
                }
            }
            guard !Task.isCancelled, let self, let window else { return }
            self.finishSettingsRaise(window)
        }
    }

    private func activateSettingsWindow(_ window: NSWindow) {
        window.orderFrontRegardless()
        NSApp.activate()
        NSRunningApplication.current.activate()
        window.makeKeyAndOrderFront(nil)
        if window.isKeyWindow, window.firstResponder == nil || window.firstResponder === window,
           let target = window.initialFirstResponder {
            window.makeFirstResponder(target)
        }
        if NSApp.isActive && window.isKeyWindow {
            finishSettingsRaise(window)
        }
    }

    private func finishSettingsRaise(_ window: NSWindow) {
        guard settingsAwaitingFocus === window else { return }
        cancelSettingsRaise()
        window.level = .normal
        if window.isKeyWindow { window.orderFront(nil) }
    }

    private func cancelSettingsRaise() {
        settingsAwaitingFocus = nil
        settingsRaiseTask?.cancel()
        settingsRaiseTask = nil
    }

    private func settingsFrame(for window: NSWindow, screen: CGRect, visible: CGRect) -> CGRect {
        let preferred = window.frameRect(forContentRect: CGRect(origin: .zero, size: SettingsView.preferredSize)).size
        let size = CGSize(width: min(preferred.width, visible.width), height: min(preferred.height, visible.height))
        return CGRect(
            x: min(max((screen.midX - size.width / 2).rounded(), visible.minX), visible.maxX - size.width),
            y: min(max((screen.midY - size.height / 2).rounded(), visible.minY), visible.maxY - size.height),
            width: size.width, height: size.height
        )
    }

    func windowWillClose(_ notification: Notification) {
        guard let window = notification.object as? NSWindow, window === settingsWindow else { return }
        shortcuts?.cancelRecording()
        cancelSettingsRaise()
        settingsWindow = nil
        window.delegate = nil
        window.initialFirstResponder = nil
        window.makeFirstResponder(nil)
        window.contentViewController = nil
        window.contentView = nil
        NSApp.setActivationPolicy(.accessory)
        exitFrontendIfIdle()
    }

    private func showOCRError(_ message: String, at anchor: CGPoint) {
        clearFeedback()
        let panel = NSPanel(
            contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false
        )
        panel.appearance = NSAppearance(named: .aqua)
        panel.backgroundColor = .clear
        panel.isOpaque = false
        panel.hasShadow = true
        panel.ignoresMouseEvents = true
        panel.isReleasedWhenClosed = false
        panel.isRestorable = false
        panel.hidesOnDeactivate = false
        panel.level = .floating
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .ignoresCycle]
        let label = NSTextField(labelWithString: message)
        label.font = .systemFont(ofSize: 13, weight: .medium)
        let icon = LucideIcon.menuImage("x", size: 16).map(NSImageView.init(image:))
        let content = NSStackView(views: icon.map { [$0, label] } ?? [label])
        content.alignment = .centerY
        content.spacing = 8
        content.edgeInsets = NSEdgeInsets(top: 9, left: 13, bottom: 9, right: 13)
        content.wantsLayer = true
        content.layer?.backgroundColor = NSColor.white.cgColor
        content.layer?.cornerRadius = 9
        panel.contentView = content
        position(panel, contentSize: content.fittingSize, at: anchor)
        feedbackPanel = panel
        panel.orderFrontRegardless()
        feedbackTask = Task { [weak self] in
            try? await Task.sleep(for: .seconds(2))
            if !Task.isCancelled { self?.clearFeedback() }
        }
    }

    private func clearFeedback() {
        feedbackTask?.cancel()
        feedbackTask = nil
        feedbackPanel?.close()
        feedbackPanel?.contentView = nil
        feedbackPanel = nil
    }

    private func position(_ window: NSWindow, contentSize: CGSize, at anchor: CGPoint) {
        let screen = NSScreen.screens.first(where: { $0.frame.contains(anchor) }) ?? NSScreen.main
        guard let visible = screen?.visibleFrame.insetBy(dx: 8, dy: 8) else {
            window.setContentSize(contentSize)
            window.center()
            return
        }
        let size = CGSize(width: min(contentSize.width, visible.width), height: min(contentSize.height, visible.height))
        let point = CGPoint(
            x: min(max(anchor.x + 10, visible.minX), visible.maxX - size.width),
            y: min(max(anchor.y - size.height - 12, visible.minY), visible.maxY - size.height)
        )
        window.setFrame(CGRect(origin: point, size: size), display: true)
    }
}
