#pragma once

#include "ocr_image.hpp"

namespace luqri {

struct ImageTextBlock {
    OcrRect bounds;
    std::string sourceText;
    std::string translatedText;
    double avgLineHeight = 16.0;
    int lineCount = 1;
};

namespace ImageTranslator {

// Merges closely aligned adjacent OCR lines into coherent paragraph blocks for natural translation.
std::vector<ImageTextBlock> GroupOcrLines(const std::vector<OcrLine>& lines);

// Joins block source texts with '\n' (flattening internal newlines) for single-request batch translation.
std::string JoinForBatch(const std::vector<ImageTextBlock>& blocks);

// Splits a batch translation response back into per-block strings if line count matches expectedCount.
std::optional<std::vector<std::string>> SplitBatchResult(std::string_view translated, size_t expectedCount);

// Erases original text regions using sampled background color and renders translated text via Direct2D/DirectWrite.
RawBitmap RenderTranslatedImage(const RawBitmap& source,
                                const std::vector<ImageTextBlock>& blocks,
                                const CancellationToken& token = {});

} // namespace ImageTranslator

} // namespace luqri
