#pragma once

#include "ocr_image.hpp"

namespace luqri {

struct ScreenRegion {
    RECT bounds{};
    POINT anchor{};
};

struct CapturedSelection {
    ScreenRegion region;
    RawBitmap frozenImage;
};

class ScreenCapture {
public:
    ScreenCapture();
    ~ScreenCapture();

    ScreenCapture(const ScreenCapture&) = delete;
    ScreenCapture& operator=(const ScreenCapture&) = delete;

    // Pre-freezes a static full-screen snapshot across all monitors before displaying the selection
    // overlay (preserving hover/context menus), then runs a modal loop until selection or Esc/right-click.
    std::optional<CapturedSelection> SelectRegion(bool restoreFocus = true,
                                                  int maxDimension = OcrImage::kMaximumDimension);

    void Cancel() noexcept;

    [[nodiscard]] bool IsSelecting() const noexcept { return active_; }

    static RawBitmap Capture(const ScreenRegion& region, int maxDimension = OcrImage::kMaximumDimension);

private:
    struct OverlayWindow;

    void Finish(std::optional<CapturedSelection> result) noexcept;
    static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::vector<std::unique_ptr<OverlayWindow>> overlays_;
    std::optional<CapturedSelection> result_;
    HWND previousWindow_ = nullptr;
    bool restoreFocus_ = true;
    int maxDimension_ = OcrImage::kMaximumDimension;
    bool active_ = false;
    bool finished_ = false;
};

} // namespace luqri
