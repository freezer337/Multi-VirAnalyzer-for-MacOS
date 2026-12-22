// Draws the app icon (1024 px PNG). Usage: swift tools/make_icon.swift out.png
import AppKit

let out = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "icon.png"
let S: CGFloat = 1024
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(S), pixelsHigh: Int(S), bitsPerSample: 8,
                           samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
                           bytesPerRow: 0, bitsPerPixel: 0)!
NSGraphicsContext.saveGraphicsState()
NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
let ctx = NSGraphicsContext.current!.cgContext

let body = CGRect(x: 100, y: 100, width: 824, height: 824)
ctx.saveGState()
ctx.setShadow(offset: CGSize(width: 0, height: -12), blur: 28, color: CGColor(gray: 0, alpha: 0.45))
ctx.addPath(CGPath(roundedRect: body, cornerWidth: 186, cornerHeight: 186, transform: nil))
ctx.setFillColor(CGColor(red: 0.16, green: 0.17, blue: 0.20, alpha: 1))
ctx.fillPath()
ctx.restoreGState()

let screen = body.insetBy(dx: 92, dy: 92)
ctx.addPath(CGPath(roundedRect: screen, cornerWidth: 40, cornerHeight: 40, transform: nil))
ctx.setFillColor(CGColor(red: 0.03, green: 0.04, blue: 0.05, alpha: 1))
ctx.fillPath()

ctx.saveGState()
ctx.addPath(CGPath(roundedRect: screen, cornerWidth: 40, cornerHeight: 40, transform: nil))
ctx.clip()
ctx.setStrokeColor(CGColor(gray: 1, alpha: 0.13))
ctx.setLineWidth(3)
for i in 1..<8 {
    let x = screen.minX + screen.width * CGFloat(i) / 8
    ctx.move(to: CGPoint(x: x, y: screen.minY)); ctx.addLine(to: CGPoint(x: x, y: screen.maxY))
}
for j in 1..<6 {
    let y = screen.minY + screen.height * CGFloat(j) / 6
    ctx.move(to: CGPoint(x: screen.minX, y: y)); ctx.addLine(to: CGPoint(x: screen.maxX, y: y))
}
ctx.strokePath()

// square wave (cyan)
ctx.setStrokeColor(CGColor(red: 0.26, green: 0.83, blue: 0.95, alpha: 1))
ctx.setLineWidth(16); ctx.setLineJoin(.round); ctx.setLineCap(.round)
let lo = screen.minY + screen.height * 0.16, hi = screen.minY + screen.height * 0.38
var x = screen.minX - 20
var up = false
ctx.move(to: CGPoint(x: x, y: lo))
while x < screen.maxX + 40 {
    let nx = x + screen.width / 5
    ctx.addLine(to: CGPoint(x: nx, y: up ? hi : lo))
    up.toggle()
    ctx.addLine(to: CGPoint(x: nx, y: up ? hi : lo))
    x = nx
}
ctx.strokePath()

// sine (yellow)
ctx.setStrokeColor(CGColor(red: 0.98, green: 0.80, blue: 0.24, alpha: 1))
ctx.setLineWidth(20)
let mid = screen.minY + screen.height * 0.66, amp = screen.height * 0.21
for k in 0...200 {
    let t = CGFloat(k) / 200
    let p = CGPoint(x: screen.minX + t * screen.width, y: mid + amp * sin(t * 2 * .pi * 1.5 + 0.4))
    if k == 0 { ctx.move(to: p) } else { ctx.addLine(to: p) }
}
ctx.strokePath()
ctx.restoreGState()

NSGraphicsContext.restoreGraphicsState()
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: out))
