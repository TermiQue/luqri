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

constexpr UINT_PTR kTimerAnimId       = 1;
constexpr UINT_PTR kTimerSpeechPollId = 2;

constexpr float kWindowWidthDip     = 420.0f;
constexpr float kOuterPadDip        = 11.0f;
constexpr float kHeaderRowHeightDip = 26.0f;
constexpr float kSectionGapDip      = 8.0f;
constexpr float kCardRadiusDip      = 6.0f;
constexpr float kBtnRadiusDip       = 4.5f;
constexpr float kSourceCardPadDip   = 7.0f;
constexpr float kEditorMinHeightDip = 72.0f;
constexpr float kEditorMaxHeightDip = 176.0f;

void EnsureRichEditLoaded() {
    static HMODULE mod = LoadLibraryW(L"Msftedit.dll");
    (void)mod;
}

bool CanRichEditScrollVertically(HWND richEdit, int wheelDelta) noexcept {
    if (!richEdit || !IsWindow(richEdit)) return false;
    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    if (!GetScrollInfo(richEdit, SB_VERT, &si)) return false;
    int maxPos = si.nMax - static_cast<int>(si.nPage) + 1;
    if (maxPos <= si.nMin) return false;
    return wheelDelta > 0 ? (si.nPos > si.nMin) : (si.nPos < maxPos);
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
                                     std::function<void()> onHideAllWindows,
                                     std::function<void()> onQuitApp,
                                     std::function<void()> onCancelExternalWork)
    : session_(std::move(session)),
      getPreferences_(std::move(getPreferences)),
      onOpenSettings_(std::move(onOpenSettings)),
      onHideAllWindows_(std::move(onHideAllWindows)),
      onQuitApp_(std::move(onQuitApp)),
      onCancelExternalWork_(std::move(onCancelExternalWork)) {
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
        if (!IsWindows11OrGreater()) {
            wc.style |= CS_DROPSHADOW;
        }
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
    float scale = GetWindowDpiScale(nullptr);
    int initW = static_cast<int>(std::lround(kWindowWidthDip * scale));
    int initH = static_cast<int>(std::lround(240.0f * scale));
    int initX = work.left + ((work.right - work.left) - initW) / 2;
    int initY = work.top + ((work.bottom - work.top) - initH) / 2;

    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kTranslationWndClass,
        L"Luqri 翻译",
        WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        initX, initY, initW, initH,
        nullptr, nullptr, hInst, this);

    if (!hwnd_) return false;

    SetWindowCloaked(hwnd_, true);
    ApplyDwmWindowFrame(hwnd_, palette_.dark, true);
    renderer_.Attach(hwnd_, false);
    tooltip_.Init(hwnd_);
    EnsureRichEdit();
    ApplyThemeAndFonts();
    SetPinned(pinned_);
    SyncCardsWithPreferences(true);
    return true;
}

void TranslationWindow::EnsureRichEdit() {
    if (!hwnd_ || (richEdit_ && IsWindow(richEdit_))) return;

    richEdit_ = CreateWindowExW(
        0,
        MSFTEDIT_CLASS,
        L"",
        WS_CHILD | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
        23, 53, 374, 72,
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
    hasDwmBorder_ = SetDwmWindowBorderColor(hwnd_, palette_.translationOutline);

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

void TranslationWindow::SyncTargetMonitorDpi(std::optional<POINT> anchorPt) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    POINT pt{};
    if (anchorPt.has_value()) {
        pt = *anchorPt;
    } else {
        GetCursorPos(&pt);
    }
    RECT work = GetMonitorWorkArea(pt);
    int cx = work.left + (work.right - work.left) / 2;
    int cy = work.top + (work.bottom - work.top) / 2;
    UINT beforeDpi = GetDpiForWindow(hwnd_);
    SetWindowPos(hwnd_, nullptr, cx, cy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    UINT afterDpi = GetDpiForWindow(hwnd_);
    if (afterDpi != beforeDpi) {
        ApplyThemeAndFonts();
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
    hasCharacters_ = !copy.empty();
    hasSourceText_ = !TrimWide(copy).empty();
    MeasureRichEditIntrinsicHeight();
    InvalidateRect(richEdit_, nullptr, TRUE);
}

void TranslationWindow::MeasureRichEditIntrinsicHeight() {
    float editorWidth = kWindowWidthDip - (kOuterPadDip + kSourceCardPadDip + 5.0f) * 2.0f;
    std::wstring text = GetSourceWideText();
    if (text.empty()) {
        richIntrinsicHeightDip_ = kEditorMinHeightDip;
        return;
    }
    if (text.back() == L'\n' || text.back() == L'\r') {
        text.push_back(L' ');
    }
    D2D1_SIZE_F sz = renderer_.MeasureText(text, std::max(100.0f, editorWidth - 6.0f),
                                           15.0f, DWRITE_FONT_WEIGHT_NORMAL, true, false);
    richIntrinsicHeightDip_ = std::clamp(std::ceil(sz.height) + 4.0f, kEditorMinHeightDip, kEditorMaxHeightDip);
}

bool TranslationWindow::UpdateRichEditBounds() {
    if (!richEdit_ || !IsWindow(richEdit_) || !hwnd_) return false;
    if (loadingInput_) {
        if (IsWindowVisible(richEdit_)) ShowWindow(richEdit_, SW_HIDE);
        return false;
    }

    float scale = GetWindowDpiScale(hwnd_);
    int x = static_cast<int>(std::lround(editorBounds_.left * scale));
    int y = static_cast<int>(std::lround(editorBounds_.top * scale));
    int w = std::max(10, static_cast<int>(std::lround((editorBounds_.right - editorBounds_.left) * scale)));
    int h = std::max(10, static_cast<int>(std::lround((editorBounds_.bottom - editorBounds_.top) * scale)));

    bool wasRichVisible = IsWindowVisible(richEdit_) != FALSE;
    RECT curRc{};
    GetWindowRect(richEdit_, &curRc);
    MapWindowPoints(HWND_DESKTOP, hwnd_, reinterpret_cast<LPPOINT>(&curRc), 2);
    bool boundsChanged = (curRc.left != x) || (curRc.top != y) ||
                         ((curRc.right - curRc.left) != w) || ((curRc.bottom - curRc.top) != h);

    if (boundsChanged || !wasRichVisible) {
        SetWindowPos(richEdit_, nullptr, x, y, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE | (wasRichVisible ? SWP_NOREDRAW : 0));

        int padX = std::max(1, static_cast<int>(std::lround(3.0f * scale)));
        int padY = std::max(1, static_cast<int>(std::lround(1.0f * scale)));
        RECT fmtRc{padX, padY, std::max(padX + 4, w - padX), std::max(padY + 4, h - padY)};
        SendMessageW(richEdit_, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&fmtRc));
        return true;
    }
    return false;
}

void TranslationWindow::SyncCardsWithPreferences(bool restoreExpansion) {
    Preferences prefs = getPreferences_ ? getPreferences_() : Preferences::CreateDefault();
    auto suppliers = prefs.EnabledTranslationSuppliers();

    std::unordered_map<std::string, ResultCard> existing;
    for (auto& c : cards_) {
        existing.emplace(c.supplier.id, std::move(c));
    }

    cards_.clear();
    cards_.reserve(suppliers.size());
    for (const auto& sup : suppliers) {
        auto it = existing.find(sup.id);
        if (it != existing.end()) {
            ResultCard kept = std::move(it->second);
            kept.supplier = sup;
            if (restoreExpansion) kept.expanded = true;
            cards_.push_back(std::move(kept));
        } else {
            ResultCard fresh;
            fresh.supplier = sup;
            fresh.expanded = true;
            fresh.status = CardStatus::Idle;
            cards_.push_back(std::move(fresh));
        }
    }

    if (activeSpeechSlot_.rfind("card:", 0) == 0) {
        std::string spId = activeSpeechSlot_.substr(5);
        bool stillPresent = false;
        for (const auto& c : cards_) {
            if (c.supplier.id == spId) {
                stillPresent = true;
                break;
            }
        }
        if (!stillPresent) StopSpeech();
    }
}

void TranslationWindow::ClearCardResults() {
    for (auto& card : cards_) {
        card.status = CardStatus::Idle;
        card.copied = false;
        card.translatedText.clear();
        card.errorText.clear();
        card.targetLangCode.clear();
        card.textLayout.Reset();
        card.textHeightDip = 0.0f;
        card.innerScrollY = 0.0f;
        card.innerScroller.Reset(0.0f);
        card.innerScrollbarUntilTick = 0;
        card.selAnchor = card.selCaret = 0;
    }
}

const std::wstring& TranslationWindow::CardDisplayText(const ResultCard& card) const noexcept {
    return (card.status == CardStatus::Failed) ? card.errorText : card.translatedText;
}

void TranslationWindow::RecalculateLayoutAndResize(bool allowShrink) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;

    float scale = GetWindowDpiScale(hwnd_);
    RECT curWndRc{};
    GetWindowRect(hwnd_, &curWndRc);
    POINT monAnchor{curWndRc.left + 20, curWndRc.top + 20};
    RECT work = GetMonitorWorkArea(monAnchor);
    float workHeightDip = static_cast<float>(work.bottom - work.top) / scale;
    float availHeightDip = std::max(240.0f, workHeightDip - 16.0f);

    const float W = kWindowWidthDip;
    const float left = kOuterPadDip;
    const float right = W - kOuterPadDip;
    const float innerW = right - left;

    // Screen-adaptive editor & per-card result maximum heights (matching TranslationWindow.xaml.cs & Views.swift)
    int providerCount = static_cast<int>(cards_.size());
    int expandedCount = 0;
    if (hasSourceText_) {
        for (const auto& c : cards_) {
            if (c.expanded) ++expandedCount;
        }
    }
    int visibleResults = std::max(1, expandedCount);
    float noticeReserve = noticeText_.empty() ? 0.0f : 32.0f;
    float contentBudget = availHeightDip - 110.0f - 42.0f * static_cast<float>(providerCount) -
                          50.0f * static_cast<float>(visibleResults) - noticeReserve;
    float editorLimit = contentBudget - 48.0f * static_cast<float>(visibleResults);
    float dynamicEditorMax = std::max(kEditorMinHeightDip,
                                      std::min({kEditorMaxHeightDip, availHeightDip * 0.3f, editorLimit}));
    float editorH = loadingInput_
                        ? kEditorMinHeightDip
                        : std::clamp(richIntrinsicHeightDip_, kEditorMinHeightDip, dynamicEditorMax);
    if (!loadingInput_ && !hasCharacters_ && !inputError_.empty()) {
        float errMaxW = innerW - (kSourceCardPadDip + 5.0f + 3.0f) * 2.0f;
        D2D1_SIZE_F errSz = renderer_.MeasureText(inputError_, std::max(100.0f, errMaxW), 15.0f,
                                                  DWRITE_FONT_WEIGHT_NORMAL, true, false);
        editorH = std::clamp(std::max(kEditorMinHeightDip, std::ceil(errSz.height) + 6.0f),
                             kEditorMinHeightDip, dynamicEditorMax);
    }
    float perCardResultMaxH = std::clamp(
        (contentBudget - editorH) / static_cast<float>(visibleResults),
        24.0f,
        expandedCount > 1 ? 160.0f : 220.0f);

    // 1. Top header row (Padding=11 top, height=26, bottom margin=8)
    float headerTop = kOuterPadDip;
    float btnSize = 26.0f;
    float bx = right;
    closeBtnBounds_ = D2D1::RectF(bx - btnSize, headerTop, bx, headerTop + btnSize);
    bx -= (btnSize + 4.0f);
    settingsBtnBounds_ = D2D1::RectF(bx - btnSize, headerTop, bx, headerTop + btnSize);
    bx -= (btnSize + 4.0f);
    pinBtnBounds_ = D2D1::RectF(bx - btnSize, headerTop, bx, headerTop + btnSize);
    headerBounds_ = D2D1::RectF(0.0f, 0.0f, pinBtnBounds_.left - 4.0f, headerTop + kHeaderRowHeightDip + 4.0f);

    // 2. Source card
    float y = headerTop + kHeaderRowHeightDip + kSectionGapDip;
    float actionBarH = 26.0f;
    float srcCardH = kSourceCardPadDip + 1.0f + editorH + 6.0f + actionBarH + kSourceCardPadDip;
    sourceCardBounds_ = D2D1::RectF(left, y, right, y + srcCardH);

    editorBounds_ = D2D1::RectF(left + kSourceCardPadDip + 5.0f,
                                y + kSourceCardPadDip + 1.0f,
                                right - kSourceCardPadDip - 5.0f,
                                y + kSourceCardPadDip + 1.0f + editorH);

    float abTop = editorBounds_.bottom + 6.0f;
    float ax = left + kSourceCardPadDip;
    srcSpeakBtnBounds_ = D2D1::RectF(ax, abTop, ax + btnSize, abTop + btnSize);
    ax += btnSize + 3.0f;
    srcCopyBtnBounds_ = D2D1::RectF(ax, abTop, ax + btnSize, abTop + btnSize);
    ax += btnSize + 3.0f;
    srcPasteBtnBounds_ = D2D1::RectF(ax, abTop, ax + btnSize, abTop + btnSize);

    float trBtnW = 50.0f;
    translateBtnBounds_ = D2D1::RectF(right - kSourceCardPadDip - trBtnW, abTop,
                                      right - kSourceCardPadDip, abTop + btnSize);

    y = sourceCardBounds_.bottom;

    // 3. Plain unbordered Notice text (TTS / clipboard errors)
    noticeBounds_ = D2D1::RectF(0, 0, 0, 0);
    if (!noticeText_.empty()) {
        y += kSectionGapDip;
        D2D1_SIZE_F nsz = renderer_.MeasureText(noticeText_, innerW, 12.0f,
                                                DWRITE_FONT_WEIGHT_NORMAL, true);
        float nh = std::max(16.0f, std::ceil(nsz.height));
        noticeBounds_ = D2D1::RectF(left, y, right, y + nh);
        y = noticeBounds_.bottom;
    }

    // 4. Empty clipboard hint card (shown only when editor has no text)
    clipboardHintBounds_ = D2D1::RectF(0, 0, 0, 0);
    if (emptyClipboardHint_ && !hasSourceText_) {
        y += kSectionGapDip;
        clipboardHintBounds_ = D2D1::RectF(left, y, right, y + 38.0f);
        y = clipboardHintBounds_.bottom;
    }

    // 5. Resident Service Cards OR Disabled-Services Card
    disabledCardBounds_ = D2D1::RectF(0, 0, 0, 0);
    openSettingsBtnBounds_ = D2D1::RectF(0, 0, 0, 0);
    resultsContentHeight_ = 0.0f;

    if (cards_.empty()) {
        y += kSectionGapDip;
        disabledCardBounds_ = D2D1::RectF(left, y, right, y + 36.0f);
        openSettingsBtnBounds_ = D2D1::RectF(right - 70.0f, y + 5.0f, right - 10.0f, y + 31.0f);
        y = disabledCardBounds_.bottom;
    } else {
        y += kSectionGapDip;
        float cy = 0.0f;
        float textMaxW = innerW - 20.0f;

        for (size_t i = 0; i < cards_.size(); ++i) {
            auto& card = cards_[i];
            if (i > 0) cy += kSectionGapDip;

            float cardTop = cy;
            float headerH = 34.0f;
            card.headerBounds = D2D1::RectF(left, cardTop, right, cardTop + headerH);
            card.textViewportBounds = D2D1::RectF(0, 0, 0, 0);
            card.speakBtnBounds = D2D1::RectF(0, 0, 0, 0);
            card.copyBtnBounds = D2D1::RectF(0, 0, 0, 0);

            bool showsOutput = card.expanded && hasSourceText_;
            float bodyH = 0.0f;
            if (showsOutput) {
                float contentTop = cardTop + headerH + 9.0f; // 1px divider + 8px gap
                if (card.status == CardStatus::Idle || card.status == CardStatus::Translating) {
                    card.textLayout.Reset();
                    card.textHeightDip = 24.0f;
                    card.innerScrollY = 0.0f;
                    card.innerScroller.Reset(0.0f);
                    card.textViewportBounds = D2D1::RectF(left + 10.0f, contentTop,
                                                          right - 10.0f, contentTop + 24.0f);
                    bodyH = 9.0f + 24.0f + 8.0f;
                } else {
                    const std::wstring& bodyText = CardDisplayText(card);
                    card.textLayout = renderer_.CreateLayout(bodyText, textMaxW, 20000.0f,
                                                             14.0f, DWRITE_FONT_WEIGHT_NORMAL, true);
                    DWRITE_TEXT_METRICS m{};
                    if (card.textLayout) card.textLayout->GetMetrics(&m);
                    card.textHeightDip = std::max(20.0f, std::ceil(m.height));
                    float viewH = std::min(card.textHeightDip, perCardResultMaxH);
                    float maxInnerScroll = std::max(0.0f, card.textHeightDip - viewH);
                    card.innerScroller.Clamp(maxInnerScroll);
                    card.innerScrollY = card.innerScroller.current;

                    card.textViewportBounds = D2D1::RectF(left + 10.0f, contentTop,
                                                          right - 10.0f, contentTop + viewH);

                    if (card.status == CardStatus::Translated) {
                        float btnRowTop = card.textViewportBounds.bottom + 6.0f;
                        card.speakBtnBounds = D2D1::RectF(left + 10.0f, btnRowTop,
                                                          left + 10.0f + btnSize, btnRowTop + btnSize);
                        card.copyBtnBounds = D2D1::RectF(left + 10.0f + btnSize + 3.0f, btnRowTop,
                                                         left + 10.0f + btnSize * 2.0f + 3.0f,
                                                         btnRowTop + btnSize);
                        bodyH = 9.0f + viewH + 6.0f + btnSize + 8.0f;
                    } else {
                        bodyH = 9.0f + viewH + 8.0f;
                    }
                }
            }

            card.cardBounds = D2D1::RectF(left, cardTop, right, cardTop + headerH + bodyH);
            cy = card.cardBounds.bottom;
        }
        resultsContentHeight_ = cy;
    }

    float baseHeightWithoutResults = y + kOuterPadDip;
    float desiredResultsViewportH = resultsContentHeight_;
    if (resultsContentHeight_ > 0.0f) {
        float availForResults = std::max(44.0f, availHeightDip - baseHeightWithoutResults);
        desiredResultsViewportH = std::min(resultsContentHeight_, availForResults);
        resultsViewport_ = D2D1::RectF(0.0f, y, W, y + desiredResultsViewportH);
    } else {
        resultsViewport_ = D2D1::RectF(0.0f, y, W, y);
    }

    float maxScroll = std::max(0.0f, resultsContentHeight_ - desiredResultsViewportH);
    resultsScroller_.Clamp(maxScroll);
    resultsScrollY_ = resultsScroller_.current;

    float totalHeightDip = baseHeightWithoutResults + desiredResultsViewportH;

    int targetPxW = static_cast<int>(std::lround(W * scale));
    int targetPxH = static_cast<int>(std::lround(totalHeightDip * scale));
    int curPxW = curWndRc.right - curWndRc.left;
    int curPxH = curWndRc.bottom - curWndRc.top;
    if (!allowShrink && targetPxH < curPxH) {
        targetPxH = curPxH;
    }

    // Update RichEdit geometry first (with SWP_NOREDRAW if already visible; kept hidden if not yet visible)
    // so WS_CLIPCHILDREN matches the new editorBounds_ before parent Render() runs.
    bool richGeometryChanged = UpdateRichEditBounds();

    bool windowResized = (curPxW != targetPxW || curPxH != targetPxH);
    if (windowResized) {
        int newX = curWndRc.left;
        int newY = curWndRc.top;
        int marginPx = static_cast<int>(std::lround(8.0f * scale));
        if (newY + targetPxH > work.bottom - marginPx) {
            newY = std::max<int>(work.top + marginPx, work.bottom - marginPx - targetPxH);
        }
        SetWindowPos(hwnd_, nullptr, newX, newY, targetPxW, targetPxH,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    }

    bool parentShownUncloaked = IsWindowVisible(hwnd_) && !IsWindowCloaked(hwnd_);
    if (parentShownUncloaked) {
        Render();
        ValidateRect(hwnd_, nullptr);
    } else {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    if (!loadingInput_ && richEdit_ && IsWindow(richEdit_)) {
        bool newlyShown = !IsWindowVisible(richEdit_);
        if (newlyShown) {
            ShowWindow(richEdit_, SW_SHOWNOACTIVATE);
        }
        if (newlyShown || richGeometryChanged || windowResized) {
            InvalidateRect(richEdit_, nullptr, TRUE);
            if (parentShownUncloaked) {
                UpdateWindow(richEdit_);
            }
        }
    }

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
    RECT monBounds = GetMonitorBounds(pt);
    RECT wndRc{};
    GetWindowRect(hwnd_, &wndRc);
    int w = wndRc.right - wndRc.left;
    int h = wndRc.bottom - wndRc.top;

    int workW = work.right - work.left;
    int workH = work.bottom - work.top;
    int monH = monBounds.bottom - monBounds.top;
    int x = work.left + (workW - w) / 2;
    int y = work.top + (workH - h) / 2 - static_cast<int>(monH * 0.12f);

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

void TranslationWindow::RevealAndActivate(bool needsCloakReveal, bool focusEditor) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;

    if (needsCloakReveal || !IsVisible() || IsWindowCloaked(hwnd_)) {
        SetWindowCloaked(hwnd_, true);
        if (!IsVisible()) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        }
        UpdateRichEditBounds();
        if (!loadingInput_ && richEdit_ && !IsWindowVisible(richEdit_)) {
            ShowWindow(richEdit_, SW_SHOWNOACTIVATE);
        }
        // Pre-populate the Win32 DWM redirection bitmap via ID2D1DCRenderTarget while cloaked
        // (ID2D1HwndRenderTarget treats cloaked windows as DXGI-occluded until uncloaked).
        if (HDC hdc = GetDC(hwnd_)) {
            RECT cli{};
            GetClientRect(hwnd_, &cli);
            float dpi = static_cast<float>(std::max(96u, GetDpiForWindow(hwnd_)));
            if (renderer_.BeginDrawDC(hdc, cli, dpi, false)) {
                Render();
                renderer_.EndDrawDC();
            }
            ReleaseDC(hwnd_, hdc);
        }
        ValidateRect(hwnd_, nullptr);
        if (!loadingInput_ && richEdit_ && IsWindowVisible(richEdit_)) {
            InvalidateRect(richEdit_, nullptr, TRUE);
            UpdateWindow(richEdit_);
        }
        GdiFlush();
        SetWindowCloaked(hwnd_, false);
        Render();
        if (!loadingInput_ && richEdit_ && IsWindowVisible(richEdit_)) {
            UpdateWindow(richEdit_);
        }
    }

    SetForegroundWindow(hwnd_);
    if (GetForegroundWindow() == hwnd_) {
        tookFocus_ = true;
    }
    if (focusEditor && !loadingInput_ && richEdit_ && IsWindow(richEdit_)) {
        SetFocus(richEdit_);
    }
    UpdateAnimationTimer();
}

void TranslationWindow::PresentText(std::string_view initialText, bool autoTranslate,
                                    bool checkClipboardFallback, std::optional<POINT> anchorPt) {
    bool wasVisible = IsVisible();
    bool wasCloaked = hwnd_ && IsWindow(hwnd_) && IsWindowCloaked(hwnd_);
    if (!EnsureWindow()) return;
    bool needsCloakReveal = !wasVisible || wasCloaked || IsWindowCloaked(hwnd_);
    if (needsCloakReveal) {
        SetWindowCloaked(hwnd_, true);
    }

    ++presentSeq_;
    tookFocus_ = false;

    ThemePalette latestPalette = ThemePalette::Detect();
    if (latestPalette.dark != palette_.dark) {
        palette_ = latestPalette;
        ApplyThemeAndFonts();
    }

    CancelActiveRequests();
    StopSpeech();
    loadingInput_ = false;
    inputError_.clear();
    sourceCopied_ = false;
    emptyClipboardHint_ = false;
    noticeText_.clear();
    resultsScrollY_ = 0.0f;
    resultsScroller_.Reset(0.0f);

    SyncCardsWithPreferences(true);
    ClearCardResults();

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

    if (!hasPlacedOnce_ || (!wasVisible && !pinned_)) {
        hasPlacedOnce_ = false;
        SyncTargetMonitorDpi(anchorPt);
    }

    SetSourceWideText(wideText, false);
    if (shouldTranslate) {
        SubmitTranslation();
    } else {
        RecalculateLayoutAndResize();
    }
    PositionForShow(anchorPt);
    RevealAndActivate(needsCloakReveal, true);
}

void TranslationWindow::PresentError(std::string_view errorText, std::optional<POINT> anchorPt) {
    bool wasVisible = IsVisible();
    bool wasCloaked = hwnd_ && IsWindow(hwnd_) && IsWindowCloaked(hwnd_);
    if (!EnsureWindow()) return;
    bool needsCloakReveal = !wasVisible || wasCloaked || IsWindowCloaked(hwnd_);
    if (needsCloakReveal) {
        SetWindowCloaked(hwnd_, true);
    }

    ++presentSeq_;
    ++inputSequence_;
    tookFocus_ = false;

    ThemePalette latestPalette = ThemePalette::Detect();
    if (latestPalette.dark != palette_.dark) {
        palette_ = latestPalette;
        ApplyThemeAndFonts();
    }

    CancelActiveRequests();
    StopSpeech();
    loadingInput_ = false;
    inputError_ = ToWide(errorText);
    sourceCopied_ = false;
    emptyClipboardHint_ = false;
    noticeText_.clear();
    resultsScrollY_ = 0.0f;
    resultsScroller_.Reset(0.0f);

    SyncCardsWithPreferences(true);
    ClearCardResults();

    if (!hasPlacedOnce_ || (!wasVisible && !pinned_)) {
        hasPlacedOnce_ = false;
        SyncTargetMonitorDpi(anchorPt);
    }

    SetSourceWideText(L"", false);
    RecalculateLayoutAndResize();
    PositionForShow(anchorPt);
    RevealAndActivate(needsCloakReveal, true);
}

int TranslationWindow::BeginLoadingInput(std::optional<POINT> anchorPt) {
    bool wasVisible = IsVisible();
    bool wasCloaked = hwnd_ && IsWindow(hwnd_) && IsWindowCloaked(hwnd_);
    if (!EnsureWindow()) return 0;
    bool needsCloakReveal = !wasVisible || wasCloaked || IsWindowCloaked(hwnd_);
    if (needsCloakReveal) {
        SetWindowCloaked(hwnd_, true);
    }

    ++presentSeq_;
    tookFocus_ = false;

    ThemePalette latestPalette = ThemePalette::Detect();
    if (latestPalette.dark != palette_.dark) {
        palette_ = latestPalette;
        ApplyThemeAndFonts();
    }

    CancelActiveRequests();
    StopSpeech();
    loadingInput_ = true;
    int seq = ++inputSequence_;

    inputError_.clear();
    sourceCopied_ = false;
    emptyClipboardHint_ = false;
    noticeText_.clear();
    resultsScrollY_ = 0.0f;
    resultsScroller_.Reset(0.0f);

    SyncCardsWithPreferences(true);
    ClearCardResults();
    SetSourceWideText(L"", false);

    if (!hasPlacedOnce_ || (!wasVisible && !pinned_)) {
        hasPlacedOnce_ = false;
        SyncTargetMonitorDpi(anchorPt);
    }

    RecalculateLayoutAndResize();
    PositionForShow(anchorPt);
    RevealAndActivate(needsCloakReveal, false);
    return seq;
}

void TranslationWindow::CompleteLoadingInput(int sequence, std::string_view recognizedText,
                                             bool autoTranslate, std::string_view errorText) {
    if (sequence != inputSequence_ || !hwnd_ || !IsWindow(hwnd_)) return;

    loadingInput_ = false;
    if (!errorText.empty()) {
        inputError_ = ToWide(errorText);
        SetSourceWideText(L"", false);
        RecalculateLayoutAndResize();
        if (richEdit_ && IsWindow(richEdit_)) {
            InvalidateRect(richEdit_, nullptr, TRUE);
            SetFocus(richEdit_);
        }
        return;
    }

    inputError_.clear();
    std::wstring wide = TrimWide(ToWide(recognizedText));
    SetSourceWideText(wide, false);
    if (autoTranslate && !wide.empty()) {
        SubmitTranslation();
    } else {
        RecalculateLayoutAndResize();
    }
    if (richEdit_ && IsWindow(richEdit_)) {
        SetFocus(richEdit_);
    }
}

void TranslationWindow::Dismiss() {
    bool wasLoadingInput = loadingInput_;
    ++presentSeq_;
    tookFocus_ = false;
    loadingInput_ = false;

    if (wasLoadingInput && onCancelExternalWork_) {
        onCancelExternalWork_();
    }

    CancelActiveRequests();
    StopSpeech();
    inputError_.clear();
    sourceCopied_ = false;
    emptyClipboardHint_ = false;
    noticeText_.clear();
    resultsScrollY_ = 0.0f;
    resultsScroller_.Reset(0.0f);
    tooltip_.Hide();

    if (!hwnd_ || !IsWindow(hwnd_)) return;

    bool lightweight = false;
    if (getPreferences_) {
        lightweight = getPreferences_().lightweightMode;
    }

    if (lightweight) {
        Destroy();
    } else {
        SetPinned(false);
        ClearCardResults();
        for (auto& c : cards_) c.expanded = true;
        SetSourceWideText(L"", false);
        if (timerRunning_) {
            KillTimer(hwnd_, kTimerAnimId);
            timerRunning_ = false;
            timerIntervalMs_ = 0;
        }
        SetWindowCloaked(hwnd_, true);
        if (richEdit_ && IsWindow(richEdit_)) {
            ShowWindow(richEdit_, SW_HIDE);
        }
        ShowWindow(hwnd_, SW_HIDE);
        hasPlacedOnce_ = false;
    }
}

void TranslationWindow::Destroy() noexcept {
    bool wasLoadingInput = loadingInput_;
    ++presentSeq_;
    tookFocus_ = false;
    loadingInput_ = false;
    pinned_ = false;
    hasPlacedOnce_ = false;

    if (wasLoadingInput && onCancelExternalWork_) {
        onCancelExternalWork_();
    }

    CancelActiveRequests();
    StopSpeech();
    if (voice_) {
        voice_->SetNotifyWindowMessage(nullptr, 0, 0, 0);
        voice_.Reset();
    }

    if (hwnd_ && IsWindow(hwnd_)) {
        if (timerRunning_) {
            KillTimer(hwnd_, kTimerAnimId);
            timerRunning_ = false;
            timerIntervalMs_ = 0;
        }
        if (speechPollTimerRunning_) {
            KillTimer(hwnd_, kTimerSpeechPollId);
            speechPollTimerRunning_ = false;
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
}

void TranslationWindow::Prewarm() {
    if (!EnsureWindow()) return;
    SetWindowCloaked(hwnd_, true);
    SetSourceWideText(L"", false);
    RecalculateLayoutAndResize();

    // Warm up the primary ID2D1HwndRenderTarget (D3D/WARP pipeline, DirectWrite glyph cache, and SVGs)
    Render();

    // Warm up the persistent ID2D1DCRenderTarget cache used for zero-flash cloaked uncloak frames
    if (HDC hdc = GetDC(hwnd_)) {
        RECT cli{};
        GetClientRect(hwnd_, &cli);
        if (cli.right <= cli.left || cli.bottom <= cli.top) {
            cli = RECT{0, 0, 420, 240};
        }
        float dpi = static_cast<float>(std::max(96u, GetDpiForWindow(hwnd_)));
        if (renderer_.BeginDrawDC(hdc, cli, dpi, false)) {
            Render();
            renderer_.EndDrawDC();
        }
        ReleaseDC(hwnd_, hdc);
    }
}

void TranslationWindow::RefreshPreferences() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (!loadingInput_) {
        CancelActiveRequests();
    }
    ClearCardResults();
    StopSpeech();
    SyncCardsWithPreferences(false);
    if (IsVisible()) {
        if (!loadingInput_ && hasSourceText_) {
            SubmitTranslation();
        } else {
            RecalculateLayoutAndResize();
        }
    }
}

void TranslationWindow::OpenSettingsAndDismiss() {
    if (onOpenSettings_) onOpenSettings_();
    Dismiss();
}

void TranslationWindow::SetPinned(bool pinned) {
    pinned_ = pinned;
    if (hwnd_ && IsWindow(hwnd_)) {
        SetWindowPos(hwnd_, pinned_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TranslationWindow::SetNotice(std::wstring message) {
    if (noticeText_ == message) return;
    noticeText_ = std::move(message);
    RecalculateLayoutAndResize();
}

void TranslationWindow::OnSourceTextEdited() {
    std::wstring raw = GetSourceWideText();
    hasCharacters_ = !raw.empty();
    hasSourceText_ = !TrimWide(raw).empty();
    if (hasSourceText_) emptyClipboardHint_ = false;

    CancelActiveRequests();
    inputError_.clear();
    StopSpeech();
    ClearCardResults();
    sourceCopied_ = false;
    noticeText_.clear();

    MeasureRichEditIntrinsicHeight();
    if (richEdit_ && IsWindow(richEdit_)) {
        InvalidateRect(richEdit_, nullptr, FALSE);
    }
    RecalculateLayoutAndResize();
}

void TranslationWindow::CancelActiveRequests() {
    ++requestGeneration_;
    pendingProviderCount_ = 0;
    if (activeCancel_) {
        activeCancel_->Cancel();
        activeCancel_.reset();
    }
}

void TranslationWindow::SubmitTranslation() {
    if (loadingInput_ || pendingProviderCount_ > 0) return;

    std::wstring wideSource = TrimWide(GetSourceWideText());
    if (wideSource.empty()) return;

    SyncCardsWithPreferences(false);
    if (cards_.empty()) {
        RecalculateLayoutAndResize();
        return;
    }

    CancelActiveRequests();
    StopSpeech();
    emptyClipboardHint_ = false;
    noticeText_.clear();

    Preferences prefs = getPreferences_ ? getPreferences_() : Preferences::CreateDefault();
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

    ClearCardResults();
    for (auto& card : cards_) {
        card.expanded = true;
        card.status = CardStatus::Translating;
        card.targetLangCode = dstCode;
    }
    pendingProviderCount_ = cards_.size();

    resultsScrollY_ = 0.0f;
    RecalculateLayoutAndResize();

    uint64_t gen = requestGeneration_;
    auto cancelSrc = std::make_shared<CancellationSource>();
    activeCancel_ = cancelSrc;
    CancellationToken token = cancelSrc->Token();
    HWND targetHwnd = hwnd_;
    auto session = session_;

    for (const auto& card : cards_) {
        std::string supplierId = card.supplier.id;
        std::string reqId = "tr-" + std::to_string(gen) + "-" + supplierId;

        std::thread([session, targetHwnd, gen, reqId, supplierId, utf8Source, srcCode, dstCode, token]() {
            auto* payload = new AsyncResultPayload();
            payload->generation = gen;
            payload->supplierId = supplierId;
            payload->targetLangCode = dstCode;

            if (!session) {
                payload->errorText = L"Luqri 后台进程已断开。";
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
                            payload->errorText = L"服务未返回译文。";
                        }
                    } else {
                        payload->errorText = L"服务未返回译文。";
                    }
                } catch (const OperationCancelledError&) {
                    delete payload;
                    return;
                } catch (const std::exception& ex) {
                    if (token.IsCancelled()) {
                        delete payload;
                        return;
                    }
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

void TranslationWindow::TranslateClipboard() {
    if (loadingInput_) return;
    std::wstring clip;
    if (!ReadClipboardText(hwnd_, clip)) {
        if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            if (!hasSourceText_) {
                emptyClipboardHint_ = true;
                RecalculateLayoutAndResize();
            }
            if (richEdit_ && IsWindow(richEdit_)) SetFocus(richEdit_);
            return;
        }
        SetNotice(L"无法读取剪贴板，请重试。");
        return;
    }

    std::wstring trimmed = TrimWide(clip);
    if (trimmed.empty()) {
        if (!hasSourceText_) {
            emptyClipboardHint_ = true;
            RecalculateLayoutAndResize();
        }
        if (richEdit_ && IsWindow(richEdit_)) SetFocus(richEdit_);
        return;
    }

    CancelActiveRequests();
    inputError_.clear();
    sourceCopied_ = false;
    emptyClipboardHint_ = false;
    noticeText_.clear();
    SetSourceWideText(trimmed, false);
    RecalculateLayoutAndResize();
    SubmitTranslation();
}

bool TranslationWindow::EnsureVoiceForLanguage(bool chinese, std::wstring_view preferredLocale) {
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
    const wchar_t* zhTwFirst[] = {L"Language=404", L"Language=C04", L"Language=804"};
    const wchar_t* zhCnFirst[] = {L"Language=804", L"Language=404", L"Language=C04"};
    const wchar_t* englishAttrs[] = {L"Language=409", L"Language=809", L"Language=C09", L"Language=1009"};

    std::span<const wchar_t* const> attrs = chinese
        ? (preferredLocale == L"zh-TW" ? std::span<const wchar_t* const>(zhTwFirst)
                                       : std::span<const wchar_t* const>(zhCnFirst))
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
                    if (SUCCEEDED(voice_->SetVoice(tok.Get()))) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

void TranslationWindow::UpdateSpeechPollTimer() noexcept {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    bool needPoll = !activeSpeechSlot_.empty();
    if (needPoll && !speechPollTimerRunning_) {
        SetTimer(hwnd_, kTimerSpeechPollId, 200, nullptr);
        speechPollTimerRunning_ = true;
    } else if (!needPoll && speechPollTimerRunning_) {
        KillTimer(hwnd_, kTimerSpeechPollId);
        speechPollTimerRunning_ = false;
    }
}

void TranslationWindow::SpeakText(std::string_view slotId, std::wstring_view text, std::string_view langHint) {
    std::wstring trimmed = TrimWide(text);
    if (trimmed.empty()) return;

    bool toggleOff = (!activeSpeechSlot_.empty() && activeSpeechSlot_ == slotId);
    StopSpeech();
    SetNotice(L"");
    if (toggleOff) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    std::string utf8 = ToUtf8(trimmed);
    const TranslationLanguage* lang = !langHint.empty() ? TranslationLanguage::Find(langHint) : nullptr;
    if (!lang) {
        lang = TranslationLanguage::Detect(utf8);
    }

    bool isChinese = false;
    bool supported = true;
    std::wstring langTitle = L"英语";
    std::wstring voiceLocale = L"en";

    if (lang) {
        if (lang->IsChinese()) {
            isChinese = true;
            langTitle = ToWide(lang->title);
            voiceLocale = ToWide(lang->VoiceLocale());
        } else if (std::strcmp(lang->code, "en") == 0) {
            isChinese = false;
            langTitle = ToWide(lang->title);
            voiceLocale = L"en";
        } else {
            supported = false;
        }
    } else {
        if (ContainsUnsupportedScriptOnly(trimmed)) {
            supported = false;
        } else {
            isChinese = ContainsChineseChars(trimmed);
            langTitle = isChinese ? L"中文" : L"英语";
            voiceLocale = isChinese ? L"zh-CN" : L"en";
        }
    }

    if (!supported) {
        SetNotice(L"离线朗读支持中文和英语。");
        return;
    }

    if (!EnsureVoiceForLanguage(isChinese, voiceLocale) || !voice_) {
        SetNotice(L"未找到可用的本机" + langTitle + L"语音，请在 Windows 语音设置中检查。");
        return;
    }

    HRESULT hr = voice_->Speak(trimmed.c_str(),
                               SPF_ASYNC | SPF_IS_NOT_XML | SPF_PURGEBEFORESPEAK,
                               nullptr);
    if (SUCCEEDED(hr)) {
        activeSpeechSlot_ = std::string(slotId);
        UpdateSpeechPollTimer();
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else {
        SetNotice(L"未找到可用的本机" + langTitle + L"语音，请在 Windows 语音设置中检查。");
    }
}

void TranslationWindow::StopSpeech() noexcept {
    if (voice_ && !activeSpeechSlot_.empty()) {
        voice_->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
    }
    activeSpeechSlot_.clear();
    UpdateSpeechPollTimer();
}

void TranslationWindow::OnSpeechEvent() noexcept {
    if (!voice_) {
        activeSpeechSlot_.clear();
        UpdateSpeechPollTimer();
        return;
    }
    SPEVENT ev{};
    ULONG fetched = 0;
    while (SUCCEEDED(voice_->GetEvents(1, &ev, &fetched)) && fetched == 1) {
        (void)ev;
    }
    if (!activeSpeechSlot_.empty()) {
        SPVOICESTATUS status{};
        if (SUCCEEDED(voice_->GetStatus(&status, nullptr)) &&
            status.dwRunningState == SPRS_DONE) {
            activeSpeechSlot_.clear();
            UpdateSpeechPollTimer();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

void TranslationWindow::UpdateAnimationTimer() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;

    uint64_t now = TickMs();
    bool anyCardLoading = false;
    bool anyInnerScrollbar = false;
    bool anyInnerScrolling = false;
    for (const auto& c : cards_) {
        if (c.status == CardStatus::Translating) anyCardLoading = true;
        if (now < c.innerScrollbarUntilTick) anyInnerScrollbar = true;
        if (c.innerScroller.animating) anyInnerScrolling = true;
    }
    bool needScrollAnim = resultsScroller_.animating || anyInnerScrolling;
    bool needScrollbarFade = (now < scrollbarVisibleUntilTick_) || anyInnerScrollbar;
    bool needSweep = (loadingInput_ || anyCardLoading) && IsClientAnimationEnabled();

    bool needTimer = IsVisible() && (needScrollAnim || needSweep || needScrollbarFade);
    UINT desiredInterval = needScrollAnim ? 10u : 16u;

    if (needTimer && (!timerRunning_ || timerIntervalMs_ != desiredInterval)) {
        SetTimer(hwnd_, kTimerAnimId, desiredInterval, nullptr);
        timerRunning_ = true;
        timerIntervalMs_ = desiredInterval;
    } else if (!needTimer && timerRunning_) {
        KillTimer(hwnd_, kTimerAnimId);
        timerRunning_ = false;
        timerIntervalMs_ = 0;
    }
}

void TranslationWindow::Render() {
    if (!hwnd_ || !renderer_.BeginDraw()) return;

    if (!renderer_.IsDrawingToDC()) {
        double nowSec = HighResTimeSeconds();
        float outerViewH = std::max(0.0f, resultsViewport_.bottom - resultsViewport_.top);
        float maxOuterScroll = std::max(0.0f, resultsContentHeight_ - outerViewH);
        if (resultsScroller_.Step(nowSec, maxOuterScroll)) {
            resultsScrollY_ = resultsScroller_.current;
        }
        for (auto& c : cards_) {
            float innerViewH = std::max(0.0f, c.textViewportBounds.bottom - c.textViewportBounds.top);
            float maxInner = std::max(0.0f, c.textHeightDip - innerViewH);
            if (c.innerScroller.Step(nowSec, maxInner)) {
                c.innerScrollY = c.innerScroller.current;
            }
        }
    }

    uint64_t now = TickMs();
    bool animEnabled = IsClientAnimationEnabled();
    float sweepPhase = static_cast<float>((now % 1250ULL)) / 1250.0f;
    D2D1_COLOR_F sweepPeak = palette_.dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f) : palette_.ink;

    RECT cli{};
    GetClientRect(hwnd_, &cli);
    float scale = GetWindowDpiScale(hwnd_);
    float winH = static_cast<float>(cli.bottom - cli.top) / scale;

    renderer_.Clear(palette_.translationSurface);
    if (!hasDwmBorder_) {
        renderer_.StrokeRounded(D2D1::RectF(0.0f, 0.0f, kWindowWidthDip, winH),
                                0.0f, palette_.translationOutline, 1.0f);
    }

    auto drawPanelIconBtn = [&](const D2D1_RECT_F& rc, int svgId, float iconSz,
                                HitZone zone, int cardIdx, bool enabled, bool prominent) {
        bool hov = enabled && (hoveredZone_ == zone && hoveredCardIndex_ == cardIdx);
        bool prs = hov && (pressedZone_ == zone && pressedCardIndex_ == cardIdx);

        if (prominent) {
            renderer_.FillRounded(rc, kBtnRadiusDip, palette_.translationAccent);
            if (prs) {
                renderer_.FillRounded(rc, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f));
            } else if (hov) {
                renderer_.FillRounded(rc, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f));
            }
        } else if (prs) {
            renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.14f));
        } else if (hov) {
            renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.075f));
        }

        D2D1_COLOR_F iconColor = prominent
                                     ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f)
                                     : (enabled ? palette_.ink : WithAlpha(palette_.ink, 0.42f));
        float cx = (rc.left + rc.right) * 0.5f;
        float cy = (rc.top + rc.bottom) * 0.5f;
        float half = iconSz * 0.5f;
        renderer_.DrawSvg(svgId,
                          D2D1::RectF(cx - half, cy - half, cx + half, cy + half),
                          iconColor, 1.25f);
    };

    // 1. Header bar: "翻译" + Pin / Settings / Close
    renderer_.DrawTextStr(L"翻译",
                          D2D1::RectF(kOuterPadDip, kOuterPadDip,
                                      pinBtnBounds_.left - 8.0f, kOuterPadDip + kHeaderRowHeightDip),
                          14.0f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    drawPanelIconBtn(pinBtnBounds_, IDR_SVG_PIN, 14.0f, HitZone::PinBtn, -1, true, pinned_);
    drawPanelIconBtn(settingsBtnBounds_, IDR_SVG_SETTINGS, 14.0f, HitZone::SettingsBtn, -1, true, false);
    drawPanelIconBtn(closeBtnBounds_, IDR_SVG_X, 16.0f, HitZone::CloseBtn, -1, true, false);

    // 2. Source card (borderless when unfocused; 50% accent focus ring when focused)
    renderer_.FillRounded(sourceCardBounds_, kCardRadiusDip, palette_.translationCard);
    if (richEditFocused_ && !loadingInput_) {
        renderer_.StrokeRounded(sourceCardBounds_, kCardRadiusDip, palette_.translationFocus, 1.0f);
    }

    if (loadingInput_) {
        D2D1_RECT_F sweepRc = D2D1::RectF(editorBounds_.left + 3.0f, editorBounds_.top + 1.0f,
                                          editorBounds_.right - 3.0f, editorBounds_.bottom);
        if (animEnabled) {
            renderer_.DrawSweepText(L"正在识别文字", sweepRc, 15.0f, palette_.muted, sweepPeak, sweepPhase);
        } else {
            renderer_.DrawTextStr(L"正在识别文字", sweepRc, 15.0f, palette_.muted,
                                  DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
                                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }

    bool speakingSource = (activeSpeechSlot_ == "source");
    drawPanelIconBtn(srcSpeakBtnBounds_,
                     speakingSource ? IDR_SVG_SQUARE : IDR_SVG_VOLUME_2,
                     14.0f, HitZone::SrcSpeakBtn, -1, hasSourceText_ && !loadingInput_, false);
    drawPanelIconBtn(srcCopyBtnBounds_,
                     sourceCopied_ ? IDR_SVG_CHECK : IDR_SVG_COPY,
                     14.0f, HitZone::SrcCopyBtn, -1, hasSourceText_ && !loadingInput_, false);
    drawPanelIconBtn(srcPasteBtnBounds_,
                     IDR_SVG_CLIPBOARD_PASTE,
                     14.0f, HitZone::SrcPasteBtn, -1, !loadingInput_, false);

    // Primary "翻译" button (enabled even when editor is empty so clicking translates clipboard!)
    bool canTranslate = !loadingInput_ && (pendingProviderCount_ == 0) && !cards_.empty();
    bool trHov = canTranslate && (hoveredZone_ == HitZone::TranslateBtn);
    bool trPrs = trHov && (pressedZone_ == HitZone::TranslateBtn);
    if (canTranslate) {
        renderer_.FillRounded(translateBtnBounds_, kBtnRadiusDip, palette_.translationAccent);
        if (trPrs) {
            renderer_.FillRounded(translateBtnBounds_, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f));
        } else if (trHov) {
            renderer_.FillRounded(translateBtnBounds_, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f));
        }
    } else {
        renderer_.FillRounded(translateBtnBounds_, kBtnRadiusDip, palette_.buttonFill);
    }
    D2D1_COLOR_F trTextCol = canTranslate ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f)
                                          : WithAlpha(palette_.ink, 0.42f);
    renderer_.DrawTextStr(L"翻译", translateBtnBounds_, 13.0f, trTextCol,
                          DWRITE_FONT_WEIGHT_SEMI_BOLD,
                          DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    // 3. Plain Notice text (no card border)
    if (noticeBounds_.bottom > noticeBounds_.top && !noticeText_.empty()) {
        renderer_.DrawTextStr(noticeText_, noticeBounds_, 12.0f, palette_.muted,
                              DWRITE_FONT_WEIGHT_NORMAL,
                              DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                              false, true);
    }

    // 4. Empty clipboard hint card (borderless)
    if (clipboardHintBounds_.bottom > clipboardHintBounds_.top) {
        renderer_.FillRounded(clipboardHintBounds_, kCardRadiusDip, palette_.translationCard);
        float cy = (clipboardHintBounds_.top + clipboardHintBounds_.bottom) * 0.5f;
        D2D1_RECT_F bulbRc = D2D1::RectF(clipboardHintBounds_.left + 10.0f, cy - 6.5f,
                                         clipboardHintBounds_.left + 23.0f, cy + 6.5f);
        renderer_.DrawSvg(IDR_SVG_LIGHTBULB, bulbRc, palette_.ink, 1.25f);
        renderer_.DrawTextStr(L"剪贴板中没有可翻译的文字",
                              D2D1::RectF(bulbRc.right + 8.0f, clipboardHintBounds_.top,
                                          clipboardHintBounds_.right - 10.0f, clipboardHintBounds_.bottom),
                              13.0f, palette_.ink);
    }

    // 5. Disabled-services card (borderless + flat PanelButton "打开设置")
    if (disabledCardBounds_.bottom > disabledCardBounds_.top) {
        renderer_.FillRounded(disabledCardBounds_, kCardRadiusDip, palette_.translationCard);
        renderer_.DrawTextStr(L"请先开启翻译服务",
                              D2D1::RectF(disabledCardBounds_.left + 10.0f, disabledCardBounds_.top,
                                          openSettingsBtnBounds_.left - 8.0f, disabledCardBounds_.bottom),
                              13.0f, palette_.muted);

        bool ctaHov = (hoveredZone_ == HitZone::OpenSettingsCta);
        bool ctaPrs = ctaHov && (pressedZone_ == HitZone::OpenSettingsCta);
        if (ctaPrs) {
            renderer_.FillRounded(openSettingsBtnBounds_, kBtnRadiusDip, WithAlpha(palette_.ink, 0.14f));
        } else if (ctaHov) {
            renderer_.FillRounded(openSettingsBtnBounds_, kBtnRadiusDip, WithAlpha(palette_.ink, 0.075f));
        }
        renderer_.DrawTextStr(L"打开设置", openSettingsBtnBounds_, 12.0f, palette_.ink,
                              DWRITE_FONT_WEIGHT_MEDIUM,
                              DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    // 6. Resident Service Result Cards (borderless, accent icon, 1px divider, per-card scroll)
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

            D2D1_RECT_F hRc = shiftRect(card.headerBounds);
            bool headerHov = hasSourceText_ &&
                             (hoveredZone_ == HitZone::CardHeader && hoveredCardIndex_ == static_cast<int>(i));
            bool headerPrs = headerHov &&
                             (pressedZone_ == HitZone::CardHeader && pressedCardIndex_ == static_cast<int>(i));
            if (headerPrs) {
                renderer_.FillRounded(hRc, kCardRadiusDip, WithAlpha(palette_.ink, 0.14f));
            } else if (headerHov) {
                renderer_.FillRounded(hRc, kCardRadiusDip, WithAlpha(palette_.ink, 0.075f));
            }

            float hMidY = (hRc.top + hRc.bottom) * 0.5f;
            D2D1_RECT_F supIconRc = D2D1::RectF(hRc.left + 10.0f, hMidY - 7.0f,
                                                hRc.left + 24.0f, hMidY + 7.0f);
            renderer_.DrawSvg(card.supplier.IconResourceId(), supIconRc, palette_.translationAccent, 1.25f);

            std::wstring supTitle = ToWide(card.supplier.DisplayName());
            renderer_.DrawTextStr(supTitle,
                                  D2D1::RectF(supIconRc.right + 8.0f, hRc.top,
                                              hRc.right - 30.0f, hRc.bottom),
                                  14.0f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                  true, false);

            bool showsOutput = card.expanded && hasSourceText_;
            D2D1_RECT_F chevRc = D2D1::RectF(hRc.right - 23.0f, hMidY - 6.5f,
                                             hRc.right - 10.0f, hMidY + 6.5f);
            renderer_.DrawSvg(showsOutput ? IDR_SVG_CHEVRON_DOWN : IDR_SVG_CHEVRON_RIGHT,
                              chevRc, palette_.muted, 1.25f);

            if (showsOutput) {
                float divY = std::round(hRc.bottom) + 0.5f;
                renderer_.DrawLine(cRc.left + 10.0f, divY, cRc.right - 10.0f, divY, palette_.line, 1.0f);

                D2D1_RECT_F tvRc = shiftRect(card.textViewportBounds);
                if (card.status == CardStatus::Idle) {
                    renderer_.DrawTextStr(L"按 Enter 翻译", tvRc, 14.0f, palette_.muted,
                                          DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
                                          DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                } else if (card.status == CardStatus::Translating) {
                    if (animEnabled) {
                        renderer_.DrawSweepText(L"正在翻译", tvRc, 14.0f, palette_.muted, sweepPeak, sweepPhase);
                    } else {
                        renderer_.DrawTextStr(L"正在翻译", tvRc, 14.0f, palette_.muted,
                                              DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
                                              DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    }
                } else if (card.textLayout) {
                    renderer_.PushAxisAlignedClip(tvRc);
                    float drawTextY = tvRc.top - card.innerScrollY;
                    const std::wstring& dispText = CardDisplayText(card);

                    if (card.selAnchor != card.selCaret && !dispText.empty()) {
                        UINT32 selStart = static_cast<UINT32>(std::min(card.selAnchor, card.selCaret));
                        UINT32 selLen = static_cast<UINT32>(std::max(card.selAnchor, card.selCaret) - selStart);
                        UINT32 actualCount = 0;
                        card.textLayout->HitTestTextRange(selStart, selLen, tvRc.left, drawTextY,
                                                          nullptr, 0, &actualCount);
                        if (actualCount > 0) {
                            std::vector<DWRITE_HIT_TEST_METRICS> hits(actualCount);
                            if (SUCCEEDED(card.textLayout->HitTestTextRange(
                                    selStart, selLen, tvRc.left, drawTextY,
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

                    renderer_.DrawTextLayout(card.textLayout.Get(), tvRc.left, drawTextY, palette_.ink);

                    float viewH = tvRc.bottom - tvRc.top;
                    if (card.textHeightDip > viewH + 1.0f && now < card.innerScrollbarUntilTick) {
                        float rem = static_cast<float>(card.innerScrollbarUntilTick - now);
                        float alpha = std::clamp(rem / 220.0f, 0.0f, 1.0f);
                        D2D1_RECT_F sbRc{tvRc.left, tvRc.top, cRc.right - 1.0f, tvRc.bottom};
                        renderer_.DrawOverlayScrollbar(sbRc, card.textHeightDip, card.innerScrollY, alpha, palette_);
                    }
                    renderer_.PopAxisAlignedClip();

                    if (card.status == CardStatus::Translated) {
                        D2D1_RECT_F spRc = shiftRect(card.speakBtnBounds);
                        D2D1_RECT_F cpRc = shiftRect(card.copyBtnBounds);
                        std::string slotId = "card:" + card.supplier.id;
                        bool speakingCard = (activeSpeechSlot_ == slotId);

                        drawPanelIconBtn(spRc,
                                         speakingCard ? IDR_SVG_SQUARE : IDR_SVG_VOLUME_2,
                                         14.0f, HitZone::CardSpeakBtn, static_cast<int>(i), true, false);
                        drawPanelIconBtn(cpRc,
                                         card.copied ? IDR_SVG_CHECK : IDR_SVG_COPY,
                                         14.0f, HitZone::CardCopyBtn, static_cast<int>(i), true, false);
                    }
                }
            }
        }

        if (resultsContentHeight_ > (resultsViewport_.bottom - resultsViewport_.top) + 1.0f &&
            now < scrollbarVisibleUntilTick_) {
            float rem = static_cast<float>(scrollbarVisibleUntilTick_ - now);
            float alpha = std::clamp(rem / 220.0f, 0.0f, 1.0f);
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
    const std::wstring& dispText = CardDisplayText(card);
    if (dispText.empty()) return 0;

    float offsetY = resultsViewport_.top - resultsScrollY_;
    float localX = dipX - card.textViewportBounds.left;
    float localY = dipY - (card.textViewportBounds.top + offsetY) + card.innerScrollY;
    BOOL trailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS hm{};
    if (FAILED(card.textLayout->HitTestPoint(localX, localY, &trailing, &inside, &hm))) {
        return 0;
    }
    size_t idx = hm.textPosition + (trailing ? hm.length : 0);
    return std::min(idx, dispText.size());
}

bool TranslationWindow::CopySelectedResultText() const {
    for (const auto& card : cards_) {
        const std::wstring& dispText = CardDisplayText(card);
        if (card.selAnchor != card.selCaret && !dispText.empty()) {
            size_t s = std::min(card.selAnchor, card.selCaret);
            size_t e = std::max(card.selAnchor, card.selCaret);
            if (s < dispText.size()) {
                e = std::min(e, dispText.size());
                WriteClipboardText(hwnd_, std::wstring_view(dispText).substr(s, e - s));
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
        tip = pinned_ ? L"取消置顶" : L"置顶浮窗";
    } else if (ContainsPoint(settingsBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::SettingsBtn;
        tip = L"设置";
    } else if (ContainsPoint(closeBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::CloseBtn;
        tip = L"关闭";
    } else if (ContainsPoint(headerBounds_, dipX, dipY)) {
        nextZone = HitZone::HeaderDrag;
    } else if (ContainsPoint(srcSpeakBtnBounds_, dipX, dipY)) {
        if (hasSourceText_ && !loadingInput_) {
            nextZone = HitZone::SrcSpeakBtn;
            tip = (activeSpeechSlot_ == "source") ? L"停止朗读原文" : L"朗读原文";
        }
    } else if (ContainsPoint(srcCopyBtnBounds_, dipX, dipY)) {
        if (hasSourceText_ && !loadingInput_) {
            nextZone = HitZone::SrcCopyBtn;
            tip = sourceCopied_ ? L"已复制" : L"复制原文";
        }
    } else if (ContainsPoint(srcPasteBtnBounds_, dipX, dipY)) {
        if (!loadingInput_) {
            nextZone = HitZone::SrcPasteBtn;
            tip = L"翻译剪贴板";
        }
    } else if (ContainsPoint(translateBtnBounds_, dipX, dipY)) {
        if (!loadingInput_ && pendingProviderCount_ == 0 && !cards_.empty()) {
            nextZone = HitZone::TranslateBtn;
            tip = L"翻译（Enter）";
        }
    } else if (cards_.empty() && ContainsPoint(openSettingsBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::OpenSettingsCta;
    } else if (!cards_.empty() && ContainsPoint(resultsViewport_, dipX, dipY)) {
        float offsetY = resultsViewport_.top - resultsScrollY_;
        float contentY = dipY - offsetY;
        for (size_t i = 0; i < cards_.size(); ++i) {
            const auto& card = cards_[i];
            if (!ContainsPoint(card.cardBounds, dipX, contentY)) continue;

            if (ContainsPoint(card.headerBounds, dipX, contentY)) {
                if (hasSourceText_ && !loadingInput_) {
                    nextZone = HitZone::CardHeader;
                    nextCard = static_cast<int>(i);
                }
            } else if (card.expanded && hasSourceText_) {
                if (card.status == CardStatus::Translated && ContainsPoint(card.speakBtnBounds, dipX, contentY)) {
                    nextZone = HitZone::CardSpeakBtn;
                    nextCard = static_cast<int>(i);
                    tip = (activeSpeechSlot_ == "card:" + card.supplier.id) ? L"停止朗读译文" : L"朗读译文";
                } else if (card.status == CardStatus::Translated && ContainsPoint(card.copyBtnBounds, dipX, contentY)) {
                    nextZone = HitZone::CardCopyBtn;
                    nextCard = static_cast<int>(i);
                    tip = card.copied ? L"已复制" : L"复制译文";
                } else if ((card.status == CardStatus::Translated || card.status == CardStatus::Failed) &&
                           ContainsPoint(card.textViewportBounds, dipX, contentY)) {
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

    for (size_t i = 0; i < cards_.size(); ++i) {
        if (!(hoveredZone_ == HitZone::CardText && hoveredCardIndex_ == static_cast<int>(i) && shiftHeld)) {
            cards_[i].selAnchor = cards_[i].selCaret = 0;
        }
    }

    if (hoveredZone_ == HitZone::CardText && hoveredCardIndex_ >= 0 &&
        hoveredCardIndex_ < static_cast<int>(cards_.size())) {
        SetFocus(hwnd_);
        auto& card = cards_[static_cast<size_t>(hoveredCardIndex_)];
        const std::wstring& dispText = CardDisplayText(card);
        if (doubleClick) {
            card.selAnchor = 0;
            card.selCaret = dispText.size();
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
    if (pressedZone_ != HitZone::None) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    SetCapture(hwnd_);
}

void TranslationWindow::OnMouseMove(float dipX, float dipY, bool leftDown) {
    if (selectingCardIndex_ >= 0 && selectingCardIndex_ < static_cast<int>(cards_.size()) && leftDown) {
        auto& card = cards_[static_cast<size_t>(selectingCardIndex_)];
        float offsetY = resultsViewport_.top - resultsScrollY_;
        float tvTop = card.textViewportBounds.top + offsetY;
        float tvBottom = card.textViewportBounds.bottom + offsetY;
        float tvH = tvBottom - tvTop;
        float maxInner = std::max(0.0f, card.textHeightDip - tvH);
        if (maxInner > 0.0f) {
            if (dipY < tvTop) {
                card.innerScrollY = std::clamp(card.innerScrollY - (tvTop - dipY) * 0.5f, 0.0f, maxInner);
                card.innerScrollbarUntilTick = TickMs() + 820;
                UpdateAnimationTimer();
            } else if (dipY > tvBottom) {
                card.innerScrollY = std::clamp(card.innerScrollY + (dipY - tvBottom) * 0.5f, 0.0f, maxInner);
                card.innerScrollbarUntilTick = TickMs() + 820;
                UpdateAnimationTimer();
            }
        }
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
    InvalidateRect(hwnd_, nullptr, FALSE);

    switch (clicked) {
        case HitZone::PinBtn:
            SetPinned(!pinned_);
            break;
        case HitZone::SettingsBtn:
        case HitZone::OpenSettingsCta:
            OpenSettingsAndDismiss();
            break;
        case HitZone::CloseBtn:
            Dismiss();
            break;
        case HitZone::SrcSpeakBtn: {
            if (!loadingInput_ && hasSourceText_) {
                Preferences prefs = getPreferences_ ? getPreferences_() : Preferences::CreateDefault();
                SpeakText("source", GetSourceWideText(), prefs.source);
            }
            break;
        }
        case HitZone::SrcCopyBtn: {
            if (!loadingInput_ && hasSourceText_) {
                std::wstring src = GetSourceWideText();
                if (!src.empty()) {
                    if (WriteClipboardText(hwnd_, src)) {
                        sourceCopied_ = true;
                        SetNotice(L"");
                        InvalidateRect(hwnd_, nullptr, FALSE);
                    } else {
                        SetNotice(L"无法写入剪贴板，请重试。");
                    }
                }
            }
            break;
        }
        case HitZone::SrcPasteBtn:
            TranslateClipboard();
            break;
        case HitZone::TranslateBtn:
            if (!loadingInput_ && pendingProviderCount_ == 0 && !cards_.empty()) {
                if (!hasSourceText_) {
                    TranslateClipboard();
                } else {
                    SubmitTranslation();
                }
            }
            break;
        case HitZone::CardHeader:
            if (hasSourceText_ && !loadingInput_ &&
                cardIdx >= 0 && cardIdx < static_cast<int>(cards_.size())) {
                auto& card = cards_[static_cast<size_t>(cardIdx)];
                card.expanded = !card.expanded;
                if (!card.expanded && activeSpeechSlot_ == ("card:" + card.supplier.id)) {
                    StopSpeech();
                }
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
                    if (WriteClipboardText(hwnd_, card.translatedText)) {
                        card.copied = true;
                        SetNotice(L"");
                        InvalidateRect(hwnd_, nullptr, FALSE);
                    } else {
                        SetNotice(L"无法写入剪贴板，请重试。");
                    }
                }
            }
            break;
        default:
            break;
    }
}

bool TranslationWindow::OnMouseWheel(int delta, float dipX, float dipY) {
    // 1. Scroll hovered card's inner text viewport first; chain to outer scroll at top/bottom boundary.
    if (!cards_.empty() && ContainsPoint(resultsViewport_, dipX, dipY)) {
        float offsetY = resultsViewport_.top - resultsScrollY_;
        float contentY = dipY - offsetY;
        for (auto& card : cards_) {
            if (!card.expanded || !hasSourceText_) continue;
            if (!ContainsPoint(card.textViewportBounds, dipX, contentY)) continue;

            float viewH = card.textViewportBounds.bottom - card.textViewportBounds.top;
            float maxInner = std::max(0.0f, card.textHeightDip - viewH);
            if (maxInner > 0.5f) {
                float basisY = card.innerScroller.animating ? card.innerScroller.target : card.innerScrollY;
                bool canScrollInner = (delta > 0) ? (basisY > 0.1f)
                                                  : (basisY < maxInner - 0.1f);
                if (canScrollInner && card.innerScroller.OnWheel(delta, 24.0f, viewH, maxInner)) {
                    card.innerScrollY = card.innerScroller.current;
                    card.innerScrollbarUntilTick = TickMs() + 860;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    UpdateAnimationTimer();
                    return true;
                }
            }
            break;
        }
    }

    // 2. Outer results viewport scroll
    float viewH = resultsViewport_.bottom - resultsViewport_.top;
    if (resultsContentHeight_ <= viewH + 1.0f) return false;

    float maxScroll = std::max(0.0f, resultsContentHeight_ - viewH);
    if (resultsScroller_.OnWheel(delta, 26.0f, viewH, maxScroll)) {
        resultsScrollY_ = resultsScroller_.current;
        scrollbarVisibleUntilTick_ = TickMs() + 860;
        RefreshHoverAtCursor();
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
        return true;
    }
    return false;
}

void TranslationWindow::RefreshHoverAtCursor() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    POINT pt{};
    if (!GetCursorPos(&pt) || !ScreenToClient(hwnd_, &pt)) return;
    RECT cli{};
    GetClientRect(hwnd_, &cli);
    if (!PtInRect(&cli, pt)) return;
    float scale = GetWindowDpiScale(hwnd_);
    UpdateHover(static_cast<float>(pt.x) / scale, static_cast<float>(pt.y) / scale);
}

bool TranslationWindow::HandleKeyShortcut(UINT vk, bool ctrl, bool shift, bool alt) {
    if (!ctrl && !shift && !alt && vk == VK_ESCAPE) {
        Dismiss();
        return true;
    }
    if (ctrl && !shift && !alt) {
        switch (vk) {
            case 'W':
                Dismiss();
                return true;
            case 'H':
                if (onHideAllWindows_) onHideAllWindows_();
                else Dismiss();
                return true;
            case 'Q':
                if (onQuitApp_) onQuitApp_();
                return true;
            case VK_OEM_COMMA:
                OpenSettingsAndDismiss();
                return true;
            case VK_RETURN:
                SubmitTranslation();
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

        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            POINT ptScreen{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT richScreenRc{};
            GetWindowRect(hwnd, &richScreenRc);
            bool cursorInRich = PtInRect(&richScreenRc, ptScreen) != FALSE;
            if ((!cursorInRich || !CanRichEditScrollVertically(hwnd, delta)) && self->hwnd_) {
                POINT pt = ptScreen;
                ScreenToClient(self->hwnd_, &pt);
                float scale = GetWindowDpiScale(self->hwnd_);
                if (self->OnMouseWheel(delta, static_cast<float>(pt.x) / scale,
                                       static_cast<float>(pt.y) / scale)) {
                    return 0;
                }
            }
            break;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (self->loadingInput_) {
                self->HandleKeyShortcut(static_cast<UINT>(wParam), ctrl, shift, alt);
                return 0;
            }
            if (!self->imeComposing_) {
                if (wParam == VK_RETURN && !shift && !alt) {
                    if (ctrl || self->hasSourceText_) {
                        self->swallowNextReturnChar_ = true;
                        self->SubmitTranslation();
                        return 0;
                    }
                }
                if (self->HandleKeyShortcut(static_cast<UINT>(wParam), ctrl, shift, alt)) {
                    return 0;
                }
            }
            break;
        }

        case WM_CHAR: {
            if (self->loadingInput_) return 0;
            if ((wParam == L'\r' || wParam == L'\n') && self->swallowNextReturnChar_) {
                self->swallowNextReturnChar_ = false;
                return 0;
            }
            self->swallowNextReturnChar_ = false;
            if (wParam == VK_ESCAPE) {
                return 0;
            }
            if ((GetKeyState(VK_CONTROL) & 0x8000) != 0 &&
                (wParam == 0x17 || wParam == 0x08 || wParam == 0x11 || wParam == 0x0A)) {
                if (wParam != VK_BACK || (GetKeyState('H') & 0x8000) != 0) {
                    return 0;
                }
            }
            break;
        }

        case WM_PAINT:
        case WM_PRINTCLIENT: {
            LRESULT res = DefSubclassProc(hwnd, msg, wParam, lParam);
            if (!self->loadingInput_ && !self->imeComposing_ && GetWindowTextLengthW(hwnd) == 0) {
                HDC hdc = (msg == WM_PRINTCLIENT) ? reinterpret_cast<HDC>(wParam) : GetDC(hwnd);
                if (hdc) {
                    int saved = SaveDC(hdc);
                    SetBkMode(hdc, TRANSPARENT);
                    SetTextColor(hdc, self->palette_.mutedRef);
                    if (self->richFont_) SelectObject(hdc, self->richFont_);
                    float scale = GetWindowDpiScale(self->hwnd_ ? self->hwnd_ : hwnd);
                    int padX = std::max(1, static_cast<int>(std::lround(3.0f * scale)));
                    int padY = std::max(1, static_cast<int>(std::lround(1.0f * scale)));
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    rc.left += padX;
                    rc.top += padY;
                    rc.right -= padX;
                    const wchar_t* ph = self->inputError_.empty()
                                            ? L"输入或粘贴文字"
                                            : self->inputError_.c_str();
                    DrawTextW(hdc, ph, -1, &rc,
                              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
                    RestoreDC(hdc, saved);
                    if (msg != WM_PRINTCLIENT) {
                        ReleaseDC(hwnd, hdc);
                    }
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
        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            if (hdc) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                HBRUSH br = CreateSolidBrush(ToColorRef(self->palette_.translationSurface));
                FillRect(hdc, &rc, br);
                DeleteObject(br);
            }
            return 1;
        }

        case WM_SIZE: {
            float dpi = static_cast<float>(GetDpiForWindow(hwnd));
            self->renderer_.Resize(LOWORD(lParam), HIWORD(lParam), dpi);
            return 0;
        }

        case WM_MOVING:
        case WM_EXITSIZEMOVE:
            self->KeepOnScreen();
            break;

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
            self->MeasureRichEditIntrinsicHeight();
            self->RecalculateLayoutAndResize();
            return 0;
        }

        case WM_SETTINGCHANGE: {
            ThemePalette::InvalidateCache();
            ThemePalette latest = ThemePalette::Detect();
            if (latest.dark != self->palette_.dark) {
                self->palette_ = latest;
                self->ApplyThemeAndFonts();
            }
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

        case WM_PRINTCLIENT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            if (hdc) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                float dpi = static_cast<float>(std::max(96u, GetDpiForWindow(hwnd)));
                if (self->renderer_.BeginDrawDC(hdc, rc, dpi, false)) {
                    self->Render();
                    self->renderer_.EndDrawDC();
                }
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerAnimId) {
                double nowSec = HighResTimeSeconds();
                float outerViewH = std::max(0.0f, self->resultsViewport_.bottom - self->resultsViewport_.top);
                float maxOuterScroll = std::max(0.0f, self->resultsContentHeight_ - outerViewH);
                bool outerMoved = self->resultsScroller_.Step(nowSec, maxOuterScroll);
                if (outerMoved) {
                    self->resultsScrollY_ = self->resultsScroller_.current;
                    self->RefreshHoverAtCursor();
                }
                for (auto& c : self->cards_) {
                    float innerViewH = std::max(0.0f, c.textViewportBounds.bottom - c.textViewportBounds.top);
                    float maxInner = std::max(0.0f, c.textHeightDip - innerViewH);
                    if (c.innerScroller.Step(nowSec, maxInner)) {
                        c.innerScrollY = c.innerScroller.current;
                    }
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                self->UpdateAnimationTimer();
                return 0;
            }
            if (wParam == kTimerSpeechPollId) {
                self->OnSpeechEvent();
                return 0;
            }
            break;

        case WM_COMMAND: {
            if (reinterpret_cast<HWND>(lParam) == self->richEdit_ &&
                HIWORD(wParam) == EN_CHANGE && !self->suppressRichNotify_) {
                self->OnSourceTextEdited();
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
                if (std::fabs(clamped - self->richIntrinsicHeightDip_) > 1.0f) {
                    self->richIntrinsicHeightDip_ = clamped;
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

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (ctrl && !shift && !alt && wParam == 'C') {
                if (self->CopySelectedResultText()) return 0;
            }
            if (self->HandleKeyShortcut(static_cast<UINT>(wParam), ctrl, shift, alt)) {
                return 0;
            }
            break;
        }

        case WM_NCACTIVATE:
            if (wParam == FALSE) {
                return TRUE;
            }
            break;

        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE) {
                self->tookFocus_ = true;
                self->hasDwmBorder_ = SetDwmWindowBorderColor(hwnd, self->palette_.translationOutline);
            } else {
                // Suppress Windows 11 DWM inactive 1px border ring when pinned and unfocused.
                ClearDwmWindowBorder(hwnd);
                if (self->tookFocus_ && !self->pinned_ && self->IsVisible()) {
                    PostMessageW(hwnd, WM_APP_CHECK_DEACTIVATE, static_cast<WPARAM>(self->presentSeq_), 0);
                }
            }
            break;

        case WM_APP_CHECK_DEACTIVATE: {
            if (wParam == static_cast<WPARAM>(self->presentSeq_) &&
                self->tookFocus_ && !self->pinned_ && self->IsVisible()) {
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
                if (self->pendingProviderCount_ > 0) --self->pendingProviderCount_;
                for (auto& card : self->cards_) {
                    if (card.supplier.id == payload->supplierId) {
                        card.copied = false;
                        card.innerScrollY = 0.0f;
                        card.innerScroller.Reset(0.0f);
                        card.selAnchor = card.selCaret = 0;
                        card.targetLangCode = std::move(payload->targetLangCode);
                        if (!payload->translatedText.empty()) {
                            card.status = CardStatus::Translated;
                            card.translatedText = std::move(payload->translatedText);
                            card.errorText.clear();
                        } else {
                            card.status = CardStatus::Failed;
                            card.translatedText.clear();
                            card.errorText = payload->errorText.empty()
                                                 ? L"服务未返回译文。"
                                                 : std::move(payload->errorText);
                        }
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
