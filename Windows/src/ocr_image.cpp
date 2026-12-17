#include "ocr_image.hpp"
#include "crypto_http.hpp"
#include "json.hpp"

#include <wincodec.h>

namespace luqri {

namespace {

constexpr int kMinimumDimension  = 256;
constexpr size_t kMaxFormBytes   = 8'000'000;
constexpr size_t kMaxAliyunBytes = 10'000'000;

uint32_t FirstCodepoint(std::wstring_view w) noexcept {
    if (w.empty()) return 0;
    uint32_t c0 = w[0];
    if (c0 >= 0xD800 && c0 <= 0xDBFF && w.size() > 1 && w[1] >= 0xDC00 && w[1] <= 0xDFFF) {
        return 0x10000u + (((c0 - 0xD800u) << 10) | (w[1] - 0xDC00u));
    }
    return c0;
}

uint32_t LastCodepoint(std::wstring_view w) noexcept {
    if (w.empty()) return 0;
    uint32_t last = w.back();
    if (last >= 0xDC00 && last <= 0xDFFF && w.size() > 1) {
        uint32_t hi = w[w.size() - 2];
        if (hi >= 0xD800 && hi <= 0xDBFF) {
            return 0x10000u + (((hi - 0xD800u) << 10) | (last - 0xDC00u));
        }
    }
    return last;
}

bool IsEastAsian(uint32_t cp) noexcept {
    return (cp >= 0x3000 && cp <= 0x30FF) ||
           (cp >= 0x3400 && cp <= 0x9FFF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0x20000 && cp <= 0x323AF);
}

bool IsUnicodeNumberChar(wchar_t ch) noexcept {
    if ((ch >= L'0' && ch <= L'9') || (ch >= 0xFF10 && ch <= 0xFF19)) return true;
    if ((ch >= 0x2160 && ch <= 0x2188) || (ch >= 0x2460 && ch <= 0x249B) ||
        (ch >= 0x24EA && ch <= 0x24FF) || (ch >= 0x00B2 && ch <= 0x00BE)) {
        return true;
    }
    WORD ctype = 0;
    if (GetStringTypeW(CT_CTYPE1, &ch, 1, &ctype) && (ctype & C1_DIGIT) != 0) {
        return true;
    }
    return false;
}

bool IsListItem(std::wstring_view w) noexcept {
    if (w.empty()) return false;
    if (w[0] == L'\u2022' || w[0] == L'\u30FB') return true;
    if (w.size() >= 2 && w[0] == L'-' && w[1] == L' ') return true;
    if (IsUnicodeNumberChar(w[0])) {
        // Enclosed/period numbers like ①..⑳ or ⒈..⒛ already carry their own delimiter
        if (w[0] >= 0x2460 && w[0] <= 0x249B) return true;
        size_t lim = std::min<size_t>(5, w.size());
        for (size_t i = 0; i < lim; ++i) {
            wchar_t c = w[i];
            if (c == L'.' || c == L'\uFF0E' || c == L'\u3001' || c == L')' || c == L'\uFF09') return true;
        }
    }
    return false;
}

std::string LineSeparator(const OcrLine& previous, const OcrLine& next) {
    const auto& first = previous.bounds;
    const auto& second = next.bounds;
    if (first.empty || second.empty) return "\n";
    double height = std::max(first.Height(), second.Height());
    if (height <= 0.0) return "\n";

    double advance = (second.top + second.Height() * 0.5) - (first.top + first.Height() * 0.5);
    if (advance < -height * 0.5 || (second.top - first.bottom) > height * 0.9) return "\n\n";

    bool continuesLine = advance > height * 0.55 && advance < height * 1.85 &&
                         first.Width() >= height * 5.0 &&
                         first.right >= second.right - height * 0.6 &&
                         std::min(first.Height(), second.Height()) >= height * 0.75;

    std::wstring prevW = ToWide(previous.text);
    std::wstring nextW = ToWide(next.text);
    if (prevW.empty() || nextW.empty()) return "\n";

    if (!continuesLine ||
        std::abs(second.left - first.left) >= height * 0.45 ||
        IsListItem(prevW) || IsListItem(nextW) ||
        prevW.back() == L':' || prevW.back() == L'\uFF1A') {
        return "\n";
    }

    uint32_t lastCp = LastCodepoint(prevW);
    uint32_t firstCp = FirstCodepoint(nextW);
    static constexpr std::wstring_view kCjkPunct = L"\uFF0C\u3002\uFF01\uFF1F\u3001\uFF1B\uFF1A\uFF09\u3011\u300B\u300D\u300F";
    if ((IsEastAsian(lastCp) && IsEastAsian(firstCp)) || kCjkPunct.find(nextW[0]) != std::wstring_view::npos) {
        return "";
    }
    return " ";
}

RawBitmap FlattenOntoWhite(const RawBitmap& src) {
    bool needsFlatten = false;
    for (size_t i = 3; i < src.bgra.size(); i += 4) {
        if (src.bgra[i] != 0xFF) {
            needsFlatten = true;
            break;
        }
    }
    if (!needsFlatten) return src;

    RawBitmap out = src;
    for (size_t i = 0; i + 3 < out.bgra.size(); i += 4) {
        uint32_t a = out.bgra[i + 3];
        if (a < 255) {
            uint32_t inv = 255 - a;
            out.bgra[i + 0] = static_cast<uint8_t>((out.bgra[i + 0] * a + 255 * inv + 127) / 255);
            out.bgra[i + 1] = static_cast<uint8_t>((out.bgra[i + 1] * a + 255 * inv + 127) / 255);
            out.bgra[i + 2] = static_cast<uint8_t>((out.bgra[i + 2] * a + 255 * inv + 127) / 255);
            out.bgra[i + 3] = 0xFF;
        }
    }
    return out;
}

RawBitmap PrepareCanvas(IWICImagingFactory* factory, const RawBitmap& rawSrc) {
    RawBitmap src = FlattenOntoWhite(rawSrc);
    auto [scaledW, scaledH] = OcrImage::Fit(src.width, src.height);
    int targetW = std::max(kMinimumDimension, scaledW);
    int targetH = std::max(kMinimumDimension, scaledH);

    if (targetW == src.width && targetH == src.height) {
        return src;
    }

    // Scale source image to (scaledW, scaledH) via WIC high-quality Fant resampler.
    RawBitmap scaled;
    scaled.width = scaledW;
    scaled.height = scaledH;
    scaled.bgra.resize(static_cast<size_t>(scaledW) * scaledH * 4);

    if (scaledW == src.width && scaledH == src.height) {
        scaled.bgra = src.bgra;
    } else {
        ComPtr<IWICBitmap> wicSrc;
        HRESULT hr = factory->CreateBitmapFromMemory(
            static_cast<UINT>(src.width), static_cast<UINT>(src.height),
            GUID_WICPixelFormat32bppBGR,
            static_cast<UINT>(src.width * 4),
            static_cast<UINT>(src.bgra.size()),
            const_cast<BYTE*>(src.bgra.data()),
            &wicSrc);
        if (FAILED(hr)) throw AppError("无法处理截图位图。");

        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(wicSrc.Get(), static_cast<UINT>(scaledW), static_cast<UINT>(scaledH),
                                      WICBitmapInterpolationModeFant)) ||
            FAILED(scaler->CopyPixels(nullptr, static_cast<UINT>(scaledW * 4),
                                      static_cast<UINT>(scaled.bgra.size()), scaled.bgra.data()))) {
            throw AppError("无法缩放截图图像。");
        }
    }

    if (targetW == scaledW && targetH == scaledH) {
        return scaled;
    }

    // Center on white canvas when smaller than 256px.
    RawBitmap padded;
    padded.width = targetW;
    padded.height = targetH;
    padded.bgra.assign(static_cast<size_t>(targetW) * targetH * 4, 0xFF);
    int offX = (targetW - scaledW) / 2;
    int offY = (targetH - scaledH) / 2;
    for (int y = 0; y < scaledH; ++y) {
        std::memcpy(padded.bgra.data() + (static_cast<size_t>(offY + y) * targetW + offX) * 4,
                    scaled.bgra.data() + static_cast<size_t>(y) * scaledW * 4,
                    static_cast<size_t>(scaledW) * 4);
    }
    return padded;
}

std::vector<uint8_t> EncodeJpegWithQuality(IWICImagingFactory* factory, const RawBitmap& img, float quality) {
    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) {
        throw AppError("无法分配截图编码内存流。");
    }

    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        throw AppError("无法初始化系统 JPEG 编码器。");
    }

    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    if (FAILED(encoder->CreateNewFrame(&frame, &props))) {
        throw AppError("无法创建 JPEG 编码帧。");
    }

    PROPBAG2 option{};
    wchar_t propName[] = L"ImageQuality";
    option.pstrName = propName;
    VARIANT varValue{};
    VariantInit(&varValue);
    varValue.vt = VT_R4;
    varValue.fltVal = quality;
    props->Write(1, &option, &varValue);

    if (FAILED(frame->Initialize(props.Get())) ||
        FAILED(frame->SetSize(static_cast<UINT>(img.width), static_cast<UINT>(img.height)))) {
        throw AppError("初始化 JPEG 帧参数失败。");
    }

    WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat24bppBGR;
    frame->SetPixelFormat(&pixelFormat);

    // Provide opaque 32bppBGR source to WIC JPEG encoder.
    ComPtr<IWICBitmap> wicBitmap;
    if (FAILED(factory->CreateBitmapFromMemory(
            static_cast<UINT>(img.width), static_cast<UINT>(img.height),
            GUID_WICPixelFormat32bppBGR,
            static_cast<UINT>(img.width * 4),
            static_cast<UINT>(img.bgra.size()),
            const_cast<BYTE*>(img.bgra.data()),
            &wicBitmap))) {
        throw AppError("创建编码源位图失败。");
    }

    if (FAILED(frame->WriteSource(wicBitmap.Get(), nullptr)) ||
        FAILED(frame->Commit()) ||
        FAILED(encoder->Commit())) {
        throw AppError("编码截图 JPEG 失败。");
    }

    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) {
        throw AppError("读取 JPEG 编码流长度失败。");
    }
    size_t len = static_cast<size_t>(stat.cbSize.QuadPart);
    std::vector<uint8_t> out(len);
    LARGE_INTEGER zero{};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    ULONG read = 0;
    if (len > 0 && (FAILED(stream->Read(out.data(), static_cast<ULONG>(len), &read)) || read != len)) {
        throw AppError("提取 JPEG 编码数据失败。");
    }
    return out;
}

std::optional<std::vector<uint8_t>> BuildVolcengineForm(std::span<const uint8_t> jpeg) {
    static constexpr std::string_view kPrefix = "image_base64=";
    std::string b64 = Base64Encode(jpeg);
    struct ZeroB64 {
        std::string& s;
        ~ZeroB64() { if (!s.empty()) SecureZeroMemory(s.data(), s.size()); }
    } zero{b64};

    if (kPrefix.size() + b64.size() > kMaxFormBytes) return std::nullopt;
    size_t extra = 0;
    for (char c : b64) {
        if (c == '+' || c == '/' || c == '=') extra += 2;
    }
    size_t totalLen = kPrefix.size() + b64.size() + extra;
    if (totalLen > kMaxFormBytes) return std::nullopt;

    std::vector<uint8_t> out;
    out.reserve(totalLen);
    out.insert(out.end(), kPrefix.begin(), kPrefix.end());
    for (char c : b64) {
        if (c == '+') { out.push_back('%'); out.push_back('2'); out.push_back('B'); }
        else if (c == '/') { out.push_back('%'); out.push_back('2'); out.push_back('F'); }
        else if (c == '=') { out.push_back('%'); out.push_back('3'); out.push_back('D'); }
        else out.push_back(static_cast<uint8_t>(c));
    }
    return out;
}

std::vector<uint8_t> EncodeInternal(const RawBitmap& image, bool asForm, const CancellationToken& token) {
    if (image.Empty()) throw AppError("无效的截图图像。");
    token.ThrowIfCancelled();
    ComInitializer com(COINIT_MULTITHREADED);

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) {
        throw AppError("无法初始化系统 WIC 图像组件。");
    }

    RawBitmap prepared = PrepareCanvas(factory.Get(), image);
    static constexpr float kQualities[] = {0.90f, 0.72f, 0.55f};
    for (float q : kQualities) {
        token.ThrowIfCancelled();
        std::vector<uint8_t> jpeg = EncodeJpegWithQuality(factory.Get(), prepared, q);
        if (!asForm) {
            if (jpeg.size() <= kMaxAliyunBytes) return jpeg;
        } else {
            auto form = BuildVolcengineForm(jpeg);
            SecureZeroMemory(jpeg.data(), jpeg.size());
            if (form) return std::move(*form);
        }
    }
    throw AppError("截图超过 OCR 的大小限制，请缩小选区。");
}

} // namespace

std::string OcrLine::Paragraphs(const std::vector<OcrLine>& lines) {
    std::string out;
    const OcrLine* prev = nullptr;
    for (const auto& line : lines) {
        if (line.text.empty()) continue;
        if (prev) out += LineSeparator(*prev, line);
        out += line.text;
        prev = &line;
    }
    return out;
}

std::string OcrLine::SerializeList(const std::vector<OcrLine>& lines) {
    JsonValue arr = JsonValue::Array();
    for (const auto& line : lines) {
        if (line.text.empty() || line.bounds.empty) continue;
        JsonValue item = JsonValue::Object();
        item.Set("t", line.text);
        item.Set("l", line.bounds.left);
        item.Set("y", line.bounds.top);
        item.Set("r", line.bounds.right);
        item.Set("b", line.bounds.bottom);
        arr.Push(std::move(item));
    }
    return arr.Dump();
}

std::vector<OcrLine> OcrLine::DeserializeList(std::string_view jsonText) {
    std::vector<OcrLine> out;
    if (TrimView(jsonText).empty()) return out;
    JsonValue arr = JsonValue::Parse(jsonText);
    if (!arr.IsArray()) return out;
    out.reserve(arr.Size());
    for (const auto& item : arr.AsArray()) {
        if (!item.IsObject()) continue;
        std::string t = item.Str("t");
        if (t.empty()) continue;
        OcrRect rc;
        rc.empty = false;
        rc.left = item.Field("l").AsDouble(0.0);
        rc.top = item.Field("y").AsDouble(0.0);
        rc.right = item.Field("r").AsDouble(0.0);
        rc.bottom = item.Field("b").AsDouble(0.0);
        if (rc.right > rc.left && rc.bottom > rc.top) {
            out.push_back(OcrLine{std::move(t), rc});
        }
    }
    return out;
}

namespace OcrImage {

std::pair<int, int> Fit(int width, int height, int maximum) noexcept {
    int maxDim = std::max(width, height);
    if (maxDim <= 0) return {1, 1};
    double scale = std::min(1.0, static_cast<double>(maximum) / static_cast<double>(maxDim));
    int w = std::max(1, static_cast<int>(std::lround(width * scale)));
    int h = std::max(1, static_cast<int>(std::lround(height * scale)));
    return {w, h};
}

CanvasTransform ComputeTransform(int width, int height, int maximum) noexcept {
    CanvasTransform tr;
    tr.origWidth = std::max(1, width);
    tr.origHeight = std::max(1, height);
    auto [scaledW, scaledH] = Fit(tr.origWidth, tr.origHeight, maximum);
    int targetW = std::max(kMinimumDimension, scaledW);
    int targetH = std::max(kMinimumDimension, scaledH);
    tr.scaleX = static_cast<double>(scaledW) / static_cast<double>(tr.origWidth);
    tr.scaleY = static_cast<double>(scaledH) / static_cast<double>(tr.origHeight);
    tr.padX = (targetW - scaledW) / 2;
    tr.padY = (targetH - scaledH) / 2;
    return tr;
}

std::vector<uint8_t> EncodeVolcengineForm(const RawBitmap& image, const CancellationToken& token) {
    return EncodeInternal(image, true, token);
}

std::vector<uint8_t> EncodeAliyunJpeg(const RawBitmap& image, const CancellationToken& token) {
    return EncodeInternal(image, false, token);
}

std::vector<uint8_t> EncodeJpegNoPad(const RawBitmap& image, int maximum,
                                     size_t maxBytes, const CancellationToken& token) {
    if (image.Empty()) throw AppError("无效的截图图像。");
    token.ThrowIfCancelled();
    ComInitializer com(COINIT_MULTITHREADED);

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) {
        throw AppError("无法初始化系统 WIC 图像组件。");
    }

    RawBitmap src = FlattenOntoWhite(image);
    auto [scaledW, scaledH] = Fit(src.width, src.height, maximum);
    RawBitmap prepared;
    if (scaledW == src.width && scaledH == src.height) {
        prepared = std::move(src);
    } else {
        ComPtr<IWICBitmap> wicSrc;
        if (FAILED(factory->CreateBitmapFromMemory(
                static_cast<UINT>(src.width), static_cast<UINT>(src.height),
                GUID_WICPixelFormat32bppBGR,
                static_cast<UINT>(src.width * 4),
                static_cast<UINT>(src.bgra.size()),
                const_cast<BYTE*>(src.bgra.data()),
                &wicSrc))) {
            throw AppError("无法处理截图位图。");
        }
        prepared.width = scaledW;
        prepared.height = scaledH;
        prepared.bgra.resize(static_cast<size_t>(scaledW) * scaledH * 4);
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(wicSrc.Get(), static_cast<UINT>(scaledW), static_cast<UINT>(scaledH),
                                      WICBitmapInterpolationModeFant)) ||
            FAILED(scaler->CopyPixels(nullptr, static_cast<UINT>(scaledW * 4),
                                      static_cast<UINT>(prepared.bgra.size()), prepared.bgra.data()))) {
            throw AppError("无法缩放截图图像。");
        }
    }

    static constexpr float kQualities[] = {0.92f, 0.78f, 0.62f, 0.45f};
    for (float q : kQualities) {
        token.ThrowIfCancelled();
        std::vector<uint8_t> jpeg = EncodeJpegWithQuality(factory.Get(), prepared, q);
        if (jpeg.size() <= maxBytes) return jpeg;
    }
    throw AppError("截图超过图片翻译的大小限制，请缩小选区。");
}

RawBitmap DecodeImageBytes(std::span<const uint8_t> bytes) {
    if (bytes.empty()) throw AppError("无效的图像数据。");
    ComInitializer com(COINIT_MULTITHREADED);

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        throw AppError("无法初始化系统 WIC 图像组件。");
    }
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()),
                                            static_cast<DWORD>(bytes.size())))) {
        throw AppError("无法读取图像流。");
    }
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame))) {
        throw AppError("无法解码返回的图片。");
    }
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) {
        throw AppError("图片尺寸无效。");
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        throw AppError("无法转换图片位图格式。");
    }
    RawBitmap out;
    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
        throw AppError("无法提取图片像素数据。");
    }
    return out;
}

} // namespace OcrImage

} // namespace luqri
