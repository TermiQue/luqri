#include "translation_window.hpp"

#include <commctrl.h>
#include <richedit.h>
#include <windowsx.h>

namespace luqri {

namespace {

constexpr wchar_t kTranslationWndClass[] = L"Luqri.TranslationWindow";

constexpr UINT WM_APP_TRANSLATE_RESULT = WM_APP + 20;
constexpr UINT WM_APP_SPEECH_EVENT     = WM_APP + 21;
constexpr UINT WM_APP_CHECK_DEACTIVATE = WM_APP + 22;

constexpr UINT_PTR kTimerAnimId = 1;

constexpr float kWindowWidthDip     = 412.0f;
constexpr float kOuterPadDip        = 12.0f;
constexpr float kHeaderHeightDip    = 36.0f;
constexpr float kCardRadiusDip      = 10.0f;
constexpr float kBtnRadiusDip       = 6.0f;
constexpr float kEditorMinHeightDip = 56.0f;
constexpr float kEditorMaxHeightDip = 160.0f;
constexpr float kMaxWinHeightDip    = 620.0f;

void EnsureRichEditLoaded() {
    static HMODULE mod = LoadLibraryW(L"Msftedit.dll");
    (void)mod;
}

bool ContainsChineseChars(std::wstring_view text) noexcept {
    for (wchar_t ch : text) {
        if ((ch >= 0x4E00 && ch <= 0x9FFF) ||
            (ch >= 0x3400 && ch <= 0x4DBF) ||
            (ch >= 0xF900 && ch <= 0xFAFF)) {
            return true;
        }
    }
    return false;
}

bool ContainsUnsupportedScriptOnly(std::wstring_view text) noexcept {
    bool hasAlphaOrCjk = false;
    bool hasLatinOrHan = false;
    for (wchar_t ch : text) {
        if ((ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z')) {
            hasAlphaOrCjk = true;
            hasLatinOrHan = true;
        } else if ((ch >= 0x4E00 && ch <= 0x9FFF) || (ch >= 0x3400 && ch <= 0x4DBF)) {
            hasAlphaOrCjk = true;
            hasLatinOrHan = true;
        } else if ((ch >= 0x3040 && ch <= 0x30FF) || // Hiragana & Katakana
                   (ch >= 0xAC00 && ch <= 0xD7AF) || // Hangul
                   (ch >= 0x0400 && ch <= 0x04FF) || // Cyrillic
                   (ch >= 0x0600 && ch <= 0x06FF) || // Arabic
                   (ch >= 0x0E00 && ch <= 0x0E7F)) { // Thai
            hasAlphaOrCjk = true;
        }
    }
    return hasAlphaOrCjk && !hasLatinOrHan;
}

} // namespace

TranslationWindow::TranslationWindow(std::shared_ptr<WindowSession> session,
                                     std::function<Preferences()> getPreferences,
                                     std::function<void()> onOpenSettings,
                                     std::function<void()> onQuitApp)
    : session_(std::move(session)),
      getPreferences_(std::move(getPreferences)),
      onOpenSettings_(std::move(onOpenSettings)),
      onQuitApp_(std::move(onQuitApp)) {
    palette_ = ThemePalette::Detect();
}

TranslationWindow::~TranslationWindow() {
    Destroy();
}

bool TranslationWindow::IsVisible() const noexcept {
    return hwnd_ != nullptr && IsWindow(hwnd_) && IsWindowVisible(hwnd_);
}

bool TranslationWindow::EnsureWindow() {
    if (hwnd_ && IsWindow(hwnd_)) return true;

    EnsureRichEditLoaded();

    static bool registered = false;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &TranslationWindow::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_LUQRI_APP));
        wc.hIconSm = wc.hIcon;
        wc.lpszClassName = kTranslationWndClass;
        RegisterClassExW(&wc);
        registered = true;
    }

    palette_ = ThemePalette::Detect();

    POINT pt{};
    GetCursorPos(&pt);
    RECT work = GetMonitorWorkArea(pt);
    int initW = static_cast<int>(std::lround(kWindowWidthDip));
    int initH = 200;
    int initX = work.left + ((work.right - work.left) - initW) / 2;
    int initY = work.top + ((work.bottom - work.top) - initH) / 2;

    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kTranslationWndClass,
        L"Luqri",
        WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        initX, initY, initW, initH,
        nullptr, nullptr, hInst, this);

    if (!hwnd_) return false;

    ApplyDwmWindowFrame(hwnd_, palette_.dark, true);
    renderer_.Attach(hwnd_, false);
    tooltip_.Init(hwnd_);
    EnsureRichEdit();
    ApplyThemeAndFonts();
    SetPinned(pinned_);
    return true;
}

void TranslationWindow::EnsureRichEdit() {
    if (!hwnd_ || (richEdit_ && IsWindow(richEdit_))) return;

    richEdit_ = CreateWindowExW(
        0,
        MSFTEDIT_CLASS,
        L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
        16, 48, 360, 64,
        hwnd_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(1001)),
        GetModuleHandleW(nullptr),
        nullptr);

    if (!richEdit_) return;

    SendMessageW(richEdit_, EM_SETTEXTMODE, TM_PLAINTEXT | TM_MULTILEVELUNDO | TM_MULTICODEPAGE, 0);
    SendMessageW(richEdit_, EM_EXLIMITTEXT, 0, 200000);
    SendMessageW(richEdit_, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_REQUESTRESIZE);
    SendMessageW(richEdit_, EM_SETLANGOPTIONS, 0, IMF_UIFONTS | IMF_AUTOFONT);

    SetWindowSubclass(richEdit_, &TranslationWindow::RichEditSubclassProc, 1,
                      reinterpret_cast<DWORD_PTR>(this));
}

void TranslationWindow::ApplyThemeAndFonts() {
    if (!hwnd_) return;
    ApplyDwmWindowFrame(hwnd_, palette_.dark, true);

    float scale = GetWindowDpiScale(hwnd_);
    if (richFont_) {
        DeleteObject(richFont_);
        richFont_ = nullptr;
    }
    int pxHeight = -static_cast<int>(std::lround(15.0f * scale));
    richFont_ = CreateFontW(pxHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Microsoft YaHei UI");

    if (richEdit_ && IsWindow(richEdit_)) {
        SendMessageW(richEdit_, EM_SETBKGNDCOLOR, 0, static_cast<LPARAM>(palette_.translationCardRef));

        CHARFORMAT2W cf{};
        cf.cbSize = sizeof(cf);
        cf.dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR | CFM_CHARSET;
        cf.crTextColor = palette_.inkRef;
        cf.bCharSet = DEFAULT_CHARSET;
        cf.yHeight = 225; // 11.25 pt == 15 DIP at 96 DPI (scaled automatically by RichEdit DPI)
        wcscpy_s(cf.szFaceName, L"Microsoft YaHei UI");

        suppressRichNotify_ = true;
        SendMessageW(richEdit_, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&cf));
        SendMessageW(richEdit_, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));
        suppressRichNotify_ = false;
        InvalidateRect(richEdit_, nullptr, TRUE);
    }
}

std::wstring TranslationWindow::GetSourceWideText() const {
    if (!richEdit_ || !IsWindow(richEdit_)) return {};
    GETTEXTLENGTHEX gtl{GTL_DEFAULT, 1200};
    LRESULT len = SendMessageW(richEdit_, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&gtl), 0);
    if (len <= 0) return {};

    std::wstring buf(static_cast<size_t>(len) + 2, L'\0');
    GETTEXTEX gt{};
    gt.cb = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
    gt.flags = GT_USECRLF;
    gt.codepage = 1200;
    LRESULT copied = SendMessageW(richEdit_, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&gt),
                                  reinterpret_cast<LPARAM>(buf.data()));
    if (copied < 0) copied = 0;
    buf.resize(static_cast<size_t>(copied));
    // Strip any trailing lone CR added by RichEdit internal paragraph marker
    while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
    return buf;
}

void TranslationWindow::SetSourceWideText(std::wstring_view text, bool selectAll) {
    if (!richEdit_ || !IsWindow(richEdit_)) return;
    suppressRichNotify_ = true;

    SETTEXTEX st{};
    st.flags = ST_DEFAULT;
    st.codepage = 1200;
    std::wstring copy(text);
    SendMessageW(richEdit_, EM_SETTEXTEX, reinterpret_cast<WPARAM>(&st),
                 reinterpret_cast<LPARAM>(copy.c_str()));

    CHARFORMAT2W cf{};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR;
    cf.crTextColor = palette_.inkRef;
    cf.yHeight = 225;
    wcscpy_s(cf.szFaceName, L"Microsoft YaHei UI");
    SendMessageW(richEdit_, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&cf));

    if (selectAll && !copy.empty()) {
        SendMessageW(richEdit_, EM_SETSEL, 0, -1);
    } else {
        LRESULT endPos = static_cast<LRESULT>(copy.size());
        SendMessageW(richEdit_, EM_SETSEL, endPos, endPos);
    }

    suppressRichNotify_ = false;
    MeasureRichEditDesiredHeight();
    InvalidateRect(richEdit_, nullptr, TRUE);
}

void TranslationWindow::MeasureRichEditDesiredHeight() {
    float editorWidth = kWindowWidthDip - (kOuterPadDip * 2.0f) - 24.0f;
    std::wstring text = GetSourceWideText();
    if (text.empty()) {
        richDesiredHeightDip_ = kEditorMinHeightDip;
        return;
    }
    // Include trailing newline space if text ends with newline so caret line fits cleanly.
    if (!text.empty() && (text.back() == L'\n' || text.back() == L'\r')) {
        text.push_back(L' ');
    }
    D2D1_SIZE_F sz = renderer_.MeasureText(text, std::max(100.0f, editorWidth - 4.0f),
                                           15.0f, DWRITE_FONT_WEIGHT_NORMAL, true, false);
    float desired = std::clamp(sz.height + 8.0f, kEditorMinHeightDip, kEditorMaxHeightDip);
    richDesiredHeightDip_ = desired;
}

void TranslationWindow::UpdateRichEditBounds() {
    if (!richEdit_ || !IsWindow(richEdit_) || !hwnd_) return;
    if (loadingInput_) {
        if (IsWindowVisible(richEdit_)) ShowWindow(richEdit_, SW_HIDE);
        return;
    }

    float scale = GetWindowDpiScale(hwnd_);
    int x = static_cast<int>(std::lround(editorBounds_.left * scale));
    int y = static_cast<int>(std::lround(editorBounds_.top * scale));
    int w = std::max(10, static_cast<int>(std::lround((editorBounds_.right - editorBounds_.left) * scale)));
    int h = std::max(10, static_cast<int>(std::lround((editorBounds_.bottom - editorBounds_.top) * scale)));

    SetWindowPos(richEdit_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (!IsWindowVisible(richEdit_)) {
        ShowWindow(richEdit_, SW_SHOW);
    }
}

void TranslationWindow::RecalculateLayoutAndResize(bool allowShrink) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;

    float scale = GetWindowDpiScale(hwnd_);
    const float W = kWindowWidthDip;
    const float left = kOuterPadDip;
    const float right = W - kOuterPadDip;
    const float innerW = right - left;

    // 1. Top header bar
    headerBounds_ = D2D1::RectF(0.0f, 0.0f, W, kHeaderHeightDip);
    float btnSize = 26.0f;
    float btnTop = (kHeaderHeightDip - btnSize) * 0.5f;
    float bx = right;
    closeBtnBounds_ = D2D1::RectF(bx - btnSize, btnTop, bx, btnTop + btnSize);
    bx -= (btnSize + 4.0f);
    settingsBtnBounds_ = D2D1::RectF(bx - btnSize, btnTop, bx, btnTop + btnSize);
    bx -= (btnSize + 4.0f);
    pinBtnBounds_ = D2D1::RectF(bx - btnSize, btnTop, bx, btnTop + btnSize);

    // 2. Source card
    float y = kHeaderHeightDip + 2.0f;
    float editorH = loadingInput_ ? kEditorMinHeightDip : richDesiredHeightDip_;
    float actionBarH = 34.0f;
    float srcCardH = 10.0f + editorH + 6.0f + actionBarH + 6.0f;
    sourceCardBounds_ = D2D1::RectF(left, y, right, y + srcCardH);

    editorBounds_ = D2D1::RectF(left + 12.0f, y + 10.0f, right - 12.0f, y + 10.0f + editorH);

    float abTop = editorBounds_.bottom + 6.0f;
    float iconBtn = 28.0f;
    float abY = abTop + (actionBarH - iconBtn) * 0.5f;
    float ax = left + 8.0f;
    srcSpeakBtnBounds_ = D2D1::RectF(ax, abY, ax + iconBtn, abY + iconBtn);
    ax += iconBtn + 4.0f;
    srcCopyBtnBounds_ = D2D1::RectF(ax, abY, ax + iconBtn, abY + iconBtn);
    ax += iconBtn + 4.0f;
    srcPasteBtnBounds_ = D2D1::RectF(ax, abY, ax + iconBtn, abY + iconBtn);

    float trBtnW = 58.0f;
    float trBtnH = 26.0f;
    float trBtnY = abTop + (actionBarH - trBtnH) * 0.5f;
    translateBtnBounds_ = D2D1::RectF(right - 10.0f - trBtnW, trBtnY, right - 10.0f, trBtnY + trBtnH);

    y = sourceCardBounds_.bottom;

    // 3. Optional hint / notice / disabled-services card
    hintCardBounds_ = D2D1::RectF(0, 0, 0, 0);
    openSettingsBtnBounds_ = D2D1::RectF(0, 0, 0, 0);

    uint64_t now = TickMs();
    if (!inlineNotice_.empty() && now >= noticeUntilTick_) {
        inlineNotice_.clear();
    }

    if (missingSuppliersHint_) {
        y += 8.0f;
        hintCardBounds_ = D2D1::RectF(left, y, right, y + 42.0f);
        openSettingsBtnBounds_ = D2D1::RectF(right - 84.0f, y + 8.0f, right - 10.0f, y + 34.0f);
        y = hintCardBounds_.bottom;
    } else if (emptyClipboardHint_) {
        y += 8.0f;
        hintCardBounds_ = D2D1::RectF(left, y, right, y + 38.0f);
        y = hintCardBounds_.bottom;
    } else if (!inlineNotice_.empty()) {
        y += 8.0f;
        D2D1_SIZE_F nsz = renderer_.MeasureText(inlineNotice_, innerW - 24.0f, 12.5f,
                                                DWRITE_FONT_WEIGHT_NORMAL, true);
        float nh = std::max(34.0f, nsz.height + 16.0f);
        hintCardBounds_ = D2D1::RectF(left, y, right, y + nh);
        y = hintCardBounds_.bottom;
    }

    // 4. Dynamic supplier result cards
    resultsContentHeight_ = 0.0f;
    if (!cards_.empty()) {
        y += 8.0f;
        float cy = 0.0f;
        float textMaxW = innerW - 24.0f;

        for (size_t i = 0; i < cards_.size(); ++i) {
            auto& card = cards_[i];
            if (i > 0) cy += 8.0f;

            float cardTop = cy;
            float headerH = 34.0f;
            card.headerBounds = D2D1::RectF(left, cardTop, right, cardTop + headerH);
            card.textBounds = D2D1::RectF(0, 0, 0, 0);
            card.speakBtnBounds = D2D1::RectF(0, 0, 0, 0);
            card.copyBtnBounds = D2D1::RectF(0, 0, 0, 0);

            float bodyH = 0.0f;
            if (card.expanded) {
                if (card.loading) {
                    card.textLayout.Reset();
                    card.textBounds = D2D1::RectF(left + 12.0f, cardTop + headerH + 2.0f,
                                                  right - 12.0f, cardTop + headerH + 28.0f);
                    bodyH = 34.0f;
                } else if (!card.errorText.empty()) {
                    card.textLayout = renderer_.CreateLayout(card.errorText, textMaxW, 4000.0f,
                                                             13.0f, DWRITE_FONT_WEIGHT_NORMAL, true);
                    DWRITE_TEXT_METRICS m{};
                    if (card.textLayout) card.textLayout->GetMetrics(&m);
                    card.textHeightDip = std::max(20.0f, m.height);
                    card.textBounds = D2D1::RectF(left + 12.0f, cardTop + headerH + 2.0f,
                                                  right - 12.0f, cardTop + headerH + 2.0f + card.textHeightDip);
                    bodyH = card.textHeightDip + 12.0f;
                } else if (!card.translatedText.empty()) {
                    card.textLayout = renderer_.CreateLayout(card.translatedText, textMaxW, 10000.0f,
                                                             14.5f, DWRITE_FONT_WEIGHT_NORMAL, true);
                    DWRITE_TEXT_METRICS m{};
                    if (card.textLayout) card.textLayout->GetMetrics(&m);
                    card.textHeightDip = std::max(22.0f, m.height);
                    card.textBounds = D2D1::RectF(left + 12.0f, cardTop + headerH + 2.0f,
                                                  right - 12.0f, cardTop + headerH + 2.0f + card.textHeightDip);

                    float btnRowTop = card.textBounds.bottom + 6.0f;
                    float cBtn = 26.0f;
                    card.speakBtnBounds = D2D1::RectF(left + 8.0f, btnRowTop,
                                                      left + 8.0f + cBtn, btnRowTop + cBtn);
                    card.copyBtnBounds = D2D1::RectF(left + 8.0f + cBtn + 4.0f, btnRowTop,
                                                     left + 8.0f + cBtn * 2.0f + 4.0f, btnRowTop + cBtn);
                    bodyH = 2.0f + card.textHeightDip + 6.0f + cBtn + 6.0f;
                }
            }

            card.cardBounds = D2D1::RectF(left, cardTop, right, cardTop + headerH + bodyH);
            cy = card.cardBounds.bottom;
        }
        resultsContentHeight_ = cy;
    }

    RECT curWndRc{};
    GetWindowRect(hwnd_, &curWndRc);
    POINT monAnchor{curWndRc.left + 20, curWndRc.top + 20};
    RECT work = GetMonitorWorkArea(monAnchor);
    float workHeightDip = static_cast<float>(work.bottom - work.top) / scale;
    float maxTotalHeightDip = std::min(kMaxWinHeightDip, std::max(260.0f, workHeightDip - 40.0f));

    float desiredResultsViewportH = resultsContentHeight_;
    float baseHeightWithoutResults = y + kOuterPadDip;
    if (resultsContentHeight_ > 0.0f) {
        float availForResults = std::max(96.0f, maxTotalHeightDip - baseHeightWithoutResults);
        desiredResultsViewportH = std::min(resultsContentHeight_, availForResults);
        resultsViewport_ = D2D1::RectF(0.0f, y, W, y + desiredResultsViewportH);
    } else {
        resultsViewport_ = D2D1::RectF(0.0f, y, W, y);
    }

    float maxScroll = std::max(0.0f, resultsContentHeight_ - desiredResultsViewportH);
    resultsScrollY_ = std::clamp(resultsScrollY_, 0.0f, maxScroll);

    float totalHeightDip = baseHeightWithoutResults + desiredResultsViewportH;

    int targetPxW = static_cast<int>(std::lround(W * scale));
    int targetPxH = static_cast<int>(std::lround(totalHeightDip * scale));
    int curPxW = curWndRc.right - curWndRc.left;
    int curPxH = curWndRc.bottom - curWndRc.top;
    if (!allowShrink && targetPxH < curPxH) {
        targetPxH = curPxH;
    }

    UpdateRichEditBounds();

    if (curPxW != targetPxW || curPxH != targetPxH) {
        int newX = curWndRc.left;
        int newY = curWndRc.top;
        if (newY + targetPxH > work.bottom - 8) {
            newY = std::max(work.top + 8, work.bottom - 8 - targetPxH);
        }
        SetWindowPos(hwnd_, nullptr, newX, newY, targetPxW, targetPxH,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }

    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateAnimationTimer();
}

void TranslationWindow::PositionForShow(std::optional<POINT> anchorPt) {
    if (!hwnd_) return;
    if (hasPlacedOnce_ && (IsVisible() || pinned_)) {
        KeepOnScreen();
        return;
    }

    POINT pt{};
    if (anchorPt.has_value()) {
        pt = *anchorPt;
    } else {
        GetCursorPos(&pt);
    }

    RECT work = GetMonitorWorkArea(pt);
    RECT wndRc{};
    GetWindowRect(hwnd_, &wndRc);
    int w = wndRc.right - wndRc.left;
    int h = wndRc.bottom - wndRc.top;

    int workW = work.right - work.left;
    int workH = work.bottom - work.top;
    int x = work.left + (workW - w) / 2;
    int y = work.top + (workH - h) / 2 - static_cast<int>(workH * 0.12f);

    x = std::clamp(x, static_cast<int>(work.left + 8), std::max(static_cast<int>(work.left + 8), static_cast<int>(work.right - w - 8)));
    y = std::clamp(y, static_cast<int>(work.top + 8), std::max(static_cast<int>(work.top + 8), static_cast<int>(work.bottom - h - 8)));

    SetWindowPos(hwnd_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    hasPlacedOnce_ = true;
}

void TranslationWindow::KeepOnScreen() {
    if (!hwnd_) return;
    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    POINT center{(rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2};
    RECT work = GetMonitorWorkArea(center);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    int x = std::clamp(static_cast<int>(rc.left), static_cast<int>(work.left + 8),
                       std::max(static_cast<int>(work.left + 8), static_cast<int>(work.right - w - 8)));
    int y = std::clamp(static_cast<int>(rc.top), static_cast<int>(work.top + 8),
                       std::max(static_cast<int>(work.top + 8), static_cast<int>(work.bottom - h - 8)));
    if (x != rc.left || y != rc.top) {
        SetWindowPos(hwnd_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void TranslationWindow::PresentText(std::string_view initialText, bool autoTranslate,
                                    bool checkClipboardFallback, std::optional<POINT> anchorPt) {
    if (!EnsureWindow()) return;

    ThemePalette latestPalette = ThemePalette::Detect();
    if (latestPalette.dark != palette_.dark) {
        palette_ = latestPalette;
        ApplyThemeAndFonts();
    }

    CancelActiveRequests();
    StopSpeech();
    loadingInput_ = false;
    emptyClipboardHint_ = false;
    missingSuppliersHint_ = false;
    inlineNotice_.clear();
    cards_.clear();
    resultsScrollY_ = 0.0f;

    std::wstring wideText = TrimWide(ToWide(initialText));
    bool shouldTranslate = autoTranslate && !wideText.empty();

    if (wideText.empty() && checkClipboardFallback) {
        std::wstring clip;
        if (ReadClipboardText(hwnd_, clip)) {
            std::wstring trimmedClip = TrimWide(clip);
            if (!trimmedClip.empty()) {
                wideText = std::move(trimmedClip);
                shouldTranslate = true;
            }
        }
        if (wideText.empty()) {
            emptyClipboardHint_ = true;
        }
    }

    SetSourceWideText(wideText, false);
    RecalculateLayoutAndResize();
    PositionForShow(anchorPt);

    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    if (richEdit_ && IsWindow(richEdit_)) {
        SetFocus(richEdit_);
    }

    if (shouldTranslate) {
        SubmitTranslation();
    }
}

int TranslationWindow::BeginLoadingInput(std::optional<POINT> anchorPt) {
    if (!EnsureWindow()) return 0;

    ThemePalette latestPalette = ThemePalette::Detect();
    if (latestPalette.dark != palette_.dark) {
        palette_ = latestPalette;
        ApplyThemeAndFonts();
    }

    CancelActiveRequests();
    StopSpeech();
    loadingInput_ = true;
    int seq = ++inputSequence_;

    emptyClipboardHint_ = false;
    missingSuppliersHint_ = false;
    inlineNotice_.clear();
    cards_.clear();
    resultsScrollY_ = 0.0f;
    SetSourceWideText(L"", false);

    RecalculateLayoutAndResize();
    PositionForShow(anchorPt);

    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    UpdateAnimationTimer();
    return seq;
}

void TranslationWindow::CompleteLoadingInput(int sequence, std::string_view recognizedText,
                                             bool autoTranslate, std::string_view errorText) {
    if (sequence != inputSequence_ || !hwnd_ || !IsWindow(hwnd_)) return;

    loadingInput_ = false;
    if (!errorText.empty()) {
        SetSourceWideText(L"", false);
        ShowNotice(ToWide(errorText), 4500);
        RecalculateLayoutAndResize();
        if (richEdit_ && IsWindow(richEdit_)) SetFocus(richEdit_);
        return;
    }

    std::wstring wide = TrimWide(ToWide(recognizedText));
    SetSourceWideText(wide, false);
    RecalculateLayoutAndResize();
    if (richEdit_ && IsWindow(richEdit_)) {
        SetFocus(richEdit_);
    }
    if (autoTranslate && !wide.empty()) {
        SubmitTranslation();
    }
}

void TranslationWindow::Dismiss() {
    CancelActiveRequests();
    StopSpeech();
    loadingInput_ = false;
    emptyClipboardHint_ = false;
    missingSuppliersHint_ = false;
    inlineNotice_.clear();
    cards_.clear();
    resultsScrollY_ = 0.0f;
    tooltip_.Hide();

    if (!hwnd_ || !IsWindow(hwnd_)) return;

    bool lightweight = false;
    if (getPreferences_) {
        lightweight = getPreferences_().lightweightMode;
    }

    if (lightweight) {
        Destroy();
    } else {
        SetSourceWideText(L"", false);
        if (timerRunning_) {
            KillTimer(hwnd_, kTimerAnimId);
            timerRunning_ = false;
        }
        ShowWindow(hwnd_, SW_HIDE);
        hasPlacedOnce_ = false;
    }
}

void TranslationWindow::Destroy() noexcept {
    CancelActiveRequests();
    StopSpeech();
    voice_.Reset();

    if (hwnd_ && IsWindow(hwnd_)) {
        if (timerRunning_) {
            KillTimer(hwnd_, kTimerAnimId);
            timerRunning_ = false;
        }
        renderer_.Detach();
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    richEdit_ = nullptr;
    if (richFont_) {
        DeleteObject(richFont_);
        richFont_ = nullptr;
    }
    hasPlacedOnce_ = false;
}

void TranslationWindow::RefreshPreferences() {
    if (!IsVisible()) return;
    RecalculateLayoutAndResize();
}

void TranslationWindow::SetPinned(bool pinned) {
    pinned_ = pinned;
    if (hwnd_ && IsWindow(hwnd_)) {
        SetWindowPos(hwnd_, pinned_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TranslationWindow::ShowNotice(std::wstring message, uint64_t durationMs) {
    inlineNotice_ = std::move(message);
    noticeUntilTick_ = TickMs() + durationMs;
    emptyClipboardHint_ = false;
    missingSuppliersHint_ = false;
    RecalculateLayoutAndResize();
}

void TranslationWindow::CancelActiveRequests() {
    ++requestGeneration_;
    if (activeCancel_) {
        activeCancel_->Cancel();
        activeCancel_.reset();
    }
    if (session_ && !activeRequestIds_.empty()) {
        for (const auto& reqId : activeRequestIds_) {
            WindowMessage cancelMsg;
            cancelMsg.action = WindowAction::Cancel;
            cancelMsg.id = reqId;
            session_->TrySend(cancelMsg);
        }
    }
    activeRequestIds_.clear();
}

void TranslationWindow::SubmitTranslation() {
    if (loadingInput_) return;

    std::wstring wideSource = TrimWide(GetSourceWideText());
    if (wideSource.empty()) return;

    CancelActiveRequests();
    emptyClipboardHint_ = false;
    inlineNotice_.clear();

    Preferences prefs = getPreferences_ ? getPreferences_() : Preferences::CreateDefault();
    auto suppliers = prefs.EnabledTranslationSuppliers();
    if (suppliers.empty()) {
        cards_.clear();
        missingSuppliersHint_ = true;
        RecalculateLayoutAndResize();
        return;
    }
    missingSuppliersHint_ = false;

    std::string utf8Source = ToUtf8(wideSource);
    const TranslationLanguage* srcLang = prefs.source.empty()
                                             ? nullptr
                                             : TranslationLanguage::Find(prefs.source);
    const TranslationLanguage* dstLang = prefs.target.empty()
                                             ? nullptr
                                             : TranslationLanguage::Find(prefs.target);
    if (!dstLang) {
        dstLang = &TranslationLanguage::TargetFor(utf8Source, srcLang);
    }

    std::string srcCode = srcLang ? srcLang->code : "";
    std::string dstCode = dstLang->code;

    // Preserve previous expand/collapse state across consecutive translations
    std::unordered_map<std::string, bool> prevExpanded;
    for (const auto& oldCard : cards_) {
        prevExpanded[oldCard.supplier.id] = oldCard.expanded;
    }

    cards_.clear();
    cards_.reserve(suppliers.size());
    for (const auto& sup : suppliers) {
        ResultCard card;
        card.supplier = sup;
        auto it = prevExpanded.find(sup.id);
        card.expanded = (it != prevExpanded.end()) ? it->second : true;
        card.loading = true;
        card.targetLangCode = dstCode;
        cards_.push_back(std::move(card));
    }

    resultsScrollY_ = 0.0f;
    RecalculateLayoutAndResize();

    uint64_t gen = requestGeneration_;
    auto cancelSrc = std::make_shared<CancellationSource>();
    activeCancel_ = cancelSrc;
    CancellationToken token = cancelSrc->Token();
    HWND targetHwnd = hwnd_;
    auto session = session_;

    for (const auto& sup : suppliers) {
        std::string reqId = "tr-" + std::to_string(gen) + "-" + sup.id;
        activeRequestIds_.push_back(reqId);

        std::string supplierId = sup.id;
        std::thread([session, targetHwnd, gen, reqId, supplierId, utf8Source, srcCode, dstCode, token]() {
            auto* payload = new AsyncResultPayload();
            payload->generation = gen;
            payload->supplierId = supplierId;
            payload->targetLangCode = dstCode;

            if (!session) {
                payload->errorText = L"翻译服务连接不可用。";
            } else {
                try {
                    WindowMessage msg;
                    msg.action = WindowAction::Translate;
                    msg.id = reqId;
                    msg.supplierId = supplierId;
                    msg.text = utf8Source;
                    msg.source = srcCode;
                    msg.target = dstCode;

                    WindowMessage reply = session->Request(std::move(msg), token);
                    if (token.IsCancelled()) {
                        delete payload;
                        return;
                    }
                    if (reply.error.has_value() && !reply.error->empty()) {
                        payload->errorText = ToWide(*reply.error);
                    } else if (reply.text.has_value()) {
                        payload->translatedText = TrimWide(ToWide(*reply.text));
                        if (payload->translatedText.empty()) {
                            payload->errorText = L"服务返回了空译文。";
                        }
                    } else {
                        payload->errorText = L"未收到有效译文。";
                    }
                } catch (const OperationCancelledError&) {
                    delete payload;
                    return;
                } catch (const std::exception& ex) {
                    payload->errorText = ToWide(ex.what());
                }
            }

            if (!IsWindow(targetHwnd) ||
                !PostMessageW(targetHwnd, WM_APP_TRANSLATE_RESULT, 0, reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        }).detach();
    }
}

void TranslationWindow::PasteAndTranslate() {
    if (loadingInput_) return;
    std::wstring clip;
    if (!ReadClipboardText(hwnd_, clip) || TrimWide(clip).empty()) {
        cards_.clear();
        missingSuppliersHint_ = false;
        inlineNotice_.clear();
        emptyClipboardHint_ = true;
        RecalculateLayoutAndResize();
        return;
    }

    emptyClipboardHint_ = false;
    SetSourceWideText(TrimWide(clip), false);
    RecalculateLayoutAndResize();
    SubmitTranslation();
}

bool TranslationWindow::EnsureVoiceForLanguage(bool chinese) {
    if (!voice_) {
        HRESULT hr = CoCreateInstance(__uuidof(SpVoice), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&voice_));
        if (FAILED(hr) || !voice_) return false;
        if (hwnd_ && IsWindow(hwnd_)) {
            voice_->SetNotifyWindowMessage(hwnd_, WM_APP_SPEECH_EVENT, 0, 0);
            ULONGLONG interest = SPFEI(SPEI_END_INPUT_STREAM);
            voice_->SetInterest(interest, interest);
        }
    }

    const wchar_t* categories[] = {
        L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices",
        SPCAT_VOICES
    };
    const wchar_t* chineseAttrs[] = {L"Language=804", L"Language=404", L"Language=C04"};
    const wchar_t* englishAttrs[] = {L"Language=409", L"Language=809", L"Language=C09", L"Language=1009"};

    auto attrs = chinese ? std::span<const wchar_t* const>(chineseAttrs)
                         : std::span<const wchar_t* const>(englishAttrs);

    for (const wchar_t* catPath : categories) {
        ComPtr<ISpObjectTokenCategory> cat;
        if (FAILED(CoCreateInstance(__uuidof(SpObjectTokenCategory), nullptr, CLSCTX_ALL,
                                    IID_PPV_ARGS(&cat))) || !cat) {
            continue;
        }
        if (FAILED(cat->SetId(catPath, FALSE))) continue;

        for (const wchar_t* reqAttr : attrs) {
            ComPtr<IEnumSpObjectTokens> tokens;
            if (SUCCEEDED(cat->EnumTokens(reqAttr, nullptr, &tokens)) && tokens) {
                ComPtr<ISpObjectToken> tok;
                ULONG fetched = 0;
                if (SUCCEEDED(tokens->Next(1, &tok, &fetched)) && fetched == 1 && tok) {
                    voice_->SetVoice(tok.Get());
                    return true;
                }
            }
        }
    }
    return true;
}

void TranslationWindow::SpeakText(std::string_view slotId, std::wstring_view text, std::string_view langHint) {
    std::wstring trimmed = TrimWide(text);
    if (trimmed.empty()) return;

    // Clicking the currently speaking button stops playback immediately.
    if (!activeSpeechSlot_.empty() && activeSpeechSlot_ == slotId) {
        StopSpeech();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    StopSpeech();

    // Determine whether target text is Chinese, English, or unsupported for offline SAPI5 TTS.
    std::string utf8 = ToUtf8(trimmed);
    const TranslationLanguage* detected = TranslationLanguage::Detect(utf8);
    if (!detected && !langHint.empty()) {
        detected = TranslationLanguage::Find(langHint);
    }

    bool isChinese = false;
    bool supported = true;
    if (detected) {
        if (detected->IsChinese()) {
            isChinese = true;
        } else if (std::strcmp(detected->code, "en") == 0) {
            isChinese = false;
        } else {
            supported = false;
        }
    } else {
        if (ContainsUnsupportedScriptOnly(trimmed)) {
            supported = false;
        } else {
            isChinese = ContainsChineseChars(trimmed);
        }
    }

    if (!supported) {
        ShowNotice(L"离线朗读支持中文和英语。", 3200);
        return;
    }

    if (!EnsureVoiceForLanguage(isChinese) || !voice_) {
        ShowNotice(L"当前系统未安装可用的离线语音包。", 3500);
        return;
    }

    HRESULT hr = voice_->Speak(trimmed.c_str(),
                               SPF_ASYNC | SPF_IS_NOT_XML | SPF_PURGEBEFORESPEAK,
                               nullptr);
    if (SUCCEEDED(hr)) {
        activeSpeechSlot_ = std::string(slotId);
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
    }
}

void TranslationWindow::StopSpeech() noexcept {
    if (voice_ && !activeSpeechSlot_.empty()) {
        voice_->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
    }
    activeSpeechSlot_.clear();
}

void TranslationWindow::OnSpeechEvent() noexcept {
    if (!voice_) {
        activeSpeechSlot_.clear();
        return;
    }
    SPEVENT ev{};
    ULONG fetched = 0;
    while (SUCCEEDED(voice_->GetEvents(1, &ev, &fetched)) && fetched == 1) {
        if (ev.eEventId == SPEI_END_INPUT_STREAM) {
            SPVOICESTATUS status{};
            if (SUCCEEDED(voice_->GetStatus(&status, nullptr)) &&
                status.dwRunningState == SPRS_DONE) {
                activeSpeechSlot_.clear();
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }
    }
}

void TranslationWindow::UpdateAnimationTimer() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;

    uint64_t now = TickMs();
    bool anyCardLoading = false;
    bool anyCopyBadge = (now < sourceCopiedUntilTick_);
    for (const auto& c : cards_) {
        if (c.loading) anyCardLoading = true;
        if (now < c.copiedUntilTick) anyCopyBadge = true;
    }
    bool needScrollbarFade = (now < scrollbarVisibleUntilTick_);
    bool needNoticeTimer = (!inlineNotice_.empty() && now < noticeUntilTick_);
    bool needSpeechCheck = !activeSpeechSlot_.empty();

    bool needTimer = IsVisible() &&
                     (loadingInput_ || anyCardLoading || anyCopyBadge ||
                      needScrollbarFade || needNoticeTimer || needSpeechCheck);

    if (needTimer && !timerRunning_) {
        SetTimer(hwnd_, kTimerAnimId, 16, nullptr);
        timerRunning_ = true;
    } else if (!needTimer && timerRunning_) {
        KillTimer(hwnd_, kTimerAnimId);
        timerRunning_ = false;
    }
}

void TranslationWindow::Render() {
    if (!hwnd_ || !renderer_.BeginDraw()) return;

    uint64_t now = TickMs();
    float sweepPhase = static_cast<float>((now % 1350ULL)) / 1350.0f;

    renderer_.Clear(palette_.translationSurface);

    // 1. Header bar
    D2D1_RECT_F appIconRc = D2D1::RectF(kOuterPadDip + 2.0f, 10.0f, kOuterPadDip + 18.0f, 26.0f);
    renderer_.DrawAppIcon(appIconRc);
    renderer_.DrawTextStr(L"Luqri",
                          D2D1::RectF(appIconRc.right + 6.0f, 0.0f, pinBtnBounds_.left - 8.0f, kHeaderHeightDip),
                          12.5f, palette_.muted, DWRITE_FONT_WEIGHT_MEDIUM);

    auto drawHeaderIconBtn = [&](const D2D1_RECT_F& rc, int svgId, HitZone zone, bool active, bool dangerHover) {
        bool hov = (hoveredZone_ == zone);
        if (active) {
            renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.translationAccent, palette_.dark ? 0.24f : 0.14f));
        } else if (hov) {
            renderer_.FillRounded(rc, kBtnRadiusDip,
                                  dangerHover ? ColorFromHex(0xE81123, 0.88f) : palette_.hover);
        }
        D2D1_COLOR_F iconColor = active ? palette_.translationAccent
                                        : ((hov && dangerHover) ? ColorFromHex(0xFFFFFF) : palette_.muted);
        if (hov && !active && !dangerHover) iconColor = palette_.ink;

        float pad = 5.5f;
        renderer_.DrawSvg(svgId,
                          D2D1::RectF(rc.left + pad, rc.top + pad, rc.right - pad, rc.bottom - pad),
                          iconColor, 1.75f);
    };

    drawHeaderIconBtn(pinBtnBounds_, IDR_SVG_PIN, HitZone::PinBtn, pinned_, false);
    drawHeaderIconBtn(settingsBtnBounds_, IDR_SVG_SETTINGS, HitZone::SettingsBtn, false, false);
    drawHeaderIconBtn(closeBtnBounds_, IDR_SVG_X, HitZone::CloseBtn, false, true);

    // 2. Source card
    renderer_.FillRounded(sourceCardBounds_, kCardRadiusDip, palette_.translationCard);
    renderer_.StrokeRounded(sourceCardBounds_, kCardRadiusDip,
                            richEditFocused_ ? palette_.translationFocus : palette_.translationOutline,
                            1.0f);

    if (loadingInput_) {
        renderer_.DrawSweepText(L"正在识别文字…",
                                D2D1::RectF(editorBounds_.left, editorBounds_.top + 2.0f,
                                            editorBounds_.right, editorBounds_.bottom),
                                15.0f,
                                palette_.muted,
                                palette_.ink,
                                sweepPhase);
    }

    std::wstring srcText = loadingInput_ ? std::wstring{} : TrimWide(GetSourceWideText());
    bool hasSource = !srcText.empty();

    auto drawSmallActionBtn = [&](const D2D1_RECT_F& rc, int svgId, bool hovered, bool enabled,
                                  const D2D1_COLOR_F& overrideColor, bool useOverride) {
        if (hovered && enabled) {
            renderer_.FillRounded(rc, kBtnRadiusDip, palette_.hover);
        }
        D2D1_COLOR_F col = useOverride ? overrideColor
                                       : (!enabled ? WithAlpha(palette_.muted, 0.42f)
                                                   : (hovered ? palette_.ink : palette_.muted));
        float pad = 6.2f;
        renderer_.DrawSvg(svgId,
                          D2D1::RectF(rc.left + pad, rc.top + pad, rc.right - pad, rc.bottom - pad),
                          col, 1.7f);
    };

    bool speakingSource = (activeSpeechSlot_ == "source");
    bool srcCopied = (now < sourceCopiedUntilTick_);

    drawSmallActionBtn(srcSpeakBtnBounds_,
                       speakingSource ? IDR_SVG_SQUARE : IDR_SVG_VOLUME_2,
                       hoveredZone_ == HitZone::SrcSpeakBtn,
                       hasSource && !loadingInput_,
                       palette_.translationAccent, speakingSource);

    drawSmallActionBtn(srcCopyBtnBounds_,
                       srcCopied ? IDR_SVG_CHECK : IDR_SVG_COPY,
                       hoveredZone_ == HitZone::SrcCopyBtn,
                       hasSource && !loadingInput_,
                       palette_.translationAccent, srcCopied);

    drawSmallActionBtn(srcPasteBtnBounds_,
                       IDR_SVG_CLIPBOARD_PASTE,
                       hoveredZone_ == HitZone::SrcPasteBtn,
                       !loadingInput_,
                       palette_.ink, false);

    // Primary "翻译" button
    bool canTranslate = hasSource && !loadingInput_;
    bool trHovered = (hoveredZone_ == HitZone::TranslateBtn) && canTranslate;
    D2D1_COLOR_F trFill = canTranslate
                              ? (trHovered ? WithAlpha(palette_.translationAccent, 0.88f) : palette_.translationAccent)
                              : palette_.buttonFill;
    D2D1_COLOR_F trText = canTranslate ? ColorFromHex(0xFFFFFF) : WithAlpha(palette_.muted, 0.55f);
    renderer_.FillRounded(translateBtnBounds_, 6.0f, trFill);
    renderer_.DrawTextStr(L"翻译", translateBtnBounds_, 12.5f, trText,
                          DWRITE_FONT_WEIGHT_SEMI_BOLD,
                          DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    // 3. Hint / Notice / Disabled-suppliers card
    if (hintCardBounds_.bottom > hintCardBounds_.top) {
        renderer_.FillRounded(hintCardBounds_, kCardRadiusDip, palette_.translationCard);
        renderer_.StrokeRounded(hintCardBounds_, kCardRadiusDip, palette_.translationOutline, 1.0f);

        if (missingSuppliersHint_) {
            renderer_.DrawTextStr(L"请先开启翻译服务",
                                  D2D1::RectF(hintCardBounds_.left + 12.0f, hintCardBounds_.top,
                                              openSettingsBtnBounds_.left - 8.0f, hintCardBounds_.bottom),
                                  13.0f, palette_.ink, DWRITE_FONT_WEIGHT_NORMAL);

            bool ctaHov = (hoveredZone_ == HitZone::OpenSettingsCta);
            renderer_.FillRounded(openSettingsBtnBounds_, 6.0f,
                                  ctaHov ? palette_.hover : palette_.buttonFill);
            renderer_.StrokeRounded(openSettingsBtnBounds_, 6.0f, palette_.line, 1.0f);
            renderer_.DrawTextStr(L"打开设置", openSettingsBtnBounds_, 12.0f, palette_.ink,
                                  DWRITE_FONT_WEIGHT_MEDIUM,
                                  DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        } else if (emptyClipboardHint_) {
            D2D1_RECT_F bulbRc = D2D1::RectF(hintCardBounds_.left + 12.0f, hintCardBounds_.top + 11.0f,
                                             hintCardBounds_.left + 28.0f, hintCardBounds_.top + 27.0f);
            renderer_.DrawSvg(IDR_SVG_LIGHTBULB, bulbRc, palette_.translationAccent, 1.75f);
            renderer_.DrawTextStr(L"剪贴板中没有可翻译的文字",
                                  D2D1::RectF(bulbRc.right + 8.0f, hintCardBounds_.top,
                                              hintCardBounds_.right - 12.0f, hintCardBounds_.bottom),
                                  13.0f, palette_.muted);
        } else if (!inlineNotice_.empty()) {
            renderer_.DrawTextStr(inlineNotice_,
                                  D2D1::RectF(hintCardBounds_.left + 12.0f, hintCardBounds_.top + 4.0f,
                                              hintCardBounds_.right - 12.0f, hintCardBounds_.bottom - 4.0f),
                                  12.5f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                  false, true);
        }
    }

    // 4. Scrollable dynamic supplier result cards
    if (!cards_.empty() && resultsViewport_.bottom > resultsViewport_.top) {
        renderer_.PushAxisAlignedClip(resultsViewport_);

        float offsetY = resultsViewport_.top - resultsScrollY_;
        for (size_t i = 0; i < cards_.size(); ++i) {
            const auto& card = cards_[i];
            auto shiftRect = [offsetY](D2D1_RECT_F r) {
                r.top += offsetY;
                r.bottom += offsetY;
                return r;
            };

            D2D1_RECT_F cRc = shiftRect(card.cardBounds);
            if (cRc.bottom < resultsViewport_.top || cRc.top > resultsViewport_.bottom) {
                continue;
            }

            renderer_.FillRounded(cRc, kCardRadiusDip, palette_.translationCard);
            renderer_.StrokeRounded(cRc, kCardRadiusDip, palette_.translationOutline, 1.0f);

            D2D1_RECT_F hRc = shiftRect(card.headerBounds);
            bool headerHov = (hoveredZone_ == HitZone::CardHeader && hoveredCardIndex_ == static_cast<int>(i));
            if (headerHov) {
                renderer_.FillRounded(D2D1::RectF(hRc.left + 2.0f, hRc.top + 2.0f,
                                                  hRc.right - 2.0f, hRc.bottom - 2.0f),
                                      8.0f, WithAlpha(palette_.hover, 0.7f));
            }

            D2D1_RECT_F supIconRc = D2D1::RectF(hRc.left + 12.0f, hRc.top + 9.5f,
                                                hRc.left + 27.0f, hRc.top + 24.5f);
            renderer_.DrawSvg(card.supplier.IconResourceId(), supIconRc, palette_.muted, 1.7f);

            std::wstring supTitle = ToWide(card.supplier.DisplayName());
            renderer_.DrawTextStr(supTitle,
                                  D2D1::RectF(supIconRc.right + 7.0f, hRc.top,
                                              hRc.right - 36.0f, hRc.bottom),
                                  12.8f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                  true, false);

            if (!card.expanded && card.loading) {
                renderer_.DrawSweepText(L"正在翻译…",
                                        D2D1::RectF(hRc.right - 104.0f, hRc.top + 8.0f,
                                                    hRc.right - 30.0f, hRc.bottom - 6.0f),
                                        12.0f, palette_.muted, palette_.ink, sweepPhase);
            }

            D2D1_RECT_F chevRc = D2D1::RectF(hRc.right - 26.0f, hRc.top + 9.5f,
                                             hRc.right - 11.0f, hRc.top + 24.5f);
            renderer_.DrawSvg(card.expanded ? IDR_SVG_CHEVRON_DOWN : IDR_SVG_CHEVRON_RIGHT,
                              chevRc, palette_.muted, 1.75f);

            if (card.expanded) {
                D2D1_RECT_F tRc = shiftRect(card.textBounds);
                if (card.loading) {
                    renderer_.DrawSweepText(L"正在翻译…", tRc, 14.0f,
                                            palette_.muted, palette_.ink, sweepPhase);
                } else if (!card.errorText.empty()) {
                    if (card.textLayout) {
                        renderer_.DrawTextLayout(card.textLayout.Get(), tRc.left, tRc.top, palette_.danger);
                    }
                } else if (!card.translatedText.empty() && card.textLayout) {
                    // Draw selection highlight if user drag-selected result characters
                    if (card.selAnchor != card.selCaret) {
                        UINT32 selStart = static_cast<UINT32>(std::min(card.selAnchor, card.selCaret));
                        UINT32 selLen = static_cast<UINT32>(std::max(card.selAnchor, card.selCaret) - selStart);
                        UINT32 actualCount = 0;
                        card.textLayout->HitTestTextRange(selStart, selLen, tRc.left, tRc.top,
                                                          nullptr, 0, &actualCount);
                        if (actualCount > 0) {
                            std::vector<DWRITE_HIT_TEST_METRICS> hits(actualCount);
                            if (SUCCEEDED(card.textLayout->HitTestTextRange(
                                    selStart, selLen, tRc.left, tRc.top,
                                    hits.data(), actualCount, &actualCount))) {
                                D2D1_COLOR_F selFill = WithAlpha(palette_.translationAccent,
                                                                 palette_.dark ? 0.36f : 0.22f);
                                for (UINT32 hi = 0; hi < actualCount; ++hi) {
                                    const auto& hm = hits[hi];
                                    renderer_.FillRect(D2D1::RectF(hm.left, hm.top,
                                                                   hm.left + hm.width, hm.top + hm.height),
                                                       selFill);
                                }
                            }
                        }
                    }

                    renderer_.DrawTextLayout(card.textLayout.Get(), tRc.left, tRc.top, palette_.ink);

                    D2D1_RECT_F spRc = shiftRect(card.speakBtnBounds);
                    D2D1_RECT_F cpRc = shiftRect(card.copyBtnBounds);
                    std::string slotId = "card:" + card.supplier.id;
                    bool speakingCard = (activeSpeechSlot_ == slotId);
                    bool cardCopied = (now < card.copiedUntilTick);

                    drawSmallActionBtn(spRc,
                                       speakingCard ? IDR_SVG_SQUARE : IDR_SVG_VOLUME_2,
                                       hoveredZone_ == HitZone::CardSpeakBtn && hoveredCardIndex_ == static_cast<int>(i),
                                       true, palette_.translationAccent, speakingCard);

                    drawSmallActionBtn(cpRc,
                                       cardCopied ? IDR_SVG_CHECK : IDR_SVG_COPY,
                                       hoveredZone_ == HitZone::CardCopyBtn && hoveredCardIndex_ == static_cast<int>(i),
                                       true, palette_.translationAccent, cardCopied);
                }
            }
        }

        if (resultsContentHeight_ > (resultsViewport_.bottom - resultsViewport_.top) + 1.0f &&
            now < scrollbarVisibleUntilTick_) {
            float rem = static_cast<float>(scrollbarVisibleUntilTick_ - now);
            float alpha = std::clamp(rem / 260.0f, 0.0f, 1.0f);
            renderer_.DrawOverlayScrollbar(resultsViewport_, resultsContentHeight_,
                                           resultsScrollY_, alpha, palette_);
        }

        renderer_.PopAxisAlignedClip();
    }

    if (!renderer_.EndDraw()) {
        renderer_.Attach(hwnd_, false);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

size_t TranslationWindow::HitTestCardText(const ResultCard& card, float dipX, float dipY) const {
    if (!card.textLayout) return 0;
    float offsetY = resultsViewport_.top - resultsScrollY_;
    float localX = dipX - card.textBounds.left;
    float localY = dipY - (card.textBounds.top + offsetY);
    BOOL trailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS hm{};
    if (FAILED(card.textLayout->HitTestPoint(localX, localY, &trailing, &inside, &hm))) {
        return 0;
    }
    size_t idx = hm.textPosition + (trailing ? hm.length : 0);
    return std::min(idx, card.translatedText.size());
}

bool TranslationWindow::CopySelectedResultText() const {
    for (const auto& card : cards_) {
        if (card.selAnchor != card.selCaret && !card.translatedText.empty()) {
            size_t s = std::min(card.selAnchor, card.selCaret);
            size_t e = std::max(card.selAnchor, card.selCaret);
            if (s < card.translatedText.size()) {
                e = std::min(e, card.translatedText.size());
                WriteClipboardText(hwnd_, std::wstring_view(card.translatedText).substr(s, e - s));
                return true;
            }
        }
    }
    return false;
}

void TranslationWindow::UpdateHover(float dipX, float dipY) {
    HitZone nextZone = HitZone::None;
    int nextCard = -1;
    std::wstring tip;

    if (ContainsPoint(pinBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::PinBtn;
        tip = pinned_ ? L"取消固定" : L"固定浮窗";
    } else if (ContainsPoint(settingsBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::SettingsBtn;
        tip = L"设置 (Ctrl+,)";
    } else if (ContainsPoint(closeBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::CloseBtn;
        tip = L"关闭 (Esc)";
    } else if (ContainsPoint(headerBounds_, dipX, dipY)) {
        nextZone = HitZone::HeaderDrag;
    } else if (ContainsPoint(srcSpeakBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::SrcSpeakBtn;
        tip = (activeSpeechSlot_ == "source") ? L"停止朗读" : L"朗读原文";
    } else if (ContainsPoint(srcCopyBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::SrcCopyBtn;
        tip = L"复制原文";
    } else if (ContainsPoint(srcPasteBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::SrcPasteBtn;
        tip = L"粘贴并翻译";
    } else if (ContainsPoint(translateBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::TranslateBtn;
        tip = L"翻译 (Enter)";
    } else if (missingSuppliersHint_ && ContainsPoint(openSettingsBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::OpenSettingsCta;
    } else if (!cards_.empty() && ContainsPoint(resultsViewport_, dipX, dipY)) {
        float offsetY = resultsViewport_.top - resultsScrollY_;
        float contentY = dipY - offsetY;
        for (size_t i = 0; i < cards_.size(); ++i) {
            const auto& card = cards_[i];
            if (!ContainsPoint(card.cardBounds, dipX, contentY)) continue;

            if (ContainsPoint(card.headerBounds, dipX, contentY)) {
                nextZone = HitZone::CardHeader;
                nextCard = static_cast<int>(i);
            } else if (card.expanded && !card.loading && card.errorText.empty() && !card.translatedText.empty()) {
                if (ContainsPoint(card.speakBtnBounds, dipX, contentY)) {
                    nextZone = HitZone::CardSpeakBtn;
                    nextCard = static_cast<int>(i);
                    tip = (activeSpeechSlot_ == "card:" + card.supplier.id) ? L"停止朗读" : L"朗读译文";
                } else if (ContainsPoint(card.copyBtnBounds, dipX, contentY)) {
                    nextZone = HitZone::CardCopyBtn;
                    nextCard = static_cast<int>(i);
                    tip = L"复制译文";
                } else if (ContainsPoint(card.textBounds, dipX, contentY)) {
                    nextZone = HitZone::CardText;
                    nextCard = static_cast<int>(i);
                }
            }
            break;
        }
    }

    tooltip_.UpdateText(hwnd_, tip);
    SetCursor(LoadCursorW(nullptr, nextZone == HitZone::CardText ? IDC_IBEAM : IDC_ARROW));

    if (nextZone != hoveredZone_ || nextCard != hoveredCardIndex_) {
        hoveredZone_ = nextZone;
        hoveredCardIndex_ = nextCard;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TranslationWindow::OnLeftButtonDown(float dipX, float dipY, bool shiftHeld, bool doubleClick) {
    UpdateHover(dipX, dipY);

    if (hoveredZone_ == HitZone::HeaderDrag) {
        ReleaseCapture();
        SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return;
    }

    // Clear previous result text selection unless clicking inside the same card text with Shift
    for (size_t i = 0; i < cards_.size(); ++i) {
        if (!(hoveredZone_ == HitZone::CardText && hoveredCardIndex_ == static_cast<int>(i) && shiftHeld)) {
            cards_[i].selAnchor = cards_[i].selCaret = 0;
        }
    }

    if (hoveredZone_ == HitZone::CardText && hoveredCardIndex_ >= 0 &&
        hoveredCardIndex_ < static_cast<int>(cards_.size())) {
        SetFocus(hwnd_);
        auto& card = cards_[static_cast<size_t>(hoveredCardIndex_)];
        if (doubleClick) {
            card.selAnchor = 0;
            card.selCaret = card.translatedText.size();
        } else {
            size_t pos = HitTestCardText(card, dipX, dipY);
            if (!shiftHeld) card.selAnchor = pos;
            card.selCaret = pos;
            selectingCardIndex_ = hoveredCardIndex_;
            SetCapture(hwnd_);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    pressedZone_ = hoveredZone_;
    pressedCardIndex_ = hoveredCardIndex_;
    SetCapture(hwnd_);
}

void TranslationWindow::OnMouseMove(float dipX, float dipY, bool leftDown) {
    if (selectingCardIndex_ >= 0 && selectingCardIndex_ < static_cast<int>(cards_.size()) && leftDown) {
        auto& card = cards_[static_cast<size_t>(selectingCardIndex_)];
        card.selCaret = HitTestCardText(card, dipX, dipY);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    UpdateHover(dipX, dipY);
}

void TranslationWindow::OnLeftButtonUp(float dipX, float dipY) {
    if (GetCapture() == hwnd_) {
        ReleaseCapture();
    }

    if (selectingCardIndex_ >= 0) {
        selectingCardIndex_ = -1;
        return;
    }

    UpdateHover(dipX, dipY);
    HitZone clicked = (pressedZone_ == hoveredZone_ && pressedCardIndex_ == hoveredCardIndex_)
                          ? pressedZone_
                          : HitZone::None;
    int cardIdx = pressedCardIndex_;
    pressedZone_ = HitZone::None;
    pressedCardIndex_ = -1;

    switch (clicked) {
        case HitZone::PinBtn:
            SetPinned(!pinned_);
            break;
        case HitZone::SettingsBtn:
        case HitZone::OpenSettingsCta:
            if (onOpenSettings_) onOpenSettings_();
            break;
        case HitZone::CloseBtn:
            Dismiss();
            break;
        case HitZone::SrcSpeakBtn: {
            if (!loadingInput_) {
                Preferences prefs = getPreferences_ ? getPreferences_() : Preferences::CreateDefault();
                SpeakText("source", GetSourceWideText(), prefs.source);
            }
            break;
        }
        case HitZone::SrcCopyBtn: {
            if (!loadingInput_) {
                std::wstring src = TrimWide(GetSourceWideText());
                if (!src.empty()) {
                    WriteClipboardText(hwnd_, src);
                    sourceCopiedUntilTick_ = TickMs() + 1200;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    UpdateAnimationTimer();
                }
            }
            break;
        }
        case HitZone::SrcPasteBtn:
            PasteAndTranslate();
            break;
        case HitZone::TranslateBtn:
            SubmitTranslation();
            break;
        case HitZone::CardHeader:
            if (cardIdx >= 0 && cardIdx < static_cast<int>(cards_.size())) {
                cards_[static_cast<size_t>(cardIdx)].expanded = !cards_[static_cast<size_t>(cardIdx)].expanded;
                RecalculateLayoutAndResize();
            }
            break;
        case HitZone::CardSpeakBtn:
            if (cardIdx >= 0 && cardIdx < static_cast<int>(cards_.size())) {
                const auto& card = cards_[static_cast<size_t>(cardIdx)];
                SpeakText("card:" + card.supplier.id, card.translatedText, card.targetLangCode);
            }
            break;
        case HitZone::CardCopyBtn:
            if (cardIdx >= 0 && cardIdx < static_cast<int>(cards_.size())) {
                auto& card = cards_[static_cast<size_t>(cardIdx)];
                if (!card.translatedText.empty()) {
                    WriteClipboardText(hwnd_, card.translatedText);
                    card.copiedUntilTick = TickMs() + 1200;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    UpdateAnimationTimer();
                }
            }
            break;
        default:
            break;
    }
}

void TranslationWindow::OnMouseWheel(int delta, float dipX, float dipY) {
    (void)dipX;
    (void)dipY;
    float viewH = resultsViewport_.bottom - resultsViewport_.top;
    if (resultsContentHeight_ <= viewH + 1.0f) return;

    float step = -static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA) * 48.0f;
    float maxScroll = std::max(0.0f, resultsContentHeight_ - viewH);
    float next = std::clamp(resultsScrollY_ + step, 0.0f, maxScroll);
    if (std::fabs(next - resultsScrollY_) > 0.1f) {
        resultsScrollY_ = next;
        scrollbarVisibleUntilTick_ = TickMs() + 1000;
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
    }
}

bool TranslationWindow::HandleKeyShortcut(UINT vk, bool ctrl, bool shift) {
    (void)shift;
    if (vk == VK_ESCAPE) {
        Dismiss();
        return true;
    }
    if (ctrl) {
        switch (vk) {
            case 'W':
            case 'H':
                Dismiss();
                return true;
            case 'Q':
                if (onQuitApp_) onQuitApp_();
                return true;
            case VK_OEM_COMMA:
                if (onOpenSettings_) onOpenSettings_();
                return true;
            default:
                break;
        }
    }
    return false;
}

LRESULT CALLBACK TranslationWindow::RichEditSubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclassId, DWORD_PTR refData) {
    (void)subclassId;
    auto* self = reinterpret_cast<TranslationWindow*>(refData);
    if (!self) return DefSubclassProc(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_SETFOCUS:
            self->richEditFocused_ = true;
            if (self->hwnd_) InvalidateRect(self->hwnd_, nullptr, FALSE);
            break;

        case WM_KILLFOCUS:
            self->richEditFocused_ = false;
            if (self->hwnd_) InvalidateRect(self->hwnd_, nullptr, FALSE);
            break;

        case WM_IME_STARTCOMPOSITION:
            self->imeComposing_ = true;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

        case WM_IME_ENDCOMPOSITION:
            self->imeComposing_ = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (!self->imeComposing_) {
                if (wParam == VK_RETURN && !shift) {
                    self->SubmitTranslation();
                    return 0;
                }
                if (self->HandleKeyShortcut(static_cast<UINT>(wParam), ctrl, shift)) {
                    return 0;
                }
            }
            break;
        }

        case WM_CHAR: {
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if ((wParam == L'\r' || wParam == L'\n') && !shift) {
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                return 0;
            }
            // Swallow control characters produced by Ctrl+W / Ctrl+H / Ctrl+Q
            if (wParam == 0x17 || wParam == 0x08 || wParam == 0x11) {
                if ((GetKeyState(VK_CONTROL) & 0x8000) != 0 && wParam != VK_BACK) {
                    return 0;
                }
            }
            break;
        }

        case WM_PAINT: {
            LRESULT res = DefSubclassProc(hwnd, msg, wParam, lParam);
            if (!self->imeComposing_ && GetWindowTextLengthW(hwnd) == 0) {
                HDC hdc = GetDC(hwnd);
                if (hdc) {
                    int saved = SaveDC(hdc);
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, self->palette_.mutedRef);
                    if (self->richFont_) SelectObject(hdc, self->richFont_);
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    rc.left += 1;
                    rc.top += 1;
                    DrawTextW(hdc, L"输入或粘贴文字", -1, &rc,
                              DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
                    RestoreDC(hdc, saved);
                    ReleaseDC(hwnd, hdc);
                }
            }
            return res;
        }

        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, &TranslationWindow::RichEditSubclassProc, 1);
            break;

        default:
            break;
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK TranslationWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TranslationWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<TranslationWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TranslationWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE: {
            float dpi = static_cast<float>(GetDpiForWindow(hwnd));
            self->renderer_.Resize(LOWORD(lParam), HIWORD(lParam), dpi);
            return 0;
        }

        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            float dpi = static_cast<float>(HIWORD(wParam));
            self->renderer_.Resize(static_cast<UINT>(suggested->right - suggested->left),
                                   static_cast<UINT>(suggested->bottom - suggested->top),
                                   dpi);
            SetWindowPos(hwnd, nullptr,
                         suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            self->ApplyThemeAndFonts();
            self->MeasureRichEditDesiredHeight();
            self->RecalculateLayoutAndResize();
            return 0;
        }

        case WM_SETTINGCHANGE: {
            ThemePalette latest = ThemePalette::Detect();
            if (latest.dark != self->palette_.dark) {
                self->palette_ = latest;
                self->ApplyThemeAndFonts();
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

        case WM_TIMER:
            if (wParam == kTimerAnimId) {
                if (!self->inlineNotice_.empty() && TickMs() >= self->noticeUntilTick_) {
                    self->inlineNotice_.clear();
                    self->RecalculateLayoutAndResize();
                } else {
                    InvalidateRect(hwnd, nullptr, FALSE);
                    self->UpdateAnimationTimer();
                }
                return 0;
            }
            break;

        case WM_COMMAND: {
            if (reinterpret_cast<HWND>(lParam) == self->richEdit_ &&
                HIWORD(wParam) == EN_CHANGE && !self->suppressRichNotify_) {
                if (self->emptyClipboardHint_) {
                    self->emptyClipboardHint_ = false;
                }
                float prevH = self->richDesiredHeightDip_;
                self->MeasureRichEditDesiredHeight();
                InvalidateRect(self->richEdit_, nullptr, FALSE);
                if (std::fabs(self->richDesiredHeightDip_ - prevH) > 0.5f) {
                    self->RecalculateLayoutAndResize();
                } else {
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }

        case WM_NOTIFY: {
            const auto* nmh = reinterpret_cast<const NMHDR*>(lParam);
            if (nmh && nmh->hwndFrom == self->richEdit_ &&
                nmh->code == EN_REQUESTRESIZE && !self->suppressRichNotify_) {
                const auto* req = reinterpret_cast<const REQRESIZE*>(lParam);
                float scale = GetWindowDpiScale(hwnd);
                float reqDip = static_cast<float>(req->rc.bottom - req->rc.top) / scale;
                float clamped = std::clamp(reqDip + 4.0f, kEditorMinHeightDip, kEditorMaxHeightDip);
                if (std::fabs(clamped - self->richDesiredHeightDip_) > 1.0f) {
                    self->richDesiredHeightDip_ = clamped;
                    self->RecalculateLayoutAndResize();
                }
            }
            break;
        }

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            float scale = GetWindowDpiScale(hwnd);
            float dx = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            float dy = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            self->OnMouseMove(dx, dy, (wParam & MK_LBUTTON) != 0);
            return 0;
        }

        case WM_MOUSELEAVE:
            self->tooltip_.Hide();
            if (self->hoveredZone_ != HitZone::None || self->hoveredCardIndex_ != -1) {
                self->hoveredZone_ = HitZone::None;
                self->hoveredCardIndex_ = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            float scale = GetWindowDpiScale(hwnd);
            float dx = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            float dy = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            bool shift = (wParam & MK_SHIFT) != 0;
            self->OnLeftButtonDown(dx, dy, shift, msg == WM_LBUTTONDBLCLK);
            return 0;
        }

        case WM_LBUTTONUP: {
            float scale = GetWindowDpiScale(hwnd);
            float dx = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
            float dy = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
            self->OnLeftButtonUp(dx, dy);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            float scale = GetWindowDpiScale(hwnd);
            self->OnMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam),
                               static_cast<float>(pt.x) / scale,
                               static_cast<float>(pt.y) / scale);
            return 0;
        }

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (ctrl && wParam == 'C') {
                if (self->CopySelectedResultText()) return 0;
            }
            if (self->HandleKeyShortcut(static_cast<UINT>(wParam), ctrl, shift)) {
                return 0;
            }
            break;
        }

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && !self->pinned_ && self->IsVisible()) {
                PostMessageW(hwnd, WM_APP_CHECK_DEACTIVATE, 0, 0);
            }
            break;

        case WM_APP_CHECK_DEACTIVATE: {
            if (!self->pinned_ && self->IsVisible()) {
                HWND fg = GetForegroundWindow();
                if (fg != hwnd && (fg == nullptr || !IsChild(hwnd, fg))) {
                    self->Dismiss();
                }
            }
            return 0;
        }

        case WM_APP_TRANSLATE_RESULT: {
            std::unique_ptr<AsyncResultPayload> payload(reinterpret_cast<AsyncResultPayload*>(lParam));
            if (payload && payload->generation == self->requestGeneration_) {
                for (auto& card : self->cards_) {
                    if (card.supplier.id == payload->supplierId) {
                        card.loading = false;
                        card.translatedText = std::move(payload->translatedText);
                        card.errorText = std::move(payload->errorText);
                        card.targetLangCode = std::move(payload->targetLangCode);
                        break;
                    }
                }
                self->RecalculateLayoutAndResize();
            }
            return 0;
        }

        case WM_APP_SPEECH_EVENT:
            self->OnSpeechEvent();
            return 0;

        case WM_CLOSE:
            self->Dismiss();
            return 0;

        case WM_NCDESTROY: {
            MSG queued{};
            while (PeekMessageW(&queued, hwnd, WM_APP_TRANSLATE_RESULT, WM_APP_TRANSLATE_RESULT, PM_REMOVE)) {
                delete reinterpret_cast<AsyncResultPayload*>(queued.lParam);
            }
            self->hwnd_ = nullptr;
            self->richEdit_ = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace luqri
