#pragma once

#include "common.hpp"

namespace luqri {

class SelectionReader {
public:
    SelectionReader();
    ~SelectionReader();

    SelectionReader(const SelectionReader&) = delete;
    SelectionReader& operator=(const SelectionReader&) = delete;

    // Reads selected text from foreground window (persistent pre-warmed UIA worker + fast Ctrl+C fallback).
    std::optional<std::string> Read(HWND foregroundWindow,
                                    const CancellationToken& token = {},
                                    std::optional<DWORD> preCopyClipboardSeq = std::nullopt);

private:
    struct UiaWorker;

    void EnsureWorkerLocked();

    std::mutex mutex_;
    std::shared_ptr<UiaWorker> worker_;
};

} // namespace luqri
