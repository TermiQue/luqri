#include "selection.hpp"
#include "shortcuts.hpp"

#include <condition_variable>
#include <ole2.h>
#include <uiautomation.h>

namespace luqri {

namespace {

struct TargetProcesses {
    DWORD primaryPid = 0;
    DWORD childPid = 0;

    [[nodiscard]] bool Matches(DWORD pid) const noexcept {
        return pid != 0 && (pid == primaryPid || (childPid != 0 && pid == childPid));
    }
};

TargetProcesses ResolveTargetProcesses(HWND window) noexcept {
    TargetProcesses out{};
    if (!window) return out;
    GetWindowThreadProcessId(window, &out.primaryPid);

    wchar_t cls[64]{};
    if (GetClassNameW(window, cls, 64) > 0 && _wcsicmp(cls, L"ApplicationFrameWindow") == 0) {
        EnumChildWindows(window, [](HWND child, LPARAM param) -> BOOL {
            wchar_t childCls[64]{};
            if (GetClassNameW(child, childCls, 64) > 0 &&
                _wcsicmp(childCls, L"Windows.UI.Core.CoreWindow") == 0) {
                DWORD cpid = 0;
                GetWindowThreadProcessId(child, &cpid);
                auto* dst = reinterpret_cast<TargetProcesses*>(param);
                if (cpid != 0 && cpid != dst->primaryPid) {
                    dst->childPid = cpid;
                    return FALSE;
                }
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&out));
    }
    return out;
}

struct AutomationResult {
    std::optional<std::string> text;
    bool isProtected = false;
};

AutomationResult QueryUiAutomationWithInstance(IUIAutomation* uia, TargetProcesses targets) {
    AutomationResult result;
    if (!uia) return result;

    ComPtr<IUIAutomationElement> element;
    if (FAILED(uia->GetFocusedElement(&element)) || !element) {
        return result;
    }

    int elemPid = 0;
    if (FAILED(element->get_CurrentProcessId(&elemPid)) || !targets.Matches(static_cast<DWORD>(elemPid))) {
        return result;
    }

    ComPtr<IUIAutomationTreeWalker> walker;
    uia->get_RawViewWalker(&walker);

    for (int depth = 0; depth < 5 && element; ++depth) {
        BOOL isPwd = FALSE;
        if (SUCCEEDED(element->get_CurrentIsPassword(&isPwd)) && isPwd) {
            result.isProtected = true;
            return result;
        }

        ComPtr<IUnknown> rawPattern;
        if (SUCCEEDED(element->GetCurrentPattern(UIA_TextPatternId, &rawPattern)) && rawPattern) {
            ComPtr<IUIAutomationTextPattern> textPattern;
            if (SUCCEEDED(rawPattern.As(&textPattern)) && textPattern) {
                ComPtr<IUIAutomationTextRangeArray> ranges;
                if (SUCCEEDED(textPattern->GetSelection(&ranges)) && ranges) {
                    int len = 0;
                    ranges->get_Length(&len);
                    std::wstring combined;
                    for (int i = 0; i < len; ++i) {
                        ComPtr<IUIAutomationTextRange> range;
                        if (SUCCEEDED(ranges->GetElement(i, &range)) && range) {
                            BSTR bstr = nullptr;
                            if (SUCCEEDED(range->GetText(-1, &bstr)) && bstr) {
                                if (!combined.empty()) combined.push_back(L'\n');
                                combined.append(bstr, SysStringLen(bstr));
                                SysFreeString(bstr);
                            }
                        }
                    }
                    if (!TrimWide(combined).empty()) {
                        result.text = ToUtf8(combined);
                        return result;
                    }
                }
            }
        }

        if (!walker) break;
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(element.Get(), &parent)) || !parent) break;
        int parentPid = 0;
        if (FAILED(parent->get_CurrentProcessId(&parentPid)) || !targets.Matches(static_cast<DWORD>(parentPid))) break;
        element = std::move(parent);
    }

    return result;
}

bool SendCtrlCKeystroke() noexcept {
    auto makeKey = [](WORD vk, bool up) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = vk;
        in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        return in;
    };
    INPUT inputs[4] = {
        makeKey(VK_CONTROL, false),
        makeKey('C', false),
        makeKey('C', true),
        makeKey(VK_CONTROL, true)
    };
    return SendInput(4, inputs, sizeof(INPUT)) == 4;
}

bool ClipboardOwnedByTargets(TargetProcesses targets) noexcept {
    HWND owner = GetClipboardOwner();
    if (!owner) return false;
    DWORD ownerPid = 0;
    GetWindowThreadProcessId(owner, &ownerPid);
    return targets.Matches(ownerPid);
}

bool IsNonGlobalClipboardFormat(UINT fmt) noexcept {
    if (fmt == CF_BITMAP || fmt == CF_METAFILEPICT || fmt == CF_PALETTE || fmt == CF_ENHMETAFILE ||
        fmt == CF_DSPBITMAP || fmt == CF_DSPMETAFILEPICT || fmt == CF_DSPENHMETAFILE) {
        return true;
    }
    if (fmt >= CF_GDIOBJFIRST && fmt <= CF_GDIOBJLAST) return true;
    if (fmt >= CF_PRIVATEFIRST && fmt <= CF_PRIVATELAST) return true;
    return false;
}

struct ClipboardDeepSnapshot {
    struct GlobalEntry {
        UINT format = 0;
        std::vector<uint8_t> bytes;
    };

    static constexpr size_t kMaxSnapshotBytes = 16 * 1024 * 1024;
    static constexpr size_t kZeroizeThreshold = 256 * 1024;

    bool capturedDeep = false;
    std::vector<GlobalEntry> entries;
    HBITMAP clonedBitmap = nullptr;
    ComPtr<IDataObject> oleFallback;

    ~ClipboardDeepSnapshot() {
        ClearEntries();
    }

    void ClearEntries() noexcept {
        for (auto& e : entries) {
            if (!e.bytes.empty() && e.format != CF_DIB && e.format != CF_DIBV5 &&
                e.bytes.size() <= kZeroizeThreshold) {
                SecureZeroMemory(e.bytes.data(), e.bytes.size());
            }
        }
        entries.clear();
        if (clonedBitmap) {
            DeleteObject(clonedBitmap);
            clonedBitmap = nullptr;
        }
    }

    bool Capture() {
        if (OpenClipboard(nullptr)) {
            size_t totalBytes = 0;
            bool overflow = false;
            bool hasDib = (IsClipboardFormatAvailable(CF_DIB) != FALSE ||
                           IsClipboardFormatAvailable(CF_DIBV5) != FALSE);
            bool hasUnicode = (IsClipboardFormatAvailable(CF_UNICODETEXT) != FALSE);

            UINT fmt = 0;
            while ((fmt = EnumClipboardFormats(fmt)) != 0) {
                if (hasUnicode && (fmt == CF_TEXT || fmt == CF_OEMTEXT)) continue;

                if (fmt == CF_BITMAP && !hasDib) {
                    HBITMAP srcBmp = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
                    if (srcBmp && !clonedBitmap) {
                        clonedBitmap = static_cast<HBITMAP>(
                            CopyImage(srcBmp, IMAGE_BITMAP, 0, 0, LR_CREATEDIBSECTION));
                    }
                    continue;
                }

                if (IsNonGlobalClipboardFormat(fmt)) continue;

                HANDLE hData = GetClipboardData(fmt);
                if (!hData) continue;
                SIZE_T sz = GlobalSize(hData);
                if (sz == 0) continue;
                if (sz > kMaxSnapshotBytes || totalBytes + sz > kMaxSnapshotBytes) {
                    overflow = true;
                    break;
                }
                const void* ptr = GlobalLock(hData);
                if (!ptr) continue;
                GlobalEntry entry;
                entry.format = fmt;
                entry.bytes.resize(static_cast<size_t>(sz));
                std::memcpy(entry.bytes.data(), ptr, static_cast<size_t>(sz));
                GlobalUnlock(hData);

                totalBytes += entry.bytes.size();
                entries.push_back(std::move(entry));
            }
            CloseClipboard();

            if (!overflow) {
                capturedDeep = true;
                return true;
            }
            ClearEntries();
        }

        return SUCCEEDED(OleGetClipboard(&oleFallback));
    }

    void Restore() noexcept {
        if (capturedDeep) {
            if (!OpenClipboard(nullptr)) return;
            EmptyClipboard();
            for (const auto& e : entries) {
                HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, e.bytes.size());
                if (!hMem) continue;
                void* dst = GlobalLock(hMem);
                if (!dst) {
                    GlobalFree(hMem);
                    continue;
                }
                std::memcpy(dst, e.bytes.data(), e.bytes.size());
                GlobalUnlock(hMem);
                if (!SetClipboardData(e.format, hMem)) {
                    GlobalFree(hMem);
                }
            }
            if (clonedBitmap) {
                if (SetClipboardData(CF_BITMAP, clonedBitmap)) {
                    clonedBitmap = nullptr;
                }
            }
            CloseClipboard();
            return;
        }

        if (oleFallback) {
            if (SUCCEEDED(OleSetClipboard(oleFallback.Get()))) {
                OleFlushClipboard();
            }
        }
    }
};

std::optional<std::wstring> ReadClipboardUnicodeText(HWND hwndForOpen = nullptr) noexcept {
    if (!OpenClipboard(hwndForOpen)) return std::nullopt;
    std::optional<std::wstring> out;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const auto* ptr = static_cast<const wchar_t*>(GlobalLock(hData));
        if (ptr) {
            out = std::wstring(ptr);
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return out;
}

std::optional<std::string> ReadFromRecentPhysicalCopy(HWND window,
                                                      TargetProcesses targets,
                                                      DWORD preCopySeq,
                                                      const CancellationToken& token) {
    const uint64_t deadline = TickMs() + 75;
    while (true) {
        if (token.IsCancelled() || GetForegroundWindow() != window) {
            return std::nullopt;
        }
        DWORD curSeq = GetClipboardSequenceNumber();
        if (curSeq != preCopySeq) {
            if (!ClipboardOwnedByTargets(targets)) {
                return std::nullopt;
            }
            std::optional<std::wstring> textW;
            for (int openTry = 0; openTry < 5; ++openTry) {
                textW = ReadClipboardUnicodeText();
                if (textW.has_value()) break;
                Sleep(3);
            }
            if (!token.IsCancelled() && GetForegroundWindow() == window &&
                ClipboardOwnedByTargets(targets) && textW && !TrimWide(*textW).empty()) {
                return ToUtf8(*textW);
            }
            return std::nullopt;
        }
        if (TickMs() >= deadline) {
            break;
        }
        Sleep(2);
    }
    return std::nullopt;
}

std::optional<std::string> ReadViaClipboardCopy(HWND window, TargetProcesses targets, const CancellationToken& token) {
    uint64_t modDeadline = TickMs() + 320;
    while (QueryAsyncModifiers() != 0 && TickMs() < modDeadline) {
        token.ThrowIfCancelled();
        Sleep(3);
    }
    if (QueryAsyncModifiers() != 0 || GetForegroundWindow() != window) {
        return std::nullopt;
    }

    HRESULT oleHr = OleInitialize(nullptr);
    struct OleGuard {
        HRESULT hr;
        ~OleGuard() { if (SUCCEEDED(hr)) OleUninitialize(); }
    } oleGuard{oleHr};

    DWORD origSeq = GetClipboardSequenceNumber();
    ClipboardDeepSnapshot snapshot;
    if (!snapshot.Capture() || GetClipboardSequenceNumber() != origSeq) {
        return std::nullopt;
    }

    bool sentKeystroke = false;
    std::optional<DWORD> observedCopySeq;
    struct RestoreGuard {
        bool& sent;
        DWORD origSeq;
        std::optional<DWORD>& observedSeq;
        TargetProcesses targets;
        ClipboardDeepSnapshot& snap;
        ~RestoreGuard() {
            if (!sent) return;
            DWORD curSeq = GetClipboardSequenceNumber();
            if ((observedSeq && *observedSeq == curSeq) ||
                (curSeq != origSeq && ClipboardOwnedByTargets(targets))) {
                snap.Restore();
            }
        }
    } restore{sentKeystroke, origSeq, observedCopySeq, targets, snapshot};

    token.ThrowIfCancelled();
    if (!SendCtrlCKeystroke()) return std::nullopt;
    sentKeystroke = true;

    // Fast high-cadence sequence polling:
    // -GetClipboardSequenceNumber() is a 10ns user32 shared-page read.
    // -Returns within ~10-16ms when text is selected, and times out cleanly at ~65ms when nothing is selected.
    const uint64_t waitDeadline = TickMs() + 65;
    while (TickMs() < waitDeadline) {
        Sleep(2);
        DWORD seq = GetClipboardSequenceNumber();
        if (seq != origSeq && ClipboardOwnedByTargets(targets)) {
            observedCopySeq = seq;
        }
        if (token.IsCancelled() || GetForegroundWindow() != window) {
            return std::nullopt;
        }
        if (seq == origSeq) {
            continue;
        }
        if (!ClipboardOwnedByTargets(targets)) {
            return std::nullopt;
        }

        // Wait briefly if target process does a two-step EmptyClipboard + SetClipboardData update.
        Sleep(3);
        std::optional<std::wstring> textW;
        for (int openTry = 0; openTry < 4; ++openTry) {
            textW = ReadClipboardUnicodeText();
            if (textW.has_value()) break;
            Sleep(3);
        }

        DWORD afterSeq = GetClipboardSequenceNumber();
        if (!ClipboardOwnedByTargets(targets)) return std::nullopt;
        observedCopySeq = afterSeq;
        if (!token.IsCancelled() && GetForegroundWindow() == window && textW && !TrimWide(*textW).empty()) {
            return ToUtf8(*textW);
        }
        return std::nullopt;
    }
    return std::nullopt;
}

} // namespace

struct SelectionReader::UiaWorker {
    std::mutex mtx;
    std::condition_variable reqCv;
    std::condition_variable doneCv;
    bool stop = false;
    bool hasJob = false;
    uint64_t jobSeq = 0;
    uint64_t completedSeq = 0;
    TargetProcesses jobTargets{};
    AutomationResult jobResult{};

    static void Start(const std::shared_ptr<UiaWorker>& st) {
        std::thread([st]() {
            ComInitializer com(COINIT_MULTITHREADED);
            ComPtr<IUIAutomation> uia;
            CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia));

            while (true) {
                TargetProcesses targets{};
                uint64_t seq = 0;
                {
                    std::unique_lock lk(st->mtx);
                    st->reqCv.wait(lk, [&]() { return st->stop || st->hasJob; });
                    if (st->stop) break;
                    st->hasJob = false;
                    seq = st->jobSeq;
                    targets = st->jobTargets;
                }

                if (!uia) {
                    CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia));
                }

                AutomationResult res;
                try {
                    res = QueryUiAutomationWithInstance(uia.Get(), targets);
                } catch (...) {
                    uia.Reset();
                }

                {
                    std::lock_guard lk(st->mtx);
                    st->jobResult = std::move(res);
                    st->completedSeq = seq;
                }
                st->doneCv.notify_all();
            }
        }).detach();
    }
};

SelectionReader::SelectionReader() {
    std::lock_guard lock(mutex_);
    EnsureWorkerLocked();
}

SelectionReader::~SelectionReader() {
    std::lock_guard lock(mutex_);
    if (worker_) {
        {
            std::lock_guard wlk(worker_->mtx);
            worker_->stop = true;
        }
        worker_->reqCv.notify_all();
        worker_.reset();
    }
}

void SelectionReader::EnsureWorkerLocked() {
    if (!worker_) {
        worker_ = std::make_shared<UiaWorker>();
        UiaWorker::Start(worker_);
    }
}

std::optional<std::string> SelectionReader::Read(HWND foregroundWindow,
                                                 const CancellationToken& token,
                                                 std::optional<DWORD> preCopyClipboardSeq) {
    if (!foregroundWindow) return std::nullopt;
    TargetProcesses targets = ResolveTargetProcesses(foregroundWindow);
    if (targets.primaryPid == 0 || targets.primaryPid == GetCurrentProcessId()) return std::nullopt;

    std::lock_guard lock(mutex_);
    token.ThrowIfCancelled();

    EnsureWorkerLocked();
    auto w = worker_;
    AutomationResult uiaResult;

    uint64_t mySeq = 0;
    {
        std::lock_guard wlk(w->mtx);
        mySeq = ++w->jobSeq;
        w->jobTargets = targets;
        w->hasJob = true;
    }
    w->reqCv.notify_one();

    {
        std::unique_lock wlk(w->mtx);
        bool finished = w->doneCv.wait_for(wlk, std::chrono::milliseconds(220), [&]() {
            return w->completedSeq == mySeq;
        });
        if (finished) {
            uiaResult = std::move(w->jobResult);
        } else {
            // Target window hung UIA RPC: retire this stuck worker cleanly so future hotkeys stay instant.
            w->stop = true;
            wlk.unlock();
            worker_.reset();
        }
    }

    token.ThrowIfCancelled();
    if (GetForegroundWindow() != foregroundWindow || uiaResult.isProtected) {
        return std::nullopt;
    }
    if (uiaResult.text) return uiaResult.text;

    if (preCopyClipboardSeq.has_value()) {
        return ReadFromRecentPhysicalCopy(foregroundWindow, targets, *preCopyClipboardSeq, token);
    }

    return ReadViaClipboardCopy(foregroundWindow, targets, token);
}

} // namespace luqri
