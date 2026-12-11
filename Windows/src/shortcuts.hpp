#pragma once

#include "preferences.hpp"

namespace luqri {

uint32_t QueryAsyncModifiers() noexcept;
int PollAsyncMouseButtons() noexcept;

class GlobalShortcuts {
public:
    explicit GlobalShortcuts(Preferences& preferences, std::function<void(Command)> onInvoked);
    ~GlobalShortcuts();

    GlobalShortcuts(const GlobalShortcuts&) = delete;
    GlobalShortcuts& operator=(const GlobalShortcuts&) = delete;

    [[nodiscard]] bool IsUnavailable(Command cmd) const noexcept;
    [[nodiscard]] std::vector<Command> Unavailable() const;

    void Suspend() noexcept;
    void Resume() noexcept;

    // Returns empty string on success, or UTF-8 error message on failure.
    std::string Change(const CommandInfo& cmd, const Shortcut& shortcut);
    void RestoreDefaults();

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK LowLevelMouseProc(int code, WPARAM wParam, LPARAM lParam);

    void ApplyRegistrations() noexcept;
    void UnregisterAllHotKeys() noexcept;
    void RemoveHooks() noexcept;
    void ResetHookState() noexcept;
    bool RegisterSingleHotKey(Command cmd, const Shortcut& sc) noexcept;
    void SaveBindings();

    void ProcessKeyboardEvent(uint32_t vk, bool isDown) noexcept;
    void HandleModifierTapCandidate(uint32_t mods, uint64_t nowMs) noexcept;
    LRESULT ProcessMouseEvent(UINT msg, const MSLLHOOKSTRUCT& info) noexcept;
    bool TryDispatch(const Shortcut& target) noexcept;

    static uint32_t ModifierFromVk(uint32_t vk) noexcept;
    static uint32_t ComputeLiveModifiers(uint32_t vk, bool isDown) noexcept;

    Preferences& preferences_;
    std::function<void(Command)> onInvoked_;
    HWND hwnd_ = nullptr;
    HHOOK keyboardHook_ = nullptr;
    HHOOK mouseHook_ = nullptr;
    bool suspended_ = false;
    std::unordered_set<Command> unavailable_;

    std::array<bool, 256> keyDownState_{};
    uint32_t chordPeakModifiers_ = 0;
    uint64_t chordStartTick_ = 0;
    bool chordTainted_ = false;
    bool chordReleasedAny_ = false;

    uint32_t lastModifierTap_ = 0;
    uint64_t lastModifierTapTick_ = 0;

    uint32_t activeNonModifierVk_ = 0;
    uint32_t activeKeyDownModifiers_ = 0;
    uint64_t activeKeyDownTick_ = 0;

    std::optional<Shortcut> lastKeyTap_;
    uint64_t lastKeyTapTick_ = 0;

    MouseShortcutButton swallowedMouseButton_ = MouseShortcutButton::None;
};

} // namespace luqri
