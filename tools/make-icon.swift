import AppKit

// One M0110 keycap with a Command legend on the beige of the case, in the
// board drawing's colors (Theme.caseFlat, capTop, capSkirt, capInk). Drawn as
// paths at each icon size so the edges stay sharp.

let outDir = CommandLine.arguments[1]

func srgb(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> CGColor {
    CGColor(srgbRed: r, green: g, blue: b, alpha: a)
}

let caseTop = srgb(0.890, 0.875, 0.820)
let caseBottom = srgb(0.855, 0.839, 0.780)
let capTop = srgb(0.796, 0.800, 0.757)
let capBack = srgb(0.745, 0.749, 0.708)
let capSide = srgb(0.690, 0.694, 0.655)
let capFront = srgb(0.635, 0.639, 0.604)
let capInk = srgb(0.243, 0.251, 0.278)

/// Everything is laid out on a 1024 canvas with y up, then scaled to each size.
let canvas: CGFloat = 1024

func context(side: Int) -> CGContext? {
    CGContext(data: nil, width: side, height: side,
              bitsPerComponent: 8, bytesPerRow: 0,
              space: CGColorSpace(name: CGColorSpace.sRGB)!,
              bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
}

func gradient(_ colors: [CGColor]) -> CGGradient {
    CGGradient(colorsSpace: CGColorSpace(name: CGColorSpace.sRGB), colors: colors as CFArray,
               locations: nil)!
}

/// The Command sign, drawn here instead of taken from a font. Its four sides
/// run past the corners of a square `side` wide and curl into loops.
func commandSign(center: CGPoint, side: CGFloat) -> CGPath {
    let a = side / 2
    let r = a
    let c = a + r
    let p = CGMutablePath()
    for s in [-1.0, 1.0] as [CGFloat] {
        p.move(to: CGPoint(x: center.x + s * a, y: center.y - c))
        p.addLine(to: CGPoint(x: center.x + s * a, y: center.y + c))
        p.move(to: CGPoint(x: center.x - c, y: center.y + s * a))
        p.addLine(to: CGPoint(x: center.x + c, y: center.y + s * a))
    }
    for (sx, sy) in [(1.0, 1.0), (-1.0, 1.0), (-1.0, -1.0), (1.0, -1.0)] as [(CGFloat, CGFloat)] {
        let loop = CGPoint(x: center.x + sx * c, y: center.y + sy * c)
        // Each loop skips the quarter that faces the square.
        let inward = atan2(-sy, -sx)
        let start = inward + .pi / 4
        p.move(to: CGPoint(x: loop.x + r * cos(start), y: loop.y + r * sin(start)))
        p.addArc(center: loop, radius: r, startAngle: start, endAngle: start + .pi * 3 / 2, clockwise: false)
    }
    return p
}

func render(size px: Int) -> CGImage? {
    guard let ctx = context(side: px) else { return nil }
    let side = CGFloat(px)
    ctx.scaleBy(x: side / canvas, y: side / canvas)
    // Lines never go below one pixel.
    func thick(_ w: CGFloat) -> CGFloat { max(w, canvas / side) }

    // Tile on the macOS icon grid: 824 of 1024 with a drop shadow.
    let tile = CGRect(x: 100, y: 110, width: 824, height: 824)
    let tilePath = CGPath(roundedRect: tile, cornerWidth: 185, cornerHeight: 185, transform: nil)
    ctx.saveGState()
    ctx.setShadow(offset: CGSize(width: 0, height: -10), blur: 20, color: CGColor(gray: 0, alpha: 0.3))
    ctx.addPath(tilePath)
    ctx.setFillColor(caseBottom)
    ctx.fillPath()
    ctx.restoreGState()
    ctx.saveGState()
    ctx.addPath(tilePath)
    ctx.clip()
    ctx.drawLinearGradient(gradient([caseTop, caseBottom]), start: CGPoint(x: 0, y: tile.maxY),
                           end: CGPoint(x: 0, y: tile.minY), options: [])
    ctx.restoreGState()

    // The keycap, seen a little from the front so the front skirt shows below
    // the top. The skirt is the full cap and the top sits inside it.
    let skirt = CGRect(x: 262, y: 236, width: 500, height: 540)
    let top = CGRect(x: skirt.minX + 58, y: skirt.minY + 112, width: skirt.width - 116,
                     height: skirt.height - 150)
    let skirtRadius: CGFloat = 104, topRadius: CGFloat = 72
    let skirtPath = CGPath(roundedRect: skirt, cornerWidth: skirtRadius, cornerHeight: skirtRadius, transform: nil)
    let topPath = CGPath(roundedRect: top, cornerWidth: topRadius, cornerHeight: topRadius, transform: nil)

    ctx.saveGState()
    ctx.setShadow(offset: CGSize(width: 0, height: -22), blur: 44, color: CGColor(gray: 0, alpha: 0.28))
    ctx.addPath(skirtPath)
    ctx.setFillColor(capSide)
    ctx.fillPath()
    ctx.restoreGState()

    // Shade the back and front of the skirt. Each face runs from the top's
    // corners out through the skirt's corners, clipped to the skirt.
    let k: CGFloat = 0.2929
    func corner(_ r: CGRect, _ radius: CGFloat, _ sx: CGFloat, _ sy: CGFloat) -> CGPoint {
        CGPoint(x: sx < 0 ? r.minX + radius * k : r.maxX - radius * k,
                y: sy < 0 ? r.minY + radius * k : r.maxY - radius * k)
    }
    func outward(_ sx: CGFloat, _ sy: CGFloat) -> CGPoint {
        let inner = corner(top, topRadius, sx, sy), outer = corner(skirt, skirtRadius, sx, sy)
        return CGPoint(x: inner.x + (outer.x - inner.x) * 4, y: inner.y + (outer.y - inner.y) * 4)
    }
    ctx.saveGState()
    ctx.addPath(skirtPath)
    ctx.clip()
    for (sy, colour) in [(1.0, capBack), (-1.0, capFront)] as [(CGFloat, CGColor)] {
        ctx.move(to: corner(top, topRadius, -1, sy))
        ctx.addLine(to: corner(top, topRadius, 1, sy))
        ctx.addLine(to: outward(1, sy))
        ctx.addLine(to: outward(-1, sy))
        ctx.closePath()
        ctx.setFillColor(colour)
        ctx.fillPath()
    }
    ctx.restoreGState()

    // The top is dished, so it is a little darker at the back.
    ctx.saveGState()
    ctx.addPath(topPath)
    ctx.clip()
    ctx.drawLinearGradient(gradient([capBack, capTop]), start: CGPoint(x: 0, y: top.maxY),
                           end: CGPoint(x: 0, y: top.midY), options: [.drawsAfterEndLocation])
    ctx.restoreGState()

    ctx.addPath(commandSign(center: CGPoint(x: top.midX, y: top.midY), side: top.width * 0.19))
    ctx.setStrokeColor(capInk)
    ctx.setLineWidth(thick(px < 64 ? 30 : 20))
    ctx.setLineCap(.round)
    ctx.strokePath()
    return ctx.makeImage()
}

try? FileManager.default.createDirectory(atPath: outDir, withIntermediateDirectories: true)
for (px, name) in [(16, "icon_16x16"), (32, "icon_16x16@2x"), (32, "icon_32x32"), (64, "icon_32x32@2x"),
                   (128, "icon_128x128"), (256, "icon_128x128@2x"), (256, "icon_256x256"),
                   (512, "icon_256x256@2x"), (512, "icon_512x512"), (1024, "icon_512x512@2x")] {
    guard let image = render(size: px) else { continue }
    let rep = NSBitmapImageRep(cgImage: image)
    guard let png = rep.representation(using: .png, properties: [:]) else { continue }
    try? png.write(to: URL(fileURLWithPath: "\(outDir)/\(name).png"))
}
print("wrote \(outDir)")
