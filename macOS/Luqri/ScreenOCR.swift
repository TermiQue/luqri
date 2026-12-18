import Foundation
import os
import Vision

enum OCRProvider: String, CaseIterable, Identifiable, Codable, Sendable {
    case appleVision, volcengine, aliyun

    static let preferenceKey = "ocrProvider"
    var id: Self { self }

    var title: String {
        switch self {
        case .appleVision: "Apple"
        case .volcengine: "火山引擎"
        case .aliyun: "阿里云"
        }
    }

    var meter: CloudMeter? {
        switch self {
        case .appleVision: nil
        case .volcengine: .volcengineOCR
        case .aliyun: .aliyunOCR
        }
    }

    var maximumCaptureDimension: Int? {
        meter == nil ? nil : CloudOCRImage.maximumDimension
    }

    static func selected(in defaults: UserDefaults = .standard) -> Self {
        Self(rawValue: defaults.string(forKey: preferenceKey) ?? "") ?? .appleVision
    }

    func recognize(_ image: consuming CGImage, source: Language? = nil) async throws -> String {
        switch self {
        case .appleVision: try await ScreenOCR.recognize(consume image, source: source)
        case .volcengine: try await VolcengineOCR.recognize(consume image)
        case .aliyun: try await Aliyun.recognize(consume image)
        }
    }

    func recognizeLines(_ image: consuming CGImage, source: Language? = nil) async throws -> [ImageOCRLine] {
        switch self {
        case .appleVision: try await ScreenOCR.recognizeLines(consume image, source: source)
        case .volcengine: try await VolcengineOCR.recognizeLines(consume image)
        case .aliyun: try await Aliyun.recognizeLines(consume image)
        }
    }
}

enum OCRFailure: LocalizedError {
    case noText

    var errorDescription: String? { "选区中没有识别到文字。" }
}

enum ScreenOCR {
    private static let jobs = SerialWorkQueue()
    private static let worker = DispatchQueue(label: "com.termique.luqri.vision", qos: .userInitiated)

    static func recognize(_ image: CGImage, source: Language?) async throws -> String {
        try await jobs.run {
            let recognition = Recognition(source: source)
            return try await withTaskCancellationHandler {
                try Task.checkCancellation()
                let text = try await withCheckedThrowingContinuation { continuation in
                    worker.async {
                        continuation.resume(with: Result { try recognition.perform(on: image) })
                    }
                }
                try Task.checkCancellation()
                return text
            } onCancel: {
                recognition.cancel()
            }
        }
    }

    static func recognizeLines(_ image: CGImage, source: Language?) async throws -> [ImageOCRLine] {
        try await jobs.run {
            let recognition = Recognition(source: source)
            return try await withTaskCancellationHandler {
                try Task.checkCancellation()
                let lines = try await withCheckedThrowingContinuation { continuation in
                    worker.async {
                        continuation.resume(with: Result { try recognition.performLines(on: image) })
                    }
                }
                try Task.checkCancellation()
                return lines
            } onCancel: {
                recognition.cancel()
            }
        }
    }

    // Match the active Vision revision, including region-specific identifiers like pt-BR.
    private static let supportedLanguages: [String] = {
        let request = VNRecognizeTextRequest()
        request.recognitionLevel = .accurate
        return (try? request.supportedRecognitionLanguages()) ?? []
    }()

    static func recognitionLanguages(for source: Language, supported: [String]) -> [String] {
        func match(_ language: Language) -> String? {
            supported.first { $0 == language.rawValue || $0.hasPrefix(language.rawValue + "-") }
        }
        guard let primary = match(source) else { return [] }
        // Screenshots often contain English UI labels alongside the source text.
        if source != .english, let english = match(.english) { return [primary, english] }
        return [primary]
    }

    // Vision permits cancellation from another thread. Requests and results stay scoped inside autoreleasepool
    // so internal neural-engine buffers are released immediately after each recognition finishes.
    private final class Recognition: @unchecked Sendable {
        private let source: Language?
        private let lock = NSLock()
        private var cancelled = false
        private var activeRequest: VNRecognizeTextRequest?

        init(source: Language?) {
            self.source = source
        }

        func cancel() {
            let request: VNRecognizeTextRequest? = lock.withLock {
                cancelled = true
                return activeRequest
            }
            request?.cancel()
        }

        private func makeRequest() throws -> VNRecognizeTextRequest {
            let request = VNRecognizeTextRequest()
            request.recognitionLevel = .accurate
            request.usesLanguageCorrection = true
            let languages = source.map {
                ScreenOCR.recognitionLanguages(for: $0, supported: ScreenOCR.supportedLanguages)
            } ?? []
            request.automaticallyDetectsLanguage = languages.isEmpty
            if !languages.isEmpty { request.recognitionLanguages = languages }

            let shouldCancel = lock.withLock { () -> Bool in
                if cancelled { return true }
                activeRequest = request
                return false
            }
            if shouldCancel { throw CancellationError() }
            return request
        }

        private func clearActiveRequest() {
            lock.withLock { activeRequest = nil }
        }

        private var isCancelled: Bool {
            lock.withLock { cancelled }
        }

        func perform(on image: CGImage) throws -> String {
            try autoreleasepool {
                defer { clearActiveRequest() }
                let request = try makeRequest()
                let (prepared, _) = Self.prepareForVision(image)
                do {
                    try checkCancellation()
                    try VNImageRequestHandler(cgImage: prepared).perform([request])
                } catch {
                    try checkCancellation()
                    throw error
                }
                try checkCancellation()
                let width = prepared.width, height = prepared.height
                let observations = (request.results ?? []).lazy.prefix { _ in
                    !self.isCancelled
                }
                let lines = observations.compactMap { observation -> OCRLine? in
                    guard let text = observation.topCandidates(1).first?.string.trimmingCharacters(in: .whitespacesAndNewlines),
                          !text.isEmpty else { return nil }
                    return OCRLine(text: text, bounds: VNImageRectForNormalizedRect(observation.boundingBox, width, height))
                }
                let text = OCRLine.paragraphs(from: lines)
                try checkCancellation()
                guard !text.isEmpty else { throw OCRFailure.noText }
                return text
            }
        }

        func performLines(on image: CGImage) throws -> [ImageOCRLine] {
            try autoreleasepool {
                defer { clearActiveRequest() }
                let request = try makeRequest()
                let (prepared, transform) = Self.prepareForVision(image)
                do {
                    try checkCancellation()
                    try VNImageRequestHandler(cgImage: prepared).perform([request])
                } catch {
                    try checkCancellation()
                    throw error
                }
                try checkCancellation()
                let width = prepared.width, height = prepared.height
                let observations = (request.results ?? []).lazy.prefix { _ in
                    !self.isCancelled
                }
                let lines: [ImageOCRLine] = Array(observations.compactMap { observation -> ImageOCRLine? in
                    guard let text = observation.topCandidates(1).first?.string.trimmingCharacters(in: .whitespacesAndNewlines),
                          !text.isEmpty else { return nil }
                    let bottomUp = VNImageRectForNormalizedRect(observation.boundingBox, width, height)
                    let topDown = CGRect(
                        x: bottomUp.minX,
                        y: CGFloat(height) - bottomUp.maxY,
                        width: bottomUp.width,
                        height: bottomUp.height
                    )
                    let mapped = transform.mapBackTopDown(topDown)
                    guard !mapped.isEmpty else { return nil }
                    return ImageOCRLine(text: text, bounds: mapped)
                })
                try checkCancellation()
                guard !lines.isEmpty else { throw OCRFailure.noText }
                return lines
            }
        }

        private static func prepareForVision(_ image: CGImage) -> (CGImage, CloudOCRImage.CanvasTransform) {
            let origW = image.width
            let origH = image.height
            let identity = CloudOCRImage.CanvasTransform(
                scaleX: 1, scaleY: 1, padLeft: 0, padTop: 0, origWidth: origW, origHeight: origH
            )
            // Upscale tiny UI crops 2x with slight padding so small glyphs are recognized accurately.
            guard (origH < 64 || (origW <= 320 && origH <= 160)),
                  origW * 2 + 24 <= 2048, origH * 2 + 24 <= 2048 else {
                return (image, identity)
            }
            let scaledW = origW * 2
            let scaledH = origH * 2
            let pad = 12
            let canvasW = scaledW + pad * 2
            let canvasH = scaledH + pad * 2
            guard let ctx = CGContext(
                data: nil, width: canvasW, height: canvasH, bitsPerComponent: 8,
                bytesPerRow: 0, space: CloudOCRImage.sRGBColorSpace,
                bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue
            ) else {
                return (image, identity)
            }
            // Fill padding with the image's dominant border color so both light and dark UI crops stay clean.
            ctx.interpolationQuality = .low
            ctx.draw(image, in: CGRect(x: 0, y: 0, width: canvasW, height: canvasH))
            ctx.interpolationQuality = .high
            ctx.draw(image, in: CGRect(x: pad, y: pad, width: scaledW, height: scaledH))
            guard let prepared = ctx.makeImage() else { return (image, identity) }
            let transform = CloudOCRImage.CanvasTransform(
                scaleX: 2.0, scaleY: 2.0, padLeft: Double(pad), padTop: Double(pad),
                origWidth: origW, origHeight: origH
            )
            return (prepared, transform)
        }

        private func checkCancellation() throws {
            if isCancelled { throw CancellationError() }
        }
    }
}

/// Top-down pixel-coordinate OCR line used for image translation layout & redrawing.
struct ImageOCRLine: Codable, Equatable, Sendable {
    let text: String
    let bounds: CGRect
}

struct OCRLine {
    let text: String
    let bounds: CGRect

    static func paragraphs(from lines: some Sequence<Self>) -> String {
        var iterator = lines.makeIterator()
        guard var previous = iterator.next() else { return "" }
        var text = previous.text
        while let next = iterator.next() {
            text += separator(between: previous, and: next)
            text += next.text
            previous = next
        }
        return text
    }

    private static func separator(between previous: Self, and next: Self) -> String {
        // The Vision bounding boxes have their vertical origin at the bottom.
        let height = max(previous.bounds.height, next.bounds.height)
        guard height > 0 else { return "\n" }
        let advance = previous.bounds.midY - next.bounds.midY
        let leading = next.bounds.minX - previous.bounds.minX
        let gap = previous.bounds.minY - next.bounds.maxY
        if advance < -height * 0.5 || gap > height * 0.9 { return "\n\n" }

        let aligned = abs(leading) < height * 0.45
        let continuesLine = advance > height * 0.55 && advance < height * 1.85
            && previous.bounds.width >= height * 5
            && previous.bounds.maxX >= next.bounds.maxX - height * 0.6
            && min(previous.bounds.height, next.bounds.height) >= height * 0.75
        guard aligned, continuesLine, !isListItem(previous.text), !isListItem(next.text),
              let last = previous.text.last, let first = next.text.first else { return "\n" }
        if ":：".contains(last) { return "\n" }
        if isEastAsian(last) && isEastAsian(first) || "，。！？、；：）】》」』".contains(first) { return "" }
        return " "
    }

    private static func isListItem(_ text: String) -> Bool {
        text.hasPrefix("•") || text.hasPrefix("・") || text.hasPrefix("- ") ||
            (text.first?.isNumber == true && text.prefix(5).contains { ".、)）".contains($0) })
    }

    private static func isEastAsian(_ character: Character) -> Bool {
        guard let value = character.unicodeScalars.first?.value else { return false }
        switch value {
        case 0x3000...0x30FF, 0x3400...0x9FFF, 0xF900...0xFAFF, 0x20000...0x323AF: return true
        default: return false
        }
    }
}
