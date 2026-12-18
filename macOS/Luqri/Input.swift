import AppKit
import Carbon
import Observation
import ApplicationServices

enum Command: UInt32, CaseIterable, Codable, Sendable {
    case translate = 1
    case recognize
    case screenshotTranslate
    case imageTranslate

    var title: String {
        switch self {
        case .translate: "划词翻译"
        case .recognize: "OCR 识别"
        case .screenshotTranslate: "OCR 翻译"
        case .imageTranslate: "图片翻译"
        }
    }

    var defaultShortcut: Shortcut {
        let (code, symbol): (Int, String) = switch self {
        case .translate: (kVK_ANSI_D, "d")
        case .recognize: (kVK_ANSI_W, "w")
        case .screenshotTranslate: (kVK_ANSI_E, "e")
        case .imageTranslate: (kVK_ANSI_S, "s")
        }
        return Shortcut(keyCode: UInt32(code), modifiers: UInt32(optionKey), key: symbol)
    }
}

enum MouseTrigger: Int, Codable, Equatable, Sendable {
    case none = 0
    case middle = 1
    case xButton1 = 2
    case xButton2 = 3

    init?(mouseButtonNumber: Int) {
        switch mouseButtonNumber {
        case 2: self = .middle
        case 3: self = .xButton1
        case 4: self = .xButton2
        default: return nil
        }
    }

    var label: String {
        switch self {
        case .none: ""
        case .middle: "鼠标中键"
        case .xButton1: "鼠标侧键1"
        case .xButton2: "鼠标侧键2"
        }
    }
}

struct ShortcutTrigger: Sendable {
    let command: Command
    let preCopyPasteboardChangeCount: Int?

    init(command: Command, preCopyPasteboardChangeCount: Int? = nil) {
        self.command = command
        self.preCopyPasteboardChangeCount = preCopyPasteboardChangeCount
    }
}

struct ShortcutSnapshot: Codable, Sendable {
    let bindings: [Command: Shortcut]
    let failed: Set<Command>
    let message: String?
}

enum ShortcutEdit: Codable, Sendable {
    case suspend, resume, restore
    case restoreSingle(Command)
    case assign(Command, Shortcut)
}

struct Shortcut: Codable, Equatable, Sendable {
    let keyCode: UInt32
    let modifiers: UInt32
    let key: String
    let doubleTap: Bool
    let modifierOnly: Bool
    let mouseButton: MouseTrigger

    private enum CodingKeys: String, CodingKey {
        case keyCode, modifiers, key, doubleTap, modifierOnly, mouseButton
    }

    init(
        keyCode: UInt32 = 0,
        modifiers: UInt32 = 0,
        key: String = "",
        doubleTap: Bool = false,
        modifierOnly: Bool = false,
        mouseButton: MouseTrigger = .none
    ) {
        self.keyCode = keyCode
        self.modifiers = modifiers
        self.key = key
        self.doubleTap = doubleTap
        self.modifierOnly = modifierOnly
        self.mouseButton = mouseButton
    }

    init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        keyCode = try container.decode(UInt32.self, forKey: .keyCode)
        modifiers = try container.decode(UInt32.self, forKey: .modifiers)
        key = try container.decode(String.self, forKey: .key)
        doubleTap = try container.decodeIfPresent(Bool.self, forKey: .doubleTap) ?? false
        modifierOnly = try container.decodeIfPresent(Bool.self, forKey: .modifierOnly) ?? false
        mouseButton = try container.decodeIfPresent(MouseTrigger.self, forKey: .mouseButton) ?? .none
    }

    init?(event: NSEvent, doubleTap: Bool = false) {
        let flags = event.modifierFlags
        let modifiers = Self.carbonModifiers(from: flags)
        if event.keyCode == UInt16(kVK_CapsLock) {
            guard doubleTap, modifiers == 0 else { return nil }
            self.init(keyCode: UInt32(kVK_CapsLock), modifiers: 0, key: "capslock", doubleTap: true)
            return
        }
        guard event.keyCode != UInt16(kVK_Escape) else { return nil }
        let unshifted = flags.contains(.shift) ? event.characters(byApplyingModifiers: []) : nil
        let characters = Self.isSettingsEvent(event) ? "," : (unshifted ?? event.charactersIgnoringModifiers)
        let key: String
        if let fKey = Self.functionKeyString(for: UInt32(event.keyCode)) {
            key = fKey
        } else if let chars = characters?.lowercased(), chars.count == 1 {
            key = chars
        } else {
            return nil
        }
        self.init(keyCode: UInt32(event.keyCode), modifiers: modifiers, key: key, doubleTap: doubleTap)
        guard isValid else { return nil }
    }

    static func mouse(_ button: MouseTrigger, modifiers: UInt32) -> Shortcut? {
        let candidate = Shortcut(keyCode: 0, modifiers: modifiers, key: "", doubleTap: false, modifierOnly: false, mouseButton: button)
        return candidate.isValid ? candidate : nil
    }

    static func modifierChord(_ modifiers: UInt32, doubleTap: Bool) -> Shortcut? {
        let candidate = Shortcut(keyCode: 0, modifiers: modifiers, key: "", doubleTap: doubleTap, modifierOnly: true, mouseButton: .none)
        return candidate.isValid ? candidate : nil
    }

    static func carbonModifiers(from flags: NSEvent.ModifierFlags) -> UInt32 {
        var modifiers = UInt32(0)
        if flags.contains(.control) { modifiers |= UInt32(controlKey) }
        if flags.contains(.option) { modifiers |= UInt32(optionKey) }
        if flags.contains(.shift) { modifiers |= UInt32(shiftKey) }
        if flags.contains(.command) { modifiers |= UInt32(cmdKey) }
        return modifiers
    }

    static func carbonModifiers(from flags: CGEventFlags) -> UInt32 {
        var modifiers = UInt32(0)
        if flags.contains(.maskControl) { modifiers |= UInt32(controlKey) }
        if flags.contains(.maskAlternate) { modifiers |= UInt32(optionKey) }
        if flags.contains(.maskShift) { modifiers |= UInt32(shiftKey) }
        if flags.contains(.maskCommand) { modifiers |= UInt32(cmdKey) }
        return modifiers
    }

    static func modifierSymbols(for modifiers: UInt32) -> String {
        var prefix = ""
        if modifiers & UInt32(controlKey) != 0 { prefix += "⌃" }
        if modifiers & UInt32(optionKey) != 0 { prefix += "⌥" }
        if modifiers & UInt32(shiftKey) != 0 { prefix += "⇧" }
        if modifiers & UInt32(cmdKey) != 0 { prefix += "⌘" }
        return prefix
    }

    static func modifierCount(_ modifiers: UInt32) -> Int {
        var count = 0
        if modifiers & UInt32(controlKey) != 0 { count += 1 }
        if modifiers & UInt32(optionKey) != 0 { count += 1 }
        if modifiers & UInt32(shiftKey) != 0 { count += 1 }
        if modifiers & UInt32(cmdKey) != 0 { count += 1 }
        return count
    }

    private static let standaloneKeyCodes: Set<UInt32> = [
        UInt32(kVK_F1), UInt32(kVK_F2), UInt32(kVK_F3), UInt32(kVK_F4), UInt32(kVK_F5),
        UInt32(kVK_F6), UInt32(kVK_F7), UInt32(kVK_F8), UInt32(kVK_F9), UInt32(kVK_F10),
        UInt32(kVK_F11), UInt32(kVK_F12), UInt32(kVK_F13), UInt32(kVK_F14), UInt32(kVK_F15),
        UInt32(kVK_F16), UInt32(kVK_F17), UInt32(kVK_F18), UInt32(kVK_F19), UInt32(kVK_F20),
        UInt32(kVK_Help)
    ]

    private static let functionKeyScalars: [UInt32: UInt32] = [
        UInt32(kVK_F1): 0xF704, UInt32(kVK_F2): 0xF705, UInt32(kVK_F3): 0xF706, UInt32(kVK_F4): 0xF707,
        UInt32(kVK_F5): 0xF708, UInt32(kVK_F6): 0xF709, UInt32(kVK_F7): 0xF70A, UInt32(kVK_F8): 0xF70B,
        UInt32(kVK_F9): 0xF70C, UInt32(kVK_F10): 0xF70D, UInt32(kVK_F11): 0xF70E, UInt32(kVK_F12): 0xF70F,
        UInt32(kVK_F13): 0xF710, UInt32(kVK_F14): 0xF711, UInt32(kVK_F15): 0xF712, UInt32(kVK_F16): 0xF713,
        UInt32(kVK_F17): 0xF714, UInt32(kVK_F18): 0xF715, UInt32(kVK_F19): 0xF716, UInt32(kVK_F20): 0xF717
    ]

    private static let reservedCommandKeys: Set<String> = [
        ",", "a", "c", "h", "m", "q", "v", "w", "x", "z", "\r"
    ]

    private static func functionKeyString(for keyCode: UInt32) -> String? {
        guard let scalarValue = functionKeyScalars[keyCode], let scalar = UnicodeScalar(scalarValue) else { return nil }
        return String(scalar)
    }

    var isCapsLock: Bool {
        !modifierOnly && mouseButton == .none && keyCode == UInt32(kVK_CapsLock)
    }

    var isStandaloneKey: Bool {
        !modifierOnly && mouseButton == .none && Self.standaloneKeyCodes.contains(keyCode)
    }

    var isValid: Bool {
        if mouseButton != .none {
            guard !doubleTap && !modifierOnly else { return false }
            if mouseButton == .middle { return modifiers != 0 }
            return true
        }
        if modifierOnly {
            guard modifiers != 0 else { return false }
            return doubleTap || Self.modifierCount(modifiers) >= 2
        }
        if isCapsLock {
            return doubleTap && modifiers == 0
        }
        guard keyCode != UInt32(kVK_Escape), !key.isEmpty else { return false }
        if isStandaloneKey { return true }
        return (modifiers & UInt32(controlKey | optionKey | cmdKey)) != 0
    }

    var isStandardCarbonHotKey: Bool {
        !doubleTap && !modifierOnly && mouseButton == .none && !isCapsLock
    }

    var needsEventTap: Bool { !isStandardCarbonHotKey }

    var isDoubleTapCopy: Bool {
        doubleTap && !modifierOnly && mouseButton == .none
            && modifiers == UInt32(cmdKey) && keyCode == UInt32(kVK_ANSI_C)
    }

    var withDoubleTap: Shortcut {
        Shortcut(keyCode: keyCode, modifiers: modifiers, key: key, doubleTap: true, modifierOnly: modifierOnly, mouseButton: mouseButton)
    }

    static func isSettingsEvent(_ event: NSEvent) -> Bool {
        guard let key = commandKey(for: event) else { return false }
        return key == "," || key == "，"
    }

    static func isEscapeEvent(_ event: NSEvent) -> Bool {
        event.keyCode == kVK_Escape && event.modifierFlags.intersection([.control, .option, .shift, .command]).isEmpty
    }

    static func isPasteEvent(_ event: NSEvent) -> Bool {
        commandKey(for: event) == "v"
    }

    static func commandKey(for event: NSEvent) -> String? {
        guard event.modifierFlags.intersection([.control, .option, .shift, .command]) == .command else { return nil }
        return event.charactersIgnoringModifiers?.lowercased()
    }

    var isSettingsShortcut: Bool {
        !doubleTap && !modifierOnly && mouseButton == .none && key == "," && modifiers == UInt32(cmdKey)
    }

    var isReservedApplicationShortcut: Bool {
        !doubleTap && !modifierOnly && mouseButton == .none
            && modifierFlags == .command && Self.reservedCommandKeys.contains(key)
    }

    func usesSameKeys(as other: Self) -> Bool {
        guard doubleTap == other.doubleTap,
              modifierOnly == other.modifierOnly,
              mouseButton == other.mouseButton,
              modifiers == other.modifiers else { return false }
        if modifierOnly || mouseButton != .none { return true }
        return keyCode == other.keyCode
    }

    var modifierFlags: NSEvent.ModifierFlags {
        var flags: NSEvent.ModifierFlags = []
        if modifiers & UInt32(controlKey) != 0 { flags.insert(.control) }
        if modifiers & UInt32(optionKey) != 0 { flags.insert(.option) }
        if modifiers & UInt32(shiftKey) != 0 { flags.insert(.shift) }
        if modifiers & UInt32(cmdKey) != 0 { flags.insert(.command) }
        return flags
    }

    var label: String {
        let prefix = (doubleTap ? "双击 " : "") + Self.modifierSymbols(for: modifiers)
        if mouseButton != .none {
            return prefix + mouseButton.label
        }
        if modifierOnly {
            return prefix
        }
        return prefix + keyLabel
    }

    private var keyLabel: String {
        if isCapsLock { return "CapsLock" }
        if keyCode == UInt32(kVK_Help) { return "Insert" }
        switch key {
        case " ": return "空格"
        case "\t": return "⇥"
        case "\r", "\u{3}": return "↩"
        case "\u{7f}": return "⌫"
        case "\u{f700}": return "↑"
        case "\u{f701}": return "↓"
        case "\u{f702}": return "←"
        case "\u{f703}": return "→"
        default:
            if let value = key.unicodeScalars.first?.value, (0xF704...0xF726).contains(value) {
                return "F\(value - 0xF703)"
            }
            return key.uppercased()
        }
    }
}

@MainActor
@Observable
final class GlobalShortcuts {
    private static let signature: OSType = 0x4C555152
    private static let preferencesKey = "customGlobalShortcuts"
    private static let legacyPreferencesKey = "globalShortcuts"
    private static let legacyDefaultKeyCodes: [Command: UInt32] = [
        .translate: UInt32(kVK_ANSI_T), .recognize: UInt32(kVK_ANSI_O), .screenshotTranslate: UInt32(kVK_ANSI_R)
    ]
    private static let defaultBindings = Dictionary(uniqueKeysWithValues: Command.allCases.map { ($0, $0.defaultShortcut) })

    private let defaults: UserDefaults
    private let action: (ShortcutTrigger) -> Void
    private let onChange: () -> Void
    private let sendEdit: ((ShortcutEdit) -> Void)?
    @ObservationIgnored private var suspendedForRecording = false
    @ObservationIgnored private var handler: EventHandlerRef?
    @ObservationIgnored private var references: [EventHotKeyRef] = []
    @ObservationIgnored private var eventTap: CFMachPort?
    @ObservationIgnored private var eventTapSource: CFRunLoopSource?
    @ObservationIgnored private var recorderMonitors: [Any] = []
    @ObservationIgnored private var recorderCommitTask: Task<Void, Never>?
    @ObservationIgnored private var pendingRecorderCombo: Shortcut?
    @ObservationIgnored private var pendingRecorderReserved: Shortcut?
    @ObservationIgnored private var pendingRecorderModifier: UInt32 = 0
    @ObservationIgnored private var recorderHeldModifiers: UInt32 = 0
    @ObservationIgnored private var recorderModifierCancelled = false

    // Runtime event-tap state for double-tap & pure modifier chords
    @ObservationIgnored private var tapHeldModifiers: UInt32 = 0
    @ObservationIgnored private var tapPeakModifiers: UInt32 = 0
    @ObservationIgnored private var tapChordStart = ContinuousClock.now
    @ObservationIgnored private var tapChordCancelled = false
    @ObservationIgnored private var lastModifierRelease: (modifiers: UInt32, time: ContinuousClock.Instant)?
    @ObservationIgnored private var lastKeyTap: (keyCode: UInt32, modifiers: UInt32, time: ContinuousClock.Instant, copyChangeCount: Int?)?
    @ObservationIgnored private var swallowedMouseUpButton: MouseTrigger?
    @ObservationIgnored private var pendingModifierChordTask: Task<Void, Never>?

    private var bindings: [Command: Shortcut]
    private(set) var failed = Set<Command>()
    private(set) var recording: Command?
    private(set) var recordingPrompt: String?
    private(set) var message: String?

    init(
        defaults: UserDefaults = .standard,
        action: @escaping (ShortcutTrigger) -> Void,
        onChange: @escaping () -> Void = {},
        sendEdit: ((ShortcutEdit) -> Void)? = nil
    ) {
        self.defaults = defaults
        self.action = action
        self.onChange = onChange
        self.sendEdit = sendEdit
        bindings = Self.defaultBindings
        let custom = defaults.data(forKey: Self.preferencesKey)
        guard let data = custom ?? defaults.data(forKey: Self.legacyPreferencesKey),
              let stored = try? JSONDecoder().decode([UInt32: Shortcut].self, from: data) else { return }
        for command in Command.allCases {
            guard let shortcut = stored[command.rawValue], shortcut.isValid else { continue }
            if custom == nil, shortcut.isStandardCarbonHotKey,
               shortcut.keyCode == Self.legacyDefaultKeyCodes[command],
               shortcut.modifiers == UInt32(optionKey | shiftKey) { continue }
            bindings[command] = shortcut
        }
    }

    var snapshot: ShortcutSnapshot {
        ShortcutSnapshot(bindings: bindings, failed: failed, message: message)
    }

    func update(from snapshot: ShortcutSnapshot) {
        bindings = snapshot.bindings
        failed = snapshot.failed
        message = snapshot.message
    }

    func perform(_ edit: ShortcutEdit) {
        switch edit {
        case .suspend:
            guard !suspendedForRecording else { return }
            suspendedForRecording = true
            unregister()
        case .resume:
            resumeAfterRemoteRecording()
        case .assign(let command, let shortcut):
            assign(shortcut, to: command)
            resumeAfterRemoteRecording()
        case .restoreSingle(let command):
            let fallback = command.defaultShortcut
            if let other = Command.allCases.first(where: { $0 != command && binding(for: $0).usesSameKeys(as: fallback) }) {
                message = "默认快捷键 \(fallback.label) 已用于「\(other.title)」。"
                resumeAfterRemoteRecording()
                return
            }
            var updated = bindings
            updated[command] = fallback
            apply(updated, checking: [command])
        case .restore:
            restoreDefaults()
        }
    }

    func resumeAfterRemoteRecording() {
        guard suspendedForRecording else { return }
        suspendedForRecording = false
        failed = register(bindings)
        onChange()
    }

    func reinstallIfNeeded() {
        guard handler != nil, !suspendedForRecording, recording == nil else { return }
        let needsTap = Command.allCases.contains { binding(for: $0).needsEventTap }
        let tapAlive = eventTap.map { CGEvent.tapIsEnabled(tap: $0) } ?? false
        guard needsTap, !tapAlive, AXIsProcessTrusted() else { return }
        unregister()
        failed = register(bindings)
        if failed.isEmpty, message?.contains("辅助功能") == true {
            message = nil
        }
        onChange()
    }

    func binding(for command: Command) -> Shortcut {
        bindings[command] ?? command.defaultShortcut
    }

    func install() {
        guard handler == nil else { return }
        var type = EventTypeSpec(eventClass: OSType(kEventClassKeyboard), eventKind: UInt32(kEventHotKeyPressed))
        let status = InstallEventHandler(
            GetApplicationEventTarget(),
            { _, event, context in
                guard let event, let context else { return OSStatus(eventNotHandledErr) }
                var identifier = EventHotKeyID()
                let result = GetEventParameter(
                    event, EventParamName(kEventParamDirectObject), EventParamType(typeEventHotKeyID),
                    nil, MemoryLayout<EventHotKeyID>.size, nil, &identifier
                )
                guard result == noErr, let command = Command(rawValue: identifier.id) else {
                    return OSStatus(eventNotHandledErr)
                }
                return MainActor.assumeIsolated {
                    guard identifier.signature == GlobalShortcuts.signature else { return OSStatus(eventNotHandledErr) }
                    let shortcuts = Unmanaged<GlobalShortcuts>.fromOpaque(context).takeUnretainedValue()
                    if shortcuts.recording == nil {
                        shortcuts.action(ShortcutTrigger(command: command))
                    }
                    return noErr
                }
            },
            1, &type, Unmanaged.passUnretained(self).toOpaque(), &handler
        )
        failed = status == noErr ? register(bindings) : Set(Command.allCases)
    }

    func beginRecording(_ command: Command, in window: NSWindow?) {
        guard let window else { return }
        if recording == command {
            cancelRecording()
            return
        }
        stopRecording()
        if let sendEdit { sendEdit(.suspend) }
        else { unregister() }
        recording = command
        recordingPrompt = "请按键…"
        message = nil

        let keyDownMonitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { [weak self, weak window] event in
            guard let self, let window, event.window === window else { return event }
            if event.isARepeat { return nil }
            self.handleRecorderKeyDown(event, for: command)
            return nil
        }
        let flagsMonitor = NSEvent.addLocalMonitorForEvents(matching: .flagsChanged) { [weak self, weak window] event in
            guard let self, let window, event.window === window else { return event }
            self.handleRecorderFlagsChanged(event, for: command)
            return event
        }
        let mouseMonitor = NSEvent.addLocalMonitorForEvents(matching: .otherMouseDown) { [weak self, weak window] event in
            guard let self, let window, event.window === window else { return event }
            if self.handleRecorderOtherMouseDown(event, for: command) {
                return nil
            }
            return event
        }
        recorderMonitors = [keyDownMonitor, flagsMonitor, mouseMonitor].compactMap { $0 }
        if recorderMonitors.isEmpty {
            cancelRecording()
            message = "无法录制快捷键，请重试。"
        }
    }

    private func handleRecorderKeyDown(_ event: NSEvent, for command: Command) {
        recorderModifierCancelled = true
        pendingRecorderModifier = 0

        let modifiers = Shortcut.carbonModifiers(from: event.modifierFlags)
        if event.keyCode == UInt16(kVK_Escape), modifiers == 0 {
            cancelRecording()
            return
        }
        if (event.keyCode == UInt16(kVK_Delete) || event.keyCode == UInt16(kVK_ForwardDelete)), modifiers == 0 {
            restoreDefault(for: command)
            return
        }

        // CapsLock can only be recorded as double-tap.
        if event.keyCode == UInt16(kVK_CapsLock), modifiers == 0 {
            if let pending = pendingRecorderReserved, pending.isCapsLock {
                commitRecorded(pending.withDoubleTap, to: command)
            } else {
                let candidate = Shortcut(keyCode: UInt32(kVK_CapsLock), modifiers: 0, key: "capslock", doubleTap: false)
                startReservedDoubleTapWait(candidate, for: command)
            }
            return
        }

        guard let single = Shortcut(event: event, doubleTap: false) else {
            clearRecorderPending()
            recordingPrompt = "请按键…"
            message = "请按住 ⌘、⌥ 或 ⌃，按功能键，双击修饰键，或使用鼠标侧键。"
            return
        }

        if single.isSettingsShortcut {
            clearRecorderPending()
            recordingPrompt = "请按键…"
            message = "⌘, 已用于打开设置，请选用其他组合。"
            return
        }

        // Reserved single-press Cmd combos (e.g. ⌘C) are guided into double-tap recording.
        if single.isReservedApplicationShortcut {
            if let pending = pendingRecorderReserved, pending.usesSameKeys(as: single) {
                commitRecorded(single.withDoubleTap, to: command)
            } else {
                startReservedDoubleTapWait(single, for: command)
            }
            return
        }

        // Normal valid combo: second press within 360ms upgrades to double-tap.
        if let pending = pendingRecorderCombo, pending.usesSameKeys(as: single) {
            commitRecorded(single.withDoubleTap, to: command)
            return
        }

        clearRecorderPending()
        pendingRecorderCombo = single
        recordingPrompt = "\(single.label)（再按双击）"
        message = "再按一次可设为「双击 \(single.label)」，不按将自动保存。"
        recorderCommitTask = Task { @MainActor [weak self] in
            try? await Task.sleep(for: .milliseconds(360))
            guard !Task.isCancelled, let self, self.recording == command,
                  let committed = self.pendingRecorderCombo else { return }
            self.commitRecorded(committed, to: command)
        }
    }

    private func handleRecorderFlagsChanged(_ event: NSEvent, for command: Command) {
        let current = Shortcut.carbonModifiers(from: event.modifierFlags)
        if current != 0 {
            if recorderHeldModifiers == 0 {
                recorderModifierCancelled = false
            }
            recorderHeldModifiers |= current
            if pendingRecorderCombo == nil && pendingRecorderReserved == nil {
                recordingPrompt = Shortcut.modifierSymbols(for: recorderHeldModifiers) + "…"
            }
            return
        }

        // All modifiers released.
        let peak = recorderHeldModifiers
        let cancelled = recorderModifierCancelled
        recorderHeldModifiers = 0
        recorderModifierCancelled = false
        guard peak != 0, !cancelled, pendingRecorderCombo == nil, pendingRecorderReserved == nil else { return }

        let symbols = Shortcut.modifierSymbols(for: peak)
        let count = Shortcut.modifierCount(peak)
        if count == 1 {
            if pendingRecorderModifier == peak, let shortcut = Shortcut.modifierChord(peak, doubleTap: true) {
                commitRecorded(shortcut, to: command)
                return
            }
            clearRecorderPending()
            pendingRecorderModifier = peak
            recordingPrompt = "\(symbols)（再按一次）"
            message = "再按一次设为「双击 \(symbols)」，按 Esc 取消。"
            recorderCommitTask = Task { @MainActor [weak self] in
                try? await Task.sleep(for: .milliseconds(900))
                guard !Task.isCancelled, let self, self.recording == command else { return }
                self.pendingRecorderModifier = 0
                self.recordingPrompt = "请按键…"
                self.message = "单修饰键仅支持双击触发（如双击 \(symbols)）。"
            }
        } else {
            if pendingRecorderModifier == peak, let shortcut = Shortcut.modifierChord(peak, doubleTap: true) {
                commitRecorded(shortcut, to: command)
                return
            }
            clearRecorderPending()
            pendingRecorderModifier = peak
            recordingPrompt = "\(symbols)（再按双击）"
            message = "再按一次可设为「双击 \(symbols)」，不按将自动保存。"
            recorderCommitTask = Task { @MainActor [weak self] in
                try? await Task.sleep(for: .milliseconds(380))
                guard !Task.isCancelled, let self, self.recording == command,
                      self.pendingRecorderModifier == peak,
                      let shortcut = Shortcut.modifierChord(peak, doubleTap: false) else { return }
                self.commitRecorded(shortcut, to: command)
            }
        }
    }

    private func handleRecorderOtherMouseDown(_ event: NSEvent, for command: Command) -> Bool {
        guard let trigger = MouseTrigger(mouseButtonNumber: event.buttonNumber) else { return false }
        let modifiers = Shortcut.carbonModifiers(from: event.modifierFlags)
        recorderModifierCancelled = true
        guard let shortcut = Shortcut.mouse(trigger, modifiers: modifiers) else {
            clearRecorderPending()
            recordingPrompt = "请按键…"
            message = "鼠标中键需配合修饰键（如 ⌘/⌥/⌃/⇧ + 鼠标中键）使用。"
            return true
        }
        commitRecorded(shortcut, to: command)
        return true
    }

    private func startReservedDoubleTapWait(_ single: Shortcut, for command: Command) {
        clearRecorderPending()
        pendingRecorderReserved = single
        let label = single.label
        recordingPrompt = "\(label)（再按一次）"
        message = "再按一次设为「双击 \(label)」，按 Esc 取消。"
        recorderCommitTask = Task { @MainActor [weak self] in
            try? await Task.sleep(for: .milliseconds(1_200))
            guard !Task.isCancelled, let self, self.recording == command else { return }
            self.pendingRecorderReserved = nil
            self.recordingPrompt = "请按键…"
            self.message = "\(label) 用于应用内操作，可连按两次设为「双击 \(label)」。"
        }
    }

    private func commitRecorded(_ shortcut: Shortcut, to command: Command) {
        clearRecorderPending()
        assign(shortcut, to: command)
    }

    private func clearRecorderPending() {
        recorderCommitTask?.cancel()
        recorderCommitTask = nil
        pendingRecorderCombo = nil
        pendingRecorderReserved = nil
        pendingRecorderModifier = 0
    }

    func cancelRecording() {
        guard recording != nil else { return }
        stopRecording()
        if let sendEdit { sendEdit(.resume) }
        else { failed = register(bindings) }
        message = nil
        onChange()
    }

    func restoreDefault(for command: Command) {
        clearRecorderPending()
        if let sendEdit {
            stopRecording()
            sendEdit(.restoreSingle(command))
            return
        }
        let fallback = command.defaultShortcut
        if let other = Command.allCases.first(where: { $0 != command && binding(for: $0).usesSameKeys(as: fallback) }) {
            stopRecording()
            failed = register(bindings)
            message = "默认快捷键 \(fallback.label) 已用于「\(other.title)」。"
            onChange()
            return
        }
        var updated = bindings
        updated[command] = fallback
        apply(updated, checking: [command])
    }

    func assign(_ shortcut: Shortcut, to command: Command) {
        guard shortcut.isValid else {
            message = "无效的快捷键组合，请重新录制。"
            return
        }
        if shortcut.isSettingsShortcut {
            message = "⌘, 已用于打开设置，请选用其他组合。"
            return
        }
        if shortcut.isReservedApplicationShortcut {
            message = "该组合用于应用内操作，可双击录制或选用其他组合。"
            return
        }
        if let other = Command.allCases.first(where: { $0 != command && binding(for: $0).usesSameKeys(as: shortcut) }) {
            message = "该组合已用于「\(other.title)」。"
            return
        }
        if let sendEdit {
            stopRecording()
            sendEdit(.assign(command, shortcut))
            return
        }
        var updated = bindings
        updated[command] = shortcut
        apply(updated, checking: [command])
    }

    func restoreDefaults() {
        if let sendEdit {
            stopRecording()
            sendEdit(.restore)
        } else {
            apply(Self.defaultBindings, checking: Set(Command.allCases))
        }
    }

    func uninstall() {
        stopRecording()
        unregister()
        if let handler { RemoveEventHandler(handler) }
        handler = nil
    }

    private func apply(_ updated: [Command: Shortcut], checking required: Set<Command>) {
        stopRecording()
        suspendedForRecording = false
        unregister()
        let conflicts = register(updated)
        if let conflict = Command.allCases.first(where: { conflicts.contains($0) && (required.contains($0) || !failed.contains($0)) }) {
            let needsAccessibility = (updated[conflict]?.needsEventTap == true) && !AXIsProcessTrusted()
            if needsAccessibility {
                // Still save the user's enhanced shortcut so it works immediately once Accessibility is granted.
                bindings = updated
                failed = conflicts
                persist(updated)
                message = "「\(conflict.title)」使用了双击、修饰键或鼠标快捷键，请在系统权限中授予「辅助功能」。"
            } else {
                unregister()
                failed = register(bindings)
                message = "「\(conflict.title)」的快捷键不可用，已保留原设置。"
            }
        } else {
            bindings = updated
            failed = conflicts
            persist(updated)
            message = nil
        }
        onChange()
    }

    private func persist(_ updated: [Command: Shortcut]) {
        let stored = Dictionary(uniqueKeysWithValues: updated.compactMap { command, shortcut in
            shortcut.usesSameKeys(as: command.defaultShortcut) ? nil : (command.rawValue, shortcut)
        })
        if let data = try? JSONEncoder().encode(stored) {
            defaults.set(data, forKey: Self.preferencesKey)
        }
    }

    private func register(_ bindings: [Command: Shortcut]) -> Set<Command> {
        guard handler != nil else { return Set(Command.allCases) }
        var failed = Set<Command>()
        var needsTapCommands: [Command] = []

        let custom = Command.allCases.filter { command in
            bindings[command]?.usesSameKeys(as: command.defaultShortcut) == false
        }
        for command in custom + Command.allCases.filter({ !custom.contains($0) }) {
            let shortcut = bindings[command] ?? command.defaultShortcut
            guard shortcut.isValid, !shortcut.isReservedApplicationShortcut else {
                failed.insert(command)
                continue
            }
            if shortcut.needsEventTap {
                needsTapCommands.append(command)
                continue
            }
            var reference: EventHotKeyRef?
            let id = EventHotKeyID(signature: Self.signature, id: command.rawValue)
            let result = RegisterEventHotKey(shortcut.keyCode, shortcut.modifiers, id,
                                             GetApplicationEventTarget(), UInt32(kEventHotKeyExclusive), &reference)
            if result == noErr, let reference { references.append(reference) }
            else { failed.insert(command) }
        }

        if !needsTapCommands.isEmpty {
            let tapShortcuts = needsTapCommands.map { bindings[$0] ?? $0.defaultShortcut }
            if !installEventTap(for: tapShortcuts) {
                for command in needsTapCommands { failed.insert(command) }
            }
        }
        return failed
    }

    private func unregister() {
        for reference in references { UnregisterEventHotKey(reference) }
        references.removeAll()
        uninstallEventTap()
    }

    private func stopRecording() {
        clearRecorderPending()
        for monitor in recorderMonitors { NSEvent.removeMonitor(monitor) }
        recorderMonitors.removeAll()
        recorderHeldModifiers = 0
        recorderModifierCancelled = false
        recording = nil
        recordingPrompt = nil
    }

    // MARK: - CGEventTap for Double-Tap, Modifier Chords, and Mouse Shortcuts

    private func installEventTap(for shortcuts: [Shortcut]) -> Bool {
        uninstallEventTap()
        guard AXIsProcessTrusted() else { return false }

        // Subscribe only to event types required by the active enhanced shortcuts to minimize idle wakeups.
        var mask: CGEventMask = 0
        for shortcut in shortcuts {
            if shortcut.mouseButton != .none {
                mask |= (1 << CGEventType.otherMouseDown.rawValue) | (1 << CGEventType.otherMouseUp.rawValue)
            } else if shortcut.modifierOnly {
                mask |= (1 << CGEventType.flagsChanged.rawValue) | (1 << CGEventType.keyDown.rawValue)
            } else if shortcut.isCapsLock {
                mask |= (1 << CGEventType.flagsChanged.rawValue)
            } else if shortcut.doubleTap {
                mask |= (1 << CGEventType.keyDown.rawValue)
            }
        }
        guard mask != 0 else { return false }

        let callback: CGEventTapCallBack = { _, type, event, userInfo in
            guard let userInfo else { return Unmanaged.passUnretained(event) }
            let userData = event.getIntegerValueField(.eventSourceUserData)
            let keyCode = UInt32(event.getIntegerValueField(.keyboardEventKeycode))
            let isAutoRepeat = event.getIntegerValueField(.keyboardEventAutorepeat) != 0
            let buttonNumber = Int(event.getIntegerValueField(.mouseEventButtonNumber))
            let flags = event.flags
            let swallow = MainActor.assumeIsolated {
                let shortcuts = Unmanaged<GlobalShortcuts>.fromOpaque(userInfo).takeUnretainedValue()
                return shortcuts.handleTapEvent(
                    type: type,
                    userData: userData,
                    keyCode: keyCode,
                    isAutoRepeat: isAutoRepeat,
                    buttonNumber: buttonNumber,
                    flags: flags
                )
            }
            return swallow ? nil : Unmanaged.passUnretained(event)
        }

        guard let tap = CGEvent.tapCreate(
            tap: .cgSessionEventTap,
            place: .headInsertEventTap,
            options: .defaultTap,
            eventsOfInterest: mask,
            callback: callback,
            userInfo: Unmanaged.passUnretained(self).toOpaque()
        ) else {
            return false
        }

        let source = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, tap, 0)
        CFRunLoopAddSource(CFRunLoopGetMain(), source, .commonModes)
        CGEvent.tapEnable(tap: tap, enable: true)
        eventTap = tap
        eventTapSource = source
        return true
    }

    private func uninstallEventTap() {
        pendingModifierChordTask?.cancel()
        pendingModifierChordTask = nil
        if let tap = eventTap {
            CGEvent.tapEnable(tap: tap, enable: false)
            CFMachPortInvalidate(tap)
        }
        if let source = eventTapSource {
            CFRunLoopRemoveSource(CFRunLoopGetMain(), source, .commonModes)
        }
        eventTapSource = nil
        eventTap = nil
        tapHeldModifiers = 0
        tapPeakModifiers = 0
        tapChordCancelled = false
        lastModifierRelease = nil
        lastKeyTap = nil
        swallowedMouseUpButton = nil
    }

    private var doubleTapWindow: Duration {
        let interval = max(0.48, min(0.72, NSEvent.doubleClickInterval))
        return .milliseconds(Int(interval * 1_000))
    }

    private func handleTapEvent(
        type: CGEventType,
        userData: Int64,
        keyCode: UInt32,
        isAutoRepeat: Bool,
        buttonNumber: Int,
        flags: CGEventFlags
    ) -> Bool {
        if type == .tapDisabledByTimeout || type == .tapDisabledByUserInput {
            if let tap = eventTap { CGEvent.tapEnable(tap: tap, enable: true) }
            return false
        }
        guard recording == nil, !suspendedForRecording else {
            return false
        }
        // Ignore our own synthetic Cmd+C events.
        if userData == Clipboard.syntheticEventTag {
            return false
        }

        switch type {
        case .otherMouseDown:
            tapChordCancelled = true
            guard let trigger = MouseTrigger(mouseButtonNumber: buttonNumber) else {
                return false
            }
            let modifiers = Shortcut.carbonModifiers(from: flags)
            if let command = matchingCommand(where: { $0.mouseButton == trigger && $0.modifiers == modifiers }) {
                swallowedMouseUpButton = trigger
                DispatchQueue.main.async { [weak self] in
                    self?.action(ShortcutTrigger(command: command))
                }
                return true
            }
            return false

        case .otherMouseUp:
            if let swallowed = swallowedMouseUpButton, MouseTrigger(mouseButtonNumber: buttonNumber) == swallowed {
                swallowedMouseUpButton = nil
                return true
            }
            return false

        case .flagsChanged:
            if keyCode == UInt32(kVK_CapsLock) {
                tapChordCancelled = true
                handleDoubleTapKey(keyCode: keyCode, modifiers: 0)
                return false
            }
            handleTapFlagsChanged(flags)
            return false

        case .keyDown:
            tapChordCancelled = true
            lastModifierRelease = nil
            pendingModifierChordTask?.cancel()
            pendingModifierChordTask = nil
            if isAutoRepeat {
                return false
            }
            let modifiers = Shortcut.carbonModifiers(from: flags)
            return handleDoubleTapKey(keyCode: keyCode, modifiers: modifiers)

        default:
            return false
        }
    }

    private func handleTapFlagsChanged(_ flags: CGEventFlags) {
        let current = Shortcut.carbonModifiers(from: flags)
        let now = ContinuousClock.now
        if current != 0 {
            if tapHeldModifiers == 0 {
                tapChordStart = now
                tapChordCancelled = false
                tapPeakModifiers = current
            } else {
                tapPeakModifiers |= current
            }
            tapHeldModifiers = current
            return
        }

        // All modifiers released.
        let peak = tapPeakModifiers
        let cancelled = tapChordCancelled
        let heldDuration = tapChordStart.duration(to: now)
        tapHeldModifiers = 0
        tapPeakModifiers = 0
        tapChordCancelled = false

        guard peak != 0, !cancelled, heldDuration <= .milliseconds(1_000) else {
            lastModifierRelease = nil
            return
        }

        let doubleTapCmd = matchingCommand(where: { $0.modifierOnly && $0.doubleTap && $0.modifiers == peak })
        let singleChordCmd = matchingCommand(where: { $0.modifierOnly && !$0.doubleTap && $0.modifiers == peak })

        if let doubleTapCmd {
            if let previous = lastModifierRelease,
               previous.modifiers == peak,
               previous.time.duration(to: now) <= doubleTapWindow {
                lastModifierRelease = nil
                pendingModifierChordTask?.cancel()
                pendingModifierChordTask = nil
                DispatchQueue.main.async { [weak self] in
                    self?.action(ShortcutTrigger(command: doubleTapCmd))
                }
                return
            }
            lastModifierRelease = (peak, now)
            if let singleChordCmd {
                pendingModifierChordTask?.cancel()
                let delay = doubleTapWindow
                pendingModifierChordTask = Task { @MainActor [weak self] in
                    try? await Task.sleep(for: delay)
                    guard !Task.isCancelled, let self else { return }
                    self.lastModifierRelease = nil
                    self.action(ShortcutTrigger(command: singleChordCmd))
                }
            }
            return
        }

        if let singleChordCmd {
            lastModifierRelease = nil
            DispatchQueue.main.async { [weak self] in
                self?.action(ShortcutTrigger(command: singleChordCmd))
            }
        } else {
            lastModifierRelease = nil
        }
    }

    /// Returns true if the keyDown event should be swallowed.
    @discardableResult
    private func handleDoubleTapKey(keyCode: UInt32, modifiers: UInt32) -> Bool {
        guard let command = matchingCommand(where: {
            $0.doubleTap && !$0.modifierOnly && $0.mouseButton == .none
                && $0.keyCode == keyCode && $0.modifiers == modifiers
        }) else {
            lastKeyTap = nil
            return false
        }

        let shortcut = binding(for: command)
        let now = ContinuousClock.now
        if let previous = lastKeyTap,
           previous.keyCode == keyCode,
           previous.modifiers == modifiers,
           previous.time.duration(to: now) <= doubleTapWindow {
            lastKeyTap = nil
            let preCopyCount = shortcut.isDoubleTapCopy ? previous.copyChangeCount : nil
            DispatchQueue.main.async { [weak self] in
                self?.action(ShortcutTrigger(command: command, preCopyPasteboardChangeCount: preCopyCount))
            }
            // Never swallow Cmd+C so the physical copy always reaches the frontmost app.
            return !shortcut.isDoubleTapCopy && !shortcut.isCapsLock
        }

        let copyCount = shortcut.isDoubleTapCopy ? NSPasteboard.general.changeCount : nil
        lastKeyTap = (keyCode, modifiers, now, copyCount)
        return false
    }

    private func matchingCommand(where predicate: (Shortcut) -> Bool) -> Command? {
        Command.allCases.first { command in
            let shortcut = binding(for: command)
            return shortcut.needsEventTap && predicate(shortcut)
        }
    }
}

enum SelectedText {
    enum Result {
        case text(String), unavailable, protected
    }

    static func read(from pid: pid_t, at point: CGPoint) async -> Result {
        guard !Task.isCancelled else { return .protected }
        var query = SelectionQuery(pid: pid)
        if let selection = query.read(at: point) { return .text(selection) }
        return query.encounteredSecureField ? .protected : .unavailable
    }
}

private struct SelectionQuery {
    private static let messageTimeout: Float = 0.15
    private static let selectionAttributes = [
        kAXSelectedTextAttribute, kAXSelectedTextRangeAttribute, kAXSelectedTextRangesAttribute, "AXSelectedTextMarkerRange"
    ]

    let pid: pid_t
    private let deadline = ContinuousClock.now + .milliseconds(450)
    private var visited: Set<AXUIElement> = []
    private(set) var encounteredSecureField = false

    init(pid: pid_t) { self.pid = pid }

    private var canQuery: Bool { !Task.isCancelled && ContinuousClock.now < deadline }

    mutating func read(at point: CGPoint) -> String? {
        let app = AXUIElementCreateApplication(pid)
        AXUIElementSetMessagingTimeout(app, Self.messageTimeout)
        let focus = element(app, kAXFocusedUIElementAttribute)
        if let focus {
            guard !isSecure(focus) else { return nil }
            visited.insert(focus)
            if let text = textSelection(in: focus) { return text }
        }

        let system = AXUIElementCreateSystemWide()
        AXUIElementSetMessagingTimeout(system, Self.messageTimeout)
        let systemFocus = element(system, kAXFocusedUIElementAttribute)
        if let systemFocus, visited.insert(systemFocus).inserted {
            guard !isSecure(systemFocus) else { return nil }
            if let text = textSelection(in: systemFocus) { return text }
        }

        let hit = element(at: point, in: app) ?? element(at: point, in: system)
        if let hit {
            guard !isSecure(hit) else { return nil }
            if visited.insert(hit).inserted, let text = textSelection(in: hit) { return text }
        }

        // Probe the hit path and focus path together, so an unrelated focus chain
        // cannot use the whole time available for reading the pointer's selection.
        var paths = Set<AXUIElement>()
        let anchors = [hit, focus, systemFocus].compactMap { $0 }.filter { paths.insert($0).inserted }
        var parents = anchors.map { element($0, kAXParentAttribute) }
        for _ in 0..<10 {
            guard canQuery, parents.contains(where: { $0 != nil }) else { break }
            for index in parents.indices {
                guard let parent = parents[index], visited.insert(parent).inserted, !isSecure(parent) else {
                    parents[index] = nil
                    continue
                }
                if let text = textSelection(in: parent) { return text }
                parents[index] = element(parent, kAXParentAttribute)
            }
        }

        let window = element(app, kAXFocusedWindowAttribute)
        if let window, let text = probe(element(window, kAXFocusedUIElementAttribute)) ?? probe(window) { return text }
        paths.removeAll(keepingCapacity: true)
        for anchor in [focus, systemFocus, hit].compactMap({ $0 }) where paths.insert(anchor).inserted {
            for peer in elements(anchor, kAXSharedTextUIElementsAttribute, limit: 6) {
                if let text = probe(peer) { return text }
            }
        }
        for anchor in [hit, window].compactMap({ $0 }) {
            if let text = searchContents(of: anchor, at: point, depth: 3) { return text }
        }
        return nil
    }

    private mutating func probe(_ element: AXUIElement?) -> String? {
        guard canQuery, let element, visited.insert(element).inserted, !isSecure(element) else { return nil }
        return textSelection(in: element)
    }

    private mutating func searchContents(of parent: AXUIElement, at point: CGPoint, depth: Int) -> String? {
        guard canQuery, depth > 0, !isSecure(parent) else { return nil }
        var checked: Set<AXUIElement> = []
        for name in [kAXContentsAttribute, kAXChildrenAttribute] {
            for child in elements(parent, name, limit: 8)
            where checked.insert(child).inserted && contains(point, in: child) {
                if let text = probe(child) ?? searchContents(of: child, at: point, depth: depth - 1) { return text }
            }
        }
        return nil
    }

    private mutating func isSecure(_ element: AXUIElement) -> Bool {
        guard attribute(element, kAXSubroleAttribute) as? String == kAXSecureTextFieldSubrole else { return false }
        encounteredSecureField = true
        return true
    }

    private func textSelection(in element: AXUIElement) -> String? {
        let selection = attributes(Self.selectionAttributes, in: element)
        let direct = plainText(selection[0])
        let reportedRanges = selection[2] as? [AnyObject] ?? []
        let ranges = (reportedRanges.count <= 32 ? reportedRanges : []).compactMap { value in
            selectedRange(value).map { (value, $0) }
        }
        if ranges.count > 1, let text = text(for: ranges, in: element) { return text }
        if let direct, direct.hasNonWhitespace { return direct }

        // Some document views publish their selection only as a text marker range.
        if let marker = selection[3], let text = plainText(parameter(element, "AXStringForTextMarkerRange", marker)),
           text.hasNonWhitespace { return text }
        if ranges.count == 1, let text = text(for: ranges, in: element) { return text }
        if let value = selection[1], let range = selectedRange(value) {
            return text(for: [(value, range)], in: element)
        }
        return nil
    }

    private func text(for ranges: [(AnyObject, NSRange)], in element: AXUIElement) -> String? {
        var storage: NSString?
        var parts: [String] = []
        for (value, range) in ranges {
            let rangedText = plainText(parameter(element, kAXStringForRangeParameterizedAttribute, value))
                ?? plainText(parameter(element, kAXAttributedStringForRangeParameterizedAttribute, value))
            if let rangedText, !rangedText.isEmpty {
                parts.append(rangedText)
                continue
            }

            // Only slice AXValue when the element reports a real selection range.
            if storage == nil { storage = plainText(attribute(element, kAXValueAttribute)).map { $0 as NSString } }
            let end = NSMaxRange(range)
            let lowSurrogates: ClosedRange<UInt16> = 0xDC00...0xDFFF
            guard let storage, end <= storage.length,
                  !lowSurrogates.contains(storage.character(at: range.location)),
                  end == storage.length || !lowSurrogates.contains(storage.character(at: end)) else { return nil }
            parts.append(storage.substring(with: range))
        }
        let result = parts.joined(separator: "\n")
        return result.hasNonWhitespace ? result : nil
    }

    private func selectedRange(_ value: AnyObject) -> NSRange? {
        guard let range: CFRange = unpack(value, type: .cfRange, into: CFRange()),
              range.location >= 0, range.length > 0, range.location <= Int.max - range.length else { return nil }
        return NSRange(location: range.location, length: range.length)
    }

    private func contains(_ point: CGPoint, in element: AXUIElement) -> Bool {
        let geometry = attributes([kAXPositionAttribute, kAXSizeAttribute], in: element)
        guard let origin = unpack(geometry[0], type: .cgPoint, into: CGPoint.zero),
              let size = unpack(geometry[1], type: .cgSize, into: CGSize.zero) else { return false }
        return CGRect(origin: origin, size: size).contains(point)
    }

    private func unpack<T>(_ value: AnyObject?, type: AXValueType, into initial: T) -> T? {
        guard let value, CFGetTypeID(value) == AXValueGetTypeID() else { return nil }
        var result = initial
        let success = withUnsafeMutablePointer(to: &result) { AXValueGetValue(value as! AXValue, type, $0) }
        return success ? result : nil
    }

    private func plainText(_ value: AnyObject?) -> String? {
        (value as? String) ?? (value as? NSAttributedString)?.string
    }

    private func attributes(_ names: [String], in element: AXUIElement) -> [AnyObject?] {
        var values: CFArray?
        if canQuery,
           AXUIElementCopyMultipleAttributeValues(element, names as CFArray, [], &values) == .success,
           let returned = values as? [AnyObject], returned.count == names.count {
            return returned.map { value in
                let type = CFGetTypeID(value)
                if type == CFNullGetTypeID() || (type == AXValueGetTypeID() && AXValueGetType(value as! AXValue) == .axError) {
                    return nil
                }
                return value
            }
        }
        return names.map { attribute(element, $0) }
    }

    private func parameter(_ element: AXUIElement, _ name: String, _ argument: AnyObject) -> AnyObject? {
        guard canQuery else { return nil }
        var value: CFTypeRef?
        let status = AXUIElementCopyParameterizedAttributeValue(element, name as CFString, argument, &value)
        return status == .success ? value : nil
    }

    private func attribute(_ element: AXUIElement, _ name: String) -> AnyObject? {
        guard canQuery else { return nil }
        var value: CFTypeRef?
        let status = AXUIElementCopyAttributeValue(element, name as CFString, &value)
        return status == .success ? value : nil
    }

    private func element(_ object: AXUIElement, _ name: String) -> AXUIElement? {
        ownedElement(attribute(object, name))
    }

    private func element(at point: CGPoint, in root: AXUIElement) -> AXUIElement? {
        guard canQuery else { return nil }
        var result: AXUIElement?
        let status = AXUIElementCopyElementAtPosition(root, Float(point.x), Float(point.y), &result)
        return status == .success ? ownedElement(result) : nil
    }

    private func elements(_ object: AXUIElement, _ name: String, limit: Int) -> [AXUIElement] {
        guard canQuery else { return [] }
        var values: CFArray?
        guard AXUIElementCopyAttributeValues(object, name as CFString, 0, limit, &values) == .success,
              let values = values as? [AnyObject] else { return [] }
        return values.compactMap { ownedElement($0) }
    }

    private func ownedElement(_ value: AnyObject?) -> AXUIElement? {
        guard let value, CFGetTypeID(value) == AXUIElementGetTypeID() else { return nil }
        let element = value as! AXUIElement
        var owner: pid_t = 0
        guard AXUIElementGetPid(element, &owner) == .success, owner == pid else { return nil }
        AXUIElementSetMessagingTimeout(element, Self.messageTimeout)
        return element
    }
}

@MainActor
enum Clipboard {
    static let syntheticEventTag: Int64 = 0x4C555152
    private static var selectionCopy: Task<String?, Never>?
    fileprivate static let concealed = NSPasteboard.PasteboardType("org.nspasteboard.ConcealedType")

    static var text: String { NSPasteboard.general.string(forType: .string) ?? "" }

    /// Reuses text produced by a recent physical Cmd+C (for double-tap Cmd+C) without synthesizing a copy or restoring the clipboard.
    static func readRecentPhysicalCopy(since previousChangeCount: Int, from pid: pid_t) async -> String? {
        guard !Task.isCancelled, !IsSecureEventInputEnabled(),
              NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { return nil }
        let pasteboard = NSPasteboard.general
        if #available(macOS 15.4, *), pasteboard.accessBehavior == .alwaysDeny { return nil }
        let deadline = ContinuousClock.now + .milliseconds(85)
        while ContinuousClock.now < deadline {
            if pasteboard.changeCount > previousChangeCount {
                if let types = pasteboard.types, types.contains(concealed) { return nil }
                if let copied = selectionText(from: pasteboard) { return copied }
            }
            try? await Task.sleep(for: .milliseconds(10))
            guard !Task.isCancelled, !IsSecureEventInputEnabled(),
                  NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { return nil }
        }
        if pasteboard.changeCount > previousChangeCount {
            if let types = pasteboard.types, types.contains(concealed) { return nil }
            return selectionText(from: pasteboard)
        }
        return nil
    }

    static func copySelection(from pid: pid_t) async -> String? {
        while let selectionCopy {
            _ = await selectionCopy.value
            guard !Task.isCancelled else { return nil }
        }
        guard !Task.isCancelled, !IsSecureEventInputEnabled(),
              NSWorkspace.shared.frontmostApplication?.processIdentifier == pid, CGPreflightPostEventAccess(),
              let source = CGEventSource(stateID: .privateState),
              let down = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(kVK_ANSI_C), keyDown: true),
              let up = CGEvent(keyboardEventSource: source, virtualKey: CGKeyCode(kVK_ANSI_C), keyDown: false) else { return nil }

        let pasteboard = NSPasteboard.general
        if #available(macOS 15.4, *), pasteboard.accessBehavior == .alwaysDeny { return nil }
        guard let snapshot = PasteboardSnapshot(pasteboard) else { return nil }

        // Once the key has been sent, finish restoring the clipboard even if the
        // caller cancels the translation or starts a different command.
        let copy = Task<String?, Never> {
            defer { selectionCopy = nil }
            guard pasteboard.changeCount == snapshot.changeCount, !IsSecureEventInputEnabled(),
                  NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else { return nil }
            down.flags = .maskCommand
            up.flags = .maskCommand
            down.setIntegerValueField(.eventSourceUserData, value: syntheticEventTag)
            up.setIntegerValueField(.eventSourceUserData, value: syntheticEventTag)
            let originalInput = hardwareInputCounts()
            down.post(tap: .cgSessionEventTap)
            up.post(tap: .cgSessionEventTap)

            let deadline = ContinuousClock.now + .milliseconds(600)
            // A single copy can publish several pasteboard updates.
            var observedCount: Int?
            var lastChange = ContinuousClock.now
            while ContinuousClock.now < deadline {
                try? await Task.sleep(for: .milliseconds(15))
                guard NSWorkspace.shared.frontmostApplication?.processIdentifier == pid,
                      !IsSecureEventInputEnabled() else { return nil }
                let count = pasteboard.changeCount
                if count == snapshot.changeCount { continue }
                guard count > snapshot.changeCount, originalInput == hardwareInputCounts() else { return nil }
                guard let types = pasteboard.types, !types.isEmpty else { continue }
                guard !types.contains(concealed) else { return nil }
                if observedCount != count {
                    observedCount = count
                    lastChange = .now
                }
                guard lastChange.duration(to: .now) >= .milliseconds(35),
                      let copied = selectionText(from: pasteboard) else { continue }
                guard NSWorkspace.shared.frontmostApplication?.processIdentifier == pid,
                      !IsSecureEventInputEnabled(), originalInput == hardwareInputCounts(),
                      snapshot.restore(to: pasteboard, replacing: count) else { return nil }
                return copied
            }
            if let observedCount, NSWorkspace.shared.frontmostApplication?.processIdentifier == pid,
               !IsSecureEventInputEnabled(), originalInput == hardwareInputCounts() {
                _ = snapshot.restore(to: pasteboard, replacing: observedCount)
            }
            return nil
        }
        selectionCopy = copy
        return await copy.value
    }

    private static func hardwareInputCounts() -> [UInt32] {
        let events: [CGEventType] = [.keyDown, .leftMouseDown, .rightMouseDown, .otherMouseDown]
        return events.map { CGEventSource.counterForEventType(.hidSystemState, eventType: $0) }
    }

    private static func selectionText(from pasteboard: NSPasteboard) -> String? {
        let parts = (pasteboard.pasteboardItems ?? []).compactMap { item -> String? in
            guard !item.types.contains(.fileURL) else { return nil }
            if let text = item.string(forType: .string), text.hasNonWhitespace { return text }
            guard let rtf = item.data(forType: .rtf), rtf.count <= 1024 * 1024,
                  let text = NSAttributedString(rtf: rtf, documentAttributes: nil)?.string,
                  text.hasNonWhitespace else { return nil }
            return text
        }
        return parts.isEmpty ? nil : parts.joined(separator: "\n")
    }

    static func credentialText(from pasteboard: NSPasteboard = .general) -> String? {
        let text = pasteboard.string(forType: .string)?.trimmingCharacters(in: .whitespacesAndNewlines)
        return text.flatMap { $0.isEmpty ? nil : $0 }
    }

    static func pasteCredential(into editor: NSTextView, from pasteboard: NSPasteboard = .general) -> Bool {
        guard let text = credentialText(from: pasteboard) else { return false }
        editor.insertText(text, replacementRange: editor.selectedRange())
        return true
    }

    static func writeCredential(_ text: String) -> Bool {
        let item = NSPasteboardItem()
        guard item.setString(text, forType: .string), item.setData(Data(), forType: concealed) else { return false }
        let pasteboard = NSPasteboard.general
        pasteboard.clearContents()
        return pasteboard.writeObjects([item])
    }

    static func write(_ text: String) {
        let pasteboard = NSPasteboard.general
        pasteboard.clearContents()
        pasteboard.setString(text, forType: .string)
    }

    @discardableResult
    static func writeImage(_ image: CGImage, to pasteboard: NSPasteboard = .general) -> Bool {
        autoreleasepool {
            let rep = NSBitmapImageRep(cgImage: image)
            guard let png = rep.representation(using: .png, properties: [:]) else { return false }
            let item = NSPasteboardItem()
            var wrote = item.setData(png, forType: .png)
            if let tiff = rep.tiffRepresentation {
                wrote = item.setData(tiff, forType: .tiff) || wrote
            }
            guard wrote else { return false }
            pasteboard.clearContents()
            return pasteboard.writeObjects([item])
        }
    }
}

@MainActor
private struct PasteboardSnapshot {
    private static let unsafeTypes: Set<NSPasteboard.PasteboardType> = [
        Clipboard.concealed, .init("org.nspasteboard.TransientType"), .init("com.apple.pasteboard.promised-file-url"),
        .init("com.apple.pasteboard.promised-file-content-type")
    ]

    let changeCount: Int
    private let items: [NSPasteboardItem]

    init?(_ pasteboard: NSPasteboard) {
        changeCount = pasteboard.changeCount
        guard let types = pasteboard.types,
              let originals = pasteboard.pasteboardItems ?? (types.isEmpty ? [] : nil) else { return nil }
        var copies: [NSPasteboardItem] = []
        var remainingBytes = 8 * 1024 * 1024
        for original in originals {
            let types = original.types
            guard !types.isEmpty, Self.unsafeTypes.isDisjoint(with: types) else { return nil }
            let copy = NSPasteboardItem()
            for type in types {
                guard let data = original.data(forType: type), data.count <= remainingBytes,
                      copy.setData(data, forType: type) else { return nil }
                remainingBytes -= data.count
            }
            copies.append(copy)
        }
        guard pasteboard.changeCount == changeCount else { return nil }
        items = copies
    }

    func restore(to pasteboard: NSPasteboard, replacing count: Int) -> Bool {
        guard pasteboard.changeCount == count else { return false }
        pasteboard.clearContents()
        return items.isEmpty || pasteboard.writeObjects(items)
    }
}
