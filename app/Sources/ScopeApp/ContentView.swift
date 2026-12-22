import SwiftUI
import AppKit
import UniformTypeIdentifiers

struct ContentView: View {
    @ObservedObject var engine: ScopeEngine

    var body: some View {
        HStack(spacing: 0) {
            VStack(spacing: 0) {
                TopBar(engine: engine)
                WaveformView(engine: engine)
                    .overlay(alignment: .center) { EmptyScreenHint(engine: engine) }
                MeasurementBar(engine: engine)
            }
            .background(Palette.screen)
            Divider()
            ControlPanel(engine: engine)
                .frame(width: 286)
        }
        .frame(minWidth: 1000, minHeight: 640)
        .preferredColorScheme(.dark)
    }
}

// MARK: - top bar

struct TopBar: View {
    @ObservedObject var engine: ScopeEngine

    var body: some View {
        HStack(spacing: 14) {
            StateBadge(engine: engine)
            ForEach(0..<2, id: \.self) { c in
                if engine.display.enabled[c] {
                    HStack(spacing: 5) {
                        Text("CH\(c + 1)").bold()
                        Text(Fmt.vdiv(engine.settings.voltsPerDiv(c)) + "/div")
                        Text(engine.settings.ac[c] ? "AC" : "DC").opacity(0.7)
                        if engine.settings.probe[c] != 1 { Text("×\(engine.settings.probe[c])").opacity(0.7) }
                        if engine.display.auto[c] { Text("AUTO").font(.system(size: 10, weight: .bold, design: .monospaced)).opacity(0.8) }
                        if engine.frame?.clipped[c] == true {
                            Text("CLIP").font(.system(size: 10, weight: .heavy, design: .monospaced))
                                .padding(.horizontal, 4).padding(.vertical, 1)
                                .background(Color.red, in: RoundedRectangle(cornerRadius: 3))
                                .foregroundStyle(.white)
                                .help("The signal is bigger than the selected range: increase Volts/div")
                        }
                    }
                    .foregroundStyle(Palette.ch[c])
                    .fixedSize()
                }
            }
            Spacer(minLength: 8)
            Text(Fmt.time(tdivTable[engine.settings.tdivIndex]) + "/div").foregroundStyle(.white).fixedSize()
            if engine.display.hposDiv != 0 {
                Text("pos " + Fmt.time(engine.display.hposDiv * tdivTable[engine.settings.tdivIndex]))
                    .foregroundStyle(.white.opacity(0.55)).fixedSize()
            }
            Text(engine.acqText).foregroundStyle(.white.opacity(0.55)).lineLimit(1).truncationMode(.tail)
                .layoutPriority(-1)
            HStack(spacing: 4) {
                Image(systemName: engine.settings.trigEdge == .rise ? "arrow.up.right" :
                                  engine.settings.trigEdge == .fall ? "arrow.down.right" : "arrow.up.arrow.down")
                Text("CH\(engine.settings.trigSource + 1)  " + Fmt.volts(engine.settings.trigLevel))
            }
            .foregroundStyle(Palette.trigger)
            .fixedSize()
        }
        .font(.system(size: 12, weight: .medium, design: .monospaced))
        .padding(.horizontal, 12)
        .frame(height: 30)
        .background(Color.black.opacity(0.6))
    }
}

struct StateBadge: View {
    @ObservedObject var engine: ScopeEngine

    var body: some View {
        let (label, color) = state
        Text(label)
            .font(.system(size: 11, weight: .bold, design: .monospaced))
            .padding(.horizontal, 7).padding(.vertical, 2)
            .background(color.opacity(0.9), in: RoundedRectangle(cornerRadius: 4))
            .foregroundStyle(.black)
            .fixedSize()
    }

    private var state: (String, Color) {
        if !engine.connection.isOpen { return ("NO SCOPE", .gray) }
        if !engine.running { return ("STOP", Color(red: 0.95, green: 0.35, blue: 0.35)) }
        guard let f = engine.frame, !engine.waiting else { return ("WAIT", .orange) }
        if f.triggered { return ("TRIG'D", Color(red: 0.35, green: 0.85, blue: 0.45)) }
        return engine.settings.trigMode == .auto ? ("AUTO", .yellow) : ("WAIT", .orange)
    }
}

struct EmptyScreenHint: View {
    @ObservedObject var engine: ScopeEngine

    var body: some View {
        if engine.frame == nil {
            VStack(spacing: 12) {
                Image(systemName: engine.connection == .connecting ? "cable.connector" : "waveform.path.ecg")
                    .font(.system(size: 34))
                Text(engine.statusText.isEmpty ? "Waiting for data…" : engine.statusText)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 420)
                if !engine.connection.isOpen && engine.connection != .connecting {
                    HStack {
                        Button("Connect") { engine.userConnect() }
                        Button("Demo mode") { engine.startDemo() }
                    }
                }
            }
            .foregroundStyle(.white.opacity(0.75))
            .padding(24)
            .background(.black.opacity(0.55), in: RoundedRectangle(cornerRadius: 12))
        }
    }
}

// MARK: - measurements

struct MeasurementBar: View {
    @ObservedObject var engine: ScopeEngine
    private let names = ["Freq", "Vpp", "Max", "Min", "Mean", "RMS"]

    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: 18, verticalSpacing: 2) {
            GridRow {
                Text("")
                ForEach(names, id: \.self) { Text($0).foregroundStyle(.white.opacity(0.45)) }
            }
            .font(.system(size: 10, weight: .medium))
            ForEach(0..<2, id: \.self) { c in
                if engine.display.enabled[c] {
                    GridRow {
                        Text("CH\(c + 1)").bold().foregroundStyle(Palette.ch[c])
                        ForEach(values(c), id: \.0) { Text($0.1).foregroundStyle(.white.opacity(0.9)) }
                    }
                }
            }
        }
        .font(.system(size: 12, design: .monospaced))
        .lineLimit(1)
        .padding(.horizontal, 12).padding(.vertical, 6)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.black.opacity(0.6))
    }

    private func values(_ c: Int) -> [(Int, String)] {
        guard let m = engine.shownMeas?[c] else { return (0..<6).map { ($0, "--") } }
        let res = engine.settings.voltsPerDiv(c) / 100
        let v = [m.freq.map(Fmt.freq) ?? "--", Fmt.volts(m.vpp, res: res), Fmt.volts(m.vmax, res: res),
                 Fmt.volts(m.vmin, res: res), Fmt.volts(m.mean, res: res), Fmt.volts(m.rms, res: res)]
        return Array(v.enumerated())
    }
}

// MARK: - control panel

struct ControlPanel: View {
    @ObservedObject var engine: ScopeEngine

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 14) {
                connectionBox
                acquisitionButtons
                section("Horizontal") {
                    StepRow(label: "Time/div", value: Fmt.time(tdivTable[engine.settings.tdivIndex]),
                            canDown: engine.settings.tdivIndex > 0,
                            canUp: engine.settings.tdivIndex < (engine.info?.maxTdivIndex ?? tdivTable.count - 1),
                            down: { engine.settings.tdivIndex -= 1 }, up: { engine.settings.tdivIndex += 1 })
                    SliderRow(label: "Position", value: $engine.display.hposDiv, range: -5...5,
                              text: Fmt.time(engine.display.hposDiv * tdivTable[engine.settings.tdivIndex]))
                }
                ForEach(0..<2, id: \.self) { c in channelSection(c) }
                triggerSection
            }
            .padding(14)
        }
        .background(Color(nsColor: .windowBackgroundColor))
    }

    private var connectionBox: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Circle().fill(dotColor).frame(width: 9, height: 9)
                Text(connectionTitle).font(.headline).lineLimit(1)
                Spacer()
            }
            if !engine.statusText.isEmpty {
                Text(engine.statusText).font(.caption).foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            HStack {
                if engine.connection.isOpen {
                    Button("Disconnect") { engine.disconnect() }
                } else {
                    Button("Connect") { engine.userConnect() }.disabled(engine.connection == .connecting)
                }
                Button("Demo") { engine.startDemo() }
            }
            .controlSize(.small)
        }
    }

    private var dotColor: Color {
        switch engine.connection {
        case .connected: return .green
        case .demo: return .blue
        case .connecting: return .orange
        case .disconnected: return .gray
        }
    }

    private var connectionTitle: String {
        switch engine.connection {
        case .connected(let m): return m
        case .demo(let m): return "\(m) (demo)"
        case .connecting: return "Connecting…"
        case .disconnected: return "Not connected"
        }
    }

    private var acquisitionButtons: some View {
        HStack(spacing: 8) {
            Button {
                engine.running ? engine.stop() : engine.run()
            } label: {
                Label(engine.running ? "Stop" : "Run", systemImage: engine.running ? "stop.fill" : "play.fill")
                    .frame(maxWidth: .infinity)
            }
            .tint(engine.running ? .red : .green)
            Button { engine.single() } label: { Text("Single").frame(maxWidth: .infinity) }
            Button { engine.forceTrigger() } label: { Text("Force").frame(maxWidth: .infinity) }
                .disabled(!(engine.running && engine.settings.trigMode == .normal))
        }
        .buttonStyle(.borderedProminent)
        .controlSize(.large)
        .disabled(!engine.connection.isOpen)
    }

    private func channelSection(_ c: Int) -> some View {
        let color = Palette.ch[c]
        return VStack(alignment: .leading, spacing: 8) {
            HStack {
                Text("Channel \(c + 1)").font(.headline).foregroundStyle(color)
                Spacer()
                Toggle("Auto", isOn: Binding(get: { engine.display.auto[c] }, set: { engine.setAuto(c, $0) }))
                    .toggleStyle(.button).controlSize(.small)
                    .help("Set this channel's volts/div and position to fit the signal, and keep them fitting")
                Toggle("", isOn: $engine.display.enabled[c]).toggleStyle(.switch).labelsHidden().controlSize(.small)
            }
            StepRow(label: "Volts/div", value: Fmt.vdiv(engine.settings.voltsPerDiv(c)),
                    canDown: engine.settings.vdivIndex[c] > 0,
                    canUp: engine.settings.vdivIndex[c] < vdivTable.count - 1,
                    down: { engine.userSetVdiv(c, engine.settings.vdivIndex[c] - 1) },
                    up: { engine.userSetVdiv(c, engine.settings.vdivIndex[c] + 1) })
            HStack {
                Text("Probe").frame(width: 72, alignment: .leading)
                Picker("", selection: $engine.settings.probe[c]) {
                    Text("×1").tag(1); Text("×10").tag(10); Text("×100").tag(100)
                }
                .pickerStyle(.segmented).labelsHidden()
            }
            HStack {
                Text("Coupling").frame(width: 72, alignment: .leading)
                Picker("", selection: $engine.settings.ac[c]) {
                    Text("DC").tag(false); Text("AC").tag(true)
                }
                .pickerStyle(.segmented).labelsHidden()
                .disabled(engine.info.map { !$0.hasACDC } ?? false)
            }
            SliderRow(label: "Offset", value: Binding(get: { engine.display.offsetDiv[c] },
                                                      set: { engine.userSetOffset(c, $0) }), range: -4...4,
                      text: String(format: "%+.1f div", engine.display.offsetDiv[c]))
        }
        .opacity(engine.display.enabled[c] ? 1 : 0.55)
        .padding(10)
        .background(RoundedRectangle(cornerRadius: 8).stroke(color.opacity(0.45)))
    }

    private var triggerSection: some View {
        section("Trigger") {
            HStack {
                Text("Mode").frame(width: 72, alignment: .leading)
                Picker("", selection: $engine.settings.trigMode) {
                    Text("Auto").tag(TrigMode.auto); Text("Normal").tag(TrigMode.normal)
                }
                .pickerStyle(.segmented).labelsHidden()
            }
            HStack {
                Text("Source").frame(width: 72, alignment: .leading)
                Picker("", selection: Binding(get: { engine.settings.trigSource }, set: { engine.userSetSource($0) })) {
                    Text("CH1").tag(0); Text("CH2").tag(1)
                }
                .pickerStyle(.segmented).labelsHidden()
            }
            HStack {
                Text("Edge").frame(width: 72, alignment: .leading)
                Picker("", selection: $engine.settings.trigEdge) {
                    Image(systemName: "arrow.up.right").tag(TrigEdge.rise)
                    Image(systemName: "arrow.down.right").tag(TrigEdge.fall)
                    Image(systemName: "arrow.up.arrow.down").tag(TrigEdge.any)
                }
                .pickerStyle(.segmented).labelsHidden()
            }
            let src = engine.settings.trigSource
            let vdiv = engine.settings.voltsPerDiv(src)
            let off = engine.display.offsetDiv[src]
            SliderRow(label: "Level", value: Binding(get: { engine.settings.trigLevel },
                                                     set: { engine.userSetLevel(src, ($0 / (vdiv / 25)).rounded() * (vdiv / 25)) }),
                      range: ((-4 - off) * vdiv)...((4 - off) * vdiv),
                      text: Fmt.volts(engine.settings.trigLevel), commitOnRelease: true)
            Button("Set level to 50%") { engine.setLevelToMiddle(src) }
                .controlSize(.small)
                .disabled(engine.frame == nil)
            Text("Each channel keeps its own level (T1, T2 at the right edge); the trigger uses the source's, the filled marker.")
                .font(.caption2).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            Text("Tip: drag on the screen. Right edge moves a trigger level, left edge moves a trace, anywhere else shifts the trigger point.")
                .font(.caption2).foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private func section<Content: View>(_ title: String, @ViewBuilder _ content: () -> Content) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(title).font(.headline)
            content()
        }
        .padding(10)
        .background(RoundedRectangle(cornerRadius: 8).stroke(Color.secondary.opacity(0.3)))
    }
}

struct StepRow: View {
    let label: String
    let value: String
    let canDown: Bool
    let canUp: Bool
    let down: () -> Void
    let up: () -> Void

    var body: some View {
        HStack(spacing: 6) {
            Text(label).frame(width: 72, alignment: .leading)
            Button(action: down) { Image(systemName: "minus") }.disabled(!canDown)
            Text(value).font(.system(.body, design: .monospaced)).frame(maxWidth: .infinity)
            Button(action: up) { Image(systemName: "plus") }.disabled(!canUp)
        }
        .controlSize(.small)
    }
}

struct SliderRow: View {
    let label: String
    @Binding var value: Double
    let range: ClosedRange<Double>
    let text: String
    var commitOnRelease = false
    @State private var editing: Double? = nil

    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack {
                Text(label)
                Spacer()
                Text(commitOnRelease && editing != nil ? Fmt.volts(editing!) : text)
                    .font(.system(.caption, design: .monospaced)).foregroundStyle(.secondary)
                Button { value = min(range.upperBound, max(range.lowerBound, 0)) } label: {
                    Image(systemName: "arrow.counterclockwise")
                }
                .buttonStyle(.borderless).controlSize(.mini).help("Reset to zero")
            }
            if commitOnRelease {
                Slider(value: Binding(get: { editing ?? value }, set: { editing = $0 }), in: range) { isEditing in
                    if !isEditing, let e = editing { value = e; editing = nil }
                }
            } else {
                Slider(value: $value, in: range)
            }
        }
    }
}
