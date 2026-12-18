import AppKit
import SwiftUI
import Observation

@MainActor
@Observable
final class SettingsPermissions {
    var granted = Set<AppPermission>()
    var loginItem = LoginItemStatus.unavailable
}

@MainActor
@Observable
final class ImageTranslateSettings {
    var mode: ImageTranslateMode
    var nativeProvider: CloudAccount
    var showOriginal: Bool
    var stitchOCRProvider: OCRProvider
    var stitchTranslationID: String

    private let defaults: UserDefaults

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
        let loaded = ImageTranslatePreferences.load(from: defaults)
        mode = loaded.mode
        nativeProvider = loaded.nativeProvider
        showOriginal = loaded.showOriginal
        stitchOCRProvider = loaded.stitchOCRProvider
        stitchTranslationID = loaded.stitchTranslationID
    }

    var preferences: ImageTranslatePreferences {
        ImageTranslatePreferences(
            mode: mode,
            nativeProvider: nativeProvider,
            showOriginal: showOriginal,
            stitchOCRProvider: stitchOCRProvider,
            stitchTranslationID: stitchTranslationID
        )
    }

    func reload() {
        let loaded = ImageTranslatePreferences.load(from: defaults)
        if mode != loaded.mode { mode = loaded.mode }
        if nativeProvider != loaded.nativeProvider { nativeProvider = loaded.nativeProvider }
        if showOriginal != loaded.showOriginal { showOriginal = loaded.showOriginal }
        if stitchOCRProvider != loaded.stitchOCRProvider { stitchOCRProvider = loaded.stitchOCRProvider }
        if stitchTranslationID != loaded.stitchTranslationID { stitchTranslationID = loaded.stitchTranslationID }
    }

    func save() {
        preferences.save(to: defaults)
    }
}

enum SettingsSection: String, CaseIterable, Identifiable {
    case translation
    case ocr
    case imageTranslation
    case suppliers
    case shortcuts
    case permissions
    case mode
    case about

    var id: Self { self }

    var title: String {
        switch self {
        case .translation: "翻译服务"
        case .ocr: "OCR 服务"
        case .imageTranslation: "图片翻译"
        case .suppliers: "供应商"
        case .shortcuts: "快捷键"
        case .permissions: "系统权限"
        case .mode: "运行模式"
        case .about: "关于"
        }
    }

    var icon: String {
        switch self {
        case .translation: "languages"
        case .ocr: "scan-text"
        case .imageTranslation: "image"
        case .suppliers: "server"
        case .shortcuts: "keyboard"
        case .permissions: "shield-check"
        case .mode: "settings-2"
        case .about: "info"
        }
    }
}

@MainActor
@Observable
final class SettingsNavigation {
    var requestedSection: SettingsSection?
}

/// Non-observable scroll tracker so updating section offsets never invalidates SwiftUI view bodies.
@MainActor
private final class ScrollSpyTracker {
    var tops: [SettingsSection: CGFloat] = [:]
}

struct SettingsView: View {
    static let preferredSize = CGSize(width: 780, height: 590)
    static let minimumSize = CGSize(width: 680, height: 480)
    fileprivate static let sidebarWidth: CGFloat = 196

    @Bindable var model: TranslationModel
    @Bindable var imageSettings: ImageTranslateSettings
    let shortcuts: GlobalShortcuts
    let updateState: UpdateState
    let navigation: SettingsNavigation
    let credentialsChanged: (CloudAccount) -> Void
    let ocrChanged: (OCRProvider) -> Void
    let imagePreferencesChanged: (ImageTranslatePreferences) -> Void
    let checkForUpdates: () -> Void
    let startUpdateDownload: () -> Void
    let cancelUpdateDownload: () -> Void
    let reopenUpdateInstaller: () -> Void
    let quitApp: () -> Void
    let autoCheckUpdatesChanged: (Bool) -> Void
    let permissions: SettingsPermissions
    let refreshPermissions: () -> Void
    let requestPermission: (AppPermission) -> Void
    let lightweightModeChanged: (Bool) -> Void
    let readUsage: (CloudMeter, Bool) async throws -> (used: Decimal, note: String?)
    let checkCapabilities: (CloudAccount) async throws -> ProviderCapabilities

    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @AppStorage(OCRProvider.preferenceKey) private var ocrProvider = OCRProvider.appleVision
    @AppStorage(TranslationPresentation.lightweightModeKey) private var lightweightMode = false
    @State private var autoCheckUpdates = UpdateChecker.isAutoCheckEnabled()
    @State private var activeSection: SettingsSection = .translation
    @State private var programmaticScrollLock = false
    @State private var scrollLockTask: Task<Void, Never>?
    @State private var scrollTracker = ScrollSpyTracker()
    @State private var expandedSupplierID: String?
    @State private var openAIDrafts: [String: OpenAIDraft] = [:]
    @State private var cloudDrafts: [CloudAccount: CloudCredentials] = [:]
    @State private var supplierStatus: [String: String] = [:]
    @State private var supplierStatusIsError: [String: Bool] = [:]
    @State private var checkingAccounts = Set<CloudAccount>()
    @State private var capabilityVersions: [CloudAccount: Int] = [:]
    @State private var capabilityTasks: [CloudAccount: Task<Void, Never>] = [:]
    @State private var usageVersions: [CloudAccount: Int] = [:]
    @State private var usage = SettingsUsage()

    private struct OpenAIDraft {
        var name: String
        var baseURL: String
        var model: String
        var apiKey: String
        var allowKeyless: Bool
        var userAgent: String
    }

    var body: some View {
        ScrollViewReader { proxy in
            HStack(spacing: 0) {
                sidebar(scrollProxy: proxy)
                    .frame(width: Self.sidebarWidth)
                Rectangle()
                    .fill(Color.primary.opacity(0.09))
                    .frame(width: 1)
                    .ignoresSafeArea()
                contentPane(scrollProxy: proxy)
            }
            .onChange(of: navigation.requestedSection) { _, section in
                guard let section else { return }
                navigation.requestedSection = nil
                scrollTo(section, using: proxy)
            }
            .onAppear {
                refreshPermissions()
                syncCredentialState()
                imageSettings.reload()
                for supplier in model.suppliers {
                    if let account = supplier.cloudAccount,
                       model.hasCredential(for: supplier.id),
                       !supplier.capabilities.hasChecked {
                        requestCapabilityCheck(account, userInitiated: false, autoEnableOnFirstConfig: false)
                    }
                }
                if let section = navigation.requestedSection {
                    navigation.requestedSection = nil
                    Task { @MainActor in
                        scrollTo(section, using: proxy)
                    }
                }
            }
            .onDisappear {
                scrollLockTask?.cancel()
                scrollLockTask = nil
                for task in capabilityTasks.values { task.cancel() }
                capabilityTasks.removeAll()
                checkingAccounts.removeAll()
                usage.cancelAll()
                FloatingTooltipPresenter.shared.tearDown()
            }
        }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            refreshPermissions()
        }
        .onChange(of: ocrProvider) { _, provider in
            ocrChanged(provider)
        }
    }

    // MARK: - Frosted Glass Sidebar

    private func sidebar(scrollProxy: ScrollViewProxy) -> some View {
        ZStack(alignment: .topLeading) {
            SidebarVisualEffect()
                .ignoresSafeArea()

            VStack(alignment: .leading, spacing: 0) {
                HStack(alignment: .center, spacing: 9) {
                    if let brandIcon = LuqriApp.brandIcon {
                        Image(nsImage: brandIcon)
                            .resizable()
                            .scaledToFit()
                            .frame(width: 32, height: 32)
                    }
                    HStack(alignment: .firstTextBaseline, spacing: 6) {
                        Text("Luqri")
                            .font(.system(size: 22, weight: .semibold))
                            .foregroundStyle(.primary)
                        Text("v\(updateState.status.currentVersion)")
                            .font(.system(size: 12, weight: .regular))
                            .foregroundStyle(.secondary)
                    }
                    Spacer(minLength: 0)
                }
                .padding(.top, 8)
                .padding(.horizontal, 14)
                .padding(.bottom, 12)

                VStack(spacing: 3) {
                    ForEach(SettingsSection.allCases) { section in
                        SidebarNavPill(
                            section: section,
                            selected: activeSection == section
                        ) {
                            scrollTo(section, using: scrollProxy)
                        }
                    }
                }
                .padding(.horizontal, 10)

                Spacer(minLength: 0)

                if updateState.status.hasActiveNotice {
                    SidebarUpgradeButton(tooltip: sidebarUpdateTooltip(for: updateState.status)) {
                        scrollTo(.about, using: scrollProxy)
                    }
                    .padding(.leading, 12)
                    .padding(.bottom, 12)
                }
            }
        }
    }

    // MARK: - Continuous Right Pane

    private func contentPane(scrollProxy: ScrollViewProxy) -> some View {
        ScrollView(.vertical) {
            VStack(alignment: .leading, spacing: 26) {
                sectionContainer(.translation) { translationSection }
                sectionContainer(.ocr) { ocrSection }
                sectionContainer(.imageTranslation) { imageTranslationSection(scrollProxy: scrollProxy) }
                sectionContainer(.suppliers) { suppliersSection }
                sectionContainer(.shortcuts) { shortcutsSection }
                sectionContainer(.permissions) { permissionsSection }
                sectionContainer(.mode) { modeSection }
                sectionContainer(.about) { aboutSection(scrollProxy: scrollProxy) }
            }
            .padding(.horizontal, 30)
            .padding(.top, 14)
            .padding(.bottom, 36)
            .frame(maxWidth: 560, alignment: .leading)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .coordinateSpace(name: "settingsScroll")
        .background(Color(nsColor: .windowBackgroundColor).ignoresSafeArea())
    }

    private func sectionContainer<Content: View>(
        _ section: SettingsSection,
        @ViewBuilder content: () -> Content
    ) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(section.title)
                .font(.system(size: 13, weight: .semibold))
                .foregroundStyle(.secondary)
                .padding(.leading, 4)
            content()
        }
        .id(section)
        .onGeometryChange(for: CGFloat.self, of: { proxy in
            proxy.frame(in: .named("settingsScroll")).minY.rounded()
        }) { _, minY in
            scrollTracker.tops[section] = minY
            updateActiveSectionFromScroll()
        }
    }

    private func scrollTo(_ section: SettingsSection, using proxy: ScrollViewProxy) {
        activeSection = section
        programmaticScrollLock = true
        scrollLockTask?.cancel()
        if reduceMotion {
            proxy.scrollTo(section, anchor: .top)
        } else {
            withAnimation(.easeInOut(duration: 0.22)) {
                proxy.scrollTo(section, anchor: .top)
            }
        }
        scrollLockTask = Task { @MainActor in
            try? await Task.sleep(for: .milliseconds(reduceMotion ? 50 : 320))
            if !Task.isCancelled { programmaticScrollLock = false }
        }
    }

    private func updateActiveSectionFromScroll() {
        guard !programmaticScrollLock else { return }
        let threshold: CGFloat = 72
        var best: SettingsSection = .translation
        for section in SettingsSection.allCases {
            if let top = scrollTracker.tops[section], top <= threshold {
                best = section
            }
        }
        if activeSection != best {
            activeSection = best
        }
    }

    // MARK: - Section 1: 翻译服务（仅显示已配置密钥或免密供应商）

    private var unifiedPickerWidth: CGFloat {
        let font = NSFont.systemFont(ofSize: 13)
        var labels: [String] = [
            model.source?.title ?? "自动检测",
            model.target?.title ?? "自动选择",
            ocrProvider.title,
            imageSettings.mode.title
        ]
        if imageSettings.mode == .native {
            if let activeNative = imageSettings.preferences.activeNativeProvider(available: model.availableImageTranslateAccounts) {
                labels.append(activeNative.title)
            }
        } else {
            let stitchOCR = imageSettings.preferences.activeStitchOCRProvider(
                available: model.availableOCRProviders, fallback: ocrProvider
            )
            labels.append(stitchOCR.title)
            if let stitchTrans = imageSettings.preferences.activeStitchTranslationSupplier(
                configured: model.configuredTranslationSuppliers, enabled: model.enabledSuppliers
            ) {
                labels.append(stitchTrans.displayTitle)
            }
        }
        var maxWidth: CGFloat = 108
        for label in labels {
            let measured = (label as NSString).size(withAttributes: [.font: font]).width
            maxWidth = max(maxWidth, ceil(measured) + 46)
        }
        return min(maxWidth, 172)
    }

    private var translationSection: some View {
        let pickerWidth = unifiedPickerWidth
        let sourceOptions: [PopUpOption<Language?>] = [PopUpOption(value: nil, title: "自动检测")]
            + Language.allCases.map { PopUpOption(value: Optional($0), title: $0.title) }
        let targetOptions: [PopUpOption<Language?>] = [PopUpOption(value: nil, title: "自动选择")]
            + Language.allCases.map { PopUpOption(value: Optional($0), title: $0.title) }

        return SettingsCard {
            settingsRow("原文语言") {
                UniformPopUpPicker(
                    accessibilityLabel: "原文语言",
                    options: sourceOptions,
                    selection: model.source,
                    width: pickerWidth
                ) { model.source = $0 }
            }
            cardDivider
            settingsRow("译文语言") {
                UniformPopUpPicker(
                    accessibilityLabel: "译文语言",
                    options: targetOptions,
                    selection: model.target,
                    width: pickerWidth
                ) { model.target = $0 }
            }
            ForEach(model.configuredTranslationSuppliers) { supplier in
                cardDivider
                let enabled = model.isEnabled(supplier.id)
                settingsRow {
                    HStack(spacing: 6) {
                        if enabled, let meter = supplier.translationMeter {
                            usageRing(meter)
                        }
                        Toggle(supplier.settingsTitle, isOn: Binding(
                            get: { model.isEnabled(supplier.id) },
                            set: { model.setEnabled($0, for: supplier.id) }
                        ))
                        .toggleStyle(.checkbox)
                        .labelsHidden()
                    }
                    .frame(minHeight: 22)
                } label: {
                    HStack(spacing: 8) {
                        Text(supplier.settingsTitle)
                            .lineLimit(1)
                        if supplier.kind == .openAICompatible {
                            let modelName = supplier.model.trimmingCharacters(in: .whitespacesAndNewlines)
                            if !modelName.isEmpty {
                                Text(modelName)
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                                    .lineLimit(1)
                            }
                        }
                    }
                }
            }
        }
    }

    // MARK: - Section 2: OCR 服务（仅显示已配置密钥或内置 OCR）

    private var ocrSection: some View {
        let providers = model.availableOCRProviders
        let pickerWidth = unifiedPickerWidth
        let options = providers.map { PopUpOption(value: $0, title: $0.title) }
        return SettingsCard {
            settingsRow("识别服务") {
                HStack(spacing: 6) {
                    if let meter = ocrProvider.meter {
                        usageRing(meter)
                    }
                    UniformPopUpPicker(
                        accessibilityLabel: "识别服务",
                        options: options,
                        selection: ocrProvider,
                        width: pickerWidth
                    ) { ocrProvider = $0 }
                }
            }
        }
    }

    // MARK: - Section 3: 图片翻译（支持拼接流水线与云端原生两种模式）

    private func imageTranslationSection(scrollProxy: ScrollViewProxy) -> some View {
        let isNative = imageSettings.mode == .native
        let availableNative = model.availableImageTranslateAccounts
        let availableOCR = model.availableOCRProviders
        let configuredTrans = model.configuredTranslationSuppliers
        let pickerWidth = unifiedPickerWidth
        let modeOptions = ImageTranslateMode.allCases.map { PopUpOption(value: $0, title: $0.title) }

        return SettingsCard {
            settingsRow("翻译模式") {
                UniformPopUpPicker(
                    accessibilityLabel: "翻译模式",
                    options: modeOptions,
                    selection: imageSettings.mode,
                    width: pickerWidth
                ) { next in
                    imageSettings.mode = next
                    if next == .native,
                       let active = imageSettings.preferences.activeNativeProvider(available: availableNative) {
                        imageSettings.nativeProvider = active
                    }
                    persistImageSettings()
                }
            }
            .help("拼接：本地 OCR 识别并重绘原图；原生：云端直接返回译后图片。")

            cardDivider

            if isNative {
                if availableNative.isEmpty {
                    settingsRow {
                        Button("配置供应商…") {
                            scrollTo(.suppliers, using: scrollProxy)
                        }
                        .controlSize(.small)
                    } label: {
                        Text("尚未开通可用的原生图片翻译服务")
                            .font(.system(size: 13))
                            .foregroundStyle(.secondary)
                    }
                } else {
                    let activeAccount = imageSettings.preferences.activeNativeProvider(available: availableNative) ?? availableNative[0]
                    let nativeOptions = availableNative.map { PopUpOption(value: $0, title: $0.title) }
                    settingsRow("图片翻译服务") {
                        HStack(spacing: 6) {
                            usageRing(activeAccount.imageTranslationMeter)
                            UniformPopUpPicker(
                                accessibilityLabel: "图片翻译服务",
                                options: nativeOptions,
                                selection: activeAccount,
                                width: pickerWidth
                            ) { next in
                                imageSettings.nativeProvider = next
                                persistImageSettings()
                            }
                        }
                    }
                }
            } else {
                let activeStitchOCR = imageSettings.preferences.activeStitchOCRProvider(
                    available: availableOCR, fallback: ocrProvider
                )
                let stitchOCROptions = availableOCR.map { PopUpOption(value: $0, title: $0.title) }
                settingsRow("识别服务") {
                    HStack(spacing: 6) {
                        if let meter = activeStitchOCR.meter {
                            usageRing(meter)
                        }
                        UniformPopUpPicker(
                            accessibilityLabel: "识别服务",
                            options: stitchOCROptions,
                            selection: activeStitchOCR,
                            width: pickerWidth
                        ) { next in
                            imageSettings.stitchOCRProvider = next
                            persistImageSettings()
                        }
                    }
                }

                cardDivider

                if configuredTrans.isEmpty {
                    settingsRow {
                        Button("配置供应商…") {
                            scrollTo(.suppliers, using: scrollProxy)
                        }
                        .controlSize(.small)
                    } label: {
                        Text("尚未配置可用的翻译供应商")
                            .font(.system(size: 13))
                            .foregroundStyle(.secondary)
                    }
                } else {
                    let activeTrans = imageSettings.preferences.activeStitchTranslationSupplier(
                        configured: configuredTrans, enabled: model.enabledSuppliers
                    ) ?? configuredTrans[0]
                    let stitchTransOptions = configuredTrans.map { PopUpOption(value: $0.id, title: $0.displayTitle) }
                    settingsRow("翻译服务") {
                        HStack(spacing: 6) {
                            if let meter = activeTrans.translationMeter {
                                usageRing(meter)
                            }
                            UniformPopUpPicker(
                                accessibilityLabel: "翻译服务",
                                options: stitchTransOptions,
                                selection: activeTrans.id,
                                width: pickerWidth
                            ) { nextID in
                                imageSettings.stitchTranslationID = nextID
                                persistImageSettings()
                            }
                        }
                    }
                }
            }

            cardDivider

            settingsRow("显示原图") {
                Toggle("显示原图", isOn: Binding(
                    get: { imageSettings.showOriginal },
                    set: { show in
                        imageSettings.showOriginal = show
                        persistImageSettings()
                    }
                ))
                .toggleStyle(.checkbox)
                .labelsHidden()
            }
        }
    }

    private func persistImageSettings() {
        imageSettings.save()
        imagePreferencesChanged(imageSettings.preferences)
    }

    // MARK: - Section 3: 供应商（添加制 + 对齐能力列 + 平滑可打断展开动画）

    private var suppliersSection: some View {
        SettingsCard {
            ForEach(Array(model.suppliers.enumerated()), id: \.element.id) { index, supplier in
                if index > 0 { cardDivider }
                supplierRow(supplier)
            }
            cardDivider
            HStack {
                AddSupplierMenuButton(
                    items: SupplierKind.addableCatalog.map { kind in
                        let addable = model.canAdd(kind)
                        return AddSupplierMenuItem(
                            kind: kind,
                            title: addable ? kind.defaultName : "\(kind.defaultName)（已添加）",
                            enabled: addable
                        )
                    },
                    onSelect: addSupplier
                )
                Spacer()
            }
            .padding(.horizontal, 14)
            .padding(.vertical, 8)
        }
    }

    @ViewBuilder
    private func supplierRow(_ supplier: SupplierConfig) -> some View {
        let expanded = expandedSupplierID == supplier.id && supplier.isExpandable
        let hasCred = model.hasCredential(for: supplier.id)
        let rowHeader = HStack(spacing: 8) {
            HStack(spacing: 8) {
                LucideIcon(name: supplier.iconName, size: 14)
                    .foregroundStyle(Color.accentColor)
                Text(supplier.settingsTitle)
                    .font(.system(size: 13))
                    .foregroundStyle(.primary)
                    .lineLimit(1)
                    .truncationMode(.tail)
            }
            .frame(maxWidth: .infinity, alignment: .leading)

            // Fixed 3-Column Aligned Capability Badges
            HStack(spacing: 4) {
                capabilitySlot(active: supplier.supportsTextTranslation, icon: "type", tooltip: "支持文本翻译")
                capabilitySlot(active: supplier.supportsOCR, icon: "scan-text", tooltip: "支持 OCR 识别")
                capabilitySlot(active: supplier.supportsImageTranslation, icon: "image", tooltip: "支持图片翻译")
            }

            Text(supplier.statusLabel(hasCredential: hasCred))
                .font(.system(size: 12))
                .foregroundStyle(.secondary)
                .lineLimit(1)
                .frame(width: 72, alignment: .trailing)

            Group {
                if supplier.isExpandable {
                    LucideIcon(name: "chevron-right", size: 12)
                        .foregroundStyle(.secondary)
                        .rotationEffect(.degrees(expanded ? 90 : 0))
                        .animation(reduceMotion ? nil : DisclosureAnimation.spring, value: expanded)
                } else {
                    Color.clear
                }
            }
            .frame(width: 14, height: 14)
        }
        .padding(.horizontal, 14)
        .frame(minHeight: 40)
        .contentShape(Rectangle())

        VStack(spacing: 0) {
            if supplier.isExpandable {
                Button {
                    toggleExpand(supplier)
                } label: {
                    rowHeader
                }
                .buttonStyle(.plain)
                .accessibilityLabel(supplier.settingsTitle)
                .accessibilityValue(expanded ? "已展开" : "已折叠")
                .accessibilityHint("展开或收起供应商配置")
            } else {
                rowHeader
            }

            if supplier.isExpandable {
                SmoothCollapse(isExpanded: expanded) {
                    VStack(spacing: 0) {
                        cardDivider
                        supplierEditor(supplier)
                            .padding(.horizontal, 14)
                            .padding(.vertical, 12)
                            .background(Color.primary.opacity(0.02))
                    }
                }
            }
        }
    }

    private func capabilitySlot(active: Bool, icon: String, tooltip: String) -> some View {
        Group {
            if active {
                CapabilityBadge(icon: icon, tooltip: tooltip)
            } else {
                Color.clear.frame(width: 20, height: 18)
            }
        }
    }

    @ViewBuilder
    private func supplierEditor(_ supplier: SupplierConfig) -> some View {
        switch supplier.kind {
        case .openAICompatible:
            openAIEditor(supplier)
        case .volcengine, .aliyun:
            if let account = supplier.cloudAccount {
                cloudAccountEditor(supplier, account: account)
            }
        case .bilibili, .google, .edge:
            HStack {
                deleteSupplierButton(for: supplier)
                Spacer()
            }
        case .apple:
            EmptyView()
        }
    }

    private func deleteSupplierButton(for supplier: SupplierConfig) -> some View {
        Button(role: .destructive) {
            removeSupplier(supplier)
        } label: {
            Text("删除供应商")
                .foregroundStyle(Color(nsColor: .systemRed))
        }
        .controlSize(.small)
    }

    private func openAIEditor(_ supplier: SupplierConfig) -> some View {
        let draftBinding = Binding<OpenAIDraft>(
            get: { openAIDrafts[supplier.id] ?? makeOpenAIDraft(for: supplier) },
            set: { openAIDrafts[supplier.id] = $0 }
        )
        let hasKey = model.hasCredential(for: supplier.id)
        let message = supplierStatus[supplier.id] ?? ""

        return VStack(alignment: .leading, spacing: 10) {
            editorFieldRow("显示名称") {
                TextField("例如 DeepSeek / OpenAI", text: draftBinding.name)
                    .textFieldStyle(.roundedBorder)
            }
            editorFieldRow("接口地址") {
                TextField("https://api.openai.com/v1", text: draftBinding.baseURL)
                    .textFieldStyle(.roundedBorder)
            }
            editorFieldRow("模型名称") {
                TextField("例如 deepseek-chat / gpt-4o-mini", text: draftBinding.model)
                    .textFieldStyle(.roundedBorder)
            }
            editorFieldRow("API Key") {
                secretInputRow(title: "API Key", text: draftBinding.apiKey, supplierID: supplier.id)
            }
            editorFieldRow("User-Agent") {
                TextField("可选", text: draftBinding.userAgent)
                    .textFieldStyle(.roundedBorder)
            }
            HStack(spacing: 10) {
                Text("允许免 Key 请求")
                    .font(.system(size: 12.5))
                    .foregroundStyle(.secondary)
                    .frame(width: 112, alignment: .leading)
                Toggle("允许免 Key 请求", isOn: draftBinding.allowKeyless)
                    .toggleStyle(.checkbox)
                    .labelsHidden()
                Spacer()
            }

            HStack(spacing: 8) {
                deleteSupplierButton(for: supplier)

                if !message.isEmpty {
                    Text(message)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                }

                Spacer()

                if hasKey {
                    Button("移除密钥", role: .destructive) {
                        removeOpenAIKey(for: supplier)
                    }
                    .controlSize(.small)
                }
                Button("保存配置") {
                    saveOpenAISupplier(supplier)
                }
                .controlSize(.small)
                .buttonStyle(.borderedProminent)
            }
            .padding(.top, 2)
        }
    }

    private func cloudAccountEditor(_ supplier: SupplierConfig, account: CloudAccount) -> some View {
        let draftBinding = Binding<CloudCredentials>(
            get: { cloudDrafts[account] ?? loadCloudDraft(account) },
            set: { cloudDrafts[account] = $0 }
        )
        let accessBinding = Binding<String>(
            get: { draftBinding.wrappedValue.accessKey },
            set: { draftBinding.wrappedValue = CloudCredentials(accessKey: $0, secretKey: draftBinding.wrappedValue.secretKey) }
        )
        let secretBinding = Binding<String>(
            get: { draftBinding.wrappedValue.secretKey },
            set: { draftBinding.wrappedValue = CloudCredentials(accessKey: draftBinding.wrappedValue.accessKey, secretKey: $0) }
        )
        let hasCred = model.hasCredential(for: supplier.id)
        let message = supplierStatus[supplier.id] ?? ""
        let isError = supplierStatusIsError[supplier.id] ?? false
        let checking = checkingAccounts.contains(account)

        return VStack(alignment: .leading, spacing: 10) {
            editorFieldRow("Access Key ID") {
                secretInputRow(title: "Access Key ID", text: accessBinding, supplierID: supplier.id)
            }
            editorFieldRow(account == .aliyun ? "AccessKey Secret" : "Secret Access Key") {
                secretInputRow(
                    title: account == .aliyun ? "AccessKey Secret" : "Secret Access Key",
                    text: secretBinding,
                    supplierID: supplier.id
                )
            }
            capabilityStatusRow(supplier: supplier, account: account, hasCred: hasCred, checking: checking)
            HStack(spacing: 8) {
                deleteSupplierButton(for: supplier)

                if !message.isEmpty {
                    Text(message)
                        .font(.caption)
                        .foregroundStyle(isError ? Color(nsColor: .systemRed) : .secondary)
                        .lineLimit(1)
                }

                Spacer()

                if hasCred {
                    Button("移除密钥", role: .destructive) {
                        removeCloudCredentials(for: supplier, account: account)
                    }
                    .controlSize(.small)
                }
                Button("保存密钥") {
                    saveCloudCredentials(for: supplier, account: account)
                }
                .controlSize(.small)
                .buttonStyle(.borderedProminent)
                .disabled(
                    accessBinding.wrappedValue.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ||
                    secretBinding.wrappedValue.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
                )
            }
            .padding(.top, 2)
        }
    }

    private func capabilityStatusRow(
        supplier: SupplierConfig, account: CloudAccount, hasCred: Bool, checking: Bool
    ) -> some View {
        func tooltip(name: String, item: CapabilityCheckItem) -> String {
            if checking { return "正在检测\(name)…" }
            if !hasCred { return "\(name)未开通（请先保存密钥）" }
            if !supplier.capabilities.hasChecked || item.service == .unknown {
                return "\(name)未检测"
            }
            if item.service == .enabled { return "\(name)已开通" }
            return item.detail.isEmpty ? "\(name)未开通" : "\(name)未开通\n\(item.detail)"
        }

        let specs: [(icon: String, name: String, item: CapabilityCheckItem)] = [
            ("type", "文本翻译", supplier.capabilities.textTranslate),
            ("scan-text", "OCR 识别", supplier.capabilities.ocr),
            ("image", "图片翻译", supplier.capabilities.imageTranslate)
        ]

        return HStack(spacing: 10) {
            Text("功能状态")
                .font(.system(size: 12.5))
                .foregroundStyle(.secondary)
                .frame(width: 112, alignment: .leading)

            HStack(spacing: 8) {
                ForEach(Array(specs.enumerated()), id: \.offset) { _, spec in
                    let isOpen = hasCred && supplier.capabilities.hasChecked && spec.item.service == .enabled
                    CapabilityStatusPill(
                        icon: spec.icon,
                        isOpen: isOpen,
                        tooltip: tooltip(name: spec.name, item: spec.item)
                    )
                }
            }

            Spacer()

            if hasCred {
                Button(checking ? "检测中…" : "重新检测") {
                    supplierStatus[supplier.id] = "正在检测功能与用量…"
                    supplierStatusIsError[supplier.id] = false
                    requestCapabilityCheck(account, userInitiated: true, autoEnableOnFirstConfig: false)
                }
                .controlSize(.small)
                .disabled(checking)
            }
        }
    }

    private func editorFieldRow<Control: View>(_ title: String, @ViewBuilder control: () -> Control) -> some View {
        HStack(spacing: 10) {
            Text(title)
                .font(.system(size: 12.5))
                .foregroundStyle(.secondary)
                .frame(width: 112, alignment: .leading)
            control()
        }
    }

    private func secretInputRow(title: String, text: Binding<String>, supplierID: String) -> some View {
        HStack(spacing: 4) {
            SecureField("", text: text)
                .textFieldStyle(.roundedBorder)
                .accessibilityLabel(title)
            Button {
                supplierStatus[supplierID] = Clipboard.writeCredential(text.wrappedValue) ? "已复制密钥。" : "无法写入剪贴板。"
            } label: {
                LucideIcon(name: "copy", size: 14)
                    .frame(width: 22, height: 22)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.borderless)
            .help("复制 \(title)")
            .disabled(!text.wrappedValue.hasNonWhitespace)
            Button {
                guard let pasted = Clipboard.credentialText() else {
                    supplierStatus[supplierID] = "剪贴板中没有可粘贴的文字。"
                    return
                }
                text.wrappedValue = pasted
                supplierStatus[supplierID] = ""
            } label: {
                LucideIcon(name: "clipboard-paste", size: 14)
                    .frame(width: 22, height: 22)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.borderless)
            .help("粘贴 \(title)")
        }
    }

    // MARK: - Section 4: 快捷键

    private var shortcutsSection: some View {
        SettingsCard {
            ForEach(Array(Command.allCases.enumerated()), id: \.element) { index, command in
                if index > 0 { cardDivider }
                settingsRow(command.title) {
                    HStack(spacing: 8) {
                        if shortcuts.failed.contains(command) {
                            Text("不可用")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        let isRecording = shortcuts.recording == command
                        Button {
                            shortcuts.beginRecording(command, in: NSApp.keyWindow)
                        } label: {
                            Text(isRecording ? (shortcuts.recordingPrompt ?? "请按键…") : shortcuts.binding(for: command).label)
                                .monospaced()
                                .frame(minWidth: 54)
                        }
                        .controlSize(.small)
                        .accessibilityHint("点击录制快捷键，按 Esc 取消，按退格键恢复默认")
                    }
                }
            }
            cardDivider
            HStack(spacing: 8) {
                if let hint = shortcuts.message ?? (shortcuts.recording == nil ? nil : "按 Esc 取消录制，按 ⌫ 恢复该项默认") {
                    Text(hint)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(2)
                }
                Spacer()
                Button {
                    shortcuts.restoreDefaults()
                } label: {
                    Text("恢复默认")
                        .frame(minWidth: 54)
                }
                .controlSize(.small)
            }
            .padding(.horizontal, 14)
            .padding(.vertical, 10)
        }
    }

    // MARK: - Section 5: 系统权限

    private var permissionsSection: some View {
        SettingsCard {
            ForEach(Array(AppPermission.privacyPermissions.enumerated()), id: \.element) { index, permission in
                if index > 0 { cardDivider }
                let granted = permissions.granted.contains(permission)
                permissionRow(permission, status: granted ? "已授权" : "未授权", canManage: granted)
            }
            cardDivider
            permissionRow(.loginItem, status: permissions.loginItem.label, canManage: permissions.loginItem.isRegistered)
        }
    }

    private func permissionRow(_ permission: AppPermission, status: String, canManage: Bool) -> some View {
        let action = canManage ? "管理" : "授权"
        return settingsRow(permission.title) {
            HStack(spacing: 8) {
                Text(status)
                    .font(.system(size: 12.5))
                    .foregroundStyle(.secondary)
                Button("\(action)…") {
                    if canManage { permission.openSettings() }
                    else { requestPermission(permission) }
                }
                .controlSize(.small)
                .accessibilityLabel("\(action)\(permission.title)")
            }
        }
        .help(permission.purpose)
    }

    // MARK: - Section 6: 运行模式

    private var modeSection: some View {
        SettingsCard {
            settingsRow("轻量模式") {
                Toggle("轻量模式", isOn: Binding(
                    get: { lightweightMode },
                    set: {
                        lightweightMode = $0
                        lightweightModeChanged($0)
                    }
                ))
                .toggleStyle(.checkbox)
                .labelsHidden()
            }
            .help("关闭翻译窗口时释放界面资源。")
        }
    }

    // MARK: - Section 7: 关于与更新

    private func sidebarUpdateTooltip(for status: UpdateStatus) -> String {
        let version = status.latestVersion.map { " v\($0)" } ?? ""
        switch status.phase {
        case .available: return "发现新版本\(version)，点击前往更新"
        case .downloading: return "正在下载更新\(version)"
        case .verifying: return "正在校验更新\(version)"
        case .readyToInstall: return "安装包已就绪\(version)，点击查看安装指引"
        default: return "点击查看更新状态"
        }
    }

    private func aboutSection(scrollProxy: ScrollViewProxy) -> some View {
        let status = updateState.status
        return SettingsCard {
            HStack(spacing: 12) {
                if let appIcon = LuqriApp.aboutAppIcon {
                    Image(nsImage: appIcon)
                        .resizable()
                        .scaledToFit()
                        .frame(width: 40, height: 40)
                        .shadow(color: .black.opacity(0.08), radius: 2, y: 1)
                }
                HStack(alignment: .firstTextBaseline, spacing: 6) {
                    Text("Luqri")
                        .font(.system(size: 16, weight: .semibold))
                    Text("v\(status.currentVersion)")
                        .font(.system(size: 12, weight: .regular))
                        .foregroundStyle(.secondary)
                }
                Spacer(minLength: 8)
                HStack(spacing: 8) {
                    updateInlineHint(for: status)
                    aboutActionButton(for: status)
                }
            }
            .padding(.horizontal, 14)
            .padding(.vertical, 12)

            SmoothCollapse(isExpanded: shouldShowUpdateDetail(for: status)) {
                VStack(spacing: 0) {
                    cardDivider
                    updateDetailBanner(for: status, scrollProxy: scrollProxy)
                        .padding(.horizontal, 14)
                        .padding(.vertical, 10)
                        .background(Color.primary.opacity(0.02))
                }
            }

            cardDivider
            settingsRow("自动检查更新") {
                Toggle("自动检查更新", isOn: Binding(
                    get: { autoCheckUpdates },
                    set: {
                        autoCheckUpdates = $0
                        UpdateChecker.setAutoCheckEnabled($0)
                        autoCheckUpdatesChanged($0)
                    }
                ))
                .toggleStyle(.checkbox)
                .labelsHidden()
            }
            .help("启动约 8 秒后及每隔 6 小时检查 GitHub Releases 清单，仅提示更新，不自动下载。")

            cardDivider
            HStack(spacing: 10) {
                aboutLinkButton("GitHub 仓库", url: URL(string: UpdateChecker.repositoryURL)!)
                aboutLinkButton("版本发布", url: status.resolvedReleaseURL)
                aboutLinkButton("问题反馈", url: URL(string: UpdateChecker.issuesURL)!)
                Spacer()
            }
            .padding(.horizontal, 14)
            .padding(.vertical, 10)
        }
    }

    private func shouldShowUpdateDetail(for status: UpdateStatus) -> Bool {
        switch status.phase {
        case .downloading, .verifying, .readyToInstall, .failed:
            return true
        case .updated:
            return AppPermission.privacyPermissions.contains { !permissions.granted.contains($0) }
        case .idle, .checking, .upToDate, .available:
            return false
        }
    }

    @ViewBuilder
    private func updateInlineHint(for status: UpdateStatus) -> some View {
        switch status.phase {
        case .checking:
            HStack(spacing: 6) {
                ProgressView()
                    .controlSize(.mini)
                Text("正在检查更新…")
                    .font(.system(size: 12.5))
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
            }
        case .upToDate:
            HStack(spacing: 5) {
                LucideIcon(name: "check", size: 12)
                    .foregroundStyle(.secondary)
                Text("已是最新版本")
                    .font(.system(size: 12.5))
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
            }
        case .available:
            let sizeText = status.target.map { "（\(UpdateChecker.formatByteCount($0.size))）" } ?? ""
            HStack(spacing: 5) {
                LucideIcon(name: "circle-arrow-up", size: 14)
                    .foregroundStyle(Color.accentColor)
                Text("发现 v\(status.latestVersion ?? "")\(sizeText)")
                    .font(.system(size: 12.5, weight: .medium))
                    .foregroundStyle(.primary)
                    .lineLimit(1)
            }
            .help("点击右侧按钮下载并校验安装包")
        case .downloading:
            let percentText = status.progress.map { " \(Int(($0 * 100).rounded()))%" } ?? ""
            Text("正在下载\(percentText)")
                .font(.system(size: 12.5).monospacedDigit())
                .foregroundStyle(.secondary)
                .lineLimit(1)
        case .verifying:
            HStack(spacing: 6) {
                ProgressView()
                    .controlSize(.mini)
                Text("正在校验…")
                    .font(.system(size: 12.5))
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
            }
        case .readyToInstall:
            HStack(spacing: 5) {
                LucideIcon(name: "check", size: 12)
                    .foregroundStyle(Color.accentColor)
                Text("已打开 v\(status.latestVersion ?? "")")
                    .font(.system(size: 12.5, weight: .medium))
                    .foregroundStyle(.primary)
                    .lineLimit(1)
            }
        case .updated:
            let fromNote = status.updatedFromVersion.map { "（原 v\($0)）" } ?? ""
            HStack(spacing: 5) {
                LucideIcon(name: "check", size: 12)
                    .foregroundStyle(Color.accentColor)
                Text("已更新至 v\(status.currentVersion)")
                    .font(.system(size: 12.5, weight: .medium))
                    .foregroundStyle(.primary)
                    .lineLimit(1)
            }
            .help("已成功更新至 v\(status.currentVersion)\(fromNote)")
        case .failed:
            Text(status.target != nil ? "更新失败" : "检查失败")
                .font(.system(size: 12.5))
                .foregroundStyle(.secondary)
                .lineLimit(1)
        case .idle:
            EmptyView()
        }
    }

    @ViewBuilder
    private func aboutActionButton(for status: UpdateStatus) -> some View {
        switch status.phase {
        case .checking:
            Button("检查更新") {}
                .controlSize(.small)
                .disabled(true)
        case .available:
            Button("下载更新") { startUpdateDownload() }
                .controlSize(.small)
                .buttonStyle(.borderedProminent)
        case .downloading:
            Button("取消") { cancelUpdateDownload() }
                .controlSize(.small)
        case .verifying:
            Button("取消") {}
                .controlSize(.small)
                .disabled(true)
        case .readyToInstall:
            Button("退出以替换") { quitApp() }
                .controlSize(.small)
                .buttonStyle(.borderedProminent)
        case .failed:
            Button("重试") {
                if status.target != nil { startUpdateDownload() }
                else { checkForUpdates() }
            }
            .controlSize(.small)
        case .idle, .upToDate, .updated:
            Button("检查更新") { checkForUpdates() }
                .controlSize(.small)
        }
    }

    @ViewBuilder
    private func updateDetailBanner(for status: UpdateStatus, scrollProxy: ScrollViewProxy) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            switch status.phase {
            case .downloading:
                let downloaded = UpdateChecker.formatByteCount(status.downloadedBytes)
                let total = UpdateChecker.formatByteCount(status.totalBytes)
                HStack(spacing: 8) {
                    Text("正在下载 Luqri v\(status.latestVersion ?? "")")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                    Spacer()
                    Text("\(downloaded) / \(total)")
                        .font(.system(size: 12).monospacedDigit())
                        .foregroundStyle(.secondary)
                }
                ProgressView(value: status.progress ?? 0)
                    .progressViewStyle(.linear)
            case .verifying:
                Text("正在校验安装包大小与 SHA-256…")
                    .font(.system(size: 12))
                    .foregroundStyle(.secondary)
                ProgressView(value: 1)
                    .progressViewStyle(.linear)
            case .readyToInstall:
                HStack(alignment: .center, spacing: 8) {
                    Text("请将打开镜像中的 Luqri.app 拖入「应用程序」替换旧版本，随后退出并重新打开 Luqri。因当前版本未使用固定开发者签名，替换后若系统权限失效，请在系统设置中移除旧条目并手动重新授权。")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                        .frame(maxWidth: .infinity, alignment: .leading)
                    Button("重新打开 DMG") { reopenUpdateInstaller() }
                        .buttonStyle(.link)
                        .font(.caption)
                }
            case .updated:
                HStack(alignment: .center, spacing: 8) {
                    Text("因未使用固定开发者签名，更新后需要手动重新授权辅助功能或屏幕录制权限。")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                    Spacer(minLength: 4)
                    Button("前往系统权限") {
                        scrollTo(.permissions, using: scrollProxy)
                    }
                    .buttonStyle(.link)
                    .font(.caption)
                }
            case .failed:
                HStack(spacing: 8) {
                    Text(status.error ?? "更新失败，请重试或前往发布页手动下载。")
                        .font(.system(size: 12))
                        .foregroundStyle(.secondary)
                    Spacer(minLength: 8)
                    if status.target != nil {
                        Button("重新检查") { checkForUpdates() }
                            .buttonStyle(.link)
                            .font(.caption)
                    }
                    Button("手动下载") {
                        NSWorkspace.shared.open(status.manualDownloadURL)
                    }
                    .buttonStyle(.link)
                    .font(.caption)
                }
            case .idle, .checking, .upToDate, .available:
                EmptyView()
            }
        }
    }

    private func aboutLinkButton(_ title: String, url: URL) -> some View {
        Button(title) {
            NSWorkspace.shared.open(url)
        }
        .controlSize(.small)
    }

    // MARK: - Supplier Actions & Draft Helpers

    private func addSupplier(_ kind: SupplierKind) {
        guard let added = model.addSupplier(kind) else { return }
        if kind == .openAICompatible || kind == .volcengine || kind == .aliyun {
            prepareDraft(for: added)
            expandedSupplierID = added.id
        }
    }

    private func toggleExpand(_ supplier: SupplierConfig) {
        if expandedSupplierID == supplier.id {
            expandedSupplierID = nil
        } else {
            prepareDraft(for: supplier)
            expandedSupplierID = supplier.id
        }
    }

    private func prepareDraft(for supplier: SupplierConfig) {
        supplierStatus[supplier.id] = ""
        if supplier.kind == .openAICompatible {
            if openAIDrafts[supplier.id] == nil {
                openAIDrafts[supplier.id] = makeOpenAIDraft(for: supplier)
            }
        } else if let account = supplier.cloudAccount {
            if cloudDrafts[account] == nil {
                cloudDrafts[account] = loadCloudDraft(account)
            }
        }
    }

    private func makeOpenAIDraft(for supplier: SupplierConfig) -> OpenAIDraft {
        OpenAIDraft(
            name: supplier.name,
            baseURL: supplier.baseURL,
            model: supplier.model,
            apiKey: (try? SupplierAPIKey.load(for: supplier.id)) ?? "",
            allowKeyless: supplier.allowKeyless,
            userAgent: supplier.userAgent
        )
    }

    private func loadCloudDraft(_ account: CloudAccount) -> CloudCredentials {
        (try? CloudCredentials.load(from: account.file)) ?? CloudCredentials(accessKey: "", secretKey: "")
    }

    private func saveOpenAISupplier(_ supplier: SupplierConfig) {
        let draft = openAIDrafts[supplier.id] ?? makeOpenAIDraft(for: supplier)
        var updated = supplier
        let trimmedName = draft.name.trimmingCharacters(in: .whitespacesAndNewlines)
        updated.name = trimmedName.isEmpty ? SupplierKind.openAICompatible.defaultName : trimmedName
        updated.baseURL = draft.baseURL.trimmingCharacters(in: .whitespacesAndNewlines)
        updated.model = draft.model.trimmingCharacters(in: .whitespacesAndNewlines)
        updated.allowKeyless = draft.allowKeyless
        updated.userAgent = draft.userAgent.trimmingCharacters(in: .whitespacesAndNewlines)
        do {
            try SupplierAPIKey.save(draft.apiKey, for: supplier.id)
            model.updateSupplier(updated, autoEnableIfNewlyConfigured: true)
            openAIDrafts[supplier.id] = makeOpenAIDraft(for: updated)
            supplierStatus[supplier.id] = "配置已保存。"
        } catch {
            supplierStatus[supplier.id] = error.localizedDescription
        }
    }

    private func removeOpenAIKey(for supplier: SupplierConfig) {
        do {
            try SupplierAPIKey.remove(for: supplier.id)
            if var draft = openAIDrafts[supplier.id] {
                draft.apiKey = ""
                openAIDrafts[supplier.id] = draft
            }
            syncCredentialState()
            supplierStatus[supplier.id] = "密钥已移除。"
        } catch {
            supplierStatus[supplier.id] = error.localizedDescription
        }
    }

    private func saveCloudCredentials(for supplier: SupplierConfig, account: CloudAccount) {
        let draft = cloudDrafts[account] ?? loadCloudDraft(account)
        let access = draft.accessKey.trimmingCharacters(in: .whitespacesAndNewlines)
        let secret = draft.secretKey.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !access.isEmpty, !secret.isEmpty else { return }
        let wasConfigured = model.isConfigured(supplier)
        do {
            try CloudCredentials(accessKey: access, secretKey: secret).save(to: account.file)
            cloudDrafts[account] = CloudCredentials(accessKey: access, secretKey: secret)
            model.resetCapabilities(for: account)
            supplierStatus[supplier.id] = "密钥已保存，正在检测功能与用量…"
            supplierStatusIsError[supplier.id] = false
            syncCredentialState(autoEnable: supplier.id)
            usage.invalidate(account)
            usageVersions[account, default: 0] += 1
            credentialsChanged(account)
            requestCapabilityCheck(account, userInitiated: true, autoEnableOnFirstConfig: !wasConfigured)
        } catch {
            supplierStatus[supplier.id] = error.localizedDescription
            supplierStatusIsError[supplier.id] = true
        }
    }

    private func removeCloudCredentials(for supplier: SupplierConfig, account: CloudAccount) {
        do {
            try CloudCredentials.remove(from: account.file)
            cancelCapabilityCheck(for: account)
            model.resetCapabilities(for: account)
            cloudDrafts[account] = CloudCredentials(accessKey: "", secretKey: "")
            supplierStatus[supplier.id] = "密钥已移除。"
            supplierStatusIsError[supplier.id] = false
            syncCredentialState()
            syncImageSettingsFallbacks()
            usage.invalidate(account)
            usageVersions[account, default: 0] += 1
            credentialsChanged(account)
        } catch {
            supplierStatus[supplier.id] = error.localizedDescription
            supplierStatusIsError[supplier.id] = true
        }
    }

    private func removeSupplier(_ supplier: SupplierConfig) {
        if expandedSupplierID == supplier.id {
            expandedSupplierID = nil
        }
        openAIDrafts.removeValue(forKey: supplier.id)
        supplierStatus.removeValue(forKey: supplier.id)
        supplierStatusIsError.removeValue(forKey: supplier.id)
        if let account = supplier.cloudAccount {
            cancelCapabilityCheck(for: account)
            cloudDrafts.removeValue(forKey: account)
        }
        let outcome = model.removeSupplier(id: supplier.id, currentOCR: ocrProvider)
        if let account = outcome.removedAccount {
            usage.invalidate(account)
            usageVersions[account, default: 0] += 1
            credentialsChanged(account)
        }
        if let fallbackOCR = outcome.fallbackOCR {
            ocrProvider = fallbackOCR
            ocrChanged(fallbackOCR)
        }
        syncImageSettingsFallbacks()
    }

    private func cancelCapabilityCheck(for account: CloudAccount) {
        capabilityVersions[account, default: 0] += 1
        capabilityTasks.removeValue(forKey: account)?.cancel()
        checkingAccounts.remove(account)
    }

    private func requestCapabilityCheck(
        _ account: CloudAccount, userInitiated: Bool, autoEnableOnFirstConfig: Bool
    ) {
        guard !checkingAccounts.contains(account),
              let supplier = model.supplier(for: account),
              model.hasCredential(for: supplier.id) else { return }

        checkingAccounts.insert(account)
        let version = capabilityVersions[account, default: 0] + 1
        capabilityVersions[account] = version
        let supplierID = supplier.id

        capabilityTasks[account] = Task { @MainActor in
            do {
                let caps = try await checkCapabilities(account)
                guard !Task.isCancelled, capabilityVersions[account] == version else { return }
                checkingAccounts.remove(account)
                capabilityTasks[account] = nil

                let fallbackOCR = model.applyCapabilities(
                    caps,
                    for: account,
                    autoEnableOnFirstConfig: autoEnableOnFirstConfig,
                    currentOCR: ocrProvider
                )
                usage.applyProbedUsage(for: account, capabilities: caps)
                if let fallbackOCR {
                    ocrProvider = fallbackOCR
                    ocrChanged(fallbackOCR)
                }
                syncImageSettingsFallbacks()

                if userInitiated {
                    var opened: [String] = []
                    if caps.textTranslate.service == .enabled { opened.append("文本翻译") }
                    if caps.ocr.service == .enabled { opened.append("OCR") }
                    if caps.imageTranslate.service == .enabled { opened.append("图片翻译") }
                    if opened.isEmpty {
                        supplierStatus[supplierID] = "未检测到已开通功能"
                        supplierStatusIsError[supplierID] = true
                    } else {
                        supplierStatus[supplierID] = "已开通：\(opened.joined(separator: "、"))"
                        supplierStatusIsError[supplierID] = false
                    }
                }
            } catch {
                guard !Task.isCancelled, capabilityVersions[account] == version else { return }
                checkingAccounts.remove(account)
                capabilityTasks[account] = nil
                if userInitiated {
                    supplierStatus[supplierID] = "功能检测失败：\(error.localizedDescription)"
                    supplierStatusIsError[supplierID] = true
                }
            }
        }
    }

    private func syncImageSettingsFallbacks() {
        var changed = false
        let availableNative = model.availableImageTranslateAccounts
        if let activeNative = imageSettings.preferences.activeNativeProvider(available: availableNative),
           imageSettings.nativeProvider != activeNative {
            imageSettings.nativeProvider = activeNative
            changed = true
        }
        let availableOCR = model.availableOCRProviders
        let activeStitchOCR = imageSettings.preferences.activeStitchOCRProvider(available: availableOCR, fallback: ocrProvider)
        if imageSettings.stitchOCRProvider != activeStitchOCR {
            imageSettings.stitchOCRProvider = activeStitchOCR
            changed = true
        }
        if changed {
            persistImageSettings()
        }
    }

    private func syncCredentialState(autoEnable supplierID: String? = nil) {
        if let fallbackOCR = model.refreshCredentials(
            autoEnableIfNewlyConfigured: supplierID,
            currentOCR: ocrProvider
        ) {
            ocrProvider = fallbackOCR
            ocrChanged(fallbackOCR)
        }
    }

    // MARK: - Shared Row & Usage Helpers

    private var cardDivider: some View {
        Divider().padding(.horizontal, 14)
    }

    private func settingsRow<Value: View>(_ title: String, @ViewBuilder content: () -> Value) -> some View {
        settingsRow(content: content) {
            Text(title)
                .font(.system(size: 13))
        }
    }

    private func settingsRow<Label: View, Value: View>(
        @ViewBuilder content: () -> Value,
        @ViewBuilder label: () -> Label
    ) -> some View {
        HStack(spacing: 12) {
            label()
            Spacer(minLength: 8)
            content()
        }
        .padding(.horizontal, 14)
        .frame(minHeight: 40)
    }

    private func usageRing(_ meter: CloudMeter) -> some View {
        CloudUsageRing(meter: meter, usage: usage, readUsage: readUsage)
            .id(UsageIdentity(meter: meter, version: usageVersions[meter.account, default: 0]))
    }

    private struct UsageIdentity: Hashable {
        let meter: CloudMeter
        let version: Int
    }
}

// MARK: - Supporting Settings UI Components

private struct PopUpOption<Value: Hashable>: Equatable {
    let value: Value
    let title: String
}

private struct UniformPopUpPicker<Value: Hashable>: NSViewRepresentable {
    let accessibilityLabel: String
    let options: [PopUpOption<Value>]
    let selection: Value
    let width: CGFloat
    let onSelect: (Value) -> Void

    func makeCoordinator() -> Coordinator { Coordinator(onSelect: onSelect) }

    func makeNSView(context: Context) -> FixedWidthPopUpButton {
        let button = FixedWidthPopUpButton(frame: .zero, pullsDown: false)
        button.controlSize = .regular
        button.font = .systemFont(ofSize: 13)
        button.lineBreakMode = .byTruncatingTail
        button.setContentHuggingPriority(.required, for: .horizontal)
        button.setContentCompressionResistancePriority(.required, for: .horizontal)
        button.target = context.coordinator
        button.action = #selector(Coordinator.selectionChanged(_:))
        return button
    }

    func updateNSView(_ button: FixedWidthPopUpButton, context: Context) {
        context.coordinator.onSelect = onSelect
        button.setAccessibilityLabel(accessibilityLabel)
        button.fixedWidth = width

        if context.coordinator.options != options {
            context.coordinator.options = options
            button.removeAllItems()
            button.addItems(withTitles: options.map(\.title))
        }
        if let index = options.firstIndex(where: { $0.value == selection }),
           button.indexOfSelectedItem != index {
            button.selectItem(at: index)
        }
    }

    @MainActor
    final class Coordinator: NSObject {
        var options: [PopUpOption<Value>] = []
        var onSelect: (Value) -> Void

        init(onSelect: @escaping (Value) -> Void) {
            self.onSelect = onSelect
        }

        @objc func selectionChanged(_ sender: NSPopUpButton) {
            let idx = sender.indexOfSelectedItem
            guard idx >= 0, idx < options.count else { return }
            onSelect(options[idx].value)
        }
    }
}

private final class FixedWidthPopUpButton: NSPopUpButton {
    var fixedWidth: CGFloat = 120 {
        didSet {
            if abs(oldValue - fixedWidth) >= 0.5 {
                invalidateIntrinsicContentSize()
            }
        }
    }

    override var intrinsicContentSize: NSSize {
        var size = super.intrinsicContentSize
        size.width = fixedWidth
        return size
    }
}

private enum FloatingTooltipPlacement {
    case above
    case leading
    case trailing
}

@MainActor
private final class FloatingTooltipPresenter {
    static let shared = FloatingTooltipPresenter()

    private var panel: NSPanel?
    private weak var parentWindow: NSWindow?
    private var activeOwner: ObjectIdentifier?
    private var windowObservers: [NSObjectProtocol] = []
    private var scrollMonitor: Any?

    func show(
        owner: ObjectIdentifier,
        anchorView: NSView,
        text: String,
        placement: FloatingTooltipPlacement,
        maxWidth: CGFloat
    ) {
        guard !text.isEmpty, let parent = anchorView.window else {
            hide(owner: owner)
            return
        }
        let anchorInWindow = anchorView.convert(anchorView.bounds, to: nil)
        let anchorScreen = parent.convertToScreen(anchorInWindow)
        guard anchorScreen.width > 0, anchorScreen.height > 0 else {
            hide(owner: owner)
            return
        }

        let panel = ensurePanel()
        panel.appearance = parent.effectiveAppearance

        let content = makeContentView(text: text, maxWidth: maxWidth, appearance: parent.effectiveAppearance)
        let tipSize = content.frame.size
        panel.contentView = content

        let parentFrame = parent.frame
        let gap: CGFloat = 6
        let edgeMargin: CGFloat = 6

        var origin: CGPoint
        switch placement {
        case .above:
            let minX = parentFrame.minX + edgeMargin
            let maxX = max(minX, parentFrame.maxX - tipSize.width - edgeMargin)
            let x = min(max(anchorScreen.midX - tipSize.width * 0.5, minX), maxX)
            var y = anchorScreen.maxY + gap
            if y + tipSize.height > parentFrame.maxY - edgeMargin {
                let flippedY = anchorScreen.minY - tipSize.height - gap
                y = max(parentFrame.minY + edgeMargin, flippedY)
            }
            origin = CGPoint(x: x.rounded(), y: y.rounded())
        case .leading:
            let minX = parentFrame.minX + SettingsView.sidebarWidth + edgeMargin
            let x = max(minX, anchorScreen.minX - tipSize.width - gap)
            let minY = parentFrame.minY + edgeMargin
            let maxY = max(minY, parentFrame.maxY - tipSize.height - edgeMargin)
            let y = min(max(anchorScreen.midY - tipSize.height * 0.5, minY), maxY)
            origin = CGPoint(x: x.rounded(), y: y.rounded())
        case .trailing:
            let maxX = max(parentFrame.minX + edgeMargin, parentFrame.maxX - tipSize.width - edgeMargin)
            let x = min(maxX, anchorScreen.maxX + gap)
            let minY = parentFrame.minY + edgeMargin
            let maxY = max(minY, parentFrame.maxY - tipSize.height - edgeMargin)
            let y = min(max(anchorScreen.midY - tipSize.height * 0.5, minY), maxY)
            origin = CGPoint(x: x.rounded(), y: y.rounded())
        }

        if parentWindow !== parent {
            detachFromParent()
            parentWindow = parent
            attachWindowObservers(to: parent)
            parent.addChildWindow(panel, ordered: .above)
        } else if panel.parent !== parent {
            parent.addChildWindow(panel, ordered: .above)
        }

        activeOwner = owner
        panel.setFrame(CGRect(origin: origin, size: tipSize), display: true)
        panel.orderFront(nil)
        installScrollMonitor()
    }

    func hide(owner: ObjectIdentifier) {
        guard activeOwner == owner else { return }
        hideNow()
    }

    func hideNow() {
        activeOwner = nil
        removeScrollMonitor()
        detachFromParent()
        panel?.orderOut(nil)
        panel?.contentView = nil
    }

    func tearDown() {
        hideNow()
        panel?.close()
        panel = nil
    }

    private func ensurePanel() -> NSPanel {
        if let panel { return panel }
        let p = NSPanel(
            contentRect: .zero,
            styleMask: [.borderless, .nonactivatingPanel],
            backing: .buffered,
            defer: false
        )
        p.backgroundColor = .clear
        p.isOpaque = false
        p.hasShadow = true
        p.ignoresMouseEvents = true
        p.isReleasedWhenClosed = false
        p.isRestorable = false
        p.hidesOnDeactivate = false
        p.animationBehavior = .none
        p.collectionBehavior = [.moveToActiveSpace, .fullScreenAuxiliary, .ignoresCycle]
        panel = p
        return p
    }

    private func makeContentView(text: String, maxWidth: CGFloat, appearance: NSAppearance) -> NSView {
        let font = NSFont.systemFont(ofSize: 12)
        let label = NSTextField(wrappingLabelWithString: text)
        label.font = font
        label.textColor = .labelColor
        label.alignment = .left
        label.lineBreakMode = .byWordWrapping
        label.maximumNumberOfLines = 8
        label.preferredMaxLayoutWidth = maxWidth

        let fit = label.sizeThatFits(NSSize(width: maxWidth, height: 600))
        let textW = min(maxWidth, max(16, ceil(fit.width)))
        let textH = max(14, ceil(fit.height))
        let padX: CGFloat = 7
        let padY: CGFloat = 5
        let boxW = textW + padX * 2
        let boxH = max(24, textH + padY * 2)

        let container = NSView(frame: CGRect(x: 0, y: 0, width: boxW, height: boxH))
        container.wantsLayer = true
        container.layer?.cornerRadius = 5
        container.layer?.borderWidth = 1
        appearance.performAsCurrentDrawingAppearance {
            container.layer?.backgroundColor = NSColor.controlBackgroundColor.cgColor
            container.layer?.borderColor = NSColor.labelColor.withAlphaComponent(0.14).cgColor
        }

        label.frame = CGRect(x: padX, y: ((boxH - textH) * 0.5).rounded(), width: textW, height: textH)
        container.addSubview(label)
        return container
    }

    private func attachWindowObservers(to window: NSWindow) {
        let nc = NotificationCenter.default
        let names: [Notification.Name] = [
            NSWindow.didResignKeyNotification,
            NSWindow.willCloseNotification,
            NSWindow.didMoveNotification,
            NSWindow.didResizeNotification
        ]
        windowObservers = names.map { name in
            nc.addObserver(forName: name, object: window, queue: .main) { [weak self] _ in
                Task { @MainActor in self?.hideNow() }
            }
        }
    }

    private func detachFromParent() {
        for observer in windowObservers {
            NotificationCenter.default.removeObserver(observer)
        }
        windowObservers.removeAll()
        if let panel, let parent = panel.parent {
            parent.removeChildWindow(panel)
        }
        parentWindow = nil
    }

    private func installScrollMonitor() {
        guard scrollMonitor == nil else { return }
        scrollMonitor = NSEvent.addLocalMonitorForEvents(matching: .scrollWheel) { [weak self] event in
            Task { @MainActor in self?.hideNow() }
            return event
        }
    }

    private func removeScrollMonitor() {
        if let scrollMonitor {
            NSEvent.removeMonitor(scrollMonitor)
            self.scrollMonitor = nil
        }
    }
}

private struct FloatingTooltipAnchor: NSViewRepresentable {
    let active: Bool
    let text: String
    let placement: FloatingTooltipPlacement
    let maxWidth: CGFloat

    final class AnchorView: NSView {
        var isActive = false
        var tooltipText = ""
        var placement: FloatingTooltipPlacement = .above
        var maxWidth: CGFloat = 280

        override func hitTest(_ point: NSPoint) -> NSView? { nil }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            if window == nil {
                FloatingTooltipPresenter.shared.hide(owner: ObjectIdentifier(self))
            } else {
                syncTooltip()
            }
        }

        override func layout() {
            super.layout()
            if isActive {
                syncTooltip()
            }
        }

        func syncTooltip() {
            let owner = ObjectIdentifier(self)
            if isActive, !tooltipText.isEmpty {
                FloatingTooltipPresenter.shared.show(
                    owner: owner,
                    anchorView: self,
                    text: tooltipText,
                    placement: placement,
                    maxWidth: maxWidth
                )
            } else {
                FloatingTooltipPresenter.shared.hide(owner: owner)
            }
        }
    }

    func makeNSView(context: Context) -> AnchorView {
        AnchorView(frame: .zero)
    }

    func updateNSView(_ view: AnchorView, context: Context) {
        view.isActive = active
        view.tooltipText = text
        view.placement = placement
        view.maxWidth = maxWidth
        view.syncTooltip()
    }

    static func dismantleNSView(_ view: AnchorView, coordinator: ()) {
        FloatingTooltipPresenter.shared.hide(owner: ObjectIdentifier(view))
    }
}

private extension View {
    func floatingTooltip(
        active: Bool,
        text: String,
        placement: FloatingTooltipPlacement = .above,
        maxWidth: CGFloat = 280
    ) -> some View {
        background {
            FloatingTooltipAnchor(
                active: active,
                text: text,
                placement: placement,
                maxWidth: maxWidth
            )
        }
    }
}

private struct AddSupplierMenuItem: Equatable {
    let kind: SupplierKind
    let title: String
    let enabled: Bool
}

private struct AddSupplierMenuButton: View {
    let items: [AddSupplierMenuItem]
    let onSelect: (SupplierKind) -> Void
    @State private var hovered = false
    @State private var anchorBox = AnchorBox()

    var body: some View {
        Button {
            anchorBox.view?.popUp(items: items, onSelect: onSelect)
        } label: {
            HStack(alignment: .center, spacing: 5) {
                LucideIcon(name: "plus", size: 12)
                Text("添加供应商")
                    .font(.system(size: 12.5, weight: .medium))
            }
            .foregroundStyle(.primary)
            .padding(.horizontal, 10)
            .padding(.vertical, 5)
            .background(
                RoundedRectangle(cornerRadius: 6, style: .continuous)
                    .fill(Color.primary.opacity(hovered ? 0.13 : 0.08))
            )
            .contentShape(RoundedRectangle(cornerRadius: 6, style: .continuous))
        }
        .buttonStyle(.plain)
        .onHover { hovered = $0 }
        .background {
            MenuAnchorRepresentable(box: anchorBox)
        }
        .accessibilityLabel("添加供应商")
    }

    @MainActor
    private final class AnchorBox {
        weak var view: MenuAnchorNSView?
    }

    private struct MenuAnchorRepresentable: NSViewRepresentable {
        let box: AnchorBox

        func makeNSView(context: Context) -> MenuAnchorNSView {
            let view = MenuAnchorNSView(frame: .zero)
            box.view = view
            return view
        }

        func updateNSView(_ view: MenuAnchorNSView, context: Context) {
            box.view = view
        }
    }

    @MainActor
    private final class MenuAnchorNSView: NSView {
        private var currentItems: [AddSupplierMenuItem] = []
        private var currentOnSelect: ((SupplierKind) -> Void)?

        override func hitTest(_ point: NSPoint) -> NSView? { nil }

        func popUp(items: [AddSupplierMenuItem], onSelect: @escaping (SupplierKind) -> Void) {
            currentItems = items
            currentOnSelect = onSelect
            let menu = NSMenu()
            menu.autoenablesItems = false
            for (index, item) in items.enumerated() {
                let entry = NSMenuItem(title: item.title, action: #selector(selectItem(_:)), keyEquivalent: "")
                entry.target = self
                entry.tag = index
                entry.isEnabled = item.enabled
                menu.addItem(entry)
            }
            menu.popUp(positioning: nil, at: NSPoint(x: 0, y: -4), in: self)
        }

        @objc private func selectItem(_ sender: NSMenuItem) {
            let index = sender.tag
            guard index >= 0, index < currentItems.count else { return }
            currentOnSelect?(currentItems[index].kind)
        }
    }
}

private struct SettingsCard<Content: View>: View {
    @ViewBuilder let content: () -> Content

    var body: some View {
        VStack(spacing: 0) {
            content()
        }
        .background(
            RoundedRectangle(cornerRadius: 9)
                .fill(Color(nsColor: .controlBackgroundColor))
        )
        .overlay {
            RoundedRectangle(cornerRadius: 9)
                .strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
                .allowsHitTesting(false)
        }
    }
}

private struct SidebarVisualEffect: NSViewRepresentable {
    func makeNSView(context: Context) -> NSVisualEffectView {
        let view = NSVisualEffectView()
        view.material = .sidebar
        view.blendingMode = .behindWindow
        view.state = .followsWindowActiveState
        return view
    }

    func updateNSView(_ view: NSVisualEffectView, context: Context) {}
}

private struct SidebarNavPill: View {
    let section: SettingsSection
    let selected: Bool
    let action: () -> Void
    @State private var hovered = false

    var body: some View {
        Button(action: action) {
            HStack(spacing: 9) {
                LucideIcon(name: section.icon, size: 15)
                    .foregroundStyle(selected ? Color.primary : Color.secondary)
                Text(section.title)
                    .font(.system(size: 13, weight: selected ? .medium : .regular))
                    .foregroundStyle(selected ? Color.primary : Color.primary.opacity(0.85))
                Spacer()
            }
            .padding(.horizontal, 10)
            .frame(height: 34)
            .background(
                RoundedRectangle(cornerRadius: 7)
                    .fill(selected ? Color.primary.opacity(0.1) : (hovered ? Color.primary.opacity(0.05) : .clear))
            )
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .onHover { hovered = $0 }
        .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

private struct SidebarUpgradeButton: View {
    let tooltip: String
    let action: () -> Void
    @State private var hovered = false

    var body: some View {
        Button(action: action) {
            LucideIcon(name: "circle-arrow-up", size: 16)
                .foregroundStyle(Color.accentColor)
                .frame(width: 30, height: 30)
                .background(
                    RoundedRectangle(cornerRadius: 6)
                        .fill(Color.accentColor.opacity(hovered ? 0.22 : 0.14))
                )
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .onHover { hovered = $0 }
        .floatingTooltip(active: hovered, text: tooltip, placement: .trailing, maxWidth: 240)
        .accessibilityLabel(tooltip)
    }
}

private struct CapabilityBadge: View {
    let icon: String
    let tooltip: String
    @State private var hovered = false

    var body: some View {
        LucideIcon(name: icon, size: 12)
            .foregroundStyle(.secondary)
            .frame(width: 20, height: 18)
            .background(
                RoundedRectangle(cornerRadius: 4)
                    .fill(Color.primary.opacity(hovered ? 0.12 : 0.07))
            )
            .onHover { hovered = $0 }
            .floatingTooltip(active: hovered, text: tooltip, placement: .above, maxWidth: 280)
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(tooltip)
    }
}

private struct CapabilityStatusPill: View {
    let icon: String
    let isOpen: Bool
    let tooltip: String
    @State private var hovered = false

    var body: some View {
        LucideIcon(name: icon, size: 12)
            .foregroundStyle(isOpen ? Color.accentColor : Color.secondary.opacity(0.78))
            .frame(width: 28, height: 22)
            .background(
                RoundedRectangle(cornerRadius: 5)
                    .fill(
                        isOpen
                            ? Color.accentColor.opacity(hovered ? 0.22 : 0.14)
                            : Color.primary.opacity(hovered ? 0.12 : 0.07)
                    )
            )
            .onHover { hovered = $0 }
            .floatingTooltip(active: hovered, text: tooltip, placement: .above, maxWidth: 280)
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(tooltip)
    }
}

// MARK: - Cloud Usage Ring

@MainActor
@Observable
private final class SettingsUsage {
    typealias Read = (CloudMeter, Bool) async throws -> (used: Decimal, note: String?)

    struct Entry {
        var cached: CloudUsageSnapshot?
        var live: Decimal?
        var note: String?
        var querying = false
    }

    private(set) var entries: [CloudMeter: Entry] = [:]
    private var attempted: Set<CloudMeter> = []
    @ObservationIgnored private var tasks: [CloudMeter: Task<Void, Never>] = [:]

    deinit {
        for task in tasks.values { task.cancel() }
    }

    func show(_ meter: CloudMeter, read: @escaping Read) {
        guard entries[meter] == nil else { return }
        if let credentials = try? meter.account.load() {
            let cached = try? meter.cachedUsage(credentials)
            entries[meter] = Entry(cached: cached)
            if cached?.needsRefresh(at: .now) != false {
                start(meter, force: false, read: read)
            }
        } else {
            entries[meter] = Entry(note: "请在供应商中填写\(meter.account.title)访问密钥。")
        }
    }

    func request(_ meter: CloudMeter, read: @escaping Read) {
        guard !attempted.contains(meter) else { return }
        do {
            let credentials = try meter.account.load()
            if entries[meter] == nil {
                entries[meter] = Entry(cached: try? meter.cachedUsage(credentials))
            }
        } catch {
            entries[meter, default: Entry()].note = error.localizedDescription
            return
        }
        start(meter, force: true, read: read)
    }

    private func start(_ meter: CloudMeter, force: Bool, read: @escaping Read) {
        guard attempted.insert(meter).inserted else { return }
        entries[meter, default: Entry()].querying = true
        entries[meter]?.note = nil
        tasks[meter] = Task { [weak self] in
            do {
                let result = try await read(meter, force)
                try Task.checkCancellation()
                if result.note == nil {
                    self?.entries[meter]?.live = result.used
                } else {
                    self?.entries[meter]?.cached = CloudUsageSnapshot(used: result.used, checkedAt: nil)
                }
                self?.entries[meter]?.note = result.note
            } catch {
                guard !Task.isCancelled else { return }
                self?.entries[meter]?.note = error.localizedDescription
            }
            self?.entries[meter]?.querying = false
            self?.tasks[meter] = nil
        }
    }

    func applyProbedUsage(for account: CloudAccount, capabilities: ProviderCapabilities) {
        let pairs: [(CloudMeter, CapabilityCheckItem)] = account == .volcengine
            ? [
                (.volcengineTranslation, capabilities.textTranslate),
                (.volcengineOCR, capabilities.ocr),
                (.volcengineImageTranslation, capabilities.imageTranslate)
            ]
            : [
                (.aliyunTranslation, capabilities.textTranslate),
                (.aliyunOCR, capabilities.ocr),
                (.aliyunImageTranslation, capabilities.imageTranslate)
            ]

        for (meter, item) in pairs {
            if item.usage == .enabled, let used = item.used {
                tasks.removeValue(forKey: meter)?.cancel()
                attempted.insert(meter)
                entries[meter] = Entry(
                    cached: CloudUsageSnapshot(used: used, checkedAt: item.checkedAt),
                    live: item.note == nil ? used : nil,
                    note: item.note,
                    querying: false
                )
            } else if item.usage == .disabled, !item.detail.isEmpty {
                tasks.removeValue(forKey: meter)?.cancel()
                attempted.insert(meter)
                var entry = entries[meter] ?? Entry()
                entry.note = item.detail
                entry.querying = false
                entries[meter] = entry
            }
        }
    }

    func cancelAll() {
        for task in tasks.values { task.cancel() }
        tasks.removeAll()
        for meter in entries.keys {
            entries[meter]?.querying = false
        }
    }

    func invalidate(_ account: CloudAccount) {
        for meter in entries.keys.filter({ $0.account == account }) {
            tasks.removeValue(forKey: meter)?.cancel()
            entries[meter] = nil
            attempted.remove(meter)
        }
    }
}

private struct CloudUsageRing: View {
    private static let hoverWidth: CGFloat = 22

    let meter: CloudMeter
    let usage: SettingsUsage
    let readUsage: SettingsUsage.Read
    @State private var hovered = false

    var body: some View {
        let entry = usage.entries[meter]
        let used = entry?.live ?? (hovered ? nil : entry?.cached?.used)
        let status = entry?.querying == true ? "正在查询用量…" : entry?.note
        let detail = [used.map(meter.detail), status].compactMap { $0 }.joined(separator: "\n")
        Button {
            usage.request(meter, read: readUsage)
        } label: {
            ZStack {
                Circle().strokeBorder(Color.primary.opacity(0.16), lineWidth: 3.5)
                if let used {
                    let fraction = NSDecimalNumber(decimal: used / meter.limit).doubleValue
                    Circle()
                        .inset(by: 1.75)
                        .trim(from: 0, to: min(1, max(0, fraction)))
                        .stroke(Color.accentColor, lineWidth: 2.5)
                        .rotationEffect(.degrees(-90))
                }
            }
            .frame(width: 16, height: 16)
            .frame(width: Self.hoverWidth, height: 22)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .onHover { hovering in
            hovered = hovering
            if hovering { usage.request(meter, read: readUsage) }
        }
        .floatingTooltip(
            active: hovered,
            text: detail.isEmpty ? "悬停或按下以查询用量。" : detail,
            placement: .leading,
            maxWidth: 260
        )
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(meter.title)
        .accessibilityValue(detail)
        .onAppear { usage.show(meter, read: readUsage) }
    }
}
