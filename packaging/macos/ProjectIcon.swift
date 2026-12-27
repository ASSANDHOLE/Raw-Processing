// Build the standalone .rawproc document artwork with macOS drawing primitives.
// From the source directory, run
//   xcrun swift packaging/macos/ProjectIcon.swift /tmp/RawProject.iconset
//   iconutil -c icns /tmp/RawProject.iconset -o assets/icons/RawProject.icns
import AppKit

func color(_ hex: Int) -> NSColor {
    NSColor(srgbRed: CGFloat(hex >> 16) / 255, green: CGFloat((hex >> 8) & 255) / 255,
            blue: CGFloat(hex & 255) / 255, alpha: 1)
}

func document(_ size: Int) -> Data {
    let bmp = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: size, pixelsHigh: size,
        bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
        colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    NSGraphicsContext.saveGraphicsState()
    defer { NSGraphicsContext.restoreGraphicsState() }
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: bmp)
    let s = CGFloat(size)
    let small = size <= 64
    let inset = small ? (s * 0.0625).rounded() : s * 0.115
    let bottom = small ? (s * 0.032).rounded(.down) : s * 0.055
    let top = s - bottom, right = s - inset
    let fold = small ? s * 0.232 : s * 0.202
    let r = s * 0.074
    let page = NSBezierPath()
    page.move(to: NSPoint(x: inset, y: top-r))
    page.curve(to: NSPoint(x: inset+r, y: top), controlPoint1: NSPoint(x: inset, y: top-r*0.38),
               controlPoint2: NSPoint(x: inset+r*0.38, y: top))
    page.line(to: NSPoint(x: right-fold, y: top))
    page.line(to: NSPoint(x: right, y: top-fold))
    page.line(to: NSPoint(x: right, y: bottom+r))
    page.curve(to: NSPoint(x: right-r, y: bottom), controlPoint1: NSPoint(x: right, y: bottom+r*0.38),
               controlPoint2: NSPoint(x: right-r*0.38, y: bottom))
    page.line(to: NSPoint(x: inset+r, y: bottom))
    page.curve(to: NSPoint(x: inset, y: bottom+r), controlPoint1: NSPoint(x: inset+r*0.38, y: bottom),
               controlPoint2: NSPoint(x: inset, y: bottom+r*0.38))
    page.close()
    if !small {
        NSGraphicsContext.saveGraphicsState()
        let shade = NSShadow()
        shade.shadowOffset = NSSize(width: 0, height: -s * 0.012)
        shade.shadowBlurRadius = s * 0.024
        shade.shadowColor = NSColor.black.withAlphaComponent(0.34)
        shade.set()
        color(0x131721).setFill()
        page.fill()
        NSGraphicsContext.restoreGraphicsState()
    }
    NSGradient(starting: color(0x343d4b), ending: color(0x111620))!.draw(in: page, angle: -90)
    if size >= 64 {
        NSColor.white.withAlphaComponent(0.25).setStroke()
        page.lineWidth = s * 0.005
        page.stroke()
    }

    // In list views reserve almost the whole sheet for the mosaic. Snap both
    // edges of each cell to the pixel grid for a clean 16 pt Finder row.
    let pad = small ? s / 16 : s * 0.058
    let left = inset + pad
    let grid = s - 2 * left
    let start = small ? (s - grid) / 2 : top - pad - grid
    let gap = small ? max(1, (s / 32).rounded()) : s * 0.016
    let step = (grid + gap) / 4
    let tile = step - gap
    let colors = [0xff5b5c, 0x51db98, 0x51db98, 0x529bff]
    func align(_ v: CGFloat) -> CGFloat { small ? v.rounded() : v }
    for row in 0..<4 {
        for col in 0..<4 where row != 0 || col != 3 {
            let x = left + CGFloat(col) * step
            let y = start + CGFloat(3 - row) * step
            let rect = NSRect(x: align(x), y: align(y),
                              width: align(x+tile)-align(x), height: align(y+tile)-align(y))
            let radius = tile * 0.17
            let cell = NSBezierPath(roundedRect: rect, xRadius: radius, yRadius: radius)
            let base = color(colors[(row % 2) * 2 + col % 2])
            if small {
                base.setFill()
                cell.fill()
            } else {
                NSGradient(starting: base.highlight(withLevel: 0.15)!,
                           ending: base.shadow(withLevel: 0.11)!)!.draw(in: cell, angle: -90)
            }
        }
    }
    let flap = NSBezierPath()
    flap.move(to: NSPoint(x: right-fold, y: top))
    flap.line(to: NSPoint(x: right, y: top-fold))
    flap.line(to: NSPoint(x: right-fold+r, y: top-fold))
    flap.curve(to: NSPoint(x: right-fold, y: top-fold+r),
               controlPoint1: NSPoint(x: right-fold+r*0.32, y: top-fold),
               controlPoint2: NSPoint(x: right-fold, y: top-fold+r*0.32))
    flap.close()
    NSGradient(starting: color(0x9eb2ca), ending: color(0xf2f7ff))!.draw(in: flap, angle: 50)
    if !small {
        let label = NSAttributedString(string: "RAWPROC", attributes: [
            .font: NSFont.systemFont(ofSize: s * 0.087, weight: .bold),
            .kern: s * 0.008, .foregroundColor: color(0xeef3fc)
        ])
        label.draw(at: NSPoint(x: (s-label.size().width)/2, y: (start+bottom-label.size().height)/2))
    }
    return bmp.representation(using: .png, properties: [:])!
}

let folder = URL(fileURLWithPath: CommandLine.arguments[1])
try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
for points in [16, 32, 128, 256, 512] {
    for scale in [1, 2] {
        let suffix = scale == 2 ? "@2x" : ""
        let url = folder.appendingPathComponent("icon_\(points)x\(points)\(suffix).png")
        try document(points * scale).write(to: url)
    }
}
