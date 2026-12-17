#include "d2d_ui.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <shlwapi.h>
#include <windowsx.h>

#pragma comment(lib, "shlwapi.lib")

namespace luqri {

D2D1_COLOR_F ColorFromHex(uint32_t rgb, float alpha) noexcept {
    float r = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
    float g = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
    float b = static_cast<float>(rgb & 0xFF) / 255.0f;
    return D2D1::ColorF(r, g, b, alpha);
}

D2D1_COLOR_F WithAlpha(const D2D1_COLOR_F& c, float alpha) noexcept {
    return D2D1::ColorF(c.r, c.g, c.b, alpha);
}

COLORREF ToColorRef(const D2D1_COLOR_F& c) noexcept {
    BYTE r = static_cast<BYTE>(std::clamp(c.r * 255.0f, 0.0f, 255.0f));
    BYTE g = static_cast<BYTE>(std::clamp(c.g * 255.0f, 0.0f, 255.0f));
    BYTE b = static_cast<BYTE>(std::clamp(c.b * 255.0f, 0.0f, 255.0f));
    return RGB(r, g, b);
}

namespace {
std::atomic<uint64_t> g_themeCacheEpoch{1};
} // namespace

void ThemePalette::InvalidateCache() noexcept {
    g_themeCacheEpoch.fetch_add(1, std::memory_order_acq_rel);
}

ThemePalette ThemePalette::Detect() {
    static std::mutex s_themeMtx;
    static ThemePalette s_cached{};
    static uint64_t s_cachedTick = 0;
    static uint64_t s_cachedEpoch = 0;

    const uint64_t epoch = g_themeCacheEpoch.load(std::memory_order_acquire);
    const uint64_t now = TickMs();
    {
        std::lock_guard lk(s_themeMtx);
        if (s_cachedEpoch == epoch && s_cachedTick != 0 && (now - s_cachedTick) < 1500) {
            return s_cached;
        }
    }

    bool isDark = false;
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    bool highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
                        ((hc.dwFlags & HCF_HIGHCONTRASTON) != 0);
    if (!highContrast) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER,
                          L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                          0, KEY_READ, &key) == ERROR_SUCCESS) {
            DWORD light = 1;
            DWORD size = sizeof(light);
            if (RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr,
                                 reinterpret_cast<LPBYTE>(&light), &size) == ERROR_SUCCESS) {
                isDark = (light == 0);
            }
            RegCloseKey(key);
        }
    }

    ThemePalette p;
    p.dark = isDark;
    if (!isDark) {
        p.surface            = ColorFromHex(0xFFFFFF);
        p.settingsCard       = ColorFromHex(0xFFFFFF);
        p.settingsCardBorder = ColorFromHex(0x000000, 0.085f);
        p.settingsDivider    = ColorFromHex(0x000000, 0.07f);
        p.controlPill        = ColorFromHex(0x000000, 0.062f);
        p.controlPillHover   = ColorFromHex(0x000000, 0.105f);
        p.sidebarTint        = ColorFromHex(0xE8E8EA, 0.50f);
        p.sidebarFallback    = ColorFromHex(0xE8E8EA, 1.0f);
        p.sidebarBorder      = ColorFromHex(0x000000, 0.09f);
        p.navActive          = ColorFromHex(0x000000, 0.095f);
        p.navHover           = ColorFromHex(0x000000, 0.048f);
        p.badgeFill          = ColorFromHex(0x000000, 0.07f);
        p.ink                = ColorFromHex(0x1D1D1F);
        p.muted              = ColorFromHex(0x76767B);
        p.line               = ColorFromHex(0xDADADA);
        p.hover              = ColorFromHex(0xEAEAEA);
        p.buttonFill         = ColorFromHex(0xEAEAEA);
        p.accent             = ColorFromHex(0x007AFF);
        p.focusRing          = ColorFromHex(0x88B9FF);
        p.danger             = ColorFromHex(0xD73A32);

        p.translationSurface = ColorFromHex(0xFFFFFF);
        p.translationCard    = ColorFromHex(0xF3F3F3);
        p.translationOutline = ColorFromHex(0xDCDCDC);
        p.translationAccent  = ColorFromHex(0x007AFF);
        p.translationFocus   = ColorFromHex(0x007AFF, 0.50f);
    } else {
        p.surface            = ColorFromHex(0x1E1E1E);
        p.settingsCard       = ColorFromHex(0x252527);
        p.settingsCardBorder = ColorFromHex(0xFFFFFF, 0.09f);
        p.settingsDivider    = ColorFromHex(0xFFFFFF, 0.08f);
        p.controlPill        = ColorFromHex(0xFFFFFF, 0.10f);
        p.controlPillHover   = ColorFromHex(0xFFFFFF, 0.15f);
        p.sidebarTint        = ColorFromHex(0x19191B, 0.50f);
        p.sidebarFallback    = ColorFromHex(0x19191B, 1.0f);
        p.sidebarBorder      = ColorFromHex(0xFFFFFF, 0.11f);
        p.navActive          = ColorFromHex(0xFFFFFF, 0.13f);
        p.navHover           = ColorFromHex(0xFFFFFF, 0.065f);
        p.badgeFill          = ColorFromHex(0xFFFFFF, 0.12f);
        p.ink                = ColorFromHex(0xF4F4F4);
        p.muted              = ColorFromHex(0x9E9EA4);
        p.line               = ColorFromHex(0x494949);
        p.hover              = ColorFromHex(0x3C3C3E);
        p.buttonFill         = ColorFromHex(0x3A3A3C);
        p.accent             = ColorFromHex(0x0A84FF);
        p.focusRing          = ColorFromHex(0x659DFC);
        p.danger             = ColorFromHex(0xFF6961);

        p.translationSurface = ColorFromHex(0x1E1E1E);
        p.translationCard    = ColorFromHex(0x2A2A2A);
        p.translationOutline = ColorFromHex(0x454545);
        p.translationAccent  = ColorFromHex(0x0A84FF);
        p.translationFocus   = ColorFromHex(0x0A84FF, 0.50f);
    }

    p.translationCardRef = ToColorRef(p.translationCard);
    p.inkRef = ToColorRef(p.ink);
    p.mutedRef = ToColorRef(p.muted);

    {
        std::lock_guard lk(s_themeMtx);
        s_cached = p;
        s_cachedTick = now;
        s_cachedEpoch = epoch;
    }
    return p;
}

float GetWindowDpiScale(HWND hwnd) noexcept {
    if (hwnd) {
        UINT dpi = GetDpiForWindow(hwnd);
        if (dpi > 0) return static_cast<float>(dpi) / 96.0f;
    }
    HDC dc = GetDC(nullptr);
    int dpiX = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return std::max(96, dpiX) / 96.0f;
}

RECT GetMonitorWorkArea(POINT screenPt) noexcept {
    HMONITOR mon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) return mi.rcWork;
    RECT rc{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    return rc;
}

RECT GetMonitorBounds(POINT screenPt) noexcept {
    HMONITOR mon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) return mi.rcMonitor;
    return GetMonitorWorkArea(screenPt);
}

void ApplyDwmWindowFrame(HWND hwnd, bool darkTheme, bool roundCorners) noexcept {
    if (!hwnd) return;
    BOOL dark = darkTheme ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    if (roundCorners) {
        int corner = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof(corner));
    }
}

bool IsWindows11OrGreater() noexcept {
    static int cached = -1;
    if (cached >= 0) return cached != 0;
    struct RtlOsVersionInfoW {
        ULONG dwOSVersionInfoSize;
        ULONG dwMajorVersion;
        ULONG dwMinorVersion;
        ULONG dwBuildNumber;
        ULONG dwPlatformId;
        WCHAR szCSDVersion[128];
    };
    using FnRtlGetVersion = LONG(WINAPI*)(RtlOsVersionInfoW*);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto rtlGetVersion = ntdll ? reinterpret_cast<FnRtlGetVersion>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    RtlOsVersionInfoW vi{};
    vi.dwOSVersionInfoSize = sizeof(vi);
    if (rtlGetVersion && rtlGetVersion(&vi) == 0) {
        cached = (vi.dwMajorVersion > 10 || (vi.dwMajorVersion == 10 && vi.dwBuildNumber >= 22000)) ? 1 : 0;
    } else {
        cached = 0;
    }
    return cached != 0;
}

bool SetDwmWindowBorderColor(HWND hwnd, const D2D1_COLOR_F& borderColor) noexcept {
    if (!hwnd) return false;
    COLORREF ref = ToColorRef(borderColor);
    return SUCCEEDED(DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &ref, sizeof(ref)));
}

bool ClearDwmWindowBorder(HWND hwnd) noexcept {
    if (!hwnd) return false;
    COLORREF none = 0xFFFFFFFEu; // DWMWA_COLOR_NONE
    return SUCCEEDED(DwmSetWindowAttribute(hwnd, 34 /* DWMWA_BORDER_COLOR */, &none, sizeof(none)));
}

bool IsClientAnimationEnabled() noexcept {
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
        ((hc.dwFlags & HCF_HIGHCONTRASTON) != 0)) {
        return false;
    }
    BOOL anim = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0) && !anim) {
        return false;
    }
    return true;
}

double HighResTimeSeconds() noexcept {
    static const double invFreq = []() noexcept -> double {
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            return 1.0 / static_cast<double>(freq.QuadPart);
        }
        return 0.0;
    }();
    if (invFreq > 0.0) {
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        return static_cast<double>(counter.QuadPart) * invFreq;
    }
    return static_cast<double>(GetTickCount64()) * 0.001;
}

float SystemWheelScrollLines() noexcept {
    UINT lines = 3;
    if (SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0)) {
        if (lines == WHEEL_PAGESCROLL) return 0.0f;
        if (lines == 0) return 1.0f;
        return static_cast<float>(std::clamp<UINT>(lines, 1u, 12u));
    }
    return 3.0f;
}

bool SmoothScroller::OnWheel(int wheelDelta, float lineDip, float viewHeightDip, float maxScroll) noexcept {
    float hi = std::max(0.0f, maxScroll);
    if (hi <= 0.2f || wheelDelta == 0) return false;

    float lines = SystemWheelScrollLines();
    float notchDip = (lines <= 0.0f)
                         ? std::max(lineDip * 3.0f, viewHeightDip * 0.85f)
                         : (lines * lineDip);
    float step = -static_cast<float>(wheelDelta) / static_cast<float>(WHEEL_DELTA) * notchDip;

    if (!IsClientAnimationEnabled()) {
        float next = std::clamp(current + step, 0.0f, hi);
        bool changed = std::fabs(next - current) > 0.05f;
        Reset(next);
        return changed;
    }

    bool fineTouchpad = (std::abs(wheelDelta) < WHEEL_DELTA) && ((wheelDelta % WHEEL_DELTA) != 0);
    float base = animating ? target : current;
    if ((step > 0.0f && target < current - 0.5f) || (step < 0.0f && target > current + 0.5f)) {
        base = current;
    }

    float nextTarget = std::clamp(base + step, 0.0f, hi);
    if (std::fabs(nextTarget - current) <= 0.05f && std::fabs(nextTarget - target) <= 0.05f) {
        return false;
    }

    target = nextTarget;
    decayRate = fineTouchpad ? 42.0f : 23.0f;
    float initialKick = fineTouchpad ? 0.55f : 0.18f;
    current = std::clamp(current + (target - current) * initialKick, 0.0f, hi);
    lastTime = HighResTimeSeconds();
    animating = (std::fabs(target - current) > 0.2f);
    if (!animating) {
        current = target;
    }
    return true;
}

void SmoothScroller::ScrollTo(float dest, float maxScroll, bool animate) noexcept {
    float hi = std::max(0.0f, maxScroll);
    float clamped = std::clamp(dest, 0.0f, hi);
    if (!animate || !IsClientAnimationEnabled() || std::fabs(clamped - current) <= 1.0f) {
        Reset(clamped);
        return;
    }
    target = clamped;
    decayRate = 19.0f;
    lastTime = HighResTimeSeconds();
    animating = true;
}

bool SmoothScroller::Step(double nowSeconds, float maxScroll) noexcept {
    Clamp(maxScroll);
    if (!animating) return false;

    double dt = (lastTime > 0.0 && nowSeconds > lastTime) ? (nowSeconds - lastTime) : 0.0;
    lastTime = nowSeconds;
    if (dt <= 0.00005) return false;
    dt = std::min(dt, 0.05);

    float factor = 1.0f - std::exp(-decayRate * static_cast<float>(dt));
    float prev = current;
    current = std::clamp(current + (target - current) * factor, 0.0f, std::max(0.0f, maxScroll));
    if (std::fabs(target - current) <= 0.2f) {
        current = target;
        animating = false;
    }
    return std::fabs(current - prev) > 0.02f;
}

namespace {

void ResetDwmBackdrop(HWND hwnd) noexcept {
    if (!hwnd) return;
    int noneBackdrop = 1; // DWMSBT_NONE
    DwmSetWindowAttribute(hwnd, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &noneBackdrop, sizeof(noneBackdrop));

    struct AccentPolicy {
        int state;
        int flags;
        uint32_t gradient;
        int animId;
    };
    struct WinCompData {
        int attrib;
        void* data;
        int size;
    };
    using FnSetComp = BOOL(WINAPI*)(HWND, WinCompData*);
    static HMODULE user32 = GetModuleHandleW(L"user32.dll");
    static auto setComp = user32
        ? reinterpret_cast<FnSetComp>(GetProcAddress(user32, "SetWindowCompositionAttribute"))
        : nullptr;
    if (setComp) {
        AccentPolicy policy{0 /* ACCENT_DISABLED */, 0, 0, 0};
        WinCompData data{19, &policy, sizeof(policy)};
        setComp(hwnd, &data);
    }

    MARGINS zeroMargins{0, 0, 0, 0};
    DwmExtendFrameIntoClientArea(hwnd, &zeroMargins);
}

} // namespace

bool EnableDwmFrostedBackdrop(HWND hwnd, bool darkTheme, int leftGlassPx) noexcept {
    if (!hwnd) return false;
    ApplyDwmWindowFrame(hwnd, darkTheme, true);

    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
        ((hc.dwFlags & HCF_HIGHCONTRASTON) != 0)) {
        ResetDwmBackdrop(hwnd);
        return false;
    }

    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD trans = 1;
        DWORD sz = sizeof(trans);
        if (RegQueryValueExW(key, L"EnableTransparency", nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(&trans), &sz) == ERROR_SUCCESS && trans == 0) {
            RegCloseKey(key);
            ResetDwmBackdrop(hwnd);
            return false;
        }
        RegCloseKey(key);
    }

    MARGINS margins = (leftGlassPx > 0)
        ? MARGINS{leftGlassPx, 0, 0, 0}
        : MARGINS{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);

    // Windows 11 22H2+ Desktop Acrylic (DWMSBT_TRANSIENTWINDOW = 3)
    int backdrop = 3;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, 38 /* DWMWA_SYSTEMBACKDROP_TYPE */, &backdrop, sizeof(backdrop)))) {
        return true;
    }

    // Fallback for older Windows 11 / Windows 10 builds via SetWindowCompositionAttribute.
    // On Windows 10 (< Build 22000), avoid ACCENT_ENABLE_ACRYLICBLURBEHIND (state=4) on movable
    // top-level windows due to OS DWM window-drag lag; use ACCENT_ENABLE_BLURBEHIND (state=3) instead.
    struct AccentPolicy {
        int state;
        int flags;
        uint32_t gradient;
        int animId;
    };
    struct WinCompData {
        int attrib;
        void* data;
        int size;
    };
    using FnSetComp = BOOL(WINAPI*)(HWND, WinCompData*);
    static HMODULE user32 = GetModuleHandleW(L"user32.dll");
    static auto setComp = user32
        ? reinterpret_cast<FnSetComp>(GetProcAddress(user32, "SetWindowCompositionAttribute"))
        : nullptr;
    if (!setComp) {
        ResetDwmBackdrop(hwnd);
        return false;
    }

    MARGINS fullGlass{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &fullGlass);

    AccentPolicy policy{};
    WinCompData data{19, &policy, sizeof(policy)};
    if (IsWindows11OrGreater()) {
        policy.state = 4; // ACCENT_ENABLE_ACRYLICBLURBEHIND
        policy.flags = 2;
        policy.gradient = darkTheme ? 0x661C1C1Eu : 0x66F2F0EEu;
        if (setComp(hwnd, &data)) return true;
    }

    policy.state = 3; // ACCENT_ENABLE_BLURBEHIND
    policy.flags = 0;
    policy.gradient = 0;
    if (setComp(hwnd, &data)) return true;

    ResetDwmBackdrop(hwnd);
    return false;
}

void SetWindowCloaked(HWND hwnd, bool cloaked) noexcept {
    if (!hwnd) return;
    BOOL val = cloaked ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, 13 /* DWMWA_CLOAK */, &val, sizeof(val));
}

bool IsWindowCloaked(HWND hwnd) noexcept {
    if (!hwnd) return false;
    DWORD cloaked = 0;
    if (FAILED(DwmGetWindowAttribute(hwnd, 14 /* DWMWA_CLOAKED */, &cloaked, sizeof(cloaked)))) {
        return false;
    }
    return cloaked != 0;
}

bool ReadClipboardText(HWND owner, std::wstring& outText) noexcept {
    outText.clear();
    if (!OpenClipboard(owner)) return false;
    bool ok = false;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const auto* ptr = static_cast<const wchar_t*>(GlobalLock(hData));
        if (ptr) {
            outText.assign(ptr);
            GlobalUnlock(hData);
            ok = true;
        }
    }
    CloseClipboard();
    return ok;
}

bool WriteClipboardText(HWND owner, std::wstring_view text) noexcept {
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) {
        CloseClipboard();
        return false;
    }
    auto* dst = static_cast<wchar_t*>(GlobalLock(mem));
    if (dst) {
        if (!text.empty()) std::memcpy(dst, text.data(), text.size() * sizeof(wchar_t));
        dst[text.size()] = L'\0';
        GlobalUnlock(mem);
    }
    bool ok = (SetClipboardData(CF_UNICODETEXT, mem) != nullptr);
    if (!ok) GlobalFree(mem);
    CloseClipboard();
    return ok;
}

bool WriteClipboardImage(HWND owner, int width, int height, const uint8_t* bgra) noexcept {
    if (width <= 0 || height <= 0 || !bgra) return false;
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();

    const size_t rowBytes = static_cast<size_t>(width) * 4;
    const size_t imageBytes = rowBytes * static_cast<size_t>(height);
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + imageBytes;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, totalBytes);
    if (!mem) {
        CloseClipboard();
        return false;
    }

    auto* dst = static_cast<uint8_t*>(GlobalLock(mem));
    if (!dst) {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = width;
    bih.biHeight = height; // bottom-up DIB for maximum clipboard compatibility across apps
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(imageBytes);
    std::memcpy(dst, &bih, sizeof(bih));

    uint8_t* pixels = dst + sizeof(bih);
    for (int y = 0; y < height; ++y) {
        const uint8_t* srcRow = bgra + static_cast<size_t>(height - 1 - y) * rowBytes;
        uint8_t* dstRow = pixels + static_cast<size_t>(y) * rowBytes;
        for (int x = 0; x < width; ++x) {
            dstRow[x * 4 + 0] = srcRow[x * 4 + 0];
            dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
            dstRow[x * 4 + 2] = srcRow[x * 4 + 2];
            dstRow[x * 4 + 3] = 0xFF;
        }
    }
    GlobalUnlock(mem);

    bool ok = (SetClipboardData(CF_DIB, mem) != nullptr);
    if (!ok) GlobalFree(mem);
    CloseClipboard();
    return ok;
}

// ======================== D2DRenderer ========================

namespace {

ComPtr<ID2D1Factory1> SharedD2DFactory() {
    static ComPtr<ID2D1Factory1> s_factory = []() {
        ComPtr<ID2D1Factory1> f;
        D2D1_FACTORY_OPTIONS opts{};
        D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory1), &opts,
                          reinterpret_cast<void**>(f.GetAddressOf()));
        return f;
    }();
    return s_factory;
}

ComPtr<IDWriteFactory> SharedDWriteFactory() {
    static ComPtr<IDWriteFactory> s_dwrite = []() {
        ComPtr<IDWriteFactory> f;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(f.GetAddressOf()));
        return f;
    }();
    return s_dwrite;
}

ComPtr<IWICImagingFactory> ThreadLocalWicFactory() {
    thread_local ComPtr<IWICImagingFactory> tl_wic;
    if (!tl_wic) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&tl_wic));
    }
    return tl_wic;
}

const std::string& NormalizedSvgXml(int resourceId) {
    static std::mutex s_svgXmlMtx;
    static std::unordered_map<int, std::string> s_svgXmlCache;
    std::lock_guard lk(s_svgXmlMtx);
    auto it = s_svgXmlCache.find(resourceId);
    if (it != s_svgXmlCache.end()) {
        return it->second;
    }

    auto raw = LoadEmbeddedResource(resourceId, RT_SVG_DATA);
    std::string xml(reinterpret_cast<const char*>(raw.data()), raw.size());
    size_t pos = xml.find("currentColor");
    while (pos != std::string::npos) {
        xml.replace(pos, 12, "#000000");
        pos = xml.find("currentColor", pos + 7);
    }
    auto [insIt, _] = s_svgXmlCache.emplace(resourceId, std::move(xml));
    return insIt->second;
}

} // namespace

D2DRenderer::D2DRenderer()
    : d2dFactory_(SharedD2DFactory()),
      dwrite_(SharedDWriteFactory()),
      wic_(ThreadLocalWicFactory()) {}

void D2DRenderer::Detach() noexcept {
    svgCache_.clear();
    appIconBitmap_.Reset();
    solidBrush_.Reset();
    dc5_.Reset();
    target_.Reset();
    hwndTarget_.Reset();
    dcCache_ = {};
}

bool D2DRenderer::Attach(HWND hwnd, bool premultipliedAlpha, bool presentImmediately) {
    if (!d2dFactory_ || !hwnd) return false;
    if (hwndTarget_ && hwnd_ == hwnd && premultiplied_ == premultipliedAlpha) return true;

    Detach();
    hwnd_ = hwnd;
    premultiplied_ = premultipliedAlpha;
    activePremultiplied_ = premultipliedAlpha;
    presentImmediately_ = presentImmediately;
    dpi_ = static_cast<float>(std::max(96u, GetDpiForWindow(hwnd)));

    RECT rc{};
    GetClientRect(hwnd, &rc);
    UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          premultipliedAlpha ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
        dpi_, dpi_);
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        hwnd, D2D1::SizeU(w, h),
        presentImmediately ? D2D1_PRESENT_OPTIONS_IMMEDIATELY : D2D1_PRESENT_OPTIONS_NONE);

    HRESULT hr = d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &hwndTarget_);
    if (FAILED(hr) || !hwndTarget_) {
        rtProps.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
        hr = d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &hwndTarget_);
    }
    if (FAILED(hr) || !hwndTarget_) {
        return false;
    }
    target_ = hwndTarget_;
    target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    target_->SetTextAntialiasMode(premultipliedAlpha
        ? D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE
        : D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    target_.As(&dc5_);
    target_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &solidBrush_);
    return true;
}

void D2DRenderer::Resize(UINT pixelWidth, UINT pixelHeight, float dpi) {
    if (dpi > 0.0f) dpi_ = dpi;
    if (!hwndTarget_) return;
    hwndTarget_->SetDpi(dpi_, dpi_);
    hwndTarget_->Resize(D2D1::SizeU(std::max(1u, pixelWidth), std::max(1u, pixelHeight)));
}

bool D2DRenderer::BeginDraw() {
    if (dcDrawActive_) return target_ != nullptr;
    if (!hwndTarget_ && hwnd_) Attach(hwnd_, premultiplied_, presentImmediately_);
    if (!target_) return false;
    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    return true;
}

bool D2DRenderer::EndDraw() {
    if (dcDrawActive_) return true;
    if (!target_) return false;
    HRESULT hr = target_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        Detach();
        return false;
    }
    return SUCCEEDED(hr);
}

bool D2DRenderer::BeginDrawDC(HDC hdc, const RECT& subRect, float dpi, bool premultipliedAlpha) {
    (void)premultipliedAlpha;
    if (!d2dFactory_ || !hdc || dcDrawActive_) return false;

    if (!dcCache_.dcRt) {
        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            dpi, dpi);

        if (FAILED(d2dFactory_->CreateDCRenderTarget(&rtProps, &dcCache_.dcRt)) || !dcCache_.dcRt) {
            rtProps.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
            if (FAILED(d2dFactory_->CreateDCRenderTarget(&rtProps, &dcCache_.dcRt)) || !dcCache_.dcRt) {
                return false;
            }
        }
        dcCache_.dcRt.As(&dcCache_.dc5);
        dcCache_.dcRt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dcCache_.dcRt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        dcCache_.dcRt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &dcCache_.solidBrush);
    }

    dcCache_.dcRt->SetDpi(dpi, dpi);
    if (FAILED(dcCache_.dcRt->BindDC(hdc, &subRect))) {
        dcCache_ = {};
        D2D1_RENDER_TARGET_PROPERTIES swProps = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            dpi, dpi);
        if (FAILED(d2dFactory_->CreateDCRenderTarget(&swProps, &dcCache_.dcRt)) || !dcCache_.dcRt ||
            FAILED(dcCache_.dcRt->BindDC(hdc, &subRect))) {
            dcCache_ = {};
            return false;
        }
        dcCache_.dcRt.As(&dcCache_.dc5);
        dcCache_.dcRt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        dcCache_.dcRt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        dcCache_.dcRt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &dcCache_.solidBrush);
    }

    dcSaved_.target = std::move(target_);
    dcSaved_.dc5 = std::move(dc5_);
    dcSaved_.solidBrush = std::move(solidBrush_);
    dcSaved_.appIconBitmap = std::move(appIconBitmap_);
    dcSaved_.svgCache = std::move(svgCache_);
    dcSaved_.dpi = dpi_;

    dpi_ = dpi;
    activePremultiplied_ = false;
    target_ = dcCache_.dcRt;
    dc5_ = dcCache_.dc5;
    solidBrush_ = std::move(dcCache_.solidBrush);
    appIconBitmap_ = std::move(dcCache_.appIconBitmap);
    svgCache_ = std::move(dcCache_.svgCache);

    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    dcDrawActive_ = true;
    return true;
}

void D2DRenderer::EndDrawDC() noexcept {
    if (!dcDrawActive_) return;
    HRESULT hr = S_OK;
    if (target_) {
        hr = target_->EndDraw();
    }
    if (hr == D2DERR_RECREATE_TARGET) {
        dcCache_ = {};
    } else {
        dcCache_.solidBrush = std::move(solidBrush_);
        dcCache_.appIconBitmap = std::move(appIconBitmap_);
        dcCache_.svgCache = std::move(svgCache_);
    }

    svgCache_ = std::move(dcSaved_.svgCache);
    appIconBitmap_ = std::move(dcSaved_.appIconBitmap);
    solidBrush_ = std::move(dcSaved_.solidBrush);
    dc5_ = std::move(dcSaved_.dc5);
    target_ = std::move(dcSaved_.target);
    dpi_ = dcSaved_.dpi;
    activePremultiplied_ = premultiplied_;
    dcDrawActive_ = false;
}

ID2D1SolidColorBrush* D2DRenderer::Brush(const D2D1_COLOR_F& color) {
    if (!solidBrush_ && target_) {
        target_->CreateSolidColorBrush(color, &solidBrush_);
    }
    if (solidBrush_) solidBrush_->SetColor(color);
    return solidBrush_.Get();
}

void D2DRenderer::Clear(const D2D1_COLOR_F& color) {
    if (target_) target_->Clear(color);
}

void D2DRenderer::SetClearTypeText(bool enabled) noexcept {
    if (target_) {
        target_->SetTextAntialiasMode((enabled && !activePremultiplied_)
            ? D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE
            : D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
}

void D2DRenderer::PushAxisAlignedClip(const D2D1_RECT_F& rect) {
    if (target_) target_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void D2DRenderer::PopAxisAlignedClip() {
    if (target_) target_->PopAxisAlignedClip();
}

void D2DRenderer::FillRect(const D2D1_RECT_F& rc, const D2D1_COLOR_F& color) {
    if (auto* b = Brush(color)) target_->FillRectangle(rc, b);
}

void D2DRenderer::FillRounded(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& color) {
    if (auto* b = Brush(color)) {
        target_->FillRoundedRectangle(D2D1::RoundedRect(rc, radius, radius), b);
    }
}

void D2DRenderer::StrokeRounded(const D2D1_RECT_F& rc, float radius, const D2D1_COLOR_F& color, float width) {
    if (auto* b = Brush(color)) {
        float half = width * 0.5f;
        D2D1_RECT_F inset{rc.left + half, rc.top + half, rc.right - half, rc.bottom - half};
        target_->DrawRoundedRectangle(D2D1::RoundedRect(inset, radius, radius), b, width);
    }
}

void D2DRenderer::DrawLine(float x1, float y1, float x2, float y2, const D2D1_COLOR_F& color, float width) {
    if (auto* b = Brush(color)) {
        target_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), b, width);
    }
}

ID2D1SvgDocument* D2DRenderer::GetSvgDoc(int resourceId) {
    if (!dc5_) return nullptr;
    auto it = svgCache_.find(resourceId);
    if (it != svgCache_.end()) return it->second.Get();

    const std::string& xml = NormalizedSvgXml(resourceId);
    if (xml.empty()) return nullptr;

    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(xml.data()),
                                    static_cast<UINT>(xml.size())));
    if (!stream) return nullptr;

    ComPtr<ID2D1SvgDocument> doc;
    if (FAILED(dc5_->CreateSvgDocument(stream.Get(), D2D1::SizeF(24.0f, 24.0f), &doc)) || !doc) {
        return nullptr;
    }
    svgCache_[resourceId] = doc;
    return doc.Get();
}

void D2DRenderer::DrawSvg(int resourceId, const D2D1_RECT_F& rc, const D2D1_COLOR_F& strokeColor, float dipStrokeWidth) {
    if (!dc5_) return;
    ID2D1SvgDocument* doc = GetSvgDoc(resourceId);
    if (!doc) return;

    float w = rc.right - rc.left;
    float h = rc.bottom - rc.top;
    if (w <= 0.0f || h <= 0.0f) return;

    float scaleX = w / 24.0f;
    float scaleY = h / 24.0f;
    float scale = std::min(scaleX, scaleY);
    float svgStrokeWidth = (scale > 0.01f) ? (dipStrokeWidth / scale) : 2.0f;

    ComPtr<ID2D1SvgElement> root;
    doc->GetRoot(&root);
    if (root) {
        ComPtr<ID2D1SvgPaint> paint;
        if (SUCCEEDED(root->GetAttributeValue(L"stroke", &paint)) && paint) {
            paint->SetPaintType(D2D1_SVG_PAINT_TYPE_COLOR);
            paint->SetColor(WithAlpha(strokeColor, 1.0f));
        }
        root->SetAttributeValue(L"stroke-opacity", strokeColor.a);
        root->SetAttributeValue(L"stroke-width", svgStrokeWidth);
    }

    D2D1_MATRIX_3X2_F prev{};
    dc5_->GetTransform(&prev);
    float offX = rc.left + (w - 24.0f * scale) * 0.5f;
    float offY = rc.top  + (h - 24.0f * scale) * 0.5f;
    dc5_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
                       D2D1::Matrix3x2F::Translation(offX, offY) * prev);
    dc5_->DrawSvgDocument(doc);
    dc5_->SetTransform(prev);
}

ID2D1Bitmap* D2DRenderer::EnsureAppIconBitmap() {
    if (appIconBitmap_) return appIconBitmap_.Get();
    if (!wic_ || !target_) return nullptr;

    HICON hIcon = static_cast<HICON>(LoadImageW(
        GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_LUQRI_APP),
        IMAGE_ICON, 128, 128, LR_DEFAULTCOLOR));
    if (!hIcon) return nullptr;

    ComPtr<IWICBitmap> wicBmp;
    HRESULT hr = wic_->CreateBitmapFromHICON(hIcon, &wicBmp);
    DestroyIcon(hIcon);
    if (FAILED(hr) || !wicBmp) return nullptr;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic_->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(wicBmp.Get(), GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    target_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &appIconBitmap_);
    return appIconBitmap_.Get();
}

void D2DRenderer::DrawAppIcon(const D2D1_RECT_F& rc) {
    if (ID2D1Bitmap* bmp = EnsureAppIconBitmap()) {
        if (dc5_) {
            dc5_->DrawBitmap(bmp, &rc, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        } else if (target_) {
            target_->DrawBitmap(bmp, rc, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }
}

ComPtr<IDWriteTextFormat> D2DRenderer::GetAlignedFormat(float fontSize,
                                                        DWRITE_FONT_WEIGHT weight,
                                                        bool monospace,
                                                        DWRITE_TEXT_ALIGNMENT hAlign,
                                                        DWRITE_PARAGRAPH_ALIGNMENT vAlign,
                                                        bool wordWrap) {
    if (!dwrite_) return nullptr;
    uint32_t sizeKey = static_cast<uint32_t>(std::lround(fontSize * 100.0f));
    uint64_t key = (static_cast<uint64_t>(sizeKey) << 24) |
                   (static_cast<uint64_t>(weight) << 8) |
                   (static_cast<uint64_t>(hAlign & 0x7) << 5) |
                   (static_cast<uint64_t>(vAlign & 0x3) << 3) |
                   (wordWrap ? 4ULL : 0ULL) |
                   (monospace ? 1ULL : 0ULL);

    auto it = formatCache_.find(key);
    if (it != formatCache_.end()) return it->second;

    const wchar_t* primaryFamily = monospace ? L"Consolas" : L"Microsoft YaHei UI";
    ComPtr<IDWriteTextFormat> fmt;
    dwrite_->CreateTextFormat(primaryFamily, nullptr, weight,
                              DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                              fontSize, L"zh-CN", &fmt);
    if (fmt) {
        fmt->SetTextAlignment(hAlign);
        fmt->SetParagraphAlignment(vAlign);
        fmt->SetWordWrapping(wordWrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
        formatCache_[key] = fmt;
    }
    return fmt;
}

ComPtr<IDWriteTextFormat> D2DRenderer::GetFormat(float fontSize, DWRITE_FONT_WEIGHT weight, bool monospace) {
    return GetAlignedFormat(fontSize, weight, monospace,
                            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, true);
}

ComPtr<IDWriteTextLayout> D2DRenderer::CreateLayout(std::wstring_view text, float maxWidth, float maxHeight,
                                                    float fontSize, DWRITE_FONT_WEIGHT weight,
                                                    bool wordWrap, bool monospace) {
    if (!dwrite_) return nullptr;
    auto fmt = GetFormat(fontSize, weight, monospace);
    if (!fmt) return nullptr;

    ComPtr<IDWriteTextLayout> layout;
    dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                              fmt.Get(), std::max(1.0f, maxWidth), std::max(1.0f, maxHeight), &layout);
    if (layout) {
        layout->SetWordWrapping(wordWrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    return layout;
}

D2D1_SIZE_F D2DRenderer::MeasureText(std::wstring_view text, float maxWidth, float fontSize,
                                     DWRITE_FONT_WEIGHT weight, bool wordWrap, bool monospace) {
    auto layout = CreateLayout(text, maxWidth, 10000.0f, fontSize, weight, wordWrap, monospace);
    if (!layout) return D2D1::SizeF(0, 0);
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return D2D1::SizeF(0, 0);
    return D2D1::SizeF(metrics.widthIncludingTrailingWhitespace, metrics.height);
}

void D2DRenderer::DrawTextLayout(IDWriteTextLayout* layout, float x, float y, const D2D1_COLOR_F& color) {
    if (!layout || !target_) return;
    if (auto* b = Brush(color)) {
        target_->DrawTextLayout(D2D1::Point2F(x, y), layout, b, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }
}

void D2DRenderer::DrawTextStr(std::wstring_view text, const D2D1_RECT_F& rc, float fontSize,
                              const D2D1_COLOR_F& color, DWRITE_FONT_WEIGHT weight,
                              DWRITE_TEXT_ALIGNMENT hAlign, DWRITE_PARAGRAPH_ALIGNMENT vAlign,
                              bool ellipsis, bool wordWrap, bool monospace) {
    if (text.empty() || !target_) return;
    if (!ellipsis) {
        auto fmt = GetAlignedFormat(fontSize, weight, monospace, hAlign, vAlign, wordWrap);
        if (!fmt) return;
        if (auto* b = Brush(color)) {
            target_->DrawTextW(text.data(), static_cast<UINT32>(text.size()), fmt.Get(), rc, b,
                               D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        }
        return;
    }

    float w = std::max(1.0f, rc.right - rc.left);
    float h = std::max(1.0f, rc.bottom - rc.top);
    auto layout = CreateLayout(text, w, h, fontSize, weight, wordWrap, monospace);
    if (!layout) return;

    layout->SetTextAlignment(hAlign);
    layout->SetParagraphAlignment(vAlign);
    if (dwrite_) {
        ComPtr<IDWriteInlineObject> sign;
        if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(layout.Get(), &sign)) && sign) {
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            layout->SetTrimming(&trim, sign.Get());
        }
    }
    DrawTextLayout(layout.Get(), rc.left, rc.top, color);
}

void D2DRenderer::DrawSweepText(std::wstring_view text, const D2D1_RECT_F& rc, float fontSize,
                                const D2D1_COLOR_F& baseColor, const D2D1_COLOR_F& peakColor, float phase01) {
    if (text.empty() || !target_) return;
    float rcW = std::max(1.0f, rc.right - rc.left);
    float rcH = std::max(1.0f, rc.bottom - rc.top);
    auto layout = CreateLayout(text, rcW, rcH, fontSize, DWRITE_FONT_WEIGHT_NORMAL, true, false);
    if (!layout) return;
    layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    float textLeft = rc.left + m.left;
    float span = std::max(40.0f, m.width);
    float band = span * 0.5f;
    float startX = textLeft - band + phase01 * (span + band);

    D2D1_GRADIENT_STOP stops[3] = {
        {0.0f, baseColor},
        {0.5f, peakColor},
        {1.0f, baseColor}
    };
    ComPtr<ID2D1GradientStopCollection> coll;
    if (FAILED(target_->CreateGradientStopCollection(stops, 3, &coll)) || !coll) {
        DrawTextLayout(layout.Get(), rc.left, rc.top, baseColor);
        return;
    }

    ComPtr<ID2D1LinearGradientBrush> grad;
    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES props = D2D1::LinearGradientBrushProperties(
        D2D1::Point2F(startX, rc.top), D2D1::Point2F(startX + band, rc.top));
    if (SUCCEEDED(target_->CreateLinearGradientBrush(props, coll.Get(), &grad)) && grad) {
        target_->DrawTextLayout(D2D1::Point2F(rc.left, rc.top), layout.Get(), grad.Get());
    } else {
        DrawTextLayout(layout.Get(), rc.left, rc.top, baseColor);
    }
}

void D2DRenderer::DrawUsageRing(float centerX, float centerY, float radius, float strokeWidth,
                                double fraction, const D2D1_COLOR_F& trackColor, const D2D1_COLOR_F& arcColor) {
    if (!target_ || !d2dFactory_) return;
    D2D1_ELLIPSE track = D2D1::Ellipse(D2D1::Point2F(centerX, centerY), radius, radius);
    if (auto* tb = Brush(trackColor)) {
        target_->DrawEllipse(track, tb, strokeWidth);
    }

    if (fraction <= 0.0) return;
    double clamped = std::clamp(fraction, 0.002, 1.0);
    if (clamped >= 0.999) {
        if (auto* ab = Brush(arcColor)) target_->DrawEllipse(track, ab, strokeWidth);
        return;
    }

    constexpr double kTwoPi = 6.28318530717958647692;
    double angle = clamped * kTwoPi;
    float startX = centerX;
    float startY = centerY - radius;
    float endX = centerX + static_cast<float>(radius * std::sin(angle));
    float endY = centerY - static_cast<float>(radius * std::cos(angle));

    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(d2dFactory_->CreatePathGeometry(&path)) || !path) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink)) || !sink) return;

    sink->BeginFigure(D2D1::Point2F(startX, startY), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddArc(D2D1::ArcSegment(
        D2D1::Point2F(endX, endY),
        D2D1::SizeF(radius, radius),
        0.0f,
        D2D1_SWEEP_DIRECTION_CLOCKWISE,
        clamped > 0.5 ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();

    D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND);
    ComPtr<ID2D1StrokeStyle> style;
    d2dFactory_->CreateStrokeStyle(strokeProps, nullptr, 0, &style);
    if (auto* ab = Brush(arcColor)) {
        target_->DrawGeometry(path.Get(), ab, strokeWidth, style.Get());
    }
}

void D2DRenderer::DrawUpDownChevrons(float centerX, float centerY,
                                     const D2D1_COLOR_F& color, float strokeWidth) {
    if (!target_ || !d2dFactory_) return;
    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(d2dFactory_->CreatePathGeometry(&path)) || !path) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink)) || !sink) return;

    constexpr float dx = 2.6f;
    constexpr float gapY = 1.65f;
    constexpr float tipY = 4.35f;

    // Upper chevron (^)
    sink->BeginFigure(D2D1::Point2F(centerX - dx, centerY - gapY), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(centerX, centerY - tipY));
    sink->AddLine(D2D1::Point2F(centerX + dx, centerY - gapY));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);

    // Lower chevron (v)
    sink->BeginFigure(D2D1::Point2F(centerX - dx, centerY + gapY), D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine(D2D1::Point2F(centerX, centerY + tipY));
    sink->AddLine(D2D1::Point2F(centerX + dx, centerY + gapY));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);

    sink->Close();

    D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    ComPtr<ID2D1StrokeStyle> style;
    d2dFactory_->CreateStrokeStyle(strokeProps, nullptr, 0, &style);
    if (auto* b = Brush(color)) {
        target_->DrawGeometry(path.Get(), b, strokeWidth, style.Get());
    }
}

void D2DRenderer::DrawCheckbox(const D2D1_RECT_F& boxRc, bool checked, bool hovered, bool focused,
                               const ThemePalette& palette) {
    float cx = (boxRc.left + boxRc.right) * 0.5f;
    float cy = (boxRc.top + boxRc.bottom) * 0.5f;
    D2D1_RECT_F plate{cx - 8.25f, cy - 8.25f, cx + 8.25f, cy + 8.25f};

    if (checked) {
        FillRounded(plate, 4.2f, hovered ? WithAlpha(palette.accent, 0.90f) : palette.accent);
        if (focused) {
            StrokeRounded(plate, 4.2f, palette.focusRing, 1.0f);
        }
        D2D1_RECT_F mark{cx - 5.2f, cy - 5.2f, cx + 5.2f, cy + 5.2f};
        DrawSvg(IDR_SVG_CHECK, mark, D2D1::ColorF(1, 1, 1, 1), 2.0f);
    } else {
        D2D1_COLOR_F bg = palette.dark ? WithAlpha(palette.ink, 0.07f) : ColorFromHex(0xFFFFFF);
        D2D1_COLOR_F border = focused
                                  ? palette.focusRing
                                  : (hovered ? WithAlpha(palette.ink, 0.40f) : WithAlpha(palette.ink, 0.24f));
        FillRounded(plate, 4.2f, bg);
        StrokeRounded(plate, 4.2f, border, 1.0f);
    }
}

void D2DRenderer::DrawOverlayScrollbar(const D2D1_RECT_F& viewport, float contentHeight,
                                       float scrollOffset, float alpha01, const ThemePalette& palette) {
    float viewH = viewport.bottom - viewport.top;
    if (alpha01 <= 0.01f || contentHeight <= viewH + 1.0f || viewH <= 12.0f) return;

    float trackTop = viewport.top + 4.0f;
    float trackH = viewH - 8.0f;
    float thumbH = std::max(24.0f, trackH * (viewH / contentHeight));
    float maxScroll = std::max(1.0f, contentHeight - viewH);
    float ratio = std::clamp(scrollOffset / maxScroll, 0.0f, 1.0f);
    float thumbY = trackTop + ratio * (trackH - thumbH);

    D2D1_RECT_F thumb{viewport.right - 9.0f, thumbY, viewport.right - 3.0f, thumbY + thumbH};
    FillRounded(thumb, 3.0f, WithAlpha(palette.muted, 0.55f * alpha01));
}

// ======================== D2DTextField ========================

namespace {
constexpr float kFieldPadX = 8.0f;
constexpr float kFieldFontSize = 13.0f;
}

void D2DTextField::SetText(std::wstring newText) {
    text = std::move(newText);
    caret = std::min(caret, text.size());
    anchor = caret;
    scrollX = 0.0f;
    caretLocalX = 0.0f;
}

std::wstring D2DTextField::DisplayString() const {
    if (!isPassword) return text;
    return std::wstring(text.size(), L'\u2022');
}

float D2DTextField::XForIndex(D2DRenderer& r, size_t index) const {
    std::wstring disp = DisplayString();
    if (disp.empty() || index == 0) return 0.0f;
    auto layout = r.CreateLayout(disp, 20000.0f, 32.0f, kFieldFontSize, DWRITE_FONT_WEIGHT_NORMAL, false, false);
    if (!layout) return 0.0f;
    FLOAT px = 0.0f, py = 0.0f;
    DWRITE_HIT_TEST_METRICS m{};
    layout->HitTestTextPosition(static_cast<UINT32>(std::min(index, disp.size())), FALSE, &px, &py, &m);
    return px;
}

size_t D2DTextField::HitTestIndex(D2DRenderer& r, float localX) const {
    std::wstring disp = DisplayString();
    if (disp.empty() || localX <= 0.0f) return 0;
    auto layout = r.CreateLayout(disp, 20000.0f, 32.0f, kFieldFontSize, DWRITE_FONT_WEIGHT_NORMAL, false, false);
    if (!layout) return 0;
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS m{};
    layout->HitTestPoint(localX, 8.0f, &trailing, &inside, &m);
    size_t idx = m.textPosition + (trailing ? m.length : 0);
    return std::min(idx, disp.size());
}

void D2DTextField::EnsureCaretVisible(D2DRenderer& r) {
    float innerW = std::max(10.0f, (bounds.right - bounds.left) - kFieldPadX * 2.0f);
    float cx = XForIndex(r, caret);
    if (cx - scrollX > innerW - 2.0f) {
        scrollX = cx - innerW + 2.0f;
    } else if (cx - scrollX < 0.0f) {
        scrollX = std::max(0.0f, cx - 8.0f);
    }
    float totalW = XForIndex(r, text.size());
    if (totalW <= innerW) scrollX = 0.0f;
    caretLocalX = std::clamp(cx - scrollX, 0.0f, innerW);
}

void D2DTextField::ReplaceSelection(std::wstring_view inserted) {
    undoSnapshot = text;
    auto [selStart, selEnd] = SelectionRange();
    text.replace(selStart, selEnd - selStart, inserted);
    caret = anchor = selStart + inserted.size();
    if (onChanged) onChanged();
}

void D2DTextField::Draw(D2DRenderer& r, const ThemePalette& palette, bool focused, bool caretVisible) {
    D2D1_COLOR_F bg = palette.surface;
    D2D1_COLOR_F border = focused ? palette.focusRing : palette.line;
    if (!enabled) {
        bg = WithAlpha(bg, 0.5f);
        border = WithAlpha(border, 0.5f);
    }

    r.FillRounded(bounds, 4.5f, bg);
    r.StrokeRounded(bounds, 4.5f, border, 1.0f);

    EnsureCaretVisible(r);

    D2D1_RECT_F inner{bounds.left + kFieldPadX, bounds.top + 1.0f,
                      bounds.right - kFieldPadX, bounds.bottom - 1.0f};
    r.PushAxisAlignedClip(inner);

    float textHeight = kFieldFontSize * 1.35f;
    float textTop = bounds.top + ((bounds.bottom - bounds.top) - textHeight) * 0.5f;

    if (text.empty() && !placeholder.empty()) {
        D2D1_RECT_F wmRc{inner.left + 1.0f, bounds.top, inner.right, bounds.bottom};
        r.DrawTextStr(placeholder, wmRc, kFieldFontSize, WithAlpha(palette.muted, 0.68f),
                      DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING,
                      DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true, false, false);
    } else if (!text.empty()) {
        if (focused && HasSelection()) {
            auto [s0, s1] = SelectionRange();
            float x0 = inner.left - scrollX + XForIndex(r, s0);
            float x1 = inner.left - scrollX + XForIndex(r, s1);
            r.FillRect(D2D1::RectF(x0, bounds.top + 4.0f, x1, bounds.bottom - 4.0f),
                       WithAlpha(palette.accent, 0.28f));
        }

        std::wstring disp = DisplayString();
        auto layout = r.CreateLayout(disp, 20000.0f, bounds.bottom - bounds.top,
                                     kFieldFontSize, DWRITE_FONT_WEIGHT_NORMAL, false, false);
        if (layout) {
            layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            r.DrawTextLayout(layout.Get(), inner.left - scrollX, bounds.top,
                             enabled ? palette.ink : WithAlpha(palette.ink, 0.5f));
        }
    }

    if (focused && enabled && caretVisible) {
        float cx = std::round(inner.left - scrollX + XForIndex(r, caret)) + 0.5f;
        (void)textTop;
        r.DrawLine(cx, bounds.top + 5.0f, cx, bounds.bottom - 5.0f, palette.ink, 1.0f);
    }

    r.PopAxisAlignedClip();
}

void D2DTextField::OnMouseDown(D2DRenderer& r, HWND hwnd, float dipX, float dipY, bool shiftHeld, bool doubleClick) {
    (void)dipY;
    if (!enabled) return;
    if (doubleClick) {
        SelectAll();
        return;
    }
    float localX = (dipX - (bounds.left + kFieldPadX)) + scrollX;
    size_t idx = HitTestIndex(r, localX);
    caret = idx;
    if (!shiftHeld) anchor = idx;
    EnsureCaretVisible(r);
    UpdateImeWindow(hwnd, r.DpiScale());
}

void D2DTextField::OnMouseMove(D2DRenderer& r, float dipX) {
    if (!enabled) return;
    float localX = (dipX - (bounds.left + kFieldPadX)) + scrollX;
    caret = HitTestIndex(r, localX);
}

bool D2DTextField::OnKeyDown(HWND hwnd, UINT vk, bool ctrl, bool shift) {
    if (!enabled) return false;
    if (ctrl) {
        switch (vk) {
            case 'A':
                SelectAll();
                return true;
            case 'C':
                if (!isPassword && HasSelection()) {
                    auto [s0, s1] = SelectionRange();
                    WriteClipboardText(hwnd, std::wstring_view(text).substr(s0, s1 - s0));
                }
                return true;
            case 'X':
                if (!isPassword && HasSelection()) {
                    auto [s0, s1] = SelectionRange();
                    WriteClipboardText(hwnd, std::wstring_view(text).substr(s0, s1 - s0));
                    ReplaceSelection(L"");
                }
                return true;
            case 'V': {
                std::wstring clip;
                if (ReadClipboardText(hwnd, clip)) {
                    // Single-line field: strip CR/LF
                    std::wstring clean;
                    clean.reserve(clip.size());
                    for (wchar_t c : clip) {
                        if (c != L'\r' && c != L'\n') clean.push_back(c);
                    }
                    ReplaceSelection(clean);
                }
                return true;
            }
            case 'Z': {
                std::swap(text, undoSnapshot);
                caret = anchor = text.size();
                if (onChanged) onChanged();
                return true;
            }
            case VK_BACK: {
                if (HasSelection()) {
                    ReplaceSelection(L"");
                } else if (caret > 0) {
                    undoSnapshot = text;
                    size_t pos = caret;
                    if (isPassword) {
                        pos = 0;
                    } else {
                        auto isWordChar = [](wchar_t ch) noexcept {
                            return (ch >= L'0' && ch <= L'9') ||
                                   (ch >= L'A' && ch <= L'Z') ||
                                   (ch >= L'a' && ch <= L'z') ||
                                   ch == L'_' || ch >= 0x80;
                        };
                        while (pos > 0 && IsWideSpaceOrZeroWidth(text[pos - 1])) --pos;
                        if (pos > 0) {
                            bool word = isWordChar(text[pos - 1]);
                            while (pos > 0 && !IsWideSpaceOrZeroWidth(text[pos - 1]) &&
                                   isWordChar(text[pos - 1]) == word) {
                                --pos;
                            }
                        }
                    }
                    text.erase(pos, caret - pos);
                    caret = anchor = pos;
                    if (onChanged) onChanged();
                }
                return true;
            }
        }
        return false;
    }

    auto stepPrev = [&](size_t pos) noexcept -> size_t {
        if (pos == 0) return 0;
        --pos;
        if (pos > 0 && text[pos] >= 0xDC00 && text[pos] <= 0xDFFF &&
            text[pos - 1] >= 0xD800 && text[pos - 1] <= 0xDBFF) {
            --pos;
        }
        return pos;
    };
    auto stepNext = [&](size_t pos) noexcept -> size_t {
        if (pos >= text.size()) return text.size();
        if (pos + 1 < text.size() && text[pos] >= 0xD800 && text[pos] <= 0xDBFF &&
            text[pos + 1] >= 0xDC00 && text[pos + 1] <= 0xDFFF) {
            return pos + 2;
        }
        return pos + 1;
    };

    switch (vk) {
        case VK_LEFT:
            if (!shift && HasSelection()) {
                caret = anchor = SelectionRange().first;
            } else {
                caret = stepPrev(caret);
                if (!shift) anchor = caret;
            }
            return true;
        case VK_RIGHT:
            if (!shift && HasSelection()) {
                caret = anchor = SelectionRange().second;
            } else {
                caret = stepNext(caret);
                if (!shift) anchor = caret;
            }
            return true;
        case VK_HOME:
            caret = 0;
            if (!shift) anchor = 0;
            return true;
        case VK_END:
            caret = text.size();
            if (!shift) anchor = caret;
            return true;
        case VK_BACK:
            if (HasSelection()) {
                ReplaceSelection(L"");
            } else if (caret > 0) {
                undoSnapshot = text;
                size_t prev = stepPrev(caret);
                text.erase(prev, caret - prev);
                caret = anchor = prev;
                if (onChanged) onChanged();
            }
            return true;
        case VK_DELETE:
            if (HasSelection()) {
                ReplaceSelection(L"");
            } else if (caret < text.size()) {
                undoSnapshot = text;
                size_t next = stepNext(caret);
                text.erase(caret, next - caret);
                anchor = caret;
                if (onChanged) onChanged();
            }
            return true;
        default:
            return false;
    }
}

bool D2DTextField::OnChar(wchar_t ch) {
    if (!enabled) return false;
    if (ch < 0x20 || ch == 0x7F) return false;
    wchar_t buf[2] = {ch, L'\0'};
    ReplaceSelection(std::wstring_view(buf, 1));
    return true;
}

void D2DTextField::UpdateImeWindow(HWND hwnd, float dpiScale) const noexcept {
    if (!hwnd) return;
    HIMC imc = ImmGetContext(hwnd);
    if (!imc) return;
    COMPOSITIONFORM cf{};
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = static_cast<LONG>((bounds.left + kFieldPadX + caretLocalX) * dpiScale);
    cf.ptCurrentPos.y = static_cast<LONG>((bounds.bottom - 2.0f) * dpiScale);
    ImmSetCompositionWindow(imc, &cf);
    ImmReleaseContext(hwnd, imc);
}

// ======================== PopupMenu ========================

namespace {

constexpr const wchar_t* kPopupClass = L"Luqri.PopupMenuWindow";
constexpr UINT_PTR kPopupScrollTimerId = 2;

struct PopupState {
    HWND hwnd = nullptr;
    HWND owner = nullptr;
    int controlTag = 0;
    D2DRenderer renderer;
    ThemePalette palette;
    std::vector<PopupMenuItem> items;
    std::vector<float> itemTops;
    std::vector<float> itemHeights;
    float contentHeight = 0.0f;
    float widthDip = 160.0f;
    float heightDip = 100.0f;
    float maxBadgeWidthDip = 0.0f;
    float scrollY = 0.0f;
    SmoothScroller scroller;
    bool scrollTimerRunning = false;
    int hoveredIndex = -1;
    std::function<void(int)> onChosen;
    std::function<void()> onDismissed;
    bool closing = false;
    bool hasDwmBorder = false;
};

PopupState* g_activePopup = nullptr;
HWND g_lastDismissedOwner = nullptr;
int g_lastDismissedTag = 0;
uint64_t g_lastDismissedTick = 0;

void ClosePopupInternal(PopupState* st, std::optional<int> chosenId) {
    if (!st || st->closing) return;
    st->closing = true;
    if (g_activePopup == st) g_activePopup = nullptr;
    if (!chosenId) {
        g_lastDismissedOwner = st->owner;
        g_lastDismissedTag = st->controlTag;
        g_lastDismissedTick = TickMs();
    }

    auto chosenCb = std::move(st->onChosen);
    auto dismissCb = std::move(st->onDismissed);
    HWND h = st->hwnd;
    st->hwnd = nullptr;
    if (h) DestroyWindow(h);

    if (chosenId && chosenCb) chosenCb(*chosenId);
    else if (dismissCb) dismissCb();
}

void UpdatePopupHoverAtCursor(PopupState* st) noexcept {
    if (!st || !st->hwnd) return;
    POINT pt{};
    if (!GetCursorPos(&pt) || !ScreenToClient(st->hwnd, &pt)) return;
    RECT cli{};
    GetClientRect(st->hwnd, &cli);
    if (!PtInRect(&cli, pt)) return;

    float scale = st->renderer.DpiScale();
    float y = static_cast<float>(pt.y) / scale - 4.0f + st->scrollY;
    int hit = -1;
    for (size_t i = 0; i < st->items.size(); ++i) {
        if (y >= st->itemTops[i] && y < st->itemTops[i] + st->itemHeights[i]) {
            if (!st->items[i].isSeparator && st->items[i].enabled) {
                hit = static_cast<int>(i);
            }
            break;
        }
    }
    st->hoveredIndex = hit;
}

void PaintPopup(PopupState* st) {
    if (!st || !st->hwnd || !st->renderer.BeginDraw()) return;
    auto& r = st->renderer;
    const auto& p = st->palette;

    if (!r.IsDrawingToDC()) {
        float viewH = std::max(1.0f, st->heightDip - 8.0f);
        float maxScroll = std::max(0.0f, st->contentHeight - viewH);
        if (st->scroller.Step(HighResTimeSeconds(), maxScroll)) {
            st->scrollY = st->scroller.current;
            UpdatePopupHoverAtCursor(st);
        }
    }

    D2D1_RECT_F full{0, 0, st->widthDip, st->heightDip};
    r.Clear(p.surface);
    if (!st->hasDwmBorder) {
        r.StrokeRounded(full, 0.0f, p.line, 1.0f);
    }

    D2D1_RECT_F inner{4.0f, 4.0f, st->widthDip - 4.0f, st->heightDip - 4.0f};
    r.PushAxisAlignedClip(inner);

    for (size_t i = 0; i < st->items.size(); ++i) {
        const auto& item = st->items[i];
        float top = 4.0f + st->itemTops[i] - st->scrollY;
        float h = st->itemHeights[i];
        if (top + h < 0.0f || top > st->heightDip) continue;

        if (item.isSeparator) {
            float sy = std::round(top + h * 0.5f) + 0.5f;
            r.DrawLine(10.0f, sy, st->widthDip - 10.0f, sy, WithAlpha(p.line, 0.65f), 1.0f);
            continue;
        }

        D2D1_RECT_F rowRc{4.5f, top, st->widthDip - 4.5f, top + h};
        if (static_cast<int>(i) == st->hoveredIndex && item.enabled) {
            r.FillRounded(rowRc, 4.5f, p.hover);
        } else if (item.selected) {
            r.FillRounded(rowRc, 4.5f, p.settingsCard);
        }

        float alpha = item.enabled ? 1.0f : 0.48f;
        float leftX = rowRc.left + 9.0f;

        if (item.useAppIcon) {
            float iconY = top + (h - 16.0f) * 0.5f;
            r.DrawAppIcon(D2D1::RectF(leftX, iconY, leftX + 16.0f, iconY + 16.0f));
            leftX += 25.0f;
        } else if (item.iconResId != 0) {
            float iconY = top + (h - 16.0f) * 0.5f;
            D2D1_COLOR_F iconCol = item.accentIcon
                ? WithAlpha(p.accent, alpha)
                : WithAlpha(p.ink, 0.80f * alpha);
            r.DrawSvg(item.iconResId, D2D1::RectF(leftX, iconY, leftX + 16.0f, iconY + 16.0f),
                      iconCol, 1.35f);
            leftX += 25.0f;
        } else {
            if (item.selected) {
                float cy = top + (h - 12.0f) * 0.5f;
                r.DrawSvg(IDR_SVG_CHECK, D2D1::RectF(leftX, cy, leftX + 12.0f, cy + 12.0f),
                          WithAlpha(p.accent, alpha), 1.8f);
            }
            leftX += 20.0f;
        }

        float rightLimit = rowRc.right - 10.0f;
        if (!item.rightBadge.empty()) {
            float bw = std::max(54.0f, st->maxBadgeWidthDip + 6.0f);
            D2D1_RECT_F badgeRc{rightLimit - bw, top, rightLimit, top + h};
            r.DrawTextStr(item.rightBadge, badgeRc, 12.0f, WithAlpha(p.muted, alpha),
                          DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING,
                          DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false, false, item.monospaceBadge);
            rightLimit -= (st->maxBadgeWidthDip + 18.0f);
        }

        if (item.subtitle.empty()) {
            r.DrawTextStr(item.title, D2D1::RectF(leftX, top, rightLimit, top + h),
                          13.0f, WithAlpha(p.ink, alpha),
                          DWRITE_FONT_WEIGHT_NORMAL,
                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        } else {
            r.DrawTextStr(item.title, D2D1::RectF(leftX, top + 5.0f, rightLimit, top + 23.0f),
                          13.0f, WithAlpha(p.ink, alpha), DWRITE_FONT_WEIGHT_MEDIUM,
                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
            r.DrawTextStr(item.subtitle, D2D1::RectF(leftX, top + 23.0f, rightLimit, top + h - 4.0f),
                          11.5f, WithAlpha(p.muted, alpha), DWRITE_FONT_WEIGHT_NORMAL,
                          DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        }
    }

    r.PopAxisAlignedClip();
    r.DrawOverlayScrollbar(inner, st->contentHeight, st->scrollY, 0.85f, p);
    if (!r.EndDraw()) {
        r.Attach(st->hwnd, false);
        InvalidateRect(st->hwnd, nullptr, FALSE);
    }
}

LRESULT CALLBACK PopupWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* st = reinterpret_cast<PopupState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            PaintPopup(st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            if (hdc) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                HBRUSH br = CreateSolidBrush(ToColorRef(st->palette.surface));
                FillRect(hdc, &rc, br);
                DeleteObject(br);
            }
            return 1;
        }
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            float scale = st->renderer.DpiScale();
            float y = GET_Y_LPARAM(lParam) / scale - 4.0f + st->scrollY;
            int hit = -1;
            for (size_t i = 0; i < st->items.size(); ++i) {
                if (y >= st->itemTops[i] && y < st->itemTops[i] + st->itemHeights[i]) {
                    if (!st->items[i].isSeparator && st->items[i].enabled) {
                        hit = static_cast<int>(i);
                    }
                    break;
                }
            }
            if (hit != st->hoveredIndex) {
                st->hoveredIndex = hit;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (st->hoveredIndex != -1) {
                st->hoveredIndex = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEWHEEL: {
            float viewH = std::max(1.0f, st->heightDip - 8.0f);
            float maxScroll = std::max(0.0f, st->contentHeight - viewH);
            if (maxScroll > 0.0f) {
                int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                if (st->scroller.OnWheel(delta, 28.0f, viewH, maxScroll)) {
                    st->scrollY = st->scroller.current;
                    UpdatePopupHoverAtCursor(st);
                    if (st->scroller.animating && !st->scrollTimerRunning) {
                        SetTimer(hwnd, kPopupScrollTimerId, 10, nullptr);
                        st->scrollTimerRunning = true;
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        }
        case WM_TIMER: {
            if (wParam == kPopupScrollTimerId) {
                float viewH = std::max(1.0f, st->heightDip - 8.0f);
                float maxScroll = std::max(0.0f, st->contentHeight - viewH);
                if (st->scroller.Step(HighResTimeSeconds(), maxScroll)) {
                    st->scrollY = st->scroller.current;
                    UpdatePopupHoverAtCursor(st);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
                if (!st->scroller.animating && st->scrollTimerRunning) {
                    KillTimer(hwnd, kPopupScrollTimerId);
                    st->scrollTimerRunning = false;
                }
                return 0;
            }
            break;
        }
        case WM_LBUTTONUP:
        case WM_LBUTTONDOWN: {
            if (msg == WM_LBUTTONDOWN) return 0;
            if (st->hoveredIndex >= 0 && st->hoveredIndex < static_cast<int>(st->items.size())) {
                const auto& item = st->items[static_cast<size_t>(st->hoveredIndex)];
                if (item.enabled) {
                    int id = item.id;
                    ClosePopupInternal(st, id);
                }
            }
            return 0;
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                ClosePopupInternal(st, std::nullopt);
                return 0;
            }
            if (wParam == VK_UP || wParam == VK_DOWN) {
                int count = static_cast<int>(st->items.size());
                if (count > 0) {
                    int step = (wParam == VK_DOWN) ? 1 : -1;
                    int cur = st->hoveredIndex;
                    if (cur < 0 || cur >= count) {
                        cur = (wParam == VK_DOWN) ? -1 : count;
                    }
                    for (int tries = 0; tries < count; ++tries) {
                        cur = (cur + step + count) % count;
                        if (st->items[static_cast<size_t>(cur)].enabled) {
                            st->hoveredIndex = cur;
                            float top = st->itemTops[static_cast<size_t>(cur)];
                            float bot = top + st->itemHeights[static_cast<size_t>(cur)];
                            float viewH = st->heightDip - 8.0f;
                            if (top < st->scrollY) st->scrollY = top;
                            else if (bot > st->scrollY + viewH) st->scrollY = bot - viewH;
                            st->scroller.Reset(st->scrollY);
                            if (st->scrollTimerRunning) {
                                KillTimer(hwnd, kPopupScrollTimerId);
                                st->scrollTimerRunning = false;
                            }
                            InvalidateRect(hwnd, nullptr, FALSE);
                            break;
                        }
                    }
                }
                return 0;
            }
            if (wParam == VK_RETURN || wParam == VK_SPACE) {
                if (st->hoveredIndex >= 0 && st->hoveredIndex < static_cast<int>(st->items.size())) {
                    const auto& item = st->items[static_cast<size_t>(st->hoveredIndex)];
                    if (item.enabled) {
                        int id = item.id;
                        ClosePopupInternal(st, id);
                    }
                }
                return 0;
            }
            break;
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                ClosePopupInternal(st, std::nullopt);
                return 0;
            }
            break;
        case WM_NCDESTROY:
            if (st->scrollTimerRunning) {
                KillTimer(hwnd, kPopupScrollTimerId);
                st->scrollTimerRunning = false;
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (g_activePopup == st) g_activePopup = nullptr;
            delete st;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void PopupMenu::DismissActive() noexcept {
    if (g_activePopup) {
        ClosePopupInternal(g_activePopup, std::nullopt);
    }
}

bool PopupMenu::IsOpen() noexcept {
    return g_activePopup != nullptr;
}

bool PopupMenu::WasJustDismissedFor(HWND owner, int controlTag) noexcept {
    if (!owner || controlTag == 0) return false;
    if (g_lastDismissedOwner != owner || g_lastDismissedTag != controlTag) return false;
    bool recent = (TickMs() - g_lastDismissedTick) <= 280;
    if (recent) {
        g_lastDismissedTag = 0;
    }
    return recent;
}

void PopupMenu::Show(HWND owner, POINT screenAnchor, float minWidthDip,
                     std::vector<PopupMenuItem> items, const ThemePalette& palette,
                     std::function<void(int selectedId)> onChosen,
                     std::function<void()> onDismissed,
                     bool rightAlignAnchor,
                     int controlTag,
                     bool preferAboveAnchor) {
    DismissActive();
    if (items.empty()) return;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &PopupWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kPopupClass;
    RegisterClassExW(&wc);

    auto* st = new PopupState();
    st->owner = owner;
    st->controlTag = controlTag;
    st->palette = palette;
    st->items = std::move(items);
    st->onChosen = std::move(onChosen);
    st->onDismissed = std::move(onDismissed);

    float scale = GetWindowDpiScale(owner);
    HMONITOR mon = MonitorFromPoint(screenAnchor, MONITOR_DEFAULTTONEAREST);
    if (mon) {
        UINT dpiX = 96, dpiY = 96;
        using FnGetDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static HMODULE shcore = GetModuleHandleW(L"shcore.dll");
        static auto getDpi = shcore ? reinterpret_cast<FnGetDpi>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
        if (getDpi && SUCCEEDED(getDpi(mon, 0, &dpiX, &dpiY)) && dpiX > 0) {
            scale = static_cast<float>(dpiX) / 96.0f;
        }
    }

    for (const auto& it : st->items) {
        if (!it.isSeparator && !it.rightBadge.empty()) {
            D2D1_SIZE_F bsz = st->renderer.MeasureText(
                it.rightBadge, 240.0f, 12.0f, DWRITE_FONT_WEIGHT_NORMAL, false, it.monospaceBadge);
            st->maxBadgeWidthDip = std::max(st->maxBadgeWidthDip, std::ceil(bsz.width));
        }
    }

    float maxTitleW = std::max(148.0f, minWidthDip);
    float y = 0.0f;
    for (size_t idx = 0; idx < st->items.size(); ++idx) {
        auto& it = st->items[idx];
        if (it.isSeparator) {
            it.enabled = false;
            float rowH = 9.0f;
            st->itemTops.push_back(y);
            st->itemHeights.push_back(rowH);
            y += rowH;
            continue;
        }
        if (it.selected && it.enabled && st->hoveredIndex < 0) {
            st->hoveredIndex = static_cast<int>(idx);
        }
        float rowH = it.subtitle.empty() ? 28.0f : 46.0f;
        st->itemTops.push_back(y);
        st->itemHeights.push_back(rowH);
        y += rowH;

        float leadW = (it.useAppIcon || it.iconResId != 0) ? 25.0f : 20.0f;
        float badgeW = it.rightBadge.empty() ? 0.0f : (st->maxBadgeWidthDip + 20.0f);
        D2D1_SIZE_F tsz = st->renderer.MeasureText(
            it.title, 400.0f, 13.0f,
            it.subtitle.empty() ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_MEDIUM,
            false);
        float measuredW = tsz.width + leadW + badgeW + 28.0f;
        if (!it.subtitle.empty()) {
            D2D1_SIZE_F ssz = st->renderer.MeasureText(it.subtitle, 400.0f, 11.5f,
                                                       DWRITE_FONT_WEIGHT_NORMAL, false);
            measuredW = std::max(measuredW, ssz.width + leadW + badgeW + 28.0f);
        }
        maxTitleW = std::max(maxTitleW, std::min(420.0f, std::ceil(measuredW)));
    }

    st->contentHeight = y;
    st->widthDip = maxTitleW;
    st->heightDip = std::min(320.0f, y + 8.0f);

    int pxW = static_cast<int>(std::ceil(st->widthDip * scale));
    int pxH = static_cast<int>(std::ceil(st->heightDip * scale));
    RECT work = GetMonitorWorkArea(screenAnchor);

    int rawX = rightAlignAnchor ? (screenAnchor.x - pxW) : screenAnchor.x;
    int posX = std::clamp<int>(rawX, work.left + 6, std::max<int>(work.left + 6, work.right - pxW - 6));
    int posY = 0;
    if (preferAboveAnchor) {
        int midWorkY = (work.top + work.bottom) / 2;
        if (screenAnchor.y >= midWorkY) {
            int bottomAnchor = std::min<int>(screenAnchor.y - static_cast<int>(4 * scale),
                                             work.bottom - static_cast<int>(6 * scale));
            posY = std::max<int>(work.top + 6, bottomAnchor - pxH);
        } else {
            int topAnchor = std::max<int>(screenAnchor.y + static_cast<int>(4 * scale),
                                          work.top + static_cast<int>(6 * scale));
            posY = std::min<int>(std::max<int>(work.top + 6, work.bottom - pxH - 6), topAnchor);
        }
    } else {
        posY = screenAnchor.y + static_cast<int>(3 * scale);
        if (posY + pxH > work.bottom - 6) {
            posY = std::max<int>(work.top + 6, screenAnchor.y - pxH - static_cast<int>(28 * scale));
        }
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kPopupClass, L"", WS_POPUP,
        posX, posY, pxW, pxH,
        owner, nullptr, hInst, st);
    if (!hwnd) {
        delete st;
        return;
    }

    st->hwnd = hwnd;
    g_activePopup = st;
    SetWindowCloaked(hwnd, true);
    ApplyDwmWindowFrame(hwnd, palette.dark, true);
    st->hasDwmBorder = SetDwmWindowBorderColor(hwnd, palette.line);
    st->renderer.Attach(hwnd, false);

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    if (HDC hdc = GetDC(hwnd)) {
        RECT cli{};
        GetClientRect(hwnd, &cli);
        float dpi = static_cast<float>(std::max(96u, GetDpiForWindow(hwnd)));
        if (st->renderer.BeginDrawDC(hdc, cli, dpi, false)) {
            PaintPopup(st);
            st->renderer.EndDrawDC();
        }
        ReleaseDC(hwnd, hdc);
    }
    ValidateRect(hwnd, nullptr);
    GdiFlush();
    SetWindowCloaked(hwnd, false);
    PaintPopup(st);
    SetForegroundWindow(hwnd);
}

// ======================== ToastOverlay ========================

namespace {

constexpr const wchar_t* kToastClass = L"Luqri.ToastOverlay";
constexpr UINT_PTR kToastTimerId = 1;

struct ToastState {
    HWND hwnd = nullptr;
    D2DRenderer renderer;
    ThemePalette palette;
    std::wstring text;
    float widthDip = 200.0f;
    float heightDip = 44.0f;
    bool hasDwmBorder = false;
};

ToastState* g_activeToast = nullptr;

void PaintToast(ToastState* st) {
    if (!st || !st->hwnd || !st->renderer.BeginDraw()) return;
    D2D1_RECT_F full{0, 0, st->widthDip, st->heightDip};
    st->renderer.Clear(st->palette.surface);
    if (!st->hasDwmBorder) {
        st->renderer.StrokeRounded(full, 0.0f, st->palette.line, 1.0f);
    }
    st->renderer.DrawTextStr(st->text,
                             D2D1::RectF(12.0f, 9.0f, st->widthDip - 12.0f, st->heightDip - 9.0f),
                             13.0f, st->palette.ink, DWRITE_FONT_WEIGHT_NORMAL,
                             DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                             false, true, false);
    if (!st->renderer.EndDraw()) {
        st->renderer.Attach(st->hwnd, false);
        InvalidateRect(st->hwnd, nullptr, FALSE);
    }
}

LRESULT CALLBACK ToastWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* st = reinterpret_cast<ToastState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            PaintToast(st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            if (hdc) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                HBRUSH br = CreateSolidBrush(ToColorRef(st->palette.surface));
                FillRect(hdc, &rc, br);
                DeleteObject(br);
            }
            return 1;
        }
        case WM_LBUTTONDOWN:
        case WM_TIMER:
            DestroyWindow(hwnd);
            return 0;
        case WM_NCDESTROY:
            KillTimer(hwnd, kToastTimerId);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (g_activeToast == st) g_activeToast = nullptr;
            delete st;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

void ToastOverlay::CloseActive() noexcept {
    if (g_activeToast && g_activeToast->hwnd) {
        DestroyWindow(g_activeToast->hwnd);
    }
    g_activeToast = nullptr;
}

bool ToastOverlay::IsVisible() noexcept {
    return g_activeToast != nullptr && g_activeToast->hwnd != nullptr && IsWindow(g_activeToast->hwnd);
}

void ToastOverlay::Show(std::wstring_view message, POINT screenAnchor,
                        const ThemePalette& palette, UINT durationMs) {
    CloseActive();
    if (message.empty()) return;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &ToastWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kToastClass;
    RegisterClassExW(&wc);

    auto* st = new ToastState();
    st->palette = palette;
    st->text.assign(message);

    D2D1_SIZE_F measured = st->renderer.MeasureText(st->text, 316.0f, 13.0f,
                                                    DWRITE_FONT_WEIGHT_NORMAL, true, false);
    st->widthDip = std::clamp(measured.width + 26.0f, 120.0f, 342.0f);
    st->heightDip = std::max(36.0f, measured.height + 18.0f);

    RECT work = GetMonitorWorkArea(screenAnchor);
    HMONITOR mon = MonitorFromPoint(screenAnchor, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 96, dpiY = 96;
    if (mon) {
        using FnGetDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static HMODULE shcore = GetModuleHandleW(L"shcore.dll");
        static auto getDpi = shcore ? reinterpret_cast<FnGetDpi>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
        if (getDpi) getDpi(mon, 0, &dpiX, &dpiY);
    }
    float scale = std::max(96u, dpiX) / 96.0f;

    int pxW = static_cast<int>(std::ceil(st->widthDip * scale));
    int pxH = static_cast<int>(std::ceil(st->heightDip * scale));
    int x = std::clamp<int>(screenAnchor.x + 12, work.left + 6, std::max<int>(work.left + 6, work.right - pxW - 6));
    int y = std::clamp<int>(screenAnchor.y + 12, work.top + 6, std::max<int>(work.top + 6, work.bottom - pxH - 6));

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kToastClass, L"OCR 提示", WS_POPUP,
        x, y, pxW, pxH,
        nullptr, nullptr, hInst, st);
    if (!hwnd) {
        delete st;
        return;
    }

    st->hwnd = hwnd;
    g_activeToast = st;
    SetWindowCloaked(hwnd, true);
    ApplyDwmWindowFrame(hwnd, palette.dark, true);
    st->hasDwmBorder = SetDwmWindowBorderColor(hwnd, palette.line);
    st->renderer.Attach(hwnd, false);
    SetTimer(hwnd, kToastTimerId, durationMs, nullptr);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    if (HDC hdc = GetDC(hwnd)) {
        RECT cli{};
        GetClientRect(hwnd, &cli);
        float dpi = static_cast<float>(std::max(96u, GetDpiForWindow(hwnd)));
        if (st->renderer.BeginDrawDC(hdc, cli, dpi, false)) {
            PaintToast(st);
            st->renderer.EndDrawDC();
        }
        ReleaseDC(hwnd, hdc);
    }
    ValidateRect(hwnd, nullptr);
    GdiFlush();
    SetWindowCloaked(hwnd, false);
    PaintToast(st);
}

// ======================== NativeTooltip ========================

NativeTooltip::~NativeTooltip() {
    if (tipHwnd_) {
        DestroyWindow(tipHwnd_);
        tipHwnd_ = nullptr;
    }
}

void NativeTooltip::Init(HWND owner) {
    if (tipHwnd_ || !owner) return;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);

    tipHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
        WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
        owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!tipHwnd_) return;

    SetWindowPos(tipHwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SendMessageW(tipHwnd_, TTM_SETMAXTIPWIDTH, 0, 320);
    SendMessageW(tipHwnd_, TTM_SETDELAYTIME, TTDT_INITIAL, 120);
    SendMessageW(tipHwnd_, TTM_SETDELAYTIME, TTDT_AUTOPOP, 12000);
}

void NativeTooltip::UpdateText(HWND owner, std::wstring_view tipText) {
    if (!tipHwnd_ || !owner) return;
    if (currentText_ == tipText) return;
    currentText_.assign(tipText);

    TOOLINFOW ti{};
    ti.cbSize = TTTOOLINFOW_V1_SIZE;
    ti.uFlags = TTF_SUBCLASS | TTF_IDISHWND;
    ti.hwnd = owner;
    ti.uId = reinterpret_cast<UINT_PTR>(owner);
    ti.lpszText = currentText_.empty() ? nullptr : currentText_.data();

    if (!registered_) {
        SendMessageW(tipHwnd_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
        registered_ = true;
    } else {
        SendMessageW(tipHwnd_, TTM_POP, 0, 0);
        SendMessageW(tipHwnd_, TTM_ACTIVATE, FALSE, 0);
        SendMessageW(tipHwnd_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    }

    BOOL active = currentText_.empty() ? FALSE : TRUE;
    SendMessageW(tipHwnd_, TTM_ACTIVATE, active, 0);
    if (active) {
        SendMessageW(tipHwnd_, TTM_UPDATE, 0, 0);
        POINT screenPt{};
        if (GetCursorPos(&screenPt)) {
            POINT clientPt = screenPt;
            ScreenToClient(owner, &clientPt);
            MSG relayMsg{};
            relayMsg.hwnd = owner;
            relayMsg.message = WM_MOUSEMOVE;
            relayMsg.wParam = 0;
            relayMsg.lParam = MAKELPARAM(clientPt.x, clientPt.y);
            relayMsg.time = GetTickCount();
            relayMsg.pt = screenPt;
            SendMessageW(tipHwnd_, TTM_RELAYEVENT, 0, reinterpret_cast<LPARAM>(&relayMsg));
        }
    }
}

void NativeTooltip::Hide() noexcept {
    if (tipHwnd_) {
        SendMessageW(tipHwnd_, TTM_POP, 0, 0);
    }
}

} // namespace luqri
