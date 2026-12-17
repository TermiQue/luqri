#include "shortcuts.hpp"

#include <bit>

namespace luqri {

namespace {

constexpr UINT kWmHookShortcut = WM_APP + 0x51;
constexpr WPARAM kHasPreCopySeqFlag = 0x10000u;
constexpr uint64_t kSingleTapHoldLimitMs    = 450;
constexpr uint64_t kPureModifierHoldLimitMs = 1000;
constexpr uint64_t kStaleKeyRepeatWindowMs  = 650;
constexpr const wchar_t* kHotkeyWindowClass = L"Luqri.HotkeyMessageWindow";

uint64_t EffectiveDoubleTapWindowMs() noexcept {
    UINT sysMs = GetDoubleClickTime();
    return std::clamp<uint64_t>(sysMs > 0 ? sysMs : 500u, 480ULL, 720ULL);
}

GlobalShortcuts* g_activeShortcuts = nullptr;

bool IsKeyDownAsync(int vk) noexcept {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

} // namespace

uint32_t QueryAsyncModifiers() noexcept {
    uint32_t mods = 0;
    if (IsKeyDownAsync(VK_CONTROL) || IsKeyDownAsync(VK_LCONTROL) || IsKeyDownAsync(VK_RCONTROL)) mods |= kModCtrl;
    if (IsKeyDownAsync(VK_MENU)    || IsKeyDownAsync(VK_LMENU)    || IsKeyDownAsync(VK_RMENU))    mods |= kModAlt;
    if (IsKeyDownAsync(VK_SHIFT)   || IsKeyDownAsync(VK_LSHIFT)   || IsKeyDownAsync(VK_RSHIFT))   mods |= kModShift;
    if (IsKeyDownAsync(VK_LWIN)    || IsKeyDownAsync(VK_RWIN))                                    mods |= kModWin;
    return mods;
}

int PollAsyncMouseButtons() noexcept {
    return static_cast<uint16_t>(GetAsyncKeyState(VK_LBUTTON)) |
           static_cast<uint16_t>(GetAsyncKeyState(VK_RBUTTON)) |
           static_cast<uint16_t>(GetAsyncKeyState(VK_MBUTTON)) |
           static_cast<uint16_t>(GetAsyncKeyState(VK_XBUTTON1)) |
           static_cast<uint16_t>(GetAsyncKeyState(VK_XBUTTON2));
}

GlobalShortcuts::GlobalShortcuts(Preferences& preferences, InvokeCallback onInvoked)
    : preferences_(preferences), onInvoked_(std::move(onInvoked)) {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &GlobalShortcuts::WindowProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kHotkeyWindowClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(0, kHotkeyWindowClass, L"Luqri hotkeys", 0,
                            0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, this);
    g_activeShortcuts = this;
    ApplyRegistrations();
}

GlobalShortcuts::~GlobalShortcuts() {
    UnregisterAllHotKeys();
    RemoveHooks();
    if (g_activeShortcuts == this) g_activeShortcuts = nullptr;
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

LRESULT CALLBACK GlobalShortcuts::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<GlobalShortcuts*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && (msg == WM_HOTKEY || msg == kWmHookShortcut)) {
        if (!self->suspended_ && self->onInvoked_) {
            Command cmd = static_cast<Command>(wParam & 0xFFFFu);
            std::optional<DWORD> preCopySeq;
            if (msg == kWmHookShortcut && (wParam & kHasPreCopySeqFlag) != 0) {
                preCopySeq = static_cast<DWORD>(lParam);
            }
            self->onInvoked_(cmd, preCopySeq);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool GlobalShortcuts::IsUnavailable(Command cmd) const noexcept {
    return unavailable_.contains(cmd);
}

std::vector<Command> GlobalShortcuts::Unavailable() const {
    return {unavailable_.begin(), unavailable_.end()};
}

void GlobalShortcuts::Suspend() noexcept {
    if (suspended_) return;
    suspended_ = true;
    UnregisterAllHotKeys();
    RemoveHooks();
    ResetHookState();
}

void GlobalShortcuts::Resume() noexcept {
    if (!suspended_) return;
    suspended_ = false;
    ApplyRegistrations();
}

std::string GlobalShortcuts::Change(const CommandInfo& cmd, const Shortcut& shortcut) {
    if (!shortcut.IsValid()) {
        if (!shortcut.IsMouse() && !shortcut.doubleTap &&
            Shortcut::IsReservedSingleCtrlShortcut(shortcut.modifiers, shortcut.vk)) {
            return "单按该 Ctrl 组合为系统或窗口保留快捷键；可连按两次设为双击（如双击 Ctrl+C），或搭配 Alt/Shift。";
        }
        return "不支持该搭配。可使用修饰键组合、单功能键（F1-F24/PrtSc 等）、双击按键、多修饰键（如 Ctrl+Alt）或修饰键+鼠标中键/侧键。";
    }

    for (const auto& other : CommandInfo::All()) {
        if (other.id != cmd.id && preferences_.Binding(other) == shortcut) {
            return std::string("该组合已用于「") + other.title + "」。";
        }
    }

    Shortcut previous = preferences_.Binding(cmd);
    bool wasSuspended = suspended_;
    suspended_ = false;

    if (previous == shortcut && !IsUnavailable(cmd.id)) {
        if (wasSuspended) ApplyRegistrations();
        return {};
    }

    auto oldIt = preferences_.bindings.find(cmd.id);
    bool hadBinding = (oldIt != preferences_.bindings.end());
    Shortcut oldBinding = hadBinding ? oldIt->second : Shortcut{};

    preferences_.bindings[cmd.id] = shortcut;
    ApplyRegistrations();

    auto rollback = [&]() {
        if (hadBinding) preferences_.bindings[cmd.id] = oldBinding;
        else preferences_.bindings.erase(cmd.id);
        suspended_ = wasSuspended;
        if (suspended_) {
            UnregisterAllHotKeys();
            RemoveHooks();
            ResetHookState();
        } else {
            ApplyRegistrations();
        }
    };

    if (IsUnavailable(cmd.id)) {
        rollback();
        return "Windows 未能注册该组合，可能已被系统或其他应用占用。";
    }

    try {
        SaveBindings();
        return {};
    } catch (const std::exception& e) {
        rollback();
        return std::string("无法保存快捷键。") + e.what();
    }
}

void GlobalShortcuts::RestoreDefaults() {
    auto previous = preferences_.bindings;
    preferences_.bindings.clear();
    try {
        SaveBindings();
    } catch (...) {
        preferences_.bindings = std::move(previous);
        throw;
    }
    suspended_ = false;
    ApplyRegistrations();
}

void GlobalShortcuts::ApplyRegistrations() noexcept {
    UnregisterAllHotKeys();
    unavailable_.clear();
    hookFallbackCommands_.clear();
    ResetHookState();
    if (suspended_) {
        RemoveHooks();
        return;
    }

    bool needsKbHook = false;
    bool needsMouseHook = false;
    for (const auto& cmd : CommandInfo::All()) {
        Shortcut sc = preferences_.Binding(cmd);
        if (sc.IsMouse()) {
            needsMouseHook = true;
        } else if (sc.UsesKeyboardHook()) {
            needsKbHook = true;
        } else if (!RegisterSingleHotKey(cmd.id, sc)) {
            // Fall back to low-level keyboard hook when RegisterHotKey is already claimed by Explorer/overlays
            hookFallbackCommands_.insert(cmd.id);
            needsKbHook = true;
        }
    }

    HINSTANCE mod = GetModuleHandleW(nullptr);
    if (needsKbHook) {
        if (!keyboardHook_) {
            keyboardHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &GlobalShortcuts::LowLevelKeyboardProc, mod, 0);
        }
        if (!keyboardHook_) {
            for (const auto& cmd : CommandInfo::All()) {
                if (preferences_.Binding(cmd).UsesKeyboardHook() || hookFallbackCommands_.contains(cmd.id)) {
                    unavailable_.insert(cmd.id);
                }
            }
            hookFallbackCommands_.clear();
        }
    } else if (keyboardHook_) {
        UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
    }

    if (needsMouseHook) {
        if (!mouseHook_) {
            mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, &GlobalShortcuts::LowLevelMouseProc, mod, 0);
        }
        if (!mouseHook_) {
            for (const auto& cmd : CommandInfo::All()) {
                if (preferences_.Binding(cmd).IsMouse()) unavailable_.insert(cmd.id);
            }
        }
    } else if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
    }
}

bool GlobalShortcuts::RegisterSingleHotKey(Command cmd, const Shortcut& sc) noexcept {
    if (!hwnd_) return false;
    return RegisterHotKey(hwnd_, static_cast<int>(cmd), sc.modifiers | MOD_NOREPEAT, sc.vk) != FALSE;
}

void GlobalShortcuts::UnregisterAllHotKeys() noexcept {
    if (!hwnd_) return;
    for (const auto& cmd : CommandInfo::All()) {
        UnregisterHotKey(hwnd_, static_cast<int>(cmd.id));
    }
}

void GlobalShortcuts::RemoveHooks() noexcept {
    if (keyboardHook_) {
        UnhookWindowsHookEx(keyboardHook_);
        keyboardHook_ = nullptr;
    }
    if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
    }
}

void GlobalShortcuts::ResetHookState() noexcept {
    keyDownState_.fill(false);
    keyDownTick_.fill(0);
    chordPeakModifiers_ = 0;
    chordStartTick_ = 0;
    chordTainted_ = false;
    chordReleasedAny_ = false;
    lastModifierTap_ = 0;
    lastModifierTapTick_ = 0;
    activeNonModifierVk_ = 0;
    activeKeyDownModifiers_ = 0;
    activeKeyDownTick_ = 0;
    swallowedNonModifierVk_ = 0;
    lastKeyTap_.reset();
    lastKeyTapTick_ = 0;
    activeCtrlCDownClipSeq_ = 0;
    firstCtrlCTapClipSeq_.reset();
    swallowedMouseButton_ = MouseShortcutButton::None;
}

LRESULT CALLBACK GlobalShortcuts::LowLevelKeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
    GlobalShortcuts* self = g_activeShortcuts;
    HHOOK hook = self ? self->keyboardHook_ : nullptr;
    if (code >= 0 && self && !self->suspended_ && lParam) {
        const auto* info = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        if ((info->flags & LLKHF_INJECTED) == 0) {
            bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            bool isUp   = (wParam == WM_KEYUP   || wParam == WM_SYSKEYUP);
            if (isDown || isUp) {
                if (self->ProcessKeyboardEvent(info->vkCode, isDown)) {
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(hook, code, wParam, lParam);
}

bool GlobalShortcuts::ProcessKeyboardEvent(uint32_t vk, bool isDown) noexcept {
    static constexpr uint32_t kModVks[] = {
        VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN,
        VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU
    };
    for (uint32_t mvk : kModVks) {
        if (mvk != vk && keyDownState_[mvk] && !IsKeyDownAsync(static_cast<int>(mvk))) {
            keyDownState_[mvk] = false;
        }
    }

    uint64_t now = TickMs();
    uint32_t normCheckVk = Shortcut::NormalizeVk(vk);

    if (vk < keyDownState_.size()) {
        if (isDown) {
            if (keyDownState_[vk]) {
                // Distinguish active hardware auto-repeat from a key-up missed across UAC / Win+L lock screen
                if ((now - keyDownTick_[vk]) <= kStaleKeyRepeatWindowMs) {
                    keyDownTick_[vk] = now;
                    return (normCheckVk != 0 && swallowedNonModifierVk_ == normCheckVk);
                }
            }
            keyDownState_[vk] = true;
            keyDownTick_[vk] = now;
        } else {
            keyDownState_[vk] = false;
            keyDownTick_[vk] = 0;
        }
    }

    uint32_t currentMods = ComputeLiveModifiers(vk, isDown);
    uint32_t modBit = ModifierFromVk(vk);

    if (modBit != 0) {
        if (isDown) {
            if (chordPeakModifiers_ == 0 || currentMods == modBit) {
                chordStartTick_ = now;
                chordPeakModifiers_ = currentMods;
                chordTainted_ = (PollAsyncMouseButtons() & 0x8000) != 0;
                chordReleasedAny_ = false;
            } else if (!chordReleasedAny_) {
                chordPeakModifiers_ |= currentMods;
            } else {
                chordTainted_ = true;
            }
        } else {
            if ((PollAsyncMouseButtons() & 0x8000) != 0) chordTainted_ = true;
            int peakCount = std::popcount(chordPeakModifiers_);

            if (peakCount >= 2 && !chordReleasedAny_) {
                chordReleasedAny_ = true;
                if (!chordTainted_ && (now - chordStartTick_) <= kPureModifierHoldLimitMs) {
                    Shortcut pure{chordPeakModifiers_, 0, false, MouseShortcutButton::None};
                    if (TryDispatch(pure)) {
                        lastModifierTap_ = 0;
                        chordPeakModifiers_ = 0;
                        return false;
                    }
                    HandleModifierTapCandidate(chordPeakModifiers_, now);
                }
            } else if (peakCount == 1 && currentMods == 0) {
                if (!chordTainted_ && (now - chordStartTick_) <= kSingleTapHoldLimitMs) {
                    HandleModifierTapCandidate(chordPeakModifiers_, now);
                } else {
                    lastModifierTap_ = 0;
                }
            }

            if (currentMods == 0) {
                chordPeakModifiers_ = 0;
                chordReleasedAny_ = false;
            }
        }
        return false;
    }

    // Non-modifier key
    chordTainted_ = true;
    lastModifierTap_ = 0;
    uint32_t normVk = normCheckVk;
    if (normVk == 0 || Shortcut::IsModifierVk(normVk)) return false;

    const uint64_t dblWindowMs = EffectiveDoubleTapWindowMs();

    if (isDown) {
        // Check hook-fallback single-press hotkeys first (swallow on match just like RegisterHotKey)
        if (!hookFallbackCommands_.empty()) {
            Shortcut singleCandidate{currentMods, normVk, false, MouseShortcutButton::None};
            for (Command fbCmd : hookFallbackCommands_) {
                if (const auto* info = CommandInfo::Find(fbCmd);
                    info && preferences_.Binding(*info) == singleCandidate) {
                    lastKeyTap_.reset();
                    activeNonModifierVk_ = 0;
                    swallowedNonModifierVk_ = normVk;
                    PostMessageW(hwnd_, kWmHookShortcut, static_cast<WPARAM>(fbCmd), 0);
                    return true;
                }
            }
        }

        Shortcut dblCandidate{currentMods, normVk, true, MouseShortcutButton::None};
        if (lastKeyTap_ && *lastKeyTap_ == dblCandidate && (now - lastKeyTapTick_) <= dblWindowMs) {
            std::optional<DWORD> preCopySeq;
            if (currentMods == kModCtrl && normVk == 'C') {
                preCopySeq = firstCtrlCTapClipSeq_;
            }
            lastKeyTap_.reset();
            firstCtrlCTapClipSeq_.reset();
            activeNonModifierVk_ = 0;
            TryDispatch(dblCandidate, preCopySeq);
            return false;
        }

        if (lastKeyTap_ && (lastKeyTap_->vk != normVk || lastKeyTap_->modifiers != currentMods)) {
            lastKeyTap_.reset();
            firstCtrlCTapClipSeq_.reset();
        }

        activeNonModifierVk_ = normVk;
        activeKeyDownModifiers_ = currentMods;
        activeKeyDownTick_ = now;
        if (currentMods == kModCtrl && normVk == 'C') {
            activeCtrlCDownClipSeq_ = GetClipboardSequenceNumber();
        }
        return false;
    }

    // Key-up
    if (swallowedNonModifierVk_ == normVk) {
        swallowedNonModifierVk_ = 0;
        return true;
    }

    if (activeNonModifierVk_ == normVk || normVk == VK_SNAPSHOT) {
        uint32_t mods = (activeNonModifierVk_ == normVk) ? activeKeyDownModifiers_ : currentMods;
        bool withinHold = (activeNonModifierVk_ == normVk)
                              ? ((now - activeKeyDownTick_) <= kSingleTapHoldLimitMs)
                              : true;
        activeNonModifierVk_ = 0;
        if (withinHold) {
            Shortcut candidate{mods, normVk, true, MouseShortcutButton::None};
            if (normVk == VK_SNAPSHOT && lastKeyTap_ && *lastKeyTap_ == candidate &&
                (now - lastKeyTapTick_) <= dblWindowMs) {
                lastKeyTap_.reset();
                TryDispatch(candidate);
            } else {
                lastKeyTap_ = candidate;
                lastKeyTapTick_ = now;
                if (mods == kModCtrl && normVk == 'C') {
                    firstCtrlCTapClipSeq_ = activeCtrlCDownClipSeq_;
                } else {
                    firstCtrlCTapClipSeq_.reset();
                }
            }
        } else {
            lastKeyTap_.reset();
            firstCtrlCTapClipSeq_.reset();
        }
    }
    return false;
}

void GlobalShortcuts::HandleModifierTapCandidate(uint32_t mods, uint64_t nowMs) noexcept {
    if (lastModifierTap_ == mods && (nowMs - lastModifierTapTick_) <= EffectiveDoubleTapWindowMs()) {
        lastModifierTap_ = 0;
        TryDispatch(Shortcut{mods, 0, true, MouseShortcutButton::None});
    } else {
        lastModifierTap_ = mods;
        lastModifierTapTick_ = nowMs;
    }
}

LRESULT CALLBACK GlobalShortcuts::LowLevelMouseProc(int code, WPARAM wParam, LPARAM lParam) {
    GlobalShortcuts* self = g_activeShortcuts;
    HHOOK hook = self ? self->mouseHook_ : nullptr;
    if (code >= 0) {
        UINT msg = static_cast<UINT>(wParam);
        if (msg == WM_MOUSEMOVE) return CallNextHookEx(hook, code, wParam, lParam);
        if (self && !self->suspended_ && lParam) {
            const auto* info = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
            if ((info->flags & LLMHF_INJECTED) == 0) {
                if (self->ProcessMouseEvent(msg, *info) != 0) return 1;
            }
        }
    }
    return CallNextHookEx(hook, code, wParam, lParam);
}

LRESULT GlobalShortcuts::ProcessMouseEvent(UINT msg, const MSLLHOOKSTRUCT& info) noexcept {
    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN) {
        chordTainted_ = true;
        lastModifierTap_ = 0;
        lastKeyTap_.reset();
    }

    MouseShortcutButton btn = MouseShortcutButton::None;
    bool isDown = false;
    switch (msg) {
        case WM_MBUTTONDOWN: btn = MouseShortcutButton::Middle; isDown = true; break;
        case WM_MBUTTONUP:   btn = MouseShortcutButton::Middle; isDown = false; break;
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP: {
            isDown = (msg == WM_XBUTTONDOWN);
            WORD xbtn = HIWORD(info.mouseData);
            if (xbtn == XBUTTON1) btn = MouseShortcutButton::XButton1;
            else if (xbtn == XBUTTON2) btn = MouseShortcutButton::XButton2;
            break;
        }
        default: break;
    }

    if (btn == MouseShortcutButton::None) return 0;

    if (isDown) {
        Shortcut candidate{QueryAsyncModifiers(), 0, false, btn};
        if (TryDispatch(candidate)) {
            swallowedMouseButton_ = btn;
            return 1;
        }
    } else if (swallowedMouseButton_ == btn) {
        swallowedMouseButton_ = MouseShortcutButton::None;
        return 1;
    }
    return 0;
}

bool GlobalShortcuts::TryDispatch(const Shortcut& target, std::optional<DWORD> preCopyClipSeq) noexcept {
    if (!hwnd_) return false;
    for (const auto& cmd : CommandInfo::All()) {
        if (preferences_.Binding(cmd) == target) {
            WPARAM wp = static_cast<WPARAM>(cmd.id);
            LPARAM lp = 0;
            if (preCopyClipSeq.has_value()) {
                wp |= kHasPreCopySeqFlag;
                lp = static_cast<LPARAM>(*preCopyClipSeq);
            }
            PostMessageW(hwnd_, kWmHookShortcut, wp, lp);
            return true;
        }
    }
    return false;
}

uint32_t GlobalShortcuts::ModifierFromVk(uint32_t vk) noexcept {
    switch (vk) {
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return kModCtrl;
        case VK_MENU:    case VK_LMENU:    case VK_RMENU:    return kModAlt;
        case VK_SHIFT:   case VK_LSHIFT:   case VK_RSHIFT:   return kModShift;
        case VK_LWIN:    case VK_RWIN:                       return kModWin;
        default:                                             return 0;
    }
}

uint32_t GlobalShortcuts::ComputeLiveModifiers(uint32_t vk, bool isDown) const noexcept {
    uint32_t mods = 0;
    if (((vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) && isDown) ||
        keyDownState_[VK_CONTROL] || keyDownState_[VK_LCONTROL] || keyDownState_[VK_RCONTROL] ||
        (vk != VK_LCONTROL && IsKeyDownAsync(VK_LCONTROL)) ||
        (vk != VK_RCONTROL && IsKeyDownAsync(VK_RCONTROL))) {
        mods |= kModCtrl;
    }
    if (((vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU) && isDown) ||
        keyDownState_[VK_MENU] || keyDownState_[VK_LMENU] || keyDownState_[VK_RMENU] ||
        (vk != VK_LMENU && IsKeyDownAsync(VK_LMENU)) ||
        (vk != VK_RMENU && IsKeyDownAsync(VK_RMENU))) {
        mods |= kModAlt;
    }
    if (((vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) && isDown) ||
        keyDownState_[VK_SHIFT] || keyDownState_[VK_LSHIFT] || keyDownState_[VK_RSHIFT] ||
        (vk != VK_LSHIFT && IsKeyDownAsync(VK_LSHIFT)) ||
        (vk != VK_RSHIFT && IsKeyDownAsync(VK_RSHIFT))) {
        mods |= kModShift;
    }
    if (((vk == VK_LWIN || vk == VK_RWIN) && isDown) ||
        keyDownState_[VK_LWIN] || keyDownState_[VK_RWIN] ||
        (vk != VK_LWIN && IsKeyDownAsync(VK_LWIN)) ||
        (vk != VK_RWIN && IsKeyDownAsync(VK_RWIN))) {
        mods |= kModWin;
    }
    return mods;
}

void GlobalShortcuts::SaveBindings() {
    Preferences latest = Preferences::Load();
    latest.bindings = preferences_.bindings;
    latest.Save();
}

} // namespace luqri
