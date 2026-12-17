import AppKit
import Observation
import QuartzCore
import SwiftUI
import Translation

@MainActor
@Observable
final class ImageTranslationState {
    enum Phase: Equatable {
        case idle
        case loading(String)
        case ready
        case failed(String)
    }

    struct AppleBatchJob: Identifiable, Sendable {
        let id: UUID
        let texts: [String]
        let source: Language?
        let target: Language
        let complete: @MainActor @Sendable (Result<[String], any Error>) -> Void

        var appleConfiguration: TranslationSession.Configuration {
            .init(source: source?.locale, target: target.locale)
        }
    }

    var phase: Phase = .idle
    var sourceImage: CGImage?
    var sourceNSImage: NSImage?
    var translatedImage: CGImage?
    var translatedNSImage: NSImage?
    var showOriginal: Bool = false
    var pinned: Bool = false
    var copiedFlash: Bool = false
    var sequence: Int = 0
    var appleBatchJob: AppleBatchJob?

    @ObservationIgnored private var copyResetTask: Task<Void, Never>?

    var sideBySide: Bool {
        guard showOriginal, let src = sourceImage else { return false }
        return src.height > src.width
    }

    var stacked: Bool {
        showOriginal && !sideBySide
    }

    var canCopyResult: Bool {
        phase == .ready && translatedImage != nil
    }

    var canCopySource: Bool {
        sourceImage != nil
    }

    func begin(source: CGImage, showOriginal: Bool) -> Int {
        cancelAppleJob()
        copyResetTask?.cancel()
        copyResetTask = nil
        sequence += 1
        self.showOriginal = showOriginal
        sourceImage = source
        sourceNSImage = NSImage(cgImage: source, size: NSSize(width: source.width, height: source.height))
        translatedImage = nil
        translatedNSImage = nil
        copiedFlash = false
        phase = .loading("正在翻译图片")
        return sequence
    }

    func updateStatus(_ text: String, sequence: Int) {
        guard self.sequence == sequence, case .loading = phase else { return }
        phase = .loading(text)
    }

    func complete(image: CGImage, sequence: Int) {
        guard self.sequence == sequence else { return }
        translatedImage = image
        translatedNSImage = NSImage(cgImage: image, size: NSSize(width: image.width, height: image.height))
        phase = .ready
    }

    func fail(_ message: String, sequence: Int) {
        guard self.sequence == sequence else { return }
        translatedImage = nil
        translatedNSImage = nil
        phase = .failed(message)
    }

    func flashCopied() {
        copyResetTask?.cancel()
        copiedFlash = true
        copyResetTask = Task { @MainActor [weak self] in
            try? await Task.sleep(for: .milliseconds(1450))
            guard !Task.isCancelled, let self else { return }
            self.copiedFlash = false
            self.copyResetTask = nil
        }
    }

    func runAppleBatchTranslation(
        texts: [String], source: Language?, target: Language
    ) async throws -> [String] {
        try Task.checkCancellation()
        cancelAppleJob()
        let jobID = UUID()
        return try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                var resumed = false
                let job = AppleBatchJob(id: jobID, texts: texts, source: source, target: target) { result in
                    guard !resumed else { return }
                    resumed = true
                    continuation.resume(with: result)
                }
                self.appleBatchJob = job
            }
        } onCancel: {
            Task { @MainActor [weak self] in
                guard let self, let job = self.appleBatchJob, job.id == jobID else { return }
                self.appleBatchJob = nil
                job.complete(.failure(CancellationError()))
            }
        }
    }

    nonisolated func appleBatchAction(for job: AppleBatchJob) -> (TranslationSession) async -> Void {
        { session in
            let stillActive = await MainActor.run { self.appleBatchJob?.id == job.id }
            guard stillActive, !Task.isCancelled else {
                await MainActor.run { job.complete(.failure(CancellationError())) }
                return
            }
            do {
                let requests = job.texts.enumerated().map { idx, text in
                    TranslationSession.Request(sourceText: text, clientIdentifier: String(idx))
                }
                var ordered = job.texts
                do {
                    let responses = try await session.translations(from: requests)
                    for response in responses {
                        if let idStr = response.clientIdentifier, let idx = Int(idStr),
                           idx >= 0 && idx < ordered.count {
                            let trimmed = response.targetText.trimmingCharacters(in: .whitespacesAndNewlines)
                            if !trimmed.isEmpty { ordered[idx] = trimmed }
                        }
                    }
                } catch {
                    // If a single noisy OCR token fails a multi-block batch, retry per-block while propagating fatal pairing/install errors.
                    if job.texts.count <= 1 || Self.isFatalAppleTranslationError(error) {
                        throw error
                    }
                    var anySucceeded = false
                    var lastError: (any Error)?
                    for (idx, text) in job.texts.enumerated() {
                        try Task.checkCancellation()
                        do {
                            let resp = try await session.translate(text)
                            let trimmed = resp.targetText.trimmingCharacters(in: .whitespacesAndNewlines)
                            if !trimmed.isEmpty { ordered[idx] = trimmed }
                            anySucceeded = true
                        } catch is CancellationError {
                            throw CancellationError()
                        } catch {
                            if Self.isFatalAppleTranslationError(error) { throw error }
                            lastError = error
                        }
                    }
                    if !anySucceeded, let lastError { throw lastError }
                }
                await MainActor.run {
                    if self.appleBatchJob?.id == job.id { self.appleBatchJob = nil }
                    job.complete(.success(ordered))
                }
            } catch {
                await MainActor.run {
                    if self.appleBatchJob?.id == job.id { self.appleBatchJob = nil }
                    job.complete(.failure(error))
                }
            }
        }
    }

    private nonisolated static func isFatalAppleTranslationError(_ error: any Error) -> Bool {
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

    func cancelAppleJob() {
        guard let job = appleBatchJob else { return }
        appleBatchJob = nil
        job.complete(.failure(CancellationError()))
    }

    func reset() {
        cancelAppleJob()
        copyResetTask?.cancel()
        copyResetTask = nil
        pinned = false
        copiedFlash = false
        phase = .idle
        sourceImage = nil
        sourceNSImage = nil
        translatedImage = nil
        translatedNSImage = nil
    }
}

@MainActor
final class ImageTranslationPanel: NSPanel {
    static let minimumSize = CGSize(width: 280, height: 200)
    static let outerPadding: CGFloat = 12
    static let headerHeight: CGFloat = 26
    static let sectionGap: CGFloat = 8
    static let arrowGap: CGFloat = 28

    var onEscape: (() -> Void)?
    var onCopyResult: (() -> Void)?
    var onCopySource: (() -> Void)?
    var onToggleOriginal: (() -> Void)?
    var canCopyResult: () -> Bool = { false }
    var canCopySource: () -> Bool = { false }
    var isShowingOriginal: () -> Bool = { false }

    private(set) var isContextMenuOpen = false

    // Center-locked smooth scroll/pinch zoom state (matching Windows ImageTranslationWindow)
    private var zoomActive = false
    private var zoomAnimating = false
    private var applyingZoomFrame = false
    private var zoomCenter = CGPoint.zero
    private var zoomAspect: CGFloat = 1
    private var zoomCurrentWidth: CGFloat = 480
    private var zoomTargetWidth: CGFloat = 480
    private var zoomLastTimestamp: CFTimeInterval = 0
    private var displayLink: CADisplayLink?

    override var canBecomeKey: Bool { true }
    override var canBecomeMain: Bool { false }

    override func cancelOperation(_ sender: Any?) {
        onEscape?()
    }

    override func performKeyEquivalent(with event: NSEvent) -> Bool {
        if Shortcut.commandKey(for: event) == "c", !event.isARepeat {
            onCopyResult?()
            return true
        }
        return super.performKeyEquivalent(with: event)
    }

    override func sendEvent(_ event: NSEvent) {
        switch event.type {
        case .scrollWheel:
            if isKeyWindow && !isContextMenuOpen {
                handleScrollZoom(event)
                return
            }
        case .magnify:
            if isKeyWindow && !isContextMenuOpen {
                handleMagnifyZoom(event)
                return
            }
        case .rightMouseDown:
            if contentView?.bounds.contains(event.locationInWindow) == true {
                showContextMenu(at: event.locationInWindow)
                return
            }
        default:
            break
        }
        super.sendEvent(event)
    }

    func resetZoomState() {
        zoomActive = false
        zoomAnimating = false
        stopDisplayLink()
    }

    func handleUserGeometryChange() {
        guard !applyingZoomFrame else { return }
        resetZoomState()
    }

    /// Computes and applies the centered window frame based on natural image dimensions & display scale.
    func centerAndResize(
        source: CGImage?,
        translated: CGImage?,
        showOriginal: Bool,
        anchor: CGPoint?
    ) {
        resetZoomState()

        let referenceScreen: NSScreen? = {
            if let anchor, let match = NSScreen.screens.first(where: { $0.frame.contains(anchor) }) {
                return match
            }
            if isVisible {
                let center = CGPoint(x: frame.midX, y: frame.midY)
                if let match = NSScreen.screens.first(where: { $0.frame.contains(center) }) {
                    return match
                }
            }
            return screen ?? NSScreen.main ?? NSScreen.screens.first
        }()

        let visible = referenceScreen?.visibleFrame ?? CGRect(x: 0, y: 0, width: 1280, height: 800)
        let scale = max(1.0, referenceScreen?.backingScaleFactor ?? 2.0)

        let maxW = max(Self.minimumSize.width, visible.width * 0.84)
        let maxH = max(Self.minimumSize.height, visible.height * 0.84)

        let sideBySide = showOriginal && ((source?.height ?? 0) > (source?.width ?? 0))
        let stacked = showOriginal && !sideBySide

        let refImage: CGImage? = (!showOriginal ? (translated ?? source) : source) ?? translated
        let refW = CGFloat(refImage?.width ?? 480)
        let refH = CGFloat(refImage?.height ?? 320)
        let natImgW = max(160.0, refW / scale)
        let natImgH = max(100.0, refH / scale)

        let chromeW = Self.outerPadding * 2 + (sideBySide ? Self.arrowGap : 0)
        let chromeH = Self.outerPadding * 2 + Self.headerHeight + Self.sectionGap + (stacked ? Self.arrowGap : 0)

        let availPaneW = sideBySide ? max(120.0, (maxW - chromeW) * 0.5) : max(160.0, maxW - chromeW)
        let availPaneH = stacked ? max(90.0, (maxH - chromeH) * 0.5) : max(120.0, maxH - chromeH)

        let fitScale = min(1.0, min(availPaneW / natImgW, availPaneH / natImgH))
        let paneImgW = max(sideBySide ? 140.0 : 220.0, natImgW * fitScale)
        let paneImgH = max(stacked ? 96.0 : 120.0, natImgH * fitScale)

        let winW = min(max(chromeW + (sideBySide ? paneImgW * 2 : paneImgW), Self.minimumSize.width), maxW).rounded()
        let winH = min(max(chromeH + (stacked ? paneImgH * 2 : paneImgH), Self.minimumSize.height), maxH).rounded()

        let x = (visible.minX + (visible.width - winW) * 0.5).rounded()
        let y = (visible.minY + (visible.height - winH) * 0.5).rounded()

        applyingZoomFrame = true
        setFrame(CGRect(x: x, y: y, width: winW, height: winH), display: true)
        applyingZoomFrame = false
    }

    private func handleScrollZoom(_ event: NSEvent) {
        if event.hasPreciseScrollingDeltas, !event.momentumPhase.isEmpty {
            return
        }
        let rawDelta = event.isDirectionInvertedFromDevice ? -event.scrollingDeltaY : event.scrollingDeltaY
        guard abs(rawDelta) > 0.001 else { return }

        let factor: CGFloat
        if event.hasPreciseScrollingDeltas {
            let steps = min(2.0, max(-2.0, rawDelta / 22.0))
            factor = pow(1.10, steps)
        } else {
            let mag = max(1.0, min(3.0, abs(rawDelta) * 0.5))
            let steps = rawDelta > 0 ? mag : -mag
            factor = pow(1.10, steps)
        }
        applyZoomFactor(factor)
    }

    private func handleMagnifyZoom(_ event: NSEvent) {
        let factor = max(0.5, min(2.0, 1.0 + event.magnification))
        guard abs(factor - 1.0) > 0.0005 else { return }
        applyZoomFactor(factor)
    }

    private func applyZoomFactor(_ factor: CGFloat) {
        if !zoomActive {
            zoomCenter = CGPoint(x: frame.midX, y: frame.midY)
            zoomCurrentWidth = max(Self.minimumSize.width, frame.width)
            let currentH = max(Self.minimumSize.height, frame.height)
            zoomTargetWidth = zoomCurrentWidth
            zoomAspect = zoomCurrentWidth / max(1, currentH)
            zoomLastTimestamp = CACurrentMediaTime()
            zoomActive = true
        }

        let visible = (NSScreen.screens.first(where: { $0.frame.contains(zoomCenter) }) ?? screen ?? NSScreen.main)?.visibleFrame
            ?? CGRect(x: 0, y: 0, width: 1280, height: 800)
        let maxW = max(Self.minimumSize.width, visible.width * 0.96)
        let maxH = max(Self.minimumSize.height, visible.height * 0.96)

        let minBoundW = max(Self.minimumSize.width, Self.minimumSize.height * zoomAspect)
        let maxBoundW = min(maxW, maxH * zoomAspect)
        guard minBoundW <= maxBoundW else { return }

        let nextTargetW = min(max(zoomTargetWidth * factor, minBoundW), maxBoundW)
        guard abs(nextTargetW - zoomTargetWidth) >= 0.25 else { return }
        zoomTargetWidth = nextTargetW

        if NSWorkspace.shared.accessibilityDisplayShouldReduceMotion {
            zoomCurrentWidth = zoomTargetWidth
            zoomAnimating = false
            stopDisplayLink()
            applyZoomFrame(width: zoomCurrentWidth)
        } else {
            if !zoomAnimating {
                zoomAnimating = true
                zoomLastTimestamp = CACurrentMediaTime()
                startDisplayLink()
            }
        }
    }

    private func startDisplayLink() {
        guard displayLink == nil, let view = contentView else { return }
        let link = view.displayLink(target: self, selector: #selector(stepZoomDisplayLink(_:)))
        link.add(to: .main, forMode: .common)
        displayLink = link
    }

    private func stopDisplayLink() {
        displayLink?.invalidate()
        displayLink = nil
    }

    @objc private func stepZoomDisplayLink(_ link: CADisplayLink) {
        guard zoomAnimating, isVisible else {
            zoomAnimating = false
            stopDisplayLink()
            return
        }
        let now = CACurrentMediaTime()
        let dt = min(max(now - zoomLastTimestamp, 0.001), 0.05)
        zoomLastTimestamp = now

        let alpha = CGFloat(1.0 - exp(-24.0 * dt))
        zoomCurrentWidth += (zoomTargetWidth - zoomCurrentWidth) * alpha

        if abs(zoomTargetWidth - zoomCurrentWidth) <= 0.35 {
            zoomCurrentWidth = zoomTargetWidth
            zoomAnimating = false
            stopDisplayLink()
        }
        applyZoomFrame(width: zoomCurrentWidth)
    }

    private func applyZoomFrame(width: CGFloat) {
        let newW = width.rounded()
        let newH = (width / zoomAspect).rounded()
        let newX = (zoomCenter.x - newW * 0.5).rounded()
        let newY = (zoomCenter.y - newH * 0.5).rounded()
        let next = CGRect(x: newX, y: newY, width: newW, height: newH)
        guard abs(frame.minX - next.minX) >= 0.5 || abs(frame.minY - next.minY) >= 0.5
                || abs(frame.width - next.width) >= 0.5 || abs(frame.height - next.height) >= 0.5 else {
            return
        }
        applyingZoomFrame = true
        setFrame(next, display: true)
        applyingZoomFrame = false
    }

    private func showContextMenu(at locationInWindow: CGPoint) {
        guard let view = contentView else { return }
        let menu = NSMenu()
        menu.autoenablesItems = false

        let copyRes = NSMenuItem(title: "复制译图", action: #selector(menuCopyResult), keyEquivalent: "")
        copyRes.target = self
        copyRes.image = LucideIcon.menuImage("copy", size: 15)
        copyRes.isEnabled = canCopyResult()
        menu.addItem(copyRes)

        let copySrc = NSMenuItem(title: "复制原图", action: #selector(menuCopySource), keyEquivalent: "")
        copySrc.target = self
        copySrc.image = LucideIcon.menuImage("image", size: 15)
        copySrc.isEnabled = canCopySource()
        menu.addItem(copySrc)

        menu.addItem(.separator())

        let toggleOrig = NSMenuItem(
            title: isShowingOriginal() ? "隐藏原图" : "显示原图",
            action: #selector(menuToggleOriginal),
            keyEquivalent: ""
        )
        toggleOrig.target = self
        toggleOrig.image = LucideIcon.menuImage("image", size: 15)
        menu.addItem(toggleOrig)

        isContextMenuOpen = true
        menu.popUp(positioning: nil, at: locationInWindow, in: view)
        isContextMenuOpen = false
    }

    @objc private func menuCopyResult() { onCopyResult?() }
    @objc private func menuCopySource() { onCopySource?() }
    @objc private func menuToggleOriginal() { onToggleOriginal?() }

    override func orderOut(_ sender: Any?) {
        resetZoomState()
        super.orderOut(sender)
    }

    override func close() {
        resetZoomState()
        super.close()
    }
}

struct ImageTranslationView: View {
    @Bindable var state: ImageTranslationState
    let onToggleOriginal: () -> Void
    let onCopyResult: () -> Void
    let onTogglePin: () -> Void
    let onOpenSettings: () -> Void
    let onClose: () -> Void
    let onRetry: () -> Void

    private static let imageCornerRadius: CGFloat = 6

    var body: some View {
        VStack(alignment: .leading, spacing: ImageTranslationPanel.sectionGap) {
            header
            contentBody
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        }
        .padding(ImageTranslationPanel.outerPadding)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .background(Color(nsColor: .textBackgroundColor))
        .overlay {
            RoundedRectangle(cornerRadius: TranslationView.cornerRadius)
                .strokeBorder(.primary.opacity(0.15), lineWidth: 1)
                .allowsHitTesting(false)
        }
        .clipShape(RoundedRectangle(cornerRadius: TranslationView.cornerRadius))
        .background { AppleBatchTranslationTask(state: state) }
        .onExitCommand(perform: onClose)
    }

    private var header: some View {
        HStack(spacing: 4) {
            Text("图片翻译")
                .font(.system(size: 14, weight: .semibold))
                .foregroundStyle(.primary)
                .frame(maxWidth: .infinity, minHeight: ImageTranslationPanel.headerHeight, alignment: .leading)
                .overlay { TranslationWindowDragArea().accessibilityHidden(true) }

            iconButton(
                "image",
                label: state.showOriginal ? "隐藏原图" : "显示原图",
                selected: state.showOriginal,
                action: onToggleOriginal
            )
            .accessibilityAddTraits(state.showOriginal ? .isSelected : [])

            iconButton(
                state.copiedFlash ? "check" : "copy",
                label: state.copiedFlash ? "已复制译图" : "复制译图",
                action: onCopyResult
            )
            .disabled(!state.canCopyResult)

            iconButton(
                "pin",
                label: state.pinned ? "取消置顶" : "置顶",
                selected: state.pinned,
                action: onTogglePin
            )
            .accessibilityAddTraits(state.pinned ? .isSelected : [])

            iconButton("settings", label: "设置", action: onOpenSettings)
            iconButton("x", label: "关闭", size: 16, action: onClose)
        }
        .foregroundStyle(.secondary)
    }

    @ViewBuilder
    private var contentBody: some View {
        if !state.showOriginal {
            resultViewport
        } else if state.sideBySide {
            HStack(spacing: 0) {
                sourceViewport
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                DirectionArrow(horizontal: true)
                    .frame(width: ImageTranslationPanel.arrowGap)
                resultViewport
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        } else {
            VStack(spacing: 0) {
                sourceViewport
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                DirectionArrow(horizontal: false)
                    .frame(height: ImageTranslationPanel.arrowGap)
                resultViewport
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
    }

    @ViewBuilder
    private var sourceViewport: some View {
        ZStack {
            if let image = state.sourceNSImage {
                Image(nsImage: image)
                    .resizable()
                    .interpolation(.high)
                    .aspectRatio(contentMode: .fit)
                    .clipShape(RoundedRectangle(cornerRadius: Self.imageCornerRadius, style: .continuous))
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    @ViewBuilder
    private var resultViewport: some View {
        ZStack {
            switch state.phase {
            case .ready:
                if let image = state.translatedNSImage {
                    Image(nsImage: image)
                        .resizable()
                        .interpolation(.high)
                        .aspectRatio(contentMode: .fit)
                        .clipShape(RoundedRectangle(cornerRadius: Self.imageCornerRadius, style: .continuous))
                }
            case .loading(let statusText):
                LoadingSweepLabel(title: statusText.isEmpty ? "正在翻译图片" : statusText)
                    .font(.system(size: 14))
            case .failed(let errorText):
                VStack(spacing: 12) {
                    Text(errorText.isEmpty ? "图片翻译失败。" : errorText)
                        .font(.system(size: 13))
                        .foregroundStyle(Color(nsColor: .systemRed))
                        .multilineTextAlignment(.center)
                        .padding(.horizontal, 12)
                    Button(action: onRetry) {
                        Text("重试")
                            .font(.system(size: 13, weight: .semibold))
                            .frame(width: 72, height: 26)
                    }
                    .buttonStyle(PanelButtonStyle(prominent: true, cornerRadius: 5))
                }
                .padding(.vertical, 8)
            case .idle:
                EmptyView()
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
}

private struct DirectionArrow: View {
    let horizontal: Bool

    var body: some View {
        Canvas { context, size in
            let cx = size.width * 0.5
            let cy = size.height * 0.5
            var path = Path()
            if horizontal {
                path.move(to: CGPoint(x: cx - 7.0, y: cy))
                path.addLine(to: CGPoint(x: cx + 6.5, y: cy))
                path.move(to: CGPoint(x: cx + 2.0, y: cy - 4.5))
                path.addLine(to: CGPoint(x: cx + 6.5, y: cy))
                path.move(to: CGPoint(x: cx + 2.0, y: cy + 4.5))
                path.addLine(to: CGPoint(x: cx + 6.5, y: cy))
            } else {
                path.move(to: CGPoint(x: cx, y: cy - 7.0))
                path.addLine(to: CGPoint(x: cx, y: cy + 6.5))
                path.move(to: CGPoint(x: cx - 4.5, y: cy + 2.0))
                path.addLine(to: CGPoint(x: cx, y: cy + 6.5))
                path.move(to: CGPoint(x: cx + 4.5, y: cy + 2.0))
                path.addLine(to: CGPoint(x: cx, y: cy + 6.5))
            }
            context.stroke(
                path,
                with: .color(Color(nsColor: .secondaryLabelColor)),
                style: StrokeStyle(lineWidth: 1.5, lineCap: .round, lineJoin: .round)
            )
        }
        .accessibilityHidden(true)
    }
}

private struct AppleBatchTranslationTask: View {
    let state: ImageTranslationState

    var body: some View {
        if let job = state.appleBatchJob {
            Color.clear
                .frame(width: 0, height: 0)
                .translationTask(job.appleConfiguration, action: state.appleBatchAction(for: job))
                .id(job.id)
        }
    }
}
