#pragma once

#include "ocr_image.hpp"

namespace luqri {

struct ScreenRegion {
    RECT bounds{};
    POINT anchor{};
};

class ScreenCapture {
public:
    ScreenCapture() = default;
    ~ScreenCapture();

    ScreenCapture(const ScreenCapture&) = delete;
    ScreenCapture& operator=(const ScreenCapture&) = delete;

    // Runs a modal/nested message loop across all monitors until user selects a region or presses Esc / right-clicks.
    std::optional<ScreenRegion> SelectRegion(bool restoreFocus = true);

    void Cancel() noexcept;

    [[nodiscard]] bool IsSelecting() const noexcept { return active_; }

    static RawBitmap Capture(const ScreenRegion& region, int maxDimension = OcrImage::kMaximumDimension);

private:
    struct OverlayWindow;

    void Finish(std::optional<ScreenRegion> result) noexcept;
    static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::vector<std::unique_ptr<OverlayWindow>> overlays_;
    std::optional<ScreenRegion> result_;
    HWND previousWindow_ = nullptr;
    bool restoreFocus_ = true;
    bool active_ = false;
    bool finished_ = false;
};

} // namespace luqri
