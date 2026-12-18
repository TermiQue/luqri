import AppKit
import Observation
import SwiftUI
import Translation

struct LucideIcon: View {
    let name: String
    var size: CGFloat = 16

    var body: some View {
        if let image = Self.load(name) {
            Image(nsImage: image)
                .renderingMode(.template)
                .resizable()
                .scaledToFit()
                .frame(width: size, height: size)
                .accessibilityHidden(true)
        }
    }

    @MainActor
    static func menuImage(_ name: String, size: CGFloat) -> NSImage? {
        guard let icon = load(name)?.copy() as? NSImage else { return nil }
        icon.size = NSSize(width: size, height: size)
        icon.isTemplate = true
        return icon
    }

    @MainActor
    private static func load(_ name: String) -> NSImage? {
        let cacheKey = NSImage.Name("Luqri.Lucide.\(name)")
        if let image = NSImage(named: cacheKey) { return image }
        guard let url = Bundle.main.url(forResource: name, withExtension: "svg", subdirectory: "Icons"),
              let image = NSImage(contentsOf: url) else { return nil }
        image.isTemplate = true
        image.setName(cacheKey)
        return image
    }
}

@MainActor
final class UtilityPanel: NSPanel {
    var onEscape: (() -> Void)?
    var onEditorReturn: (() -> Bool)?
    weak var sourceEditor: NSTextView? {
        didSet {
            initialFirstResponder = sourceEditor
            focusEditorOnOpen()
        }
    }
    private var didFocusEditor = false
    private var focusTask: Task<Void, Never>?
    override var canBecomeKey: Bool { true }
    override var canBecomeMain: Bool { false }
    override func cancelOperation(_ sender: Any?) { onEscape?() }

    override func becomeKey() {
        super.becomeKey()
        focusEditorOnOpen()
    }

    func prepareEditorForOpening() {
        didFocusEditor = false
        let start = NSRange(location: 0, length: 0)
        sourceEditor?.setSelectedRange(start)
        sourceEditor?.scrollRangeToVisible(start)
        _ = focusSourceEditor()
    }

    @discardableResult
    func focusSourceEditor() -> Bool {
        guard let sourceEditor, sourceEditor.window === self else { return false }
        return makeFirstResponder(sourceEditor)
    }

    private func focusEditorOnOpen() {
        guard isKeyWindow, sourceEditor != nil, !didFocusEditor, focusTask == nil else { return }
        focusTask = Task { @MainActor [weak self] in
            guard let self else { return }
            self.focusTask = nil
            if self.isKeyWindow { self.didFocusEditor = self.focusSourceEditor() }
        }
    }

    override func sendEvent(_ event: NSEvent) {
        if event.type == .keyDown, let character = event.charactersIgnoringModifiers,
           character == "\r" || character == "\u{3}",
           event.modifierFlags.intersection([.shift, .control, .option, .command]).isEmpty,
           let editor = firstResponder as? NSTextView, editor === sourceEditor, !editor.hasMarkedText(),
           let onEditorReturn, event.isARepeat || onEditorReturn() { return }
        super.sendEvent(event)
    }
}

struct TranslationWindowDragArea: NSViewRepresentable {
    func makeNSView(context: Context) -> DragView { DragView() }

    func updateNSView(_ view: DragView, context: Context) {}

    final class DragView: NSView {
        override var mouseDownCanMoveWindow: Bool { false }
        override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
        override func mouseDown(with event: NSEvent) {
            window?.performDrag(with: event)
        }
    }
}

enum DisclosureAnimation {
    static let spring = Animation.spring(response: 0.26, dampingFraction: 0.94)
    static let unmountDelay = Duration.milliseconds(380)
}

/// Smoothly expands and collapses vertical content with velocity-preserving spring interpolation.
/// Uses integer-point height snapping, top-anchored fixed-size layout, and race-safe delayed unmounting
/// so rapid toggles across multiple rows stay completely free of text jitter or snaps.
struct SmoothCollapse<Content: View>: View {
    let isExpanded: Bool
    @ViewBuilder let content: () -> Content
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var isMounted: Bool
    @State private var unmountTask: Task<Void, Never>?

    init(isExpanded: Bool, @ViewBuilder content: @escaping () -> Content) {
        self.isExpanded = isExpanded
        self.content = content
        self._isMounted = State(initialValue: isExpanded)
    }

    var body: some View {
        let shouldShowContent = isExpanded || isMounted
        CollapseTransitionContainer(
            progress: isExpanded ? 1 : 0,
            allowsInteraction: isExpanded
        ) {
            if shouldShowContent {
                content()
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .animation(reduceMotion ? nil : DisclosureAnimation.spring, value: isExpanded)
        .onChange(of: isExpanded) { _, expanded in
            unmountTask?.cancel()
            unmountTask = nil
            if expanded {
                isMounted = true
            } else if reduceMotion {
                isMounted = false
            } else {
                isMounted = true
                unmountTask = Task { @MainActor in
                    try? await Task.sleep(for: DisclosureAnimation.unmountDelay)
                    guard !Task.isCancelled, !isExpanded else { return }
                    isMounted = false
                    unmountTask = nil
                }
            }
        }
        .onDisappear {
            unmountTask?.cancel()
            unmountTask = nil
        }
    }
}

private struct CollapseTransitionContainer<Content: View>: View, Animatable {
    var progress: CGFloat
    let allowsInteraction: Bool
    @ViewBuilder let content: () -> Content

    nonisolated var animatableData: CGFloat {
        get { progress }
        set { progress = newValue }
    }

    var body: some View {
        let clamped = min(1, max(0, progress))
        // Keep full opacity across most of the reveal so CoreText font smoothing never snaps at settle.
        let opacity = clamped >= 0.16 ? 1.0 : Double(clamped / 0.16)
        CollapseRevealLayout(progress: clamped) {
            content()
        }
        .opacity(opacity)
        .modifier(ConditionalClip(enabled: clamped < 0.999))
        .allowsHitTesting(allowsInteraction && clamped > 0.9)
    }
}

private struct ConditionalClip: ViewModifier {
    let enabled: Bool

    func body(content: Content) -> some View {
        if enabled {
            content.clipped()
        } else {
            content
        }
    }
}

private struct CollapseRevealLayout: Layout {
    let progress: CGFloat

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let width = (proposal.width ?? 0).rounded()
        guard let subview = subviews.first, progress > 0.001 else {
            return CGSize(width: width, height: 0)
        }
        let natural = subview.sizeThatFits(ProposedViewSize(width: proposal.width, height: nil))
        let resolvedWidth = proposal.width ?? natural.width
        let revealedHeight = (natural.height * progress).rounded()
        return CGSize(width: resolvedWidth, height: revealedHeight)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        guard let subview = subviews.first, progress > 0.001 else { return }
        let natural = subview.sizeThatFits(ProposedViewSize(width: bounds.width, height: nil))
        subview.place(
            at: CGPoint(x: bounds.minX.rounded(), y: bounds.minY.rounded()),
            anchor: .topLeading,
            proposal: ProposedViewSize(width: bounds.width, height: natural.height.rounded(.up))
        )
    }
}

struct PanelButtonStyle: ButtonStyle {
    var prominent = false
    var cornerRadius: CGFloat = 6

    func makeBody(configuration: Configuration) -> some View {
        ButtonBody(configuration: configuration, prominent: prominent, cornerRadius: cornerRadius)
    }

    private struct ButtonBody: View {
        @Environment(\.isEnabled) private var isEnabled
        @Environment(\.accessibilityReduceMotion) private var reduceMotion
        @State private var hovered = false
        let configuration: Configuration
        let prominent: Bool
        let cornerRadius: CGFloat

        var body: some View {
            configuration.label
                .foregroundColor(prominent ? prominentTextColor : nil)
                .background {
                    let shape = RoundedRectangle(cornerRadius: cornerRadius)
                    if prominent {
                        shape.fill(isEnabled ? Color.accentColor : Color.primary.opacity(0.09))
                        if isEnabled {
                            shape.fill(.black.opacity(configuration.isPressed ? 0.18 : hovered ? 0.08 : 0))
                        }
                    } else {
                        shape.fill(.primary.opacity(isEnabled ? (configuration.isPressed ? 0.14 : hovered ? 0.075 : 0) : 0))
                    }
                }
                .opacity(isEnabled || prominent ? 1 : 0.42)
                .contentShape(Rectangle())
                .onHover { hovered = $0 }
                .animation(reduceMotion ? nil : .easeOut(duration: 0.1), value: hovered)
        }

        private var prominentTextColor: Color {
            isEnabled ? Color(nsColor: .alternateSelectedControlTextColor) : .secondary
        }
    }
}

@MainActor
@Observable
final class TranslationPresentation {
    static let lightweightModeKey = "lightweightMode"

    var availableHeight = CGFloat.greatestFiniteMagnitude
    var pinned = false
    var collapsedSuppliers = Set<String>()
    var copiedSource = false
    var copiedResult: String?
    var speech: SpeechPlayback?
    var showEmptyClipboardHint = false

    func reset() {
        pinned = false
        collapsedSuppliers.removeAll()
        copiedSource = false
        copiedResult = nil
        speech?.stop()
        speech = nil
        showEmptyClipboardHint = false
    }
}

struct TranslationView: View {
    static let preferredWidth: CGFloat = 420
    static let cornerRadius: CGFloat = 13
    private static let windowPadding: CGFloat = 12
    private static let editorPadding: CGFloat = 8

    @State private var editorFocused = false
    @State private var editorMeasurements = TranslationEditor.HeightCache()

    @Bindable var model: TranslationModel
    @Bindable var presentation: TranslationPresentation
    let focusEditor: () -> Void
    let close: () -> Void
    let openSettings: () -> Void
    let setPinned: (Bool) -> Void
    let resize: (CGSize) -> Void

    private var hasText: Bool { model.hasText }

    private var editorText: Binding<String> {
        Binding(get: { model.text }, set: { model.edit($0) })
    }

    private var card: some View {
        RoundedRectangle(cornerRadius: 9).fill(.primary.opacity(0.055))
    }

    var body: some View {
        let availableHeight = presentation.availableHeight
        let suppliers = model.enabledSuppliers
        let expanded = hasText ? suppliers.filter { !presentation.collapsedSuppliers.contains($0.id) }.count : 0
        let visibleResults = CGFloat(max(1, expanded))
        // Reserve room for the service cards and their controls on short displays.
        let controlsHeight = 110 + 42 * CGFloat(suppliers.count) + 50 * visibleResults
        let speechErrorHeight: CGFloat = presentation.speech?.error == nil ? 0 : 32
        let contentHeight = availableHeight - controlsHeight - speechErrorHeight
        let editorLimit = max(TranslationEditor.minimumHeight, contentHeight - 48 * visibleResults)
        let editorHeight = editorMeasurements.height(
            for: model.isLoadingInput ? "" : model.text,
            width: Self.preferredWidth - 2 * (Self.windowPadding + Self.editorPadding),
            maximumHeight: min(TranslationEditor.maximumHeight, availableHeight * 0.3, editorLimit)
        )
        let resultHeight = max(24, min(expanded > 1 ? 160 : 220, (contentHeight - editorHeight) / visibleResults))
        TranslationPanelLayout {
            panelContent(suppliers: suppliers, editorHeight: editorHeight, resultHeight: resultHeight)
        }
        .onDisappear { presentation.speech?.stop() }
        .onChange(of: model.text) {
            presentation.copiedSource = false
            if hasText { presentation.showEmptyClipboardHint = false }
            presentation.speech?.stop()
        }
        .onChange(of: model.isTranslating) {
            if model.isTranslating { presentation.collapsedSuppliers.removeAll() }
        }
        .onChange(of: model.enabledSuppliers.map(\.id)) {
            let activeIDs = Set(model.enabledSuppliers.map(\.id))
            presentation.collapsedSuppliers.formIntersection(activeIDs)
            if case .translation(let supplierID) = presentation.speech?.playing, !activeIDs.contains(supplierID) {
                presentation.speech?.stop()
            }
        }
        .onExitCommand(perform: close)
        .background { AppleTranslationTask(model: model) }
        .clipShape(RoundedRectangle(cornerRadius: Self.cornerRadius))
    }

    private func panelContent(suppliers: [SupplierConfig], editorHeight: CGFloat, resultHeight: CGFloat) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            header
            editor(height: editorHeight)
            if let error = presentation.speech?.error {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            if !hasText && presentation.showEmptyClipboardHint {
                clipboardHint
            }
            if suppliers.isEmpty {
                notice("请先开启翻译服务", action: "打开设置", perform: openSettings)
            } else {
                ForEach(suppliers) { supplier in
                    let expanded = !presentation.collapsedSuppliers.contains(supplier.id) && hasText
                    TranslationServiceRow(
                        model: model, supplier: supplier, expanded: expanded,
                        resultWidth: Self.preferredWidth - 2 * (Self.windowPadding + TranslationServiceRow.resultPadding),
                        resultHeight: resultHeight,
                        copiedResult: $presentation.copiedResult, speech: $presentation.speech
                    ) {
                        if expanded { presentation.collapsedSuppliers.insert(supplier.id) }
                        else { presentation.collapsedSuppliers.remove(supplier.id) }
                    }
                }
            }
        }
        .padding(Self.windowPadding)
        .frame(width: Self.preferredWidth)
        .fixedSize(horizontal: false, vertical: true)
        .background(Color(nsColor: .textBackgroundColor))
        .overlay {
            RoundedRectangle(cornerRadius: Self.cornerRadius)
                .strokeBorder(.primary.opacity(0.15), lineWidth: 1)
                .allowsHitTesting(false)
        }
        .onGeometryChange(for: CGSize.self, of: { proxy in
            CGSize(width: ceil(proxy.size.width), height: ceil(proxy.size.height))
        }, action: resize)
    }

    private func notice(_ message: String, action: String, perform: @escaping () -> Void) -> some View {
        HStack(spacing: 8) {
            Text(message)
                .foregroundStyle(.secondary)
                .frame(maxWidth: .infinity, alignment: .leading)
            Button(action: perform) {
                Text(action)
                    .font(.system(size: 12, weight: .medium))
                    .padding(.horizontal, 6)
                    .frame(height: 26)
            }
            .buttonStyle(PanelButtonStyle())
        }
        .font(.system(size: 13))
        .padding(.horizontal, 10)
        .frame(height: 36)
        .background(card)
    }

    private var header: some View {
        let pinned = presentation.pinned
        return HStack(spacing: 4) {
            Text("翻译")
                .font(.system(size: 14, weight: .semibold))
                .foregroundStyle(.primary)
                .frame(maxWidth: .infinity, minHeight: 26, alignment: .leading)
                .overlay { TranslationWindowDragArea().accessibilityHidden(true) }
            iconButton("pin", label: pinned ? "取消置顶" : "置顶浮窗", selected: pinned) {
                presentation.pinned.toggle()
                setPinned(presentation.pinned)
            }
            .accessibilityAddTraits(pinned ? .isSelected : [])

            iconButton("settings", label: "设置", action: openSettings)
            iconButton("x", label: "关闭", size: 16, action: close)
        }
        .foregroundStyle(.secondary)
    }

    private func editor(height: CGFloat) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            TranslationEditor(text: editorText, inputError: model.inputError, isLoading: model.isLoadingInput) {
                editorFocused = $0
            }
            .overlay(alignment: .center) {
                if model.isLoadingInput {
                    LoadingSweepLabel(title: "正在识别文字")
                        .allowsHitTesting(false)
                }
            }
            .font(.system(size: TranslationEditor.fontSize))
            .frame(height: height)

            HStack(spacing: 3) {
                SpeechButton(item: .source, text: model.text, language: model.source, speech: $presentation.speech)
                    .disabled(!hasText)
                iconButton(presentation.copiedSource ? "check" : "copy", label: presentation.copiedSource ? "已复制" : "复制原文") {
                    Clipboard.write(model.text)
                    presentation.copiedSource = true
                }
                .disabled(!hasText)
                iconButton("clipboard-paste", label: "翻译剪贴板", action: pasteAndTranslate)
                    .disabled(model.isLoadingInput)
                Spacer()
                Button(action: translate) {
                    Text("翻译")
                        .font(.system(size: 13, weight: .semibold))
                        .padding(.horizontal, 12)
                        .frame(height: 26)
                }
                .buttonStyle(PanelButtonStyle(prominent: true))
                .help("翻译（Enter）")
                .disabled(model.isLoadingInput || model.enabledSuppliers.isEmpty)
            }
        }
        .padding(Self.editorPadding)
        .background(card)
        .overlay {
            RoundedRectangle(cornerRadius: 9)
                .strokeBorder(editorFocused ? Color.accentColor.opacity(0.5) : .clear)
                .allowsHitTesting(false)
        }
    }

    private var clipboardHint: some View {
        HStack(alignment: .center, spacing: 6) {
            LucideIcon(name: "lightbulb", size: 13)
                .foregroundStyle(.secondary)
            Text("剪贴板中没有可翻译的文字")
                .font(.system(size: 13))
        }
        .padding(10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(card)
    }

    private func translate() {
        guard hasText else {
            pasteAndTranslate()
            return
        }
        presentation.collapsedSuppliers.removeAll()
        model.translate()
    }

    private func pasteAndTranslate() {
        let input = Clipboard.text
        guard input.hasNonWhitespace else {
            if !hasText { presentation.showEmptyClipboardHint = true }
            focusEditor()
            return
        }
        presentation.collapsedSuppliers.removeAll()
        model.begin(with: input)
    }
}

// Keep the editor at the top of the old window frame while AppKit applies the new fitting height.
private struct TranslationPanelLayout: Layout {
    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        guard let content = subviews.first else { return .zero }
        let size = content.sizeThatFits(ProposedViewSize(width: proposal.width, height: nil))
        guard let height = proposal.height, height.isFinite, height > 0 else { return size }
        return CGSize(width: size.width, height: height)
    }

    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        subviews.first?.place(at: CGPoint(x: bounds.midX, y: bounds.minY), anchor: .top,
                              proposal: ProposedViewSize(width: bounds.width, height: nil))
    }
}

private struct AppleTranslationTask: View {
    let model: TranslationModel

    var body: some View {
        AppleTranslationHost(
            request: model.appleSessionRequest,
            cancelToken: model.appleCancelToken
        ) { jobID, session in
            await model.runAppleSession(jobID: jobID, session: session)
        }
    }
}

private struct TranslationServiceRow: View {
    static let resultPadding: CGFloat = 10

    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    let model: TranslationModel
    let supplier: SupplierConfig
    let expanded: Bool
    let resultWidth: CGFloat
    let resultHeight: CGFloat
    @Binding var copiedResult: String?
    @Binding var speech: SpeechPlayback?
    let toggleExpanded: () -> Void

    var body: some View {
        let output = model.output(for: supplier.id)
        VStack(alignment: .leading, spacing: 0) {
            Button {
                toggleExpanded()
                if expanded, speech?.playing == .translation(supplier.id) { speech?.stop() }
            } label: {
                HStack(spacing: 8) {
                    LucideIcon(name: supplier.iconName, size: 14)
                        .foregroundStyle(Color.accentColor)
                    Text(supplier.cardTitle)
                        .font(.system(size: 14, weight: .medium))
                        .lineLimit(1)
                    Spacer()
                    LucideIcon(name: "chevron-right", size: 13)
                        .foregroundStyle(.secondary)
                        .rotationEffect(.degrees(expanded ? 90 : 0))
                        .animation(reduceMotion ? nil : DisclosureAnimation.spring, value: expanded)
                }
                .padding(.horizontal, 10)
                .frame(height: 34)
                .contentShape(Rectangle())
            }
            .buttonStyle(PanelButtonStyle(cornerRadius: 9))
            .accessibilityValue(expanded ? "已展开" : "已折叠")
            SmoothCollapse(isExpanded: expanded) {
                VStack(alignment: .leading, spacing: 0) {
                    Divider().padding(.horizontal, 10)
                    serviceOutput(output, for: supplier.id)
                }
            }
        }
        .background(RoundedRectangle(cornerRadius: 9).fill(.primary.opacity(0.055)))
        .onChange(of: output) {
            if copiedResult == supplier.id { copiedResult = nil }
            if speech?.playing == .translation(supplier.id) { speech?.stop() }
        }
    }

    private func serviceOutput(_ output: TranslationOutput, for supplierID: String) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            switch output {
            case .translating:
                LoadingSweepLabel(title: "正在翻译")
                    .frame(maxWidth: .infinity, minHeight: 22, alignment: .center)
            case .failed(let error):
                TranslationResultText(text: error, width: resultWidth, maximumHeight: resultHeight)
            case .translated(let text, let language):
                TranslationResultText(text: text, width: resultWidth, maximumHeight: resultHeight)
                let copied = copiedResult == supplierID
                HStack(spacing: 3) {
                    SpeechButton(item: .translation(supplierID), text: text, language: language, speech: $speech)
                    iconButton(copied ? "check" : "copy", label: copied ? "已复制" : "复制译文") {
                        Clipboard.write(text)
                        copiedResult = supplierID
                    }
                }
            case .idle:
                Text("按 Enter 翻译")
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, minHeight: 22, alignment: .center)
            }
        }
        .font(.system(size: 14))
        .padding(.horizontal, Self.resultPadding)
        .padding(.vertical, 8)
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

private struct TranslationResultText: View {
    let text: String
    let width: CGFloat
    let maximumHeight: CGFloat

    var body: some View {
        if text.utf8.count >= 4_096 {
            scrollable
        } else {
            ViewThatFits(in: .vertical) {
                Text(text)
                    .fixedSize(horizontal: false, vertical: true)
                    .textSelection(.enabled)
                scrollable
            }
            .frame(maxHeight: maximumHeight, alignment: .topLeading)
        }
    }

    private var scrollable: some View {
        ScrollableResultText(text: text)
            .frame(width: width, height: maximumHeight)
    }
}

private struct ScrollableResultText: NSViewRepresentable {
    let text: String

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSScrollView()
        scroll.drawsBackground = false
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true

        let view = NSTextView(usingTextLayoutManager: true)
        view.isEditable = false
        view.isSelectable = true
        view.isRichText = false
        view.drawsBackground = false
        view.autoresizingMask = [.width]
        view.isVerticallyResizable = true
        view.isHorizontallyResizable = false
        view.maxSize = CGSize(width: CGFloat.greatestFiniteMagnitude, height: CGFloat.greatestFiniteMagnitude)
        view.textContainer?.containerSize = CGSize(width: 0, height: CGFloat.greatestFiniteMagnitude)
        view.textContainer?.widthTracksTextView = true
        view.textContainer?.lineFragmentPadding = 0
        view.textContainerInset = .zero
        view.font = .systemFont(ofSize: 14)
        view.textColor = .labelColor
        view.setAccessibilityLabel("译文")
        scroll.documentView = view
        return scroll
    }

    func makeCoordinator() -> Coordinator { Coordinator() }

    func updateNSView(_ scroll: NSScrollView, context: Context) {
        guard context.coordinator.text != text, let view = scroll.documentView as? NSTextView else { return }
        view.string = text
        context.coordinator.text = text
        scroll.contentView.scroll(to: .zero)
        scroll.reflectScrolledClipView(scroll.contentView)
    }

    final class Coordinator {
        var text = ""
    }
}

private struct SpeechButton: View {
    let item: SpeechPlayback.Item
    let text: String
    let language: Language?
    @Binding var speech: SpeechPlayback?

    var body: some View {
        let playing = speech?.playing == item
        let label = item == .source ? "朗读原文" : "朗读译文"
        iconButton(playing ? "square" : "volume-2", label: playing ? "停止\(label)" : label) {
            let playback = speech ?? SpeechPlayback()
            speech = playback
            playback.toggle(item, text: text, language: language)
        }
    }
}

@MainActor
func iconButton(
    _ icon: String, label: String, selected: Bool = false, size: CGFloat = 14, action: @escaping () -> Void
) -> some View {
    Button(action: action) {
        LucideIcon(name: icon, size: size)
            .frame(width: 26, height: 26)
            .contentShape(Rectangle())
    }
    .buttonStyle(PanelButtonStyle(prominent: selected))
    .help(label)
    .accessibilityLabel(label)
}

private struct TranslationEditor: NSViewRepresentable {
    static let fontSize: CGFloat = 15
    static let minimumHeight: CGFloat = 72
    static let maximumHeight: CGFloat = 176
    private static let linePadding: CGFloat = 5
    private static let caretSpacing: CGFloat = 3
    static let placeholderLeading = linePadding + caretSpacing
    static let verticalInset: CGFloat = 1
    private static let layoutProbeLength = 4_096
    private static let paragraphBreaks = CharacterSet(charactersIn: "\r\n\u{2029}")

    @Binding var text: String
    let inputError: String?
    let isLoading: Bool
    let onFocusChange: (Bool) -> Void

    static func fittingHeight(for text: String, width: CGFloat, maximumHeight: CGFloat) -> CGFloat {
        guard !text.isEmpty else { return minimumHeight }
        let storage = text as NSString
        let viewport = CGSize(width: max(1, width - 2 * linePadding), height: maximumHeight + 2 * fontSize)
        if storage.length > layoutProbeLength {
            // Complete paragraphs let us bound the height without shaping the rest of a long paste.
            let range = NSRange(location: 0, length: layoutProbeLength)
            let paragraph = storage.rangeOfCharacter(from: paragraphBreaks, options: .backwards, range: range)
            if paragraph.location != NSNotFound {
                var end = NSMaxRange(paragraph)
                if end < storage.length, storage.character(at: end - 1) == 13, storage.character(at: end) == 10 {
                    end += 1
                }
                let prefix = storage.substring(to: end) as NSString
                if measuredHeight(of: prefix, viewport: viewport) >= maximumHeight {
                    return max(minimumHeight, maximumHeight)
                }
            }
        }
        let measured = text.last?.isNewline == true ? (text + " ") as NSString : storage
        return max(minimumHeight, min(maximumHeight, measuredHeight(of: measured, viewport: viewport)))
    }

    private static func measuredHeight(of text: NSString, viewport: CGSize) -> CGFloat {
        let bounds = text.boundingRect(
            with: viewport,
            options: [.usesLineFragmentOrigin, .usesFontLeading],
            attributes: [.font: NSFont.systemFont(ofSize: fontSize)],
            context: nil
        )
        return ceil(bounds.height) + 2 * verticalInset
    }

    @MainActor
    final class HeightCache {
        private var text: String?
        private var width: CGFloat = 0
        private var intrinsicHeight: CGFloat = minimumHeight

        func height(for text: String, width: CGFloat, maximumHeight: CGFloat) -> CGFloat {
            if self.text != text || self.width != width {
                intrinsicHeight = fittingHeight(for: text, width: width, maximumHeight: TranslationEditor.maximumHeight)
                self.text = text
                self.width = width
            }
            return max(minimumHeight, min(maximumHeight, intrinsicHeight))
        }
    }

    func makeCoordinator() -> Coordinator { Coordinator(self) }

    func makeNSView(context: Context) -> NSScrollView {
        let scroll = NSScrollView()
        scroll.drawsBackground = false
        scroll.hasVerticalScroller = true
        scroll.autohidesScrollers = true
        let editor = EditorView(usingTextLayoutManager: true)
        editor.autoresizingMask = [.width]
        editor.isVerticallyResizable = true
        editor.isHorizontallyResizable = false
        editor.minSize = NSSize(width: 0, height: Self.minimumHeight)
        editor.maxSize = NSSize(width: CGFloat.greatestFiniteMagnitude, height: CGFloat.greatestFiniteMagnitude)
        editor.textContainer?.containerSize = NSSize(width: 0, height: CGFloat.greatestFiniteMagnitude)
        editor.textContainer?.widthTracksTextView = true
        editor.textContainer?.lineFragmentPadding = Self.linePadding
        editor.textContainerInset = NSSize(width: 0, height: Self.verticalInset)
        editor.drawsBackground = false
        editor.focusRingType = .none
        editor.isRichText = false
        editor.allowsUndo = true
        editor.font = .systemFont(ofSize: Self.fontSize)
        editor.textColor = .labelColor
        editor.insertionPointColor = .labelColor
        editor.setAccessibilityLabel("原文")
        editor.delegate = context.coordinator
        editor.onFocusChange = { [weak coordinator = context.coordinator] focused in
            Task { @MainActor in coordinator?.editor.onFocusChange(focused) }
        }
        editor.onUnmark = { [weak coordinator = context.coordinator, weak editor] in
            Task { @MainActor in
                if let editor { coordinator?.publishCommittedText(from: editor) }
            }
        }
        scroll.documentView = editor
        return scroll
    }

    func updateNSView(_ scroll: NSScrollView, context: Context) {
        context.coordinator.editor = self
        guard let editor = scroll.documentView as? EditorView else { return }
        let placeholder = isLoading ? "" : (inputError ?? "输入或粘贴文字")
        if editor.placeholder != placeholder {
            editor.placeholder = placeholder
            editor.setAccessibilityHelp(inputError)
        }
        if context.coordinator.committedText != text, !editor.hasMarkedText() {
            let needsPlaceholderUpdate = context.coordinator.committedText.isEmpty != text.isEmpty
            editor.string = text
            context.coordinator.committedText = text
            if needsPlaceholderUpdate { editor.needsDisplay = true }
        }
    }

    @MainActor
    final class Coordinator: NSObject, NSTextViewDelegate {
        var editor: TranslationEditor
        var committedText = ""

        init(_ editor: TranslationEditor) { self.editor = editor }

        func textDidChange(_ notification: Notification) {
            guard let view = notification.object as? EditorView else { return }
            publishCommittedText(from: view)
        }

        func publishCommittedText(from view: EditorView) {
            guard !view.isSettingMarkedText, !view.hasMarkedText() else { return }
            let text = view.string
            if committedText.isEmpty != text.isEmpty { view.needsDisplay = true }
            committedText = text
            if editor.text != text { editor.text = text }
        }
    }

    final class EditorView: NSTextView {
        var onFocusChange: ((Bool) -> Void)?
        var onUnmark: (() -> Void)?
        private(set) var isSettingMarkedText = false
        var placeholder = "" {
            didSet { if oldValue != placeholder { needsDisplay = true } }
        }

        var showsPlaceholder: Bool { textStorage?.length == 0 && !hasMarkedText() }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            (window as? UtilityPanel)?.sourceEditor = self
        }

        override func becomeFirstResponder() -> Bool {
            guard super.becomeFirstResponder() else { return false }
            onFocusChange?(true)
            return true
        }

        override func resignFirstResponder() -> Bool {
            guard super.resignFirstResponder() else { return false }
            onFocusChange?(false)
            return true
        }

        override func setMarkedText(_ string: Any, selectedRange: NSRange, replacementRange: NSRange) {
            let hadPlaceholder = showsPlaceholder
            isSettingMarkedText = true
            super.setMarkedText(string, selectedRange: selectedRange, replacementRange: replacementRange)
            isSettingMarkedText = false
            if hadPlaceholder != showsPlaceholder { needsDisplay = true }
        }

        override func unmarkText() {
            let wasMarked = hasMarkedText()
            super.unmarkText()
            if wasMarked {
                if showsPlaceholder { needsDisplay = true }
                onUnmark?()
            }
        }

        override func draw(_ dirtyRect: CGRect) {
            super.draw(dirtyRect)
            guard showsPlaceholder, !placeholder.isEmpty else { return }
            let text = NSAttributedString(string: placeholder, attributes: [
                .font: font ?? NSFont.systemFont(ofSize: TranslationEditor.fontSize), .foregroundColor: NSColor.secondaryLabelColor
            ])
            let origin = textContainerOrigin
            let leading = origin.x + TranslationEditor.placeholderLeading
            let rect = CGRect(x: leading, y: origin.y, width: max(0, bounds.width - leading - origin.x),
                              height: bounds.height - origin.y)
            text.draw(with: rect, options: .usesLineFragmentOrigin)
        }
    }
}

struct LoadingSweepLabel: View {
    let title: String
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var sweeping = false

    var body: some View {
        Text(title)
            .foregroundStyle(Color(nsColor: .secondaryLabelColor))
            .overlay {
                if !reduceMotion {
                    Text(title)
                        .foregroundStyle(.white)
                        .shadow(color: .black.opacity(0.5), radius: 0.8)
                        .mask {
                            GeometryReader { proxy in
                                let width = proxy.size.width
                                let band = width / 2
                                LinearGradient(colors: [.clear, .white, .clear], startPoint: .leading, endPoint: .trailing)
                                    .frame(width: band)
                                    .offset(x: sweeping ? width : -band)
                            }
                        }
                        .onAppear {
                            withAnimation(.linear(duration: 1.25).repeatForever(autoreverses: false)) {
                                sweeping = true
                            }
                        }
                        .onDisappear { sweeping = false }
                }
            }
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(title)
    }
}
