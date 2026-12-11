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
constexpr float kHeaderHeightDip    = 36.0f;
constexpr float kCardRadiusDip      = 9.0f;
constexpr float kBtnRadiusDip       = 6.0f;
constexpr float kEditorMinHeightDip = 72.0f;
constexpr float kEditorMaxHeightDip = 176.0f;
constexpr float kMaxWinHeightDip    = 640.0f;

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
    float initScale = GetWindowDpiScale(nullptr);
    int initW = static_cast<int>(std::lround(kWindowWidthDip * initScale));
    int initH = static_cast<int>(std::lround(200.0f * initScale));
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

    ApplyDwmWindowFrame(hwnd_, palette_.dark, true);
    renderer_.Attach(hwnd_, false);
    tooltip_.Init(hwnd_);
    EnsureRichEdit();
    ApplyThemeAndFonts();
    SetPinned(false);
    return true;
}

void TranslationWindow::EnsureRichEdit() {
    if (!hwnd_ || (richEdit_ && IsWindow(richEdit_))) return;

    richEdit_ = CreateWindowExW(
        0,
        MSFTEDIT_CLASS,
        L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
        16, 48, 360, 72,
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

void TranslationWindow::RequestRichEditResize() {
    if (!richEdit_ || !IsWindow(richEdit_)) return;
    if (GetWindowTextLengthW(richEdit_) == 0) {
        richContentHeightDip_ = kEditorMinHeightDip;
        return;
    }
    // Ensure RichEdit formatting rect matches current editor width before requesting resize.
    float scale = GetWindowDpiScale(hwnd_);
    float editorWidthDip = kWindowWidthDip - (kOuterPadDip * 2.0f) - 24.0f;
    int pxW = std::max(40, static_cast<int>(std::lround(editorWidthDip * scale)));
    RECT curRc{};
    GetClientRect(richEdit_, &curRc);
    if ((curRc.right - curRc.left) != pxW) {
        SetWindowPos(richEdit_, nullptr, 0, 0, pxW, std::max(20, static_cast<int>(curRc.bottom - curRc.top)),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    SendMessageW(richEdit_, EM_REQUESTRESIZE, 0, 0);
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
    if (copy.empty()) {
        richContentHeightDip_ = kEditorMinHeightDip;
    } else {
        RequestRichEditResize();
    }
    InvalidateRect(richEdit_, nullptr, TRUE);
}

void TranslationWindow::SyncSupplierCards(bool resetExpansion) {
    Preferences prefs = getPreferences_ ? getPreferences_() : Preferences::CreateDefault();
    auto suppliers = prefs.EnabledTranslationSuppliers();
    if (suppliers.empty()) {
        cards_.clear();
        missingSuppliersHint_ = true;
        return;
    }

    missingSuppliersHint_ = false;
    std::vector<ResultCard> synced;
    synced.reserve(suppliers.size());

    for (const auto& sup : suppliers) {
        ResultCard next;
        next.supplier = sup;
        next.expanded = true;
        for (auto& existing : cards_) {
            if (existing.supplier.id == sup.id) {
                next = std::move(existing);
                next.supplier = sup;
                if (resetExpansion) next.expanded = true;
                break;
            }
        }
        synced.push_back(std::move(next));
    }
    cards_ = std::move(synced);
}

void TranslationWindow::ClearCardResults(bool resetExpansion) {
    isTranslating_ = false;
    for (auto& card : cards_) {
        card.loading = false;
        card.copied = false;
        card.translatedText.clear();
        card.errorText.clear();
        card.targetLangCode.clear();
        card.textLayout.Reset();
        card.textHeightDip = 0.0f;
        card.innerScrollY = 0.0f;
        card.innerScrollbarUntilTick = 0;
        card.selAnchor = card.selCaret = 0;
        if (resetExpansion) card.expanded = true;
    }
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
    RECT curWndRc{};
    GetWindowRect(hwnd_, &curWndRc);
    POINT monAnchor{curWndRc.left + 20, curWndRc.top + 20};
    RECT work = GetMonitorWorkArea(monAnchor);
    float workHeightDip = static_cast<float>(work.bottom - work.top) / scale;
    float maxTotalHeightDip = std::min(kMaxWinHeightDip, std::max(260.0f, workHeightDip - 48.0f));

    const float W = kWindowWidthDip;
    const float left = kOuterPadDip;
    const float right = W - kOuterPadDip;
    const float innerW = right - left;

    bool hasSource = !loadingInput_ && !TrimWide(GetSourceWideText()).empty();

    // Count active expanded cards (matching original TranslationWindow.xaml.cs UpdateContentHeights)
    int expandedCount = 0;
    for (const auto& card : cards_) {
        if (hasSource && card.expanded) ++expandedCount;
    }

    float dynamicEditorMax = std::max(kEditorMinHeightDip,
                                      std::min(kEditorMaxHeightDip, (workHeightDip - 48.0f) * 0.30f));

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
    float editorH = loadingInput_
        ? kEditorMinHeightDip
        : std::clamp(richContentHeightDip_, kEditorMinHeightDip, dynamicEditorMax);
    if (!loadingInput_ && GetWindowTextLengthW(richEdit_) == 0 && !inputError_.empty()) {
        D2D1_SIZE_F errSz = renderer_.MeasureText(inputError_, innerW - 20.0f, 15.0f,
                                                  DWRITE_FONT_WEIGHT_NORMAL, true, false);
        editorH = std::clamp(std::max(kEditorMinHeightDip, errSz.height + 8.0f),
                             kEditorMinHeightDip, dynamicEditorMax);
    }

    float actionBarH = 30.0f;
    float srcCardH = 8.0f + editorH + 6.0f + actionBarH + 7.0f;
    sourceCardBounds_ = D2D1::RectF(left, y, right, y + srcCardH);
    editorBounds_ = D2D1::RectF(left + 10.0f, y + 8.0f, right - 10.0f, y + 8.0f + editorH);

    float abTop = editorBounds_.bottom + 6.0f;
    float iconBtn = 26.0f;
    float abY = abTop + (actionBarH - iconBtn) * 0.5f;
    float ax = left + 7.0f;
    srcSpeakBtnBounds_ = D2D1::RectF(ax, abY, ax + iconBtn, abY + iconBtn);
    ax += iconBtn + 3.0f;
    srcCopyBtnBounds_ = D2D1::RectF(ax, abY, ax + iconBtn, abY + iconBtn);
    ax += iconBtn + 3.0f;
    srcPasteBtnBounds_ = D2D1::RectF(ax, abY, ax + iconBtn, abY + iconBtn);

    float trBtnW = 54.0f;
    float trBtnH = 26.0f;
    float trBtnY = abTop + (actionBarH - trBtnH) * 0.5f;
    translateBtnBounds_ = D2D1::RectF(right - 7.0f - trBtnW, trBtnY, right - 7.0f, trBtnY + trBtnH);

    y = sourceCardBounds_.bottom;

    // 3. Inline notice / clipboard hint / disabled-services card (matching original TranslationWindow.xaml)
    noticeBounds_ = D2D1::RectF(0, 0, 0, 0);
    clipboardHintBounds_ = D2D1::RectF(0, 0, 0, 0);
    disabledCardBounds_ = D2D1::RectF(0, 0, 0, 0);
    openSettingsBtnBounds_ = D2D1::RectF(0, 0, 0, 0);

    if (!inlineNotice_.empty()) {
        y += 8.0f;
        D2D1_SIZE_F nsz = renderer_.MeasureText(inlineNotice_, innerW - 4.0f, 12.0f,
                                                DWRITE_FONT_WEIGHT_NORMAL, true);
        float nh = std::max(18.0f, nsz.height + 2.0f);
        noticeBounds_ = D2D1::RectF(left + 2.0f, y, right - 2.0f, y + nh);
        y = noticeBounds_.bottom;
    }

    if (emptyClipboardHint_) {
        y += 8.0f;
        clipboardHintBounds_ = D2D1::RectF(left, y, right, y + 38.0f);
        y = clipboardHintBounds_.bottom;
    }

    // 4. Service result cards (with per-card text max height 220 single / 160 multi + card inner scroll)
    resultsContentHeight_ = 0.0f;
    if (!cards_.empty()) {
        y += 8.0f;
        float cy = 0.0f;
        float textMaxW = innerW - 20.0f;
        float perCardMaxTextH = (expandedCount > 1) ? 160.0f : 220.0f;

        for (size_t i = 0; i < cards_.size(); ++i) {
            auto& card = cards_[i];
            if (i > 0) cy += 8.0f;

            float cardTop = cy;
            float headerH = 34.0f;
            card.headerBounds = D2D1::RectF(left, cardTop, right, cardTop + headerH);
            card.textViewportBounds = D2D1::RectF(0, 0, 0, 0);
            card.speakBtnBounds = D2D1::RectF(0, 0, 0, 0);
            card.copyBtnBounds = D2D1::RectF(0, 0, 0, 0);

            bool showsOutput = card.expanded && hasSource;
            float bodyH = 0.0f;
            if (showsOutput) {
                float contentTop = cardTop + headerH + 9.0f; // 1px divider + 8px top margin
                if (card.loading) {
                    card.textLayout.Reset();
                    card.textHeightDip = 20.0f;
                    card.innerScrollY = 0.0f;
                    card.textViewportBounds = D2D1::RectF(left + 10.0f, contentTop,
                                                          right - 10.0f, contentTop + 20.0f);
                    bodyH = 9.0f + 20.0f + 8.0f;
                } else if (!card.translatedText.empty() || !card.errorText.empty()) {
                    const std::wstring& bodyStr = card.SelectableText();
                    card.textLayout = renderer_.CreateLayout(bodyStr, textMaxW, 20000.0f,
                                                             14.0f, DWRITE_FONT_WEIGHT_NORMAL, true);
                    DWRITE_TEXT_METRICS m{};
                    if (card.textLayout) card.textLayout->GetMetrics(&m);
                    card.textHeightDip = std::max(20.0f, std::ceil(m.height));
                    float viewH = std::min(card.textHeightDip, perCardMaxTextH);
                    float maxInner = std::max(0.0f, card.textHeightDip - viewH);
                    card.innerScrollY = std::clamp(card.innerScrollY, 0.0f, maxInner);

                    card.textViewportBounds = D2D1::RectF(left + 10.0f, contentTop,
                                                          right - 10.0f, contentTop + viewH);
                    if (!card.translatedText.empty()) {
                        float btnRowTop = card.textViewportBounds.bottom + 6.0f;
                        float cBtn = 26.0f;
                        card.speakBtnBounds = D2D1::RectF(left + 10.0f, btnRowTop,
                                                          left + 10.0f + cBtn, btnRowTop + cBtn);
                        card.copyBtnBounds = D2D1::RectF(left + 10.0f + cBtn + 3.0f, btnRowTop,
                                                         left + 10.0f + cBtn * 2.0f + 3.0f, btnRowTop + cBtn);
                        bodyH = 9.0f + viewH + 6.0f + cBtn + 8.0f;
                    } else {
                        bodyH = 9.0f + viewH + 8.0f;
                    }
                } else {
                    // Ready state ("按 Enter 翻译")
                    card.textLayout.Reset();
                    card.textHeightDip = 20.0f;
                    card.innerScrollY = 0.0f;
                    card.textViewportBounds = D2D1::RectF(left + 10.0f, contentTop,
                                                          right - 10.0f, contentTop + 20.0f);
                    bodyH = 9.0f + 20.0f + 8.0f;
                }
            }

            card.cardBounds = D2D1::RectF(left, cardTop, right, cardTop + headerH + bodyH);
            cy = card.cardBounds.bottom;
        }
        resultsContentHeight_ = cy;
    } else if (missingSuppliersHint_) {
        y += 8.0f;
        disabledCardBounds_ = D2D1::RectF(left, y, right, y + 36.0f);
        openSettingsBtnBounds_ = D2D1::RectF(right - 76.0f, y + 5.0f, right - 10.0f, y + 31.0f);
        y = disabledCardBounds_.bottom;
    }

    float desiredResultsViewportH = resultsContentHeight_;
    float baseHeightWithoutResults = y + kOuterPadDip;
    if (resultsContentHeight_ > 0.0f) {
        float availForResults = std::max(72.0f, maxTotalHeightDip - baseHeightWithoutResults);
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
    currentTotalHeightDip_ = static_cast<float>(targetPxH) / scale;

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

    ++presentSeq_;
    tookFocus_ = false;
    SetPinned(false);

    ThemePalette latestPalette = ThemePalette::Detect();
    if (latestPalette.dark != palette_.dark) {
        palette_ = latestPalette;
        ApplyThemeAndFonts();
    }

    CancelActiveRequests();
    StopSpeech();
    loadingInput_ = false;
    inputError_.clear();
    emptyClipboardHint_ = false;
    inlineNotice_.clear();
    sourceCopied_ = false;
    resultsScrollY_ = 0.0f;

    SyncTargetMonitorDpi(anchorPt);

    std::wstring wideText = HasNonWhitespace(initialText) ? ToWide(initialText) : std::wstring{};
    bool shouldTranslate = autoTranslate && !TrimWide(wideText).empty();

    if (wideText.empty() && checkClipboardFallback) {
        std::wstring clip;
        if (ReadClipboardText(hwnd_, clip) && !TrimWide(clip).empty()) {
            wideText = std::move(clip);
            shouldTranslate = true;
        } else {
            emptyClipboardHint_ = true;
        }
    }

    cards_.clear();
    SyncSupplierCards(true);
    SetSourceWideText(wideText, false);
    RecalculateLayoutAndResize();
    PositionForShow(anchorPt);

    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    if (GetForegroundWindow() == hwnd_) {
        tookFocus_ = true;
    }
    if (richEdit_ && IsWindow(richEdit_)) {
        SetFocus(richEdit_);
    }

    if (shouldTranslate) {
        SubmitTranslation();
    }
}

int TranslationWindow::BeginLoadingInput(std::optional<POINT> anchorPt) {
    if (!EnsureWindow()) return 0;

    ++presentSeq_;
    tookFocus_ = false;
    SetPinned(false);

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
    emptyClipboardHint_ = false;
    inlineNotice_.clear();
    sourceCopied_ = false;
    resultsScrollY_ = 0.0f;

    SyncTargetMonitorDpi(anchorPt);
    cards_.clear();
    SyncSupplierCards(true);
    SetSourceWideText(L"", false);

    RecalculateLayoutAndResize();
    PositionForShow(anchorPt);

    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    if (GetForegroundWindow() == hwnd_) {
        tookFocus_ = true;
    }
    UpdateAnimationTimer();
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
    std::wstring wide = HasNonWhitespace(recognizedText) ? ToWide(recognizedText) : std::wstring{};
    SetSourceWideText(wide, false);
    RecalculateLayoutAndResize();
    if (richEdit_ && IsWindow(richEdit_)) {
        SetFocus(richEdit_);
    }
    if (autoTranslate && !TrimWide(wide).empty()) {
        SubmitTranslation();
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
    SetPinned(false);

    inputError_.clear();
    emptyClipboardHint_ = false;
    inlineNotice_.clear();
    sourceCopied_ = false;
    ClearCardResults(true);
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
    }
}

void TranslationWindow::Destroy() noexcept {
    bool wasLoadingInput = loadingInput_;
    ++presentSeq_;
    tookFocus_ = false;
    loadingInput_ = false;
    pinned_ = false;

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

void TranslationWindow::RefreshPreferences() {
    if (!loadingInput_) {
        CancelActiveRequests();
    }
    StopSpeech();
    ClearCardResults(true);
    SyncSupplierCards(true);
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

void TranslationWindow::SetNotice(std::wstring message) {
    if (inlineNotice_ == message) return;
    inlineNotice_ = std::move(message);
    RecalculateLayoutAndResize();
}

void TranslationWindow::OpenSettingsAndDismiss() {
    if (onOpenSettings_) onOpenSettings_();
    Dismiss();
}

void TranslationWindow::OnSourceEdited() {
    CancelActiveRequests();
    inputError_.clear();
    emptyClipboardHint_ = false;
    inlineNotice_.clear();
    sourceCopied_ = false;
    StopSpeech();
    ClearCardResults(false);
    SyncSupplierCards(false);
}

void TranslationWindow::CancelActiveRequests() {
    ++requestGeneration_;
    isTranslating_ = false;
    if (activeCancel_) {
        activeCancel_->Cancel();
        activeCancel_.reset();
    }
}

void TranslationWindow::OnTranslateTriggered() {
    if (loadingInput_ || isTranslating_) return;
    if (TrimWide(GetSourceWideText()).empty()) {
        PasteAndTranslate();
    } else {
        SubmitTranslation();
    }
}

void TranslationWindow::SubmitTranslation() {
    if (loadingInput_ || isTranslating_) return;

    std::wstring wideSource = TrimWide(GetSourceWideText());
    if (wideSource.empty()) return;

    CancelActiveRequests();
    StopSpeech();
    inputError_.clear();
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

    // Expand all cards on every fresh translation (matching original Windows & macOS)
    cards_.clear();
    cards_.reserve(suppliers.size());
    for (const auto& sup : suppliers) {
        ResultCard card;
        card.supplier = sup;
        card.expanded = true;
        card.loading = true;
        card.targetLangCode = dstCode;
        cards_.push_back(std::move(card));
    }

    isTranslating_ = true;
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
        std::string supplierId = sup.id;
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

void TranslationWindow::PasteAndTranslate() {
    if (loadingInput_) return;
    std::wstring clip;
    if (!ReadClipboardText(hwnd_, clip)) {
        SetNotice(L"无法读取剪贴板，请重试。");
        return;
    }
    if (TrimWide(clip).empty()) {
        if (TrimWide(GetSourceWideText()).empty()) {
            emptyClipboardHint_ = true;
            RecalculateLayoutAndResize();
        }
        if (richEdit_ && IsWindow(richEdit_)) SetFocus(richEdit_);
        return;
    }

    CancelActiveRequests();
    StopSpeech();
    inputError_.clear();
    emptyClipboardHint_ = false;
    inlineNotice_.clear();
    sourceCopied_ = false;
    SetSourceWideText(clip, false);
    SyncSupplierCards(true);
    RecalculateLayoutAndResize();
    SubmitTranslation();
}

bool TranslationWindow::EnsureVoiceForLanguage(const TranslationLanguage& lang) {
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
    const wchar_t* zhHansAttrs[] = {L"Language=804", L"Language=404", L"Language=C04"};
    const wchar_t* zhHantAttrs[] = {L"Language=404", L"Language=C04", L"Language=804"};
    const wchar_t* englishAttrs[] = {L"Language=409", L"Language=809", L"Language=C09", L"Language=1009"};

    std::span<const wchar_t* const> attrs = englishAttrs;
    if (std::strcmp(lang.code, "zh-Hant") == 0) {
        attrs = zhHantAttrs;
    } else if (lang.IsChinese()) {
        attrs = zhHansAttrs;
    }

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

void TranslationWindow::SpeakText(std::string_view slotId, std::wstring_view text, std::string_view langHint) {
    std::wstring trimmed = TrimWide(text);
    if (trimmed.empty()) return;

    bool toggleOff = (!activeSpeechSlot_.empty() && activeSpeechSlot_ == slotId);
    StopSpeech();
    SetNotice(L"");
    if (toggleOff) {
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // Explicit source/target language takes precedence over auto-detection (matching original Windows & macOS).
    const TranslationLanguage* language = !langHint.empty() ? TranslationLanguage::Find(langHint) : nullptr;
    if (!language) {
        language = TranslationLanguage::Detect(ToUtf8(trimmed));
    }

    if (!language || (!language->IsChinese() && std::strcmp(language->code, "en") != 0)) {
        SetNotice(L"离线朗读支持中文和英语。");
        return;
    }

    if (!EnsureVoiceForLanguage(*language) || !voice_) {
        SetNotice(L"未找到可用的本机" + ToWide(language->title) + L"语音，请在 Windows 语音设置中检查。");
        return;
    }

    HRESULT hr = voice_->Speak(trimmed.c_str(),
                               SPF_ASYNC | SPF_IS_NOT_XML | SPF_PURGEBEFORESPEAK,
                               nullptr);
    if (SUCCEEDED(hr)) {
        activeSpeechSlot_ = std::string(slotId);
        if (hwnd_ && !speechPollTimerRunning_) {
            SetTimer(hwnd_, kTimerSpeechPollId, 200, nullptr);
            speechPollTimerRunning_ = true;
        }
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    } else {
        SetNotice(L"未找到可用的本机" + ToWide(language->title) + L"语音，请在 Windows 语音设置中检查。");
    }
}

void TranslationWindow::StopSpeech() noexcept {
    if (voice_ && !activeSpeechSlot_.empty()) {
        voice_->Speak(nullptr, SPF_PURGEBEFORESPEAK, nullptr);
    }
    activeSpeechSlot_.clear();
    if (speechPollTimerRunning_ && hwnd_ && IsWindow(hwnd_)) {
        KillTimer(hwnd_, kTimerSpeechPollId);
        speechPollTimerRunning_ = false;
    }
}

void TranslationWindow::OnSpeechEvent() noexcept {
    if (!voice_) {
        StopSpeech();
        return;
    }
    SPEVENT ev{};
    ULONG fetched = 0;
    while (SUCCEEDED(voice_->GetEvents(1, &ev, &fetched)) && fetched == 1) {
        // Drain queued SAPI events
    }
    SPVOICESTATUS status{};
    if (SUCCEEDED(voice_->GetStatus(&status, nullptr)) && status.dwRunningState == SPRS_DONE) {
        activeSpeechSlot_.clear();
        if (speechPollTimerRunning_ && hwnd_ && IsWindow(hwnd_)) {
            KillTimer(hwnd_, kTimerSpeechPollId);
            speechPollTimerRunning_ = false;
        }
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TranslationWindow::UpdateAnimationTimer() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;

    uint64_t now = TickMs();
    bool animAllowed = IsClientAnimationEnabled();
    bool anyCardLoading = false;
    bool anyInnerScrollbar = false;
    for (const auto& c : cards_) {
        if (c.loading) anyCardLoading = true;
        if (now < c.innerScrollbarUntilTick) anyInnerScrollbar = true;
    }
    bool needSweep = animAllowed && (loadingInput_ || anyCardLoading);
    bool needScrollbarFade = (now < scrollbarVisibleUntilTick_) || anyInnerScrollbar;

    bool needTimer = IsVisible() && (needSweep || needScrollbarFade);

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
    bool animAllowed = IsClientAnimationEnabled();
    float sweepPhase = static_cast<float>((now % 1250ULL)) / 1250.0f;
    D2D1_COLOR_F sweepPeak = palette_.dark ? ColorFromHex(0xFFFFFF) : palette_.ink;

    renderer_.Clear(palette_.translationSurface);

    // 1. Header bar: "翻译" on top-left (matching original TranslationWindow.xaml & macOS Views.swift)
    renderer_.DrawTextStr(L"翻译",
                          D2D1::RectF(kOuterPadDip + 2.0f, 0.0f, pinBtnBounds_.left - 8.0f, kHeaderHeightDip),
                          14.0f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    auto drawHeaderIconBtn = [&](const D2D1_RECT_F& rc, int svgId, HitZone zone, bool pinnedState) {
        bool hov = (hoveredZone_ == zone);
        bool prs = (pressedZone_ == zone && hov);
        if (pinnedState) {
            renderer_.FillRounded(rc, kBtnRadiusDip, palette_.translationAccent);
        } else if (prs) {
            renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.14f));
        } else if (hov) {
            renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.075f));
        }
        D2D1_COLOR_F iconColor = pinnedState ? ColorFromHex(0xFFFFFF) : palette_.ink;
        float pad = (svgId == IDR_SVG_X) ? 5.2f : 5.6f;
        renderer_.DrawSvg(svgId,
                          D2D1::RectF(rc.left + pad, rc.top + pad, rc.right - pad, rc.bottom - pad),
                          iconColor, 1.75f);
    };

    drawHeaderIconBtn(pinBtnBounds_, IDR_SVG_PIN, HitZone::PinBtn, pinned_);
    drawHeaderIconBtn(settingsBtnBounds_, IDR_SVG_SETTINGS, HitZone::SettingsBtn, false);
    drawHeaderIconBtn(closeBtnBounds_, IDR_SVG_X, HitZone::CloseBtn, false);

    // 2. Source card
    renderer_.FillRounded(sourceCardBounds_, kCardRadiusDip, palette_.translationCard);
    if (richEditFocused_) {
        renderer_.StrokeRounded(sourceCardBounds_, kCardRadiusDip, palette_.translationFocus, 1.0f);
    }

    if (loadingInput_) {
        D2D1_RECT_F sweepRc = D2D1::RectF(editorBounds_.left + 1.0f, editorBounds_.top + 1.0f,
                                          editorBounds_.right, editorBounds_.bottom);
        if (animAllowed) {
            renderer_.DrawSweepText(L"正在识别文字", sweepRc, 15.0f, palette_.muted, sweepPeak, sweepPhase);
        } else {
            renderer_.DrawTextStr(L"正在识别文字", sweepRc, 15.0f, palette_.muted,
                                  DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                                  DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        }
    }

    std::wstring srcTrimmed = loadingInput_ ? std::wstring{} : TrimWide(GetSourceWideText());
    bool hasSource = !srcTrimmed.empty();

    auto drawSmallActionBtn = [&](const D2D1_RECT_F& rc, int svgId, bool hovered, bool pressed, bool enabled) {
        if (enabled) {
            if (pressed && hovered) {
                renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.14f));
            } else if (hovered) {
                renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.075f));
            }
        }
        D2D1_COLOR_F col = enabled ? palette_.ink : WithAlpha(palette_.ink, 0.42f);
        float pad = 5.8f;
        renderer_.DrawSvg(svgId,
                          D2D1::RectF(rc.left + pad, rc.top + pad, rc.right - pad, rc.bottom - pad),
                          col, 1.75f);
    };

    bool speakingSource = (activeSpeechSlot_ == "source");

    drawSmallActionBtn(srcSpeakBtnBounds_,
                       speakingSource ? IDR_SVG_SQUARE : IDR_SVG_VOLUME_2,
                       hoveredZone_ == HitZone::SrcSpeakBtn,
                       pressedZone_ == HitZone::SrcSpeakBtn,
                       hasSource && !loadingInput_);

    drawSmallActionBtn(srcCopyBtnBounds_,
                       sourceCopied_ ? IDR_SVG_CHECK : IDR_SVG_COPY,
                       hoveredZone_ == HitZone::SrcCopyBtn,
                       pressedZone_ == HitZone::SrcCopyBtn,
                       hasSource && !loadingInput_);

    drawSmallActionBtn(srcPasteBtnBounds_,
                       IDR_SVG_CLIPBOARD_PASTE,
                       hoveredZone_ == HitZone::SrcPasteBtn,
                       pressedZone_ == HitZone::SrcPasteBtn,
                       !loadingInput_);

    // Primary "翻译" button (enabled even when editor is empty so clicking translates clipboard!)
    bool canTranslate = !loadingInput_ && !isTranslating_ && !missingSuppliersHint_;
    bool trHovered = (hoveredZone_ == HitZone::TranslateBtn) && canTranslate;
    D2D1_COLOR_F trFill = canTranslate
                              ? (trHovered ? WithAlpha(palette_.translationAccent, 0.88f) : palette_.translationAccent)
                              : palette_.buttonFill;
    D2D1_COLOR_F trText = canTranslate ? ColorFromHex(0xFFFFFF) : WithAlpha(palette_.ink, 0.42f);
    renderer_.FillRounded(translateBtnBounds_, kBtnRadiusDip, trFill);
    renderer_.DrawTextStr(L"翻译", translateBtnBounds_, 13.0f, trText,
                          DWRITE_FONT_WEIGHT_SEMI_BOLD,
                          DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    // 3. Inline notice / empty clipboard hint / disabled services card
    if (noticeBounds_.bottom > noticeBounds_.top && !inlineNotice_.empty()) {
        renderer_.DrawTextStr(inlineNotice_, noticeBounds_, 12.0f, palette_.muted,
                              DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                              DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, true);
    }

    if (clipboardHintBounds_.bottom > clipboardHintBounds_.top && emptyClipboardHint_) {
        renderer_.FillRounded(clipboardHintBounds_, kCardRadiusDip, palette_.translationCard);
        D2D1_RECT_F bulbRc = D2D1::RectF(clipboardHintBounds_.left + 10.0f, clipboardHintBounds_.top + 12.5f,
                                         clipboardHintBounds_.left + 23.0f, clipboardHintBounds_.top + 25.5f);
        renderer_.DrawSvg(IDR_SVG_LIGHTBULB, bulbRc, palette_.ink, 1.75f);
        renderer_.DrawTextStr(L"剪贴板中没有可翻译的文字",
                              D2D1::RectF(bulbRc.right + 8.0f, clipboardHintBounds_.top,
                                          clipboardHintBounds_.right - 10.0f, clipboardHintBounds_.bottom),
                              13.0f, palette_.ink);
    }

    if (disabledCardBounds_.bottom > disabledCardBounds_.top && missingSuppliersHint_) {
        renderer_.FillRounded(disabledCardBounds_, kCardRadiusDip, palette_.translationCard);
        renderer_.DrawTextStr(L"请先开启翻译服务",
                              D2D1::RectF(disabledCardBounds_.left + 10.0f, disabledCardBounds_.top,
                                          openSettingsBtnBounds_.left - 8.0f, disabledCardBounds_.bottom),
                              13.0f, palette_.muted);

        bool ctaHov = (hoveredZone_ == HitZone::OpenSettingsCta);
        if (ctaHov) {
            renderer_.FillRounded(openSettingsBtnBounds_, kBtnRadiusDip, WithAlpha(palette_.ink, 0.075f));
        }
        renderer_.DrawTextStr(L"打开设置", openSettingsBtnBounds_, 12.0f, palette_.ink,
                              DWRITE_FONT_WEIGHT_MEDIUM,
                              DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    // 4. Scrollable supplier result cards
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
            bool headerHov = hasSource && (hoveredZone_ == HitZone::CardHeader &&
                                           hoveredCardIndex_ == static_cast<int>(i));
            if (headerHov) {
                renderer_.FillRounded(hRc, kCardRadiusDip, WithAlpha(palette_.ink, 0.075f));
            }

            D2D1_RECT_F supIconRc = D2D1::RectF(hRc.left + 10.0f, hRc.top + 9.5f,
                                                hRc.left + 25.0f, hRc.top + 24.5f);
            renderer_.DrawSvg(card.supplier.IconResourceId(), supIconRc, palette_.translationAccent, 1.75f);

            std::wstring supTitle = ToWide(card.supplier.DisplayName());
            renderer_.DrawTextStr(supTitle,
                                  D2D1::RectF(supIconRc.right + 8.0f, hRc.top,
                                              hRc.right - 32.0f, hRc.bottom),
                                  14.0f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                  true, false);

            bool showsOutput = card.expanded && hasSource;
            D2D1_RECT_F chevRc = D2D1::RectF(hRc.right - 23.0f, hRc.top + 10.5f,
                                             hRc.right - 10.0f, hRc.top + 23.5f);
            renderer_.DrawSvg(showsOutput ? IDR_SVG_CHEVRON_DOWN : IDR_SVG_CHEVRON_RIGHT,
                              chevRc, palette_.muted, 1.75f);

            if (showsOutput) {
                renderer_.DrawLine(cRc.left + 10.0f, hRc.bottom, cRc.right - 10.0f, hRc.bottom,
                                   palette_.line, 1.0f);

                D2D1_RECT_F tvRc = shiftRect(card.textViewportBounds);
                if (card.loading) {
                    if (animAllowed) {
                        renderer_.DrawSweepText(L"正在翻译", tvRc, 14.0f, palette_.muted, sweepPeak, sweepPhase);
                    } else {
                        renderer_.DrawTextStr(L"正在翻译", tvRc, 14.0f, palette_.muted);
                    }
                } else if ((!card.translatedText.empty() || !card.errorText.empty()) && card.textLayout) {
                    renderer_.PushAxisAlignedClip(tvRc);
                    float drawTop = tvRc.top - card.innerScrollY;
                    const std::wstring& bodyStr = card.SelectableText();

                    if (card.selAnchor != card.selCaret && !bodyStr.empty()) {
                        UINT32 selStart = static_cast<UINT32>(std::min(card.selAnchor, card.selCaret));
                        UINT32 selLen = static_cast<UINT32>(std::max(card.selAnchor, card.selCaret) - selStart);
                        UINT32 actualCount = 0;
                        card.textLayout->HitTestTextRange(selStart, selLen, tvRc.left, drawTop,
                                                          nullptr, 0, &actualCount);
                        if (actualCount > 0) {
                            std::vector<DWRITE_HIT_TEST_METRICS> hits(actualCount);
                            if (SUCCEEDED(card.textLayout->HitTestTextRange(
                                    selStart, selLen, tvRc.left, drawTop,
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

                    renderer_.DrawTextLayout(card.textLayout.Get(), tvRc.left, drawTop, palette_.ink);

                    float tvH = tvRc.bottom - tvRc.top;
                    if (card.textHeightDip > tvH + 1.0f && now < card.innerScrollbarUntilTick) {
                        float rem = static_cast<float>(card.innerScrollbarUntilTick - now);
                        float alpha = std::clamp(rem / 260.0f, 0.0f, 1.0f);
                        renderer_.DrawOverlayScrollbar(
                            D2D1::RectF(tvRc.left, tvRc.top, cRc.right - 1.0f, tvRc.bottom),
                            card.textHeightDip, card.innerScrollY, alpha, palette_);
                    }
                    renderer_.PopAxisAlignedClip();

                    if (!card.translatedText.empty()) {
                        D2D1_RECT_F spRc = shiftRect(card.speakBtnBounds);
                        D2D1_RECT_F cpRc = shiftRect(card.copyBtnBounds);
                        std::string slotId = "card:" + card.supplier.id;
                        bool speakingCard = (activeSpeechSlot_ == slotId);

                        drawSmallActionBtn(spRc,
                                           speakingCard ? IDR_SVG_SQUARE : IDR_SVG_VOLUME_2,
                                           hoveredZone_ == HitZone::CardSpeakBtn && hoveredCardIndex_ == static_cast<int>(i),
                                           pressedZone_ == HitZone::CardSpeakBtn && pressedCardIndex_ == static_cast<int>(i),
                                           true);

                        drawSmallActionBtn(cpRc,
                                           card.copied ? IDR_SVG_CHECK : IDR_SVG_COPY,
                                           hoveredZone_ == HitZone::CardCopyBtn && hoveredCardIndex_ == static_cast<int>(i),
                                           pressedZone_ == HitZone::CardCopyBtn && pressedCardIndex_ == static_cast<int>(i),
                                           true);
                    }
                } else {
                    renderer_.DrawTextStr(L"按 Enter 翻译", tvRc, 14.0f, palette_.muted);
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

    // Outer 1px border outline (critical on Win10 without DWM rounded corners, crisp on Win11)
    float outerRadius = IsWindows11OrGreater() ? 8.0f : 0.0f;
    renderer_.StrokeRounded(D2D1::RectF(0.0f, 0.0f, kWindowWidthDip, currentTotalHeightDip_),
                            outerRadius, palette_.translationOutline, 1.0f);

    if (!renderer_.EndDraw()) {
        renderer_.Attach(hwnd_, false);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

size_t TranslationWindow::HitTestCardText(const ResultCard& card, float dipX, float dipY) const {
    const std::wstring& bodyStr = card.SelectableText();
    if (!card.textLayout || bodyStr.empty()) return 0;
    float offsetY = resultsViewport_.top - resultsScrollY_;
    float localX = dipX - card.textViewportBounds.left;
    float localY = (dipY - (card.textViewportBounds.top + offsetY)) + card.innerScrollY;
    BOOL trailing = FALSE;
    BOOL inside = FALSE;
    DWRITE_HIT_TEST_METRICS hm{};
    if (FAILED(card.textLayout->HitTestPoint(localX, localY, &trailing, &inside, &hm))) {
        return 0;
    }
    size_t idx = hm.textPosition + (trailing ? hm.length : 0);
    return std::min(idx, bodyStr.size());
}

bool TranslationWindow::CopySelectedResultText() const {
    for (const auto& card : cards_) {
        const std::wstring& bodyStr = card.SelectableText();
        if (card.selAnchor != card.selCaret && !bodyStr.empty()) {
            size_t s = std::min(card.selAnchor, card.selCaret);
            size_t e = std::max(card.selAnchor, card.selCaret);
            if (s < bodyStr.size()) {
                e = std::min(e, bodyStr.size());
                WriteClipboardText(hwnd_, std::wstring_view(bodyStr).substr(s, e - s));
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
    bool hasSource = !loadingInput_ && !TrimWide(GetSourceWideText()).empty();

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
        nextZone = HitZone::SrcSpeakBtn;
        tip = L"朗读原文";
    } else if (ContainsPoint(srcCopyBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::SrcCopyBtn;
        tip = L"复制原文";
    } else if (ContainsPoint(srcPasteBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::SrcPasteBtn;
        tip = L"翻译剪贴板";
    } else if (ContainsPoint(translateBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::TranslateBtn;
        tip = L"翻译（Enter）";
    } else if (missingSuppliersHint_ && ContainsPoint(openSettingsBtnBounds_, dipX, dipY)) {
        nextZone = HitZone::OpenSettingsCta;
    } else if (!cards_.empty() && ContainsPoint(resultsViewport_, dipX, dipY)) {
        float offsetY = resultsViewport_.top - resultsScrollY_;
        float contentY = dipY - offsetY;
        for (size_t i = 0; i < cards_.size(); ++i) {
            const auto& card = cards_[i];
            if (!ContainsPoint(card.cardBounds, dipX, contentY)) continue;

            if (ContainsPoint(card.headerBounds, dipX, contentY)) {
                if (hasSource) {
                    nextZone = HitZone::CardHeader;
                    nextCard = static_cast<int>(i);
                }
            } else if (card.expanded && hasSource && !card.loading) {
                if (!card.translatedText.empty() && ContainsPoint(card.speakBtnBounds, dipX, contentY)) {
                    nextZone = HitZone::CardSpeakBtn;
                    nextCard = static_cast<int>(i);
                    tip = L"朗读译文";
                } else if (!card.translatedText.empty() && ContainsPoint(card.copyBtnBounds, dipX, contentY)) {
                    nextZone = HitZone::CardCopyBtn;
                    nextCard = static_cast<int>(i);
                    tip = L"复制译文";
                } else if (!card.SelectableText().empty() && ContainsPoint(card.textViewportBounds, dipX, contentY)) {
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
        const std::wstring& bodyStr = card.SelectableText();
        if (doubleClick) {
            card.selAnchor = 0;
            card.selCaret = bodyStr.size();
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
    InvalidateRect(hwnd_, nullptr, FALSE);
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
                card.innerScrollbarUntilTick = TickMs() + 900;
                UpdateAnimationTimer();
            } else if (dipY > tvBottom) {
                card.innerScrollY = std::clamp(card.innerScrollY + (dipY - tvBottom) * 0.5f, 0.0f, maxInner);
                card.innerScrollbarUntilTick = TickMs() + 900;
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
            if (!loadingInput_) {
                Preferences prefs = getPreferences_ ? getPreferences_() : Preferences::CreateDefault();
                SpeakText("source", GetSourceWideText(), prefs.source);
            }
            break;
        }
        case HitZone::SrcCopyBtn: {
            if (!loadingInput_) {
                std::wstring srcRaw = GetSourceWideText();
                if (!TrimWide(srcRaw).empty()) {
                    if (WriteClipboardText(hwnd_, srcRaw)) {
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
            PasteAndTranslate();
            break;
        case HitZone::TranslateBtn:
            if (!loadingInput_ && !isTranslating_ && !missingSuppliersHint_) {
                OnTranslateTriggered();
            }
            break;
        case HitZone::CardHeader:
            if (cardIdx >= 0 && cardIdx < static_cast<int>(cards_.size()) &&
                !loadingInput_ && !TrimWide(GetSourceWideText()).empty()) {
                auto& card = cards_[static_cast<size_t>(cardIdx)];
                card.expanded = !card.expanded;
                if (!card.expanded && activeSpeechSlot_ == "card:" + card.supplier.id) {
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
    float step = -static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA) * 48.0f;

    // 1. Check per-card inner scroll first; chain to outer scroll when card reaches boundary.
    if (!cards_.empty() && ContainsPoint(resultsViewport_, dipX, dipY)) {
        float offsetY = resultsViewport_.top - resultsScrollY_;
        float contentY = dipY - offsetY;
        for (auto& card : cards_) {
            if (!card.expanded || !ContainsPoint(card.textViewportBounds, dipX, contentY)) continue;
            float tvH = card.textViewportBounds.bottom - card.textViewportBounds.top;
            float maxInner = std::max(0.0f, card.textHeightDip - tvH);
            if (maxInner > 0.5f) {
                bool canScrollInner = (delta > 0) ? (card.innerScrollY > 0.1f)
                                                  : (card.innerScrollY < maxInner - 0.1f);
                if (canScrollInner) {
                    card.innerScrollY = std::clamp(card.innerScrollY + step, 0.0f, maxInner);
                    card.innerScrollbarUntilTick = TickMs() + 1000;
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
    float next = std::clamp(resultsScrollY_ + step, 0.0f, maxScroll);
    if (std::fabs(next - resultsScrollY_) > 0.1f) {
        resultsScrollY_ = next;
        scrollbarVisibleUntilTick_ = TickMs() + 1000;
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateAnimationTimer();
        return true;
    }
    return false;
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
            if (!CanRichEditScrollVertically(hwnd, delta) && self->hwnd_) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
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
            if (self->loadingInput_) {
                bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
                if (self->HandleKeyShortcut(static_cast<UINT>(wParam), ctrl, shift, alt)) {
                    return 0;
                }
                return 0;
            }
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (!self->imeComposing_) {
                if (wParam == VK_RETURN && !shift && !ctrl && !alt &&
                    !TrimWide(self->GetSourceWideText()).empty()) {
                    self->swallowNextReturnChar_ = true;
                    self->SubmitTranslation();
                    return 0;
                }
                if (wParam == VK_RETURN && ctrl && !shift && !alt) {
                    self->swallowNextReturnChar_ = true;
                    self->SubmitTranslation();
                    return 0;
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
                if (wParam != VK_BACK || (GetKeyState(VK_MENU) & 0x8000) == 0) {
                    // Swallow Ctrl+W (0x17), Ctrl+H (0x08), Ctrl+Q (0x11), Ctrl+Enter (0x0A)
                    if (wParam == 0x08 && (GetKeyState('H') & 0x8000) == 0) {
                        break; // Allow Ctrl+Backspace
                    }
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
                    const wchar_t* placeholder = self->inputError_.empty()
                        ? L"输入或粘贴文字"
                        : self->inputError_.c_str();
                    DrawTextW(hdc, placeholder, -1, &rc,
                              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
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
            self->RequestRichEditResize();
            self->RecalculateLayoutAndResize();
            return 0;
        }

        case WM_SETTINGCHANGE: {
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

        case WM_TIMER:
            if (wParam == kTimerAnimId) {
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
                self->OnSourceEdited();
                if (GetWindowTextLengthW(self->richEdit_) == 0) {
                    self->richContentHeightDip_ = kEditorMinHeightDip;
                } else {
                    self->RequestRichEditResize();
                }
                InvalidateRect(self->richEdit_, nullptr, TRUE);
                self->RecalculateLayoutAndResize();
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
                float clamped = std::max(kEditorMinHeightDip, reqDip + 2.0f);
                if (std::fabs(clamped - self->richContentHeightDip_) > 0.5f) {
                    self->richContentHeightDip_ = clamped;
                    if (self->IsVisible()) {
                        self->RecalculateLayoutAndResize();
                    }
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

        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE) {
                self->tookFocus_ = true;
            } else if (!self->pinned_ && self->tookFocus_ && self->IsVisible()) {
                PostMessageW(hwnd, WM_APP_CHECK_DEACTIVATE, static_cast<WPARAM>(self->presentSeq_), 0);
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
                bool anyStillLoading = false;
                for (auto& card : self->cards_) {
                    if (card.supplier.id == payload->supplierId) {
                        card.loading = false;
                        card.copied = false;
                        card.innerScrollY = 0.0f;
                        card.translatedText = std::move(payload->translatedText);
                        card.errorText = std::move(payload->errorText);
                        card.targetLangCode = std::move(payload->targetLangCode);
                    }
                    if (card.loading) anyStillLoading = true;
                }
                self->isTranslating_ = anyStillLoading;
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
