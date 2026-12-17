#pragma once

#include "common.hpp"

namespace luqri {

struct RawBitmap {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra; // Top-down 32-bpp BGRA, stride = width * 4

    [[nodiscard]] bool Empty() const noexcept {
        return width <= 0 || height <= 0 || bgra.size() < static_cast<size_t>(width) * height * 4;
    }
};

struct OcrRect {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    bool empty = true;

    [[nodiscard]] double Width() const noexcept { return empty ? 0.0 : std::max(0.0, right - left); }
    [[nodiscard]] double Height() const noexcept { return empty ? 0.0 : std::max(0.0, bottom - top); }

    void UnionPoint(double x, double y) noexcept {
        if (!std::isfinite(x) || !std::isfinite(y)) return;
        if (empty) {
            left = right = x;
            top = bottom = y;
            empty = false;
        } else {
            left = std::min(left, x);
            right = std::max(right, x);
            top = std::min(top, y);
            bottom = std::max(bottom, y);
        }
    }
};

struct OcrLine {
    std::string text;
    OcrRect bounds;

    static std::string Paragraphs(const std::vector<OcrLine>& lines);
    static std::string SerializeList(const std::vector<OcrLine>& lines);
    static std::vector<OcrLine> DeserializeList(std::string_view jsonText);
};

namespace OcrImage {
    inline constexpr int kMaximumDimension = 2048;

    struct CanvasTransform {
        double scaleX = 1.0;
        double scaleY = 1.0;
        int padX = 0;
        int padY = 0;
        int origWidth = 0;
        int origHeight = 0;

        [[nodiscard]] OcrRect MapBack(const OcrRect& r) const noexcept {
            if (r.empty || scaleX <= 0.0 || scaleY <= 0.0) return r;
            OcrRect out;
            out.empty = false;
            out.left   = std::clamp((r.left   - padX) / scaleX, 0.0, static_cast<double>(origWidth));
            out.top    = std::clamp((r.top    - padY) / scaleY, 0.0, static_cast<double>(origHeight));
            out.right  = std::clamp((r.right  - padX) / scaleX, 0.0, static_cast<double>(origWidth));
            out.bottom = std::clamp((r.bottom - padY) / scaleY, 0.0, static_cast<double>(origHeight));
            if (out.right <= out.left || out.bottom <= out.top) out.empty = true;
            return out;
        }
    };

    std::pair<int, int> Fit(int width, int height, int maximum = kMaximumDimension) noexcept;
    CanvasTransform ComputeTransform(int width, int height, int maximum = kMaximumDimension) noexcept;
    std::vector<uint8_t> EncodeVolcengineForm(const RawBitmap& image, const CancellationToken& token = {});
    std::vector<uint8_t> EncodeAliyunJpeg(const RawBitmap& image, const CancellationToken& token = {});
    std::vector<uint8_t> EncodeJpegNoPad(const RawBitmap& image, int maximum = kMaximumDimension,
                                         size_t maxBytes = 8'000'000, const CancellationToken& token = {});
    RawBitmap DecodeImageBytes(std::span<const uint8_t> bytes);
}

} // namespace luqri
