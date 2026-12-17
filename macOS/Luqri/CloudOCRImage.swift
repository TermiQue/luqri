import CoreFoundation
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

enum CloudOCRImage {
    static let maximumDimension = 2048
    static let jpegQualities = [0.9, 0.72, 0.55]
    static let imageTranslateJpegQualities = [0.92, 0.78, 0.62, 0.45]

    struct CanvasTransform: Equatable, Sendable {
        let scaleX: Double
        let scaleY: Double
        let padLeft: Double
        let padTop: Double
        let origWidth: Int
        let origHeight: Int

        /// Maps a top-down pixel rect in the prepared canvas back to top-down pixel coordinates in the original image.
        func mapBackTopDown(_ rect: CGRect) -> CGRect {
            guard !rect.isEmpty, scaleX > 0, scaleY > 0, origWidth > 0, origHeight > 0 else { return .zero }
            let maxW = Double(origWidth)
            let maxH = Double(origHeight)
            let left = min(max((Double(rect.minX) - padLeft) / scaleX, 0), maxW)
            let top = min(max((Double(rect.minY) - padTop) / scaleY, 0), maxH)
            let right = min(max((Double(rect.maxX) - padLeft) / scaleX, 0), maxW)
            let bottom = min(max((Double(rect.maxY) - padTop) / scaleY, 0), maxH)
            guard right > left, bottom > top else { return .zero }
            return CGRect(x: left, y: top, width: right - left, height: bottom - top)
        }
    }

    static func prepare(_ image: CGImage) throws -> CGImage {
        try prepareWithTransform(image).image
    }

    static func prepareWithTransform(_ image: CGImage) throws -> (image: CGImage, transform: CanvasTransform) {
        let scale = min(1, CGFloat(maximumDimension) / CGFloat(max(1, max(image.width, image.height))))
        let scaledWidth = max(1, Int((CGFloat(image.width) * scale).rounded()))
        let scaledHeight = max(1, Int((CGFloat(image.height) * scale).rounded()))
        let width = max(256, scaledWidth)
        let height = max(256, scaledHeight)
        let padLeft = (width - scaledWidth) / 2
        let padBottom = (height - scaledHeight) / 2
        let padTop = height - scaledHeight - padBottom

        let transform = CanvasTransform(
            scaleX: Double(scaledWidth) / Double(max(1, image.width)),
            scaleY: Double(scaledHeight) / Double(max(1, image.height)),
            padLeft: Double(padLeft),
            padTop: Double(padTop),
            origWidth: image.width,
            origHeight: image.height
        )

        guard let colorSpace = CGColorSpace(name: CGColorSpace.sRGB) else { throw CloudFailure("无法编码截图，请重新框选。") }
        let opaque = image.alphaInfo == .none || image.alphaInfo == .noneSkipFirst || image.alphaInfo == .noneSkipLast
        if opaque, width == image.width, height == image.height, image.bitsPerComponent == 8,
           let sourceSpace = image.colorSpace, CFEqual(sourceSpace, colorSpace) {
            return (image, transform)
        }
        guard let canvas = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8,
                                     bytesPerRow: 0, space: colorSpace,
                                     bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else {
            throw CloudFailure("无法编码截图，请重新框选。")
        }
        canvas.setFillColor(gray: 1, alpha: 1)
        canvas.fill(CGRect(x: 0, y: 0, width: width, height: height))
        canvas.interpolationQuality = .high
        canvas.draw(image, in: CGRect(
            x: padLeft, y: padBottom,
            width: scaledWidth, height: scaledHeight
        ))
        guard let prepared = canvas.makeImage() else { throw CloudFailure("无法编码截图，请重新框选。") }
        return (prepared, transform)
    }

    static func encodeJpegNoPad(
        _ image: CGImage,
        maximum: Int = maximumDimension,
        maxBytes: Int = 8_000_000
    ) throws -> Data {
        try Task.checkCancellation()
        return try autoreleasepool {
            let maxDim = max(1, max(image.width, image.height))
            let scale = min(1, CGFloat(maximum) / CGFloat(maxDim))
            let targetWidth = max(1, Int((CGFloat(image.width) * scale).rounded()))
            let targetHeight = max(1, Int((CGFloat(image.height) * scale).rounded()))

            guard let colorSpace = CGColorSpace(name: CGColorSpace.sRGB) else {
                throw CloudFailure("无法编码截图，请重新框选。")
            }
            let opaque = image.alphaInfo == .none || image.alphaInfo == .noneSkipFirst || image.alphaInfo == .noneSkipLast
            let prepared: CGImage
            if opaque, targetWidth == image.width, targetHeight == image.height, image.bitsPerComponent == 8,
               let sourceSpace = image.colorSpace, CFEqual(sourceSpace, colorSpace) {
                prepared = image
            } else {
                guard let canvas = CGContext(
                    data: nil, width: targetWidth, height: targetHeight,
                    bitsPerComponent: 8, bytesPerRow: 0, space: colorSpace,
                    bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue
                ) else {
                    throw CloudFailure("无法编码截图，请重新框选。")
                }
                canvas.setFillColor(gray: 1, alpha: 1)
                canvas.fill(CGRect(x: 0, y: 0, width: targetWidth, height: targetHeight))
                canvas.interpolationQuality = .high
                canvas.draw(image, in: CGRect(x: 0, y: 0, width: targetWidth, height: targetHeight))
                guard let rendered = canvas.makeImage() else {
                    throw CloudFailure("无法编码截图，请重新框选。")
                }
                prepared = rendered
            }

            for quality in imageTranslateJpegQualities {
                let jpegData = try jpeg(prepared, quality: quality)
                if jpegData.count <= maxBytes { return jpegData }
            }
            throw CloudFailure("截图超过图片翻译的大小限制，请缩小选区。")
        }
    }

    static func jpeg(_ image: CGImage, quality: Double) throws -> Data {
        try Task.checkCancellation()
        let buffer = NSMutableData()
        guard let destination = CGImageDestinationCreateWithData(buffer, UTType.jpeg.identifier as CFString, 1, nil) else {
            throw CloudFailure("无法编码截图，请重新框选。")
        }
        CGImageDestinationAddImage(destination, image, [kCGImageDestinationLossyCompressionQuality: quality] as CFDictionary)
        guard CGImageDestinationFinalize(destination) else { throw CloudFailure("无法编码截图，请重新框选。") }
        return buffer as Data
    }

    static func encodePNG(_ image: CGImage) throws -> Data {
        try Task.checkCancellation()
        let buffer = NSMutableData()
        guard let destination = CGImageDestinationCreateWithData(buffer, UTType.png.identifier as CFString, 1, nil) else {
            throw CloudFailure("无法编码图片。")
        }
        CGImageDestinationAddImage(destination, image, nil)
        guard CGImageDestinationFinalize(destination) else { throw CloudFailure("无法编码图片。") }
        return buffer as Data
    }

    static func decodeCGImage(from data: Data) throws -> CGImage {
        guard !data.isEmpty,
              let source = CGImageSourceCreateWithData(data as CFData, nil),
              let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
              image.width > 0, image.height > 0 else {
            throw CloudFailure("无法解码返回的图片。")
        }
        return image
    }
}
