#include "windows_ocr.hpp"

#include <MemoryBuffer.h>
#include <roapi.h>
#include <wincodec.h>
#include <windows.foundation.collections.h>
#include <windows.foundation.h>
#include <windows.globalization.h>
#include <windows.graphics.imaging.h>
#include <windows.media.ocr.h>
#include <winstring.h>
#include <wrl/implements.h>
#include <wrl/wrappers/corewrappers.h>

namespace luqri::WindowsOcr {

namespace {

using ABI::Windows::Foundation::AsyncStatus;
using ABI::Windows::Foundation::IAsyncInfo;
using ABI::Windows::Foundation::IAsyncOperation;
using ABI::Windows::Foundation::IAsyncOperationCompletedHandler;
using ABI::Windows::Foundation::IClosable;
using ABI::Windows::Foundation::IMemoryBuffer;
using ABI::Windows::Foundation::IMemoryBufferReference;
using ABI::Windows::Foundation::Rect;
using ABI::Windows::Foundation::Collections::IVectorView;
using ABI::Windows::Globalization::ILanguage;
using ABI::Windows::Graphics::Imaging::BitmapAlphaMode;
using ABI::Windows::Graphics::Imaging::BitmapBufferAccessMode;
using ABI::Windows::Graphics::Imaging::BitmapPixelFormat;
using ABI::Windows::Graphics::Imaging::BitmapPlaneDescription;
using ABI::Windows::Graphics::Imaging::IBitmapBuffer;
using ABI::Windows::Graphics::Imaging::ISoftwareBitmap;
using ABI::Windows::Graphics::Imaging::ISoftwareBitmapFactory;
using ABI::Windows::Media::Ocr::IOcrEngine;
using ABI::Windows::Media::Ocr::IOcrEngineStatics;
using ABI::Windows::Media::Ocr::IOcrLine;
using ABI::Windows::Media::Ocr::IOcrResult;
using ABI::Windows::Media::Ocr::IOcrWord;
using ABI::Windows::Media::Ocr::OcrLine;
using ABI::Windows::Media::Ocr::OcrResult;
using ABI::Windows::Media::Ocr::OcrWord;
using Microsoft::WRL::Wrappers::HString;
using Microsoft::WRL::Wrappers::HStringReference;

constexpr int kEdgePadPx = 20;

std::string HStringToUtf8(HSTRING hs) {
    if (!hs) return {};
    UINT32 len = 0;
    const wchar_t* raw = WindowsGetStringRawBuffer(hs, &len);
    if (!raw || len == 0) return {};
    return ToUtf8(std::wstring_view(raw, len));
}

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

// Covers Hanzi/Kanji, Hiragana, Katakana, and CJK/Fullwidth symbols (excludes Korean Hangul which uses spaces).
bool IsCjkNoSpaceScript(uint32_t cp) noexcept {
    return (cp >= 0x2E80 && cp <= 0x30FF) ||
           (cp >= 0x31C0 && cp <= 0x9FFF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFE30 && cp <= 0xFE4F) ||
           (cp >= 0xFF00 && cp <= 0xFFEF) ||
           (cp >= 0x20000 && cp <= 0x323AF);
}

bool IsFullwidthCjkPunct(uint32_t cp) noexcept {
    if ((cp >= 0x3001 && cp <= 0x303F) || (cp >= 0xFE30 && cp <= 0xFE4F)) return true;
    if (cp >= 0xFF01 && cp <= 0xFF0F) return true;
    if (cp >= 0xFF1A && cp <= 0xFF20) return true;
    if (cp >= 0xFF3B && cp <= 0xFF40) return true;
    if (cp >= 0xFF5B && cp <= 0xFF65) return true;
    return cp == 0x2014 || cp == 0x2026;
}

bool IsTightAsciiClosingPunct(wchar_t ch) noexcept {
    return ch == L',' || ch == L'.' || ch == L';' || ch == L':' ||
           ch == L'!' || ch == L'?' || ch == L')' || ch == L']' || ch == L'}';
}

bool IsTightAsciiOpeningPunct(wchar_t ch) noexcept {
    return ch == L'(' || ch == L'[' || ch == L'{';
}

bool IsAsciiAlpha(wchar_t ch) noexcept {
    return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
}

bool IsAsciiLower(wchar_t ch) noexcept {
    return ch >= L'a' && ch <= L'z';
}

bool IsAsciiAlnum(wchar_t ch) noexcept {
    return IsAsciiAlpha(ch) || (ch >= L'0' && ch <= L'9');
}

bool ContainsAnyCjkScript(std::string_view utf8) {
    std::wstring w = ToWide(utf8);
    for (size_t i = 0; i < w.size(); ++i) {
        uint32_t cp = w[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < w.size() &&
            w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (w[i + 1] - 0xDC00u));
            ++i;
        }
        // Hanzi/Kanji, Hiragana/Katakana, or Hangul
        if ((cp >= 0x2E80 && cp <= 0x9FFF) ||
            (cp >= 0xAC00 && cp <= 0xD7AF) ||
            (cp >= 0xF900 && cp <= 0xFAFF) ||
            (cp >= 0x20000 && cp <= 0x323AF)) {
            return true;
        }
    }
    return false;
}

bool ShouldInsertSpaceBetweenWords(std::wstring_view prevW, const Rect& prevRc,
                                   std::wstring_view currW, const Rect& currRc,
                                   double lineRefHeight) noexcept {
    if (prevW.empty() || currW.empty()) return false;

    const uint32_t lastCp = LastCodepoint(prevW);
    const uint32_t firstCp = FirstCodepoint(currW);

    // Note: CJK punctuation ink boxes (like '，' at 3x5 px) are much smaller than the fullwidth em-box,
    // so check fullwidth punctuation before any height-relative gap threshold!
    if (IsFullwidthCjkPunct(lastCp) || IsFullwidthCjkPunct(firstCp)) {
        const double refH = std::max({16.0, lineRefHeight, static_cast<double>(prevRc.Height), static_cast<double>(currRc.Height)});
        const double gap = static_cast<double>(currRc.X) - (static_cast<double>(prevRc.X) + static_cast<double>(prevRc.Width));
        return gap > refH * 1.65;
    }

    const double avgH = std::max({1.0, lineRefHeight * 0.85,
                                  (static_cast<double>(prevRc.Height) + static_cast<double>(currRc.Height)) * 0.5});
    const double gap = static_cast<double>(currRc.X) - (static_cast<double>(prevRc.X) + static_cast<double>(prevRc.Width));

    // Wide horizontal separation on the same line (e.g. table columns or UI label/value columns)
    if (gap > avgH * 1.15) {
        return true;
    }

    const bool prevCjk = IsCjkNoSpaceScript(lastCp);
    const bool currCjk = IsCjkNoSpaceScript(firstCp);

    if (prevCjk && currCjk) {
        return false;
    }

    if (prevCjk != currCjk) {
        // CJK <-> Latin/Digit boundary: preserve intentional visual space, omit tight inline concatenation
        return gap > avgH * 0.25;
    }

    // Both non-CJK (English, European, Korean Hangul, etc.)
    if (IsTightAsciiClosingPunct(currW.front()) && gap < avgH * 0.20) {
        return false;
    }
    if (IsTightAsciiOpeningPunct(prevW.back()) && gap < avgH * 0.20) {
        return false;
    }
    // Re-join English words split mid-word by CJK OCR recognizers (e.g. "Wi" + "ndows" with ~2-3px kerning gap)
    if (IsAsciiAlpha(prevW.back()) && IsAsciiLower(currW.front()) && gap < avgH * 0.22) {
        return false;
    }
    return true;
}

struct PreparedOcrBitmap {
    RawBitmap bitmap;
    OcrImage::CanvasTransform transform;
};

PreparedOcrBitmap PrepareBitmapForOcr(const RawBitmap& rawSrc, int maxEngineDim) {
    const int origW = rawSrc.width;
    const int origH = rawSrc.height;
    RawBitmap src = rawSrc;
    for (size_t i = 0; i + 3 < src.bgra.size(); i += 4) {
        uint32_t a = src.bgra[i + 3];
        if (a < 255) {
            uint32_t inv = 255 - a;
            src.bgra[i + 0] = static_cast<uint8_t>((src.bgra[i + 0] * a + 255 * inv + 127) / 255);
            src.bgra[i + 1] = static_cast<uint8_t>((src.bgra[i + 1] * a + 255 * inv + 127) / 255);
            src.bgra[i + 2] = static_cast<uint8_t>((src.bgra[i + 2] * a + 255 * inv + 127) / 255);
            src.bgra[i + 3] = 0xFF;
        }
    }

    const int innerLimit = std::max(256, maxEngineDim - kEdgePadPx * 2);
    int targetW = src.width;
    int targetH = src.height;
    bool upscaleCubic = false;

    // Upscale tiny single-line/word crops 2x so small UI glyphs are recognized reliably by Windows.Media.Ocr
    if ((src.height < 64 || (src.width < 160 && src.height < 96)) &&
        src.width * 2 <= innerLimit && src.height * 2 <= innerLimit) {
        targetW = src.width * 2;
        targetH = src.height * 2;
        upscaleCubic = true;
    } else if (src.width > innerLimit || src.height > innerLimit) {
        auto [fitW, fitH] = OcrImage::Fit(src.width, src.height, innerLimit);
        targetW = fitW;
        targetH = fitH;
    }

    RawBitmap scaled;
    if (targetW == src.width && targetH == src.height) {
        scaled = std::move(src);
    } else {
        ComPtr<IWICImagingFactory> wic;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
            throw AppError("无法初始化系统 WIC 图像组件。");
        }
        ComPtr<IWICBitmap> wicSrc;
        if (FAILED(wic->CreateBitmapFromMemory(
                static_cast<UINT>(src.width), static_cast<UINT>(src.height),
                GUID_WICPixelFormat32bppBGRA,
                static_cast<UINT>(src.width * 4),
                static_cast<UINT>(src.bgra.size()),
                src.bgra.data(),
                &wicSrc))) {
            throw AppError("无法处理截图位图。");
        }
        ComPtr<IWICBitmapScaler> scaler;
        scaled.width = targetW;
        scaled.height = targetH;
        scaled.bgra.resize(static_cast<size_t>(targetW) * static_cast<size_t>(targetH) * 4);
        WICBitmapInterpolationMode interp = upscaleCubic
                                                ? WICBitmapInterpolationModeHighQualityCubic
                                                : WICBitmapInterpolationModeFant;
        if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(wicSrc.Get(), static_cast<UINT>(targetW), static_cast<UINT>(targetH), interp)) ||
            FAILED(scaler->CopyPixels(nullptr, static_cast<UINT>(targetW * 4),
                                      static_cast<UINT>(scaled.bgra.size()), scaled.bgra.data()))) {
            throw AppError("无法缩放截图位图。");
        }
    }

    // Add seamless edge-replicated quiet padding so glyphs touching selection borders are never clipped
    RawBitmap padded;
    padded.width = scaled.width + kEdgePadPx * 2;
    padded.height = scaled.height + kEdgePadPx * 2;
    padded.bgra.resize(static_cast<size_t>(padded.width) * static_cast<size_t>(padded.height) * 4);

    for (int y = 0; y < padded.height; ++y) {
        int sy = std::clamp(y - kEdgePadPx, 0, scaled.height - 1);
        const uint8_t* srcRow = scaled.bgra.data() + static_cast<size_t>(sy) * static_cast<size_t>(scaled.width) * 4;
        uint8_t* dstRow = padded.bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(padded.width) * 4;

        for (int x = 0; x < kEdgePadPx; ++x) {
            std::memcpy(dstRow + static_cast<size_t>(x) * 4, srcRow, 4);
        }
        std::memcpy(dstRow + static_cast<size_t>(kEdgePadPx) * 4,
                    srcRow,
                    static_cast<size_t>(scaled.width) * 4);
        const uint8_t* lastPx = srcRow + static_cast<size_t>(scaled.width - 1) * 4;
        for (int x = 0; x < kEdgePadPx; ++x) {
            std::memcpy(dstRow + static_cast<size_t>(kEdgePadPx + scaled.width + x) * 4, lastPx, 4);
        }
    }
    OcrImage::CanvasTransform tr;
    tr.origWidth = origW;
    tr.origHeight = origH;
    tr.scaleX = (origW > 0) ? static_cast<double>(scaled.width) / static_cast<double>(origW) : 1.0;
    tr.scaleY = (origH > 0) ? static_cast<double>(scaled.height) / static_cast<double>(origH) : 1.0;
    tr.padX = kEdgePadPx;
    tr.padY = kEdgePadPx;
    return PreparedOcrBitmap{std::move(padded), tr};
}

ComPtr<ISoftwareBitmap> CreateSoftwareBitmapFromRaw(const RawBitmap& bmp) {
    ComPtr<ISoftwareBitmapFactory> factory;
    HStringReference classId(RuntimeClass_Windows_Graphics_Imaging_SoftwareBitmap);
    if (FAILED(RoGetActivationFactory(classId.Get(), IID_PPV_ARGS(&factory))) || !factory) {
        throw AppError("无法初始化 Windows 图像位图组件 (SoftwareBitmap)。");
    }

    ComPtr<ISoftwareBitmap> softwareBmp;
    if (FAILED(factory->CreateWithAlpha(BitmapPixelFormat::BitmapPixelFormat_Bgra8,
                                        bmp.width, bmp.height,
                                        BitmapAlphaMode::BitmapAlphaMode_Ignore,
                                        &softwareBmp)) ||
        !softwareBmp) {
        throw AppError("无法创建 Windows OCR 输入位图。");
    }

    ComPtr<IBitmapBuffer> bitmapBuffer;
    if (FAILED(softwareBmp->LockBuffer(BitmapBufferAccessMode::BitmapBufferAccessMode_Write, &bitmapBuffer)) ||
        !bitmapBuffer) {
        throw AppError("无法锁定 Windows OCR 输入位图缓冲区。");
    }

    BitmapPlaneDescription plane{};
    if (FAILED(bitmapBuffer->GetPlaneDescription(0, &plane))) {
        throw AppError("无法读取 Windows OCR 位图平面信息。");
    }

    ComPtr<IMemoryBuffer> memBuf;
    ComPtr<IMemoryBufferReference> memRef;
    if (FAILED(bitmapBuffer.As(&memBuf)) || !memBuf ||
        FAILED(memBuf->CreateReference(&memRef)) || !memRef) {
        throw AppError("无法映射 Windows OCR 位图内存引用。");
    }

    ComPtr<Windows::Foundation::IMemoryBufferByteAccess> byteAccess;
    BYTE* dstBytes = nullptr;
    UINT32 dstCapacity = 0;
    if (FAILED(memRef.As(&byteAccess)) || !byteAccess ||
        FAILED(byteAccess->GetBuffer(&dstBytes, &dstCapacity)) || !dstBytes) {
        throw AppError("无法访问 Windows OCR 位图像素内存。");
    }

    const size_t rowBytes = static_cast<size_t>(bmp.width) * 4;
    const size_t startOffset = static_cast<size_t>(std::max(0, plane.StartIndex));
    const size_t dstStride = static_cast<size_t>(std::max<INT32>(bmp.width * 4, plane.Stride));
    if (startOffset + static_cast<size_t>(bmp.height - 1) * dstStride + rowBytes > dstCapacity) {
        throw AppError("Windows OCR 位图缓冲区容量不足。");
    }

    for (int y = 0; y < bmp.height; ++y) {
        std::memcpy(dstBytes + startOffset + static_cast<size_t>(y) * dstStride,
                    bmp.bgra.data() + static_cast<size_t>(y) * rowBytes,
                    rowBytes);
    }

    // Explicitly close write-lock references before handing SoftwareBitmap to OcrEngine::RecognizeAsync
    ComPtr<IClosable> closeRef;
    if (SUCCEEDED(memRef.As(&closeRef)) && closeRef) closeRef->Close();
    ComPtr<IClosable> closeBuf;
    if (SUCCEEDED(bitmapBuffer.As(&closeBuf)) && closeBuf) closeBuf->Close();

    return softwareBmp;
}

bool LanguageTagMatchesCode(std::string_view winTagRaw, std::string_view luqriCodeRaw) {
    std::string tag = ToLowerAscii(TrimView(winTagRaw));
    std::string code = ToLowerAscii(TrimView(luqriCodeRaw));
    if (tag.empty() || code.empty()) return false;

    if (code == "zh-hans") {
        return StartsWithIgnoreCase(tag, "zh-hans") || tag == "zh-cn" || tag == "zh-sg" || tag == "zh";
    }
    if (code == "zh-hant") {
        return StartsWithIgnoreCase(tag, "zh-hant") || tag == "zh-tw" || tag == "zh-hk" || tag == "zh-mo";
    }
    if (tag == code) return true;
    return tag.size() > code.size() && tag.starts_with(code) && (tag[code.size()] == '-' || tag[code.size()] == '_');
}

std::vector<ComPtr<IOcrEngine>> ResolveCandidateEngines(IOcrEngineStatics* statics,
                                                        std::string_view preferredLanguageCode) {
    ComPtr<IVectorView<ABI::Windows::Globalization::Language*>> availLangs;
    UINT32 availCount = 0;
    if (FAILED(statics->get_AvailableRecognizerLanguages(&availLangs)) || !availLangs ||
        FAILED(availLangs->get_Size(&availCount)) || availCount == 0) {
        throw AppError("系统中未安装可用的 Windows OCR 语言包，请在 Windows「语言和区域」设置中安装光学字符识别功能。");
    }

    std::vector<ComPtr<IOcrEngine>> engines;
    std::unordered_set<std::string> addedTags;

    auto tryPushEngine = [&](ComPtr<IOcrEngine> eng) {
        if (!eng) return;
        ComPtr<ILanguage> lang;
        std::string tagLower;
        if (SUCCEEDED(eng->get_RecognizerLanguage(&lang)) && lang) {
            HString tagHs;
            if (SUCCEEDED(lang->get_LanguageTag(tagHs.GetAddressOf()))) {
                tagLower = ToLowerAscii(HStringToUtf8(tagHs.Get()));
            }
        }
        if (tagLower.empty() || addedTags.insert(tagLower).second) {
            engines.push_back(std::move(eng));
        }
    };

    auto tryAddByCode = [&](std::string_view code) {
        if (code.empty()) return;
        for (UINT32 i = 0; i < availCount; ++i) {
            ComPtr<ILanguage> lang;
            if (FAILED(availLangs->GetAt(i, &lang)) || !lang) continue;
            HString tagHs;
            if (FAILED(lang->get_LanguageTag(tagHs.GetAddressOf()))) continue;
            std::string tag = HStringToUtf8(tagHs.Get());
            if (LanguageTagMatchesCode(tag, code)) {
                ComPtr<IOcrEngine> eng;
                if (SUCCEEDED(statics->TryCreateFromLanguage(lang.Get(), &eng)) && eng) {
                    tryPushEngine(std::move(eng));
                }
            }
        }
    };

    // 1. Honor explicit source language chosen in Luqri Settings first
    if (!preferredLanguageCode.empty()) {
        tryAddByCode(preferredLanguageCode);
    }

    // 2. When auto-detecting on a machine whose primary Windows UI language is English,
    //    prefer an installed CJK recognizer (which natively recognizes both CJK + English/Latin)
    //    before pure English so Chinese/Japanese screenshots work seamlessly without manual switching.
    ComPtr<IOcrEngine> profileEng;
    std::string profileTagLower;
    if (SUCCEEDED(statics->TryCreateFromUserProfileLanguages(&profileEng)) && profileEng) {
        ComPtr<ILanguage> profLang;
        if (SUCCEEDED(profileEng->get_RecognizerLanguage(&profLang)) && profLang) {
            HString tagHs;
            if (SUCCEEDED(profLang->get_LanguageTag(tagHs.GetAddressOf()))) {
                profileTagLower = ToLowerAscii(HStringToUtf8(tagHs.Get()));
            }
        }
    }

    if (preferredLanguageCode.empty() && StartsWithIgnoreCase(profileTagLower, "en")) {
        tryAddByCode("zh-Hans");
        tryAddByCode("zh-Hant");
        tryAddByCode("ja");
        tryAddByCode("ko");
    }

    if (profileEng) {
        tryPushEngine(std::move(profileEng));
    }

    // 3. Attach remaining common & installed fallback recognizers in case primary recognizer finds 0 words
    for (std::string_view fallbackCode : {"zh-Hans", "en", "zh-Hant", "ja", "ko"}) {
        tryAddByCode(fallbackCode);
    }
    for (UINT32 i = 0; i < availCount && engines.size() < 4; ++i) {
        ComPtr<ILanguage> lang;
        if (SUCCEEDED(availLangs->GetAt(i, &lang)) && lang) {
            ComPtr<IOcrEngine> eng;
            if (SUCCEEDED(statics->TryCreateFromLanguage(lang.Get(), &eng)) && eng) {
                tryPushEngine(std::move(eng));
            }
        }
    }

    if (engines.empty()) {
        throw AppError("无法初始化 Windows 原生 OCR 引擎。");
    }
    return engines;
}

class OcrCompletedCallback final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
          IAsyncOperationCompletedHandler<OcrResult*>,
          Microsoft::WRL::FtmBase> {
public:
    explicit OcrCompletedCallback(HANDLE doneEvent) noexcept : doneEvent_(doneEvent) {}

    HRESULT STDMETHODCALLTYPE Invoke(IAsyncOperation<OcrResult*>*, AsyncStatus) override {
        if (doneEvent_) SetEvent(doneEvent_);
        return S_OK;
    }

private:
    HANDLE doneEvent_ = nullptr;
};

ComPtr<IOcrResult> RunRecognizeAsync(IOcrEngine* engine,
                                     ISoftwareBitmap* softwareBmp,
                                     const CancellationToken& token) {
    token.ThrowIfCancelled();

    ComPtr<IAsyncOperation<OcrResult*>> asyncOp;
    if (FAILED(engine->RecognizeAsync(softwareBmp, &asyncOp)) || !asyncOp) {
        throw AppError("启动 Windows OCR 识别任务失败。");
    }

    UniqueHandle doneEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!doneEvent.IsValid()) {
        throw AppError("无法创建 Windows OCR 同步事件。");
    }

    ComPtr<IAsyncInfo> asyncInfo;
    asyncOp.As(&asyncInfo);

    auto callback = Microsoft::WRL::Make<OcrCompletedCallback>(doneEvent.Get());
    if (!callback || FAILED(asyncOp->put_Completed(callback.Get()))) {
        if (asyncInfo) asyncInfo->Cancel();
        throw AppError("无法注册 Windows OCR 完成回调。");
    }

    HANDLE rawEvent = doneEvent.Get();
    auto cancelReg = token.RegisterCancel([asyncInfo, rawEvent]() {
        if (asyncInfo) asyncInfo->Cancel();
        if (rawEvent) SetEvent(rawEvent);
    });

    DWORD waitRes = WaitForSingleObject(doneEvent.Get(), 20000);
    cancelReg.Unregister();

    if (token.IsCancelled()) {
        if (asyncInfo) asyncInfo->Cancel();
        throw OperationCancelledError();
    }
    if (waitRes == WAIT_TIMEOUT) {
        if (asyncInfo) asyncInfo->Cancel();
        throw AppError("Windows OCR 识别超时，请缩小选区后重试。");
    }

    ComPtr<IOcrResult> result;
    if (FAILED(asyncOp->GetResults(&result)) || !result) {
        token.ThrowIfCancelled();
        throw AppError("获取 Windows OCR 识别结果失败。");
    }
    return result;
}

std::vector<luqri::OcrLine> ExtractLines(IOcrResult* result, const OcrImage::CanvasTransform& tr) {
    std::vector<luqri::OcrLine> extractedLines;
    if (!result) return extractedLines;
    ComPtr<IVectorView<OcrLine*>> linesVec;
    UINT32 lineCount = 0;
    if (FAILED(result->get_Lines(&linesVec)) || !linesVec ||
        FAILED(linesVec->get_Size(&lineCount)) || lineCount == 0) {
        return extractedLines;
    }

    extractedLines.reserve(lineCount);

    for (UINT32 li = 0; li < lineCount; ++li) {
        ComPtr<IOcrLine> line;
        if (FAILED(linesVec->GetAt(li, &line)) || !line) continue;

        ComPtr<IVectorView<OcrWord*>> wordsVec;
        UINT32 wordCount = 0;
        if (FAILED(line->get_Words(&wordsVec)) || !wordsVec ||
            FAILED(wordsVec->get_Size(&wordCount)) || wordCount == 0) {
            continue;
        }

        double lineRefHeight = 0.0;
        for (UINT32 wi = 0; wi < wordCount; ++wi) {
            ComPtr<IOcrWord> w;
            if (SUCCEEDED(wordsVec->GetAt(wi, &w)) && w) {
                Rect r{};
                if (SUCCEEDED(w->get_BoundingRect(&r)) && r.Height > lineRefHeight) {
                    lineRefHeight = r.Height;
                }
            }
        }

        std::wstring joinedWide;
        std::wstring prevWordW;
        Rect prevWordRc{};
        bool hasPrevWord = false;
        OcrRect lineBounds;

        for (UINT32 wi = 0; wi < wordCount; ++wi) {
            ComPtr<IOcrWord> word;
            if (FAILED(wordsVec->GetAt(wi, &word)) || !word) continue;

            HString wordHs;
            if (FAILED(word->get_Text(wordHs.GetAddressOf()))) continue;
            UINT32 rawLen = 0;
            const wchar_t* rawPtr = WindowsGetStringRawBuffer(wordHs.Get(), &rawLen);
            std::wstring wordW = (rawPtr && rawLen > 0) ? TrimWide(std::wstring_view(rawPtr, rawLen)) : std::wstring{};
            if (wordW.empty()) continue;

            Rect wordRc{};
            if (SUCCEEDED(word->get_BoundingRect(&wordRc)) && wordRc.Width > 0.0f && wordRc.Height > 0.0f) {
                lineBounds.UnionPoint(wordRc.X, wordRc.Y);
                lineBounds.UnionPoint(wordRc.X + wordRc.Width, wordRc.Y + wordRc.Height);
            }

            // CJK OcrEngine turns ASCII trailing period '.' after English/numbers into fullwidth '．' (U+FF0E)
            if (wordW == L"\uFF0E" && hasPrevWord && !prevWordW.empty() && IsAsciiAlnum(prevWordW.back())) {
                wordW = L".";
            }

            if (hasPrevWord && ShouldInsertSpaceBetweenWords(prevWordW, prevWordRc, wordW, wordRc, lineRefHeight)) {
                joinedWide.push_back(L' ');
            }
            joinedWide += wordW;
            prevWordW = std::move(wordW);
            prevWordRc = wordRc;
            hasPrevWord = true;
        }

        std::string lineUtf8 = TrimUtf8(ToUtf8(joinedWide));
        if (!lineUtf8.empty()) {
            OcrRect mapped = tr.MapBack(lineBounds);
            extractedLines.push_back(luqri::OcrLine{std::move(lineUtf8), mapped});
        }
    }

    return extractedLines;
}

RawBitmap DecodeImageBytesToRawBitmap(std::span<const uint8_t> imageBytes) {
    if (imageBytes.empty()) throw AppError("无效的截图数据。");

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        throw AppError("无法初始化系统 WIC 图像组件。");
    }

    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(imageBytes.data()),
                                            static_cast<DWORD>(imageBytes.size())))) {
        throw AppError("无法读取截图图像流。");
    }

    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame))) {
        throw AppError("无法解码截图图像。");
    }

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) {
        throw AppError("截图尺寸无效。");
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        throw AppError("无法转换截图位图格式。");
    }

    RawBitmap out;
    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
        throw AppError("无法提取截图位图像素。");
    }
    return out;
}

} // namespace

std::vector<luqri::OcrLine> RecognizeLines(const RawBitmap& bitmap,
                                           std::string_view preferredLanguageCode,
                                           const CancellationToken& token) {
    if (bitmap.Empty()) {
        throw AppError("无效的截图图像。");
    }
    token.ThrowIfCancelled();

    ComInitializer comInit(COINIT_MULTITHREADED);

    ComPtr<IOcrEngineStatics> ocrStatics;
    HStringReference engineClass(RuntimeClass_Windows_Media_Ocr_OcrEngine);
    if (FAILED(RoGetActivationFactory(engineClass.Get(), IID_PPV_ARGS(&ocrStatics))) || !ocrStatics) {
        throw AppError("当前系统不支持 Windows.Media.Ocr 原生识别服务。");
    }

    UINT32 maxEngineDim = kMaximumDimension;
    if (FAILED(ocrStatics->get_MaxImageDimension(&maxEngineDim)) || maxEngineDim < 512) {
        maxEngineDim = kMaximumDimension;
    }

    auto engines = ResolveCandidateEngines(ocrStatics.Get(), preferredLanguageCode);
    PreparedOcrBitmap prepared = PrepareBitmapForOcr(bitmap, static_cast<int>(maxEngineDim));
    token.ThrowIfCancelled();

    ComPtr<ISoftwareBitmap> softwareBmp = CreateSoftwareBitmapFromRaw(prepared.bitmap);

    auto getEngineTagLower = [](IOcrEngine* eng) -> std::string {
        if (!eng) return {};
        ComPtr<ILanguage> lang;
        if (SUCCEEDED(eng->get_RecognizerLanguage(&lang)) && lang) {
            HString hs;
            if (SUCCEEDED(lang->get_LanguageTag(hs.GetAddressOf()))) {
                return ToLowerAscii(HStringToUtf8(hs.Get()));
            }
        }
        return {};
    };

    for (size_t idx = 0; idx < engines.size(); ++idx) {
        token.ThrowIfCancelled();
        ComPtr<IOcrResult> result = RunRecognizeAsync(engines[idx].Get(), softwareBmp.Get(), token);
        auto lines = ExtractLines(result.Get(), prepared.transform);
        std::string text = TrimUtf8(luqri::OcrLine::Paragraphs(lines));
        if (!text.empty()) {
            // If auto-detecting with a CJK primary recognizer and the image turned out to be 100% pure Latin/ASCII,
            // upgrade via an installed English recognizer when available for native Latin dictionary accuracy.
            std::string usedTag = getEngineTagLower(engines[idx].Get());
            bool usedCjkEngine = StartsWithIgnoreCase(usedTag, "zh") ||
                                 StartsWithIgnoreCase(usedTag, "ja") ||
                                 StartsWithIgnoreCase(usedTag, "ko");
            if (preferredLanguageCode.empty() && usedCjkEngine && !ContainsAnyCjkScript(text)) {
                for (size_t j = idx + 1; j < engines.size(); ++j) {
                    if (StartsWithIgnoreCase(getEngineTagLower(engines[j].Get()), "en")) {
                        token.ThrowIfCancelled();
                        ComPtr<IOcrResult> enRes = RunRecognizeAsync(engines[j].Get(), softwareBmp.Get(), token);
                        auto enLines = ExtractLines(enRes.Get(), prepared.transform);
                        std::string enText = TrimUtf8(luqri::OcrLine::Paragraphs(enLines));
                        if (!enText.empty()) {
                            return enLines;
                        }
                        break;
                    }
                }
            }
            return lines;
        }
    }

    throw AppError("选区中没有识别到文字。");
}

std::string Recognize(const RawBitmap& bitmap,
                      std::string_view preferredLanguageCode,
                      const CancellationToken& token) {
    auto lines = RecognizeLines(bitmap, preferredLanguageCode, token);
    std::string text = TrimUtf8(luqri::OcrLine::Paragraphs(lines));
    if (text.empty()) {
        throw AppError("选区中没有识别到文字。");
    }
    return text;
}

std::string RecognizeEncoded(std::span<const uint8_t> imageBytes,
                             std::string_view preferredLanguageCode,
                             const CancellationToken& token) {
    token.ThrowIfCancelled();
    ComInitializer comInit(COINIT_MULTITHREADED);
    RawBitmap decoded = DecodeImageBytesToRawBitmap(imageBytes);
    return Recognize(decoded, preferredLanguageCode, token);
}

} // namespace luqri::WindowsOcr
