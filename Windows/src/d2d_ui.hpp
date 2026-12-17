#pragma once

#include "common.hpp"
#include "resources.hpp"

#include <d2d1_3.h>
#include <d2d1svg.h>
#include <dwrite.h>
#include <wincodec.h>

namespace luqri {

struct ThemePalette {
    bool dark = false;

    D2D1_COLOR_F surface{};
    D2D1_COLOR_F settingsCard{};
    D2D1_COLOR_F settingsCardBorder{};
    D2D1_COLOR_F settingsDivider{};
    D2D1_COLOR_F controlPill{};
    D2D1_COLOR_F controlPillHover{};
    D2D1_COLOR_F sidebarTint{};
    D2D1_COLOR_F sidebarFallback{};
    D2D1_COLOR_F sidebarBorder{};
    D2D1_COLOR_F navActive{};
    D2D1_COLOR_F navHover{};
    D2D1_COLOR_F badgeFill{};
    D2D1_COLOR_F ink{};
    D2D1_COLOR_F muted{};
    D2D1_COLOR_F line{};
    D2D1_COLOR_F hover{};
    D2D1_COLOR_F buttonFill{};
    D2D1_COLOR_F accent{};
    D2D1_COLOR_F focusRing{};
    D2D1_COLOR_F danger{};

    D2D1_COLOR_F translationSurface{};
    D2D1_COLOR_F translationCard{};
    D2D1_COLOR_F translationOutline{};
    D2D1_COLOR_F translationAccent{};
    D2D1_COLOR_F translationFocus{};

    COLORREF translationCardRef = 0;
    COLORREF inkRef = 0;
    COLORREF mutedRef = 0;

    static ThemePalette Detect();
    static void InvalidateCache() noexcept;
};

D2D1_COLOR_F ColorFromHex(uint32_t rgb, float alpha = 1.0f) noexcept;
D2D1_COLOR_F WithAlpha(const D2D1_COLOR_F& c, float alpha) noexcept;
COLORREF ToColorRef(const D2D1_COLOR_F& c) noexcept;

inline bool ContainsPoint(const D2D1_RECT_F& rc, float x, float y) noexcept {
    return x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
}

float GetWindowDpiScale(HWND hwnd) noexcept;
RECT GetMonitorWorkArea(POINT screenPt) noexcept;
RECT GetMonitorBounds(POINT screenPt) noexcept;

void ApplyDwmWindowFrame(HWND hwnd, bool darkTheme, bool roundCorners = true) noexcept;
bool SetDwmWindowBorderColor(HWND hwnd, const D2D1_COLOR_F& borderColor) noexcept;
bool ClearDwmWindowBorder(HWND hwnd) noexcept;
bool EnableDwmFrostedBackdrop(HWND hwnd, bool darkTheme, int leftGlassPx = -1) noexcept;
void SetWindowCloaked(HWND hwnd, bool cloaked) noexcept;
bool IsWindowCloaked(HWND hwnd) noexcept;
bool IsWindows11OrGreater() noexcept;
bool IsClientAnimationEnabled() noexcept;
double HighResTimeSeconds() noexcept;
float SystemWheelScrollLines() noexcept;

struct SmoothScroller {
    float current = 0.0f;
    float target = 0.0f;
    bool animating = false;
    float decayRate = 23.0f;
    double lastTime = 0.0;

    void Reset(float pos = 0.0f) noexcept {
        current = target = pos;
        animating = false;
        lastTime = 0.0;
    }

    void Clamp(float maxScroll) noexcept {
        float hi = std::max(0.0f, maxScroll);
        current = std::clamp(current, 0.0f, hi);
        target = std::clamp(target, 0.0f, hi);
        if (std::fabs(target - current) <= 0.2f) {
            current = target;
            animating = false;
        }
    }

    bool OnWheel(int wheelDelta, float lineDip, float viewHeightDip, float maxScroll) noexcept;
    void ScrollTo(float dest, float maxScroll, bool animate) noexcept;
    bool Step(double nowSeconds, float maxScroll) noexcept;
};

bool ReadClipboardText(HWND owner, std::wstring& outText) noexcept;
bool WriteClipboardText(HWND owner, std::wstring_view text) noexcept;
bool WriteClipboardImage(HWND owner, int width, int height, const uint8_t* bgra) noexcept;

// Shared Direct2D 1.3 (ID2D1DeviceContext5) + DirectWrite + WIC rendering engine.
class D2DRenderer {
public:
    D2DRenderer();
    ~D2DRenderer() = default;

    bool Attach(HWND hwnd, bool premultipliedAlpha = false, bool presentImmediately = false);
    void Detach() noexcept;
    void Resize(UINT pixelWidth, UINT pixelHeight, float dpi);

    bool BeginDraw();
    // Returns false if D2DERR_RECREATE_TARGET occurred (caller should re-attach/invalidate).
    bool EndDraw();

    // Temporary HDC rendering path for WM_PRINTCLIENT (PrintWindow / accessibility / previews).
    bool BeginDrawDC(HDC hdc, const RECT& subRect, float dpi, bool premultipliedAlpha = false);
    void EndDrawDC() noexcept;
    [[nodiscard]] bool IsDrawingToDC() const noexcept { return dcDrawActive_; }

    [[nodiscard]] ID2D1RenderTarget* Target() const noexcept { return target_.Get(); }
    [[nodiscard]] ID2D1DeviceContext5* Context5() const noexcept { return dc5_.Get(); }
    [[nodiscard]] IDWriteFactory* DWrite() const noexcept { return dwrite_.Get(); }
    [[nodiscard]] float DpiScale() const noexcept { return dpi_ / 96.0f; }

    void Clear(const D2D1_COLOR_F& color);
    void SetClearTypeText(bool enabled) noexcept;
    void PushAxisAlignedClip(const D2D1_RECT_F& rect);
    void PopAxisAlignedClip();

    void FillRect(const D2D1_RECT_F& rc, const D2D1_COLOR_F& color);
    void FillRounded(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& color);
    void StrokeRounded(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& color, float width = 1.0f);
    void DrawLine(float x1, float y1, float x2, float y2, const D2D1_COLOR_F& color, float width = 1.0f);

    // Native ID2D1DeviceContext5 SVG rendering with dynamic stroke color & screen-space DIP stroke thickness.
    void DrawSvg(int resourceId, const D2D1_RECT_F& rc, const D2D1_COLOR_F& strokeColor, float dipStrokeWidth = 1.25f);

    // App icon bitmap from embedded IDI_LUQRI_APP.
    void DrawAppIcon(const D2D1_RECT_F& rc);

    // DirectWrite text measurement & drawing.
    ComPtr<IDWriteTextFormat> GetFormat(float fontSize, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL,
                                        bool monospace = false);
    ComPtr<IDWriteTextFormat> GetAlignedFormat(float fontSize,
                                               DWRITE_FONT_WEIGHT weight,
                                               bool monospace,
                                               DWRITE_TEXT_ALIGNMENT hAlign,
                                               DWRITE_PARAGRAPH_ALIGNMENT vAlign,
                                               bool wordWrap);
    ComPtr<IDWriteTextLayout> CreateLayout(std::wstring_view text, float maxWidth, float maxHeight,
                                           float fontSize, DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL,
                                           bool wordWrap = true, bool monospace = false);

    D2D1_SIZE_F MeasureText(std::wstring_view text, float maxWidth, float fontSize,
                            DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL,
                            bool wordWrap = true, bool monospace = false);

    void DrawTextLayout(IDWriteTextLayout* layout, float x, float y, const D2D1_COLOR_F& color);

    void DrawTextStr(std::wstring_view text, const D2D1_RECT_F& rc, float fontSize,
                     const D2D1_COLOR_F& color,
                     DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL,
                     DWRITE_TEXT_ALIGNMENT hAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
                     DWRITE_PARAGRAPH_ALIGNMENT vAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                     bool ellipsis = false,
                     bool wordWrap = false,
                     bool monospace = false);

    void DrawSweepText(std::wstring_view text, const D2D1_RECT_F& rc, float fontSize,
                       const D2D1_COLOR_F& baseColor, const D2D1_COLOR_F& peakColor, float phase01);

    void DrawUsageRing(float centerX, float centerY, float radius, float strokeWidth,
                       double fraction, const D2D1_COLOR_F& trackColor, const D2D1_COLOR_F& arcColor);

    void DrawUpDownChevrons(float centerX, float centerY, const D2D1_COLOR_F& color, float strokeWidth = 1.45f);

    void DrawCheckbox(const D2D1_RECT_F& boxRc, bool checked, bool hovered, bool focused,
                      const ThemePalette& palette);

    void DrawOverlayScrollbar(const D2D1_RECT_F& viewport, float contentHeight, float scrollOffset,
                              float alpha01, const ThemePalette& palette);

private:
    ID2D1SolidColorBrush* Brush(const D2D1_COLOR_F& color);
    ID2D1SvgDocument* GetSvgDoc(int resourceId);
    ID2D1Bitmap* EnsureAppIconBitmap();

    HWND hwnd_ = nullptr;
    bool premultiplied_ = false;
    bool activePremultiplied_ = false;
    bool presentImmediately_ = false;
    float dpi_ = 96.0f;

    ComPtr<ID2D1Factory1> d2dFactory_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IWICImagingFactory> wic_;
    ComPtr<ID2D1HwndRenderTarget> hwndTarget_;
    ComPtr<ID2D1RenderTarget> target_;
    ComPtr<ID2D1DeviceContext5> dc5_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1Bitmap> appIconBitmap_;

    std::unordered_map<int, ComPtr<ID2D1SvgDocument>> svgCache_;
    std::unordered_map<uint64_t, ComPtr<IDWriteTextFormat>> formatCache_;

    struct DcSavedState {
        ComPtr<ID2D1RenderTarget> target;
        ComPtr<ID2D1DeviceContext5> dc5;
        ComPtr<ID2D1SolidColorBrush> solidBrush;
        ComPtr<ID2D1Bitmap> appIconBitmap;
        std::unordered_map<int, ComPtr<ID2D1SvgDocument>> svgCache;
        float dpi = 96.0f;
    };
    struct PersistentDcCache {
        ComPtr<ID2D1DCRenderTarget> dcRt;
        ComPtr<ID2D1DeviceContext5> dc5;
        ComPtr<ID2D1SolidColorBrush> solidBrush;
        ComPtr<ID2D1Bitmap> appIconBitmap;
        std::unordered_map<int, ComPtr<ID2D1SvgDocument>> svgCache;
    };
    DcSavedState dcSaved_;
    PersistentDcCache dcCache_;
    bool dcDrawActive_ = false;
};

// Self-drawn Direct2D single-line text / password input control (selection, clipboard, undo, IME, scrolling).
class D2DTextField {
public:
    std::wstring text;
    std::wstring placeholder;
    bool isPassword = false;
    bool enabled = true;
    D2D1_RECT_F bounds{};

    size_t caret = 0;
    size_t anchor = 0; // selection anchor (when anchor != caret, selection is [min, max])
    float scrollX = 0.0f;
    float caretLocalX = 0.0f;
    std::wstring undoSnapshot;

    std::function<void()> onChanged;

    void SetText(std::wstring newText);
    [[nodiscard]] std::string Utf8Text() const { return ToUtf8(text); }
    [[nodiscard]] bool HasSelection() const noexcept { return caret != anchor; }
    [[nodiscard]] std::pair<size_t, size_t> SelectionRange() const noexcept {
        return {std::min(caret, anchor), std::max(caret, anchor)};
    }

    void SelectAll() noexcept {
        anchor = 0;
        caret = text.size();
    }

    void Draw(D2DRenderer& r, const ThemePalette& palette, bool focused, bool caretVisible);

    void OnMouseDown(D2DRenderer& r, HWND hwnd, float dipX, float dipY, bool shiftHeld, bool doubleClick);
    void OnMouseMove(D2DRenderer& r, float dipX);
    bool OnKeyDown(HWND hwnd, UINT vk, bool ctrl, bool shift);
    bool OnChar(wchar_t ch);
    void UpdateImeWindow(HWND hwnd, float dpiScale) const noexcept;

private:
    std::wstring DisplayString() const;
    size_t HitTestIndex(D2DRenderer& r, float localX) const;
    float XForIndex(D2DRenderer& r, size_t index) const;
    void ReplaceSelection(std::wstring_view inserted);
    void EnsureCaretVisible(D2DRenderer& r);
};

// Floating DWM-rounded Direct2D popup menu for ComboBoxes, "+ 添加供应商" menu, and system tray menu.
struct PopupMenuItem {
    int id = 0;
    std::wstring title;
    std::wstring subtitle;
    std::wstring rightBadge;
    int iconResId = 0;
    bool useAppIcon = false;
    bool accentIcon = true;
    bool monospaceBadge = false;
    bool isSeparator = false;
    bool selected = false;
    bool enabled = true;
};

class PopupMenu {
public:
    static void Show(HWND owner,
                     POINT screenAnchor,
                     float minWidthDip,
                     std::vector<PopupMenuItem> items,
                     const ThemePalette& palette,
                     std::function<void(int selectedId)> onChosen,
                     std::function<void()> onDismissed = nullptr,
                     bool rightAlignAnchor = false,
                     int controlTag = 0,
                     bool preferAboveAnchor = false);
    static void DismissActive() noexcept;
    static bool IsOpen() noexcept;
    static bool WasJustDismissedFor(HWND owner, int controlTag) noexcept;
};

// Floating non-activating Direct2D toast window for OCR / runtime feedback.
class ToastOverlay {
public:
    static void Show(std::wstring_view message, POINT screenAnchor, const ThemePalette& palette,
                     UINT durationMs = 4000);
    static void CloseActive() noexcept;
    static bool IsVisible() noexcept;
};

// Native Win32 Hover Tooltip helper (TOOLTIPS_CLASS) for icon buttons & quota rings.
class NativeTooltip {
public:
    NativeTooltip() = default;
    ~NativeTooltip();

    void Init(HWND owner);
    void UpdateText(HWND owner, std::wstring_view tipText);
    void Hide() noexcept;

private:
    HWND tipHwnd_ = nullptr;
    std::wstring currentText_;
    bool registered_ = false;
};

} // namespace luqri
