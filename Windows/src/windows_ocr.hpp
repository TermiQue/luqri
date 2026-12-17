#pragma once

#include "ocr_image.hpp"

namespace luqri::WindowsOcr {

inline constexpr int kMaximumDimension = 4096;

// Performs 100% local on-device OCR via Windows.Media.Ocr (OcrEngine + SoftwareBitmap),
// eliminating spurious CJK inter-word spaces and reconstructing multi-line paragraphs.
std::string Recognize(const RawBitmap& bitmap,
                      std::string_view preferredLanguageCode = {},
                      const CancellationToken& token = {});

std::vector<luqri::OcrLine> RecognizeLines(const RawBitmap& bitmap,
                                           std::string_view preferredLanguageCode = {},
                                           const CancellationToken& token = {});

std::string RecognizeEncoded(std::span<const uint8_t> imageBytes,
                             std::string_view preferredLanguageCode = {},
                             const CancellationToken& token = {});

} // namespace luqri::WindowsOcr
