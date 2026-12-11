#include "selection.hpp"
#include "shortcuts.hpp"

#include <ole2.h>
#include <uiautomation.h>

#include <future>

namespace luqri {

namespace {

struct AutomationResult {
    std::optional<std::string> text;
    bool isProtected = false;
};

AutomationResult ReadViaUiAutomation(DWORD targetPid) {
    ComInitializer com(COINIT_MULTITHREADED);
    AutomationResult result;

    ComPtr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))) || !uia) {
        return result;
    }

    ComPtr<IUIAutomationElement> element;
    if (FAILED(uia->GetFocusedElement(&element)) || !element) {
        return result;
    }

    int elemPid = 0;
    if (FAILED(element->get_CurrentProcessId(&elemPid)) || static_cast<DWORD>(elemPid) != targetPid) {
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
        if (FAILED(parent->get_CurrentProcessId(&parentPid)) || static_cast<DWORD>(parentPid) != targetPid) break;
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

bool ClipboardOwnedByProcess(DWORD targetPid) noexcept {
    HWND owner = GetClipboardOwner();
    if (!owner) return false;
    DWORD ownerPid = 0;
    GetWindowThreadProcessId(owner, &ownerPid);
    return ownerPid == targetPid;
}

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

std::optional<std::string> ReadViaClipboardCopy(HWND window, DWORD processId, const CancellationToken& token) {
    uint64_t until = TickMs() + 600;
    while (QueryAsyncModifiers() != 0 && TickMs() < until) {
        token.ThrowIfCancelled();
        Sleep(20);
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
    ComPtr<IDataObject> snapshot;
    if (FAILED(OleGetClipboard(&snapshot)) || GetClipboardSequenceNumber() != origSeq) {
        return std::nullopt;
    }

    std::optional<DWORD> copySeq;
    struct RestoreGuard {
        std::optional<DWORD>& seq;
        DWORD targetPid;
        ComPtr<IDataObject>& snap;
        ~RestoreGuard() {
            if (seq && *seq == GetClipboardSequenceNumber() && ClipboardOwnedByProcess(targetPid)) {
                if (SUCCEEDED(OleSetClipboard(snap.Get())) && snap) {
                    OleFlushClipboard();
                }
            }
        }
    } restore{copySeq, processId, snapshot};

    token.ThrowIfCancelled();
    if (!SendCtrlCKeystroke()) return std::nullopt;

    std::optional<DWORD> changed;
    int stableChecks = 0;
    for (int retry = 0; retry < 24; ++retry) {
        Sleep(25);
        token.ThrowIfCancelled();
        DWORD seq = GetClipboardSequenceNumber();
        if (GetForegroundWindow() != window) return std::nullopt;
        if (seq == origSeq) continue;
        if (!ClipboardOwnedByProcess(processId)) return std::nullopt;
        if (!changed || seq != *changed) {
            changed = seq;
            stableChecks = 0;
            continue;
        }
        if (++stableChecks < 2) continue;

        auto textW = ReadClipboardUnicodeText();
        DWORD afterSeq = GetClipboardSequenceNumber();
        if (!ClipboardOwnedByProcess(processId)) return std::nullopt;
        copySeq = afterSeq;
        if (GetForegroundWindow() == window && textW && !TrimWide(*textW).empty()) {
            return ToUtf8(*textW);
        }
        return std::nullopt;
    }
    copySeq = changed;
    return std::nullopt;
}

} // namespace

std::optional<std::string> SelectionReader::Read(HWND foregroundWindow, const CancellationToken& token) {
    if (!foregroundWindow) return std::nullopt;
    DWORD pid = 0;
    GetWindowThreadProcessId(foregroundWindow, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) return std::nullopt;

    std::lock_guard lock(mutex_);
    token.ThrowIfCancelled();

    // Run UI Automation with a 350ms timeout so unresponsive apps cannot stall hotkey reaction.
    auto promise = std::make_shared<std::promise<AutomationResult>>();
    std::future<AutomationResult> fut = promise->get_future();
    std::thread([promise, pid]() {
        try {
            promise->set_value(ReadViaUiAutomation(pid));
        } catch (...) {
            promise->set_value(AutomationResult{});
        }
    }).detach();

    AutomationResult uiaResult;
    if (fut.wait_for(std::chrono::milliseconds(350)) == std::future_status::ready) {
        uiaResult = fut.get();
    }

    token.ThrowIfCancelled();
    if (GetForegroundWindow() != foregroundWindow || uiaResult.isProtected) {
        return std::nullopt;
    }
    if (uiaResult.text) return uiaResult.text;

    return ReadViaClipboardCopy(foregroundWindow, pid, token);
}

} // namespace luqri
