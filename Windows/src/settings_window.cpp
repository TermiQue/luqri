#include "settings_window.hpp"
#include "providers.hpp"
#include "quota.hpp"

#include <bit>
#include <dwmapi.h>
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
constexpr float kMaxContentWidth   = 520.0f;
constexpr float kCardRadiusDip     = 6.0f;
constexpr float kCardPadXDip       = 12.0f;
constexpr float kRowHeightDip      = 38.0f;
constexpr float kSectionSpacingDip = 28.0f;

struct NavEntry {
    SettingsWindow::Section section;
    int iconResId;
    const wchar_t* title;
};

constexpr std::array<NavEntry, 7> kNavEntries{{
    {SettingsWindow::Section::Translation, IDR_SVG_LANGUAGES,    L"翻译服务"},
    {SettingsWindow::Section::Ocr,         IDR_SVG_SCAN_TEXT,    L"OCR 服务"},
    {SettingsWindow::Section::Suppliers,   IDR_SVG_SERVER,       L"供应商"},
    {SettingsWindow::Section::Shortcuts,   IDR_SVG_KEYBOARD,     L"快捷键"},
    {SettingsWindow::Section::Permissions, IDR_SVG_SHIELD_CHECK, L"系统权限"},
    {SettingsWindow::Section::RunningMode, IDR_SVG_SETTINGS_2,   L"运行模式"},
    {SettingsWindow::Section::About,       IDR_SVG_INFO,         L"关于"},
}};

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

    for (auto& f : editorFields_) {
        f.onChanged = [this]() {
            editorDirty_ = true;
            SyncCurrentDraft();
            if (hwnd_ && IsWindow(hwnd_)) {
                BuildLayout();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        };
    }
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

std::pair<CloudProvider, bool> SettingsWindow::SlotToProviderAndMode(int slot) noexcept {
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

    SetWindowCloaked(hwnd_, true);
    ApplyThemeAndBackdrop();

    // Apply custom WM_NCCALCSIZE borderless frame first, then size exact client DIP dimensions
    float actualScale = GetWindowDpiScale(hwnd_);
    int exactW = std::min<int>(work.right - work.left - 8, static_cast<int>(std::lround(780.0f * actualScale)));
    int exactH = std::min<int>(work.bottom - work.top - 8, static_cast<int>(std::lround(590.0f * actualScale)));
    int exactX = work.left + ((work.right - work.left) - exactW) / 2;
    int exactY = work.top + ((work.bottom - work.top) - exactH) / 2;
    SetWindowPos(hwnd_, nullptr, exactX, exactY, exactW, exactH,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);

    renderer_.Attach(hwnd_, true);
    tooltip_.Init(hwnd_);

    RECT cli{};
    GetClientRect(hwnd_, &cli);
    winWidthDip_ = static_cast<float>(cli.right - cli.left) / actualScale;
    winHeightDip_ = static_cast<float>(cli.bottom - cli.top) / actualScale;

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
        CommitOrSyncExpandedDraft();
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
        SetWindowCloaked(hwnd_, false);
    } else if (!wasVisible || IsWindowCloaked(hwnd_)) {
        SetWindowCloaked(hwnd_, true);
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        Render();
        ValidateRect(hwnd_, nullptr);
        GdiFlush();
        SetWindowCloaked(hwnd_, false);
        Render();
    } else {
        ShowWindow(hwnd_, SW_SHOW);
    }
    SetForegroundWindow(hwnd_);

    RefreshVisibleUsageRings();
}

void SettingsWindow::Dismiss() {
    if (!expandedSupplierId_.empty() && editorDirty_) {
        CommitOrSyncExpandedDraft();
    }
    CancelShortcutRecording(true);
    PopupMenu::DismissActive();
    tooltip_.Hide();
    focusedField_ = -1;

    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (timerRunning_) {
        KillTimer(hwnd_, kTimerUiAnim);
        timerRunning_ = false;
        timerIntervalMs_ = 0;
    }
    ShowWindow(hwnd_, SW_HIDE);
    PostMessageW(hwnd_, WM_APP_DESTROY_SELF, 0, 0);
}

void SettingsWindow::Destroy() noexcept {
    CancelShortcutRecording(false);
    PopupMenu::DismissActive();
    for (auto& st : usageSlots_) {
        ++st.version;
        st.querying = false;
    }

    if (hwnd_ && IsWindow(hwnd_)) {
        if (timerRunning_) {
            KillTimer(hwnd_, kTimerUiAnim);
            timerRunning_ = false;
            timerIntervalMs_ = 0;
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

void SettingsWindow::UpdateAutoUpdateStatus(UpdateStatusSnapshot status) {
    updateStatus_ = std::move(status);
    if (hwnd_ && IsWindow(hwnd_)) {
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
    if (session_ && !session_->IsClosed()) {
        WindowMessage syncMsg;
        syncMsg.action = WindowAction::PreferencesUpdated;
        session_->TrySend(syncMsg);
    }
}

void SettingsWindow::BuildLayout() {
    LayoutOrPaint(false);
}

void SettingsWindow::LayoutOrPaint(bool paint) {
    uint64_t now = TickMs();
    if (!paint) {
        hitRegions_.clear();
        hitRegions_.reserve(72);
    }
    int paintHitCursor = 0;

    struct HitFeedback {
        bool hovered = false;
        bool pressed = false;
    };

    auto registerHit = [&](ControlKind kind, D2D1_RECT_F rc, bool scrollable,
                           bool enabled = true,
                           int index = 0, std::string strId = {},
                           std::wstring url = {}, std::wstring tip = {}) -> HitFeedback {
        int idx = 0;
        if (!paint) {
            idx = static_cast<int>(hitRegions_.size());
            HitRegion hr;
            hr.kind = kind;
            hr.rect = rc;
            hr.scrollable = scrollable;
            hr.enabled = enabled;
            hr.index = index;
            hr.strId = std::move(strId);
            hr.url = std::move(url);
            hr.tooltip = std::move(tip);
            hitRegions_.push_back(std::move(hr));
        } else {
            idx = paintHitCursor++;
        }
        bool hov = enabled && (idx == hoveredHit_);
        bool prs = hov && (idx == pressedHit_);
        return {hov, prs};
    };

    const float W = std::max(kMinWinWidthDip, winWidthDip_);
    const float H = std::max(kMinWinHeightDip, winHeightDip_);

    // ==================== 1. LEFT FROSTED-GLASS SIDEBAR ====================
    if (paint) {
        renderer_.SetClearTypeText(false);
        renderer_.Clear(renderer_.IsDrawingToDC() ? palette_.surface : D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        D2D1_RECT_F sideRc = D2D1::RectF(0.0f, 0.0f, kSidebarWidthDip, H);
        renderer_.FillRect(sideRc, (frostedActive_ && !renderer_.IsDrawingToDC())
                                       ? palette_.sidebarTint
                                       : palette_.sidebarFallback);

        // Brand header: AppIcon + "Luqri" + version badge
        D2D1_RECT_F logoRc = D2D1::RectF(18.0f, 20.0f, 40.0f, 42.0f);
        renderer_.DrawAppIcon(logoRc);

        D2D1_SIZE_F brandSz = renderer_.MeasureText(L"Luqri", 120.0f, 15.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
        float brandLeft = 47.0f;
        float brandWidth = std::ceil(brandSz.width);
        renderer_.DrawTextStr(L"Luqri",
                              D2D1::RectF(brandLeft, 17.0f, brandLeft + brandWidth + 6.0f, 45.0f),
                              15.5f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

        const std::wstring verBadgeText = L"v" LUQRI_VERSION_WSTR;
        D2D1_SIZE_F verSz = renderer_.MeasureText(verBadgeText, 120.0f, 11.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
        float badgeLeft = brandLeft + brandWidth + 7.0f;
        float badgeW = std::max(40.0f, std::ceil(verSz.width) + 12.0f);
        D2D1_RECT_F badgeRc = D2D1::RectF(badgeLeft, 22.5f, badgeLeft + badgeW, 40.0f);
        renderer_.FillRounded(badgeRc, 4.0f, palette_.badgeFill);
        renderer_.DrawTextStr(verBadgeText, badgeRc, 11.0f, palette_.muted,
                              DWRITE_FONT_WEIGHT_SEMI_BOLD,
                              DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    float navY = 60.0f;
    for (const auto& nav : kNavEntries) {
        D2D1_RECT_F pillRc = D2D1::RectF(10.0f, navY, kSidebarWidthDip - 10.0f, navY + 35.0f);
        auto [hov, prs] = registerHit(ControlKind::NavPill, pillRc, false, true, static_cast<int>(nav.section));
        (void)prs;
        bool active = (activeSection_ == nav.section);

        if (paint) {
            if (active) {
                renderer_.FillRounded(pillRc, 6.0f, palette_.navActive);
            } else if (hov) {
                renderer_.FillRounded(pillRc, 6.0f, palette_.navHover);
            }

            D2D1_COLOR_F fg = active ? palette_.ink : (hov ? palette_.ink : palette_.muted);
            float midY = (pillRc.top + pillRc.bottom) * 0.5f;
            D2D1_RECT_F icRc = D2D1::RectF(pillRc.left + 12.0f, midY - 7.5f,
                                           pillRc.left + 27.0f, midY + 7.5f);
            renderer_.DrawSvg(nav.iconResId, icRc, fg, active ? 1.45f : 1.25f);

            renderer_.DrawTextStr(nav.title,
                                  D2D1::RectF(icRc.right + 10.0f, pillRc.top,
                                              pillRc.right - 10.0f, pillRc.bottom),
                                  13.0f, fg,
                                  active ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL);
        }
        navY += 38.0f;
    }

    const bool hasSidebarUpgrade =
        updateStatus_.phase == UpdatePhase::Available ||
        updateStatus_.phase == UpdatePhase::Downloading ||
        updateStatus_.phase == UpdatePhase::Verifying ||
        updateStatus_.phase == UpdatePhase::ReadyToApply ||
        updateStatus_.phase == UpdatePhase::Applying;
    if (hasSidebarUpgrade) {
        D2D1_RECT_F upgRc = D2D1::RectF(14.0f, H - 44.0f, 44.0f, H - 14.0f);
        std::wstring verLabel = updateStatus_.latestVersion.empty()
                                    ? L"新版本"
                                    : (L"v" + ToWide(updateStatus_.latestVersion));
        bool upgClickable = (updateStatus_.phase == UpdatePhase::Available ||
                             updateStatus_.phase == UpdatePhase::ReadyToApply);
        std::wstring upgTip;
        if (updateStatus_.phase == UpdatePhase::Downloading) {
            upgTip = (updateStatus_.progressPercent >= 0)
                         ? (L"正在下载更新包 " + verLabel + L"… " + std::to_wstring(updateStatus_.progressPercent) + L"%")
                         : (L"正在下载更新包 " + verLabel + L"…");
        } else if (updateStatus_.phase == UpdatePhase::Verifying) {
            upgTip = L"正在校验更新包 " + verLabel + L"…";
        } else if (updateStatus_.phase == UpdatePhase::Applying) {
            upgTip = L"正在应用热更新并重启…";
        } else if (updateStatus_.phase == UpdatePhase::ReadyToApply) {
            upgTip = L"新版本 " + verLabel + L" 已就绪，点击立即热更新";
        } else {
            upgTip = updateStatus_.manualUpgradeRequired
                         ? (L"发现新版本 " + verLabel + L"，点击前往下载")
                         : (L"发现新版本 " + verLabel + L"，点击立即热更新");
        }
        auto upgFb = registerHit(ControlKind::SidebarUpgradeBtn, upgRc, false, true,
                                 upgClickable ? 1 : 0, {}, {}, upgTip);
        if (paint) {
            D2D1_COLOR_F pillBg = (upgClickable && upgFb.pressed)
                                      ? WithAlpha(palette_.accent, 0.28f)
                                      : ((upgClickable && upgFb.hovered)
                                             ? WithAlpha(palette_.accent, 0.22f)
                                             : WithAlpha(palette_.accent, 0.14f));
            renderer_.FillRounded(upgRc, 6.0f, pillBg);
            float cx = (upgRc.left + upgRc.right) * 0.5f;
            float cy = (upgRc.top + upgRc.bottom) * 0.5f;
            float iconAlpha = upgClickable ? 1.0f : 0.65f;
            renderer_.DrawSvg(IDR_SVG_CIRCLE_ARROW_UP,
                              D2D1::RectF(cx - 8.5f, cy - 8.5f, cx + 8.5f, cy + 8.5f),
                              WithAlpha(palette_.accent, iconAlpha), 1.45f);
        }
    }

    if (paint) {
        // Opaque right content background (switches to ClearType when drawing to non-premultiplied DC)
        D2D1_RECT_F rightBgRc = D2D1::RectF(kSidebarWidthDip, 0.0f, W, H);
        renderer_.FillRect(rightBgRc, palette_.surface);
        renderer_.DrawLine(kSidebarWidthDip + 0.5f, 0.0f, kSidebarWidthDip + 0.5f, H,
                           palette_.sidebarBorder, 1.0f);
        renderer_.SetClearTypeText(true);
    }

    // ==================== 2. TOP-RIGHT CAPTION BUTTONS ====================
    float capBtnW = 44.0f;
    float capBtnH = 32.0f;
    D2D1_RECT_F closeRc = D2D1::RectF(W - capBtnW, 0.0f, W, capBtnH);
    D2D1_RECT_F maxRc   = D2D1::RectF(closeRc.left - capBtnW, 0.0f, closeRc.left, capBtnH);
    D2D1_RECT_F minRc   = D2D1::RectF(maxRc.left - capBtnW, 0.0f, maxRc.left, capBtnH);

    auto minFb   = registerHit(ControlKind::WinMinimize, minRc, false, true, 0, {}, {}, L"最小化");
    auto maxFb   = registerHit(ControlKind::WinMaximize, maxRc, false, true, 0, {}, {},
                               (hwnd_ && IsZoomed(hwnd_)) ? L"还原" : L"最大化");
    auto closeFb = registerHit(ControlKind::WinClose, closeRc, false, true, 0, {}, {}, L"关闭");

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

    const D2D1_COLOR_F dividerCol = WithAlpha(palette_.line, 0.55f);

    auto drawCardPlate = [&](const D2D1_RECT_F& contentRc) {
        if (!paint) return;
        renderer_.FillRounded(toScreenY(contentRc), kCardRadiusDip, palette_.settingsCard);
    };

    auto drawRowDivider = [&](float contentY) {
        if (!paint) return;
        float sy = std::round(contentY - scrollOffset_) + 0.5f;
        renderer_.DrawLine(colLeft + kCardPadXDip, sy, colRight - kCardPadXDip, sy, dividerCol, 1.0f);
    };

    auto drawSectionTitle = [&](Section sec, float& y, const wchar_t* title) {
        sectionTopY_[static_cast<size_t>(sec)] = std::max(0.0f, y - (kCaptionHeightDip + 8.0f));
        if (paint) {
            D2D1_RECT_F tr = toScreenY(D2D1::RectF(colLeft + 10.0f, y, colRight, y + 20.0f));
            renderer_.DrawTextStr(title, tr, 13.5f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        }
        y += 28.0f;
    };

    // Original Windows borderless ComboBox: right-aligned label + 19x19 circular ButtonFill chevron-down
    auto measureComboRect = [&](float rowY, std::wstring_view label) -> D2D1_RECT_F {
        D2D1_SIZE_F sz = renderer_.MeasureText(label, 240.0f, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, false);
        float w = std::max(100.0f, std::ceil(sz.width) + 36.0f);
        float top = rowY + (kRowHeightDip - 26.0f) * 0.5f;
        float rightEdge = colRight - kCardPadXDip;
        return D2D1::RectF(rightEdge - w, top, rightEdge, top + 26.0f);
    };

    auto drawOriginalCombo = [&](const D2D1_RECT_F& contentRc, std::wstring_view label, HitFeedback fb) {
        if (!paint) return;
        D2D1_RECT_F rc = toScreenY(contentRc);
        if (fb.hovered) {
            renderer_.FillRounded(rc, 4.5f, fb.pressed ? WithAlpha(palette_.hover, 0.78f) : palette_.hover);
        }
        float midY = (rc.top + rc.bottom) * 0.5f;
        D2D1_RECT_F circleRc = D2D1::RectF(rc.right - 21.0f, midY - 9.5f, rc.right - 2.0f, midY + 9.5f);
        renderer_.FillRounded(circleRc, 9.5f, palette_.buttonFill);
        D2D1_RECT_F chevRc = D2D1::RectF(circleRc.left + 4.5f, circleRc.top + 4.5f,
                                         circleRc.right - 4.5f, circleRc.bottom - 4.5f);
        renderer_.DrawSvg(IDR_SVG_CHEVRON_DOWN, chevRc, palette_.ink, 1.25f);

        renderer_.DrawTextStr(label,
                              D2D1::RectF(rc.left + 4.0f, rc.top, rc.right - 28.0f, rc.bottom),
                              13.0f, palette_.ink, DWRITE_FONT_WEIGHT_NORMAL,
                              DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
    };

    // Original Windows FlatButton
    auto drawFlatButton = [&](const D2D1_RECT_F& contentRc, std::wstring_view label,
                              HitFeedback fb, bool enabled = true, bool danger = false,
                              bool monospace = false, int leadSvg = 0) {
        if (!paint) return;
        D2D1_RECT_F rc = toScreenY(contentRc);
        float alpha = !enabled ? 0.45f : (fb.pressed ? 0.75f : 1.0f);
        renderer_.FillRounded(rc, 4.5f, WithAlpha(palette_.buttonFill, alpha));
        if (fb.hovered && enabled) {
            renderer_.StrokeRounded(rc, 4.5f, palette_.focusRing, 1.0f);
        }
        D2D1_COLOR_F fg = WithAlpha(danger ? palette_.danger : palette_.ink, alpha);
        if (leadSvg != 0) {
            float iconSz = 13.0f;
            D2D1_SIZE_F tsz = renderer_.MeasureText(label, 200.0f, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, false);
            float totalW = iconSz + 5.0f + tsz.width;
            float startX = (rc.left + rc.right - totalW) * 0.5f;
            float midY = (rc.top + rc.bottom) * 0.5f;
            renderer_.DrawSvg(leadSvg,
                              D2D1::RectF(startX, midY - iconSz * 0.5f, startX + iconSz, midY + iconSz * 0.5f),
                              fg, 1.25f);
            renderer_.DrawTextStr(label,
                                  D2D1::RectF(startX + iconSz + 5.0f, rc.top, rc.right - 6.0f, rc.bottom),
                                  13.0f, fg, DWRITE_FONT_WEIGHT_NORMAL);
        } else {
            renderer_.DrawTextStr(label, rc, 13.0f, fg, DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                  true, false, monospace);
        }
    };

    // Original Windows IconButton (26x26 transparent, Hover plate on mouse-over)
    auto drawIconButton = [&](const D2D1_RECT_F& contentRc, int svgId, HitFeedback fb, bool enabled = true) {
        if (!paint) return;
        D2D1_RECT_F rc = toScreenY(contentRc);
        if (fb.hovered && enabled) {
            renderer_.FillRounded(rc, 4.5f, fb.pressed ? WithAlpha(palette_.hover, 0.75f) : palette_.hover);
        }
        float alpha = !enabled ? 0.45f : (fb.pressed ? 0.75f : 1.0f);
        float cx = (rc.left + rc.right) * 0.5f;
        float cy = (rc.top + rc.bottom) * 0.5f;
        renderer_.DrawSvg(svgId, D2D1::RectF(cx - 7.0f, cy - 7.0f, cx + 7.0f, cy + 7.0f),
                          WithAlpha(palette_.ink, alpha), 1.25f);
    };

    // Hyperlink inline text ("开通", "计费", helper links)
    auto measureInlineLinkWidth = [&](std::wstring_view text, float fontSize = 11.5f) -> float {
        D2D1_SIZE_F sz = renderer_.MeasureText(text, 200.0f, fontSize, DWRITE_FONT_WEIGHT_NORMAL, false);
        return std::ceil(sz.width) + 4.0f;
    };

    auto drawInlineLink = [&](float& cursorX, float rowMidY, std::wstring_view text,
                              const std::wstring& url, float fontSize = 11.5f) {
        float w = measureInlineLinkWidth(text, fontSize);
        D2D1_RECT_F rc = D2D1::RectF(cursorX, rowMidY - 10.0f, cursorX + w, rowMidY + 10.0f);
        auto fb = registerHit(ControlKind::UrlLink, rc, true, true, 0, {}, url);
        if (paint) {
            D2D1_RECT_F sRc = toScreenY(rc);
            renderer_.DrawTextStr(text, sRc, fontSize, palette_.accent,
                                  DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if (fb.hovered) {
                float uy = std::round(sRc.bottom - 2.5f) + 0.5f;
                renderer_.DrawLine(sRc.left + 2.0f, uy, sRc.right - 2.0f, uy, palette_.accent, 1.0f);
            }
        }
        cursorX += w + 5.0f;
    };

    // Original Windows 16x16 pure-blue Usage Ring (radius=6.5, stroke=3.0)
    auto drawUsageRingWidget = [&](float centerX, float centerY, CloudProvider provider, bool ocr) {
        int slot = UsageSlotIndex(provider, ocr);
        if (slot < 0) return;

        D2D1_RECT_F hitRc = D2D1::RectF(centerX - 11.0f, centerY - 11.0f, centerX + 11.0f, centerY + 11.0f);
        registerHit(ControlKind::UsageRingHover, hitRc, true, true, slot);

        if (paint) {
            const auto& st = usageSlots_[static_cast<size_t>(slot)];
            double frac = (st.used.has_value() && st.limit > 0.0)
                              ? std::clamp(*st.used / st.limit, 0.0, 1.0)
                              : 0.0;
            renderer_.DrawUsageRing(centerX, centerY - scrollOffset_, 6.5f, 3.0f,
                                    frac, palette_.line, palette_.accent);
        }
    };

    float y = kCaptionHeightDip + 8.0f;

    // -------------------- SECTION 1: 翻译服务 (Single Unified Card!) --------------------
    drawSectionTitle(Section::Translation, y, L"翻译服务");
    {
        std::vector<const SupplierConfig*> transSuppliers;
        transSuppliers.reserve(preferences_.suppliers.size());
        for (const auto& s : preferences_.suppliers) {
            if (s.SupportsTextTranslation() && Preferences::IsSupplierConfigured(s)) {
                transSuppliers.push_back(&s);
            }
        }

        size_t extraRows = transSuppliers.empty() ? 1 : transSuppliers.size();
        float totalCardH = kRowHeightDip * static_cast<float>(2 + extraRows);
        D2D1_RECT_F transCard = D2D1::RectF(colLeft, y, colRight, y + totalCardH);
        drawCardPlate(transCard);

        // Row 1: 原文语言
        float ry = y;
        if (paint) {
            renderer_.DrawTextStr(L"原文语言",
                                  toScreenY(D2D1::RectF(colLeft + kCardPadXDip, ry,
                                                        colLeft + 160.0f, ry + kRowHeightDip)),
                                  13.5f, palette_.ink);
        }
        const TranslationLanguage* srcLang = preferences_.source.empty()
                                                 ? nullptr
                                                 : TranslationLanguage::Find(preferences_.source);
        std::wstring srcLabel = srcLang ? ToWide(srcLang->title) : L"自动检测";
        D2D1_RECT_F srcCombo = measureComboRect(ry, srcLabel);
        auto srcFb = registerHit(ControlKind::SourceLangCombo, srcCombo, true);
        drawOriginalCombo(srcCombo, srcLabel, srcFb);

        ry += kRowHeightDip;
        drawRowDivider(ry);

        // Row 2: 译文语言 ("自动选择")
        if (paint) {
            renderer_.DrawTextStr(L"译文语言",
                                  toScreenY(D2D1::RectF(colLeft + kCardPadXDip, ry,
                                                        colLeft + 160.0f, ry + kRowHeightDip)),
                                  13.5f, palette_.ink);
        }
        const TranslationLanguage* dstLang = preferences_.target.empty()
                                                 ? nullptr
                                                 : TranslationLanguage::Find(preferences_.target);
        std::wstring dstLabel = dstLang ? ToWide(dstLang->title) : L"自动选择";
        D2D1_RECT_F dstCombo = measureComboRect(ry, dstLabel);
        auto dstFb = registerHit(ControlKind::TargetLangCombo, dstCombo, true);
        drawOriginalCombo(dstCombo, dstLabel, dstFb);

        ry += kRowHeightDip;

        // Rows 3..N: Added translation suppliers inside the exact same card
        if (transSuppliers.empty()) {
            drawRowDivider(ry);
            if (paint) {
                renderer_.DrawTextStr(L"尚未添加翻译供应商",
                                      toScreenY(D2D1::RectF(colLeft + kCardPadXDip, ry,
                                                            colRight - 120.0f, ry + kRowHeightDip)),
                                      13.0f, palette_.muted);
            }
            D2D1_RECT_F jumpBtn = D2D1::RectF(colRight - kCardPadXDip - 94.0f, ry + 6.0f,
                                              colRight - kCardPadXDip, ry + 32.0f);
            auto jFb = registerHit(ControlKind::JumpToSuppliers, jumpBtn, true);
            drawFlatButton(jumpBtn, L"添加供应商…", jFb);
        } else {
            for (const SupplierConfig* supPtr : transSuppliers) {
                const auto& sup = *supPtr;
                drawRowDivider(ry);

                std::wstring dispName = ToWide(sup.DisplayName());
                D2D1_SIZE_F nameSz = renderer_.MeasureText(dispName, 220.0f, 13.5f,
                                                           DWRITE_FONT_WEIGHT_NORMAL, false);
                if (paint) {
                    renderer_.DrawTextStr(dispName,
                                          toScreenY(D2D1::RectF(colLeft + kCardPadXDip, ry,
                                                                colLeft + kCardPadXDip + nameSz.width + 4.0f,
                                                                ry + kRowHeightDip)),
                                          13.5f, palette_.ink, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                }

                bool enabled = preferences_.UsesTranslation(sup.id);
                float linkX = colLeft + kCardPadXDip + std::ceil(nameSz.width) + 10.0f;
                float midY = ry + kRowHeightDip * 0.5f;

                if (sup.kind == SupplierKind::Volcengine) {
                    drawInlineLink(linkX, midY, L"开通", L"https://console.volcengine.com/translate");
                    drawInlineLink(linkX, midY, L"计费",
                                   L"https://docs.volcengine.com/docs/machine-translation/product-billing");
                    if (enabled) {
                        drawUsageRingWidget(colRight - kCardPadXDip - 39.0f, midY,
                                            CloudProvider::Volcengine, false);
                    }
                } else if (sup.kind == SupplierKind::Aliyun) {
                    drawInlineLink(linkX, midY, L"开通", L"https://mt.console.aliyun.com/service");
                    drawInlineLink(linkX, midY, L"计费",
                                   L"https://help.aliyun.com/zh/machine-translation/product-overview/pricing-of-machine-translation-general-purpose-edition");
                    if (enabled) {
                        drawUsageRingWidget(colRight - kCardPadXDip - 39.0f, midY,
                                            CloudProvider::Aliyun, false);
                    }
                } else if (paint && sup.kind == SupplierKind::OpenAiCompatible && !sup.model.empty()) {
                    renderer_.DrawTextStr(ToWide(sup.model),
                                          toScreenY(D2D1::RectF(linkX + 2.0f, ry,
                                                                colRight - 50.0f, ry + kRowHeightDip)),
                                          11.8f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                }

                D2D1_RECT_F cbHit = D2D1::RectF(colRight - kCardPadXDip - 24.0f, midY - 12.0f,
                                                colRight - kCardPadXDip, midY + 12.0f);
                auto cbFb = registerHit(ControlKind::TransSupplierToggle, cbHit, true, true, 0, sup.id);
                if (paint) {
                    D2D1_RECT_F boxRc = toScreenY(D2D1::RectF(colRight - kCardPadXDip - 21.0f, midY - 9.5f,
                                                              colRight - kCardPadXDip - 2.0f, midY + 9.5f));
                    renderer_.DrawCheckbox(boxRc, enabled, cbFb.hovered, false, palette_);
                }
                ry += kRowHeightDip;
            }
        }
        y = transCard.bottom;
    }

    y += kSectionSpacingDip;

    // -------------------- SECTION 2: OCR 服务 --------------------
    drawSectionTitle(Section::Ocr, y, L"OCR 服务");
    {
        auto ocrProviders = preferences_.AvailableOcrProviders();
        D2D1_RECT_F ocrCard = D2D1::RectF(colLeft, y, colRight, y + kRowHeightDip);
        drawCardPlate(ocrCard);

        if (ocrProviders.empty()) {
            if (paint) {
                renderer_.DrawTextStr(L"添加火山引擎或阿里云后可使用 OCR",
                                      toScreenY(D2D1::RectF(colLeft + kCardPadXDip, y,
                                                            colRight - 120.0f, y + kRowHeightDip)),
                                      13.0f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
            }
            D2D1_RECT_F jumpBtn = D2D1::RectF(colRight - kCardPadXDip - 94.0f, y + 6.0f,
                                              colRight - kCardPadXDip, y + 32.0f);
            auto jFb = registerHit(ControlKind::JumpToSuppliers, jumpBtn, true);
            drawFlatButton(jumpBtn, L"添加供应商…", jFb);
        } else {
            CloudProvider activeOcr = preferences_.ActiveOcrProvider().value_or(ocrProviders.front());
            if (paint) {
                renderer_.DrawTextStr(L"识别服务",
                                      toScreenY(D2D1::RectF(colLeft + kCardPadXDip, y,
                                                            colLeft + 90.0f, y + kRowHeightDip)),
                                      13.5f, palette_.ink);
            }

            float lx = colLeft + kCardPadXDip + 66.0f;
            float midY = y + kRowHeightDip * 0.5f;
            if (activeOcr == CloudProvider::Volcengine) {
                drawInlineLink(lx, midY, L"开通", L"https://console.volcengine.com/ai/ability/info/78");
                drawInlineLink(lx, midY, L"计费",
                               L"https://docs.volcengine.com/docs/large-model-of-image-generation/ability-to-introduce-1");
            } else if (activeOcr == CloudProvider::Aliyun) {
                drawInlineLink(lx, midY, L"开通", L"https://ocr.console.aliyun.com/overview");
                drawInlineLink(lx, midY, L"计费",
                               L"https://help.aliyun.com/zh/ocr/product-overview/pay-as-you-go");
            }

            std::wstring ocrLabel = ToWide(CloudProviderName(activeOcr));
            D2D1_RECT_F ocrCombo = measureComboRect(y, ocrLabel);
            if (CloudServices::HasQuota(activeOcr)) {
                drawUsageRingWidget(ocrCombo.left - 14.0f, midY, activeOcr, true);
            }

            auto cFb = registerHit(ControlKind::OcrProviderCombo, ocrCombo, true);
            drawOriginalCombo(ocrCombo, ocrLabel, cFb);
        }
        y = ocrCard.bottom;
    }

    y += kSectionSpacingDip;

    // -------------------- SECTION 3: 供应商 (添加制 + 行内展开配置) --------------------
    drawSectionTitle(Section::Suppliers, y, L"供应商");
    {
        float cardTop = y;
        const float edLeftBase = colLeft + kCardPadXDip;
        const float edRightBase = colRight - kCardPadXDip;
        const float labelWBase = 122.0f;
        const float fieldLeftBase = edLeftBase + labelWBase;

        float totalRowsH = 0.0f;
        for (const auto& sup : preferences_.suppliers) {
            totalRowsH += kRowHeightDip;
            if (sup.IsExpandable() && sup.id == expandedSupplierId_) {
                if (sup.kind == SupplierKind::OpenAiCompatible) {
                    totalRowsH += 252.0f;
                } else if (sup.HasQuota()) {
                    totalRowsH += 118.0f;
                } else {
                    totalRowsH += 44.0f;
                }
            }
        }
        float addRowH = 42.0f;
        D2D1_RECT_F supMgmtCard = D2D1::RectF(colLeft, cardTop, colRight, cardTop + totalRowsH + addRowH);
        drawCardPlate(supMgmtCard);

        bool caretVisible = (((now - caretBlinkResetTick_) / 530ULL) % 2ULL) == 0ULL;
        float rowCursor = y;

        for (size_t i = 0; i < preferences_.suppliers.size(); ++i) {
            const auto& sup = preferences_.suppliers[i];
            bool expandable = sup.IsExpandable();
            bool expanded = expandable && (sup.id == expandedSupplierId_);

            if (i > 0) {
                drawRowDivider(rowCursor);
            }

            D2D1_RECT_F hdrRc = D2D1::RectF(colLeft, rowCursor, colRight, rowCursor + kRowHeightDip);
            HitFeedback hdrFb{};
            if (expandable) {
                hdrFb = registerHit(ControlKind::SupplierRowHeader, hdrRc, true, true, 0, sup.id);
            }

            std::wstring title = ToWide(sup.DisplayName());
            DWRITE_FONT_WEIGHT titleWeight = expanded ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;

            struct CapBadgeDraw {
                D2D1_RECT_F rc{};
                int iconId = 0;
                HitFeedback fb{};
            };
            std::array<CapBadgeDraw, 3> capBadges{};
            int capCount = 0;
            bool anyCapHovered = false;
            bool anyCapPressed = false;

            // Fixed 3-column capability alignment across all supplier rows: [0]=文本, [1]=OCR, [2]=图片
            constexpr float kCapSlotStep = 24.0f;
            const float capBaseX = std::min(colLeft + 168.0f, colRight - 182.0f);
            float rowMidContentY = rowCursor + kRowHeightDip * 0.5f;

            struct CapSpec {
                bool supported;
                int iconId;
                const wchar_t* tip;
            };
            const std::array<CapSpec, 3> capSpecs{{
                {sup.SupportsTextTranslation(),  IDR_SVG_TYPE,      L"支持文本翻译"},
                {sup.SupportsOcr(),              IDR_SVG_SCAN_TEXT, L"支持 OCR 识别"},
                {sup.SupportsImageTranslation(), IDR_SVG_IMAGE,     L"支持图片翻译"},
            }};

            for (size_t slotIdx = 0; slotIdx < capSpecs.size(); ++slotIdx) {
                const auto& cs = capSpecs[slotIdx];
                if (!cs.supported) continue;
                float slotX = capBaseX + static_cast<float>(slotIdx) * kCapSlotStep;
                D2D1_RECT_F capRc = D2D1::RectF(slotX, rowMidContentY - 9.0f, slotX + 20.0f, rowMidContentY + 9.0f);
                auto capFb = registerHit(ControlKind::SupplierCapIcon, capRc, true, true, 0, sup.id, {}, cs.tip);
                anyCapHovered = anyCapHovered || capFb.hovered;
                anyCapPressed = anyCapPressed || capFb.pressed;
                capBadges[static_cast<size_t>(capCount++)] = {capRc, cs.iconId, capFb};
            }

            if (paint) {
                D2D1_RECT_F sh = toScreenY(hdrRc);
                bool rowHovered = expandable && (hdrFb.hovered || anyCapHovered);
                bool rowPressed = expandable && (hdrFb.pressed || anyCapPressed);
                if (rowHovered) {
                    renderer_.FillRounded(D2D1::RectF(sh.left + 3.0f, sh.top + 3.0f,
                                                      sh.right - 3.0f, sh.bottom - 3.0f),
                                          4.5f, WithAlpha(palette_.hover, rowPressed ? 0.8f : 0.55f));
                }

                float midY = (sh.top + sh.bottom) * 0.5f;
                D2D1_RECT_F icRc = D2D1::RectF(sh.left + kCardPadXDip, midY - 7.0f,
                                               sh.left + kCardPadXDip + 14.0f, midY + 7.0f);
                renderer_.DrawSvg(sup.IconResourceId(), icRc, palette_.accent, 1.25f);

                renderer_.DrawTextStr(title,
                                      D2D1::RectF(icRc.right + 8.0f, sh.top,
                                                  capBaseX - 8.0f, sh.bottom),
                                      13.5f, palette_.ink, titleWeight,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

                for (int ci = 0; ci < capCount; ++ci) {
                    const auto& cb = capBadges[static_cast<size_t>(ci)];
                    D2D1_RECT_F sCap = toScreenY(cb.rc);
                    renderer_.FillRounded(sCap, 4.0f,
                                          cb.fb.hovered ? palette_.hover : WithAlpha(palette_.buttonFill, 0.72f));
                    if (cb.fb.hovered) {
                        renderer_.StrokeRounded(sCap, 4.0f, palette_.line, 1.0f);
                    }
                    float cx = (sCap.left + sCap.right) * 0.5f;
                    float cy = (sCap.top + sCap.bottom) * 0.5f;
                    renderer_.DrawSvg(cb.iconId,
                                      D2D1::RectF(cx - 6.0f, cy - 6.0f, cx + 6.0f, cy + 6.0f),
                                      cb.fb.hovered ? palette_.ink : palette_.muted, 1.35f);
                }

                std::wstring tag;
                if (sup.IsBuiltInDefault()) {
                    tag = L"默认";
                } else if (sup.kind == SupplierKind::Google || sup.kind == SupplierKind::Edge) {
                    tag = L"免费";
                } else if (sup.kind == SupplierKind::OpenAiCompatible) {
                    bool hasKey = Preferences::HasStoredSupplierApiKey(sup.id);
                    tag = hasKey ? L"已配置密钥" : (sup.allowKeyless ? L"免费" : L"未配置密钥");
                } else if (auto mp = sup.MeteredProvider()) {
                    tag = Preferences::HasStoredCredentials(*mp) ? L"已配置密钥" : L"未配置密钥";
                }

                float tagLeft = std::min(sh.right - 32.0f, capBaseX + 3.0f * kCapSlotStep + 2.0f);
                renderer_.DrawTextStr(tag,
                                      D2D1::RectF(tagLeft, sh.top, sh.right - 32.0f, sh.bottom),
                                      12.0f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);

                if (expandable) {
                    D2D1_RECT_F chRc = D2D1::RectF(sh.right - 25.0f, midY - 6.5f,
                                                   sh.right - 12.0f, midY + 6.5f);
                    renderer_.DrawSvg(expanded ? IDR_SVG_CHEVRON_DOWN : IDR_SVG_CHEVRON_RIGHT,
                                      chRc, palette_.muted, 1.25f);
                }
            }

            rowCursor += kRowHeightDip;

            // Inline expanded editor
            if (expanded) {
                float edLeft = edLeftBase;
                float edRight = edRightBase;
                float fieldLeft = fieldLeftBase;

                auto layoutFieldRow = [&](int fieldIdx, float topY, const wchar_t* label, bool withClipBtns) {
                    float rightEdge = withClipBtns ? (edRight - 60.0f) : edRight;
                    D2D1_RECT_F fRc = D2D1::RectF(fieldLeft, topY, rightEdge, topY + 26.0f);
                    registerHit(ControlKind::EditorTextField, fRc, true,
                                editorFields_[static_cast<size_t>(fieldIdx)].enabled, fieldIdx);

                    editorFields_[static_cast<size_t>(fieldIdx)].bounds = toScreenY(fRc);

                    if (paint) {
                        renderer_.DrawTextStr(label,
                                              toScreenY(D2D1::RectF(edLeft, topY, fieldLeft - 6.0f, topY + 26.0f)),
                                              13.0f, palette_.ink);
                        editorFields_[static_cast<size_t>(fieldIdx)].Draw(
                            renderer_, palette_, focusedField_ == fieldIdx, caretVisible);
                    }

                    if (withClipBtns) {
                        bool hasFieldVal = !TrimWide(editorFields_[static_cast<size_t>(fieldIdx)].text).empty();
                        std::wstring labelStr(label);
                        D2D1_RECT_F cpRc = D2D1::RectF(rightEdge + 5.0f, topY, rightEdge + 31.0f, topY + 26.0f);
                        D2D1_RECT_F psRc = D2D1::RectF(rightEdge + 34.0f, topY, rightEdge + 60.0f, topY + 26.0f);
                        auto cpFb = registerHit(ControlKind::EditorFieldCopy, cpRc, true, hasFieldVal,
                                                fieldIdx, {}, {}, L"复制 " + labelStr);
                        auto psFb = registerHit(ControlKind::EditorFieldPaste, psRc, true, true,
                                                fieldIdx, {}, {}, L"粘贴 " + labelStr);
                        drawIconButton(cpRc, IDR_SVG_COPY, cpFb, hasFieldVal);
                        drawIconButton(psRc, IDR_SVG_CLIPBOARD_PASTE, psFb, true);
                    }
                };

                float ey = rowCursor + 4.0f;
                bool canSave = CanSaveExpandedSupplier(sup);

                if (sup.kind == SupplierKind::OpenAiCompatible) {
                    layoutFieldRow(0, ey, L"显示名称", false);   ey += 34.0f;
                    layoutFieldRow(1, ey, L"接口地址", false);   ey += 34.0f;
                    layoutFieldRow(2, ey, L"模型名称", false);   ey += 34.0f;
                    layoutFieldRow(3, ey, L"API Key", true);     ey += 34.0f;
                    layoutFieldRow(4, ey, L"User-Agent", false); ey += 34.0f;

                    D2D1_RECT_F klHit = D2D1::RectF(fieldLeft, ey, edRight, ey + 24.0f);
                    auto klFb = registerHit(ControlKind::EditorAllowKeyless, klHit, true);
                    if (paint) {
                        D2D1_RECT_F boxRc = toScreenY(D2D1::RectF(fieldLeft, ey + 2.5f,
                                                                  fieldLeft + 19.0f, ey + 21.5f));
                        renderer_.DrawCheckbox(boxRc, editorAllowKeyless_, klFb.hovered, false, palette_);
                        renderer_.DrawTextStr(L"允许免 Key 请求",
                                              toScreenY(D2D1::RectF(fieldLeft + 26.0f, ey, edRight, ey + 24.0f)),
                                              12.5f, palette_.ink);
                    }
                    ey += 32.0f;

                    D2D1_RECT_F delBtn = D2D1::RectF(edLeft, ey, edLeft + 88.0f, ey + 26.0f);
                    auto delFb = registerHit(ControlKind::EditorDeleteBtn, delBtn, true, true, 0, sup.id);
                    drawFlatButton(delBtn, L"删除供应商", delFb, true, true);

                    D2D1_RECT_F saveBtn = D2D1::RectF(edRight - 76.0f, ey, edRight, ey + 26.0f);
                    auto saveFb = registerHit(ControlKind::EditorSaveBtn, saveBtn, true, canSave, 0, sup.id);
                    drawFlatButton(saveBtn, L"保存配置", saveFb, canSave);

                    float statusRight = saveBtn.left - 8.0f;
                    if (Preferences::HasStoredSupplierApiKey(sup.id)) {
                        D2D1_RECT_F clrBtn = D2D1::RectF(saveBtn.left - 84.0f, ey, saveBtn.left - 8.0f, ey + 26.0f);
                        auto clrFb = registerHit(ControlKind::EditorClearKeyBtn, clrBtn, true, true, 0, sup.id);
                        drawFlatButton(clrBtn, L"移除密钥", clrFb, true, true);
                        statusRight = clrBtn.left - 8.0f;
                    }

                    if (paint && !editorFeedback_.empty()) {
                        renderer_.DrawTextStr(editorFeedback_,
                                              toScreenY(D2D1::RectF(delBtn.right + 10.0f, ey, statusRight, ey + 26.0f)),
                                              12.0f, editorFeedbackIsError_ ? palette_.danger : palette_.muted,
                                              DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                    }

                    rowCursor += 252.0f;
                } else if (sup.HasQuota()) {
                    const wchar_t* secretTitle = (sup.kind == SupplierKind::Aliyun)
                                                     ? L"AccessKey Secret"
                                                     : L"Secret Access Key";
                    layoutFieldRow(0, ey, L"Access Key ID", true); ey += 34.0f;
                    layoutFieldRow(1, ey, secretTitle, true);      ey += 38.0f;

                    D2D1_RECT_F delBtn = D2D1::RectF(edLeft, ey, edLeft + 88.0f, ey + 26.0f);
                    auto delFb = registerHit(ControlKind::EditorDeleteBtn, delBtn, true, true, 0, sup.id);
                    drawFlatButton(delBtn, L"删除供应商", delFb, true, true);

                    D2D1_RECT_F saveBtn = D2D1::RectF(edRight - 76.0f, ey, edRight, ey + 26.0f);
                    auto saveFb = registerHit(ControlKind::EditorSaveBtn, saveBtn, true, canSave, 0, sup.id);
                    drawFlatButton(saveBtn, L"保存密钥", saveFb, canSave);

                    float statusRight = saveBtn.left - 8.0f;
                    if (auto mp = sup.MeteredProvider(); mp && Preferences::HasStoredCredentials(*mp)) {
                        D2D1_RECT_F clrBtn = D2D1::RectF(saveBtn.left - 84.0f, ey, saveBtn.left - 8.0f, ey + 26.0f);
                        auto clrFb = registerHit(ControlKind::EditorClearKeyBtn, clrBtn, true, true, 0, sup.id);
                        drawFlatButton(clrBtn, L"移除密钥", clrFb, true, true);
                        statusRight = clrBtn.left - 8.0f;
                    }

                    if (paint && !editorFeedback_.empty()) {
                        renderer_.DrawTextStr(editorFeedback_,
                                              toScreenY(D2D1::RectF(delBtn.right + 10.0f, ey, statusRight, ey + 26.0f)),
                                              12.0f, editorFeedbackIsError_ ? palette_.danger : palette_.muted,
                                              DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                    }

                    rowCursor += 118.0f;
                } else {
                    // Built-in keyless channels: bilibili / Google / Edge
                    D2D1_RECT_F delBtn = D2D1::RectF(edLeft, ey, edLeft + 88.0f, ey + 26.0f);
                    auto delFb = registerHit(ControlKind::EditorDeleteBtn, delBtn, true, true, 0, sup.id);
                    drawFlatButton(delBtn, L"删除供应商", delFb, true, true);

                    rowCursor += 44.0f;
                }
            }
        }

        if (!preferences_.suppliers.empty()) {
            drawRowDivider(rowCursor);
        }
        D2D1_RECT_F addBtnRc = D2D1::RectF(colLeft + kCardPadXDip, rowCursor + 8.0f,
                                           colLeft + kCardPadXDip + 108.0f, rowCursor + 34.0f);
        auto addFb = registerHit(ControlKind::AddSupplierBtn, addBtnRc, true);
        drawFlatButton(addBtnRc, L"添加供应商", addFb, true, false, false, IDR_SVG_PLUS);

        y = supMgmtCard.bottom;
    }

    y += kSectionSpacingDip;

    // -------------------- SECTION 4: 快捷键 --------------------
    drawSectionTitle(Section::Shortcuts, y, L"快捷键");
    {
        auto cmds = CommandInfo::All();
        std::wstring footerMsg = shortcutStatus_;
        bool footerIsErr = !shortcutStatus_.empty() && shortcutStatusIsError_;
        if (footerMsg.empty() && recordingCommand_.has_value()) {
            footerMsg = recPromptOverride_.empty()
                            ? L"按 Esc 取消录制，按 Backspace / Delete 恢复该项默认"
                            : recPromptOverride_;
            footerIsErr = false;
        }

        float statusMaxW = colW - kCardPadXDip * 2.0f - 88.0f;
        float footerH = 42.0f;
        if (!footerMsg.empty()) {
            D2D1_SIZE_F ssz = renderer_.MeasureText(footerMsg, std::max(120.0f, statusMaxW), 12.0f,
                                                    DWRITE_FONT_WEIGHT_NORMAL, true);
            footerH = std::max(42.0f, std::ceil(ssz.height) + 18.0f);
        }

        float scCardH = static_cast<float>(cmds.size()) * kRowHeightDip + footerH;
        D2D1_RECT_F scCard = D2D1::RectF(colLeft, y, colRight, y + scCardH);
        drawCardPlate(scCard);

        float ry = y;
        for (size_t i = 0; i < cmds.size(); ++i) {
            const auto& cmd = cmds[i];
            if (i > 0) {
                drawRowDivider(ry);
            }

            bool isUnavailable = std::find(unavailableCommands_.begin(), unavailableCommands_.end(), cmd.id) !=
                                 unavailableCommands_.end();
            bool isRecording = (recordingCommand_.has_value() && *recordingCommand_ == cmd.id);

            std::wstring btnLabel;
            if (isRecording) {
                if (recPendingShortcut_.has_value()) {
                    if (recPendingShortcut_->doubleTap) {
                        Shortcut base = *recPendingShortcut_;
                        base.doubleTap = false;
                        std::wstring baseStr = (base.vk == 0)
                                                   ? ToWide(Shortcut::ModifierLabel(base.modifiers))
                                                   : base.ToWide();
                        btnLabel = baseStr + L" (再按一次)";
                    } else {
                        btnLabel = recPendingShortcut_->ToWide();
                    }
                } else {
                    uint32_t held = CurrentHeldModifiers();
                    if (held != 0) {
                        btnLabel = ToWide(Shortcut::ModifierLabel(held)) + L"+…";
                    } else {
                        btnLabel = L"请按键…";
                    }
                }
            } else {
                btnLabel = preferences_.Binding(cmd).ToWide();
            }

            D2D1_SIZE_F bsz = renderer_.MeasureText(btnLabel, 240.0f, 13.0f,
                                                    DWRITE_FONT_WEIGHT_NORMAL, false, !isRecording);
            float btnW = std::max(72.0f, std::ceil(bsz.width) + 22.0f);
            float btnTop = ry + (kRowHeightDip - 25.0f) * 0.5f;
            D2D1_RECT_F recBtn = D2D1::RectF(colRight - kCardPadXDip - btnW, btnTop,
                                             colRight - kCardPadXDip, btnTop + 25.0f);

            auto recFb = registerHit(ControlKind::ShortcutRecordBtn, recBtn, true, !changingShortcuts_,
                                     static_cast<int>(cmd.id), {}, {},
                                     L"点击录制快捷键，按 Esc 取消");

            if (paint) {
                renderer_.DrawTextStr(ToWide(cmd.title),
                                      toScreenY(D2D1::RectF(colLeft + kCardPadXDip, ry,
                                                            colLeft + 160.0f, ry + kRowHeightDip)),
                                      13.5f, palette_.ink);
                if (isUnavailable) {
                    renderer_.DrawTextStr(L"不可用",
                                          toScreenY(D2D1::RectF(colLeft + 130.0f, ry,
                                                                recBtn.left - 7.0f, ry + kRowHeightDip)),
                                          13.0f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                }
            }

            drawFlatButton(recBtn, btnLabel,
                           isRecording ? HitFeedback{true, false} : recFb,
                           !changingShortcuts_, false, !isRecording);

            ry += kRowHeightDip;
        }

        drawRowDivider(ry);

        // Card footer: left ShortcutStatus + right "恢复默认" FlatButton
        float rstTop = ry + (footerH - 26.0f) * 0.5f;
        D2D1_RECT_F resetBtn = D2D1::RectF(colRight - kCardPadXDip - 76.0f, rstTop,
                                           colRight - kCardPadXDip, rstTop + 26.0f);
        auto rstFb = registerHit(ControlKind::RestoreShortcutsBtn, resetBtn, true, !changingShortcuts_);
        drawFlatButton(resetBtn, L"恢复默认", rstFb, !changingShortcuts_);

        if (paint && !footerMsg.empty()) {
            renderer_.DrawTextStr(footerMsg,
                                  toScreenY(D2D1::RectF(colLeft + kCardPadXDip, ry + 6.0f,
                                                        resetBtn.left - 10.0f, ry + footerH - 6.0f)),
                                  12.0f, footerIsErr ? palette_.danger : palette_.muted,
                                  DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                  false, true);
        }

        y = scCard.bottom;
    }

    y += kSectionSpacingDip;

    // -------------------- SECTION 5: 系统权限 --------------------
    drawSectionTitle(Section::Permissions, y, L"系统权限");
    {
        float statusExtraH = 0.0f;
        if (!startupStatus_.empty()) {
            D2D1_SIZE_F ssz = renderer_.MeasureText(startupStatus_, colW - kCardPadXDip * 2.0f,
                                                    12.0f, DWRITE_FONT_WEIGHT_NORMAL, true);
            statusExtraH = std::ceil(ssz.height) + 8.0f;
        }

        D2D1_RECT_F permCard = D2D1::RectF(colLeft, y, colRight, y + kRowHeightDip + statusExtraH);
        drawCardPlate(permCard);

        float midY = y + kRowHeightDip * 0.5f;
        if (paint) {
            renderer_.DrawTextStr(L"开机自启",
                                  toScreenY(D2D1::RectF(colLeft + kCardPadXDip, y,
                                                        colLeft + 160.0f, y + kRowHeightDip)),
                                  13.5f, palette_.ink);
        }

        // Right: InlineButton "系统管理…" + RoundedCheckBox
        D2D1_RECT_F sysBtn = D2D1::RectF(colRight - kCardPadXDip - 24.0f - 8.0f - 66.0f, midY - 12.0f,
                                         colRight - kCardPadXDip - 24.0f - 8.0f, midY + 12.0f);
        auto sysFb = registerHit(ControlKind::UrlLink, sysBtn, true, true, 0, {}, L"ms-settings:startupapps");
        if (paint) {
            D2D1_RECT_F sRc = toScreenY(sysBtn);
            if (sysFb.hovered) {
                renderer_.FillRounded(sRc, 4.5f, sysFb.pressed ? WithAlpha(palette_.hover, 0.75f) : palette_.hover);
                renderer_.StrokeRounded(sRc, 4.5f, palette_.focusRing, 1.0f);
            }
            renderer_.DrawTextStr(L"系统管理…", sRc, 12.0f, palette_.accent,
                                  DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }

        D2D1_RECT_F stHit = D2D1::RectF(colRight - kCardPadXDip - 24.0f, midY - 12.0f,
                                        colRight - kCardPadXDip, midY + 12.0f);
        auto stFb = registerHit(ControlKind::StartupToggle, stHit, true);
        if (paint) {
            renderer_.DrawCheckbox(toScreenY(D2D1::RectF(colRight - kCardPadXDip - 21.0f, midY - 9.5f,
                                                         colRight - kCardPadXDip - 2.0f, midY + 9.5f)),
                                   startupEnabled_, stFb.hovered, false, palette_);
            if (!startupStatus_.empty()) {
                renderer_.DrawTextStr(startupStatus_,
                                      toScreenY(D2D1::RectF(colLeft + kCardPadXDip, y + kRowHeightDip,
                                                            colRight - kCardPadXDip, permCard.bottom - 6.0f)),
                                      12.0f, palette_.danger, DWRITE_FONT_WEIGHT_NORMAL,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                      false, true);
            }
        }
        y = permCard.bottom;
    }

    y += kSectionSpacingDip;

    // -------------------- SECTION 6: 运行模式 --------------------
    drawSectionTitle(Section::RunningMode, y, L"运行模式");
    {
        D2D1_RECT_F modeCard = D2D1::RectF(colLeft, y, colRight, y + kRowHeightDip);
        drawCardPlate(modeCard);

        float midY = y + kRowHeightDip * 0.5f;
        if (paint) {
            renderer_.DrawTextStr(L"轻量模式",
                                  toScreenY(D2D1::RectF(colLeft + kCardPadXDip, y,
                                                        colLeft + 160.0f, y + kRowHeightDip)),
                                  13.5f, palette_.ink);
        }

        D2D1_RECT_F lwHit = D2D1::RectF(colRight - kCardPadXDip - 24.0f, midY - 12.0f,
                                        colRight - kCardPadXDip, midY + 12.0f);
        auto lwFb = registerHit(ControlKind::LightweightToggle, lwHit, true, true, 0, {}, {},
                                L"关闭翻译窗口时释放界面资源。");
        if (paint) {
            renderer_.DrawCheckbox(toScreenY(D2D1::RectF(colRight - kCardPadXDip - 21.0f, midY - 9.5f,
                                                         colRight - kCardPadXDip - 2.0f, midY + 9.5f)),
                                   preferences_.lightweightMode, lwFb.hovered, false, palette_);
        }
        y = modeCard.bottom;
    }

    y += kSectionSpacingDip;

    // -------------------- SECTION 7: 关于 --------------------
    drawSectionTitle(Section::About, y, L"关于");
    {
        const UpdatePhase upPhase = updateStatus_.phase;
        const bool isPrimaryApply = (upPhase == UpdatePhase::Available || upPhase == UpdatePhase::ReadyToApply);
        const bool actionEnabled = (upPhase == UpdatePhase::Idle ||
                                    upPhase == UpdatePhase::UpToDate ||
                                    upPhase == UpdatePhase::Failed ||
                                    isPrimaryApply);

        const float innerMaxW = std::max(200.0f, colW - kCardPadXDip * 2.0f);
        std::wstring statusHeadline;
        std::wstring statusNotes;
        D2D1_COLOR_F statusColor = palette_.muted;
        bool showProgressBar = false;

        switch (upPhase) {
            case UpdatePhase::Checking:
                statusHeadline = L"正在从 GitHub 发布页检查最新版本…";
                statusColor = palette_.muted;
                break;
            case UpdatePhase::UpToDate:
                statusHeadline = L"当前已是最新版本 (v" LUQRI_VERSION_WSTR L")";
                statusColor = palette_.muted;
                break;
            case UpdatePhase::Available:
                statusHeadline = updateStatus_.manualUpgradeRequired
                    ? (L"发现新版本 v" + ToWide(updateStatus_.latestVersion) + L"（需前往发布页手动升级）")
                    : (L"发现新版本 v" + ToWide(updateStatus_.latestVersion));
                statusColor = palette_.accent;
                statusNotes = TrimWide(ToWide(updateStatus_.notes));
                break;
            case UpdatePhase::Downloading:
                if (updateStatus_.progressPercent >= 0) {
                    statusHeadline = L"正在下载更新包 v" + ToWide(updateStatus_.latestVersion) +
                                     L"… " + std::to_wstring(updateStatus_.progressPercent) + L"%";
                } else {
                    statusHeadline = L"正在下载更新包 v" + ToWide(updateStatus_.latestVersion) + L"…";
                }
                statusColor = palette_.accent;
                showProgressBar = true;
                break;
            case UpdatePhase::Verifying:
                statusHeadline = L"正在校验 SHA-256 完整性并解包…";
                statusColor = palette_.accent;
                showProgressBar = true;
                break;
            case UpdatePhase::ReadyToApply:
                statusHeadline = L"新版本 v" + ToWide(updateStatus_.latestVersion) +
                                 L" 已校验就绪，点击「立即热更新」即可替换并重启";
                statusColor = palette_.accent;
                statusNotes = TrimWide(ToWide(updateStatus_.notes));
                break;
            case UpdatePhase::Applying:
                statusHeadline = L"正在应用热更新并重启 Luqri…";
                statusColor = palette_.accent;
                break;
            case UpdatePhase::Failed:
                statusHeadline = ToWide(updateStatus_.error.empty()
                                            ? "检查或下载更新失败，请稍后重试。"
                                            : updateStatus_.error);
                statusColor = palette_.danger;
                break;
            case UpdatePhase::Idle:
            default:
                break;
        }

        float headH = 0.0f;
        float notesH = 0.0f;
        float bannerH = 0.0f;
        if (!statusHeadline.empty()) {
            headH = std::max(18.0f, std::ceil(renderer_.MeasureText(
                statusHeadline, innerMaxW, 12.5f, DWRITE_FONT_WEIGHT_MEDIUM, true).height));
            if (!statusNotes.empty()) {
                notesH = std::min(68.0f, std::ceil(renderer_.MeasureText(
                    statusNotes, innerMaxW, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, true).height));
            }
            bannerH = 10.0f + headH +
                      (showProgressBar ? 11.0f : 0.0f) +
                      (notesH > 0.0f ? (5.0f + notesH) : 0.0f) +
                      10.0f;
        }

        const float headerH = 72.0f;
        const float footerH = 48.0f;
        const float totalAboutH = headerH + bannerH + kRowHeightDip + footerH;

        D2D1_RECT_F aboutCard = D2D1::RectF(colLeft, y, colRight, y + totalAboutH);
        drawCardPlate(aboutCard);

        const wchar_t* updBtnLabel = L"检查更新";
        if (upPhase == UpdatePhase::Checking) {
            updBtnLabel = L"检查中…";
        } else if (upPhase == UpdatePhase::Downloading) {
            updBtnLabel = L"下载中…";
        } else if (upPhase == UpdatePhase::Verifying) {
            updBtnLabel = L"校验中…";
        } else if (upPhase == UpdatePhase::Applying) {
            updBtnLabel = L"重启中…";
        } else if (isPrimaryApply) {
            updBtnLabel = updateStatus_.manualUpgradeRequired ? L"前往下载" : L"立即热更新";
        } else if (upPhase == UpdatePhase::Failed) {
            updBtnLabel = L"重新检查";
        }

        float updBtnW = isPrimaryApply ? 92.0f : 80.0f;
        D2D1_RECT_F updBtnRc = D2D1::RectF(colRight - kCardPadXDip - updBtnW, y + 23.0f,
                                           colRight - kCardPadXDip, y + 49.0f);
        auto updFb = registerHit(isPrimaryApply ? ControlKind::ApplyUpdateBtn : ControlKind::CheckUpdateBtn,
                                 updBtnRc, true, actionEnabled);

        if (paint) {
            D2D1_RECT_F sc = toScreenY(aboutCard);
            D2D1_RECT_F iconRc = D2D1::RectF(sc.left + 16.0f, sc.top + 16.0f,
                                             sc.left + 56.0f, sc.top + 56.0f);
            renderer_.DrawAppIcon(iconRc);

            std::wstring verStr = L"Luqri  v" LUQRI_VERSION_WSTR;
            D2D1_SIZE_F verSz = renderer_.MeasureText(verStr, 220.0f, 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
            float verW = std::ceil(verSz.width);
            renderer_.DrawTextStr(verStr,
                                  D2D1::RectF(sc.left + 70.0f, sc.top + 14.0f,
                                              sc.left + 74.0f + verW, sc.top + 37.0f),
                                  14.5f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

            const wchar_t* edTitle = EditionDisplayTitle(DetectAppEdition());
            float badgeLeft = sc.left + 70.0f + verW + 8.0f;
            D2D1_RECT_F edBadge = D2D1::RectF(badgeLeft, sc.top + 17.0f, badgeLeft + 46.0f, sc.top + 34.5f);
            renderer_.FillRounded(edBadge, 4.0f, palette_.badgeFill);
            renderer_.DrawTextStr(edTitle, edBadge, 11.0f, palette_.muted,
                                  DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

            renderer_.DrawTextStr(L"一款轻量级原生多平台识别翻译工具 · MIT License",
                                  D2D1::RectF(sc.left + 70.0f, sc.top + 37.0f,
                                              toScreenY(updBtnRc).left - 10.0f, sc.top + 56.0f),
                                  12.0f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        }

        if (isPrimaryApply) {
            if (paint) {
                D2D1_RECT_F sBtn = toScreenY(updBtnRc);
                float alpha = updFb.pressed ? 0.82f : (updFb.hovered ? 0.92f : 1.0f);
                renderer_.FillRounded(sBtn, 4.5f, WithAlpha(palette_.accent, alpha));
                renderer_.DrawTextStr(updBtnLabel, sBtn, 13.0f, ColorFromHex(0xFFFFFF),
                                      DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                      DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        } else {
            drawFlatButton(updBtnRc, updBtnLabel, updFb, actionEnabled);
        }

        float cursorY = y + headerH;

        if (bannerH > 0.0f) {
            drawRowDivider(cursorY);
            if (paint) {
                float by = cursorY + 10.0f;
                renderer_.DrawTextStr(statusHeadline,
                                      toScreenY(D2D1::RectF(colLeft + kCardPadXDip, by,
                                                            colRight - kCardPadXDip, by + headH)),
                                      12.5f, statusColor, DWRITE_FONT_WEIGHT_MEDIUM,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                      false, true);
                by += headH;

                if (showProgressBar) {
                    by += 6.0f;
                    D2D1_RECT_F trackRc = toScreenY(D2D1::RectF(colLeft + kCardPadXDip, by,
                                                                colRight - kCardPadXDip, by + 5.0f));
                    renderer_.FillRounded(trackRc, 2.5f, palette_.buttonFill);
                    float pct = (upPhase == UpdatePhase::Verifying)
                                    ? 1.0f
                                    : ((updateStatus_.progressPercent >= 0)
                                           ? std::clamp(static_cast<float>(updateStatus_.progressPercent) / 100.0f, 0.04f, 1.0f)
                                           : 0.35f);
                    float fillW = (trackRc.right - trackRc.left) * pct;
                    renderer_.FillRounded(D2D1::RectF(trackRc.left, trackRc.top,
                                                      trackRc.left + fillW, trackRc.bottom),
                                          2.5f, palette_.accent);
                    by += 5.0f;
                }

                if (notesH > 0.0f) {
                    by += 5.0f;
                    renderer_.DrawTextStr(statusNotes,
                                          toScreenY(D2D1::RectF(colLeft + kCardPadXDip, by,
                                                                colRight - kCardPadXDip, by + notesH)),
                                          12.0f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                          true, true);
                }
            }
            cursorY += bannerH;
        }

        // Row: 自动检查更新
        drawRowDivider(cursorY);
        {
            float midY = cursorY + kRowHeightDip * 0.5f;
            if (paint) {
                renderer_.DrawTextStr(L"自动检查更新",
                                      toScreenY(D2D1::RectF(colLeft + kCardPadXDip, cursorY,
                                                            colRight - 60.0f, cursorY + kRowHeightDip)),
                                      13.5f, palette_.ink);
            }
            D2D1_RECT_F acHit = D2D1::RectF(colRight - kCardPadXDip - 24.0f, midY - 12.0f,
                                            colRight - kCardPadXDip, midY + 12.0f);
            auto acFb = registerHit(ControlKind::AutoCheckUpdateToggle, acHit, true, true, 0, {}, {},
                                    L"启动后及后台运行期间自动拉取 GitHub 发布页 latest.json 检查新版本。");
            if (paint) {
                renderer_.DrawCheckbox(toScreenY(D2D1::RectF(colRight - kCardPadXDip - 21.0f, midY - 9.5f,
                                                             colRight - kCardPadXDip - 2.0f, midY + 9.5f)),
                                       preferences_.autoCheckUpdates, acFb.hovered, false, palette_);
            }
            cursorY += kRowHeightDip;
        }

        // Footer links
        drawRowDivider(cursorY);
        float btnY = cursorY + 11.0f;
        float bx = colLeft + kCardPadXDip;
        auto addAboutBtn = [&](const wchar_t* label, const std::wstring& url) {
            D2D1_RECT_F bRc = D2D1::RectF(bx, btnY, bx + 88.0f, btnY + 26.0f);
            auto fb = registerHit(ControlKind::UrlLink, bRc, true, true, 0, {}, url);
            drawFlatButton(bRc, label, fb);
            bx += 96.0f;
        };
        std::wstring releaseLink = updateStatus_.releaseUrl.empty()
                                       ? L"https://github.com/TermiQue/luqri/releases"
                                       : ToWide(updateStatus_.releaseUrl);
        addAboutBtn(L"GitHub 仓库", L"https://github.com/TermiQue/luqri");
        addAboutBtn(L"版本发布",    releaseLink);
        addAboutBtn(L"问题反馈",    L"https://github.com/TermiQue/luqri/issues");

        y = aboutCard.bottom;
    }

    y += 32.0f;
    contentHeight_ = y - kCaptionHeightDip;

    float viewH = std::max(1.0f, H - kCaptionHeightDip);
    float maxScroll = std::max(0.0f, contentHeight_ - viewH);
    scrollOffset_ = std::clamp(scrollOffset_, 0.0f, maxScroll);
    if (!draggingScrollbar_) {
        scroller_.Clamp(maxScroll);
    }

    if (paint) {
        // Instant 0ms left-side popover when hovering any Cloud Usage Ring (matching original Windows & macOS)
        if (hoveredHit_ >= 0 && hoveredHit_ < static_cast<int>(hitRegions_.size())) {
            const auto& hhr = hitRegions_[static_cast<size_t>(hoveredHit_)];
            if (hhr.kind == ControlKind::UsageRingHover) {
                D2D1_RECT_F ringSc = toScreenY(hhr.rect);
                if (ringSc.bottom > kCaptionHeightDip && ringSc.top < H) {
                    std::wstring popText = FormatUsagePopoverText(hhr.index);
                    if (!popText.empty()) {
                        D2D1_SIZE_F psz = renderer_.MeasureText(popText, 240.0f, 12.0f,
                                                                DWRITE_FONT_WEIGHT_NORMAL, true);
                        float popW = std::ceil(psz.width) + 20.0f;
                        float popH = std::max(24.0f, std::ceil(psz.height) + 10.0f);
                        float ringMidY = (ringSc.top + ringSc.bottom) * 0.5f;
                        float popRight = ringSc.left - 6.0f;
                        float popLeft = std::max(kSidebarWidthDip + 6.0f, popRight - popW);
                        float popTop = std::clamp(ringMidY - popH * 0.5f,
                                                  kCaptionHeightDip + 4.0f,
                                                  std::max(kCaptionHeightDip + 4.0f, H - popH - 4.0f));
                        D2D1_RECT_F popRc{popLeft, popTop, popLeft + popW, popTop + popH};
                        renderer_.FillRounded(popRc, 6.0f, palette_.surface);
                        renderer_.StrokeRounded(popRc, 6.0f, palette_.line, 1.0f);
                        renderer_.DrawTextStr(popText,
                                              D2D1::RectF(popRc.left + 8.0f, popRc.top + 5.0f,
                                                          popRc.right - 8.0f, popRc.bottom - 5.0f),
                                              12.0f, palette_.ink, DWRITE_FONT_WEIGHT_NORMAL,
                                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                              false, true);
                    }
                }
            }
        }

        if (contentHeight_ > viewH + 1.0f && (draggingScrollbar_ || now < scrollbarVisibleUntilTick_)) {
            float alpha = draggingScrollbar_
                              ? 1.0f
                              : std::clamp(static_cast<float>(scrollbarVisibleUntilTick_ - now) / 260.0f, 0.0f, 1.0f);
            renderer_.DrawOverlayScrollbar(viewport, contentHeight_, scrollOffset_, alpha, palette_);
        }
        renderer_.PopAxisAlignedClip();

        // Paint top-right window caption buttons
        auto drawCapBtn = [&](const D2D1_RECT_F& rc, HitFeedback fb, int mode /*0=min, 1=max, 2=close*/) {
            if (fb.hovered) {
                renderer_.FillRect(rc, mode == 2 ? ColorFromHex(0xE81123) : palette_.hover);
            }
            D2D1_COLOR_F ic = (fb.hovered && mode == 2)
                                  ? ColorFromHex(0xFFFFFF)
                                  : (fb.hovered ? palette_.ink : palette_.muted);
            float cx = (rc.left + rc.right) * 0.5f;
            float cy = (rc.top + rc.bottom) * 0.5f;
            if (mode == 0) {
                renderer_.DrawSvg(IDR_SVG_MINUS, D2D1::RectF(cx - 6.0f, cy - 6.0f, cx + 6.0f, cy + 6.0f), ic, 1.25f);
            } else if (mode == 2) {
                renderer_.DrawSvg(IDR_SVG_X, D2D1::RectF(cx - 7.0f, cy - 7.0f, cx + 7.0f, cy + 7.0f), ic, 1.25f);
            } else {
                if (hwnd_ && IsZoomed(hwnd_)) {
                    // Windows 11 Restore double-square glyph
                    D2D1_RECT_F backSq{cx - 3.0f, cy - 5.0f, cx + 5.0f, cy + 3.0f};
                    D2D1_RECT_F frontSq{cx - 5.0f, cy - 3.0f, cx + 3.0f, cy + 5.0f};
                    renderer_.StrokeRounded(backSq, 1.0f, ic, 1.0f);
                    renderer_.FillRect(frontSq, fb.hovered ? palette_.hover : palette_.surface);
                    renderer_.StrokeRounded(frontSq, 1.0f, ic, 1.0f);
                } else {
                    renderer_.StrokeRounded(D2D1::RectF(cx - 5.0f, cy - 5.0f, cx + 5.0f, cy + 5.0f),
                                            1.0f, ic, 1.0f);
                }
            }
        };
        drawCapBtn(minRc, minFb, 0);
        drawCapBtn(maxRc, maxFb, 1);
        drawCapBtn(closeRc, closeFb, 2);

        // Instant Direct2D hover tooltip for capability icons, upgrade badge, and action controls
        if (hoveredHit_ >= 0 && hoveredHit_ < static_cast<int>(hitRegions_.size())) {
            const auto& hhr = hitRegions_[static_cast<size_t>(hoveredHit_)];
            bool suppressDuringRecord = (hhr.kind == ControlKind::ShortcutRecordBtn && recordingCommand_.has_value());
            if (hhr.enabled && !hhr.tooltip.empty() && !suppressDuringRecord) {
                D2D1_RECT_F anchorSc = hhr.scrollable ? toScreenY(hhr.rect) : hhr.rect;
                bool visibleInPane = !hhr.scrollable ||
                                     (anchorSc.bottom > kCaptionHeightDip && anchorSc.top < H);
                if (visibleInPane) {
                    D2D1_SIZE_F tsz = renderer_.MeasureText(hhr.tooltip, 280.0f, 12.0f,
                                                            DWRITE_FONT_WEIGHT_NORMAL, true);
                    float tipW = std::ceil(tsz.width) + 18.0f;
                    float tipH = std::max(24.0f, std::ceil(tsz.height) + 10.0f);
                    float anchorMidX = (anchorSc.left + anchorSc.right) * 0.5f;
                    float tipLeft = std::clamp(anchorMidX - tipW * 0.5f, 6.0f, std::max(6.0f, W - tipW - 6.0f));
                    float tipTop = anchorSc.top - tipH - 6.0f;
                    if (tipTop < 6.0f || (hhr.scrollable && tipTop < kCaptionHeightDip + 2.0f)) {
                        tipTop = std::min(H - tipH - 6.0f, anchorSc.bottom + 6.0f);
                    }
                    D2D1_RECT_F tipRc{tipLeft, tipTop, tipLeft + tipW, tipTop + tipH};
                    renderer_.FillRounded(tipRc, 5.0f, palette_.surface);
                    renderer_.StrokeRounded(tipRc, 5.0f, palette_.line, 1.0f);
                    renderer_.DrawTextStr(hhr.tooltip,
                                          D2D1::RectF(tipRc.left + 9.0f, tipRc.top + 4.0f,
                                                      tipRc.right - 9.0f, tipRc.bottom - 4.0f),
                                          12.0f, palette_.ink, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                          false, true);
                }
            }
        }

        // Draw a 1px outer frame border on Windows 10 where DWM rounded border is absent
        if (!IsWindows11OrGreater() && (!hwnd_ || !IsZoomed(hwnd_))) {
            renderer_.StrokeRounded(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f),
                                    0.0f, palette_.line, 1.0f);
        }
    }
}

void SettingsWindow::Render() {
    if (!hwnd_ || !renderer_.BeginDraw()) return;
    if (!renderer_.IsDrawingToDC() && !draggingScrollbar_) {
        float viewH = std::max(1.0f, winHeightDip_ - kCaptionHeightDip);
        float maxScroll = std::max(0.0f, contentHeight_ - viewH);
        if (scroller_.Step(HighResTimeSeconds(), maxScroll)) {
            scrollOffset_ = scroller_.current;
            UpdateActiveSectionFromScroll();
        }
    }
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
    bool needScrollAnim = scroller_.animating;
    bool need = IsVisible() && (needScrollAnim || needCaret || needScrollbar);
    UINT desiredInterval = needScrollAnim ? 10u : 16u;

    if (need && (!timerRunning_ || timerIntervalMs_ != desiredInterval)) {
        SetTimer(hwnd_, kTimerUiAnim, desiredInterval, nullptr);
        timerRunning_ = true;
        timerIntervalMs_ = desiredInterval;
    } else if (!need && timerRunning_) {
        KillTimer(hwnd_, kTimerUiAnim);
        timerRunning_ = false;
        timerIntervalMs_ = 0;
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
    scroller_.ScrollTo(targetY, maxScroll, animate);
    scrollOffset_ = scroller_.current;
    UpdateActiveSectionFromScroll();
    if (scroller_.animating) {
        scrollbarVisibleUntilTick_ = TickMs() + 900;
    }
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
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

void SettingsWindow::CommitOrSyncExpandedDraft() {
    if (expandedSupplierId_.empty() || !editorDirty_) return;
    if (const auto* sup = preferences_.FindSupplier(expandedSupplierId_);
        sup && CanSaveExpandedSupplier(*sup)) {
        SaveExpandedSupplier();
    } else {
        SyncCurrentDraft();
    }
}

void SettingsWindow::ToggleExpandSupplier(const std::string& supplierId) {
    const SupplierConfig* targetCheck = preferences_.FindSupplier(supplierId);
    if (!targetCheck || !targetCheck->IsExpandable()) {
        return;
    }

    if (!expandedSupplierId_.empty() && editorDirty_) {
        CommitOrSyncExpandedDraft();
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

    for (const auto& hr : hitRegions_) {
        if (hr.kind == ControlKind::SupplierRowHeader && hr.strId == supplierId) {
            float editorEstH = (sup->kind == SupplierKind::OpenAiCompatible)
                                   ? 294.0f
                                   : (sup->HasQuota() ? 160.0f : 86.0f);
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

    if (sup.kind == SupplierKind::OpenAiCompatible) {
        editorFieldCount_ = 5;
        editorFields_[0].SetText(ToWide(sup.DisplayName()));
        editorFields_[0].placeholder = L"例如 DeepSeek / OpenAI";

        editorFields_[1].SetText(ToWide(sup.baseUrl));
        editorFields_[1].placeholder = L"https://api.openai.com/v1";

        editorFields_[2].SetText(ToWide(sup.model));
        editorFields_[2].placeholder = L"例如 gpt-4o-mini";

        auto savedKey = Preferences::ReadSupplierApiKey(sup.id);
        editorFields_[3].isPassword = true;
        editorFields_[3].SetText(savedKey ? ToWide(*savedKey) : L"");
        editorFields_[3].placeholder = sup.allowKeyless ? L"免 Key 模式下可留空" : L"sk-...";

        editorFields_[4].SetText(ToWide(sup.userAgent));
        editorFields_[4].placeholder = L"可选，留空使用默认 User-Agent";

        editorAllowKeyless_ = sup.allowKeyless;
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
        if (sup.kind == SupplierKind::OpenAiCompatible) {
            editorAllowKeyless_ = draft.allowKeyless;
            editorFields_[3].placeholder = editorAllowKeyless_ ? L"免 Key 模式下可留空" : L"sk-...";
        }
        editorDirty_ = true;
    }
}

bool SettingsWindow::CanSaveExpandedSupplier(const SupplierConfig& sup) const {
    if (sup.kind == SupplierKind::OpenAiCompatible) {
        bool hasUrl = !TrimWide(editorFields_[1].text).empty();
        bool hasModel = !TrimWide(editorFields_[2].text).empty();
        bool hasKey = !TrimWide(editorFields_[3].text).empty();
        return hasUrl && hasModel && (editorAllowKeyless_ || hasKey);
    }
    if (sup.HasQuota()) {
        return !TrimWide(editorFields_[0].text).empty() &&
               !TrimWide(editorFields_[1].text).empty();
    }
    return false;
}

void SettingsWindow::SaveExpandedSupplier() {
    SupplierConfig* sup = preferences_.FindSupplierMut(expandedSupplierId_);
    if (!sup) return;

    auto setFeedback = [&](std::wstring msg, bool isErr) {
        editorFeedback_ = std::move(msg);
        editorFeedbackIsError_ = isErr;
        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
    };

    try {
        if (sup->kind == SupplierKind::OpenAiCompatible) {
            std::string name    = TrimUtf8(editorFields_[0].Utf8Text());
            std::string baseUrl = TrimUtf8(editorFields_[1].Utf8Text());
            std::string model   = TrimUtf8(editorFields_[2].Utf8Text());
            std::string apiKey  = TrimUtf8(editorFields_[3].Utf8Text());
            std::string ua      = TrimUtf8(editorFields_[4].Utf8Text());

            if (baseUrl.empty() || model.empty()) {
                setFeedback(L"请填写接口地址与模型名称", true);
                return;
            }
            if (!editorAllowKeyless_ && apiKey.empty()) {
                setFeedback(L"请填写 API Key 或勾选免 Key", true);
                return;
            }

            const bool wasConfigured = Preferences::IsSupplierConfigured(*sup);

            sup->name = name.empty() ? "OpenAI 兼容" : name;
            sup->baseUrl = baseUrl;
            sup->model = model;
            sup->allowKeyless = editorAllowKeyless_;
            sup->userAgent = ua;

            editorFields_[0].SetText(ToWide(sup->name));
            editorFields_[1].SetText(ToWide(baseUrl));
            editorFields_[2].SetText(ToWide(model));
            editorFields_[3].SetText(ToWide(apiKey));
            editorFields_[4].SetText(ToWide(ua));

            if (!apiKey.empty()) {
                Preferences::SaveSupplierApiKey(sup->id, apiKey);
            } else {
                Preferences::RemoveSupplierApiKey(sup->id);
            }

            if (!wasConfigured && Preferences::IsSupplierConfigured(*sup) &&
                std::find(preferences_.enabledTranslationIds.begin(),
                          preferences_.enabledTranslationIds.end(), sup->id) ==
                preferences_.enabledTranslationIds.end()) {
                preferences_.enabledTranslationIds.push_back(sup->id);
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

            const bool wasConfigured = Preferences::IsSupplierConfigured(*sup);
            Preferences::SaveCredentials(*mp, Credentials{ak, sk});
            if (!wasConfigured &&
                std::find(preferences_.enabledTranslationIds.begin(),
                          preferences_.enabledTranslationIds.end(), sup->id) ==
                preferences_.enabledTranslationIds.end()) {
                preferences_.enabledTranslationIds.push_back(sup->id);
            }
            if (preferences_.ocrProvider != CloudProvider::WindowsOcr &&
                preferences_.ocrProvider != *mp &&
                !Preferences::HasStoredCredentials(preferences_.ocrProvider)) {
                preferences_.ocrProvider = *mp;
            }
            editorFields_[0].SetText(ToWide(ak));
            editorFields_[1].SetText(ToWide(sk));

            drafts_.erase(sup->id);
            editorDirty_ = false;
            SaveAndNotify();
            setFeedback(L"密钥已保存", false);
            InvalidateProviderUsage(*mp);
        }
    } catch (const std::exception& ex) {
        setFeedback(ToWide(ex.what()), true);
    }
}

void SettingsWindow::ClearExpandedSupplierSecrets() {
    const SupplierConfig* sup = preferences_.FindSupplier(expandedSupplierId_);
    if (!sup) return;

    try {
        if (sup->kind == SupplierKind::OpenAiCompatible) {
            Preferences::RemoveSupplierApiKey(sup->id);
            editorFields_[3].SetText(L"");
            drafts_.erase(sup->id);
            editorDirty_ = false;
            SaveAndNotify();
        } else if (auto mp = sup->MeteredProvider()) {
            Preferences::RemoveCredentials(*mp);
            if (preferences_.ocrProvider == *mp) {
                preferences_.ocrProvider = preferences_.ActiveOcrProvider().value_or(CloudProvider::WindowsOcr);
            }
            editorFields_[0].SetText(L"");
            editorFields_[1].SetText(L"");
            drafts_.erase(sup->id);
            editorDirty_ = false;
            SaveAndNotify();
            InvalidateProviderUsage(*mp);
        }
        editorFeedback_ = L"密钥已移除";
        editorFeedbackIsError_ = false;
    } catch (const std::exception& ex) {
        editorFeedback_ = ToWide(ex.what());
        editorFeedbackIsError_ = true;
    }

    BuildLayout();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void SettingsWindow::DeleteSupplier(const std::string& supplierId) {
    const SupplierConfig* target = preferences_.FindSupplier(supplierId);
    if (!target || !target->CanDelete()) return;

    if (target->kind == SupplierKind::OpenAiCompatible || target->kind == SupplierKind::Bilibili) {
        try { Preferences::RemoveSupplierApiKey(supplierId); } catch (...) {}
    } else if (auto mp = target->MeteredProvider()) {
        try { Preferences::RemoveCredentials(*mp); } catch (...) {}
        for (bool isOcr : {false, true}) {
            int s = UsageSlotIndex(*mp, isOcr);
            if (s >= 0) {
                auto& st = usageSlots_[static_cast<size_t>(s)];
                st.version++;
                st.used.reset();
                st.status.clear();
                st.liveAttempted = false;
                st.querying = false;
            }
        }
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
    RefreshVisibleUsageRings();
    UpdateAnimationTimer();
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
    auto pushCatalog = [&](SupplierKind kind, const wchar_t* title, int icon, bool singleton) {
        bool exists = singleton && hasKind(kind);
        PopupMenuItem item;
        item.id = static_cast<int>(kind) + 1;
        item.title = title;
        item.iconResId = icon;
        item.enabled = !exists;
        if (exists) item.rightBadge = L"已添加";
        items.push_back(std::move(item));
    };

    pushCatalog(SupplierKind::OpenAiCompatible, L"OpenAI 兼容", IDR_SVG_SPARKLES,  false);
    pushCatalog(SupplierKind::Google,           L"Google 翻译", IDR_SVG_GLOBE,     true);
    pushCatalog(SupplierKind::Edge,             L"Edge 翻译",   IDR_SVG_COMPASS,   true);
    pushCatalog(SupplierKind::Volcengine,       L"火山引擎",    IDR_SVG_FLAME,     true);
    pushCatalog(SupplierKind::Aliyun,           L"阿里云",      IDR_SVG_LANGUAGES, true);

    float scale = GetWindowDpiScale(hwnd_);
    POINT clientPt{
        static_cast<int>(std::lround(anchorContentRect.left * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_ + 3.0f) * scale))
    };
    ClientToScreen(hwnd_, &clientPt);

    PopupMenu::Show(hwnd_, clientPt, 184.0f, std::move(items), palette_,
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
            bool autoEnableNow = created.SupportsTextTranslation() && Preferences::IsSupplierConfigured(created);

            preferences_.suppliers.push_back(std::move(created));
            if (autoEnableNow &&
                std::find(preferences_.enabledTranslationIds.begin(),
                          preferences_.enabledTranslationIds.end(), newId) ==
                preferences_.enabledTranslationIds.end()) {
                preferences_.enabledTranslationIds.push_back(newId);
            }

            SaveAndNotify();

            if (kind == SupplierKind::OpenAiCompatible ||
                kind == SupplierKind::Volcengine ||
                kind == SupplierKind::Aliyun) {
                if (!expandedSupplierId_.empty() && editorDirty_) {
                    CommitOrSyncExpandedDraft();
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
        nullptr, false, kMenuTagAddSupplier);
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
        static_cast<int>(std::lround(anchorContentRect.right * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_) * scale))
    };
    ClientToScreen(hwnd_, &pt);

    PopupMenu::Show(hwnd_, pt, 148.0f, std::move(items), palette_,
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
        nullptr, true, kMenuTagSourceLang);
}

void SettingsWindow::OpenTargetLanguageMenu(D2D1_RECT_F anchorContentRect) {
    if (PopupMenu::WasJustDismissedFor(hwnd_, kMenuTagTargetLang)) return;

    std::vector<PopupMenuItem> items;
    PopupMenuItem autoItem;
    autoItem.id = 1;
    autoItem.title = L"自动选择";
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
        static_cast<int>(std::lround(anchorContentRect.right * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_) * scale))
    };
    ClientToScreen(hwnd_, &pt);

    PopupMenu::Show(hwnd_, pt, 148.0f, std::move(items), palette_,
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
        nullptr, true, kMenuTagTargetLang);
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
        it.selected = (cp == current);
        items.push_back(std::move(it));
    }

    float scale = GetWindowDpiScale(hwnd_);
    POINT pt{
        static_cast<int>(std::lround(anchorContentRect.right * scale)),
        static_cast<int>(std::lround((anchorContentRect.bottom - scrollOffset_) * scale))
    };
    ClientToScreen(hwnd_, &pt);

    PopupMenu::Show(hwnd_, pt, 148.0f, std::move(items), palette_,
        [this](int chosenId) {
            preferences_.ocrProvider = static_cast<CloudProvider>(chosenId - 1);
            SaveAndNotify();
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            RequestUsage(preferences_.ocrProvider, true, false);
        },
        nullptr, true, kMenuTagOcrProvider);
}

// ==================== ASYNC CLOUD QUOTA RINGS ====================

void SettingsWindow::RefreshVisibleUsageRings() {
    std::string curMonth = BillingMonth(NowUnixSeconds());
    if (curMonth != billingMonth_) {
        for (int s : {0, 1, 3}) { // Monthly quotas reset on month boundary; slot 2 (Volcengine OCR) is cumulative
            usageSlots_[static_cast<size_t>(s)].version++;
            usageSlots_[static_cast<size_t>(s)].used.reset();
            usageSlots_[static_cast<size_t>(s)].status.clear();
            usageSlots_[static_cast<size_t>(s)].liveAttempted = false;
            usageSlots_[static_cast<size_t>(s)].querying = false;
        }
        billingMonth_ = std::move(curMonth);
    }

    for (const auto& sup : preferences_.suppliers) {
        if (auto mp = sup.MeteredProvider()) {
            if (Preferences::IsSupplierConfigured(sup) && preferences_.UsesTranslation(sup.id)) {
                RequestUsage(*mp, false, false);
            }
        }
    }
    if (auto activeOcr = preferences_.ActiveOcrProvider()) {
        RequestUsage(*activeOcr, true, false);
    }
}

void SettingsWindow::InvalidateProviderUsage(CloudProvider provider) {
    for (bool isOcr : {false, true}) {
        int slot = UsageSlotIndex(provider, isOcr);
        if (slot < 0) continue;
        auto& st = usageSlots_[static_cast<size_t>(slot)];
        st.version++;
        st.used.reset();
        st.status.clear();
        st.liveAttempted = false;
        st.querying = false;
    }
    BuildLayout();
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    RefreshVisibleUsageRings();
}

void SettingsWindow::RequestUsage(CloudProvider provider, bool ocr, bool requested) {
    int slot = UsageSlotIndex(provider, ocr);
    if (slot < 0) return;

    auto& st = usageSlots_[static_cast<size_t>(slot)];

    if (!Preferences::HasStoredCredentials(provider)) {
        st.querying = false;
        st.used.reset();
        st.status = L"请在设置中填写" + ToWide(CloudProviderName(provider)) + L"访问密钥。";
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (st.querying) return;
    bool loaded = st.used.has_value() || !st.status.empty();
    if (loaded && (!requested || st.liveAttempted)) {
        return;
    }

    if (!session_ || !hwnd_ || !IsWindow(hwnd_)) return;

    st.querying = true;
    uint64_t ver = ++st.version;
    std::optional<double> prevCached = st.used;
    st.status = L"正在查询用量...";
    InvalidateRect(hwnd_, nullptr, FALSE);

    HWND targetHwnd = hwnd_;
    auto session = session_;
    bool alreadyLoaded = loaded;

    static std::atomic<uint64_t> s_usageSeq{1};
    std::string baseReqId = "usage-" + std::to_string(s_usageSeq.fetch_add(1));

    std::thread([session, targetHwnd, slot, ver, provider, ocr, requested, alreadyLoaded, prevCached, baseReqId]() {
        auto* payload = new AsyncUsagePayload();
        payload->slotIndex = slot;
        payload->version = ver;

        std::optional<double> cached = prevCached;
        if (!alreadyLoaded) {
            try {
                int64_t now = NowUnixSeconds();
                WindowMessage snapReq;
                snapReq.action = WindowAction::ReadUsage;
                snapReq.id = baseReqId + "-c";
                snapReq.provider = provider;
                snapReq.ocr = ocr;
                snapReq.cached = true;
                WindowMessage snap = session->Request(std::move(snapReq));
                if (snap.used.has_value()) {
                    cached = snap.used;
                }
                if (!requested && snap.checkedAt.has_value() &&
                    now >= *snap.checkedAt && (now - *snap.checkedAt) < kUsageCacheFreshSeconds) {
                    payload->used = cached;
                    if (snap.note.has_value() && !snap.note->empty()) {
                        payload->status = ToWide(*snap.note);
                    }
                    if (!IsWindow(targetHwnd) ||
                        !PostMessageW(targetHwnd, WM_APP_USAGE_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
                        delete payload;
                    }
                    return;
                }
            } catch (...) {
                // Fall through to live query below
            }
        }

        payload->liveAttempt = true;
        try {
            WindowMessage liveReq;
            liveReq.action = WindowAction::ReadUsage;
            liveReq.id = baseReqId + "-l";
            liveReq.provider = provider;
            liveReq.ocr = ocr;
            liveReq.cached = false;

            WindowMessage reply = session->Request(std::move(liveReq));
            payload->used = reply.used.has_value() ? reply.used : cached;
            if (reply.note.has_value() && !reply.note->empty()) {
                payload->status = ToWide(*reply.note);
            }
        } catch (const std::exception& ex) {
            payload->used = cached;
            payload->status = ToWide(ex.what());
        }

        if (!IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, WM_APP_USAGE_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

std::wstring SettingsWindow::FormatUsagePopoverText(int slot) const {
    if (slot < 0 || slot >= 4) return {};
    const auto& st = usageSlots_[static_cast<size_t>(slot)];
    auto [provider, ocr] = SlotToProviderAndMode(slot);
    (void)provider;

    std::wstring countStr;
    // Mirror SettingsWindow.xaml.cs: hide stale cached count while actively querying a live refresh
    std::optional<double> shownUsed = st.querying ? std::nullopt : st.used;
    if (shownUsed.has_value()) {
        wchar_t buf[64]{};
        if (ocr) {
            std::swprintf(buf, std::size(buf), L"%.0f/%.0f次", *shownUsed, st.limit);
        } else {
            std::swprintf(buf, std::size(buf), L"%.2f/%.2f万字符", *shownUsed / 10000.0, st.limit / 10000.0);
        }
        countStr = buf;
    }

    std::wstring statusStr = st.querying ? L"正在查询用量..." : st.status;
    if (!countStr.empty() && !statusStr.empty()) {
        return countStr + L"\n" + statusStr;
    }
    if (!countStr.empty()) return countStr;
    if (!statusStr.empty()) return statusStr;
    return L"悬停或按下以查询用量。";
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
    if (changingShortcuts_) return;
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
    shortcutStatus_.clear();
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
    if (!recordingCommand_.has_value()) return;
    recordingCommand_.reset();
    recPendingShortcut_.reset();
    recPromptOverride_.clear();
    if (!shortcutStatusIsError_) {
        shortcutStatus_.clear();
    }
    if (hwnd_) KillTimer(hwnd_, kTimerShortcutCommit);

    if (resumeHooks && session_) {
        WindowMessage msg;
        msg.action = WindowAction::ResumeShortcuts;
        session_->TrySend(msg);
    }

    if (hwnd_ && IsWindow(hwnd_)) {
        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void SettingsWindow::CommitRecordedShortcut(Command cmd, const Shortcut& shortcut) {
    if (!shortcut.IsValid() || changingShortcuts_) return;
    if (hwnd_) KillTimer(hwnd_, kTimerShortcutCommit);

    recordingCommand_.reset();
    recPendingShortcut_.reset();
    recPromptOverride_.clear();
    shortcutStatus_.clear();
    shortcutStatusIsError_ = false;

    if (!session_ || !hwnd_) {
        preferences_.bindings[cmd] = shortcut;
        SaveAndNotify();
        BuildLayout();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    changingShortcuts_ = true;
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
        payload->shortcut = shortcut;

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
            WindowMessage resumeMsg;
            resumeMsg.action = WindowAction::ResumeShortcuts;
            session->TrySend(resumeMsg);
        }

        if (!IsWindow(targetHwnd) ||
            !PostMessageW(targetHwnd, WM_APP_SHORTCUT_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void SettingsWindow::RestoreDefaultShortcuts() {
    if (changingShortcuts_) return;
    CancelShortcutRecording(true);
    shortcutStatus_.clear();
    shortcutStatusIsError_ = false;

    if (!session_ || !hwnd_) {
        preferences_.bindings.clear();
        SaveAndNotify();
        BuildLayout();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    changingShortcuts_ = true;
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
    if (changingShortcuts_) return true;

    uint32_t mods = CurrentHeldModifiers();
    Shortcut candidate{mods, 0, false, button};
    if (!candidate.IsValid()) {
        if (button == MouseShortcutButton::Middle) {
            recPromptOverride_ = L"鼠标中键需同时搭配 Ctrl、Alt、Shift 或 Win。";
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
    if (changingShortcuts_) return true;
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
            if (recPendingShortcut_.has_value() &&
                recPendingShortcut_->vk == 0 &&
                recPendingShortcut_->modifiers == singleBit &&
                (TickMs() - recLastReleaseTick_) <= 900) {
                Shortcut dbl{singleBit, 0, true, MouseShortcutButton::None};
                CommitRecordedShortcut(targetCmd, dbl);
                return true;
            }
            recPeakMods_ |= mods | singleBit;
            if (recPendingShortcut_.has_value()) {
                bool stale = (TickMs() - recLastReleaseTick_) > 1200;
                bool incompatibleMods = ((recPendingShortcut_->modifiers & (mods | singleBit)) != (mods | singleBit));
                if (stale || incompatibleMods) {
                    if (hwnd_) KillTimer(hwnd_, kTimerShortcutCommit);
                    recPendingShortcut_.reset();
                    recPromptOverride_.clear();
                }
            } else {
                recPromptOverride_.clear();
            }
        } else if (isUp) {
            if (mods == 0 && !recSawNonModifier_ && recPeakMods_ != 0) {
                uint32_t chordMods = recPeakMods_;
                recPeakMods_ = 0;

                if (recPendingShortcut_.has_value() &&
                    recPendingShortcut_->vk == 0 &&
                    recPendingShortcut_->modifiers == chordMods &&
                    (TickMs() - recLastReleaseTick_) <= 900) {
                    Shortcut dbl{chordMods, 0, true, MouseShortcutButton::None};
                    CommitRecordedShortcut(targetCmd, dbl);
                    return true;
                }

                if (std::popcount(chordMods) >= 2) {
                    recPendingShortcut_ = Shortcut{chordMods, 0, false, MouseShortcutButton::None};
                    recLastReleaseTick_ = TickMs();
                    recPromptOverride_ = L"再按一次可设为 双击 " + ToWide(Shortcut::ModifierLabel(chordMods));
                    if (hwnd_) SetTimer(hwnd_, kTimerShortcutCommit, 380, nullptr);
                } else {
                    recPendingShortcut_ = Shortcut{chordMods, 0, true, MouseShortcutButton::None};
                    recLastReleaseTick_ = TickMs();
                    recPromptOverride_ = L"再按一次设为 双击 " + ToWide(Shortcut::ModifierLabel(chordMods)) + L"，按 Esc 取消";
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

        uint64_t nowTick = TickMs();
        if (recPendingShortcut_.has_value() &&
            !recPendingShortcut_->IsMouse() &&
            recPendingShortcut_->vk == vk &&
            recPendingShortcut_->modifiers == mods) {
            uint64_t maxGap = recPendingShortcut_->doubleTap ? 1200ULL : 480ULL;
            if ((nowTick - recLastReleaseTick_) <= maxGap) {
                Shortcut dbl{mods, vk, true, MouseShortcutButton::None};
                if (dbl.IsValid()) {
                    CommitRecordedShortcut(targetCmd, dbl);
                    return true;
                }
            }
        }

        Shortcut single{mods, vk, false, MouseShortcutButton::None};
        Shortcut dbl{mods, vk, true, MouseShortcutButton::None};

        if (single.IsValid()) {
            if (dbl.IsValid() && hwnd_) {
                recPendingShortcut_ = single;
                recLastReleaseTick_ = nowTick;
                recPromptOverride_ = L"再按一次可设为 " + dbl.ToWide();
                SetTimer(hwnd_, kTimerShortcutCommit, 360, nullptr);
                BuildLayout();
                InvalidateRect(hwnd_, nullptr, FALSE);
            } else {
                CommitRecordedShortcut(targetCmd, single);
            }
            return true;
        }

        if (dbl.IsValid()) {
            recPendingShortcut_ = dbl;
            recLastReleaseTick_ = nowTick;
            recPromptOverride_ = L"再按一次设为 " + dbl.ToWide() + L"，按 Esc 取消";
            BuildLayout();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return true;
        }

        recPendingShortcut_.reset();
        recPromptOverride_ = L"请同时按下 Ctrl、Alt、Shift 或 Win 与其他按键。";
        BuildLayout();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }

    return true;
}

// ==================== HIT TESTING & MOUSE INTERACTION ====================

int SettingsWindow::HitTestRegion(float dipX, float dipY) const {
    bool inRightViewport = (dipX >= kSidebarWidthDip && dipY >= kCaptionHeightDip);
    float scrolledY = dipY + scrollOffset_;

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
    int hit = HitTestRegion(dipX, dipY);
    bool ibeam = false;
    bool hand = false;

    if (hit >= 0) {
        const auto& hr = hitRegions_[static_cast<size_t>(hit)];
        if (hr.kind == ControlKind::UsageRingHover) {
            hand = true;
            // Instant Direct2D left-side popover handles UsageRingHover; trigger live refresh on MouseEnter!
            if (hit != hoveredHit_) {
                auto [prov, isOcr] = SlotToProviderAndMode(hr.index);
                RequestUsage(prov, isOcr, true);
            }
        }

        if (hr.kind == ControlKind::EditorTextField) {
            int fIdx = hr.index;
            if (fIdx >= 0 && fIdx < editorFieldCount_ && editorFields_[static_cast<size_t>(fIdx)].enabled) {
                ibeam = true;
            }
        } else if (hr.kind == ControlKind::UrlLink && hr.enabled) {
            hand = true;
        } else if (hr.kind == ControlKind::SidebarUpgradeBtn && hr.enabled && hr.index == 1) {
            hand = true;
        }
    }

    tooltip_.Hide();
    SetCursor(LoadCursorW(nullptr, ibeam ? IDC_IBEAM : (hand ? IDC_HAND : IDC_ARROW)));

    if (hit != hoveredHit_) {
        hoveredHit_ = hit;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void SettingsWindow::RefreshHoverAtCursor() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    POINT pt{};
    if (!GetCursorPos(&pt) || !ScreenToClient(hwnd_, &pt)) return;
    RECT cli{};
    GetClientRect(hwnd_, &cli);
    if (!PtInRect(&cli, pt)) return;
    float scale = GetWindowDpiScale(hwnd_);
    UpdateHover(static_cast<float>(pt.x) / scale, static_cast<float>(pt.y) / scale);
}

void SettingsWindow::OnLeftButtonDown(float dipX, float dipY, bool shiftHeld, bool doubleClick) {
    float viewH = std::max(1.0f, winHeightDip_ - kCaptionHeightDip);
    if (dipX >= winWidthDip_ - 13.0f && dipY >= kCaptionHeightDip && contentHeight_ > viewH + 1.0f) {
        draggingScrollbar_ = true;
        scrollbarDragGrabY_ = dipY;
        scrollbarDragStartOffset_ = scrollOffset_;
        scroller_.Reset(scrollOffset_);
        SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    int hit = HitTestRegion(dipX, dipY);

    if (recordingCommand_.has_value() && !changingShortcuts_) {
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

    pressedHit_ = (hit >= 0 && hitRegions_[static_cast<size_t>(hit)].enabled) ? hit : -1;
    if (pressedHit_ >= 0) {
        SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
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
        scroller_.Reset(scrollOffset_);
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
    int clicked = (hit >= 0 && hit == pressedHit_ && hitRegions_[static_cast<size_t>(hit)].enabled)
                      ? hit
                      : -1;
    pressedHit_ = -1;
    UpdateHover(dipX, dipY);
    InvalidateRect(hwnd_, nullptr, FALSE);

    if (clicked < 0 || clicked >= static_cast<int>(hitRegions_.size())) return;
    HitRegion hr = hitRegions_[static_cast<size_t>(clicked)];

    switch (hr.kind) {
        case ControlKind::NavPill:
            ScrollToSection(static_cast<Section>(hr.index), true);
            break;

        case ControlKind::SidebarUpgradeBtn:
            if (hr.index == 1) {
                if (updateStatus_.manualUpgradeRequired) {
                    std::wstring url = updateStatus_.releaseUrl.empty()
                                           ? L"https://github.com/TermiQue/luqri/releases/latest"
                                           : ToWide(updateStatus_.releaseUrl);
                    OpenExternalUrl(hwnd_, url);
                } else if (session_ && !session_->IsClosed()) {
                    WindowMessage req;
                    req.action = WindowAction::ApplyUpdate;
                    session_->TrySend(req);
                }
            }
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
            if (!currentlyEnabled) {
                if (const auto* sup = preferences_.FindSupplier(hr.strId)) {
                    if (auto mp = sup->MeteredProvider()) {
                        RequestUsage(*mp, false, false);
                    }
                }
            }
            break;
        }

        case ControlKind::UsageRingHover: {
            if (hr.index >= 0 && hr.index < 4) {
                auto [prov, isOcr] = SlotToProviderAndMode(hr.index);
                if (Preferences::HasStoredCredentials(prov)) {
                    auto& st = usageSlots_[static_cast<size_t>(hr.index)];
                    if (!st.querying) {
                        st.liveAttempted = false;
                        RequestUsage(prov, isOcr, true);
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
        case ControlKind::SupplierCapIcon:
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
                if (!TrimWide(txt).empty()) {
                    if (WriteClipboardText(hwnd_, txt)) {
                        editorFeedback_ = L"已复制密钥";
                        editorFeedbackIsError_ = false;
                    } else {
                        editorFeedback_ = L"无法写入剪贴板，请重试。";
                        editorFeedbackIsError_ = true;
                    }
                    BuildLayout();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            }
            break;

        case ControlKind::EditorFieldPaste:
            if (hr.index >= 0 && hr.index < editorFieldCount_) {
                std::wstring clip;
                if (!ReadClipboardText(hwnd_, clip)) {
                    editorFeedback_ = IsClipboardFormatAvailable(CF_UNICODETEXT)
                                          ? L"无法读取剪贴板，请重试。"
                                          : L"剪贴板中没有可粘贴的文字。";
                    editorFeedbackIsError_ = IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE;
                    BuildLayout();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    break;
                }
                std::wstring trimmed = TrimWide(clip);
                if (trimmed.empty()) {
                    editorFeedback_ = L"剪贴板中没有可粘贴的文字。";
                    editorFeedbackIsError_ = false;
                    BuildLayout();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    break;
                }
                std::wstring clean;
                clean.reserve(trimmed.size());
                for (wchar_t ch : trimmed) {
                    if (ch != L'\r' && ch != L'\n') clean.push_back(ch);
                }
                editorFields_[static_cast<size_t>(hr.index)].SetText(std::move(clean));
                editorDirty_ = true;
                SyncCurrentDraft();
                editorFeedback_.clear();
                focusedField_ = hr.index;
                caretBlinkResetTick_ = TickMs();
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

        case ControlKind::CheckUpdateBtn:
            if (session_ && !session_->IsClosed()) {
                WindowMessage req;
                req.action = WindowAction::CheckUpdate;
                session_->TrySend(req);
            }
            break;

        case ControlKind::ApplyUpdateBtn:
            if (updateStatus_.manualUpgradeRequired) {
                std::wstring url = updateStatus_.releaseUrl.empty()
                                       ? L"https://github.com/TermiQue/luqri/releases/latest"
                                       : ToWide(updateStatus_.releaseUrl);
                OpenExternalUrl(hwnd_, url);
            } else if (session_ && !session_->IsClosed()) {
                WindowMessage req;
                req.action = WindowAction::ApplyUpdate;
                session_->TrySend(req);
            }
            break;

        case ControlKind::AutoCheckUpdateToggle:
            preferences_.autoCheckUpdates = !preferences_.autoCheckUpdates;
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

    if (scroller_.OnWheel(delta, 30.0f, viewH, maxScroll)) {
        scrollOffset_ = scroller_.current;
        scrollbarVisibleUntilTick_ = TickMs() + 1000;
        UpdateActiveSectionFromScroll();
        RefreshHoverAtCursor();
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

        case WM_NCPAINT: {
            BOOL comp = FALSE;
            if (FAILED(DwmIsCompositionEnabled(&comp)) || !comp) {
                return 0;
            }
            break;
        }

        case WM_NCACTIVATE: {
            BOOL comp = FALSE;
            if (FAILED(DwmIsCompositionEnabled(&comp)) || !comp) {
                return DefWindowProcW(hwnd, msg, wParam, -1);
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

        case WM_SETTINGCHANGE: {
            ThemePalette::InvalidateCache();
            self->palette_ = ThemePalette::Detect();
            self->ApplyThemeAndBackdrop();
            self->UpdateAnimationTimer();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }

        case WM_ACTIVATE: {
            if (LOWORD(wParam) == WA_INACTIVE) {
                if (self->recordingCommand_.has_value() && !self->changingShortcuts_) {
                    self->shortcutStatus_.clear();
                    self->shortcutStatusIsError_ = false;
                    self->CancelShortcutRecording(true);
                }
            } else if (self->IsVisible()) {
                self->ReadStartupSetting();
                self->BuildLayout();
                self->RefreshVisibleUsageRings();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            self->Render();
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_PRINT: {
            return DefWindowProcW(hwnd, msg, wParam, lParam & ~static_cast<LPARAM>(PRF_NONCLIENT));
        }

        case WM_PRINTCLIENT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            if (hdc) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                float dpi = static_cast<float>(std::max(96u, GetDpiForWindow(hwnd)));
                if (self->renderer_.BeginDrawDC(hdc, rc, dpi, false)) {
                    self->LayoutOrPaint(true);
                    self->renderer_.EndDrawDC();
                }
            }
            return 0;
        }

        case WM_TIMER: {
            if (wParam == kTimerUiAnim) {
                if (!self->draggingScrollbar_) {
                    float viewH = std::max(1.0f, self->winHeightDip_ - kCaptionHeightDip);
                    float maxScroll = std::max(0.0f, self->contentHeight_ - viewH);
                    if (self->scroller_.Step(HighResTimeSeconds(), maxScroll)) {
                        self->scrollOffset_ = self->scroller_.current;
                        self->UpdateActiveSectionFromScroll();
                        self->RefreshHoverAtCursor();
                    }
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                self->UpdateAnimationTimer();
                return 0;
            }
            if (wParam == kTimerShortcutCommit) {
                KillTimer(hwnd, kTimerShortcutCommit);
                if (self->recordingCommand_.has_value() &&
                    !self->changingShortcuts_ &&
                    self->recPendingShortcut_.has_value() &&
                    !self->recPendingShortcut_->doubleTap &&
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
                    if (self->editorFields_[static_cast<size_t>(self->focusedField_)].OnKeyDown(
                            hwnd, static_cast<UINT>(wParam), ctrl, shift)) {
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
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && (wParam == 0x17 || wParam == 0x0D || wParam == 0x08 || wParam == 0x11)) {
                if (wParam != VK_BACK || (GetKeyState('H') & 0x8000) != 0) {
                    return 0;
                }
            }
            if (self->focusedField_ >= 0 && self->focusedField_ < self->editorFieldCount_) {
                if (self->editorFields_[static_cast<size_t>(self->focusedField_)].OnChar(
                        static_cast<wchar_t>(wParam))) {
                    self->caretBlinkResetTick_ = TickMs();
                    InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
            }
            break;
        }

        case WM_KILLFOCUS:
            if (self->recordingCommand_.has_value() && !self->changingShortcuts_) {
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
                    st.querying = false;
                    if (p->liveAttempt) st.liveAttempted = true;
                    st.used = p->used;
                    st.status = std::move(p->status);
                    self->BuildLayout();
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }

        case WM_APP_SHORTCUT_RESULT: {
            std::unique_ptr<AsyncShortcutPayload> p(reinterpret_cast<AsyncShortcutPayload*>(lParam));
            if (p && p->seq == self->shortcutReqSeq_) {
                self->changingShortcuts_ = false;
                self->unavailableCommands_ = std::move(p->unavailable);
                if (!p->error.empty()) {
                    self->shortcutStatus_ = ToWide(p->error);
                    self->shortcutStatusIsError_ = true;
                    self->preferences_ = Preferences::Load();
                } else {
                    self->shortcutStatus_.clear();
                    self->shortcutStatusIsError_ = false;
                    if (p->isRestore) {
                        self->preferences_.bindings.clear();
                    } else {
                        self->preferences_.bindings[p->command] = p->shortcut;
                    }
                    if (self->onPreferencesChanged_) {
                        self->onPreferencesChanged_(self->preferences_);
                    }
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
