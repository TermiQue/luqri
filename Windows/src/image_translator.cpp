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

struct RgbF {
    float r = 255.0f;
    float g = 255.0f;
    float b = 255.0f;
};

inline uint8_t ClampU8(float v) noexcept {
    return static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
}

inline Rgb ReadPx(const RawBitmap& img, int x, int y) noexcept {
    x = std::clamp(x, 0, img.width - 1);
    y = std::clamp(y, 0, img.height - 1);
    size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(img.width) + static_cast<size_t>(x)) * 4;
    return Rgb{img.bgra[idx + 2], img.bgra[idx + 1], img.bgra[idx + 0]};
}

inline int ColorDistSq(const Rgb& a, const Rgb& b) noexcept {
    int dr = static_cast<int>(a.r) - static_cast<int>(b.r);
    int dg = static_cast<int>(a.g) - static_cast<int>(b.g);
    int db = static_cast<int>(a.b) - static_cast<int>(b.b);
    return dr * dr + dg * dg + db * db;
}

inline float SrgbToLinear(uint8_t c) noexcept {
    float s = static_cast<float>(c) / 255.0f;
    return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
}

// WCAG 2.1 relative luminance using linearized sRGB.
inline float WcagLuminance(const Rgb& c) noexcept {
    return 0.2126f * SrgbToLinear(c.r) + 0.7152f * SrgbToLinear(c.g) + 0.0722f * SrgbToLinear(c.b);
}

inline float WcagContrastRatio(const Rgb& a, const Rgb& b) noexcept {
    float la = WcagLuminance(a);
    float lb = WcagLuminance(b);
    float hi = std::max(la, lb);
    float lo = std::min(la, lb);
    return (hi + 0.05f) / (lo + 0.05f);
}

uint8_t MedianChannel(std::vector<uint8_t>& vals) noexcept {
    if (vals.empty()) return 255;
    size_t mid = vals.size() / 2;
    std::nth_element(vals.begin(), vals.begin() + static_cast<ptrdiff_t>(mid), vals.end());
    return vals[mid];
}

Rgb MedianRgb(std::vector<Rgb>& pts) noexcept {
    if (pts.empty()) return Rgb{255, 255, 255};
    std::vector<uint8_t> rs, gs, bs;
    rs.reserve(pts.size());
    gs.reserve(pts.size());
    bs.reserve(pts.size());
    for (const auto& p : pts) {
        rs.push_back(p.r);
        gs.push_back(p.g);
        bs.push_back(p.b);
    }
    return Rgb{MedianChannel(rs), MedianChannel(gs), MedianChannel(bs)};
}

std::vector<RgbF> MedianFilter1D(const std::vector<Rgb>& in, int radius) {
    const int n = static_cast<int>(in.size());
    std::vector<RgbF> out(static_cast<size_t>(n));
    if (n == 0) return out;
    radius = std::clamp(radius, 0, std::max(0, n / 2));
    std::vector<uint8_t> rs, gs, bs;
    rs.reserve(static_cast<size_t>(radius * 2 + 1));
    gs.reserve(static_cast<size_t>(radius * 2 + 1));
    bs.reserve(static_cast<size_t>(radius * 2 + 1));
    for (int i = 0; i < n; ++i) {
        rs.clear();
        gs.clear();
        bs.clear();
        int lo = std::max(0, i - radius);
        int hi = std::min(n - 1, i + radius);
        for (int j = lo; j <= hi; ++j) {
            rs.push_back(in[static_cast<size_t>(j)].r);
            gs.push_back(in[static_cast<size_t>(j)].g);
            bs.push_back(in[static_cast<size_t>(j)].b);
        }
        out[static_cast<size_t>(i)] = RgbF{
            static_cast<float>(MedianChannel(rs)),
            static_cast<float>(MedianChannel(gs)),
            static_cast<float>(MedianChannel(bs))
        };
    }
    return out;
}

Rgb QuickPerimeterBg(const RawBitmap& img, const OcrRect& box) {
    int x0 = std::clamp(static_cast<int>(std::floor(box.left)) - 3, 0, img.width - 1);
    int y0 = std::clamp(static_cast<int>(std::floor(box.top)) - 3, 0, img.height - 1);
    int x1 = std::clamp(static_cast<int>(std::ceil(box.right)) + 3, 0, img.width - 1);
    int y1 = std::clamp(static_cast<int>(std::ceil(box.bottom)) + 3, 0, img.height - 1);
    std::vector<Rgb> pts;
    int stepX = std::max(1, (x1 - x0) / 24);
    int stepY = std::max(1, (y1 - y0) / 12);
    for (int x = x0; x <= x1; x += stepX) {
        pts.push_back(ReadPx(img, x, y0));
        pts.push_back(ReadPx(img, x, y1));
    }
    for (int y = y0; y <= y1; y += stepY) {
        pts.push_back(ReadPx(img, x0, y));
        pts.push_back(ReadPx(img, x1, y));
    }
    return MedianRgb(pts);
}

bool PointInsideOtherBlock(int x, int y, size_t selfIdx, const std::vector<ImageTextBlock>& blocks) noexcept {
    for (size_t i = 0; i < blocks.size(); ++i) {
        if (i == selfIdx || blocks[i].bounds.empty) continue;
        const auto& b = blocks[i].bounds;
        if (x >= b.left - 1.0 && x <= b.right + 1.0 && y >= b.top - 1.0 && y <= b.bottom + 1.0) {
            return true;
        }
    }
    return false;
}

struct InpaintResult {
    Rgb medianBg;
    bool isBusy = false;
};

// Erases a rectangular region using Transfinite Interpolation (Coons Patch) driven by
// 1D median-filtered 3px-deep outer border strips, blended with a 2px cosine-feathered edge.
InpaintResult InpaintCoonsPatch(const RawBitmap& source,
                                std::vector<uint8_t>& canvas,
                                int x0, int y0, int x1, int y1,
                                size_t selfIdx,
                                const std::vector<ImageTextBlock>& allBlocks) {
    const int imgW = source.width;
    const int imgH = source.height;
    x0 = std::clamp(x0, 0, imgW - 1);
    y0 = std::clamp(y0, 0, imgH - 1);
    x1 = std::clamp(x1, x0 + 1, imgW);
    y1 = std::clamp(y1, y0 + 1, imgH);
    const int bw = x1 - x0;
    const int bh = y1 - y0;

    auto sampleOutward = [&](int px, int py, int dx, int dy) -> Rgb {
        std::vector<Rgb> ring;
        ring.reserve(4);
        for (int d = 1; d <= 4; ++d) {
            int sx = px + dx * d;
            int sy = py + dy * d;
            if (sx < 0 || sx >= imgW || sy < 0 || sy >= imgH) continue;
            if (PointInsideOtherBlock(sx, sy, selfIdx, allBlocks)) continue;
            ring.push_back(ReadPx(source, sx, sy));
        }
        if (!ring.empty()) return MedianRgb(ring);
        return ReadPx(source, std::clamp(px + dx * 2, 0, imgW - 1), std::clamp(py + dy * 2, 0, imgH - 1));
    };

    std::vector<Rgb> rawTop(static_cast<size_t>(bw));
    std::vector<Rgb> rawBot(static_cast<size_t>(bw));
    std::vector<Rgb> rawLeft(static_cast<size_t>(bh));
    std::vector<Rgb> rawRight(static_cast<size_t>(bh));

    std::vector<Rgb> tbBorder;
    tbBorder.reserve(static_cast<size_t>(bw * 2));
    std::vector<Rgb> allBorder;
    allBorder.reserve(static_cast<size_t>((bw + bh) * 2));

    for (int i = 0; i < bw; ++i) {
        rawTop[static_cast<size_t>(i)] = sampleOutward(x0 + i, y0, 0, -1);
        rawBot[static_cast<size_t>(i)] = sampleOutward(x0 + i, y1 - 1, 0, 1);
        tbBorder.push_back(rawTop[static_cast<size_t>(i)]);
        tbBorder.push_back(rawBot[static_cast<size_t>(i)]);
        allBorder.push_back(rawTop[static_cast<size_t>(i)]);
        allBorder.push_back(rawBot[static_cast<size_t>(i)]);
    }
    Rgb medTB = MedianRgb(tbBorder);
    for (int j = 0; j < bh; ++j) {
        Rgb lc = sampleOutward(x0, y0 + j, -1, 0);
        Rgb rc = sampleOutward(x1 - 1, y0 + j, 1, 0);
        // For horizontal text blocks, left/right borders can occasionally clip an adjacent glyph
        // or partial word stroke; reject strong outliers relative to top/bottom background median.
        if (bw > bh) {
            if (ColorDistSq(lc, medTB) > 65 * 65 * 3) lc = rawTop.front();
            if (ColorDistSq(rc, medTB) > 65 * 65 * 3) rc = rawTop.back();
        }
        rawLeft[static_cast<size_t>(j)] = lc;
        rawRight[static_cast<size_t>(j)] = rc;
        allBorder.push_back(lc);
        allBorder.push_back(rc);
    }

    // Measure high-frequency local roughness along borders (smooth gradients have near-zero local diff,
    // while striped/noisy/photographic backgrounds have high local diff).
    double roughSum = 0.0;
    int roughCnt = 0;
    auto accumRough = [&](const std::vector<Rgb>& v) {
        for (size_t i = 1; i < v.size(); ++i) {
            roughSum += std::sqrt(static_cast<double>(ColorDistSq(v[i], v[i - 1])) / 3.0);
            ++roughCnt;
        }
    };
    accumRough(rawTop);
    accumRough(rawBot);
    accumRough(rawLeft);
    accumRough(rawRight);
    float localRoughness = (roughCnt > 0) ? static_cast<float>(roughSum / roughCnt) : 0.0f;

    // Check if top and bottom borders are tightly correlated (vertical stripes / vertical patterns).
    double tbDiffSum = 0.0;
    for (int i = 0; i < bw; ++i) {
        tbDiffSum += std::sqrt(static_cast<double>(ColorDistSq(rawTop[static_cast<size_t>(i)], rawBot[static_cast<size_t>(i)])) / 3.0);
    }
    bool verticalStripePattern = (localRoughness > 12.0f && bw > 0 && (tbDiffSum / bw) < localRoughness * 0.45);

    Rgb medBg = (bw > bh) ? medTB : MedianRgb(allBorder);
    int radX = verticalStripePattern ? 0 : std::clamp(bw / 24, 1, 6);
    int radY = std::clamp(bh / 14, 1, 5);
    if (localRoughness > 12.0f && !verticalStripePattern) {
        radX = std::min(bw / 2, radX * 2);
        radY = std::min(bh / 2, radY * 2);
    }

    auto top = MedianFilter1D(rawTop, radX);
    auto bot = MedianFilter1D(rawBot, radX);
    auto left = MedianFilter1D(rawLeft, radY);
    auto right = MedianFilter1D(rawRight, radY);

    auto avgF = [](const RgbF& a, const RgbF& b) -> RgbF {
        return {(a.r + b.r) * 0.5f, (a.g + b.g) * 0.5f, (a.b + b.b) * 0.5f};
    };
    RgbF c00 = avgF(top.front(), left.front());
    RgbF c10 = avgF(top.back(), right.front());
    RgbF c01 = avgF(bot.front(), left.back());
    RgbF c11 = avgF(bot.back(), right.back());

    bool isBusy = (localRoughness > 14.0f);
    // For vertical stripes, preserve the exact stripe geometry (no flat scrim) and rely on halo for readability.
    float scrimMix = (isBusy && !verticalStripePattern) ? 0.48f : 0.0f;
    float featherPx = (bw >= 12 && bh >= 12) ? 2.5f : 1.0f;

    for (int j = 0; j < bh; ++j) {
        float v = (bh > 1) ? static_cast<float>(j) / static_cast<float>(bh - 1) : 0.5f;
        float distY = static_cast<float>(std::min(j, bh - 1 - j));
        const RgbF& lv = left[static_cast<size_t>(j)];
        const RgbF& rv = right[static_cast<size_t>(j)];

        for (int i = 0; i < bw; ++i) {
            float u = (bw > 1) ? static_cast<float>(i) / static_cast<float>(bw - 1) : 0.5f;
            const RgbF& tu = top[static_cast<size_t>(i)];
            const RgbF& bu = bot[static_cast<size_t>(i)];

            float pr = 0.0f, pg = 0.0f, pb = 0.0f;
            if (verticalStripePattern) {
                pr = (1.0f - v) * tu.r + v * bu.r;
                pg = (1.0f - v) * tu.g + v * bu.g;
                pb = (1.0f - v) * tu.b + v * bu.b;
            } else {
                auto coons = [&](float T, float B, float L, float R,
                                 float p00, float p10, float p01, float p11) -> float {
                    float bilinear = (1.0f - u) * (1.0f - v) * p00 +
                                     u * (1.0f - v) * p10 +
                                     (1.0f - u) * v * p01 +
                                     u * v * p11;
                    return (1.0f - v) * T + v * B + (1.0f - u) * L + u * R - bilinear;
                };
                pr = coons(tu.r, bu.r, lv.r, rv.r, c00.r, c10.r, c01.r, c11.r);
                pg = coons(tu.g, bu.g, lv.g, rv.g, c00.g, c10.g, c01.g, c11.g);
                pb = coons(tu.b, bu.b, lv.b, rv.b, c00.b, c10.b, c01.b, c11.b);
            }

            if (scrimMix > 0.0f) {
                pr = pr * (1.0f - scrimMix) + static_cast<float>(medBg.r) * scrimMix;
                pg = pg * (1.0f - scrimMix) + static_cast<float>(medBg.g) * scrimMix;
                pb = pb * (1.0f - scrimMix) + static_cast<float>(medBg.b) * scrimMix;
            }

            float distX = static_cast<float>(std::min(i, bw - 1 - i));
            float edgeDist = std::min(distX, distY);
            float alpha = 1.0f;
            if (edgeDist < featherPx) {
                float t = edgeDist / featherPx;
                // Smoothstep/cosine ramp hides patch boundary seams.
                alpha = 0.5f - 0.5f * std::cos(t * 3.14159265f);
            }

            size_t idx = (static_cast<size_t>(y0 + j) * static_cast<size_t>(imgW) + static_cast<size_t>(x0 + i)) * 4;
            float ob = static_cast<float>(canvas[idx + 0]);
            float og = static_cast<float>(canvas[idx + 1]);
            float or_ = static_cast<float>(canvas[idx + 2]);
            canvas[idx + 0] = ClampU8(ob * (1.0f - alpha) + pb * alpha);
            canvas[idx + 1] = ClampU8(og * (1.0f - alpha) + pg * alpha);
            canvas[idx + 2] = ClampU8(or_ * (1.0f - alpha) + pr * alpha);
            canvas[idx + 3] = 0xFF;
        }
    }

    return InpaintResult{medBg, isBusy};
}

struct ForegroundStyle {
    Rgb color;
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
};

ForegroundStyle EstimateForegroundStyle(const RawBitmap& source, const OcrRect& box,
                                        const Rgb& bg, float fontSizeHint) {
    int x0 = std::clamp(static_cast<int>(std::floor(box.left)), 0, source.width - 1);
    int y0 = std::clamp(static_cast<int>(std::floor(box.top)), 0, source.height - 1);
    int x1 = std::clamp(static_cast<int>(std::ceil(box.right)), 0, source.width - 1);
    int y1 = std::clamp(static_cast<int>(std::ceil(box.bottom)), 0, source.height - 1);

    struct Sample {
        int distSq;
        Rgb color;
    };
    std::vector<Sample> samples;
    int stepX = std::max(1, (x1 - x0) / 48);
    int stepY = std::max(1, (y1 - y0) / 32);
    int maxDistSq = 0;
    for (int y = y0; y <= y1; y += stepY) {
        for (int x = x0; x <= x1; x += stepX) {
            Rgb c = ReadPx(source, x, y);
            int d = ColorDistSq(c, bg);
            if (d > maxDistSq) maxDistSq = d;
            samples.push_back({d, c});
        }
    }

    auto bestFallback = [&]() -> Rgb {
        Rgb dark{20, 20, 22};
        Rgb light{248, 248, 250};
        return (WcagContrastRatio(dark, bg) >= WcagContrastRatio(light, bg)) ? dark : light;
    };

    ForegroundStyle out{bestFallback(), DWRITE_FONT_WEIGHT_NORMAL};
    if (samples.empty() || maxDistSq < 18 * 18 * 3) return out;

    // Estimate ink coverage strictly inside active (non-space) glyph columns to detect bold weight reliably.
    // Note: Microsoft YaHei UI has only Normal (400) and Bold (700), so emit BOLD (700) directly.
    int inkThreshSq = std::max(28 * 28 * 3, static_cast<int>(maxDistSq * 0.25));
    int coreThreshSq = std::max(40 * 40 * 3, static_cast<int>(maxDistSq * 0.62));
    std::vector<Rgb> coreInkPts;
    size_t activeColPixels = 0;
    size_t activeColInk = 0;
    for (int x = x0; x <= x1; x += stepX) {
        size_t colInk = 0;
        size_t colTot = 0;
        for (int y = y0; y <= y1; y += stepY) {
            Rgb c = ReadPx(source, x, y);
            int d = ColorDistSq(c, bg);
            ++colTot;
            if (d >= inkThreshSq) ++colInk;
            if (d >= coreThreshSq) coreInkPts.push_back(c);
        }
        if (colInk > 0) {
            activeColPixels += colTot;
            activeColInk += colInk;
        }
    }
    if (activeColPixels > 0) {
        float glyphInkRatio = static_cast<float>(activeColInk) / static_cast<float>(activeColPixels);
        if (glyphInkRatio > 0.315f) out.weight = DWRITE_FONT_WEIGHT_BOLD;
    }

    // Use top 4-6% farthest glyph core pixels so thin antialiased strokes stay crisp rather than washed-out gray.
    Rgb fg;
    if (coreInkPts.size() >= 4) {
        fg = MedianRgb(coreInkPts);
    } else {
        size_t topCount = std::max<size_t>(1, samples.size() / 20);
        std::nth_element(samples.begin(),
                         samples.begin() + static_cast<ptrdiff_t>(topCount - 1),
                         samples.end(),
                         [](const Sample& a, const Sample& b) { return a.distSq > b.distSq; });
        std::vector<Rgb> inkPts;
        inkPts.reserve(topCount);
        for (size_t i = 0; i < topCount; ++i) inkPts.push_back(samples[i].color);
        fg = MedianRgb(inkPts);
    }

    // Preserve the original sampled ink color whenever it meets WCAG UI/large-text contrast (>= 3.0),
    // which keeps white text on accent buttons (e.g. #007AFF) and intentional muted grays intact.
    (void)fontSizeHint;
    if (WcagContrastRatio(fg, bg) >= 3.0f) {
        out.color = fg;
    } else {
        out.color = bestFallback();
    }
    return out;
}

bool ContainsCjk(std::wstring_view w) noexcept {
    for (wchar_t ch : w) {
        if ((ch >= 0x2E80 && ch <= 0x9FFF) ||
            (ch >= 0xAC00 && ch <= 0xD7AF) ||
            (ch >= 0xF900 && ch <= 0xFAFF)) {
            return true;
        }
    }
    return false;
}

bool IsListStart(std::wstring_view w) noexcept {
    if (w.empty()) return false;
    if (w[0] == L'\u2022' || w[0] == L'\u30FB' || w[0] == L'\u25CF' || w[0] == L'\u25CB') return true;
    if (w.size() >= 2 && (w[0] == L'-' || w[0] == L'*') && w[1] == L' ') return true;
    if (w[0] >= 0x2460 && w[0] <= 0x249B) return true;
    if (w[0] >= L'0' && w[0] <= L'9') {
        size_t lim = std::min<size_t>(4, w.size());
        for (size_t i = 1; i < lim; ++i) {
            if (w[i] == L'.' || w[i] == L')' || w[i] == L'\u3001' || w[i] == L'\uFF0E') return true;
            if (w[i] < L'0' || w[i] > L'9') break;
        }
    }
    return false;
}

bool EndsWithColonOrHardStop(std::wstring_view w) noexcept {
    if (w.empty()) return false;
    wchar_t c = w.back();
    return c == L':' || c == L'\uFF1A';
}

bool CanMergeIntoBlock(const ImageTextBlock& block,
                       const OcrLine& line,
                       const OcrRect& lastLineRect,
                       const Rgb* blockBg,
                       const Rgb* lineBg) noexcept {
    if (block.bounds.empty || line.bounds.empty || lastLineRect.empty) return false;
    double h1 = lastLineRect.Height();
    double h2 = line.bounds.Height();
    double maxH = std::max(h1, h2);
    double minH = std::min(h1, h2);
    if (maxH <= 0.0 || minH < maxH * 0.68) return false;

    double vGap = line.bounds.top - lastLineRect.bottom;
    if (vGap < -maxH * 0.30 || vGap > maxH * 0.72) return false;

    // Require consistent background color when available (prevents merging header banner with body text).
    if (blockBg && lineBg && ColorDistSq(*blockBg, *lineBg) > 32 * 32 * 3) return false;

    double overlapLeft = std::max(block.bounds.left, line.bounds.left);
    double overlapRight = std::min(block.bounds.right, line.bounds.right);
    double overlapW = std::max(0.0, overlapRight - overlapLeft);
    double minW = std::min(block.bounds.Width(), line.bounds.Width());
    if (minW <= 0.0 || overlapW < minW * 0.45) return false;

    double leftDiff = std::fabs(line.bounds.left - block.bounds.left);
    double center1 = (block.bounds.left + block.bounds.right) * 0.5;
    double center2 = (line.bounds.left + line.bounds.right) * 0.5;
    double centerDiff = std::fabs(center2 - center1);
    if (leftDiff > maxH * 1.35 && centerDiff > maxH * 0.80) return false;

    // Don't merge a very short title/heading above a wide paragraph (or vice versa) if not centered.
    if (leftDiff <= maxH * 0.6 && lastLineRect.Width() < line.bounds.Width() * 0.55) return false;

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
                                     const wchar_t* fontFamily,
                                     DWRITE_FONT_WEIGHT weight,
                                     float fontSize,
                                     float maxW,
                                     float maxH,
                                     DWRITE_TEXT_ALIGNMENT align) {
    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dw->CreateTextFormat(
            fontFamily, nullptr,
            weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            fontSize, L"zh-CN", &fmt)) || !fmt) {
        return nullptr;
    }
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
    fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, fontSize * 1.18f, fontSize * 0.94f);

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dw->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                                    fmt.Get(), std::max(1.0f, maxW), std::max(1.0f, maxH), &layout))) {
        return nullptr;
    }
    return layout;
}

D2D1_COLOR_F ToD2D(const Rgb& c, float alpha = 1.0f) noexcept {
    return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, alpha);
}

} // namespace

std::vector<ImageTextBlock> GroupOcrLines(const std::vector<OcrLine>& lines, const RawBitmap* source) {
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

    const bool hasSrc = (source != nullptr && !source->Empty());
    std::vector<ImageTextBlock> blocks;
    std::vector<OcrRect> lastLineRects;
    std::vector<Rgb> blockBgs;
    std::vector<std::vector<double>> blockLefts;
    std::vector<std::vector<double>> blockCenters;

    for (const auto& line : sorted) {
        std::wstring lineW = ToWide(line.text);
        bool startsList = IsListStart(lineW);
        Rgb lineBg{};
        if (hasSrc) lineBg = QuickPerimeterBg(*source, line.bounds);

        int mergeIdx = -1;
        if (!startsList) {
            for (int i = static_cast<int>(blocks.size()) - 1; i >= 0; --i) {
                std::wstring prevW = ToWide(blocks[static_cast<size_t>(i)].sourceText);
                if (EndsWithColonOrHardStop(prevW)) continue;
                if (CanMergeIntoBlock(blocks[static_cast<size_t>(i)], line, lastLineRects[static_cast<size_t>(i)],
                                      hasSrc ? &blockBgs[static_cast<size_t>(i)] : nullptr,
                                      hasSrc ? &lineBg : nullptr)) {
                    mergeIdx = i;
                    break;
                }
            }
        }

        if (mergeIdx >= 0) {
            size_t mi = static_cast<size_t>(mergeIdx);
            auto& blk = blocks[mi];
            std::wstring prevW = ToWide(blk.sourceText);
            if (!prevW.empty() && !lineW.empty() && ContainsCjk(prevW.substr(prevW.size() - 1)) &&
                ContainsCjk(lineW.substr(0, 1))) {
                blk.sourceText += line.text;
            } else {
                blk.sourceText.push_back(' ');
                blk.sourceText += line.text;
            }
            blk.bounds.UnionPoint(line.bounds.left, line.bounds.top);
            blk.bounds.UnionPoint(line.bounds.right, line.bounds.bottom);
            blk.avgLineHeight = (blk.avgLineHeight * blk.lineCount + line.bounds.Height()) / (blk.lineCount + 1);
            blk.lineCount += 1;
            lastLineRects[mi] = line.bounds;
            blockLefts[mi].push_back(line.bounds.left);
            blockCenters[mi].push_back((line.bounds.left + line.bounds.right) * 0.5);
        } else {
            ImageTextBlock blk;
            blk.bounds = line.bounds;
            blk.sourceText = line.text;
            blk.avgLineHeight = line.bounds.Height();
            blk.lineCount = 1;
            blocks.push_back(std::move(blk));
            lastLineRects.push_back(line.bounds);
            blockBgs.push_back(lineBg);
            blockLefts.push_back({line.bounds.left});
            blockCenters.push_back({(line.bounds.left + line.bounds.right) * 0.5});
        }
    }

    // Detect centered vs left-aligned blocks.
    auto spread = [](const std::vector<double>& xs) -> double {
        if (xs.size() <= 1) return 0.0;
        auto [mn, mx] = std::minmax_element(xs.begin(), xs.end());
        return *mx - *mn;
    };
    double imgCenterX = hasSrc ? static_cast<double>(source->width) * 0.5 : 0.0;
    double imgW = hasSrc ? static_cast<double>(source->width) : 0.0;

    for (size_t i = 0; i < blocks.size(); ++i) {
        if (blocks[i].lineCount >= 2) {
            double ls = spread(blockLefts[i]);
            double cs = spread(blockCenters[i]);
            blocks[i].centered = (ls > 6.0 && cs < ls * 0.55);
        } else if (hasSrc) {
            double cx = (blocks[i].bounds.left + blocks[i].bounds.right) * 0.5;
            bool nearImgCenter = std::fabs(cx - imgCenterX) < imgW * 0.06;
            bool shortStandalone = blocks[i].bounds.Width() < imgW * 0.42 &&
                                   blocks[i].bounds.left > imgW * 0.12 &&
                                   blocks[i].bounds.right < imgW * 0.88;
            // Detect centered labels inside bounded UI pills/buttons (even when right-aligned in a dialog).
            bool insideSymmetricButton = false;
            int midY = std::clamp(static_cast<int>((blocks[i].bounds.top + blocks[i].bounds.bottom) * 0.5), 0, source->height - 1);
            int maxScan = std::max(40, static_cast<int>(blocks[i].avgLineHeight * 3.5));
            int leftDist = -1, rightDist = -1;
            int lx0 = std::clamp(static_cast<int>(blocks[i].bounds.left) - 2, 0, source->width - 1);
            int rx0 = std::clamp(static_cast<int>(blocks[i].bounds.right) + 2, 0, source->width - 1);
            for (int d = 1; d <= maxScan && lx0 - d >= 0; ++d) {
                if (ColorDistSq(ReadPx(*source, lx0 - d, midY), blockBgs[i]) > 35 * 35 * 3) {
                    leftDist = d;
                    break;
                }
            }
            for (int d = 1; d <= maxScan && rx0 + d < source->width; ++d) {
                if (ColorDistSq(ReadPx(*source, rx0 + d, midY), blockBgs[i]) > 35 * 35 * 3) {
                    rightDist = d;
                    break;
                }
            }
            if (leftDist > 0 && rightDist > 0) {
                int hi = std::max(leftDist, rightDist);
                int lo = std::min(leftDist, rightDist);
                insideSymmetricButton = (hi - lo <= 10 || lo >= static_cast<int>(hi * 0.6));
            }
            blocks[i].centered = nearImgCenter || shortStandalone || insideSymmetricButton;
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

    const int imgW = source.width;
    const int imgH = source.height;
    const float fImgW = static_cast<float>(imgW);
    const float fImgH = static_cast<float>(imgH);

    struct PreparedBlock {
        size_t index = 0;
        std::wstring textW;
        const wchar_t* fontFamily = L"Segoe UI";
        DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
        DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING;
        float bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
        float fontSize = 12.0f;
        float padX = 2.0f;
        float padY = 1.0f;
        Rgb bg{};
        Rgb fg{};
        bool isBusy = false;
    };

    std::vector<PreparedBlock> prepared;
    prepared.reserve(blocks.size());

    // Pre-pass: estimate final box bounds (with collision-aware expansion) before inpainting.
    for (size_t i = 0; i < blocks.size(); ++i) {
        token.ThrowIfCancelled();
        const auto& blk = blocks[i];
        std::wstring textW = TrimWide(ToWide(blk.translatedText));
        if (textW.empty() || blk.bounds.empty) continue;

        float pad = std::clamp(static_cast<float>(blk.avgLineHeight) * 0.16f, 2.0f, 6.0f);
        float bx0 = std::clamp(static_cast<float>(blk.bounds.left) - pad, 0.0f, fImgW - 2.0f);
        float by0 = std::clamp(static_cast<float>(blk.bounds.top) - pad, 0.0f, fImgH - 2.0f);
        float bx1 = std::clamp(static_cast<float>(blk.bounds.right) + pad, bx0 + 2.0f, fImgW);
        float by1 = std::clamp(static_cast<float>(blk.bounds.bottom) + pad, by0 + 2.0f, fImgH);

        // Compute neighbor-safe clearance for gentle expansion.
        float safeLeft = 0.0f, safeRight = fImgW, safeBottom = fImgH;
        for (size_t j = 0; j < blocks.size(); ++j) {
            if (j == i || blocks[j].bounds.empty) continue;
            const auto& ob = blocks[j].bounds;
            bool vOverlap = (ob.bottom > by0 + 1.0 && ob.top < by1 - 1.0);
            bool hOverlap = (ob.right > bx0 + 1.0 && ob.left < bx1 - 1.0);
            if (vOverlap && ob.left >= blk.bounds.right - 1.0) {
                safeRight = std::min(safeRight, static_cast<float>(ob.left) - 4.0f);
            }
            if (vOverlap && ob.right <= blk.bounds.left + 1.0) {
                safeLeft = std::max(safeLeft, static_cast<float>(ob.right) + 4.0f);
            }
            if (hOverlap && ob.top >= blk.bounds.bottom - 1.0) {
                safeBottom = std::min(safeBottom, static_cast<float>(ob.top) - 4.0f);
            }
        }
        safeRight = std::max(bx1, safeRight);
        safeLeft = std::min(bx0, safeLeft);
        safeBottom = std::max(by1, safeBottom);

        const wchar_t* fontFamily = ContainsCjk(textW) ? L"Microsoft YaHei UI" : L"Segoe UI";
        DWRITE_TEXT_ALIGNMENT align = blk.centered ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING;
        Rgb quickBg = QuickPerimeterBg(source, blk.bounds);

        // Also clamp safe expansion against strong UI color boundaries (e.g. button or header edges).
        int midY = std::clamp(static_cast<int>((by0 + by1) * 0.5f), 0, imgH - 1);
        int midX = std::clamp(static_cast<int>((bx0 + bx1) * 0.5f), 0, imgW - 1);
        for (int x = static_cast<int>(bx1) + 1; x < static_cast<int>(safeRight); ++x) {
            if (ColorDistSq(ReadPx(source, x, midY), quickBg) > 42 * 42 * 3) {
                safeRight = std::max(bx1, static_cast<float>(x - 2));
                break;
            }
        }
        for (int x = static_cast<int>(bx0) - 1; x > static_cast<int>(safeLeft); --x) {
            if (ColorDistSq(ReadPx(source, x, midY), quickBg) > 42 * 42 * 3) {
                safeLeft = std::min(bx0, static_cast<float>(x + 2));
                break;
            }
        }
        for (int y = static_cast<int>(by1) + 1; y < static_cast<int>(safeBottom); ++y) {
            if (ColorDistSq(ReadPx(source, midX, y), quickBg) > 42 * 42 * 3) {
                safeBottom = std::max(by1, static_cast<float>(y - 2));
                break;
            }
        }
        ForegroundStyle style = EstimateForegroundStyle(source, blk.bounds, quickBg, static_cast<float>(blk.avgLineHeight));

        auto fitSize = [&](float wLim, float hLim, float minF, float maxF) -> std::pair<float, bool> {
            float lo = minF;
            float hi = std::max(minF, maxF);
            float best = minF;
            bool ok = false;
            for (int iter = 0; iter < 12; ++iter) {
                float mid = (lo + hi) * 0.5f;
                auto layout = MakeLayout(dwrite.Get(), textW, fontFamily, style.weight, mid, wLim, 4096.0f, align);
                DWRITE_TEXT_METRICS m{};
                if (layout && SUCCEEDED(layout->GetMetrics(&m)) &&
                    m.widthIncludingTrailingWhitespace <= wLim + 0.5f &&
                    m.height <= hLim + 0.5f) {
                    best = mid;
                    ok = true;
                    lo = mid;
                } else {
                    hi = mid;
                }
            }
            return {best, ok};
        };

        float boxW = bx1 - bx0;
        float boxH = by1 - by0;
        float padX = std::clamp(boxW * 0.03f, 2.0f, 5.0f);
        float padY = std::clamp(boxH * 0.04f, 1.0f, 3.0f);
        float maxFont = std::clamp(static_cast<float>(blk.avgLineHeight) * 1.05f, 10.0f, std::max(10.0f, (boxH - padY * 2.0f) * 0.94f));
        float minComfortFont = std::min(maxFont, std::max(10.0f, static_cast<float>(blk.avgLineHeight) * 0.62f));

        auto [fontSz, fits] = fitSize(std::max(4.0f, boxW - padX * 2.0f),
                                      std::max(4.0f, boxH - padY * 2.0f),
                                      minComfortFont, maxFont);
        if (!fits) {
            // Try gentle collision-safe expansion so text stays readable.
            float wantExtraW = std::min(boxW * 0.35f, (safeRight - bx1) + (bx0 - safeLeft));
            if (blk.centered) {
                float half = wantExtraW * 0.5f;
                float addL = std::min(half, bx0 - safeLeft);
                float addR = std::min(wantExtraW - addL, safeRight - bx1);
                bx0 -= addL;
                bx1 += addR;
            } else {
                bx1 += std::min(boxW * 0.35f, safeRight - bx1);
            }
            by1 += std::min(std::max(14.0f, boxH * 0.50f), safeBottom - by1);
            boxW = bx1 - bx0;
            boxH = by1 - by0;
            auto [sz2, ok2] = fitSize(std::max(4.0f, boxW - padX * 2.0f),
                                      std::max(4.0f, boxH - padY * 2.0f),
                                      8.0f, maxFont);
            fontSz = sz2;
            (void)ok2;
        }

        // Re-check contrast using the actual fitted font size.
        style = EstimateForegroundStyle(source, blk.bounds, quickBg, fontSz);

        prepared.push_back(PreparedBlock{
            i, std::move(textW), fontFamily, style.weight, align,
            bx0, by0, bx1, by1, fontSz, padX, padY,
            quickBg, style.color, false
        });
    }

    // Pass 1: Inpaint ALL original text regions onto canvas first (no overlap-erase bugs).
    std::vector<uint8_t> canvas = source.bgra;
    for (size_t i = 3; i < canvas.size(); i += 4) canvas[i] = 0xFF;

    for (auto& pb : prepared) {
        token.ThrowIfCancelled();
        InpaintResult ir = InpaintCoonsPatch(
            source, canvas,
            static_cast<int>(std::floor(pb.bx0)),
            static_cast<int>(std::floor(pb.by0)),
            static_cast<int>(std::ceil(pb.bx1)),
            static_cast<int>(std::ceil(pb.by1)),
            pb.index, blocks);
        pb.bg = ir.medianBg;
        pb.isBusy = ir.isBusy;
        // Re-verify foreground contrast against actual inpainted background median.
        if (WcagContrastRatio(pb.fg, pb.bg) < 3.0f) {
            Rgb dark{20, 20, 22};
            Rgb light{248, 248, 250};
            pb.fg = (WcagContrastRatio(dark, pb.bg) >= WcagContrastRatio(light, pb.bg)) ? dark : light;
        }
    }

    // Pass 2: Upload inpainted canvas to WIC and render all translated text via Direct2D/DirectWrite.
    ComPtr<IWICBitmap> wicBmp;
    if (FAILED(wic->CreateBitmapFromMemory(
            static_cast<UINT>(imgW), static_cast<UINT>(imgH),
            GUID_WICPixelFormat32bppPBGRA,
            static_cast<UINT>(imgW * 4),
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

    rt->BeginDraw();
    for (const auto& pb : prepared) {
        token.ThrowIfCancelled();
        float availW = std::max(4.0f, (pb.bx1 - pb.bx0) - pb.padX * 2.0f);
        float availH = std::max(4.0f, (pb.by1 - pb.by0) - pb.padY * 2.0f);
        auto layout = MakeLayout(dwrite.Get(), pb.textW, pb.fontFamily, pb.weight,
                                 pb.fontSize, availW, availH, pb.align);
        if (!layout) continue;

        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        float drawX = pb.bx0 + pb.padX;
        float vRatio = (blocks[pb.index].lineCount >= 2) ? 0.25f : 0.5f;
        float drawY = pb.by0 + pb.padY + std::max(0.0f, (availH - m.height) * vRatio);

        D2D1_RECT_F clipRc = D2D1::RectF(pb.bx0, pb.by0, pb.bx1, pb.by1);
        rt->PushAxisAlignedClip(clipRc, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if (pb.isBusy) {
            Rgb halo = (WcagLuminance(pb.fg) > 0.5f) ? Rgb{10, 12, 18} : Rgb{250, 248, 244};
            brush->SetColor(ToD2D(halo, 0.58f));
            static constexpr float kOff[8][2] = {
                {-1.3f, 0}, {1.3f, 0}, {0, -1.3f}, {0, 1.3f},
                {-0.95f, -0.95f}, {0.95f, -0.95f}, {-0.95f, 0.95f}, {0.95f, 0.95f}
            };
            for (const auto& o : kOff) {
                rt->DrawTextLayout(D2D1::Point2F(drawX + o[0], drawY + o[1]), layout.Get(), brush.Get());
            }
        }

        brush->SetColor(ToD2D(pb.fg, 1.0f));
        rt->DrawTextLayout(D2D1::Point2F(drawX, drawY), layout.Get(), brush.Get());
        rt->PopAxisAlignedClip();
    }
    if (FAILED(rt->EndDraw())) {
        throw AppError("渲染翻译图片失败。");
    }

    RawBitmap out;
    out.width = imgW;
    out.height = imgH;
    out.bgra.resize(static_cast<size_t>(imgW) * static_cast<size_t>(imgH) * 4);
    if (FAILED(wicBmp->CopyPixels(nullptr, static_cast<UINT>(imgW * 4),
                                  static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
        throw AppError("读取渲染后的图片像素失败。");
    }
    for (size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 0xFF;
    return out;
}

} // namespace luqri::ImageTranslator
