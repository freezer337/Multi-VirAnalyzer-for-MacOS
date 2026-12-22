import SwiftUI

enum Palette {
    static let ch = [Color(red: 0.98, green: 0.80, blue: 0.24), Color(red: 0.26, green: 0.83, blue: 0.95)]
    static let trigger = Color(red: 1.0, green: 0.55, blue: 0.20)
    static let screen = Color(red: 0.035, green: 0.043, blue: 0.055)
    static let grid = Color.white.opacity(0.09)
    static let tick = Color.white.opacity(0.25)
}

enum Fmt {
    static func volts(_ v: Double) -> String {
        let a = abs(v)
        if a < 1 { return String(format: "%.1f mV", v * 1000) }
        return String(format: a < 10 ? "%.3f V" : "%.2f V", v)
    }
    static func vdiv(_ v: Double) -> String {
        v < 1 ? String(format: "%g mV", v * 1000) : String(format: "%g V", v)
    }
    static func time(_ t: Double) -> String {
        let a = abs(t)
        if a == 0 { return "0 s" }
        if a < 1e-6 { return String(format: "%g ns", t * 1e9) }
        if a < 1e-3 { return String(format: "%g µs", (t * 1e6 * 1000).rounded() / 1000) }
        if a < 1 { return String(format: "%g ms", (t * 1e3 * 1000).rounded() / 1000) }
        return String(format: "%g s", t)
    }
    /// A reading rounded to `res` volts, with the decimals that step needs
    /// (the measurement bar uses 1/100 of the channel's volts/div).
    static func volts(_ v: Double, res: Double) -> String {
        guard res > 0 else { return volts(v) }
        var r = (v / res).rounded() * res
        if r == 0 { r = 0 }                                    // no "-0"
        if abs(r) < 1 && res < 0.5 {
            let d = max(0, Int(ceil(-log10(res * 1000) - 1e-9)))
            return String(format: "%.\(d)f mV", r * 1000)
        }
        let d = max(0, Int(ceil(-log10(res) - 1e-9)))
        return String(format: "%.\(d)f V", r)
    }
    /// Five significant digits, trailing zeros kept, so the width does not jump.
    static func freq(_ f: Double) -> String {
        let (v, unit) = f >= 1e6 ? (f / 1e6, "MHz") : f >= 1e3 ? (f / 1e3, "kHz") : (f, "Hz")
        let d = max(0, 4 - Int(floor(log10(max(v, 1e-9)))))
        return String(format: "%.\(d)f ", v) + unit
    }
    /// The step `freq` rounds to.
    static func freqStep(_ f: Double) -> Double { f > 0 ? pow(10, floor(log10(f)) - 4) : 0 }
}

/// The scope screen: 10 x 8 divisions, traces, trigger and ground markers.
/// Drag near the right edge to move a channel's trigger level, near the left
/// edge to move a trace, anywhere else to shift the trigger point horizontally.
struct WaveformView: View {
    @ObservedObject var engine: ScopeEngine
    @State private var drag: DragKind? = nil
    @State private var dragStart = 0.0
    @State private var liveLevel: (ch: Int, volts: Double)? = nil

    enum DragKind { case level(Int), offset(Int), hpos }

    var body: some View {
        GeometryReader { geo in
            let size = geo.size
            ScopeCanvas(frame: engine.frame, settings: engine.settings, display: engine.display,
                        levelOverride: liveLevel, showLevelLine: liveLevel != nil)
                .gesture(dragGesture(size))
        }
        .background(Palette.screen)
        .clipped()
    }

    private func dragGesture(_ size: CGSize) -> some Gesture {
        DragGesture(minimumDistance: 2)
            .onChanged { g in
                let dy = size.height / 8, dx = size.width / 10
                if drag == nil {
                    let x = g.startLocation.x
                    let markers = ScopeCanvas.levelMarkerLayout(engine.settings, engine.display, size)
                    let hit = markers.first { $0.rect.insetBy(dx: -4, dy: -4).contains(g.startLocation) }
                    if hit != nil || x > size.width - 44 {
                        // the trigger level marker under the pointer, else the closest one
                        let c = hit?.ch ?? markers.min { abs($0.y - g.startLocation.y) < abs($1.y - g.startLocation.y) }?.ch
                            ?? engine.settings.trigSource
                        drag = .level(c)
                        dragStart = engine.settings.trigLevels[c]
                    } else if x < 44 {
                        // pick the trace whose ground marker is closest
                        let yDiv = (size.height / 2 - g.startLocation.y) / dy
                        let c = abs(yDiv - engine.display.offsetDiv[0]) <= abs(yDiv - engine.display.offsetDiv[1]) ? 0 : 1
                        drag = .offset(c)
                        dragStart = engine.display.offsetDiv[c]
                    } else {
                        drag = .hpos
                        dragStart = engine.display.hposDiv
                    }
                }
                switch drag! {
                case .level(let c):
                    let vdiv = engine.settings.voltsPerDiv(c)
                    liveLevel = (c, clampLevel(c, dragStart - Double(g.translation.height / dy) * vdiv))
                case .offset(let c):
                    let v = dragStart - Double(g.translation.height / dy)
                    engine.userSetOffset(c, min(4, max(-4, (v * 10).rounded() / 10)))
                case .hpos:
                    let v = dragStart + Double(g.translation.width / dx)
                    engine.display.hposDiv = min(5, max(-5, (v * 10).rounded() / 10))
                }
            }
            .onEnded { _ in
                if case .level = drag, let l = liveLevel { engine.userSetLevel(l.ch, l.volts) }
                liveLevel = nil
                drag = nil
            }
    }

    private func clampLevel(_ c: Int, _ v: Double) -> Double {
        let vdiv = engine.settings.voltsPerDiv(c)
        let off = engine.display.offsetDiv[c]
        let lo = (-4 - off) * vdiv, hi = (4 - off) * vdiv
        let step = vdiv / 25
        return min(hi, max(lo, (v / step).rounded() * step))
    }
}

struct ScopeCanvas: View {
    let frame: Frame?
    let settings: DeviceSettings
    let display: DisplaySettings
    var levelOverride: (ch: Int, volts: Double)? = nil
    var showLevelLine = false

    struct LevelMarker { let ch: Int; let y: CGFloat; let rect: CGRect }

    /// The trigger level markers on the right edge: the trigger source's always,
    /// the other channel's while that channel is shown. If the two would overlap,
    /// the other channel's sits just left of the source's. Markers of levels
    /// off the screen are left out.
    static func levelMarkerLayout(_ s: DeviceSettings, _ d: DisplaySettings, _ size: CGSize,
                                  override: (ch: Int, volts: Double)? = nil) -> [LevelMarker] {
        let w = size.width, h = size.height, dy = h / 8
        let src = s.trigSource
        func y(_ c: Int) -> CGFloat {
            let v = override?.ch == c ? override!.volts : s.trigLevels[c]
            return h / 2 - CGFloat(v / s.voltsPerDiv(c) + d.offsetDiv[c]) * dy
        }
        var out: [LevelMarker] = []
        let other = 1 - src
        let ySrc = y(src), yOther = y(other)
        let showOther = d.enabled[other] && yOther >= -8 && yOther <= h + 8
        let showSrc = ySrc >= -8 && ySrc <= h + 8
        func rect(_ yy: CGFloat, shift: CGFloat) -> CGRect {
            CGRect(x: w - 30 - shift, y: min(h - 8, max(8, yy)) - 8, width: 30, height: 16)
        }
        if showOther {
            let shift: CGFloat = showSrc && abs(yOther - ySrc) < 18 ? 34 : 0
            out.append(LevelMarker(ch: other, y: yOther, rect: rect(yOther, shift: shift)))
        }
        if showSrc { out.append(LevelMarker(ch: src, y: ySrc, rect: rect(ySrc, shift: 0))) }
        return out                                              // the source's last, drawn on top
    }

    var body: some View {
        Canvas { ctx, size in
            let w = size.width, h = size.height
            let dx = w / 10, dy = h / 8
            drawGrid(ctx, w: w, h: h, dx: dx, dy: dy)

            let trigX = w / 2 + CGFloat(display.hposDiv) * dx

            if let f = frame, f.ch[0].count > 1 {
                let n = f.ch[0].count
                let W = Double(max(2, f.window))
                let start = Double(f.center) - W * Double(trigX / w)    // sample index at x = 0
                for c in [1, 0] where display.enabled[c] {
                    let vdiv = settings.voltsPerDiv(c)
                    let off = display.offsetDiv[c]
                    let data = f.ch[c]
                    func y(_ v: Double) -> CGFloat {
                        let yy = h / 2 - CGFloat(v / vdiv + off) * dy
                        return min(h + 2, max(-2, yy))
                    }
                    var path = Path()
                    let perPx = W / Double(w)
                    if perPx > 1.5 {
                        var first = true
                        let cols = Int(w.rounded(.up))
                        for px in 0..<cols {
                            let a = Int((start + Double(px) * perPx).rounded(.down))
                            let b = Int((start + Double(px + 1) * perPx).rounded(.down))
                            let lo = max(0, a), hi = min(n, max(b, a + 1))
                            if lo >= hi { continue }
                            var mn = data[lo], mx = data[lo]
                            for i in lo..<hi { let v = data[i]; if v < mn { mn = v }; if v > mx { mx = v } }
                            let x = CGFloat(px) + 0.5
                            if first { path.move(to: CGPoint(x: x, y: y(mx))); first = false }
                            else { path.addLine(to: CGPoint(x: x, y: y(mx))) }
                            path.addLine(to: CGPoint(x: x, y: y(mn)))
                        }
                    } else {
                        let i0 = max(0, Int(start.rounded(.down)) - 1)
                        let i1 = min(n - 1, Int((start + W).rounded(.up)) + 1)
                        if i0 < i1 {
                            for i in i0...i1 {
                                let p = CGPoint(x: CGFloat((Double(i) - start) / W) * w, y: y(data[i]))
                                if i == i0 { path.move(to: p) } else { path.addLine(to: p) }
                            }
                        }
                    }
                    ctx.stroke(path, with: .color(Palette.ch[c]), style: StrokeStyle(lineWidth: 1.4, lineJoin: .round))
                }
            }

            // ground markers (left edge)
            for c in 0..<2 where display.enabled[c] {
                let yy = h / 2 - CGFloat(display.offsetDiv[c]) * dy
                var tag = Path()
                tag.move(to: CGPoint(x: 0, y: yy - 8)); tag.addLine(to: CGPoint(x: 16, y: yy - 8))
                tag.addLine(to: CGPoint(x: 24, y: yy)); tag.addLine(to: CGPoint(x: 16, y: yy + 8))
                tag.addLine(to: CGPoint(x: 0, y: yy + 8)); tag.closeSubpath()
                ctx.fill(tag, with: .color(Palette.ch[c]))
                ctx.draw(Text("\(c + 1)").font(.system(size: 11, weight: .bold, design: .monospaced))
                            .foregroundColor(.black), at: CGPoint(x: 9, y: yy))
            }

            // trigger level markers (right edge), one per channel in its colour:
            // filled for the trigger source, outlined for the other channel
            for mk in Self.levelMarkerLayout(settings, display, size, override: levelOverride) {
                let c = mk.ch, r = mk.rect, ly = mk.y, yy = r.midY
                let level = levelOverride?.ch == c ? levelOverride!.volts : settings.trigLevels[c]
                var tag = Path()
                tag.move(to: CGPoint(x: r.maxX, y: r.minY)); tag.addLine(to: CGPoint(x: r.minX + 8, y: r.minY))
                tag.addLine(to: CGPoint(x: r.minX, y: yy)); tag.addLine(to: CGPoint(x: r.minX + 8, y: r.maxY))
                tag.addLine(to: CGPoint(x: r.maxX, y: r.maxY)); tag.closeSubpath()
                let active = c == settings.trigSource
                if active {
                    ctx.fill(tag, with: .color(Palette.ch[c]))
                } else {
                    ctx.fill(tag, with: .color(Palette.screen))
                    ctx.stroke(tag, with: .color(Palette.ch[c]), lineWidth: 1.2)
                }
                ctx.draw(Text("T\(c + 1)").font(.system(size: 10, weight: .bold, design: .monospaced))
                            .foregroundColor(active ? .black : Palette.ch[c]), at: CGPoint(x: r.maxX - 12, y: yy))
                if showLevelLine && levelOverride?.ch == c {
                    var line = Path()
                    line.move(to: CGPoint(x: 0, y: ly)); line.addLine(to: CGPoint(x: r.minX, y: ly))
                    ctx.stroke(line, with: .color(Palette.ch[c].opacity(0.8)), style: StrokeStyle(lineWidth: 1, dash: [5, 4]))
                    ctx.draw(Text("T\(c + 1)  " + Fmt.volts(level)).font(.system(size: 12, weight: .semibold, design: .monospaced))
                                .foregroundColor(Palette.ch[c]), at: CGPoint(x: r.minX - 60, y: ly - 12))
                }
            }

            // trigger position marker (top edge)
            if trigX >= 0 && trigX <= w {
                var tri = Path()
                tri.move(to: CGPoint(x: trigX - 7, y: 0)); tri.addLine(to: CGPoint(x: trigX + 7, y: 0))
                tri.addLine(to: CGPoint(x: trigX, y: 10)); tri.closeSubpath()
                ctx.fill(tri, with: .color(Palette.trigger))
            }
        }
    }

    private func drawGrid(_ ctx: GraphicsContext, w: CGFloat, h: CGFloat, dx: CGFloat, dy: CGFloat) {
        var grid = Path()
        for i in 1..<10 { let x = (CGFloat(i) * dx).rounded() + 0.5; grid.move(to: CGPoint(x: x, y: 0)); grid.addLine(to: CGPoint(x: x, y: h)) }
        for j in 1..<8 { let y = (CGFloat(j) * dy).rounded() + 0.5; grid.move(to: CGPoint(x: 0, y: y)); grid.addLine(to: CGPoint(x: w, y: y)) }
        ctx.stroke(grid, with: .color(Palette.grid), style: StrokeStyle(lineWidth: 1, dash: [2, 3]))
        var border = Path(CGRect(x: 0.5, y: 0.5, width: w - 1, height: h - 1))
        border.addPath(Path())
        ctx.stroke(border, with: .color(Palette.tick), lineWidth: 1)
        var ticks = Path()
        let cx = (w / 2).rounded() + 0.5, cy = (h / 2).rounded() + 0.5
        for k in 1..<50 { let x = CGFloat(k) * dx / 5; ticks.move(to: CGPoint(x: x, y: cy - 4)); ticks.addLine(to: CGPoint(x: x, y: cy + 4)) }
        for k in 1..<40 { let y = CGFloat(k) * dy / 5; ticks.move(to: CGPoint(x: cx - 4, y: y)); ticks.addLine(to: CGPoint(x: cx + 4, y: y)) }
        ticks.move(to: CGPoint(x: cx, y: 0)); ticks.addLine(to: CGPoint(x: cx, y: h))
        ticks.move(to: CGPoint(x: 0, y: cy)); ticks.addLine(to: CGPoint(x: w, y: cy))
        ctx.stroke(ticks, with: .color(Palette.tick.opacity(0.6)), lineWidth: 1)
    }
}
