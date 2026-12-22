import SwiftUI
import AppKit
import UniformTypeIdentifiers

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationDidFinishLaunching(_ notification: Notification) {
        // lets `swift run` (a bare executable, no .app bundle) behave like a normal app
        NSApp.setActivationPolicy(.regular)
        NSApp.activate(ignoringOtherApps: true)
        SnapshotHook.arm()
    }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }
}

/// Test hook: SCOPELET_SNAPSHOT=/path/file.png makes the app draw its main
/// window into that file after SCOPELET_SNAPSHOT_DELAY seconds (default 4), then quit.
enum SnapshotHook {
    static func arm() {
        let env = ProcessInfo.processInfo.environment
        guard let path = env["SCOPELET_SNAPSHOT"] else { return }
        let delay = Double(env["SCOPELET_SNAPSHOT_DELAY"] ?? "") ?? 4
        DispatchQueue.main.asyncAfter(deadline: .now() + delay) {
            if let win = NSApp.windows.first(where: { $0.isVisible && $0.contentView != nil }),
               let view = win.contentView,
               let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) {
                view.cacheDisplay(in: view.bounds, to: rep)
                if let png = rep.representation(using: .png, properties: [:]) {
                    try? png.write(to: URL(fileURLWithPath: path))
                }
            }
            NSApp.terminate(nil)
        }
    }
}

@main
enum Entry {
    static func main() {
        if CommandLine.arguments.contains("--selftest") { exit(SelfTest.run()) }
        ScopeletApp.main()
    }
}

struct ScopeletApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) var delegate
    @StateObject private var engine = ScopeEngine()

    var body: some Scene {
        Window("Scopelet", id: "main") {
            ContentView(engine: engine)
        }
        .commands {
            CommandGroup(replacing: .newItem) {}
            CommandGroup(after: .saveItem) {
                Button("Export Waveform as CSV…") { Exporter.saveCSV(engine) }
                    .keyboardShortcut("e", modifiers: .command)
                    .disabled(engine.frame == nil)
                Button("Save Screen as PNG…") { Exporter.savePNG(engine) }
                    .keyboardShortcut("s", modifiers: .command)
                    .disabled(engine.frame == nil)
            }
            CommandMenu("Scope") {
                Button(engine.running ? "Stop" : "Run") { engine.running ? engine.stop() : engine.run() }
                    .keyboardShortcut(" ", modifiers: [])
                    .disabled(!engine.connection.isOpen)
                Button("Single Capture") { engine.single() }
                    .keyboardShortcut("s", modifiers: [])
                    .disabled(!engine.connection.isOpen)
                Button("Force Trigger") { engine.forceTrigger() }
                    .keyboardShortcut("f", modifiers: [])
                    .disabled(!engine.running)
                Divider()
                Button("Connect to Scope") { engine.userConnect() }
                    .disabled(engine.connection.isOpen || engine.connection == .connecting)
                Button("Demo Mode (simulated scope)") { engine.startDemo() }
                Button("Disconnect") { engine.disconnect() }
                    .disabled(!engine.connection.isOpen)
            }
            CommandGroup(after: .windowArrangement) {
                OpenDiagnosticsButton()
            }
        }

        Window("Diagnostics", id: "diagnostics") {
            DiagnosticsView(engine: engine)
        }
        .defaultSize(width: 720, height: 520)
    }
}

struct OpenDiagnosticsButton: View {
    @Environment(\.openWindow) private var openWindow
    var body: some View {
        Button("Diagnostics") { openWindow(id: "diagnostics") }
            .keyboardShortcut("d", modifiers: [.command, .option])
    }
}

// MARK: - export

enum Exporter {
    static func saveCSV(_ engine: ScopeEngine) {
        guard let text = engine.csvText() else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.commaSeparatedText]
        panel.nameFieldStringValue = "waveform-\(stamp()).csv"
        if panel.runModal() == .OK, let url = panel.url {
            try? text.write(to: url, atomically: true, encoding: .utf8)
        }
    }

    @MainActor static func savePNG(_ engine: ScopeEngine) {
        let view = ScopeCanvas(frame: engine.frame, settings: engine.settings, display: engine.display)
            .frame(width: 1600, height: 1000)
            .background(Palette.screen)
        let renderer = ImageRenderer(content: view)
        renderer.scale = 1
        guard let cg = renderer.cgImage else { return }
        let rep = NSBitmapImageRep(cgImage: cg)
        guard let png = rep.representation(using: .png, properties: [:]) else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.png]
        panel.nameFieldStringValue = "scope-\(stamp()).png"
        if panel.runModal() == .OK, let url = panel.url { try? png.write(to: url) }
    }

    private static func stamp() -> String {
        let f = DateFormatter(); f.dateFormat = "yyyyMMdd-HHmmss"; return f.string(from: Date())
    }
}

// MARK: - diagnostics

struct DiagnosticsView: View {
    @ObservedObject var engine: ScopeEngine
    @State private var lines: [String] = []
    private let timer = Timer.publish(every: 1, on: .main, in: .common).autoconnect()

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            if let i = engine.info {
                Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 4) {
                    GridRow { Text("Device").bold(); Text("\(i.manufacturer) \(i.model)  (\(i.family) protocol family)") }
                    GridRow { Text("Protocol").bold(); Text("version \(i.proto), hardware \(i.hw), firmware \(i.sw)") }
                    if let u = i.uid { GridRow { Text("Unique ID").bold(); Text(u) } }
                    GridRow { Text("ADC").bold(); Text("\(i.bits) bit, \(i.depthK)K samples per channel") }
                    GridRow {
                        Text("Sample rates").bold()
                        Text(i.rates.map { ScopeEngine.fmtRate(Double($0)) }.joined(separator: ", "))
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
                .font(.system(size: 12))
            } else {
                Text("No scope connected.").foregroundStyle(.secondary)
            }
            HStack {
                Text("Protocol log").font(.headline)
                Spacer()
                Button("Copy log") {
                    NSPasteboard.general.clearContents()
                    NSPasteboard.general.setString(lines.joined(separator: "\n"), forType: .string)
                }
            }
            ScrollView {
                Text(lines.joined(separator: "\n"))
                    .font(.system(size: 11, design: .monospaced))
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(6)
            }
            .background(Color(nsColor: .textBackgroundColor))
            .border(Color.secondary.opacity(0.3))
            Text("If your scope does not work, copy this log and include it in a bug report.")
                .font(.caption).foregroundStyle(.secondary)
        }
        .padding(14)
        .onAppear { lines = engine.logLines() }
        .onReceive(timer) { _ in lines = engine.logLines() }
    }
}
