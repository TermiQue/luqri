#include "settings_window.hpp"
#include "providers.hpp"
#include "quota.hpp"

#include <bit>
#include <shellapi.h>
#include <windowsx.h>

namespace luqri {

namespace {

constexpr wchar_t kSettingsWndClass[] = L"Luqri.SettingsWindow";

constexpr UINT WM_APP_USAGE_RESULT    = WM_APP + 40;
constexpr UINT WM_APP_SHORTCUT_RESULT = WM_APP + 41;
constexpr UINT WM_APP_DESTROY_SELF    = WM_APP + 42;

constexpr UINT_PTR kTimerUiAnim         = 1;
constexpr UINT_PTR kTimerShortcutCommit = 2;

constexpr int kMenuTagSourceLang  = 1;
constexpr int kMenuTagTargetLang  = 2;
constexpr int kMenuTagOcrProvider = 3;
constexpr int kMenuTagAddSupplier = 4;

constexpr int64_t kUsageCacheFreshSeconds = 12 * 3600;

constexpr float kSidebarWidthDip   = 196.0f;
constexpr float kCaptionHeightDip  = 38.0f;
constexpr float kMinWinWidthDip    = 680.0f;
constexpr float kMinWinHeightDip   = 480.0f;
constexpr float kContentPadXDip    = 32.0f;
constexpr float kMaxContentWidth   = 560.0f;
constexpr float kCardRadiusDip     = 10.0f;
constexpr float kRowHeightDip      = 46.0f;

struct NavEntry {
    SettingsWindow::Section section;
    int iconResId;
    const wchar_t* title;
};

constexpr std::array<NavEntry, 6> kNavEntries{{
    {SettingsWindow::Section::Translation, IDR_SVG_LANGUAGES,    L"翻译服务"},
    {SettingsWindow::Section::Ocr,         IDR_SVG_SCAN_TEXT,    L"OCR 服务"},
    {SettingsWindow::Section::Suppliers,   IDR_SVG_SERVER,       L"供应商"},
    {SettingsWindow::Section::Shortcuts,   IDR_SVG_KEYBOARD,     L"快捷键"},
    {SettingsWindow::Section::Permissions, IDR_SVG_SHIELD_CHECK, L"权限与模式"},
    {SettingsWindow::Section::About,       IDR_SVG_INFO,         L"关于"},
}};

struct LinkSpec {
    const wchar_t* label;
    const wchar_t* url;
};

constexpr std::array<LinkSpec, 4> kVolcConsoleLinks{{
    {L"配置教程",       L"https://github.com/TermiQue/luqri/blob/main/docs/volcengine.md"},
    {L"访问密钥 (IAM)", L"https://console.volcengine.com/iam/identitymanage/user"},
    {L"开通翻译",       L"https://console.volcengine.com/translate"},
    {L"开通多语种 OCR", L"https://console.volcengine.com/ai/ability/info/78"},
}};

constexpr std::array<LinkSpec, 4> kAliConsoleLinks{{
    {L"配置教程",     L"https://github.com/TermiQue/luqri/blob/main/docs/aliyun.md"},
    {L"RAM 访问密钥", L"https://ram.console.aliyun.com/users"},
    {L"开通翻译",     L"https://mt.console.aliyun.com/service"},
    {L"开通文字识别", L"https://ocr.console.aliyun.com/overview"},
}};

std::wstring FormatThousands(int64_t value) {
    bool neg = value < 0;
    uint64_t u = neg ? static_cast<uint64_t>(-value) : static_cast<uint64_t>(value);
    std::wstring digits = std::to_wstring(u);
    std::wstring out;
    if (neg) out.push_back(L'-');
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && ((digits.size() - i) % 3 == 0)) {
            out.push_back(L',');
        }
        out.push_back(digits[i]);
    }
    return out;
}

bool OpenExternalUrl(HWND owner, const std::wstring& url) {
    if (url.empty()) return false;
    HINSTANCE res = ShellExecuteW(owner, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

uint32_t SingleModifierBitForVk(uint32_t vk) noexcept {
    switch (vk) {
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return kModCtrl;
        case VK_MENU:    case VK_LMENU:    case VK_RMENU:    return kModAlt;
        case VK_SHIFT:   case VK_LSHIFT:   case VK_RSHIFT:   return kModShift;
        case VK_LWIN:    case VK_RWIN:                       return kModWin;
        default: return 0;
    }
}

} // namespace

SettingsWindow::SettingsWindow(std::shared_ptr<WindowSession> session,
                               Preferences initialPreferences,
                               std::vector<Command> initialUnavailable,
                               std::function<void(const Preferences&)> onPreferencesChanged,
                               std::function<void()> onHideAllWindows,
                               std::function<void()> onQuitApp)
    : session_(std::move(session)),
      preferences_(std::move(initialPreferences)),
      unavailableCommands_(std::move(initialUnavailable)),
      onPreferencesChanged_(std::move(onPreferencesChanged)),
      onHideAllWindows_(std::move(onHideAllWindows)),
      onQuitApp_(std::move(onQuitApp)) {
    palette_ = ThemePalette::Detect();
    ReadStartupSetting();

    usageSlots_[0].limit = VolcengineService::kFreeCharacters;
    usageSlots_[1].limit = AliyunService::kFreeCharacters;
    usageSlots_[2].limit = static_cast<double>(VolcengineOcrUsage::kLimit);
    usageSlots_[3].limit = AliyunService::kFreeOcrCalls;
    billingMonth_ = BillingMonth(NowUnixSeconds());
}

SettingsWindow::~SettingsWindow() {
    Destroy();
}

bool SettingsWindow::IsVisible() const noexcept {
    return hwnd_ != nullptr && IsWindow(hwnd_) && IsWindowVisible(hwnd_);
}

int SettingsWindow::UsageSlotIndex(CloudProvider provider, bool ocr) noexcept {
    if (provider == CloudProvider::Volcengine) return ocr ? 2 : 0;
    if (provider == CloudProvider::Aliyun) return ocr ? 3 : 1;
    return -1;
}

std::pair<CloudProvider, bool> SettingsWindow::UsageSlotProvider(int slot) noexcept {
    switch (slot) {
        case 0:  return {CloudProvider::Volcengine, false};
        case 1:  return {CloudProvider::Aliyun, false};
        case 2:  return {CloudProvider::Volcengine, true};
        default: return {CloudProvider::Aliyun, true};
    }
}

void SettingsWindow::ReadStartupSetting() {
    try {
        startupEnabled_ = StartupRegistration::IsConfigured();
        startupStatus_.clear();
    } catch (const std::exception& ex) {
        startupStatus_ = L"无法读取开机自启设置。" + ToWide(ex.what());
    }
}

bool SettingsWindow::EnsureWindow() {
    if (hwnd_ && IsWindow(hwnd_)) return true;

    static bool registered = false;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &SettingsWindow::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_LUQRI_APP));
        wc.hIconSm = wc.hIcon;
        wc.lpszClassName = kSettingsWndClass;
        RegisterClassExW(&wc);
        registered = true;
    }

    palette_ = ThemePalette::Detect();

    POINT pt{};
    GetCursorPos(&pt);
    RECT work = GetMonitorWorkArea(pt);
    float scale = GetWindowDpiScale(nullptr);
    int w = static_cast<int>(std::lround(winWidthDip_ * scale));
    int h = static_cast<int>(std::lround(winHeightDip_ * scale));
    int x = work.left + ((work.right - work.left) - w) / 2;
    int y = work.top + ((work.bottom - work.top) - h) / 2;

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        kSettingsWndClass,
        L"Luqri 设置",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        x, y, w, h,
        nullptr, nullptr, hInst, this);

    if (!hwnd_) return false;

    ApplyThemeAndBackdrop();
    renderer_.Attach(hwnd_, true);
    tooltip_.Init(hwnd_);

    RECT cli{};
    GetClientRect(hwnd_, &cli);
    float actualScale = GetWindowDpiScale(hwnd_);
    winWidthDip_ = static_cast<float>(cli.right - cli.left) / actualScale;
    winHeightDip_ = static_cast<float>(cli.bottom - cli.top) / actualScale;

    // Force frame recalculation for custom WM_NCCALCSIZE borderless window
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    BuildLayout();
    return true;
}

void SettingsWindow::ApplyThemeAndBackdrop() {
    if (!hwnd_) return;
    frostedActive_ = EnableDwmFrostedBackdrop(hwnd_, palette_.dark, -1);
}

void SettingsWindow::Present(std::optional<Section> jumpTo) {
    bool wasVisible = IsVisible();
    if (!expandedSupplierId_.empty() && editorDirty_) {
        SyncCurrentDraft();
    }

    preferences_ = Preferences::Load();
    ReadStartupSetting();

    if (!EnsureWindow()) return;

    ThemePalette latest = ThemePalette::Detect();
    if (latest.dark != palette_.dark) {
        palette_ = latest;
        ApplyThemeAndBackdrop();
    }

    if (!expandedSupplierId_.empty()) {
        if (const auto* sup = preferences_.FindSupplier(expandedSupplierId_)) {
            if (!wasVisible) {
                LoadEditorForSupplier(*sup);
            }
        } else {
            drafts_.erase(expandedSupplierId_);
            expandedSupplierId_.clear();
            editorDirty_ = false;
            focusedField_ = -1;
        }
    }

    BuildLayout();

    if (jumpTo.has_value()) {
        ScrollToSection(*jumpTo, false);
    }

    if (IsIconic(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
    } else {
        ShowWindow(hwnd_, SW_SHOW);
    }
    SetForegroundWindow(hwnd_);

    RefreshVisibleUsageRings();
}

void SettingsWindow::Dismiss() {
    if (!expandedSupplierId_.empty() && editorDirty_) {
        SyncCurrentDraft();
    }
    CancelShortcutRecording(true);
    PopupMenu::DismissActive();
    tooltip_.Hide();
    focusedField_ = -1;

    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (timerRunning_) {
        KillTimer(hwnd_, kTimerUiAnim);
        timerRunning_ = false;
    }
    ShowWindow(hwnd_, SW_HIDE);
    PostMessageW(hwnd_, WM_APP_DESTROY_SELF, 0, 0);
}

void SettingsWindow::Destroy() noexcept {
    CancelShortcutRecording(false);
    PopupMenu::DismissActive();
    for (auto& st : usageSlots_) {
        ++st.version;
        st.loading = false;
    }

    if (hwnd_ && IsWindow(hwnd_)) {
        if (timerRunning_) {
            KillTimer(hwnd_, kTimerUiAnim);
            timerRunning_ = false;
        }
        KillTimer(hwnd_, kTimerShortcutCommit);
        renderer_.Detach();
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
}

void SettingsWindow::UpdateUnavailableShortcuts(std::vector<Command> unavailable) {
    unavailableCommands_ = std::move(unavailable);
    if (IsVisible()) {
        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void SettingsWindow::SaveAndNotify() {
    try {
        preferences_.Save();
    } catch (const std::exception& ex) {
        std::wstring err = L"无法保存设置。" + ToWide(ex.what());
        MessageBoxW(hwnd_, err.c_str(), L"Luqri 设置", MB_OK | MB_ICONERROR);
        return;
    }
    if (onPreferencesChanged_) {
        onPreferencesChanged_(preferences_);
    }
}

void SettingsWindow::BuildLayout() {
    LayoutOrPaint(false);
}

void SettingsWindow::LayoutOrPaint(bool paint) {
    uint64_t now = TickMs();
    if (!paint) {
        hitRegions_.clear();
        hitRegions_.reserve(64);
    }
    int paintHitCursor = 0;

    auto registerHit = [&](ControlKind kind, D2D1_RECT_F rc, bool scrollable,
                           int index = 0, std::string strId = {},
                           std::wstring url = {}, std::wstring tip = {}) -> bool {
        if (!paint) {
            int idx = static_cast<int>(hitRegions_.size());
            HitRegion hr;
            hr.kind = kind;
            hr.rect = rc;
            hr.scrollable = scrollable;
            hr.index = index;
            hr.strId = std::move(strId);
            hr.url = std::move(url);
            hr.tooltip = std::move(tip);
            hitRegions_.push_back(std::move(hr));
            return idx == hoveredHit_;
        } else {
            int idx = paintHitCursor++;
            return idx == hoveredHit_;
        }
    };

    const float W = std::max(kMinWinWidthDip, winWidthDip_);
    const float H = std::max(kMinWinHeightDip, winHeightDip_);

    // ==================== 1. LEFT FROSTED-GLASS SIDEBAR ====================
    if (paint) {
        renderer_.Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        renderer_.SetClearTypeText(!frostedActive_);
        D2D1_RECT_F sideRc = D2D1::RectF(0.0f, 0.0f, kSidebarWidthDip, H);
        renderer_.FillRect(sideRc, frostedActive_ ? palette_.sidebarTint : palette_.sidebarFallback);

        D2D1_RECT_F rightBgRc = D2D1::RectF(kSidebarWidthDip, 0.0f, W, H);
        renderer_.FillRect(rightBgRc, palette_.surface);
        renderer_.DrawLine(kSidebarWidthDip, 0.0f, kSidebarWidthDip, H, palette_.sidebarBorder, 1.0f);

        D2D1_RECT_F logoRc = D2D1::RectF(18.0f, 20.0f, 40.0f, 42.0f);
        renderer_.DrawAppIcon(logoRc);
        renderer_.DrawTextStr(L"Luqri",
                              D2D1::RectF(48.0f, 17.0f, 100.0f, 45.0f),
                              15.5f, palette_.ink, DWRITE_FONT_WEIGHT_BOLD);

        D2D1_RECT_F badgeRc = D2D1::RectF(96.0f, 22.5f, 132.0f, 40.5f);
        renderer_.FillRounded(badgeRc, 4.5f, palette_.badgeFill);
        renderer_.DrawTextStr(L"设置", badgeRc, 11.0f, palette_.muted,
                              DWRITE_FONT_WEIGHT_SEMI_BOLD,
                              DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    float navY = 62.0f;
    for (const auto& nav : kNavEntries) {
        D2D1_RECT_F pillRc = D2D1::RectF(10.0f, navY, kSidebarWidthDip - 10.0f, navY + 36.0f);
        bool hov = registerHit(ControlKind::NavPill, pillRc, false, static_cast<int>(nav.section));
        bool active = (activeSection_ == nav.section);

        if (paint) {
            if (active) {
                renderer_.FillRounded(pillRc, 8.0f, palette_.navActive);
            } else if (hov) {
                renderer_.FillRounded(pillRc, 8.0f, palette_.navHover);
            }

            D2D1_COLOR_F fg = active ? palette_.ink : (hov ? palette_.ink : palette_.muted);
            D2D1_RECT_F icRc = D2D1::RectF(pillRc.left + 12.0f, pillRc.top + 10.0f,
                                           pillRc.left + 28.0f, pillRc.top + 26.0f);
            renderer_.DrawSvg(nav.iconResId, icRc, fg, active ? 1.85f : 1.65f);

            renderer_.DrawTextStr(nav.title,
                                  D2D1::RectF(icRc.right + 10.0f, pillRc.top,
                                              pillRc.right - 10.0f, pillRc.bottom),
                                  13.2f, fg,
                                  active ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL);
        }
        navY += 40.0f;
    }

    if (paint) {
        renderer_.DrawTextStr(L"v" LUQRI_VERSION_WSTR,
                              D2D1::RectF(18.0f, H - 36.0f, kSidebarWidthDip - 14.0f, H - 14.0f),
                              11.5f, WithAlpha(palette_.muted, 0.8f));
        // Switch to crisp ClearType subpixel AA on the opaque right pane
        renderer_.SetClearTypeText(true);
    }

    // ==================== 2. TOP-RIGHT CAPTION BUTTONS ====================
    float capBtnW = 44.0f;
    float capBtnH = 32.0f;
    D2D1_RECT_F closeRc = D2D1::RectF(W - capBtnW, 0.0f, W, capBtnH);
    D2D1_RECT_F maxRc   = D2D1::RectF(closeRc.left - capBtnW, 0.0f, closeRc.left, capBtnH);
    D2D1_RECT_F minRc   = D2D1::RectF(maxRc.left - capBtnW, 0.0f, maxRc.left, capBtnH);

    bool minHov   = registerHit(ControlKind::WinMinimize, minRc, false, 0, {}, {}, L"最小化");
    bool maxHov   = registerHit(ControlKind::WinMaximize, maxRc, false, 0, {}, {},
                                (hwnd_ && IsZoomed(hwnd_)) ? L"还原" : L"最大化");
    bool closeHov = registerHit(ControlKind::WinClose, closeRc, false, 0, {}, {}, L"关闭");

    // ==================== 3. CONTINUOUS SCROLLABLE RIGHT PANE ====================
    D2D1_RECT_F viewport = D2D1::RectF(kSidebarWidthDip, kCaptionHeightDip, W, H);
    float paneW = W - kSidebarWidthDip;
    float colW = std::min(kMaxContentWidth, std::max(380.0f, paneW - kContentPadXDip * 2.0f));
    float colLeft = kSidebarWidthDip + std::max(kContentPadXDip, (paneW - colW) * 0.5f);
    float colRight = colLeft + colW;

    auto toScreenY = [&](D2D1_RECT_F r) {
        r.top -= scrollOffset_;
        r.bottom -= scrollOffset_;
        return r;
    };

    if (paint) {
        renderer_.PushAxisAlignedClip(viewport);
    }

    auto drawSectionTitle = [&](Section sec, float& y, const wchar_t* title, const wchar_t* subtitle = nullptr) {
        sectionTopY_[static_cast<size_t>(sec)] = std::max(0.0f, y - (kCaptionHeightDip + 8.0f));
        if (paint) {
            D2D1_RECT_F tr = toScreenY(D2D1::RectF(colLeft + 2.0f, y, colRight, y + 24.0f));
            renderer_.DrawTextStr(title, tr, 15.5f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        }
        y += 26.0f;
        if (subtitle && subtitle[0] != L'\0') {
            if (paint) {
                D2D1_RECT_F sr = toScreenY(D2D1::RectF(colLeft + 2.0f, y, colRight, y + 18.0f));
                renderer_.DrawTextStr(subtitle, sr, 12.0f, palette_.muted);
            }
            y += 22.0f;
        } else {
            y += 6.0f;
        }
    };

    auto drawComboBox = [&](const D2D1_RECT_F& contentRc, std::wstring_view label, bool hovered) {
        if (!paint) return;
        D2D1_RECT_F rc = toScreenY(contentRc);
        renderer_.FillRounded(rc, 6.0f, hovered ? palette_.hover : palette_.surface);
        renderer_.StrokeRounded(rc, 6.0f, palette_.line, 1.0f);
        renderer_.DrawTextStr(label,
                              D2D1::RectF(rc.left + 10.0f, rc.top, rc.right - 26.0f, rc.bottom),
                              12.8f, palette_.ink, DWRITE_FONT_WEIGHT_NORMAL,
                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        D2D1_RECT_F chRc = D2D1::RectF(rc.right - 22.0f, rc.top + 8.0f, rc.right - 8.0f, rc.bottom - 8.0f);
        renderer_.DrawSvg(IDR_SVG_CHEVRON_DOWN, chRc, palette_.muted, 1.75f);
    };

    auto drawPillButton = [&](const D2D1_RECT_F& contentRc, std::wstring_view label,
                              bool hovered, bool primary = false, bool danger = false, int leadSvg = 0) {
        if (!paint) return;
        D2D1_RECT_F rc = toScreenY(contentRc);
        D2D1_COLOR_F fill = primary
            ? (hovered ? WithAlpha(palette_.accent, 0.88f) : palette_.accent)
            : (hovered ? palette_.hover : palette_.buttonFill);
        D2D1_COLOR_F fg = primary ? ColorFromHex(0xFFFFFF) : (danger ? palette_.danger : palette_.ink);
        renderer_.FillRounded(rc, 6.0f, fill);
        if (!primary) {
            renderer_.StrokeRounded(rc, 6.0f, palette_.line, 1.0f);
        }
        if (leadSvg != 0) {
            float iconSz = 14.0f;
            D2D1_SIZE_F tsz = renderer_.MeasureText(label, 200.0f, 12.5f, DWRITE_FONT_WEIGHT_MEDIUM, false);
            float totalW = iconSz + 5.0f + tsz.width;
            float startX = (rc.left + rc.right - totalW) * 0.5f;
            float midY = (rc.top + rc.bottom) * 0.5f;
            renderer_.DrawSvg(leadSvg,
                              D2D1::RectF(startX, midY - iconSz * 0.5f, startX + iconSz, midY + iconSz * 0.5f),
                              fg, 1.8f);
            renderer_.DrawTextStr(label,
                                  D2D1::RectF(startX + iconSz + 5.0f, rc.top, rc.right - 6.0f, rc.bottom),
                                  12.5f, fg, DWRITE_FONT_WEIGHT_MEDIUM);
        } else {
            renderer_.DrawTextStr(label, rc, 12.5f, fg,
                                  primary ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_MEDIUM,
                                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    };

    auto measureLinkChipWidth = [&](std::wstring_view text) -> float {
        D2D1_SIZE_F sz = renderer_.MeasureText(text, 220.0f, 11.8f, DWRITE_FONT_WEIGHT_NORMAL, false);
        return sz.width + 10.0f;
    };

    auto drawLinkChip = [&](float& cursorX, float topY, std::wstring_view text, const std::wstring& url) {
        float w = measureLinkChipWidth(text);
        D2D1_RECT_F rc = D2D1::RectF(cursorX, topY, cursorX + w, topY + 22.0f);
        bool hov = registerHit(ControlKind::UrlLink, rc, true, 0, {}, url, url);
        if (paint) {
            D2D1_RECT_F sRc = toScreenY(rc);
            if (hov) renderer_.FillRounded(sRc, 4.0f, WithAlpha(palette_.accent, 0.12f));
            renderer_.DrawTextStr(text, sRc, 11.8f, palette_.accent,
                                  DWRITE_FONT_WEIGHT_MEDIUM,
                                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        cursorX += w + 2.0f;
    };

    auto countConsoleLinkRows = [&](SupplierKind kind, float startX, float maxRight) -> int {
        const auto& links = (kind == SupplierKind::Volcengine) ? kVolcConsoleLinks : kAliConsoleLinks;
        float lx = startX;
        int rows = 1;
        for (const auto& lk : links) {
            float w = measureLinkChipWidth(lk.label);
            if (lx > startX && lx + w > maxRight) {
                ++rows;
                lx = startX;
            }
            lx += w + 2.0f;
        }
        return rows;
    };

    auto drawUsageRingWidget = [&](float centerX, float centerY, CloudProvider provider, bool ocr) {
        int slot = UsageSlotIndex(provider, ocr);
        if (slot < 0) return;

        D2D1_RECT_F hitRc = D2D1::RectF(centerX - 13.0f, centerY - 13.0f, centerX + 13.0f, centerY + 13.0f);
        std::wstring tip = FormatUsageTooltip(provider, ocr);
        registerHit(ControlKind::UsageRingHover, hitRc, true, slot, {}, {}, std::move(tip));

        if (paint) {
            bool hasCreds = Preferences::HasStoredCredentials(provider);
            const auto& st = usageSlots_[static_cast<size_t>(slot)];
            double frac = (hasCreds && st.used.has_value() && st.limit > 0.0)
                              ? std::clamp(*st.used / st.limit, 0.0, 1.0)
                              : 0.0;
            D2D1_COLOR_F arcCol = (hasCreds && !st.error.empty() && !st.used.has_value())
                                      ? palette_.danger
                                      : (frac >= 0.85 ? ColorFromHex(0xE67E22) : palette_.accent);
            D2D1_COLOR_F trackCol = WithAlpha(palette_.line, palette_.dark ? 0.8f : 0.9f);
            renderer_.DrawUsageRing(centerX, centerY - scrollOffset_, 8.0f, 2.3f, frac, trackCol, arcCol);
        }
    };

    float y = kCaptionHeightDip + 8.0f;

    // -------------------- SECTION 1: 翻译服务 --------------------
    drawSectionTitle(Section::Translation, y, L"翻译服务");

    // Language card (2 rows: source & target)
    {
        D2D1_RECT_F langCard = D2D1::RectF(colLeft, y, colRight, y + kRowHeightDip * 2.0f);
        if (paint) {
            D2D1_RECT_F sc = toScreenY(langCard);
            renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
            renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);
            renderer_.DrawLine(sc.left + 14.0f, sc.top + kRowHeightDip,
                               sc.right - 14.0f, sc.top + kRowHeightDip, palette_.line, 1.0f);

            renderer_.DrawTextStr(L"原文语言",
                                  D2D1::RectF(sc.left + 16.0f, sc.top, sc.left + 180.0f, sc.top + kRowHeightDip),
                                  13.5f, palette_.ink);
            renderer_.DrawTextStr(L"译文语言",
                                  D2D1::RectF(sc.left + 16.0f, sc.top + kRowHeightDip,
                                              sc.left + 180.0f, sc.bottom),
                                  13.5f, palette_.ink);
        }

        const TranslationLanguage* srcLang = preferences_.source.empty()
                                                 ? nullptr
                                                 : TranslationLanguage::Find(preferences_.source);
        std::wstring srcLabel = srcLang ? ToWide(srcLang->title) : L"自动检测";
        D2D1_RECT_F srcCombo = D2D1::RectF(colRight - 186.0f, y + 8.0f, colRight - 14.0f, y + 38.0f);
        bool srcHov = registerHit(ControlKind::SourceLangCombo, srcCombo, true);
        drawComboBox(srcCombo, srcLabel, srcHov);

        const TranslationLanguage* dstLang = preferences_.target.empty()
                                                 ? nullptr
                                                 : TranslationLanguage::Find(preferences_.target);
        std::wstring dstLabel = dstLang ? ToWide(dstLang->title) : L"自动选择 (中英互译)";
        D2D1_RECT_F dstCombo = D2D1::RectF(colRight - 186.0f, y + kRowHeightDip + 8.0f,
                                           colRight - 14.0f, y + kRowHeightDip + 38.0f);
        bool dstHov = registerHit(ControlKind::TargetLangCombo, dstCombo, true);
        drawComboBox(dstCombo, dstLabel, dstHov);

        y = langCard.bottom + 12.0f;
    }

    // Dynamic translation suppliers card (ONLY added suppliers!)
    {
        if (preferences_.suppliers.empty()) {
            D2D1_RECT_F emptyCard = D2D1::RectF(colLeft, y, colRight, y + 52.0f);
            if (paint) {
                D2D1_RECT_F sc = toScreenY(emptyCard);
                renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
                renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);
                renderer_.DrawTextStr(L"尚未添加任何翻译供应商",
                                      D2D1::RectF(sc.left + 16.0f, sc.top, sc.right - 120.0f, sc.bottom),
                                      13.2f, palette_.muted);
            }
            D2D1_RECT_F jumpBtn = D2D1::RectF(colRight - 108.0f, y + 11.0f, colRight - 14.0f, y + 41.0f);
            bool jHov = registerHit(ControlKind::JumpToSuppliers, jumpBtn, true);
            drawPillButton(jumpBtn, L"添加供应商…", jHov);
            y = emptyCard.bottom;
        } else {
            float cardH = static_cast<float>(preferences_.suppliers.size()) * kRowHeightDip;
            D2D1_RECT_F supCard = D2D1::RectF(colLeft, y, colRight, y + cardH);
            if (paint) {
                D2D1_RECT_F sc = toScreenY(supCard);
                renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
                renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);
            }

            float ry = y;
            for (size_t i = 0; i < preferences_.suppliers.size(); ++i) {
                const auto& sup = preferences_.suppliers[i];
                if (paint && i > 0) {
                    renderer_.DrawLine(colLeft + 14.0f, ry - scrollOffset_,
                                       colRight - 14.0f, ry - scrollOffset_, palette_.line, 1.0f);
                }

                if (paint) {
                    D2D1_RECT_F icRc = toScreenY(D2D1::RectF(colLeft + 16.0f, ry + 15.0f,
                                                             colLeft + 32.0f, ry + 31.0f));
                    renderer_.DrawSvg(sup.IconResourceId(), icRc, palette_.muted, 1.7f);
                }

                std::wstring dispName = ToWide(sup.DisplayName());
                D2D1_SIZE_F nameSz = renderer_.MeasureText(dispName, 220.0f, 13.5f,
                                                           DWRITE_FONT_WEIGHT_MEDIUM, false);
                if (paint) {
                    D2D1_RECT_F nr = toScreenY(D2D1::RectF(colLeft + 40.0f, ry,
                                                           colLeft + 44.0f + nameSz.width, ry + kRowHeightDip));
                    renderer_.DrawTextStr(dispName, nr, 13.5f, palette_.ink, DWRITE_FONT_WEIGHT_MEDIUM,
                                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                }

                bool enabled = preferences_.UsesTranslation(sup.id);
                float linkX = colLeft + 48.0f + nameSz.width;
                if (sup.kind == SupplierKind::Volcengine) {
                    drawLinkChip(linkX, ry + 12.0f, L"开通", L"https://console.volcengine.com/translate");
                    drawLinkChip(linkX, ry + 12.0f, L"计费",
                                 L"https://docs.volcengine.com/docs/machine-translation/product-billing");
                    if (enabled) {
                        drawUsageRingWidget(colRight - 54.0f, ry + kRowHeightDip * 0.5f,
                                            CloudProvider::Volcengine, false);
                    }
                } else if (sup.kind == SupplierKind::Aliyun) {
                    drawLinkChip(linkX, ry + 12.0f, L"开通", L"https://mt.console.aliyun.com/service");
                    drawLinkChip(linkX, ry + 12.0f, L"计费",
                                 L"https://help.aliyun.com/zh/machine-translation/product-overview/pricing-of-machine-translation-general-purpose-edition");
                    if (enabled) {
                        drawUsageRingWidget(colRight - 54.0f, ry + kRowHeightDip * 0.5f,
                                            CloudProvider::Aliyun, false);
                    }
                } else if (paint && !sup.model.empty()) {
                    D2D1_RECT_F mr = toScreenY(D2D1::RectF(linkX + 2.0f, ry,
                                                           colRight - 52.0f, ry + kRowHeightDip));
                    renderer_.DrawTextStr(ToWide(sup.model), mr, 11.8f, palette_.muted,
                                          DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                }

                D2D1_RECT_F cbHit = D2D1::RectF(colRight - 38.0f, ry + 9.0f, colRight - 10.0f, ry + 37.0f);
                bool cbHov = registerHit(ControlKind::TransSupplierToggle, cbHit, true, 0, sup.id);
                if (paint) {
                    D2D1_RECT_F boxRc = toScreenY(D2D1::RectF(colRight - 33.0f, ry + 14.0f,
                                                              colRight - 15.0f, ry + 32.0f));
                    renderer_.DrawCheckbox(boxRc, enabled, cbHov, false, palette_);
                }
                ry += kRowHeightDip;
            }
            y = supCard.bottom;
        }
    }

    y += 28.0f;

    // -------------------- SECTION 2: OCR 服务 --------------------
    drawSectionTitle(Section::Ocr, y, L"OCR 服务");
    {
        auto ocrProviders = preferences_.AvailableOcrProviders();
        if (ocrProviders.empty()) {
            D2D1_RECT_F ocrEmpty = D2D1::RectF(colLeft, y, colRight, y + 52.0f);
            if (paint) {
                D2D1_RECT_F sc = toScreenY(ocrEmpty);
                renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
                renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);
                renderer_.DrawTextStr(L"需在「供应商」中添加火山引擎或阿里云以启用 OCR",
                                      D2D1::RectF(sc.left + 16.0f, sc.top, sc.right - 98.0f, sc.bottom),
                                      13.0f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
            }
            D2D1_RECT_F jumpBtn = D2D1::RectF(colRight - 90.0f, y + 11.0f, colRight - 14.0f, y + 41.0f);
            bool jHov = registerHit(ControlKind::JumpToSuppliers, jumpBtn, true);
            drawPillButton(jumpBtn, L"去添加…", jHov);
            y = ocrEmpty.bottom;
        } else {
            CloudProvider activeOcr = preferences_.ActiveOcrProvider().value_or(ocrProviders.front());
            D2D1_RECT_F ocrCard = D2D1::RectF(colLeft, y, colRight, y + kRowHeightDip);
            if (paint) {
                D2D1_RECT_F sc = toScreenY(ocrCard);
                renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
                renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);
                renderer_.DrawTextStr(L"识别服务",
                                      D2D1::RectF(sc.left + 16.0f, sc.top, sc.left + 90.0f, sc.bottom),
                                      13.5f, palette_.ink);
            }

            float lx = colLeft + 86.0f;
            if (activeOcr == CloudProvider::Volcengine) {
                drawLinkChip(lx, y + 12.0f, L"开通", L"https://console.volcengine.com/ai/ability/info/78");
                drawLinkChip(lx, y + 12.0f, L"计费",
                             L"https://docs.volcengine.com/docs/large-model-of-image-generation/ability-to-introduce-1");
            } else {
                drawLinkChip(lx, y + 12.0f, L"开通", L"https://ocr.console.aliyun.com/overview");
                drawLinkChip(lx, y + 12.0f, L"计费",
                             L"https://help.aliyun.com/zh/ocr/product-overview/pay-as-you-go");
            }

            D2D1_RECT_F ocrCombo = D2D1::RectF(colRight - 166.0f, y + 8.0f, colRight - 14.0f, y + 38.0f);
            drawUsageRingWidget(ocrCombo.left - 18.0f, y + kRowHeightDip * 0.5f, activeOcr, true);

            bool cHov = registerHit(ControlKind::OcrProviderCombo, ocrCombo, true);
            drawComboBox(ocrCombo, ToWide(CloudProviderName(activeOcr)), cHov);
            y = ocrCard.bottom;
        }
    }

    y += 28.0f;

    // -------------------- SECTION 3: 供应商 (添加制 + 行内展开编辑) --------------------
    drawSectionTitle(Section::Suppliers, y, L"供应商", L"默认内置 bilibili，点击供应商条目可展开编辑，支持按需添加多个通道");
    {
        float cardTop = y;
        float rowCursor = y;
        const float edLeftBase = colLeft + 18.0f;
        const float edRightBase = colRight - 18.0f;
        const float labelWBase = 92.0f;
        const float fieldLeftBase = edLeftBase + labelWBase;

        float totalRowsH = 0.0f;
        for (const auto& sup : preferences_.suppliers) {
            totalRowsH += kRowHeightDip;
            if (sup.id == expandedSupplierId_) {
                if (sup.IsOpenAiLike()) {
                    totalRowsH += 276.0f;
                } else if (sup.HasQuota()) {
                    int linkRows = countConsoleLinkRows(sup.kind, fieldLeftBase, edRightBase);
                    totalRowsH += 164.0f + static_cast<float>(linkRows - 1) * 24.0f;
                } else {
                    totalRowsH += 82.0f;
                }
            }
        }
        float addRowH = 44.0f;
        D2D1_RECT_F supMgmtCard = D2D1::RectF(colLeft, cardTop, colRight, cardTop + totalRowsH + addRowH);
        if (paint) {
            D2D1_RECT_F sc = toScreenY(supMgmtCard);
            renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
            renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);
        }

        bool caretVisible = (((now - caretBlinkResetTick_) / 530ULL) % 2ULL) == 0ULL;

        for (size_t i = 0; i < preferences_.suppliers.size(); ++i) {
            const auto& sup = preferences_.suppliers[i];
            bool expanded = (sup.id == expandedSupplierId_);

            if (paint && i > 0) {
                renderer_.DrawLine(colLeft + 14.0f, rowCursor - scrollOffset_,
                                   colRight - 14.0f, rowCursor - scrollOffset_, palette_.line, 1.0f);
            }

            D2D1_RECT_F hdrRc = D2D1::RectF(colLeft, rowCursor, colRight, rowCursor + kRowHeightDip);
            bool hdrHov = registerHit(ControlKind::SupplierRowHeader, hdrRc, true, 0, sup.id);

            if (paint) {
                D2D1_RECT_F sh = toScreenY(hdrRc);
                if (hdrHov) {
                    renderer_.FillRounded(D2D1::RectF(sh.left + 3.0f, sh.top + 3.0f,
                                                      sh.right - 3.0f, sh.bottom - 3.0f),
                                          7.0f, WithAlpha(palette_.hover, 0.55f));
                }

                D2D1_RECT_F icRc = D2D1::RectF(sh.left + 16.0f, sh.top + 15.0f,
                                               sh.left + 32.0f, sh.top + 31.0f);
                renderer_.DrawSvg(sup.IconResourceId(), icRc,
                                  expanded ? palette_.accent : palette_.muted, 1.75f);

                std::wstring title = ToWide(sup.DisplayName());
                D2D1_SIZE_F tsz = renderer_.MeasureText(title, 240.0f, 13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
                renderer_.DrawTextStr(title,
                                      D2D1::RectF(sh.left + 40.0f, sh.top, sh.left + 44.0f + tsz.width, sh.bottom),
                                      13.5f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

                std::wstring tag;
                if (sup.kind == SupplierKind::Bilibili) {
                    tag = L"默认 · 免 Key";
                } else if (sup.kind == SupplierKind::Google || sup.kind == SupplierKind::Edge) {
                    tag = L"免 Key 网页通道";
                } else if (sup.kind == SupplierKind::OpenAiCompatible) {
                    bool hasKey = Preferences::ReadSupplierApiKey(sup.id).has_value();
                    tag = hasKey ? L"OpenAI 兼容 · 已设密钥"
                                 : (sup.allowKeyless ? L"OpenAI 兼容 · 免 Key" : L"OpenAI 兼容 · 待配密钥");
                } else if (auto mp = sup.MeteredProvider()) {
                    tag = Preferences::HasStoredCredentials(*mp) ? L"翻译 + OCR · 已配置密钥" : L"翻译 + OCR · 待配置密钥";
                }

                renderer_.DrawTextStr(tag,
                                      D2D1::RectF(sh.left + 52.0f + tsz.width, sh.top,
                                                  sh.right - 38.0f, sh.bottom),
                                      11.8f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

                D2D1_RECT_F chRc = D2D1::RectF(sh.right - 30.0f, sh.top + 15.0f,
                                               sh.right - 14.0f, sh.top + 31.0f);
                renderer_.DrawSvg(expanded ? IDR_SVG_CHEVRON_DOWN : IDR_SVG_CHEVRON_RIGHT,
                                  chRc, palette_.muted, 1.75f);
            }

            rowCursor += kRowHeightDip;

            // Inline expanded editor
            if (expanded) {
                float edLeft = edLeftBase;
                float edRight = edRightBase;
                float fieldLeft = fieldLeftBase;

                auto layoutFieldRow = [&](int fieldIdx, float topY, const wchar_t* label, bool withClipBtns) {
                    float rightEdge = withClipBtns ? (edRight - 64.0f) : edRight;
                    D2D1_RECT_F fRc = D2D1::RectF(fieldLeft, topY, rightEdge, topY + 30.0f);
                    registerHit(ControlKind::EditorTextField, fRc, true, fieldIdx);

                    D2D1_RECT_F screenFieldRc = toScreenY(fRc);
                    editorFields_[static_cast<size_t>(fieldIdx)].bounds = screenFieldRc;

                    if (paint) {
                        renderer_.DrawTextStr(label,
                                              toScreenY(D2D1::RectF(edLeft, topY, fieldLeft - 6.0f, topY + 30.0f)),
                                              12.5f, palette_.muted);
                        editorFields_[static_cast<size_t>(fieldIdx)].Draw(
                            renderer_, palette_, focusedField_ == fieldIdx, caretVisible);
                    }

                    if (withClipBtns) {
                        D2D1_RECT_F cpRc = D2D1::RectF(rightEdge + 4.0f, topY + 1.0f, rightEdge + 32.0f, topY + 29.0f);
                        D2D1_RECT_F psRc = D2D1::RectF(rightEdge + 36.0f, topY + 1.0f, rightEdge + 64.0f, topY + 29.0f);
                        bool cpHov = registerHit(ControlKind::EditorFieldCopy, cpRc, true, fieldIdx, {}, {}, L"复制");
                        bool psHov = registerHit(ControlKind::EditorFieldPaste, psRc, true, fieldIdx, {}, {}, L"粘贴");
                        if (paint) {
                            auto drawIconMini = [&](D2D1_RECT_F r, int svg, bool hov) {
                                D2D1_RECT_F sr = toScreenY(r);
                                renderer_.FillRounded(sr, 5.0f, hov ? palette_.hover : palette_.surface);
                                renderer_.StrokeRounded(sr, 5.0f, palette_.line, 1.0f);
                                renderer_.DrawSvg(svg,
                                                  D2D1::RectF(sr.left + 6.5f, sr.top + 6.5f,
                                                              sr.right - 6.5f, sr.bottom - 6.5f),
                                                  hov ? palette_.ink : palette_.muted, 1.7f);
                            };
                            drawIconMini(cpRc, IDR_SVG_COPY, cpHov);
                            drawIconMini(psRc, IDR_SVG_CLIPBOARD_PASTE, psHov);
                        }
                    }
                };

                float ey = rowCursor + 6.0f;
                if (sup.IsOpenAiLike()) {
                    layoutFieldRow(0, ey, L"显示名称", false); ey += 38.0f;
                    layoutFieldRow(1, ey, L"接口地址", false); ey += 38.0f;
                    layoutFieldRow(2, ey, L"模型名称", false); ey += 38.0f;
                    layoutFieldRow(3, ey, L"API Key", true);   ey += 38.0f;
                    layoutFieldRow(4, ey, L"User-Agent", false); ey += 38.0f;

                    D2D1_RECT_F klHit = D2D1::RectF(fieldLeft, ey, fieldLeft + 180.0f, ey + 26.0f);
                    bool klHov = registerHit(ControlKind::EditorAllowKeyless, klHit, true);
                    if (paint) {
                        D2D1_RECT_F boxRc = toScreenY(D2D1::RectF(fieldLeft, ey + 4.0f, fieldLeft + 18.0f, ey + 22.0f));
                        renderer_.DrawCheckbox(boxRc, editorAllowKeyless_, klHov, false, palette_);
                        renderer_.DrawTextStr(L"允许免 Key 请求（无密钥时不发送 Authorization 头）",
                                              toScreenY(D2D1::RectF(fieldLeft + 26.0f, ey, edRight, ey + 26.0f)),
                                              12.2f, palette_.ink);
                    }
                    ey += 34.0f;

                    D2D1_RECT_F delBtn = D2D1::RectF(edLeft, ey, edLeft + 84.0f, ey + 30.0f);
                    bool delHov = registerHit(ControlKind::EditorDeleteBtn, delBtn, true, 0, sup.id);
                    drawPillButton(delBtn, L"删除供应商", delHov, false, true);

                    D2D1_RECT_F saveBtn = D2D1::RectF(edRight - 84.0f, ey, edRight, ey + 30.0f);
                    bool saveHov = registerHit(ControlKind::EditorSaveBtn, saveBtn, true, 0, sup.id);
                    drawPillButton(saveBtn, L"保存配置", saveHov, true);

                    bool hasStoredKey = Preferences::ReadSupplierApiKey(sup.id).has_value();
                    float feedbackRight = saveBtn.left - 8.0f;
                    if (hasStoredKey) {
                        D2D1_RECT_F clrBtn = D2D1::RectF(saveBtn.left - 86.0f, ey, saveBtn.left - 8.0f, ey + 30.0f);
                        bool clrHov = registerHit(ControlKind::EditorClearKeyBtn, clrBtn, true, 0, sup.id);
                        drawPillButton(clrBtn, L"清除密钥", clrHov);
                        feedbackRight = clrBtn.left - 8.0f;
                    }

                    if (paint && !editorFeedback_.empty() && now < editorFeedbackUntilTick_) {
                        renderer_.DrawTextStr(editorFeedback_,
                                              toScreenY(D2D1::RectF(delBtn.right + 10.0f, ey,
                                                                    feedbackRight, ey + 30.0f)),
                                              12.0f, editorFeedbackIsError_ ? palette_.danger : palette_.accent,
                                              DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                    }

                    rowCursor += 276.0f;
                } else if (sup.HasQuota()) {
                    if (paint) {
                        renderer_.DrawTextStr(L"控制台快捷",
                                              toScreenY(D2D1::RectF(edLeft, ey, fieldLeft - 6.0f, ey + 24.0f)),
                                              12.2f, palette_.muted);
                    }

                    const auto& links = (sup.kind == SupplierKind::Volcengine) ? kVolcConsoleLinks : kAliConsoleLinks;
                    float lx = fieldLeft;
                    float linkY = ey + 1.0f;
                    int linkRows = 1;
                    for (const auto& lk : links) {
                        float w = measureLinkChipWidth(lk.label);
                        if (lx > fieldLeft && lx + w > edRight) {
                            ++linkRows;
                            lx = fieldLeft;
                            linkY += 24.0f;
                        }
                        drawLinkChip(lx, linkY, lk.label, lk.url);
                    }
                    ey += 32.0f + static_cast<float>(linkRows - 1) * 24.0f;

                    layoutFieldRow(0, ey, L"Access Key", true); ey += 38.0f;
                    layoutFieldRow(1, ey, L"Secret Key", true); ey += 42.0f;

                    D2D1_RECT_F delBtn = D2D1::RectF(edLeft, ey, edLeft + 84.0f, ey + 30.0f);
                    bool delHov = registerHit(ControlKind::EditorDeleteBtn, delBtn, true, 0, sup.id);
                    drawPillButton(delBtn, L"删除供应商", delHov, false, true);

                    D2D1_RECT_F saveBtn = D2D1::RectF(edRight - 84.0f, ey, edRight, ey + 30.0f);
                    bool saveHov = registerHit(ControlKind::EditorSaveBtn, saveBtn, true, 0, sup.id);
                    drawPillButton(saveBtn, L"保存密钥", saveHov, true);

                    float feedbackRight = saveBtn.left - 8.0f;
                    if (auto mp = sup.MeteredProvider(); mp && Preferences::HasStoredCredentials(*mp)) {
                        D2D1_RECT_F clrBtn = D2D1::RectF(saveBtn.left - 86.0f, ey, saveBtn.left - 8.0f, ey + 30.0f);
                        bool clrHov = registerHit(ControlKind::EditorClearKeyBtn, clrBtn, true, 0, sup.id);
                        drawPillButton(clrBtn, L"清空密钥", clrHov);
                        feedbackRight = clrBtn.left - 8.0f;
                    }

                    if (paint && !editorFeedback_.empty() && now < editorFeedbackUntilTick_) {
                        renderer_.DrawTextStr(editorFeedback_,
                                              toScreenY(D2D1::RectF(delBtn.right + 10.0f, ey,
                                                                    feedbackRight, ey + 30.0f)),
                                              12.0f, editorFeedbackIsError_ ? palette_.danger : palette_.accent,
                                              DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                    }

                    rowCursor += 164.0f + static_cast<float>(linkRows - 1) * 24.0f;
                } else {
                    if (paint) {
                        const wchar_t* desc = (sup.kind == SupplierKind::Google)
                            ? L"Google 免 Key 翻译通道（内置双节点自动容灾切换，开箱即用，无需填写 API 密钥）"
                            : L"Microsoft Edge 网页翻译通道（免 Key 直连多语种翻译接口，无需填写 API 密钥）";
                        renderer_.DrawTextStr(desc,
                                              toScreenY(D2D1::RectF(edLeft, ey, edRight, ey + 28.0f)),
                                              12.3f, palette_.muted);
                    }
                    ey += 34.0f;
                    D2D1_RECT_F delBtn = D2D1::RectF(edLeft, ey, edLeft + 84.0f, ey + 30.0f);
                    bool delHov = registerHit(ControlKind::EditorDeleteBtn, delBtn, true, 0, sup.id);
                    drawPillButton(delBtn, L"删除供应商", delHov, false, true);

                    rowCursor += 82.0f;
                }
            }
        }

        // Bottom "+ 添加供应商" row inside the Suppliers management card
        if (paint && !preferences_.suppliers.empty()) {
            renderer_.DrawLine(colLeft + 14.0f, rowCursor - scrollOffset_,
                               colRight - 14.0f, rowCursor - scrollOffset_, palette_.line, 1.0f);
        }
        D2D1_RECT_F addBtnRc = D2D1::RectF(colLeft + 12.0f, rowCursor + 7.0f, colLeft + 132.0f, rowCursor + 37.0f);
        bool addHov = registerHit(ControlKind::AddSupplierBtn, addBtnRc, true);
        drawPillButton(addBtnRc, L"添加供应商", addHov, false, false, IDR_SVG_PLUS);

        y = supMgmtCard.bottom;
    }

    y += 28.0f;

    // -------------------- SECTION 4: 快捷键 --------------------
    {
        sectionTopY_[static_cast<size_t>(Section::Shortcuts)] = std::max(0.0f, y - (kCaptionHeightDip + 8.0f));
        if (paint) {
            renderer_.DrawTextStr(L"快捷键",
                                  toScreenY(D2D1::RectF(colLeft + 2.0f, y, colRight - 96.0f, y + 26.0f)),
                                  15.5f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        }
        D2D1_RECT_F resetBtn = D2D1::RectF(colRight - 80.0f, y - 1.0f, colRight, y + 25.0f);
        bool rstHov = registerHit(ControlKind::RestoreShortcutsBtn, resetBtn, true);
        drawPillButton(resetBtn, L"恢复默认", rstHov);
        y += 32.0f;

        auto cmds = CommandInfo::All();
        D2D1_RECT_F scCard = D2D1::RectF(colLeft, y, colRight,
                                         y + static_cast<float>(cmds.size()) * kRowHeightDip);
        if (paint) {
            D2D1_RECT_F sRc = toScreenY(scCard);
            renderer_.FillRounded(sRc, kCardRadiusDip, palette_.settingsCard);
            renderer_.StrokeRounded(sRc, kCardRadiusDip, palette_.line, 1.0f);
        }

        float ry = y;
        for (size_t i = 0; i < cmds.size(); ++i) {
            const auto& cmd = cmds[i];
            if (paint && i > 0) {
                renderer_.DrawLine(colLeft + 14.0f, ry - scrollOffset_,
                                   colRight - 14.0f, ry - scrollOffset_, palette_.line, 1.0f);
            }

            bool isUnavailable = std::find(unavailableCommands_.begin(), unavailableCommands_.end(), cmd.id) !=
                                 unavailableCommands_.end();
            bool isRecording = (recordingCommand_.has_value() && *recordingCommand_ == cmd.id);

            if (paint) {
                std::wstring cTitle = ToWide(cmd.title);
                renderer_.DrawTextStr(cTitle,
                                      toScreenY(D2D1::RectF(colLeft + 16.0f, ry, colLeft + 140.0f, ry + kRowHeightDip)),
                                      13.5f, palette_.ink);
                if (isUnavailable) {
                    renderer_.DrawTextStr(L"冲突或已被占用",
                                          toScreenY(D2D1::RectF(colLeft + 122.0f, ry,
                                                                colRight - 186.0f, ry + kRowHeightDip)),
                                          11.8f, palette_.danger);
                }
            }

            D2D1_RECT_F recBtn = D2D1::RectF(colRight - 174.0f, ry + 8.0f, colRight - 14.0f, ry + 38.0f);
            bool recHov = registerHit(ControlKind::ShortcutRecordBtn, recBtn, true,
                                      static_cast<int>(cmd.id), {}, {},
                                      L"点击录制快捷键，按 Esc 取消，支持组合键、双击按键、多修饰键及鼠标中/侧键");

            if (paint) {
                D2D1_RECT_F sr = toScreenY(recBtn);
                renderer_.FillRounded(sr, 6.0f,
                                      isRecording ? WithAlpha(palette_.accent, palette_.dark ? 0.20f : 0.10f)
                                                  : (recHov ? palette_.hover : palette_.surface));
                renderer_.StrokeRounded(sr, 6.0f,
                                        isRecording ? palette_.accent
                                                    : (isUnavailable ? palette_.danger : palette_.line),
                                        isRecording ? 1.5f : 1.0f);

                std::wstring label;
                D2D1_COLOR_F labelCol = palette_.ink;
                if (isRecording) {
                    if (!recPromptOverride_.empty()) {
                        label = recPromptOverride_;
                    } else {
                        uint32_t held = CurrentHeldModifiers();
                        if (held != 0) {
                            label = ToWide(Shortcut::ModifierLabel(held)) + L"…";
                        } else {
                            label = L"按下快捷键或鼠标键…";
                        }
                    }
                    labelCol = palette_.accent;
                } else {
                    label = preferences_.Binding(cmd).ToWide();
                }

                renderer_.DrawTextStr(label, sr, isRecording ? 12.0f : 12.8f, labelCol,
                                      isRecording ? DWRITE_FONT_WEIGHT_MEDIUM : DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                      DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
            }

            ry += kRowHeightDip;
        }
        y = scCard.bottom;

        if (!shortcutStatus_.empty()) {
            D2D1_SIZE_F stSz = renderer_.MeasureText(shortcutStatus_, colW - 8.0f, 12.0f,
                                                     DWRITE_FONT_WEIGHT_NORMAL, true);
            float stH = std::max(18.0f, stSz.height + 4.0f);
            if (paint) {
                D2D1_RECT_F stRc = toScreenY(D2D1::RectF(colLeft + 4.0f, y + 6.0f, colRight - 4.0f, y + 6.0f + stH));
                renderer_.DrawTextStr(shortcutStatus_, stRc, 12.0f,
                                      shortcutStatusIsError_ ? palette_.danger : palette_.muted,
                                      DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                      false, true);
            }
            y += 6.0f + stH;
        }
    }

    y += 28.0f;

    // -------------------- SECTION 5: 权限与模式 --------------------
    drawSectionTitle(Section::Permissions, y, L"权限与模式");
    {
        float row1H = 54.0f;
        float row2H = 56.0f;
        D2D1_RECT_F permCard = D2D1::RectF(colLeft, y, colRight, y + row1H + row2H);
        if (paint) {
            D2D1_RECT_F sc = toScreenY(permCard);
            renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
            renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);
            renderer_.DrawLine(sc.left + 14.0f, sc.top + row1H,
                               sc.right - 14.0f, sc.top + row1H, palette_.line, 1.0f);

            renderer_.DrawTextStr(L"开机自启",
                                  D2D1::RectF(sc.left + 16.0f, sc.top + 7.0f, sc.left + 100.0f, sc.top + 28.0f),
                                  13.5f, palette_.ink, DWRITE_FONT_WEIGHT_MEDIUM);
            renderer_.DrawTextStr(L"登录 Windows 时自动在后台启动 Luqri 托盘服务",
                                  D2D1::RectF(sc.left + 16.0f, sc.top + 28.0f, sc.right - 56.0f, sc.top + 48.0f),
                                  11.8f, palette_.muted);

            float r2Top = sc.top + row1H;
            renderer_.DrawTextStr(L"轻量模式",
                                  D2D1::RectF(sc.left + 16.0f, r2Top + 8.0f, sc.left + 100.0f, r2Top + 29.0f),
                                  13.5f, palette_.ink, DWRITE_FONT_WEIGHT_MEDIUM);
            renderer_.DrawTextStr(L"关闭翻译浮窗后立即销毁窗口与渲染缓存，即用即销",
                                  D2D1::RectF(sc.left + 16.0f, r2Top + 29.0f, sc.right - 56.0f, r2Top + 50.0f),
                                  11.8f, palette_.muted);
        }

        float sysLinkX = colLeft + 84.0f;
        drawLinkChip(sysLinkX, y + 6.5f, L"系统管理…", L"ms-settings:startupapps");

        D2D1_RECT_F stHit = D2D1::RectF(colRight - 38.0f, y + 13.0f, colRight - 10.0f, y + 41.0f);
        bool stHov = registerHit(ControlKind::StartupToggle, stHit, true);
        if (paint) {
            renderer_.DrawCheckbox(toScreenY(D2D1::RectF(colRight - 33.0f, y + 18.0f,
                                                         colRight - 15.0f, y + 36.0f)),
                                   startupEnabled_, stHov, false, palette_);
        }

        float r2Y = y + row1H;
        D2D1_RECT_F lwHit = D2D1::RectF(colRight - 38.0f, r2Y + 14.0f, colRight - 10.0f, r2Y + 42.0f);
        bool lwHov = registerHit(ControlKind::LightweightToggle, lwHit, true);
        if (paint) {
            renderer_.DrawCheckbox(toScreenY(D2D1::RectF(colRight - 33.0f, r2Y + 19.0f,
                                                         colRight - 15.0f, r2Y + 37.0f)),
                                   preferences_.lightweightMode, lwHov, false, palette_);
        }

        y = permCard.bottom;

        if (!startupStatus_.empty()) {
            D2D1_SIZE_F stSz = renderer_.MeasureText(startupStatus_, colW - 8.0f, 12.0f,
                                                     DWRITE_FONT_WEIGHT_NORMAL, true);
            float stH = std::max(18.0f, stSz.height + 4.0f);
            if (paint) {
                D2D1_RECT_F stRc = toScreenY(D2D1::RectF(colLeft + 4.0f, y + 6.0f, colRight - 4.0f, y + 6.0f + stH));
                renderer_.DrawTextStr(startupStatus_, stRc, 12.0f, palette_.danger,
                                      DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                      false, true);
            }
            y += 6.0f + stH;
        }
    }

    y += 28.0f;

    // -------------------- SECTION 6: 关于 --------------------
    drawSectionTitle(Section::About, y, L"关于");
    {
        D2D1_RECT_F aboutCard = D2D1::RectF(colLeft, y, colRight, y + 124.0f);
        if (paint) {
            D2D1_RECT_F sc = toScreenY(aboutCard);
            renderer_.FillRounded(sc, kCardRadiusDip, palette_.settingsCard);
            renderer_.StrokeRounded(sc, kCardRadiusDip, palette_.line, 1.0f);

            D2D1_RECT_F iconRc = D2D1::RectF(sc.left + 18.0f, sc.top + 16.0f,
                                             sc.left + 60.0f, sc.top + 58.0f);
            renderer_.DrawAppIcon(iconRc);

            renderer_.DrawTextStr(L"Luqri  v" LUQRI_VERSION_WSTR,
                                  D2D1::RectF(sc.left + 74.0f, sc.top + 15.0f, sc.right - 20.0f, sc.top + 38.0f),
                                  15.0f, palette_.ink, DWRITE_FONT_WEIGHT_BOLD);

            renderer_.DrawTextStr(L"一款轻量级原生多平台识别翻译工具 · MIT License",
                                  D2D1::RectF(sc.left + 74.0f, sc.top + 38.0f, sc.right - 20.0f, sc.top + 58.0f),
                                  12.3f, palette_.muted);

            renderer_.DrawLine(sc.left + 14.0f, sc.top + 74.0f, sc.right - 14.0f, sc.top + 74.0f,
                               palette_.line, 1.0f);
        }

        float btnY = y + 84.0f;
        float bx = colLeft + 16.0f;
        auto addAboutBtn = [&](const wchar_t* label, const wchar_t* url) {
            D2D1_RECT_F bRc = D2D1::RectF(bx, btnY, bx + 92.0f, btnY + 28.0f);
            bool hov = registerHit(ControlKind::UrlLink, bRc, true, 0, {}, url, url);
            drawPillButton(bRc, label, hov);
            bx += 100.0f;
        };
        addAboutBtn(L"GitHub 仓库", L"https://github.com/TermiQue/luqri");
        addAboutBtn(L"版本发布",    L"https://github.com/TermiQue/luqri/releases");
        addAboutBtn(L"问题反馈",    L"https://github.com/TermiQue/luqri/issues");

        y = aboutCard.bottom;
    }

    y += 34.0f; // Bottom breathing room
    contentHeight_ = y - kCaptionHeightDip;

    float viewH = std::max(1.0f, H - kCaptionHeightDip);
    float maxScroll = std::max(0.0f, contentHeight_ - viewH);
    scrollOffset_ = std::clamp(scrollOffset_, 0.0f, maxScroll);

    if (paint) {
        if (contentHeight_ > viewH + 1.0f && (draggingScrollbar_ || now < scrollbarVisibleUntilTick_)) {
            float alpha = draggingScrollbar_
                              ? 1.0f
                              : std::clamp(static_cast<float>(scrollbarVisibleUntilTick_ - now) / 260.0f, 0.0f, 1.0f);
            renderer_.DrawOverlayScrollbar(viewport, contentHeight_, scrollOffset_, alpha, palette_);
        }
        renderer_.PopAxisAlignedClip();

        // Paint top-right window caption buttons above right pane
        auto drawCapBtn = [&](const D2D1_RECT_F& rc, int svg, bool hov, bool isClose) {
            if (hov) {
                renderer_.FillRect(rc, isClose ? ColorFromHex(0xE81123) : palette_.hover);
            }
            D2D1_COLOR_F ic = (hov && isClose) ? ColorFromHex(0xFFFFFF) : (hov ? palette_.ink : palette_.muted);
            float cx = (rc.left + rc.right) * 0.5f;
            float cy = (rc.top + rc.bottom) * 0.5f;
            renderer_.DrawSvg(svg, D2D1::RectF(cx - 7.0f, cy - 7.0f, cx + 7.0f, cy + 7.0f), ic, 1.55f);
        };
        drawCapBtn(minRc, IDR_SVG_MINUS, minHov, false);
        drawCapBtn(maxRc, IDR_SVG_SQUARE, maxHov, false);
        drawCapBtn(closeRc, IDR_SVG_X, closeHov, true);

        // Draw a 1px outer frame border on Windows 10 where DWM rounded border is absent
        if (!IsWindows11OrGreater() && (!hwnd_ || !IsZoomed(hwnd_))) {
            renderer_.StrokeRounded(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f),
                                    0.0f, palette_.sidebarBorder, 1.0f);
        }
    }
}

void SettingsWindow::Render() {
    if (!hwnd_ || !renderer_.BeginDraw()) return;
    LayoutOrPaint(true);
    if (!renderer_.EndDraw()) {
        renderer_.Attach(hwnd_, true);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void SettingsWindow::UpdateAnimationTimer() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    uint64_t now = TickMs();
    bool needCaret = (focusedField_ >= 0 && focusedField_ < editorFieldCount_);
    bool needScrollbar = (now < scrollbarVisibleUntilTick_);
    bool needFeedback = (!editorFeedback_.empty() && now < editorFeedbackUntilTick_);
    bool need = IsVisible() && (scrollAnimating_ || needCaret || needScrollbar || needFeedback);

    if (need && !timerRunning_) {
        SetTimer(hwnd_, kTimerUiAnim, 16, nullptr);
        timerRunning_ = true;
    } else if (!need && timerRunning_) {
        KillTimer(hwnd_, kTimerUiAnim);
        timerRunning_ = false;
    }
}

void SettingsWindow::ScrollToSection(Section sec, bool animate) {
    activeSection_ = sec;
    float target = sectionTopY_[static_cast<size_t>(sec)];
    ScrollToOffset(target, animate);
}

void SettingsWindow::ScrollToOffset(float targetY, bool animate) {
    float viewH = std::max(1.0f, winHeightDip_ - kCaptionHeightDip);
    float maxScroll = std::max(0.0f, contentHeight_ - viewH);
    targetY = std::clamp(targetY, 0.0f, maxScroll);

    if (!animate || !IsClientAnimationEnabled() || std::fabs(targetY - scrollOffset_) < 1.5f) {
        scrollOffset_ = targetY;
        scrollAnimating_ = false;
        UpdateActiveSectionFromScroll();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    scrollAnimStart_ = scrollOffset_;
    scrollAnimTarget_ = targetY;
    scrollAnimBeginTick_ = TickMs();
    scrollAnimating_ = true;
    scrollbarVisibleUntilTick_ = TickMs() + 900;
    UpdateAnimationTimer();
}

void SettingsWindow::UpdateActiveSectionFromScroll() noexcept {
    float viewH = std::max(1.0f, winHeightDip_ - kCaptionHeightDip);
    float maxScroll = std::max(0.0f, contentHeight_ - viewH);
    if (maxScroll > 0.0f && scrollOffset_ >= maxScroll - 4.0f) {
        activeSection_ = Section::About;
        return;
    }

    float probe = scrollOffset_ + 56.0f;
    Section found = Section::Translation;
    for (int i = 0; i < static_cast<int>(Section::Count); ++i) {
        if (probe >= sectionTopY_[static_cast<size_t>(i)]) {
            found = static_cast<Section>(i);
        }
    }
    activeSection_ = found;
}

// ==================== SUPPLIER INLINE EDITOR ====================

void SettingsWindow::SyncCurrentDraft() {
    if (expandedSupplierId_.empty() || editorFieldCount_ <= 0) return;
    SupplierDraft draft;
    for (int i = 0; i < editorFieldCount_ && i < 5; ++i) {
        draft.fields[static_cast<size_t>(i)] = editorFields_[static_cast<size_t>(i)].text;
    }
    draft.allowKeyless = editorAllowKeyless_;
    drafts_[expandedSupplierId_] = std::move(draft);
}

void SettingsWindow::ToggleExpandSupplier(const std::string& supplierId) {
    if (!expandedSupplierId_.empty() && editorDirty_) {
        SyncCurrentDraft();
    }

    focusedField_ = -1;
    editorFeedback_.clear();

    if (expandedSupplierId_ == supplierId) {
        expandedSupplierId_.clear();
        editorDirty_ = false;
        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
        return;
    }

    const SupplierConfig* sup = preferences_.FindSupplier(supplierId);
    if (!sup) return;

    expandedSupplierId_ = supplierId;
    LoadEditorForSupplier(*sup);
    BuildLayout();

    // Ensure expanded editor is comfortably visible inside viewport
    for (const auto& hr : hitRegions_) {
        if (hr.kind == ControlKind::SupplierRowHeader && hr.strId == supplierId) {
            float editorEstH = sup->IsOpenAiLike() ? 322.0f : (sup->HasQuota() ? 234.0f : 128.0f);
            float bottomInContent = (hr.rect.top - kCaptionHeightDip) + editorEstH;
            float viewH = std::max(100.0f, winHeightDip_ - kCaptionHeightDip);
            if (bottomInContent > scrollOffset_ + viewH - 16.0f) {
                ScrollToOffset(bottomInContent - viewH + 24.0f, true);
            }
            break;
        }
    }

    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateAnimationTimer();
}

void SettingsWindow::LoadEditorForSupplier(const SupplierConfig& sup) {
    for (auto& f : editorFields_) {
        f.SetText(L"");
        f.placeholder.clear();
        f.isPassword = false;
        f.enabled = true;
    }
    editorFieldCount_ = 0;
    focusedField_ = -1;
    editorDirty_ = false;

    if (sup.IsOpenAiLike()) {
        editorFieldCount_ = 5;
        editorFields_[0].SetText(ToWide(sup.DisplayName()));
        editorFields_[0].placeholder = L"例如 DeepSeek / OpenAI";
        editorFields_[0].enabled = (sup.kind == SupplierKind::OpenAiCompatible);

        editorFields_[1].SetText(ToWide(sup.baseUrl));
        editorFields_[1].placeholder = L"https://api.openai.com/v1";

        editorFields_[2].SetText(ToWide(sup.model));
        editorFields_[2].placeholder = L"例如 gpt-4o-mini";

        auto savedKey = Preferences::ReadSupplierApiKey(sup.id);
        editorFields_[3].isPassword = true;
        editorFields_[3].SetText(savedKey ? ToWide(*savedKey) : L"");

        editorFields_[4].SetText(ToWide(sup.userAgent));
        editorFields_[4].placeholder = L"可选，留空使用默认 User-Agent";

        editorAllowKeyless_ = sup.allowKeyless;
        editorFields_[3].placeholder = editorAllowKeyless_ ? L"免 Key 模式下可留空" : L"sk-...";
    } else if (auto mp = sup.MeteredProvider()) {
        editorFieldCount_ = 2;
        auto creds = Preferences::ReadCredentials(*mp);

        editorFields_[0].isPassword = true;
        editorFields_[0].SetText(creds ? ToWide(creds->accessKey) : L"");
        editorFields_[0].placeholder = (*mp == CloudProvider::Volcengine)
                                           ? L"填入火山引擎 Access Key ID"
                                           : L"填入阿里云 AccessKey ID";

        editorFields_[1].isPassword = true;
        editorFields_[1].SetText(creds ? ToWide(creds->secretKey) : L"");
        editorFields_[1].placeholder = (*mp == CloudProvider::Volcengine)
                                           ? L"填入对应的 Secret Access Key"
                                           : L"填入对应的 AccessKey Secret";
    }

    auto draftIt = drafts_.find(sup.id);
    if (draftIt != drafts_.end() && editorFieldCount_ > 0) {
        const auto& draft = draftIt->second;
        for (int i = 0; i < editorFieldCount_ && i < 5; ++i) {
            if (editorFields_[static_cast<size_t>(i)].enabled) {
                editorFields_[static_cast<size_t>(i)].SetText(draft.fields[static_cast<size_t>(i)]);
            }
        }
        if (sup.IsOpenAiLike()) {
            editorAllowKeyless_ = draft.allowKeyless;
            editorFields_[3].placeholder = editorAllowKeyless_ ? L"免 Key 模式下可留空" : L"sk-...";
        }
        editorDirty_ = true;
    }
}

void SettingsWindow::SaveExpandedSupplier() {
    SupplierConfig* sup = preferences_.FindSupplierMut(expandedSupplierId_);
    if (!sup) return;

    auto setFeedback = [&](std::wstring msg, bool isErr) {
        editorFeedback_ = std::move(msg);
        editorFeedbackIsError_ = isErr;
        editorFeedbackUntilTick_ = TickMs() + 3000;
        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
    };

    try {
        if (sup->IsOpenAiLike()) {
            std::string name    = TrimUtf8(editorFields_[0].Utf8Text());
            std::string baseUrl = TrimUtf8(editorFields_[1].Utf8Text());
            std::string model   = TrimUtf8(editorFields_[2].Utf8Text());
            std::string apiKey  = TrimUtf8(editorFields_[3].Utf8Text());
            std::string ua      = TrimUtf8(editorFields_[4].Utf8Text());

            if (baseUrl.empty()) {
                setFeedback(L"请填写接口地址", true);
                return;
            }
            if (model.empty()) {
                setFeedback(L"请填写模型名称", true);
                return;
            }
            if (!editorAllowKeyless_ && apiKey.empty()) {
                setFeedback(L"请填写 API Key 或勾选免 Key", true);
                return;
            }

            if (sup->kind == SupplierKind::OpenAiCompatible) {
                sup->name = name.empty() ? "OpenAI 兼容" : name;
                editorFields_[0].SetText(ToWide(sup->name));
            }
            sup->baseUrl = baseUrl;
            sup->model = model;
            sup->allowKeyless = editorAllowKeyless_;
            sup->userAgent = ua;

            editorFields_[1].SetText(ToWide(baseUrl));
            editorFields_[2].SetText(ToWide(model));
            editorFields_[3].SetText(ToWide(apiKey));
            editorFields_[4].SetText(ToWide(ua));

            if (!apiKey.empty()) {
                Preferences::SaveSupplierApiKey(sup->id, apiKey);
            } else {
                Preferences::RemoveSupplierApiKey(sup->id);
            }

            drafts_.erase(sup->id);
            editorDirty_ = false;
            SaveAndNotify();
            setFeedback(L"配置已保存", false);
        } else if (auto mp = sup->MeteredProvider()) {
            std::string ak = TrimUtf8(editorFields_[0].Utf8Text());
            std::string sk = TrimUtf8(editorFields_[1].Utf8Text());
            if (ak.empty() || sk.empty()) {
                setFeedback(L"请完整填写 Access Key 与 Secret", true);
                return;
            }

            Preferences::SaveCredentials(*mp, Credentials{ak, sk});
            editorFields_[0].SetText(ToWide(ak));
            editorFields_[1].SetText(ToWide(sk));

            drafts_.erase(sup->id);
            editorDirty_ = false;
            InvalidateUsageSlot(*mp, false);
            InvalidateUsageSlot(*mp, true);

            SaveAndNotify();
            setFeedback(L"密钥已加密保存", false);

            if (IsUsageSlotVisible(*mp, false)) {
                StartUsageQuery(*mp, false, true, true);
            }
            if (IsUsageSlotVisible(*mp, true)) {
                StartUsageQuery(*mp, true, true, true);
            }
        }
    } catch (const std::exception& ex) {
        setFeedback(ToWide(ex.what()), true);
    }
}

void SettingsWindow::ClearExpandedSupplierSecrets() {
    const SupplierConfig* sup = preferences_.FindSupplier(expandedSupplierId_);
    if (!sup) return;

    try {
        if (sup->IsOpenAiLike()) {
            Preferences::RemoveSupplierApiKey(sup->id);
            editorFields_[3].SetText(L"");
        } else if (auto mp = sup->MeteredProvider()) {
            Preferences::RemoveCredentials(*mp);
            editorFields_[0].SetText(L"");
            editorFields_[1].SetText(L"");
            InvalidateUsageSlot(*mp, false);
            InvalidateUsageSlot(*mp, true);
        }

        drafts_.erase(sup->id);
        editorDirty_ = false;
        if (onPreferencesChanged_) {
            onPreferencesChanged_(preferences_);
        }

        editorFeedback_ = L"已清除密钥";
        editorFeedbackIsError_ = false;
        editorFeedbackUntilTick_ = TickMs() + 2500;
    } catch (const std::exception& ex) {
        editorFeedback_ = ToWide(ex.what());
        editorFeedbackIsError_ = true;
        editorFeedbackUntilTick_ = TickMs() + 3000;
    }

    BuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateAnimationTimer();
}

void SettingsWindow::DeleteSupplier(const std::string& supplierId) {
    const SupplierConfig* target = preferences_.FindSupplier(supplierId);
    if (!target) return;

    if (target->IsOpenAiLike()) {
        try { Preferences::RemoveSupplierApiKey(supplierId); } catch (...) {}
    } else if (auto mp = target->MeteredProvider()) {
        try { Preferences::RemoveCredentials(*mp); } catch (...) {}
        InvalidateUsageSlot(*mp, false);
        InvalidateUsageSlot(*mp, true);
    }

    drafts_.erase(supplierId);
    std::erase_if(preferences_.suppliers, [&](const SupplierConfig& s) { return s.id == supplierId; });
    std::erase(preferences_.enabledTranslationIds, supplierId);

    auto availOcr = preferences_.AvailableOcrProviders();
    if (!availOcr.empty() &&
        std::find(availOcr.begin(), availOcr.end(), preferences_.ocrProvider) == availOcr.end()) {
        preferences_.ocrProvider = availOcr.front();
    }

    if (expandedSupplierId_ == supplierId) {
        expandedSupplierId_.clear();
        editorDirty_ = false;
        focusedField_ = -1;
    }

    SaveAndNotify();
    BuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateAnimationTimer();
    RefreshVisibleUsageRings();
}

void SettingsWindow::OpenAddSupplierMenu(D2D1_RECT_F anchorContentRect) {
    if (PopupMenu::WasJustDismissedFor(hwnd_, kMenuTagAddSupplier)) return;

    auto hasKind = [&](SupplierKind k) {
        for (const auto& s : preferences_.suppliers) {
            if (s.kind == k) return true;
        }
        return false;
    };

    std::vector<PopupMenuItem> items;
    auto pushCatalog = [&](SupplierKind kind, const wchar_t* title, const wchar_t* sub, int icon, bool singleton) {
        bool exists = singleton && hasKind(kind);
        PopupMenuItem item;
        item.id = static_cast<int>(kind) + 1;
        item.title = title;
        item.subtitle = sub;
        item.iconResId = icon;
        item.enabled = !exists;
        if (exists) item.rightBadge = L"已添加";
        items.push_back(std::move(item));
    };

    pushCatalog(SupplierKind::OpenAiCompatible, L"OpenAI 兼容",
                L"自定义 Base URL、模型、免 Key 请求与 User-Agent", IDR_SVG_SPARKLES, false);
    pushCatalog(SupplierKind::Bilibili, L"bilibili",
                L"B 站 Index-Translate-35B 大模型免 Key 翻译", IDR_SVG_TV, true);
    pushCatalog(SupplierKind::Google, L"Google 翻译",
                L"Google 免 Key 翻译通道（双节点自动容灾）", IDR_SVG_GLOBE, true);
    pushCatalog(SupplierKind::Edge, L"Edge 翻译",
                L"Microsoft Edge 免 Key 网页翻译通道", IDR_SVG_COMPASS, true);
    pushCatalog(SupplierKind::Volcengine, L"火山引擎",
                L"机器翻译 (200万字符/月) + 多语种 OCR", IDR_SVG_FLAME, true);
    pushCatalog(SupplierKind::Aliyun, L"阿里云",
                L"机器翻译 (100万字符/月) + 全文识别 OCR", IDR_SVG_LANGUAGES, true);

    float scale = GetWindowDpiScale(hwnd_);
    POINT clientPt{
        static_cast<int>(std::lround(anchorContentRect.left * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_ + 4.0f) * scale))
    };
    ClientToScreen(hwnd_, &clientPt);

    PopupMenu::Show(hwnd_, clientPt, 310.0f, std::move(items), palette_,
        [this](int chosenId) {
            SupplierKind kind = static_cast<SupplierKind>(chosenId - 1);
            std::string customName;
            if (kind == SupplierKind::OpenAiCompatible) {
                int oaCount = 1;
                for (const auto& s : preferences_.suppliers) {
                    if (s.kind == SupplierKind::OpenAiCompatible) ++oaCount;
                }
                customName = (oaCount == 1) ? "OpenAI 兼容" : ("OpenAI 兼容 " + std::to_string(oaCount));
            }

            SupplierConfig created = SupplierConfig::Create(kind, customName);
            std::string newId = created.id;
            bool hadOcrBefore = !preferences_.AvailableOcrProviders().empty();

            preferences_.suppliers.push_back(std::move(created));
            if (std::find(preferences_.enabledTranslationIds.begin(),
                          preferences_.enabledTranslationIds.end(), newId) ==
                preferences_.enabledTranslationIds.end()) {
                preferences_.enabledTranslationIds.push_back(newId);
            }

            if (!hadOcrBefore) {
                if (kind == SupplierKind::Volcengine) preferences_.ocrProvider = CloudProvider::Volcengine;
                if (kind == SupplierKind::Aliyun) preferences_.ocrProvider = CloudProvider::Aliyun;
            }

            SaveAndNotify();

            if (kind == SupplierKind::OpenAiCompatible ||
                kind == SupplierKind::Volcengine ||
                kind == SupplierKind::Aliyun) {
                if (!expandedSupplierId_.empty() && editorDirty_) {
                    SyncCurrentDraft();
                }
                expandedSupplierId_.clear();
                editorDirty_ = false;
                ToggleExpandSupplier(newId);
            } else {
                BuildLayout();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }

            RefreshVisibleUsageRings();
        },
        nullptr,
        kMenuTagAddSupplier);
}

// ==================== LANGUAGE & OCR DROPDOWNS ====================

void SettingsWindow::OpenSourceLanguageMenu(D2D1_RECT_F anchorContentRect) {
    if (PopupMenu::WasJustDismissedFor(hwnd_, kMenuTagSourceLang)) return;

    std::vector<PopupMenuItem> items;
    PopupMenuItem autoItem;
    autoItem.id = 1;
    autoItem.title = L"自动检测";
    autoItem.selected = preferences_.source.empty();
    items.push_back(std::move(autoItem));

    auto langs = TranslationLanguage::All();
    for (size_t i = 0; i < langs.size(); ++i) {
        PopupMenuItem it;
        it.id = static_cast<int>(i) + 2;
        it.title = ToWide(langs[i].title);
        it.selected = (preferences_.source == langs[i].code);
        items.push_back(std::move(it));
    }

    float scale = GetWindowDpiScale(hwnd_);
    POINT pt{
        static_cast<int>(std::lround(anchorContentRect.left * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_ + 4.0f) * scale))
    };
    ClientToScreen(hwnd_, &pt);
    float widthDip = anchorContentRect.right - anchorContentRect.left;

    PopupMenu::Show(hwnd_, pt, widthDip, std::move(items), palette_,
        [this](int chosenId) {
            auto all = TranslationLanguage::All();
            if (chosenId == 1) {
                preferences_.source.clear();
            } else {
                size_t idx = static_cast<size_t>(chosenId - 2);
                if (idx < all.size()) preferences_.source = all[idx].code;
            }
            SaveAndNotify();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
        },
        nullptr,
        kMenuTagSourceLang);
}

void SettingsWindow::OpenTargetLanguageMenu(D2D1_RECT_F anchorContentRect) {
    if (PopupMenu::WasJustDismissedFor(hwnd_, kMenuTagTargetLang)) return;

    std::vector<PopupMenuItem> items;
    PopupMenuItem autoItem;
    autoItem.id = 1;
    autoItem.title = L"自动选择 (中英互译)";
    autoItem.selected = preferences_.target.empty();
    items.push_back(std::move(autoItem));

    auto langs = TranslationLanguage::All();
    for (size_t i = 0; i < langs.size(); ++i) {
        PopupMenuItem it;
        it.id = static_cast<int>(i) + 2;
        it.title = ToWide(langs[i].title);
        it.selected = (preferences_.target == langs[i].code);
        items.push_back(std::move(it));
    }

    float scale = GetWindowDpiScale(hwnd_);
    POINT pt{
        static_cast<int>(std::lround(anchorContentRect.left * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_ + 4.0f) * scale))
    };
    ClientToScreen(hwnd_, &pt);
    float widthDip = anchorContentRect.right - anchorContentRect.left;

    PopupMenu::Show(hwnd_, pt, widthDip, std::move(items), palette_,
        [this](int chosenId) {
            auto all = TranslationLanguage::All();
            if (chosenId == 1) {
                preferences_.target.clear();
            } else {
                size_t idx = static_cast<size_t>(chosenId - 2);
                if (idx < all.size()) preferences_.target = all[idx].code;
            }
            SaveAndNotify();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
        },
        nullptr,
        kMenuTagTargetLang);
}

void SettingsWindow::OpenOcrProviderMenu(D2D1_RECT_F anchorContentRect) {
    if (PopupMenu::WasJustDismissedFor(hwnd_, kMenuTagOcrProvider)) return;

    auto avail = preferences_.AvailableOcrProviders();
    if (avail.empty()) return;

    CloudProvider current = preferences_.ActiveOcrProvider().value_or(avail.front());
    std::vector<PopupMenuItem> items;
    for (CloudProvider cp : avail) {
        PopupMenuItem it;
        it.id = static_cast<int>(cp) + 1;
        it.title = ToWide(CloudProviderName(cp));
        it.iconResId = (cp == CloudProvider::Volcengine) ? IDR_SVG_FLAME : IDR_SVG_LANGUAGES;
        it.selected = (cp == current);
        items.push_back(std::move(it));
    }

    float scale = GetWindowDpiScale(hwnd_);
    POINT pt{
        static_cast<int>(std::lround(anchorContentRect.left * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_ + 4.0f) * scale))
    };
    ClientToScreen(hwnd_, &pt);
    float widthDip = anchorContentRect.right - anchorContentRect.left;

    PopupMenu::Show(hwnd_, pt, widthDip, std::move(items), palette_,
        [this](int chosenId) {
            preferences_.ocrProvider = static_cast<CloudProvider>(chosenId - 1);
            SaveAndNotify();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            RefreshVisibleUsageRings();
        },
        nullptr,
        kMenuTagOcrProvider);
}

// ==================== ASYNC CLOUD QUOTA RINGS ====================

bool SettingsWindow::IsUsageSlotVisible(CloudProvider provider, bool ocr) const noexcept {
    if (ocr) {
        auto active = preferences_.ActiveOcrProvider();
        return active.has_value() && *active == provider;
    }
    const SupplierConfig* sup = preferences_.FindSupplier(provider);
    return sup != nullptr && preferences_.UsesTranslation(sup->id);
}

void SettingsWindow::InvalidateUsageSlot(CloudProvider provider, bool ocr) noexcept {
    int slot = UsageSlotIndex(provider, ocr);
    if (slot < 0) return;
    auto& st = usageSlots_[static_cast<size_t>(slot)];
    ++st.version;
    st.loading = false;
    st.loaded = false;
    st.liveAttempted = false;
    st.used.reset();
    st.checkedAt.reset();
    st.note.clear();
    st.error.clear();
}

void SettingsWindow::RefreshVisibleUsageRings() {
    std::string month = BillingMonth(NowUnixSeconds());
    if (month != billingMonth_) {
        billingMonth_ = std::move(month);
        // Monthly quota rollover invalidates translation & Aliyun OCR slots (not lifetime Volcengine OCR slot 2)
        InvalidateUsageSlot(CloudProvider::Volcengine, false);
        InvalidateUsageSlot(CloudProvider::Aliyun, false);
        InvalidateUsageSlot(CloudProvider::Aliyun, true);
    }

    for (int slot = 0; slot < 4; ++slot) {
        auto [provider, ocr] = UsageSlotProvider(slot);
        bool visible = IsUsageSlotVisible(provider, ocr);
        bool hasCreds = Preferences::HasStoredCredentials(provider);
        if (!visible) {
            auto& st = usageSlots_[static_cast<size_t>(slot)];
            if (st.loading) {
                ++st.version;
                st.loading = false;
            }
            continue;
        }
        if (!hasCreds) {
            InvalidateUsageSlot(provider, ocr);
            continue;
        }
        StartUsageQuery(provider, ocr, false, false);
    }
}

void SettingsWindow::StartUsageQuery(CloudProvider provider, bool ocr, bool restart, bool requested) {
    if (!session_ || !hwnd_ || !IsWindow(hwnd_)) return;
    int slot = UsageSlotIndex(provider, ocr);
    if (slot < 0) return;
    if (!IsUsageSlotVisible(provider, ocr) || !Preferences::HasStoredCredentials(provider)) return;

    auto& st = usageSlots_[static_cast<size_t>(slot)];
    if (st.loading && !restart) return;
    if (!restart && st.loaded && (!requested || st.liveAttempted)) return;

    uint64_t reqVersion = ++st.version;
    bool alreadyLoaded = (!restart && st.loaded);
    std::optional<double> prevUsed = restart ? std::nullopt : st.used;
    std::optional<int64_t> prevCheckedAt = restart ? std::nullopt : st.checkedAt;
    st.loading = true;
    if (restart) {
        st.loaded = false;
        st.liveAttempted = false;
        st.error.clear();
    }

    BuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);

    HWND targetHwnd = hwnd_;
    auto session = session_;
    static std::atomic<uint64_t> s_usageSeq{1};
    uint64_t seqBase = s_usageSeq.fetch_add(2);

    std::thread([session, targetHwnd, slot, reqVersion, provider, ocr,
                 alreadyLoaded, requested, prevUsed, prevCheckedAt, seqBase]() {
        auto* payload = new AsyncUsagePayload();
        payload->slotIndex = slot;
        payload->version = reqVersion;

        std::optional<double> cachedUsed = prevUsed;
        std::optional<int64_t> cachedCheckedAt = prevCheckedAt;
        std::string cachedNote;

        if (!alreadyLoaded) {
            try {
                WindowMessage snapMsg;
                snapMsg.action = WindowAction::ReadUsage;
                snapMsg.id = "usage-cache-" + std::to_string(seqBase);
                snapMsg.provider = provider;
                snapMsg.ocr = ocr;
                snapMsg.cached = true;

                WindowMessage snap = session->Request(std::move(snapMsg));
                if (snap.used.has_value()) {
                    cachedUsed = snap.used;
                    cachedCheckedAt = snap.checkedAt;
                    if (snap.note.has_value()) cachedNote = *snap.note;

                    int64_t nowSec = NowUnixSeconds();
                    if (!requested && cachedCheckedAt.has_value() &&
                        nowSec >= *cachedCheckedAt &&
                        (nowSec - *cachedCheckedAt) < kUsageCacheFreshSeconds) {
                        payload->liveAttempted = false;
                        payload->used = cachedUsed;
                        payload->checkedAt = cachedCheckedAt;
                        payload->note = std::move(cachedNote);
                        if (!IsWindow(targetHwnd) ||
                            !PostMessageW(targetHwnd, WM_APP_USAGE_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
                            delete payload;
                        }
                        return;
                    }
                }
            } catch (...) {
                // Fall through to live query below
            }
        }

        payload->liveAttempted = true;
        try {
            WindowMessage liveMsg;
            liveMsg.action = WindowAction::ReadUsage;
            liveMsg.id = "usage-live-" + std::to_string(seqBase + 1);
            liveMsg.provider = provider;
            liveMsg.ocr = ocr;
            liveMsg.cached = false;

            WindowMessage reply = session->Request(std::move(liveMsg));
            payload->used = reply.used.has_value() ? reply.used : cachedUsed;
            payload->checkedAt = reply.checkedAt.has_value() ? reply.checkedAt : cachedCheckedAt;
            if (reply.note.has_value()) payload->note = *reply.note;
        } catch (const std::exception& ex) {
            payload->used = cachedUsed;
            payload->checkedAt = cachedCheckedAt;
            payload->error = ex.what();
        }

        if (!IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, WM_APP_USAGE_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

std::wstring SettingsWindow::FormatUsageTooltip(CloudProvider provider, bool ocr) const {
    int slot = UsageSlotIndex(provider, ocr);
    if (slot < 0) return {};

    std::wstring header;
    std::wstring unit;
    std::wstring period;
    if (provider == CloudProvider::Volcengine && !ocr) {
        header = L"火山引擎机器翻译";
        unit = L"字符";
        period = L"本月免费额度：";
    } else if (provider == CloudProvider::Aliyun && !ocr) {
        header = L"阿里云机器翻译";
        unit = L"字符";
        period = L"本月免费额度：";
    } else if (provider == CloudProvider::Volcengine && ocr) {
        header = L"火山引擎多语种 OCR";
        unit = L"次";
        period = L"累计免费额度：";
    } else {
        header = L"阿里云全文识别 OCR";
        unit = L"次";
        period = L"本月免费额度：";
    }

    if (!Preferences::HasStoredCredentials(provider)) {
        return header + L" — 请先在「供应商」中配置访问密钥";
    }

    const auto& st = usageSlots_[static_cast<size_t>(slot)];
    if (st.loading && !st.used.has_value()) {
        return header + L" — 正在查询用量…";
    }
    if (!st.error.empty() && !st.used.has_value()) {
        return header + L" — 用量查询失败：" + ToWide(st.error) + L"（点击重试）";
    }
    if (!st.used.has_value()) {
        return header + L" — 悬停或点击以查询用量";
    }

    int64_t usedInt = static_cast<int64_t>(std::llround(*st.used));
    int64_t limitInt = static_cast<int64_t>(std::llround(st.limit));
    double pct = (st.limit > 0.0) ? (*st.used * 100.0 / st.limit) : 0.0;
    wchar_t pctBuf[32]{};
    std::swprintf(pctBuf, std::size(pctBuf), L"%.1f%%", pct);

    std::wstring out = header + L"  |  " + period +
                       FormatThousands(usedInt) + L" / " + FormatThousands(limitInt) + L" " + unit +
                       L" (" + pctBuf + L")";
    if (st.checkedAt.has_value()) {
        out += L"  |  更新于 " + ToWide(FormatBillingDateTime(*st.checkedAt));
    }
    if (!st.note.empty()) {
        out += L"  |  " + ToWide(st.note);
    }
    if (!st.error.empty()) {
        out += L"  |  " + ToWide(st.error);
    }
    if (st.loading) {
        out += L"  |  正在刷新…";
    }
    return out;
}

// ==================== SHORTCUT RECORDER ====================

uint32_t SettingsWindow::CurrentHeldModifiers() noexcept {
    uint32_t mods = 0;
    if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) mods |= kModCtrl;
    if ((GetKeyState(VK_MENU)    & 0x8000) != 0) mods |= kModAlt;
    if ((GetKeyState(VK_SHIFT)   & 0x8000) != 0) mods |= kModShift;
    if ((GetKeyState(VK_LWIN)    & 0x8000) != 0 || (GetKeyState(VK_RWIN) & 0x8000) != 0) mods |= kModWin;
    return mods;
}

void SettingsWindow::BeginShortcutRecording(Command cmd) {
    if (changingShortcut_) return;
    focusedField_ = -1;
    if (recordingCommand_.has_value() && *recordingCommand_ == cmd) {
        CancelShortcutRecording(true);
        return;
    }

    bool alreadySuspended = recordingCommand_.has_value();
    recordingCommand_ = cmd;
    recPeakMods_ = 0;
    recSawNonModifier_ = false;
    recPendingShortcut_.reset();
    recLastReleaseTick_ = 0;
    recPromptOverride_.clear();
    shortcutStatus_ = L"按 Esc 取消录制，按 Backspace / Delete 恢复该项默认";
    shortcutStatusIsError_ = false;
    if (hwnd_) {
        KillTimer(hwnd_, kTimerShortcutCommit);
        SetFocus(hwnd_);
    }

    if (!alreadySuspended && session_) {
        WindowMessage msg;
        msg.action = WindowAction::SuspendShortcuts;
        session_->TrySend(msg);
    }

    BuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void SettingsWindow::CancelShortcutRecording(bool resumeHooks) {
    bool hadRecording = recordingCommand_.has_value();
    recordingCommand_.reset();
    changingShortcut_ = false;
    recPendingShortcut_.reset();
    recPromptOverride_.clear();
    if (hadRecording && !shortcutStatusIsError_) {
        shortcutStatus_.clear();
    }
    if (hwnd_) KillTimer(hwnd_, kTimerShortcutCommit);

    if (hadRecording && resumeHooks && session_) {
        WindowMessage msg;
        msg.action = WindowAction::ResumeShortcuts;
        session_->TrySend(msg);
    }

    if (hadRecording && hwnd_ && IsWindow(hwnd_)) {
        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void SettingsWindow::CommitRecordedShortcut(Command cmd, const Shortcut& shortcut) {
    if (!shortcut.IsValid() || changingShortcut_) return;
    if (hwnd_) KillTimer(hwnd_, kTimerShortcutCommit);

    recPeakMods_ = 0;
    recSawNonModifier_ = false;
    recPendingShortcut_.reset();

    if (!session_ || !hwnd_) return;

    changingShortcut_ = true;
    recPromptOverride_ = L"正在验证…";
    shortcutStatus_.clear();
    shortcutStatusIsError_ = false;
    BuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);

    uint64_t seq = ++shortcutReqSeq_;
    HWND targetHwnd = hwnd_;
    auto session = session_;

    std::thread([session, targetHwnd, seq, cmd, shortcut]() {
        auto* payload = new AsyncShortcutPayload();
        payload->seq = seq;
        payload->isRestore = false;
        payload->command = cmd;
        payload->binding = shortcut;

        try {
            WindowMessage changeMsg;
            changeMsg.action = WindowAction::ChangeShortcut;
            changeMsg.id = "sc-" + std::to_string(seq);
            changeMsg.command = cmd;
            changeMsg.binding = shortcut;
            WindowMessage reply = session->Request(std::move(changeMsg));
            payload->unavailable = std::move(reply.unavailable);
        } catch (const std::exception& ex) {
            payload->error = ex.what();
        }

        if (!IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, WM_APP_SHORTCUT_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void SettingsWindow::RestoreDefaultShortcuts() {
    if (changingShortcut_) return;
    CancelShortcutRecording(true);
    if (!session_ || !hwnd_) return;

    changingShortcut_ = true;
    shortcutStatus_.clear();
    shortcutStatusIsError_ = false;
    BuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);

    uint64_t seq = ++shortcutReqSeq_;
    HWND targetHwnd = hwnd_;
    auto session = session_;

    std::thread([session, targetHwnd, seq]() {
        auto* payload = new AsyncShortcutPayload();
        payload->seq = seq;
        payload->isRestore = true;

        try {
            WindowMessage msg;
            msg.action = WindowAction::RestoreShortcuts;
            msg.id = "sc-reset-" + std::to_string(seq);
            WindowMessage reply = session->Request(std::move(msg));
            payload->unavailable = std::move(reply.unavailable);
        } catch (const std::exception& ex) {
            payload->error = ex.what();
        }

        if (!IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, WM_APP_SHORTCUT_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

bool SettingsWindow::HandleRecorderMouse(MouseShortcutButton button) {
    if (!recordingCommand_.has_value()) return false;
    if (changingShortcut_) return true;

    uint32_t mods = CurrentHeldModifiers();
    Shortcut candidate{mods, 0, false, button};
    if (!candidate.IsValid()) {
        if (button == MouseShortcutButton::Middle) {
            recPromptOverride_ = L"鼠标中键需搭配 Ctrl/Alt/Shift";
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return true;
    }
    CommitRecordedShortcut(*recordingCommand_, candidate);
    return true;
}

bool SettingsWindow::HandleRecorderKey(UINT msg, uint32_t rawVk, LPARAM lParam) {
    if (!recordingCommand_.has_value()) return false;
    if (changingShortcut_) return true;
    Command targetCmd = *recordingCommand_;

    bool isDown = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
    bool isUp   = (msg == WM_KEYUP   || msg == WM_SYSKEYUP);
    bool isRepeat = isDown && ((lParam & (1LL << 30)) != 0);

    uint32_t vk = Shortcut::NormalizeVk(rawVk);
    uint32_t mods = CurrentHeldModifiers();

    if (isDown && !isRepeat) {
        if (vk == VK_ESCAPE && mods == 0) {
            shortcutStatus_.clear();
            shortcutStatusIsError_ = false;
            CancelShortcutRecording(true);
            return true;
        }
        if ((vk == VK_BACK || vk == VK_DELETE) && mods == 0) {
            if (const auto* info = CommandInfo::Find(targetCmd)) {
                CommitRecordedShortcut(targetCmd, info->defaultShortcut);
            } else {
                CancelShortcutRecording(true);
            }
            return true;
        }
    }

    if (Shortcut::IsModifierVk(rawVk) || Shortcut::IsModifierVk(vk)) {
        uint32_t singleBit = SingleModifierBitForVk(rawVk);
        if (singleBit == 0) singleBit = SingleModifierBitForVk(vk);

        if (isDown && !isRepeat) {
            // Check second tap of double-tap single modifier (e.g. 双击 Ctrl)
            if (recPendingShortcut_.has_value() &&
                recPendingShortcut_->vk == 0 &&
                recPendingShortcut_->modifiers == singleBit &&
                (TickMs() - recLastReleaseTick_) <= 440) {
                Shortcut dbl{singleBit, 0, true, MouseShortcutButton::None};
                CommitRecordedShortcut(targetCmd, dbl);
                return true;
            }
            recPeakMods_ |= mods | singleBit;
            recPromptOverride_.clear();
        } else if (isUp) {
            if (mods == 0 && !recSawNonModifier_ && recPeakMods_ != 0) {
                uint32_t chordMods = recPeakMods_;
                recPeakMods_ = 0;

                // Check double-tap of multi-modifier chord (e.g. 双击 Ctrl+Alt)
                if (recPendingShortcut_.has_value() &&
                    recPendingShortcut_->vk == 0 &&
                    recPendingShortcut_->modifiers == chordMods &&
                    (TickMs() - recLastReleaseTick_) <= 440) {
                    Shortcut dbl{chordMods, 0, true, MouseShortcutButton::None};
                    CommitRecordedShortcut(targetCmd, dbl);
                    return true;
                }

                recPendingShortcut_ = Shortcut{chordMods, 0, false, MouseShortcutButton::None};
                recLastReleaseTick_ = TickMs();
                if (std::popcount(chordMods) >= 2 && hwnd_) {
                    // Commit pure multi-modifier chord if no second tap follows within 330ms
                    SetTimer(hwnd_, kTimerShortcutCommit, 330, nullptr);
                } else {
                    recPromptOverride_ = L"再按一次可设为 双击 " + ToWide(Shortcut::ModifierLabel(chordMods));
                }
            } else if (mods == 0) {
                recPeakMods_ = 0;
                recSawNonModifier_ = false;
            }
        }

        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }

    // Non-modifier keys (note: VK_SNAPSHOT / PrtSc only fires WM_KEYUP on Windows!)
    if ((isDown && !isRepeat) || (isUp && vk == VK_SNAPSHOT)) {
        recSawNonModifier_ = true;
        if (hwnd_) KillTimer(hwnd_, kTimerShortcutCommit);

        // Support double-tap CapsLock (双击 CapsLock)
        if (mods == 0 && vk == VK_CAPITAL) {
            if (recPendingShortcut_.has_value() &&
                recPendingShortcut_->modifiers == 0 &&
                recPendingShortcut_->vk == VK_CAPITAL &&
                recPendingShortcut_->doubleTap &&
                (TickMs() - recLastReleaseTick_) <= 600) {
                CommitRecordedShortcut(targetCmd, Shortcut{0, VK_CAPITAL, true, MouseShortcutButton::None});
                return true;
            }
            recPendingShortcut_ = Shortcut{0, VK_CAPITAL, true, MouseShortcutButton::None};
            recLastReleaseTick_ = TickMs();
            recPromptOverride_ = L"再按一次设为 双击 CapsLock";
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }

        // Check double-tap of reserved single-Ctrl key (e.g. 双击 Ctrl+C)
        if (Shortcut::IsReservedSingleCtrlShortcut(mods, vk)) {
            if (recPendingShortcut_.has_value() &&
                recPendingShortcut_->modifiers == mods &&
                recPendingShortcut_->vk == vk &&
                (TickMs() - recLastReleaseTick_) <= 600) {
                Shortcut dblChord{mods, vk, true, MouseShortcutButton::None};
                CommitRecordedShortcut(targetCmd, dblChord);
                return true;
            }
            Shortcut dblPreview{mods, vk, true, MouseShortcutButton::None};
            recPendingShortcut_ = Shortcut{mods, vk, true, MouseShortcutButton::None};
            recLastReleaseTick_ = TickMs();
            recPromptOverride_ = L"再按一次设为 " + dblPreview.ToWide();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }

        Shortcut candidate{mods, vk, false, MouseShortcutButton::None};
        if (candidate.IsValid()) {
            CommitRecordedShortcut(targetCmd, candidate);
        } else {
            if (mods == 0 && vk == VK_F12) {
                recPromptOverride_ = L"F12 为调试保留键，需搭配修饰键";
            } else if (mods == kModShift && !Shortcut::IsStandaloneVk(vk)) {
                recPromptOverride_ = L"普通按键不能仅搭配 Shift";
            } else {
                recPromptOverride_ = L"需搭配 Ctrl / Alt / Shift / Win";
            }
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return true;
    }

    return true;
}

// ==================== HIT TESTING & MOUSE INTERACTION ====================

int SettingsWindow::HitTestRegion(float dipX, float dipY) const {
    bool inRightViewport = (dipX >= kSidebarWidthDip && dipY >= kCaptionHeightDip);
    float scrolledY = dipY + scrollOffset_;

    // Reverse iterate so topmost buttons win over enclosing row headers
    for (int i = static_cast<int>(hitRegions_.size()) - 1; i >= 0; --i) {
        const auto& hr = hitRegions_[static_cast<size_t>(i)];
        if (hr.scrollable) {
            if (!inRightViewport) continue;
            if (ContainsPoint(hr.rect, dipX, scrolledY)) return i;
        } else {
            if (ContainsPoint(hr.rect, dipX, dipY)) return i;
        }
    }
    return -1;
}

void SettingsWindow::UpdateHover(float dipX, float dipY) {
    lastMouseDipX_ = dipX;
    lastMouseDipY_ = dipY;

    int hit = HitTestRegion(dipX, dipY);
    std::wstring tip;
    bool ibeam = false;
    bool hand = false;
    int hoveredUsageSlot = -1;

    if (hit >= 0) {
        const auto& hr = hitRegions_[static_cast<size_t>(hit)];
        tip = hr.tooltip;
        if (hr.kind == ControlKind::EditorTextField) {
            int fIdx = hr.index;
            if (fIdx >= 0 && fIdx < editorFieldCount_ && editorFields_[static_cast<size_t>(fIdx)].enabled) {
                ibeam = true;
            }
        } else if (hr.kind == ControlKind::UrlLink) {
            hand = true;
        } else if (hr.kind == ControlKind::UsageRingHover) {
            hoveredUsageSlot = hr.index;
            if (hr.index >= 0 && hr.index < 4) {
                auto [prov, ocr] = UsageSlotProvider(hr.index);
                if (Preferences::HasStoredCredentials(prov)) {
                    hand = true;
                }
            }
        }
    }

    tooltip_.UpdateText(hwnd_, tip);
    SetCursor(LoadCursorW(nullptr, ibeam ? IDC_IBEAM : (hand ? IDC_HAND : IDC_ARROW)));

    if (hit != hoveredHit_) {
        hoveredHit_ = hit;
        InvalidateRect(hwnd_, nullptr, FALSE);
        if (hoveredUsageSlot >= 0 && hoveredUsageSlot < 4) {
            auto [prov, ocr] = UsageSlotProvider(hoveredUsageSlot);
            // Trigger live refresh when hovering a cached ring that hasn't refreshed live yet in this session
            StartUsageQuery(prov, ocr, false, true);
        }
    }
}

void SettingsWindow::OnLeftButtonDown(float dipX, float dipY, bool shiftHeld, bool doubleClick) {
    // Check overlay scrollbar drag first
    float viewH = std::max(1.0f, winHeightDip_ - kCaptionHeightDip);
    if (dipX >= winWidthDip_ - 13.0f && dipY >= kCaptionHeightDip && contentHeight_ > viewH + 1.0f) {
        draggingScrollbar_ = true;
        scrollbarDragGrabY_ = dipY;
        scrollbarDragStartOffset_ = scrollOffset_;
        scrollAnimating_ = false;
        SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    int hit = HitTestRegion(dipX, dipY);

    // Clicking anywhere other than the active shortcut recorder pill cancels shortcut recording
    if (recordingCommand_.has_value() && !changingShortcut_) {
        bool clickedSameRecorder = (hit >= 0 &&
            hitRegions_[static_cast<size_t>(hit)].kind == ControlKind::ShortcutRecordBtn &&
            static_cast<Command>(hitRegions_[static_cast<size_t>(hit)].index) == *recordingCommand_);
        if (!clickedSameRecorder) {
            shortcutStatus_.clear();
            shortcutStatusIsError_ = false;
            CancelShortcutRecording(true);
            hit = HitTestRegion(dipX, dipY);
        }
    }

    // Handle focusing / clicking inside D2DTextField directly on mouse-down
    if (hit >= 0 && hitRegions_[static_cast<size_t>(hit)].kind == ControlKind::EditorTextField) {
        int fIdx = hitRegions_[static_cast<size_t>(hit)].index;
        if (fIdx >= 0 && fIdx < editorFieldCount_ && editorFields_[static_cast<size_t>(fIdx)].enabled) {
            focusedField_ = fIdx;
            draggingFieldText_ = true;
            caretBlinkResetTick_ = TickMs();
            editorFields_[static_cast<size_t>(fIdx)].OnMouseDown(
                renderer_, hwnd_, dipX, dipY, shiftHeld, doubleClick);
            SetCapture(hwnd_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateAnimationTimer();
            return;
        }
    } else if (focusedField_ != -1) {
        focusedField_ = -1;
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
    }

    pressedHit_ = hit;
    if (hit >= 0) {
        SetCapture(hwnd_);
    }
}

void SettingsWindow::OnMouseMove(float dipX, float dipY, bool leftDown) {
    if (draggingScrollbar_ && leftDown) {
        float viewH = std::max(1.0f, winHeightDip_ - kCaptionHeightDip);
        float maxScroll = std::max(0.0f, contentHeight_ - viewH);
        float thumbH = std::max(28.0f, (viewH / contentHeight_) * (viewH - 8.0f));
        float trackTravel = std::max(1.0f, viewH - 8.0f - thumbH);
        float deltaScroll = ((dipY - scrollbarDragGrabY_) / trackTravel) * maxScroll;
        scrollOffset_ = std::clamp(scrollbarDragStartOffset_ + deltaScroll, 0.0f, maxScroll);
        scrollbarVisibleUntilTick_ = TickMs() + 1000;
        UpdateActiveSectionFromScroll();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (draggingFieldText_ && leftDown && focusedField_ >= 0 && focusedField_ < editorFieldCount_) {
        editorFields_[static_cast<size_t>(focusedField_)].OnMouseMove(renderer_, dipX);
        caretBlinkResetTick_ = TickMs();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    UpdateHover(dipX, dipY);
}

void SettingsWindow::OnLeftButtonUp(float dipX, float dipY) {
    if (GetCapture() == hwnd_) {
        ReleaseCapture();
    }
    if (draggingScrollbar_) {
        draggingScrollbar_ = false;
        scrollbarVisibleUntilTick_ = TickMs() + 800;
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
        return;
    }
    if (draggingFieldText_) {
        draggingFieldText_ = false;
        return;
    }

    int hit = HitTestRegion(dipX, dipY);
    int clicked = (hit >= 0 && hit == pressedHit_) ? hit : -1;
    pressedHit_ = -1;
    UpdateHover(dipX, dipY);

    if (clicked < 0 || clicked >= static_cast<int>(hitRegions_.size())) return;
    HitRegion hr = hitRegions_[static_cast<size_t>(clicked)];

    switch (hr.kind) {
        case ControlKind::NavPill:
            ScrollToSection(static_cast<Section>(hr.index), true);
            break;

        case ControlKind::WinMinimize:
            ShowWindow(hwnd_, SW_MINIMIZE);
            break;

        case ControlKind::WinMaximize:
            ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
            break;

        case ControlKind::WinClose:
            Dismiss();
            break;

        case ControlKind::SourceLangCombo:
            OpenSourceLanguageMenu(hr.rect);
            break;

        case ControlKind::TargetLangCombo:
            OpenTargetLanguageMenu(hr.rect);
            break;

        case ControlKind::TransSupplierToggle: {
            bool currentlyEnabled = preferences_.UsesTranslation(hr.strId);
            if (currentlyEnabled) {
                std::erase(preferences_.enabledTranslationIds, hr.strId);
            } else {
                preferences_.enabledTranslationIds.push_back(hr.strId);
            }
            SaveAndNotify();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            RefreshVisibleUsageRings();
            break;
        }

        case ControlKind::UsageRingHover: {
            if (hr.index >= 0 && hr.index < 4) {
                auto [prov, ocr] = UsageSlotProvider(hr.index);
                if (Preferences::HasStoredCredentials(prov)) {
                    const auto& st = usageSlots_[static_cast<size_t>(hr.index)];
                    if (!st.loading) {
                        StartUsageQuery(prov, ocr, st.liveAttempted, true);
                    }
                } else {
                    ScrollToSection(Section::Suppliers, true);
                }
            }
            break;
        }

        case ControlKind::JumpToSuppliers:
            ScrollToSection(Section::Suppliers, true);
            break;

        case ControlKind::OcrProviderCombo:
            OpenOcrProviderMenu(hr.rect);
            break;

        case ControlKind::SupplierRowHeader:
            ToggleExpandSupplier(hr.strId);
            break;

        case ControlKind::AddSupplierBtn:
            OpenAddSupplierMenu(hr.rect);
            break;

        case ControlKind::EditorAllowKeyless:
            editorAllowKeyless_ = !editorAllowKeyless_;
            editorFields_[3].placeholder = editorAllowKeyless_ ? L"免 Key 模式下可留空" : L"sk-...";
            editorDirty_ = true;
            SyncCurrentDraft();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;

        case ControlKind::EditorFieldCopy:
            if (hr.index >= 0 && hr.index < editorFieldCount_) {
                const auto& txt = editorFields_[static_cast<size_t>(hr.index)].text;
                if (!txt.empty()) {
                    if (WriteClipboardText(hwnd_, txt)) {
                        editorFeedback_ = L"已复制到剪贴板";
                        editorFeedbackIsError_ = false;
                    } else {
                        editorFeedback_ = L"无法写入剪贴板，请重试。";
                        editorFeedbackIsError_ = true;
                    }
                    editorFeedbackUntilTick_ = TickMs() + 2000;
                    BuildLayout();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    UpdateAnimationTimer();
                }
            }
            break;

        case ControlKind::EditorFieldPaste:
            if (hr.index >= 0 && hr.index < editorFieldCount_) {
                std::wstring clip;
                if (!ReadClipboardText(hwnd_, clip)) {
                    editorFeedback_ = L"无法读取剪贴板，请重试。";
                    editorFeedbackIsError_ = true;
                    editorFeedbackUntilTick_ = TickMs() + 2000;
                } else {
                    std::wstring trimmed = TrimWide(clip);
                    if (trimmed.empty()) {
                        editorFeedback_ = L"剪贴板中没有可粘贴的文字。";
                        editorFeedbackIsError_ = true;
                        editorFeedbackUntilTick_ = TickMs() + 2000;
                    } else {
                        std::wstring clean;
                        clean.reserve(trimmed.size());
                        for (wchar_t ch : trimmed) {
                            if (ch != L'\r' && ch != L'\n') clean.push_back(ch);
                        }
                        editorFields_[static_cast<size_t>(hr.index)].SetText(std::move(clean));
                        editorDirty_ = true;
                        SyncCurrentDraft();
                        focusedField_ = hr.index;
                        caretBlinkResetTick_ = TickMs();
                        editorFeedback_.clear();
                    }
                }
                BuildLayout();
                InvalidateRect(hwnd_, nullptr, FALSE);
                UpdateAnimationTimer();
            }
            break;

        case ControlKind::EditorSaveBtn:
            SaveExpandedSupplier();
            break;

        case ControlKind::EditorClearKeyBtn:
            ClearExpandedSupplierSecrets();
            break;

        case ControlKind::EditorDeleteBtn:
            DeleteSupplier(hr.strId);
            break;

        case ControlKind::UrlLink:
            if (!OpenExternalUrl(hwnd_, hr.url) && hr.url == L"ms-settings:startupapps") {
                startupStatus_ = L"无法打开 Windows 启动应用设置。";
                BuildLayout();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            break;

        case ControlKind::ShortcutRecordBtn:
            BeginShortcutRecording(static_cast<Command>(hr.index));
            break;

        case ControlKind::RestoreShortcutsBtn:
            RestoreDefaultShortcuts();
            break;

        case ControlKind::StartupToggle: {
            bool next = !startupEnabled_;
            try {
                StartupRegistration::SetConfigured(next);
                startupEnabled_ = StartupRegistration::IsConfigured();
                startupStatus_.clear();
            } catch (const std::exception& ex) {
                startupStatus_ = L"无法更新开机自启设置。" + ToWide(ex.what());
            }
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;
        }

        case ControlKind::LightweightToggle:
            preferences_.lightweightMode = !preferences_.lightweightMode;
            SaveAndNotify();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;

        default:
            break;
    }
}

void SettingsWindow::OnMouseWheel(int delta) {
    PopupMenu::DismissActive();
    float viewH = std::max(1.0f, winHeightDip_ - kCaptionHeightDip);
    float maxScroll = std::max(0.0f, contentHeight_ - viewH);
    if (maxScroll <= 0.5f) return;

    scrollAnimating_ = false;
    float step = -static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA) * 56.0f;
    float next = std::clamp(scrollOffset_ + step, 0.0f, maxScroll);
    if (std::fabs(next - scrollOffset_) > 0.1f) {
        scrollOffset_ = next;
        scrollbarVisibleUntilTick_ = TickMs() + 1000;
        UpdateActiveSectionFromScroll();
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
    }
}

// ==================== WIN32 WINDOW PROCEDURE ====================

LRESULT CALLBACK SettingsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SettingsWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<SettingsWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) {
                if (IsZoomed(hwnd)) {
                    auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                    POINT center{(params->rgrc[0].left + params->rgrc[0].right) / 2,
                                 (params->rgrc[0].top + params->rgrc[0].bottom) / 2};
                    params->rgrc[0] = GetMonitorWorkArea(center);
                }
                return 0;
            }
            break;
        }

        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT wndRc{};
            GetWindowRect(hwnd, &wndRc);

            float scale = GetWindowDpiScale(hwnd);
            if (!IsZoomed(hwnd)) {
                int border = std::max(5, static_cast<int>(std::lround(6.0f * scale)));
                bool left   = (pt.x < wndRc.left + border);
                bool right  = (pt.x >= wndRc.right - border);
                bool top    = (pt.y < wndRc.top + border);
                bool bottom = (pt.y >= wndRc.bottom - border);

                if (top && left)     return HTTOPLEFT;
                if (top && right)    return HTTOPRIGHT;
                if (bottom && left)  return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (left)            return HTLEFT;
                if (right)           return HTRIGHT;
                if (top)             return HTTOP;
                if (bottom)          return HTBOTTOM;
            }

            POINT cliPt = pt;
            ScreenToClient(hwnd, &cliPt);
            float dipX = static_cast<float>(cliPt.x) / scale;
            float dipY = static_cast<float>(cliPt.y) / scale;

            int hit = self->HitTestRegion(dipX, dipY);
            if (hit < 0) {
                if (dipY < kCaptionHeightDip || dipX < kSidebarWidthDip) {
                    return HTCAPTION;
                }
            }
            return HTCLIENT;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            float scale = GetWindowDpiScale(hwnd);
            mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(kMinWinWidthDip * scale));
            mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(kMinWinHeightDip * scale));
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_MOVE:
            PopupMenu::DismissActive();
            break;

        case WM_SIZE: {
            PopupMenu::DismissActive();
            if (wParam != SIZE_MINIMIZED) {
                float dpi = static_cast<float>(GetDpiForWindow(hwnd));
                float scale = dpi / 96.0f;
                UINT pxW = LOWORD(lParam);
                UINT pxH = HIWORD(lParam);
                self->renderer_.Resize(pxW, pxH, dpi);
                self->winWidthDip_ = static_cast<float>(pxW) / scale;
                self->winHeightDip_ = static_cast<float>(pxH) / scale;
                self->BuildLayout();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_DPICHANGED: {
            PopupMenu::DismissActive();
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd, nullptr,
                         suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            self->BuildLayout();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_ACTIVATE: {
            if (LOWORD(wParam) == WA_INACTIVE) {
                if (self->recordingCommand_.has_value()) {
                    self->shortcutStatus_.clear();
                    self->shortcutStatusIsError_ = false;
                    self->CancelShortcutRecording(true);
                }
            } else if (self->IsVisible()) {
                self->ReadStartupSetting();
                self->RefreshVisibleUsageRings();
                self->BuildLayout();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }

        case WM_SETTINGCHANGE: {
            self->palette_ = ThemePalette::Detect();
            self->ApplyThemeAndBackdrop();
            self->UpdateAnimationTimer();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            self->Render();
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_TIMER: {
            if (wParam == kTimerUiAnim) {
                if (self->scrollAnimating_) {
                    uint64_t elapsed = TickMs() - self->scrollAnimBeginTick_;
                    float t = std::clamp(static_cast<float>(elapsed) / 170.0f, 0.0f, 1.0f);
                    float eased = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
                    self->scrollOffset_ = self->scrollAnimStart_ +
                                          (self->scrollAnimTarget_ - self->scrollAnimStart_) * eased;
                    if (t >= 1.0f) {
                        self->scrollOffset_ = self->scrollAnimTarget_;
                        self->scrollAnimating_ = false;
                        self->UpdateActiveSectionFromScroll();
                    }
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                self->UpdateAnimationTimer();
                return 0;
            }
            if (wParam == kTimerShortcutCommit) {
                KillTimer(hwnd, kTimerShortcutCommit);
                if (self->recordingCommand_.has_value() &&
                    !self->changingShortcut_ &&
                    self->recPendingShortcut_.has_value() &&
                    self->recPendingShortcut_->IsValid()) {
                    self->CommitRecordedShortcut(*self->recordingCommand_, *self->recPendingShortcut_);
                }
                return 0;
            }
            break;
        }

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            float scale = GetWindowDpiScale(hwnd);
            self->OnMouseMove(static_cast<float>(GET_X_LPARAM(lParam)) / scale,
                              static_cast<float>(GET_Y_LPARAM(lParam)) / scale,
                              (wParam & MK_LBUTTON) != 0);
            return 0;
        }

        case WM_MOUSELEAVE:
            self->lastMouseDipX_ = -1.0f;
            self->lastMouseDipY_ = -1.0f;
            self->tooltip_.Hide();
            if (self->hoveredHit_ != -1) {
                self->hoveredHit_ = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            float scale = GetWindowDpiScale(hwnd);
            self->OnLeftButtonDown(static_cast<float>(GET_X_LPARAM(lParam)) / scale,
                                   static_cast<float>(GET_Y_LPARAM(lParam)) / scale,
                                   (wParam & MK_SHIFT) != 0,
                                   msg == WM_LBUTTONDBLCLK);
            return 0;
        }

        case WM_LBUTTONUP: {
            float scale = GetWindowDpiScale(hwnd);
            self->OnLeftButtonUp(static_cast<float>(GET_X_LPARAM(lParam)) / scale,
                                 static_cast<float>(GET_Y_LPARAM(lParam)) / scale);
            return 0;
        }

        case WM_MBUTTONDOWN:
            if (self->HandleRecorderMouse(MouseShortcutButton::Middle)) return 0;
            break;

        case WM_XBUTTONDOWN: {
            MouseShortcutButton btn = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1)
                                          ? MouseShortcutButton::XButton1
                                          : MouseShortcutButton::XButton2;
            if (self->HandleRecorderMouse(btn)) return TRUE;
            break;
        }

        case WM_MOUSEWHEEL:
            self->OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam));
            return 0;

        case WM_IME_STARTCOMPOSITION:
            if (self->focusedField_ >= 0 && self->focusedField_ < self->editorFieldCount_) {
                self->editorFields_[static_cast<size_t>(self->focusedField_)].UpdateImeWindow(
                    hwnd, GetWindowDpiScale(hwnd));
            }
            break;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            if (self->recordingCommand_.has_value()) {
                if (self->HandleRecorderKey(msg, static_cast<uint32_t>(wParam), lParam)) {
                    return 0;
                }
            }
            if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
                bool ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                bool shift = (GetKeyState(VK_SHIFT)   & 0x8000) != 0;
                bool alt   = (GetKeyState(VK_MENU)    & 0x8000) != 0;

                if (ctrl && !shift && !alt) {
                    if (wParam == 'W') {
                        self->Dismiss();
                        return 0;
                    }
                    if (wParam == 'M') {
                        ShowWindow(hwnd, SW_MINIMIZE);
                        return 0;
                    }
                    if (wParam == 'H') {
                        if (self->onHideAllWindows_) self->onHideAllWindows_();
                        else self->Dismiss();
                        return 0;
                    }
                    if (wParam == 'Q') {
                        if (self->onQuitApp_) self->onQuitApp_();
                        return 0;
                    }
                }

                if (self->focusedField_ >= 0 && self->focusedField_ < self->editorFieldCount_) {
                    if (wParam == VK_TAB && self->editorFieldCount_ > 1) {
                        int step = shift ? -1 : 1;
                        int next = self->focusedField_;
                        for (int tries = 0; tries < self->editorFieldCount_; ++tries) {
                            next = (next + step + self->editorFieldCount_) % self->editorFieldCount_;
                            if (self->editorFields_[static_cast<size_t>(next)].enabled) break;
                        }
                        self->focusedField_ = next;
                        self->editorFields_[static_cast<size_t>(next)].SelectAll();
                        self->caretBlinkResetTick_ = TickMs();
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                    if (wParam == VK_RETURN && !ctrl && !shift && !alt) {
                        self->SaveExpandedSupplier();
                        return 0;
                    }
                    if (wParam == VK_ESCAPE && !ctrl && !shift && !alt) {
                        self->focusedField_ = -1;
                        InvalidateRect(hwnd, nullptr, FALSE);
                        self->UpdateAnimationTimer();
                        return 0;
                    }
                    auto& field = self->editorFields_[static_cast<size_t>(self->focusedField_)];
                    std::wstring before = field.text;
                    if (field.OnKeyDown(hwnd, static_cast<UINT>(wParam), ctrl, shift)) {
                        if (field.text != before) {
                            self->editorDirty_ = true;
                            self->SyncCurrentDraft();
                        }
                        self->caretBlinkResetTick_ = TickMs();
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    }
                } else {
                    if (wParam == VK_ESCAPE && !ctrl && !shift && !alt) {
                        self->Dismiss();
                        return 0;
                    }
                }
            }
            break;
        }

        case WM_CHAR: {
            if (self->recordingCommand_.has_value()) return 0;
            if (self->focusedField_ >= 0 && self->focusedField_ < self->editorFieldCount_) {
                auto& field = self->editorFields_[static_cast<size_t>(self->focusedField_)];
                std::wstring before = field.text;
                if (field.OnChar(static_cast<wchar_t>(wParam))) {
                    if (field.text != before) {
                        self->editorDirty_ = true;
                        self->SyncCurrentDraft();
                    }
                    self->caretBlinkResetTick_ = TickMs();
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            break;
        }

        case WM_KILLFOCUS:
            if (self->recordingCommand_.has_value() && !self->changingShortcut_) {
                self->shortcutStatus_.clear();
                self->shortcutStatusIsError_ = false;
                self->CancelShortcutRecording(true);
            }
            break;

        case WM_APP_USAGE_RESULT: {
            std::unique_ptr<AsyncUsagePayload> p(reinterpret_cast<AsyncUsagePayload*>(lParam));
            if (p && p->slotIndex >= 0 && p->slotIndex < 4) {
                auto& st = self->usageSlots_[static_cast<size_t>(p->slotIndex)];
                if (p->version == st.version) {
                    st.loading = false;
                    st.loaded = true;
                    st.liveAttempted = st.liveAttempted || p->liveAttempted;
                    if (p->used.has_value()) {
                        st.used = p->used;
                        st.checkedAt = p->checkedAt;
                    }
                    st.note = std::move(p->note);
                    st.error = std::move(p->error);
                    self->BuildLayout();
                    if (self->lastMouseDipX_ >= 0.0f && self->lastMouseDipY_ >= 0.0f) {
                        int hit = self->HitTestRegion(self->lastMouseDipX_, self->lastMouseDipY_);
                        if (hit >= 0) {
                            self->tooltip_.UpdateText(hwnd, self->hitRegions_[static_cast<size_t>(hit)].tooltip);
                        }
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }

        case WM_APP_SHORTCUT_RESULT: {
            std::unique_ptr<AsyncShortcutPayload> p(reinterpret_cast<AsyncShortcutPayload*>(lParam));
            if (p && p->seq == self->shortcutReqSeq_) {
                self->changingShortcut_ = false;
                if (p->error.empty()) {
                    if (p->isRestore) {
                        self->preferences_.bindings.clear();
                    } else {
                        self->preferences_.bindings[p->command] = p->binding;
                        self->recordingCommand_.reset();
                        self->recPendingShortcut_.reset();
                        self->recPromptOverride_.clear();
                    }
                    self->unavailableCommands_ = std::move(p->unavailable);
                    self->shortcutStatus_.clear();
                    self->shortcutStatusIsError_ = false;
                    if (self->onPreferencesChanged_) {
                        self->onPreferencesChanged_(self->preferences_);
                    }
                } else {
                    if (!p->isRestore && self->recordingCommand_.has_value()) {
                        self->recPeakMods_ = 0;
                        self->recSawNonModifier_ = false;
                        self->recPendingShortcut_.reset();
                        self->recPromptOverride_.clear();
                    }
                    self->shortcutStatus_ = ToWide(p->error);
                    self->shortcutStatusIsError_ = true;
                }
                self->BuildLayout();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_APP_DESTROY_SELF:
            self->Destroy();
            return 0;

        case WM_CLOSE:
            self->Dismiss();
            return 0;

        case WM_NCDESTROY: {
            MSG queued{};
            while (PeekMessageW(&queued, hwnd, WM_APP_USAGE_RESULT, WM_APP_SHORTCUT_RESULT, PM_REMOVE)) {
                if (queued.message == WM_APP_USAGE_RESULT) {
                    delete reinterpret_cast<AsyncUsagePayload*>(queued.lParam);
                } else if (queued.message == WM_APP_SHORTCUT_RESULT) {
                    delete reinterpret_cast<AsyncShortcutPayload*>(queued.lParam);
                }
            }
            self->hwnd_ = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace luqri
