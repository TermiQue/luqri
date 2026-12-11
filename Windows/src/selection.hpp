#pragma once

#include "common.hpp"

namespace luqri {

class SelectionReader {
public:
    SelectionReader() = default;

    // Reads selected text from foreground window (UI Automation with OLE Clipboard Ctrl+C fallback).
    std::optional<std::string> Read(HWND foregroundWindow, const CancellationToken& token = {});

private:
    std::mutex mutex_;
    std::shared_ptr<std::atomic<bool>> uiaRunning_{std::make_shared<std::atomic<bool>>(false)};
};

} // namespace luqri
