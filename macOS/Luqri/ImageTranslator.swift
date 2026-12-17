import AppKit
import CoreGraphics
import Foundation

struct ImageTextBlock: Equatable, Sendable {
    var bounds: CGRect
    var sourceText: String
    var translatedText: String = ""
    var avgLineHeight: Double = 16.0
    var lineCount: Int = 1
    var centered: Bool = false
}

/// Top-down 32-bpp opaque sRGB RGBA bitmap used for fast pixel analysis and Coons-patch inpainting.
struct RawRGBAImage: Sendable {
    let width: Int
    let height: Int
    var rgba: [UInt8]

    var isEmpty: Bool {
        width <= 0 || height <= 0 || rgba.count < width * height * 4
    }

    init(cgImage: CGImage) throws {
        let w = cgImage.width
        let h = cgImage.height
        guard w > 0, h > 0, let colorSpace = CGColorSpace(name: CGColorSpace.sRGB) else {
            throw CloudFailure("无效的原始图像。")
        }
        var buffer = [UInt8](repeating: 0xFF, count: w * h * 4)
        let ok: Bool = buffer.withUnsafeMutableBytes { rawPtr in
            guard let base = rawPtr.baseAddress,
                  let ctx = CGContext(
                      data: base,
                      width: w,
                      height: h,
                      bitsPerComponent: 8,
                      bytesPerRow: w * 4,
                      space: colorSpace,
                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue | CGBitmapInfo.byteOrder32Big.rawValue
                  ) else { return false }
            // Flatten any transparency onto white for consistent luminance & contrast sampling.
            ctx.setFillColor(red: 1, green: 1, blue: 1, alpha: 1)
            ctx.fill(CGRect(x: 0, y: 0, width: w, height: h))
            ctx.draw(cgImage, in: CGRect(x: 0, y: 0, width: w, height: h))
            return true
        }
        guard ok else { throw CloudFailure("无法读取图像像素数据。") }
        // Force opaque alpha channel.
        for idx in stride(from: 3, to: buffer.count, by: 4) {
            buffer[idx] = 0xFF
        }
        self.width = w
        self.height = h
        self.rgba = buffer
    }

    init(width: Int, height: Int, rgba: [UInt8]) {
        self.width = width
        self.height = height
        self.rgba = rgba
    }

    @inline(__always)
    func readPixel(x: Int, y: Int) -> ImageTranslator.RGB {
        let cx = min(max(x, 0), width - 1)
        let cy = min(max(y, 0), height - 1)
        let idx = (cy * width + cx) * 4
        return ImageTranslator.RGB(r: rgba[idx], g: rgba[idx + 1], b: rgba[idx + 2])
    }
}

enum ImageTranslator {
    struct RGB: Equatable, Sendable {
        var r: UInt8 = 255
        var g: UInt8 = 255
        var b: UInt8 = 255
    }

    private struct RGBF {
        var r: Float = 255
        var g: Float = 255
        var b: Float = 255
    }

    private struct InpaintResult {
        var medianBg: RGB
        var isBusy: Bool
    }

    private struct ForegroundStyle {
        var color: RGB
        var isBold: Bool
    }

    private struct PreparedBlock {
        let index: Int
        let text: String
        let isBold: Bool
        let alignment: NSTextAlignment
        let useCharWrap: Bool
        let bx0: CGFloat
        let by0: CGFloat
        let bx1: CGFloat
        let by1: CGFloat
        let fontSize: CGFloat
        let padX: CGFloat
        let padY: CGFloat
        var bg: RGB
        var fg: RGB
        var isBusy: Bool
    }

    // MARK: - Color & Contrast Helpers

    @inline(__always)
    private static func clampU8(_ v: Float) -> UInt8 {
        let rounded = Int(v.rounded())
        return UInt8(min(255, max(0, rounded)))
    }

    @inline(__always)
    static func colorDistSq(_ a: RGB, _ b: RGB) -> Int {
        let dr = Int(a.r) - Int(b.r)
        let dg = Int(a.g) - Int(b.g)
        let db = Int(a.b) - Int(b.b)
        return dr * dr + dg * dg + db * db
    }

    @inline(__always)
    private static func srgbToLinear(_ c: UInt8) -> Float {
        let s = Float(c) / 255.0
        return s <= 0.04045 ? (s / 12.92) : powf((s + 0.055) / 1.055, 2.4)
    }

    /// WCAG 2.1 relative luminance using linearized sRGB.
    @inline(__always)
    static func wcagLuminance(_ c: RGB) -> Float {
        0.2126 * srgbToLinear(c.r) + 0.7152 * srgbToLinear(c.g) + 0.0722 * srgbToLinear(c.b)
    }

    @inline(__always)
    static func wcagContrastRatio(_ a: RGB, _ b: RGB) -> Float {
        let la = wcagLuminance(a)
        let lb = wcagLuminance(b)
        let hi = max(la, lb)
        let lo = min(la, lb)
        return (hi + 0.05) / (lo + 0.05)
    }

    private static func medianChannel(_ vals: inout [UInt8]) -> UInt8 {
        guard !vals.isEmpty else { return 255 }
        vals.sort()
        return vals[vals.count / 2]
    }

    private static func medianRGB(_ pts: [RGB]) -> RGB {
        guard !pts.isEmpty else { return RGB(r: 255, g: 255, b: 255) }
        var rs: [UInt8] = []
        var gs: [UInt8] = []
        var bs: [UInt8] = []
        rs.reserveCapacity(pts.count)
        gs.reserveCapacity(pts.count)
        bs.reserveCapacity(pts.count)
        for p in pts {
            rs.append(p.r)
            gs.append(p.g)
            bs.append(p.b)
        }
        return RGB(r: medianChannel(&rs), g: medianChannel(&gs), b: medianChannel(&bs))
    }

    private static func medianFilter1D(_ input: [RGB], radius: Int) -> [RGBF] {
        let n = input.count
        guard n > 0 else { return [] }
        let r = min(max(radius, 0), max(0, n / 2))
        var out: [RGBF] = []
        out.reserveCapacity(n)
        var rs: [UInt8] = []
        var gs: [UInt8] = []
        var bs: [UInt8] = []
        rs.reserveCapacity(r * 2 + 1)
        gs.reserveCapacity(r * 2 + 1)
        bs.reserveCapacity(r * 2 + 1)
        for i in 0..<n {
            rs.removeAll(keepingCapacity: true)
            gs.removeAll(keepingCapacity: true)
            bs.removeAll(keepingCapacity: true)
            let lo = max(0, i - r)
            let hi = min(n - 1, i + r)
            for j in lo...hi {
                rs.append(input[j].r)
                gs.append(input[j].g)
                bs.append(input[j].b)
            }
            out.append(RGBF(
                r: Float(medianChannel(&rs)),
                g: Float(medianChannel(&gs)),
                b: Float(medianChannel(&bs))
            ))
        }
        return out
    }

    private static func quickPerimeterBg(_ img: RawRGBAImage, box: CGRect) -> RGB {
        let x0 = min(max(Int(floor(box.minX)) - 3, 0), img.width - 1)
        let y0 = min(max(Int(floor(box.minY)) - 3, 0), img.height - 1)
        let x1 = min(max(Int(ceil(box.maxX)) + 3, 0), img.width - 1)
        let y1 = min(max(Int(ceil(box.maxY)) + 3, 0), img.height - 1)
        var pts: [RGB] = []
        let stepX = max(1, (x1 - x0) / 24)
        let stepY = max(1, (y1 - y0) / 12)
        var x = x0
        while x <= x1 {
            pts.append(img.readPixel(x: x, y: y0))
            pts.append(img.readPixel(x: x, y: y1))
            x += stepX
        }
        var y = y0
        while y <= y1 {
            pts.append(img.readPixel(x: x0, y: y))
            pts.append(img.readPixel(x: x1, y: y))
            y += stepY
        }
        return medianRGB(pts)
    }

    private static func pointInsideOtherBlock(x: Int, y: Int, selfIdx: Int, blocks: [ImageTextBlock]) -> Bool {
        let fx = CGFloat(x)
        let fy = CGFloat(y)
        for (i, blk) in blocks.enumerated() where i != selfIdx && !blk.bounds.isEmpty {
            let b = blk.bounds
            if fx >= b.minX - 1 && fx <= b.maxX + 1 && fy >= b.minY - 1 && fy <= b.maxY + 1 {
                return true
            }
        }
        return false
    }

    // MARK: - Coons Patch Inpainting

    /// Erases a rectangular region via Transfinite Interpolation (Coons Patch) driven by
    /// 1D median-filtered 4px-deep outward border strips, blended with a cosine-feathered edge.
    private static func inpaintCoonsPatch(
        source: RawRGBAImage,
        canvas: inout [UInt8],
        x0 inX0: Int, y0 inY0: Int, x1 inX1: Int, y1 inY1: Int,
        selfIdx: Int,
        allBlocks: [ImageTextBlock]
    ) -> InpaintResult {
        let imgW = source.width
        let imgH = source.height
        let x0 = min(max(inX0, 0), imgW - 1)
        let y0 = min(max(inY0, 0), imgH - 1)
        let x1 = min(max(inX1, x0 + 1), imgW)
        let y1 = min(max(inY1, y0 + 1), imgH)
        let bw = x1 - x0
        let bh = y1 - y0

        func sampleOutward(px: Int, py: Int, dx: Int, dy: Int) -> RGB {
            var ring: [RGB] = []
            ring.reserveCapacity(4)
            for d in 1...4 {
                let sx = px + dx * d
                let sy = py + dy * d
                if sx < 0 || sx >= imgW || sy < 0 || sy >= imgH { continue }
                if pointInsideOtherBlock(x: sx, y: sy, selfIdx: selfIdx, blocks: allBlocks) { continue }
                ring.append(source.readPixel(x: sx, y: sy))
            }
            if !ring.isEmpty { return medianRGB(ring) }
            return source.readPixel(x: min(max(px + dx * 2, 0), imgW - 1),
                                    y: min(max(py + dy * 2, 0), imgH - 1))
        }

        var rawTop = [RGB](repeating: RGB(), count: bw)
        var rawBot = [RGB](repeating: RGB(), count: bw)
        var rawLeft = [RGB](repeating: RGB(), count: bh)
        var rawRight = [RGB](repeating: RGB(), count: bh)

        var tbBorder: [RGB] = []
        tbBorder.reserveCapacity(bw * 2)
        var allBorder: [RGB] = []
        allBorder.reserveCapacity((bw + bh) * 2)

        for i in 0..<bw {
            let t = sampleOutward(px: x0 + i, py: y0, dx: 0, dy: -1)
            let b = sampleOutward(px: x0 + i, py: y1 - 1, dx: 0, dy: 1)
            rawTop[i] = t
            rawBot[i] = b
            tbBorder.append(t)
            tbBorder.append(b)
            allBorder.append(t)
            allBorder.append(b)
        }
        let medTB = medianRGB(tbBorder)
        for j in 0..<bh {
            var lc = sampleOutward(px: x0, py: y0 + j, dx: -1, dy: 0)
            var rc = sampleOutward(px: x1 - 1, py: y0 + j, dx: 1, dy: 0)
            // For horizontal text blocks, reject left/right border outliers relative to top/bottom median.
            if bw > bh {
                if colorDistSq(lc, medTB) > 65 * 65 * 3 { lc = rawTop.first ?? medTB }
                if colorDistSq(rc, medTB) > 65 * 65 * 3 { rc = rawTop.last ?? medTB }
            }
            rawLeft[j] = lc
            rawRight[j] = rc
            allBorder.append(lc)
            allBorder.append(rc)
        }

        // Measure high-frequency local roughness along borders.
        var roughSum = 0.0
        var roughCnt = 0
        func accumRough(_ v: [RGB]) {
            guard v.count > 1 else { return }
            for i in 1..<v.count {
                roughSum += sqrt(Double(colorDistSq(v[i], v[i - 1])) / 3.0)
                roughCnt += 1
            }
        }
        accumRough(rawTop)
        accumRough(rawBot)
        accumRough(rawLeft)
        accumRough(rawRight)
        let localRoughness: Float = roughCnt > 0 ? Float(roughSum / Double(roughCnt)) : 0.0

        // Check if top and bottom borders are tightly correlated (vertical stripes / vertical patterns).
        var tbDiffSum = 0.0
        for i in 0..<bw {
            tbDiffSum += sqrt(Double(colorDistSq(rawTop[i], rawBot[i])) / 3.0)
        }
        let verticalStripePattern = localRoughness > 12.0 && bw > 0 && (tbDiffSum / Double(bw)) < Double(localRoughness) * 0.45

        let medBg = (bw > bh) ? medTB : medianRGB(allBorder)
        var radX = verticalStripePattern ? 0 : min(max(bw / 24, 1), 6)
        var radY = min(max(bh / 14, 1), 5)
        if localRoughness > 12.0 && !verticalStripePattern {
            radX = min(bw / 2, radX * 2)
            radY = min(bh / 2, radY * 2)
        }

        let top = medianFilter1D(rawTop, radius: radX)
        let bot = medianFilter1D(rawBot, radius: radX)
        let left = medianFilter1D(rawLeft, radius: radY)
        let right = medianFilter1D(rawRight, radius: radY)

        @inline(__always)
        func avgF(_ a: RGBF, _ b: RGBF) -> RGBF {
            RGBF(r: (a.r + b.r) * 0.5, g: (a.g + b.g) * 0.5, b: (a.b + b.b) * 0.5)
        }
        let c00 = avgF(top.first!, left.first!)
        let c10 = avgF(top.last!, right.first!)
        let c01 = avgF(bot.first!, left.last!)
        let c11 = avgF(bot.last!, right.last!)

        let isBusy = localRoughness > 14.0
        // For vertical stripes, preserve stripe geometry (no flat scrim) and rely on halo for readability.
        let scrimMix: Float = (isBusy && !verticalStripePattern) ? 0.48 : 0.0
        let featherPx: Float = (bw >= 12 && bh >= 12) ? 2.5 : 1.0
        let pi: Float = .pi

        for j in 0..<bh {
            let v: Float = bh > 1 ? Float(j) / Float(bh - 1) : 0.5
            let distY = Float(min(j, bh - 1 - j))
            let lv = left[j]
            let rv = right[j]
            let rowBase = (y0 + j) * imgW

            for i in 0..<bw {
                let u: Float = bw > 1 ? Float(i) / Float(bw - 1) : 0.5
                let tu = top[i]
                let bu = bot[i]

                var pr: Float
                var pg: Float
                var pb: Float
                if verticalStripePattern {
                    pr = (1.0 - v) * tu.r + v * bu.r
                    pg = (1.0 - v) * tu.g + v * bu.g
                    pb = (1.0 - v) * tu.b + v * bu.b
                } else {
                    let w00 = (1.0 - u) * (1.0 - v)
                    let w10 = u * (1.0 - v)
                    let w01 = (1.0 - u) * v
                    let w11 = u * v
                    pr = (1.0 - v) * tu.r + v * bu.r + (1.0 - u) * lv.r + u * rv.r - (w00 * c00.r + w10 * c10.r + w01 * c01.r + w11 * c11.r)
                    pg = (1.0 - v) * tu.g + v * bu.g + (1.0 - u) * lv.g + u * rv.g - (w00 * c00.g + w10 * c10.g + w01 * c01.g + w11 * c11.g)
                    pb = (1.0 - v) * tu.b + v * bu.b + (1.0 - u) * lv.b + u * rv.b - (w00 * c00.b + w10 * c10.b + w01 * c01.b + w11 * c11.b)
                }

                if scrimMix > 0 {
                    pr = pr * (1.0 - scrimMix) + Float(medBg.r) * scrimMix
                    pg = pg * (1.0 - scrimMix) + Float(medBg.g) * scrimMix
                    pb = pb * (1.0 - scrimMix) + Float(medBg.b) * scrimMix
                }

                let distX = Float(min(i, bw - 1 - i))
                let edgeDist = min(distX, distY)
                var alpha: Float = 1.0
                if edgeDist < featherPx {
                    let t = edgeDist / featherPx
                    alpha = 0.5 - 0.5 * cosf(t * pi)
                }

                let idx = (rowBase + x0 + i) * 4
                let or_ = Float(canvas[idx])
                let og = Float(canvas[idx + 1])
                let ob = Float(canvas[idx + 2])
                canvas[idx] = clampU8(or_ * (1.0 - alpha) + pr * alpha)
                canvas[idx + 1] = clampU8(og * (1.0 - alpha) + pg * alpha)
                canvas[idx + 2] = clampU8(ob * (1.0 - alpha) + pb * alpha)
                canvas[idx + 3] = 0xFF
            }
        }

        return InpaintResult(medianBg: medBg, isBusy: isBusy)
    }

    // MARK: - Foreground Color & Weight Estimation

    private static func bestFallbackColor(against bg: RGB) -> RGB {
        let dark = RGB(r: 20, g: 20, b: 22)
        let light = RGB(r: 248, g: 248, b: 250)
        return wcagContrastRatio(dark, bg) >= wcagContrastRatio(light, bg) ? dark : light
    }

    private static func estimateForegroundStyle(source: RawRGBAImage, box: CGRect, bg: RGB) -> ForegroundStyle {
        let x0 = min(max(Int(floor(box.minX)), 0), source.width - 1)
        let y0 = min(max(Int(floor(box.minY)), 0), source.height - 1)
        let x1 = min(max(Int(ceil(box.maxX)), 0), source.width - 1)
        let y1 = min(max(Int(ceil(box.maxY)), 0), source.height - 1)

        var samples: [(distSq: Int, color: RGB)] = []
        let stepX = max(1, (x1 - x0) / 48)
        let stepY = max(1, (y1 - y0) / 32)
        var maxDistSq = 0

        var y = y0
        while y <= y1 {
            var x = x0
            while x <= x1 {
                let c = source.readPixel(x: x, y: y)
                let d = colorDistSq(c, bg)
                if d > maxDistSq { maxDistSq = d }
                samples.append((d, c))
                x += stepX
            }
            y += stepY
        }

        var out = ForegroundStyle(color: bestFallbackColor(against: bg), isBold: false)
        guard !samples.isEmpty, maxDistSq >= 18 * 18 * 3 else { return out }

        // Estimate ink coverage strictly inside active (non-space) glyph columns to detect bold weight reliably.
        let inkThreshSq = max(28 * 28 * 3, Int(Double(maxDistSq) * 0.25))
        let coreThreshSq = max(40 * 40 * 3, Int(Double(maxDistSq) * 0.62))
        var coreInkPts: [RGB] = []
        var activeColPixels = 0
        var activeColInk = 0

        var x = x0
        while x <= x1 {
            var colInk = 0
            var colTot = 0
            var sy = y0
            while sy <= y1 {
                let c = source.readPixel(x: x, y: sy)
                let d = colorDistSq(c, bg)
                colTot += 1
                if d >= inkThreshSq { colInk += 1 }
                if d >= coreThreshSq { coreInkPts.append(c) }
                sy += stepY
            }
            if colInk > 0 {
                activeColPixels += colTot
                activeColInk += colInk
            }
            x += stepX
        }
        if activeColPixels > 0 {
            let glyphInkRatio = Float(activeColInk) / Float(activeColPixels)
            if glyphInkRatio > 0.315 { out.isBold = true }
        }

        let fg: RGB
        if coreInkPts.count >= 4 {
            fg = medianRGB(coreInkPts)
        } else {
            let topCount = max(1, samples.count / 20)
            let sorted = samples.sorted { $0.distSq > $1.distSq }
            fg = medianRGB(sorted.prefix(topCount).map(\.color))
        }

        if wcagContrastRatio(fg, bg) >= 3.0 {
            out.color = fg
        } else {
            out.color = bestFallbackColor(against: bg)
        }
        return out
    }

    // MARK: - Line Grouping & Batch Translation Helpers

    private static func containsCJK(_ text: String) -> Bool {
        text.unicodeScalars.contains { s in
            let v = s.value
            return (0x2E80...0x9FFF).contains(v) || (0xAC00...0xD7AF).contains(v) || (0xF900...0xFAFF).contains(v)
        }
    }

    private static func isListStart(_ text: String) -> Bool {
        guard let first = text.first, let scalar = first.unicodeScalars.first?.value else { return false }
        if scalar == 0x2022 || scalar == 0x30FB || scalar == 0x25CF || scalar == 0x25CB { return true }
        if text.hasPrefix("- ") || text.hasPrefix("* ") { return true }
        if (0x2460...0x249B).contains(scalar) { return true }
        if (0x30...0x39).contains(scalar) {
            let chars = Array(text.prefix(4))
            for i in 1..<chars.count {
                let c = chars[i]
                if c == "." || c == ")" || c == "、" || c == "．" { return true }
                guard let v = c.unicodeScalars.first?.value, (0x30...0x39).contains(v) else { break }
            }
        }
        return false
    }

    private static func endsWithColonOrHardStop(_ text: String) -> Bool {
        guard let last = text.last else { return false }
        return last == ":" || last == "："
    }

    private static func canMergeIntoBlock(
        _ block: ImageTextBlock,
        line: ImageOCRLine,
        lastLineRect: CGRect,
        blockBg: RGB?,
        lineBg: RGB?
    ) -> Bool {
        guard !block.bounds.isEmpty, !line.bounds.isEmpty, !lastLineRect.isEmpty else { return false }
        let h1 = Double(lastLineRect.height)
        let h2 = Double(line.bounds.height)
        let maxH = max(h1, h2)
        let minH = min(h1, h2)
        guard maxH > 0, minH >= maxH * 0.68 else { return false }

        let vGap = Double(line.bounds.minY - lastLineRect.maxY)
        guard vGap >= -maxH * 0.30, vGap <= maxH * 0.72 else { return false }

        // Require consistent background color when available (prevents merging header banner with body text).
        if let blockBg, let lineBg, colorDistSq(blockBg, lineBg) > 32 * 32 * 3 {
            return false
        }

        let overlapLeft = max(Double(block.bounds.minX), Double(line.bounds.minX))
        let overlapRight = min(Double(block.bounds.maxX), Double(line.bounds.maxX))
        let overlapW = max(0.0, overlapRight - overlapLeft)
        let minW = min(Double(block.bounds.width), Double(line.bounds.width))
        guard minW > 0, overlapW >= minW * 0.45 else { return false }

        let leftDiff = abs(Double(line.bounds.minX - block.bounds.minX))
        let center1 = Double(block.bounds.midX)
        let center2 = Double(line.bounds.midX)
        let centerDiff = abs(center2 - center1)
        guard leftDiff <= maxH * 1.35 || centerDiff <= maxH * 0.80 else { return false }

        // Don't merge a short title/heading above a wide paragraph if left-aligned.
        if leftDiff <= maxH * 0.6 && Double(lastLineRect.width) < Double(line.bounds.width) * 0.55 {
            return false
        }
        return true
    }

    /// Merges closely aligned adjacent OCR lines into coherent paragraph blocks for natural translation.
    static func groupOcrLines(_ lines: [ImageOCRLine], source: RawRGBAImage? = nil) -> [ImageTextBlock] {
        let filtered: [ImageOCRLine] = lines.compactMap { l in
            let t = l.text.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !t.isEmpty, !l.bounds.isEmpty, l.bounds.width > 1, l.bounds.height > 1 else { return nil }
            return ImageOCRLine(text: t, bounds: l.bounds)
        }
        guard !filtered.isEmpty else { return [] }

        // Sort strictly top-to-bottom into visual rows, then left-to-right within each row.
        let byTop = filtered.sorted { a, b in
            if a.bounds.minY != b.bounds.minY { return a.bounds.minY < b.bounds.minY }
            return a.bounds.minX < b.bounds.minX
        }
        var rows: [[ImageOCRLine]] = []
        for line in byTop {
            if var lastRow = rows.last, let anchor = lastRow.first {
                let h = max(anchor.bounds.height, line.bounds.height)
                if abs(line.bounds.minY - anchor.bounds.minY) <= h * 0.4 {
                    lastRow.append(line)
                    rows[rows.count - 1] = lastRow
                    continue
                }
            }
            rows.append([line])
        }
        let sorted = rows.flatMap { row in
            row.sorted { $0.bounds.minX < $1.bounds.minX }
        }

        let hasSrc = source != nil && source?.isEmpty == false
        var blocks: [ImageTextBlock] = []
        var lastLineRects: [CGRect] = []
        var blockBgs: [RGB] = []
        var blockLefts: [[Double]] = []
        var blockCenters: [[Double]] = []

        for line in sorted {
            let startsList = isListStart(line.text)
            let lineBg: RGB = hasSrc ? quickPerimeterBg(source!, box: line.bounds) : RGB()

            var mergeIdx: Int?
            if !startsList {
                for i in stride(from: blocks.count - 1, through: 0, by: -1) {
                    if endsWithColonOrHardStop(blocks[i].sourceText) { continue }
                    if canMergeIntoBlock(
                        blocks[i], line: line, lastLineRect: lastLineRects[i],
                        blockBg: hasSrc ? blockBgs[i] : nil,
                        lineBg: hasSrc ? lineBg : nil
                    ) {
                        mergeIdx = i
                        break
                    }
                }
            }

            if let mi = mergeIdx {
                let prevText = blocks[mi].sourceText
                let joinWithoutSpace = prevText.last.map { containsCJK(String($0)) } == true
                    && line.text.first.map { containsCJK(String($0)) } == true
                if joinWithoutSpace {
                    blocks[mi].sourceText += line.text
                } else {
                    blocks[mi].sourceText += " " + line.text
                }
                blocks[mi].bounds = blocks[mi].bounds.union(line.bounds)
                let count = blocks[mi].lineCount
                blocks[mi].avgLineHeight = (blocks[mi].avgLineHeight * Double(count) + Double(line.bounds.height)) / Double(count + 1)
                blocks[mi].lineCount = count + 1
                lastLineRects[mi] = line.bounds
                blockLefts[mi].append(Double(line.bounds.minX))
                blockCenters[mi].append(Double(line.bounds.midX))
            } else {
                blocks.append(ImageTextBlock(
                    bounds: line.bounds,
                    sourceText: line.text,
                    avgLineHeight: Double(line.bounds.height),
                    lineCount: 1
                ))
                lastLineRects.append(line.bounds)
                blockBgs.append(lineBg)
                blockLefts.append([Double(line.bounds.minX)])
                blockCenters.append([Double(line.bounds.midX)])
            }
        }

        // Detect centered vs left-aligned blocks.
        func spread(_ xs: [Double]) -> Double {
            guard xs.count > 1, let mn = xs.min(), let mx = xs.max() else { return 0 }
            return mx - mn
        }
        let imgW = hasSrc ? Double(source!.width) : 0.0
        let imgCenterX = imgW * 0.5

        for i in 0..<blocks.count {
            if blocks[i].lineCount >= 2 {
                let ls = spread(blockLefts[i])
                let cs = spread(blockCenters[i])
                blocks[i].centered = ls > 6.0 && cs < ls * 0.55
            } else if hasSrc, let src = source {
                let b = blocks[i].bounds
                let cx = Double(b.midX)
                let nearImgCenter = abs(cx - imgCenterX) < imgW * 0.06
                let shortStandalone = Double(b.width) < imgW * 0.42
                    && Double(b.minX) > imgW * 0.12
                    && Double(b.maxX) < imgW * 0.88

                // Detect centered labels inside bounded UI pills/buttons.
                var insideSymmetricButton = false
                let midY = min(max(Int(b.midY), 0), src.height - 1)
                let maxScan = max(40, Int(blocks[i].avgLineHeight * 3.5))
                var leftDist = -1
                var rightDist = -1
                let lx0 = min(max(Int(b.minX) - 2, 0), src.width - 1)
                let rx0 = min(max(Int(b.maxX) + 2, 0), src.width - 1)
                for d in 1...maxScan {
                    let sx = lx0 - d
                    if sx < 0 { break }
                    if colorDistSq(src.readPixel(x: sx, y: midY), blockBgs[i]) > 35 * 35 * 3 {
                        leftDist = d
                        break
                    }
                }
                for d in 1...maxScan {
                    let sx = rx0 + d
                    if sx >= src.width { break }
                    if colorDistSq(src.readPixel(x: sx, y: midY), blockBgs[i]) > 35 * 35 * 3 {
                        rightDist = d
                        break
                    }
                }
                if leftDist > 0 && rightDist > 0 {
                    let hi = max(leftDist, rightDist)
                    let lo = min(leftDist, rightDist)
                    insideSymmetricButton = (hi - lo <= 10 || lo >= Int(Double(hi) * 0.6))
                }
                blocks[i].centered = nearImgCenter || shortStandalone || insideSymmetricButton
            }
        }

        return blocks
    }

    private static func flattenSingleLine(_ text: String) -> String {
        var out = ""
        out.reserveCapacity(text.count)
        var prevSpace = false
        for ch in text {
            if ch == "\r" || ch == "\n" || ch == "\t" {
                if !out.isEmpty && !prevSpace {
                    out.append(" ")
                    prevSpace = true
                }
            } else {
                out.append(ch)
                prevSpace = (ch == " ")
            }
        }
        return out.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    static func joinForBatch(_ blocks: [ImageTextBlock]) -> String {
        blocks.map { flattenSingleLine($0.sourceText) }.joined(separator: "\n")
    }

    static func splitBatchResult(_ translated: String, expectedCount: Int) -> [String]? {
        var parts = translated.split(separator: "\n", omittingEmptySubsequences: false)
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
        while let last = parts.last, last.isEmpty, parts.count > expectedCount {
            parts.removeLast()
        }
        return parts.count == expectedCount ? parts : nil
    }

    // MARK: - Typography Layout & Redrawing

    private static func makeAttributes(
        fontSize: CGFloat,
        isBold: Bool,
        alignment: NSTextAlignment,
        lineBreakMode: NSLineBreakMode,
        color: NSColor
    ) -> [NSAttributedString.Key: Any] {
        let font = NSFont.systemFont(ofSize: fontSize, weight: isBold ? .bold : .regular)
        let style = NSMutableParagraphStyle()
        style.alignment = alignment
        style.lineBreakMode = lineBreakMode
        let lineHeight = fontSize * 1.18
        style.minimumLineHeight = lineHeight
        style.maximumLineHeight = lineHeight
        return [
            .font: font,
            .paragraphStyle: style,
            .foregroundColor: color
        ]
    }

    private static func measureText(
        _ text: String,
        fontSize: CGFloat,
        isBold: Bool,
        alignment: NSTextAlignment,
        maxWidth: CGFloat
    ) -> (size: CGSize, useCharWrap: Bool) {
        let width = max(1, maxWidth)
        let wordAttrs = makeAttributes(
            fontSize: fontSize, isBold: isBold, alignment: alignment,
            lineBreakMode: .byWordWrapping, color: .black
        )
        let wordRect = (text as NSString).boundingRect(
            with: CGSize(width: width, height: 4096),
            options: [.usesLineFragmentOrigin, .usesFontLeading],
            attributes: wordAttrs,
            context: nil
        )
        if wordRect.width <= width + 0.5 {
            return (CGSize(width: ceil(wordRect.width), height: ceil(wordRect.height)), false)
        }
        // Fallback to character wrapping (emergency break) when a single token exceeds box width.
        let charAttrs = makeAttributes(
            fontSize: fontSize, isBold: isBold, alignment: alignment,
            lineBreakMode: .byCharWrapping, color: .black
        )
        let charRect = (text as NSString).boundingRect(
            with: CGSize(width: width, height: 4096),
            options: [.usesLineFragmentOrigin, .usesFontLeading],
            attributes: charAttrs,
            context: nil
        )
        return (CGSize(width: ceil(charRect.width), height: ceil(charRect.height)), true)
    }

    private static func nsColor(_ c: RGB, alpha: CGFloat = 1.0) -> NSColor {
        NSColor(srgbRed: CGFloat(c.r) / 255.0, green: CGFloat(c.g) / 255.0, blue: CGFloat(c.b) / 255.0, alpha: alpha)
    }

    /// Erases original text regions via Coons-patch inpainting and renders translated text onto the original image.
    static func renderTranslatedImage(source cgImage: CGImage, blocks: [ImageTextBlock]) throws -> CGImage {
        try Task.checkCancellation()
        let raw = try RawRGBAImage(cgImage: cgImage)
        return try renderTranslatedImage(raw: raw, blocks: blocks)
    }

    static func renderTranslatedImage(raw source: RawRGBAImage, blocks: [ImageTextBlock]) throws -> CGImage {
        guard !source.isEmpty else { throw CloudFailure("无效的原始图像。") }
        try Task.checkCancellation()

        let imgW = source.width
        let imgH = source.height
        let fImgW = CGFloat(imgW)
        let fImgH = CGFloat(imgH)

        var prepared: [PreparedBlock] = []
        prepared.reserveCapacity(blocks.count)

        // Pre-pass: estimate final box bounds (with collision-aware & color-boundary-aware expansion) before inpainting.
        for (i, blk) in blocks.enumerated() {
            try Task.checkCancellation()
            let text = blk.translatedText.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !text.isEmpty, !blk.bounds.isEmpty else { continue }

            let pad = min(max(CGFloat(blk.avgLineHeight) * 0.16, 2.0), 6.0)
            var bx0 = min(max(blk.bounds.minX - pad, 0), fImgW - 2)
            let by0 = min(max(blk.bounds.minY - pad, 0), fImgH - 2)
            var bx1 = min(max(blk.bounds.maxX + pad, bx0 + 2), fImgW)
            var by1 = min(max(blk.bounds.maxY + pad, by0 + 2), fImgH)

            // Neighbor-safe clearance for gentle expansion.
            var safeLeft: CGFloat = 0
            var safeRight: CGFloat = fImgW
            var safeBottom: CGFloat = fImgH
            for (j, other) in blocks.enumerated() where j != i && !other.bounds.isEmpty {
                let ob = other.bounds
                let vOverlap = ob.maxY > by0 + 1 && ob.minY < by1 - 1
                let hOverlap = ob.maxX > bx0 + 1 && ob.minX < bx1 - 1
                if vOverlap && ob.minX >= blk.bounds.maxX - 1 {
                    safeRight = min(safeRight, ob.minX - 4)
                }
                if vOverlap && ob.maxX <= blk.bounds.minX + 1 {
                    safeLeft = max(safeLeft, ob.maxX + 4)
                }
                if hOverlap && ob.minY >= blk.bounds.maxY - 1 {
                    safeBottom = min(safeBottom, ob.minY - 4)
                }
            }
            safeRight = max(bx1, safeRight)
            safeLeft = min(bx0, safeLeft)
            safeBottom = max(by1, safeBottom)

            let alignment: NSTextAlignment = blk.centered ? .center : .left
            let quickBg = quickPerimeterBg(source, box: blk.bounds)

            // Clamp safe expansion against strong UI color boundaries (e.g. button or header edges).
            let midY = min(max(Int((by0 + by1) * 0.5), 0), imgH - 1)
            let midX = min(max(Int((bx0 + bx1) * 0.5), 0), imgW - 1)
            if Int(bx1) + 1 < Int(safeRight) {
                for x in (Int(bx1) + 1)..<Int(safeRight) {
                    if colorDistSq(source.readPixel(x: x, y: midY), quickBg) > 42 * 42 * 3 {
                        safeRight = max(bx1, CGFloat(x - 2))
                        break
                    }
                }
            }
            if Int(bx0) - 1 > Int(safeLeft) {
                for x in stride(from: Int(bx0) - 1, to: Int(safeLeft), by: -1) {
                    if colorDistSq(source.readPixel(x: x, y: midY), quickBg) > 42 * 42 * 3 {
                        safeLeft = min(bx0, CGFloat(x + 2))
                        break
                    }
                }
            }
            if Int(by1) + 1 < Int(safeBottom) {
                for y in (Int(by1) + 1)..<Int(safeBottom) {
                    if colorDistSq(source.readPixel(x: midX, y: y), quickBg) > 42 * 42 * 3 {
                        safeBottom = max(by1, CGFloat(y - 2))
                        break
                    }
                }
            }

            let style = estimateForegroundStyle(source: source, box: blk.bounds, bg: quickBg)

            func fitSize(wLim: CGFloat, hLim: CGFloat, minF: CGFloat, maxF: CGFloat) -> (size: CGFloat, fits: Bool, charWrap: Bool) {
                var lo = minF
                var hi = max(minF, maxF)
                var best = minF
                var ok = false
                var bestCharWrap = false
                for _ in 0..<12 {
                    let mid = (lo + hi) * 0.5
                    let measured = measureText(text, fontSize: mid, isBold: style.isBold, alignment: alignment, maxWidth: wLim)
                    if measured.size.width <= wLim + 0.5 && measured.size.height <= hLim + 0.5 {
                        best = mid
                        ok = true
                        bestCharWrap = measured.useCharWrap
                        lo = mid
                    } else {
                        hi = mid
                    }
                }
                return (best, ok, bestCharWrap)
            }

            var boxW = bx1 - bx0
            var boxH = by1 - by0
            let padX = min(max(boxW * 0.03, 2.0), 5.0)
            let padY = min(max(boxH * 0.04, 1.0), 3.0)
            let maxFont = min(max(CGFloat(blk.avgLineHeight) * 1.05, 10.0), max(10.0, (boxH - padY * 2) * 0.94))
            let minComfortFont = min(maxFont, max(10.0, CGFloat(blk.avgLineHeight) * 0.62))

            var fitted = fitSize(wLim: max(4, boxW - padX * 2), hLim: max(4, boxH - padY * 2),
                                 minF: minComfortFont, maxF: maxFont)
            if !fitted.fits {
                let wantExtraW = min(boxW * 0.35, (safeRight - bx1) + (bx0 - safeLeft))
                if blk.centered {
                    let half = wantExtraW * 0.5
                    let addL = min(half, bx0 - safeLeft)
                    let addR = min(wantExtraW - addL, safeRight - bx1)
                    bx0 -= addL
                    bx1 += addR
                } else {
                    bx1 += min(boxW * 0.35, safeRight - bx1)
                }
                by1 += min(max(14.0, boxH * 0.50), safeBottom - by1)
                boxW = bx1 - bx0
                boxH = by1 - by0
                fitted = fitSize(wLim: max(4, boxW - padX * 2), hLim: max(4, boxH - padY * 2),
                                 minF: 8.0, maxF: maxFont)
            }

            prepared.append(PreparedBlock(
                index: i,
                text: text,
                isBold: style.isBold,
                alignment: alignment,
                useCharWrap: fitted.charWrap,
                bx0: bx0, by0: by0, bx1: bx1, by1: by1,
                fontSize: fitted.size,
                padX: padX, padY: padY,
                bg: quickBg,
                fg: style.color,
                isBusy: false
            ))
        }

        // Pass 1: Inpaint ALL original text regions onto canvas first (no overlap-erase bugs).
        var canvas = source.rgba
        for idx in stride(from: 3, to: canvas.count, by: 4) {
            canvas[idx] = 0xFF
        }

        for idx in 0..<prepared.count {
            try Task.checkCancellation()
            let pb = prepared[idx]
            let ir = inpaintCoonsPatch(
                source: source,
                canvas: &canvas,
                x0: Int(floor(pb.bx0)),
                y0: Int(floor(pb.by0)),
                x1: Int(ceil(pb.bx1)),
                y1: Int(ceil(pb.by1)),
                selfIdx: pb.index,
                allBlocks: blocks
            )
            prepared[idx].bg = ir.medianBg
            prepared[idx].isBusy = ir.isBusy
            if wcagContrastRatio(prepared[idx].fg, ir.medianBg) < 3.0 {
                prepared[idx].fg = bestFallbackColor(against: ir.medianBg)
            }
        }

        // Pass 2: Render all translated text onto the inpainted canvas via CoreGraphics / AppKit typography.
        guard let colorSpace = CGColorSpace(name: CGColorSpace.sRGB) else {
            throw CloudFailure("无法创建图片渲染画布。")
        }

        let rendered: CGImage? = try canvas.withUnsafeMutableBytes { rawPtr in
            guard let base = rawPtr.baseAddress,
                  let ctx = CGContext(
                      data: base,
                      width: imgW,
                      height: imgH,
                      bitsPerComponent: 8,
                      bytesPerRow: imgW * 4,
                      space: colorSpace,
                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue | CGBitmapInfo.byteOrder32Big.rawValue
                  ) else {
                throw CloudFailure("无法创建图片渲染上下文。")
            }

            ctx.setAllowsAntialiasing(true)
            ctx.setShouldAntialias(true)
            ctx.setAllowsFontSmoothing(true)
            ctx.setShouldSmoothFonts(true)

            // Flip CGContext so top-down coordinates match our pixel layout and NSAttributedString drawing.
            ctx.saveGState()
            ctx.translateBy(x: 0, y: fImgH)
            ctx.scaleBy(x: 1, y: -1)

            let nsCtx = NSGraphicsContext(cgContext: ctx, flipped: true)
            NSGraphicsContext.saveGraphicsState()
            NSGraphicsContext.current = nsCtx
            defer {
                NSGraphicsContext.restoreGraphicsState()
                ctx.restoreGState()
            }

            let haloOffsets: [(CGFloat, CGFloat)] = [
                (-1.3, 0), (1.3, 0), (0, -1.3), (0, 1.3),
                (-0.95, -0.95), (0.95, -0.95), (-0.95, 0.95), (0.95, 0.95)
            ]

            for pb in prepared {
                try Task.checkCancellation()
                let availW = max(4.0, (pb.bx1 - pb.bx0) - pb.padX * 2)
                let availH = max(4.0, (pb.by1 - pb.by0) - pb.padY * 2)
                let breakMode: NSLineBreakMode = pb.useCharWrap ? .byCharWrapping : .byWordWrapping
                let fgAttrs = makeAttributes(
                    fontSize: pb.fontSize, isBold: pb.isBold, alignment: pb.alignment,
                    lineBreakMode: breakMode, color: nsColor(pb.fg, alpha: 1.0)
                )
                let nsText = pb.text as NSString
                let measured = nsText.boundingRect(
                    with: CGSize(width: availW, height: availH + pb.fontSize),
                    options: [.usesLineFragmentOrigin, .usesFontLeading],
                    attributes: fgAttrs,
                    context: nil
                )
                let drawX = pb.bx0 + pb.padX
                let vRatio: CGFloat = blocks[pb.index].lineCount >= 2 ? 0.25 : 0.5
                let drawY = pb.by0 + pb.padY + max(0, (availH - ceil(measured.height)) * vRatio)
                let drawRect = CGRect(x: drawX, y: drawY, width: availW, height: max(availH, ceil(measured.height)))

                ctx.saveGState()
                ctx.clip(to: CGRect(x: pb.bx0, y: pb.by0, width: pb.bx1 - pb.bx0, height: pb.by1 - pb.by0))

                if pb.isBusy {
                    let haloRGB = wcagLuminance(pb.fg) > 0.5 ? RGB(r: 10, g: 12, b: 18) : RGB(r: 250, g: 248, b: 244)
                    let haloAttrs = makeAttributes(
                        fontSize: pb.fontSize, isBold: pb.isBold, alignment: pb.alignment,
                        lineBreakMode: breakMode, color: nsColor(haloRGB, alpha: 0.58)
                    )
                    for (ox, oy) in haloOffsets {
                        nsText.draw(
                            with: drawRect.offsetBy(dx: ox, dy: oy),
                            options: [.usesLineFragmentOrigin, .usesFontLeading],
                            attributes: haloAttrs,
                            context: nil
                        )
                    }
                }

                nsText.draw(
                    with: drawRect,
                    options: [.usesLineFragmentOrigin, .usesFontLeading],
                    attributes: fgAttrs,
                    context: nil
                )
                ctx.restoreGState()
            }

            return ctx.makeImage()
        }

        guard let output = rendered else {
            throw CloudFailure("渲染翻译图片失败。")
        }
        return output
    }
}
