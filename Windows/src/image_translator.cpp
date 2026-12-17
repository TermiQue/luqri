#include "image_translator.hpp"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>

namespace luqri::ImageTranslator {

namespace {

struct Rgb {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
};

float RelativeLuminance(const Rgb& c) noexcept {
    return (0.299f * c.r + 0.587f * c.g + 0.114f * c.b) / 255.0f;
}

int ColorDistSq(const Rgb& a, const Rgb& b) noexcept {
    int dr = static_cast<int>(a.r) - static_cast<int>(b.r);
    int dg = static_cast<int>(a.g) - static_cast<int>(b.g);
    int db = static_cast<int>(a.b) - static_cast<int>(b.b);
    return dr * dr + dg * dg + db * db;
}

uint8_t MedianChannel(std::vector<uint8_t>& vals) noexcept {
    if (vals.empty()) return 255;
    size_t mid = vals.size() / 2;
    std::nth_element(vals.begin(), vals.begin() + static_cast<ptrdiff_t>(mid), vals.end());
    return vals[mid];
}

Rgb SampleBackgroundColor(const RawBitmap& img, const OcrRect& box) {
    const int w = img.width;
    const int h = img.height;
    int x0 = std::clamp(static_cast<int>(std::floor(box.left)) - 3, 0, w - 1);
    int y0 = std::clamp(static_cast<int>(std::floor(box.top)) - 3, 0, h - 1);
    int x1 = std::clamp(static_cast<int>(std::ceil(box.right)) + 3, 0, w - 1);
    int y1 = std::clamp(static_cast<int>(std::ceil(box.bottom)) + 3, 0, h - 1);

    std::vector<uint8_t> rs, gs, bs;
    auto pushPx = [&](int px, int py) {
        px = std::clamp(px, 0, w - 1);
        py = std::clamp(py, 0, h - 1);
        size_t idx = (static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)) * 4;
        bs.push_back(img.bgra[idx + 0]);
        gs.push_back(img.bgra[idx + 1]);
        rs.push_back(img.bgra[idx + 2]);
    };

    const int stepX = std::max(1, (x1 - x0) / 48);
    const int stepY = std::max(1, (y1 - y0) / 24);
    for (int t = 0; t < 2; ++t) {
        for (int x = x0; x <= x1; x += stepX) {
            pushPx(x, y0 - t);
            pushPx(x, y1 + t);
        }
        for (int y = y0; y <= y1; y += stepY) {
            pushPx(x0 - t, y);
            pushPx(x1 + t, y);
        }
    }
    return Rgb{MedianChannel(rs), MedianChannel(gs), MedianChannel(bs)};
}

Rgb SampleForegroundColor(const RawBitmap& img, const OcrRect& box, const Rgb& bg) {
    const int w = img.width;
    const int h = img.height;
    int x0 = std::clamp(static_cast<int>(std::floor(box.left)), 0, w - 1);
    int y0 = std::clamp(static_cast<int>(std::floor(box.top)), 0, h - 1);
    int x1 = std::clamp(static_cast<int>(std::ceil(box.right)), 0, w - 1);
    int y1 = std::clamp(static_cast<int>(std::ceil(box.bottom)), 0, h - 1);

    struct Sample {
        int distSq;
        Rgb color;
    };
    std::vector<Sample> samples;
    const int stepX = std::max(1, (x1 - x0) / 36);
    const int stepY = std::max(1, (y1 - y0) / 24);
    for (int y = y0; y <= y1; y += stepY) {
        for (int x = x0; x <= x1; x += stepX) {
            size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
            Rgb c{img.bgra[idx + 2], img.bgra[idx + 1], img.bgra[idx + 0]};
            samples.push_back({ColorDistSq(c, bg), c});
        }
    }

    auto fallbackForBg = [&]() -> Rgb {
        return RelativeLuminance(bg) > 0.52f ? Rgb{20, 20, 20} : Rgb{248, 248, 248};
    };

    if (samples.empty()) return fallbackForBg();

    size_t topCount = std::max<size_t>(1, samples.size() / 7);
    std::nth_element(samples.begin(),
                     samples.begin() + static_cast<ptrdiff_t>(topCount - 1),
                     samples.end(),
                     [](const Sample& a, const Sample& b) { return a.distSq > b.distSq; });

    std::vector<uint8_t> rs, gs, bs;
    rs.reserve(topCount);
    gs.reserve(topCount);
    bs.reserve(topCount);
    for (size_t i = 0; i < topCount; ++i) {
        rs.push_back(samples[i].color.r);
        gs.push_back(samples[i].color.g);
        bs.push_back(samples[i].color.b);
    }

    Rgb fg{MedianChannel(rs), MedianChannel(gs), MedianChannel(bs)};
    float lumDiff = std::fabs(RelativeLuminance(fg) - RelativeLuminance(bg));
    if (lumDiff < 0.34f) {
        return fallbackForBg();
    }
    return fg;
}

D2D1_COLOR_F ToD2D(const Rgb& c, float alpha = 1.0f) noexcept {
    return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, alpha);
}

bool IsEastAsianChar(wchar_t ch) noexcept {
    return (ch >= 0x3000 && ch <= 0x30FF) ||
           (ch >= 0x3400 && ch <= 0x9FFF) ||
           (ch >= 0xF900 && ch <= 0xFAFF);
}

bool CanMergeIntoBlock(const ImageTextBlock& block, const OcrLine& line, const OcrRect& lastLineRect) noexcept {
    if (block.bounds.empty || line.bounds.empty || lastLineRect.empty) return false;
    double h1 = lastLineRect.Height();
    double h2 = line.bounds.Height();
    double maxH = std::max(h1, h2);
    double minH = std::min(h1, h2);
    if (maxH <= 0.0 || minH < maxH * 0.62) return false;

    double vGap = line.bounds.top - lastLineRect.bottom;
    if (vGap < -maxH * 0.35 || vGap > maxH * 0.72) return false;

    // Require strong horizontal overlap so side-by-side columns/table cells stay separate.
    double overlapLeft = std::max(block.bounds.left, line.bounds.left);
    double overlapRight = std::min(block.bounds.right, line.bounds.right);
    double overlapW = std::max(0.0, overlapRight - overlapLeft);
    double minW = std::min(block.bounds.Width(), line.bounds.Width());
    if (minW <= 0.0 || overlapW < minW * 0.45) return false;

    // Reject if left edges differ wildly AND lines are not centered relative to each other.
    double leftDiff = std::fabs(line.bounds.left - block.bounds.left);
    double center1 = (block.bounds.left + block.bounds.right) * 0.5;
    double center2 = (line.bounds.left + line.bounds.right) * 0.5;
    double centerDiff = std::fabs(center2 - center1);
    if (leftDiff > maxH * 1.4 && centerDiff > maxH * 0.85) return false;

    return true;
}

std::string FlattenSingleLine(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool prevSpace = false;
    for (char c : text) {
        if (c == '\r' || c == '\n' || c == '\t') {
            if (!out.empty() && !prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(c);
            prevSpace = (c == ' ');
        }
    }
    return Trim(out);
}

ComPtr<IDWriteTextLayout> MakeLayout(IDWriteFactory* dw,
                                     std::wstring_view text,
                                     float fontSize,
                                     float maxW,
                                     float maxH,
                                     DWRITE_TEXT_ALIGNMENT align) {
    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dw->CreateTextFormat(
            L"Segoe UI", nullptr,
            DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            fontSize, L"zh-CN", &fmt)) || !fmt) {
        return nullptr;
    }
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dw->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                    fmt.Get(), std::max(1.0f, maxW), std::max(1.0f, maxH), &layout))) {
        return nullptr;
    }
    return layout;
}

} // namespace

std::vector<ImageTextBlock> GroupOcrLines(const std::vector<OcrLine>& lines) {
    std::vector<OcrLine> sorted;
    sorted.reserve(lines.size());
    for (const auto& l : lines) {
        std::string t = TrimUtf8(l.text);
        if (!t.empty() && !l.bounds.empty && l.bounds.Width() > 1.0 && l.bounds.Height() > 1.0) {
            sorted.push_back(OcrLine{std::move(t), l.bounds});
        }
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const OcrLine& a, const OcrLine& b) {
        double h = std::max(a.bounds.Height(), b.bounds.Height());
        if (std::fabs(a.bounds.top - b.bounds.top) > h * 0.4) {
            return a.bounds.top < b.bounds.top;
        }
        return a.bounds.left < b.bounds.left;
    });

    std::vector<ImageTextBlock> blocks;
    std::vector<OcrRect> lastLineRects;
    for (const auto& line : sorted) {
        int mergeIdx = -1;
        for (int i = static_cast<int>(blocks.size()) - 1; i >= 0; --i) {
            if (CanMergeIntoBlock(blocks[static_cast<size_t>(i)], line, lastLineRects[static_cast<size_t>(i)])) {
                mergeIdx = i;
                break;
            }
        }
        if (mergeIdx >= 0) {
            auto& blk = blocks[static_cast<size_t>(mergeIdx)];
            std::wstring prevW = ToWide(blk.sourceText);
            std::wstring nextW = ToWide(line.text);
            if (!prevW.empty() && !nextW.empty() &&
                IsEastAsianChar(prevW.back()) && IsEastAsianChar(nextW.front())) {
                blk.sourceText += line.text;
            } else {
                blk.sourceText.push_back(' ');
                blk.sourceText += line.text;
            }
            blk.bounds.UnionPoint(line.bounds.left, line.bounds.top);
            blk.bounds.UnionPoint(line.bounds.right, line.bounds.bottom);
            blk.avgLineHeight = (blk.avgLineHeight * blk.lineCount + line.bounds.Height()) / (blk.lineCount + 1);
            blk.lineCount += 1;
            lastLineRects[static_cast<size_t>(mergeIdx)] = line.bounds;
        } else {
            ImageTextBlock blk;
            blk.bounds = line.bounds;
            blk.sourceText = line.text;
            blk.avgLineHeight = line.bounds.Height();
            blk.lineCount = 1;
            blocks.push_back(std::move(blk));
            lastLineRects.push_back(line.bounds);
        }
    }
    return blocks;
}

std::string JoinForBatch(const std::vector<ImageTextBlock>& blocks) {
    std::string out;
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += FlattenSingleLine(blocks[i].sourceText);
    }
    return out;
}

std::optional<std::vector<std::string>> SplitBatchResult(std::string_view translated, size_t expectedCount) {
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= translated.size()) {
        size_t nl = translated.find('\n', pos);
        if (nl == std::string_view::npos) {
            parts.push_back(TrimUtf8(translated.substr(pos)));
            break;
        }
        parts.push_back(TrimUtf8(translated.substr(pos, nl - pos)));
        pos = nl + 1;
    }
    while (!parts.empty() && parts.back().empty() && parts.size() > expectedCount) {
        parts.pop_back();
    }
    if (parts.size() != expectedCount) return std::nullopt;
    return parts;
}

RawBitmap RenderTranslatedImage(const RawBitmap& source,
                                const std::vector<ImageTextBlock>& blocks,
                                const CancellationToken& token) {
    if (source.Empty()) throw AppError("无效的原始图像。");
    token.ThrowIfCancelled();

    ComInitializer com(COINIT_MULTITHREADED);

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic) {
        throw AppError("无法初始化系统 WIC 图像组件。");
    }

    ComPtr<ID2D1Factory> d2dFactory;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2dFactory))) || !d2dFactory) {
        throw AppError("无法初始化 Direct2D 工厂。");
    }

    ComPtr<IDWriteFactory> dwrite;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))) || !dwrite) {
        throw AppError("无法初始化 DirectWrite 工厂。");
    }

    // Create opaque premultiplied BGRA WIC bitmap initialized from source.
    std::vector<uint8_t> canvas = source.bgra;
    for (size_t i = 3; i < canvas.size(); i += 4) canvas[i] = 0xFF;

    ComPtr<IWICBitmap> wicBmp;
    if (FAILED(wic->CreateBitmapFromMemory(
            static_cast<UINT>(source.width), static_cast<UINT>(source.height),
            GUID_WICPixelFormat32bppPBGRA,
            static_cast<UINT>(source.width * 4),
            static_cast<UINT>(canvas.size()),
            canvas.data(),
            &wicBmp)) || !wicBmp) {
        throw AppError("无法创建图片渲染画布。");
    }

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1RenderTarget> rt;
    if (FAILED(d2dFactory->CreateWicBitmapRenderTarget(wicBmp.Get(), rtProps, &rt)) || !rt) {
        throw AppError("无法创建 Direct2D 位图渲染目标。");
    }
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush)) || !brush) {
        throw AppError("无法创建绘制画刷。");
    }

    const float imgW = static_cast<float>(source.width);
    const float imgH = static_cast<float>(source.height);

    rt->BeginDraw();
    for (const auto& blk : blocks) {
        token.ThrowIfCancelled();
        std::wstring textW = TrimWide(ToWide(blk.translatedText));
        if (textW.empty() || blk.bounds.empty) continue;

        float pad = std::clamp(static_cast<float>(blk.avgLineHeight) * 0.14f, 2.0f, 6.0f);
        float bx0 = std::clamp(static_cast<float>(blk.bounds.left) - pad, 0.0f, imgW - 1.0f);
        float by0 = std::clamp(static_cast<float>(blk.bounds.top) - pad, 0.0f, imgH - 1.0f);
        float bx1 = std::clamp(static_cast<float>(blk.bounds.right) + pad, bx0 + 2.0f, imgW);
        float by1 = std::clamp(static_cast<float>(blk.bounds.bottom) + pad, by0 + 2.0f, imgH);
        float boxW = bx1 - bx0;
        float boxH = by1 - by0;

        Rgb bg = SampleBackgroundColor(source, blk.bounds);
        Rgb fg = SampleForegroundColor(source, blk.bounds, bg);

        DWRITE_TEXT_ALIGNMENT align = (blk.lineCount == 1 && boxW < imgW * 0.45f)
            ? DWRITE_TEXT_ALIGNMENT_CENTER
            : DWRITE_TEXT_ALIGNMENT_LEADING;

        float innerPadX = std::clamp(boxW * 0.04f, 2.0f, 6.0f);
        float innerPadY = std::clamp(boxH * 0.05f, 1.0f, 4.0f);
        float availW = std::max(4.0f, boxW - innerPadX * 2.0f);
        float availH = std::max(4.0f, boxH - innerPadY * 2.0f);

        float maxFont = std::max(10.0f, std::min(availH * 0.90f, static_cast<float>(blk.avgLineHeight) * 1.12f));
        float minFont = 8.0f;
        float lo = minFont;
        float hi = std::max(minFont, maxFont);
        float bestSize = minFont;

        auto fits = [&](float sz, float wLim, float hLim) -> bool {
            auto layout = MakeLayout(dwrite.Get(), textW, sz, wLim, 4096.0f, align);
            if (!layout) return false;
            DWRITE_TEXT_METRICS m{};
            if (FAILED(layout->GetMetrics(&m))) return false;
            return m.widthIncludingTrailingWhitespace <= wLim + 0.5f && m.height <= hLim + 0.5f;
        };

        for (int iter = 0; iter < 12; ++iter) {
            float mid = (lo + hi) * 0.5f;
            if (fits(mid, availW, availH)) {
                bestSize = mid;
                lo = mid;
            } else {
                hi = mid;
            }
        }

        // If minimum readable font still overflows, allow gentle expansion within image bounds.
        if (!fits(bestSize, availW, availH)) {
            float extraW = std::min(boxW * 0.25f, imgW - bx1);
            float extraH = std::min(std::max(14.0f, boxH * 0.40f), imgH - by1);
            bx1 = std::min(imgW, bx1 + extraW);
            by1 = std::min(imgH, by1 + extraH);
            boxW = bx1 - bx0;
            boxH = by1 - by0;
            availW = std::max(4.0f, boxW - innerPadX * 2.0f);
            availH = std::max(4.0f, boxH - innerPadY * 2.0f);
        }

        D2D1_RECT_F fillRc = D2D1::RectF(bx0, by0, bx1, by1);
        float radius = std::clamp(boxH * 0.16f, 2.0f, 5.0f);

        // Soft 1.5px outer halo to blend cleanly with slightly textured backgrounds.
        D2D1_RECT_F haloRc = D2D1::RectF(std::max(0.0f, bx0 - 1.5f), std::max(0.0f, by0 - 1.5f),
                                         std::min(imgW, bx1 + 1.5f), std::min(imgH, by1 + 1.5f));
        brush->SetColor(ToD2D(bg, 0.55f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(haloRc, radius + 1.0f, radius + 1.0f), brush.Get());

        brush->SetColor(ToD2D(bg, 1.0f));
        rt->FillRoundedRectangle(D2D1::RoundedRect(fillRc, radius, radius), brush.Get());

        auto finalLayout = MakeLayout(dwrite.Get(), textW, bestSize, availW, availH, align);
        if (finalLayout) {
            DWRITE_TEXT_METRICS m{};
            finalLayout->GetMetrics(&m);
            float drawY = by0 + innerPadY + std::max(0.0f, (availH - m.height) * 0.5f);
            rt->PushAxisAlignedClip(fillRc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            brush->SetColor(ToD2D(fg, 1.0f));
            rt->DrawTextLayout(D2D1::Point2F(bx0 + innerPadX, drawY), finalLayout.Get(), brush.Get());
            rt->PopAxisAlignedClip();
        }
    }
    if (FAILED(rt->EndDraw())) {
        throw AppError("渲染翻译图片失败。");
    }

    RawBitmap out;
    out.width = source.width;
    out.height = source.height;
    out.bgra.resize(static_cast<size_t>(source.width) * static_cast<size_t>(source.height) * 4);
    if (FAILED(wicBmp->CopyPixels(nullptr, static_cast<UINT>(source.width * 4),
                                  static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
        throw AppError("读取渲染后的图片像素失败。");
    }
    for (size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 0xFF;
    return out;
}

} // namespace luqri::ImageTranslator
