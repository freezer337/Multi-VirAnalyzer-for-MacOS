import Foundation
import CIsds

// MARK: - Value types shared with the UI

struct DeviceInfo {
    var manufacturer: String
    var model: String
    var proto: Int
    var hw: Int
    var sw: Int
    var rates: [UInt32]
    var bits: Int
    var depthK: Int
    var family: String
    var hasACDC: Bool
    var uid: String?
    var hwTrigger: Bool         // false: the scope free-runs and triggering is done here
    var maxTdivIndex: Int       // slowest time/div the record length can fill
}

struct Measurements {
    var vmax = 0.0, vmin = 0.0, vpp = 0.0, mean = 0.0, rms = 0.0
    var freq: Double? = nil
}

struct Frame {
    var ch: [[Double]]          // full record, volts at the probe tip
    var sampleRate: Double
    var center: Int             // trigger sample (drawn at the trigger position)
    var window: Int             // samples spanning 10 divisions
    var triggered: Bool
    var meas: [Measurements]
    var clipped: [Bool]         // input saturated somewhere on screen
    var lsb: [Double] = [0, 0]  // volts per ADC step
    var captured = DeviceSettings()   // the settings the scope had for this record
    var recLo: [Double] = [0, 0]      // lowest volts in the whole record, per channel
    var recHi: [Double] = [0, 0]      // highest volts in the whole record
    var recClipped = [false, false]   // input saturated anywhere in the record
}

/// Calms the measurement readout. It shows the average of the frames of the last
/// `interval` seconds, and keeps a shown value until that average moves by a
/// whole step of the display's rounding, so the last digit does not flicker
/// between two values.
struct MeasSmoother {
    var interval = 0.3
    private var acc: [[Measurements]] = [[], []]
    private var lastPublish = Date.distantPast
    private var fresh = true
    private(set) var shown: [Measurements]? = nil

    /// Start over (the settings changed): the next frame is shown at once.
    mutating func reset() { acc = [[], []]; lastPublish = .distantPast; fresh = true }

    /// Add one frame's measurements; `res` is the display step per channel in volts.
    /// Returns true when `shown` changed.
    mutating func add(_ m: [Measurements], res: [Double], now: Date = Date()) -> Bool {
        for c in 0..<min(2, m.count) { acc[c].append(m[c]) }
        guard now.timeIntervalSince(lastPublish) >= interval else { return false }
        lastPublish = now
        var out: [Measurements] = []
        for c in 0..<2 {
            let a = acc[c]
            guard !a.isEmpty else { out.append(shown?[c] ?? Measurements()); continue }
            let n = Double(a.count)
            var avg = Measurements()
            avg.vmax = a.reduce(0) { $0 + $1.vmax } / n
            avg.vmin = a.reduce(0) { $0 + $1.vmin } / n
            avg.vpp = a.reduce(0) { $0 + $1.vpp } / n
            avg.mean = a.reduce(0) { $0 + $1.mean } / n
            avg.rms = a.reduce(0) { $0 + $1.rms } / n
            let fs = a.compactMap { $0.freq }
            avg.freq = fs.count * 2 >= a.count && !fs.isEmpty ? fs.reduce(0, +) / Double(fs.count) : nil
            if !fresh, let old = shown?[c] {
                let r = c < res.count ? res[c] : 0
                func hold(_ new: Double, _ was: Double) -> Double { abs(new - was) < r ? was : new }
                avg.vmax = hold(avg.vmax, old.vmax)
                avg.vmin = hold(avg.vmin, old.vmin)
                avg.vpp = hold(avg.vpp, old.vpp)
                avg.mean = hold(avg.mean, old.mean)
                avg.rms = hold(avg.rms, old.rms)
                if let f = avg.freq, let was = old.freq, abs(f - was) < Fmt.freqStep(was) { avg.freq = was }
            }
            out.append(avg)
        }
        acc = [[], []]
        fresh = false
        shown = out
        return true
    }
}

enum TrigMode: Int, CaseIterable, Identifiable { case auto = 0, normal = 1; var id: Int { rawValue } }
enum TrigEdge: UInt32, CaseIterable, Identifiable { case rise = 1, fall = 2, any = 4; var id: UInt32 { rawValue } }

let vdivTable: [Double] = [0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5]
let tdivTable: [Double] = [1e-6, 2e-6, 5e-6, 1e-5, 2e-5, 5e-5, 1e-4, 2e-4, 5e-4,
                           1e-3, 2e-3, 5e-3, 1e-2, 2e-2, 5e-2, 0.1, 0.2, 0.5]

/// Settings that are sent to the device. Changing them re-programs the scope.
struct DeviceSettings: Equatable {
    var vdivIndex = [6, 6]      // 1 V/div (before the probe factor)
    var probe = [1, 1]
    var ac = [false, false]
    var tdivIndex = 9           // 1 ms/div
    var trigMode = TrigMode.auto
    var trigEdge = TrigEdge.rise
    var trigSource = 0
    var trigLevels = [0.0, 0.0] // each channel's trigger level, volts at the probe tip

    /// The trigger level in use: the trigger source's.
    var trigLevel: Double {
        get { trigLevels[trigSource] }
        set { trigLevels[trigSource] = newValue }
    }

    func voltsPerDiv(_ c: Int) -> Double { vdivTable[vdivIndex[c]] * Double(probe[c]) }
}

/// Display-only settings: never touch the device.
struct DisplaySettings: Equatable {
    var enabled = [true, true]
    var auto = [false, false]   // channel Auto: volts/div and position follow the signal
    var offsetDiv = [1.5, -2.5]
    var hposDiv = 0.0           // trigger point shift, divisions (+ = right)
}

// MARK: - log bridge (C callback -> Swift)

final class LogSink: @unchecked Sendable {
    static let shared = LogSink()
    private let lock = NSLock()
    private var lines: [String] = []
    func add(_ s: String) {
        let stamp = Self.fmt.string(from: Date())
        lock.lock(); lines.append("\(stamp)  \(s)"); if lines.count > 600 { lines.removeFirst(lines.count - 600) }; lock.unlock()
    }
    func snapshot() -> [String] { lock.lock(); defer { lock.unlock() }; return lines }
    private static let fmt: DateFormatter = { let f = DateFormatter(); f.dateFormat = "HH:mm:ss.SSS"; return f }()
}

private func isdsLog(_ user: UnsafeMutableRawPointer?, _ msg: UnsafePointer<CChar>?) {
    guard let msg else { return }
    LogSink.shared.add(String(cString: msg))
}

// MARK: - Engine

/// Owns the device. All C calls that talk to the scope run on one serial queue;
/// the only calls made from the main thread are isds_cancel and
/// isds_force_trigger, which are safe while a capture is in progress.
final class ScopeEngine: ObservableObject, @unchecked Sendable {
    enum Connection: Equatable {
        case disconnected, connecting, connected(String), demo(String)
        var isOpen: Bool {
            switch self { case .connected, .demo: return true; default: return false }
        }
    }

    @Published private(set) var connection: Connection = .disconnected
    @Published private(set) var info: DeviceInfo?
    @Published private(set) var running = false
    @Published private(set) var frame: Frame?
    @Published private(set) var statusText = "Looking for an Instrustar scope…"
    @Published private(set) var acqText = ""
    @Published private(set) var fps = 0.0
    @Published private(set) var waiting = false     // armed in Normal/Single and no trigger yet
    @Published private(set) var shownMeas: [Measurements]?  // the readout: averaged and steadied
    private(set) var frameSeq = 0                   // main thread: completed captures
    private var smoother = MeasSmoother()
    private var autoFresh = [false, false]          // main: Auto just switched on for this channel
    /// main: what channel Auto has seen of each channel lately, one entry per record
    private struct Seen { var t: Date; var lo: Double; var hi: Double; var dur: Double }
    private var autoSeen: [[Seen]] = [[], []]
    private var autoSeenKey = [(probe: 0, ac: false), (probe: 0, ac: false)]
    private var sourcePinned = false                // main: the user picked the trigger source
    private var idleSourceFrames = 0                // main: frames with a silent trigger source
    @Published var display = DisplaySettings()
    @Published var settings = DeviceSettings() {
        didSet {
            // never ask for a time base the connected scope cannot fill
            if let m = info?.maxTdivIndex, settings.tdivIndex > m { settings.tdivIndex = m }
            if settings.vdivIndex != oldValue.vdivIndex || settings.probe != oldValue.probe ||
               settings.ac != oldValue.ac || settings.tdivIndex != oldValue.tdivIndex { smoother.reset() }
            if settings != oldValue { settingsChanged(old: oldValue) }
        }
    }

    private let q = DispatchQueue(label: "isds.device", qos: .userInitiated)

    // device pointer: read anywhere under `devLock`, opened/closed only on q
    private let devLock = NSLock()
    private var _dev: OpaquePointer?
    private var dev: OpaquePointer? { devLock.lock(); defer { devLock.unlock() }; return _dev }
    private func withDev(_ body: (OpaquePointer) -> Void) {
        devLock.lock(); defer { devLock.unlock() }
        if let d = _dev { body(d) }
    }
    private func closeDev() {           // q only
        devLock.lock(); let d = _dev; _dev = nil; devLock.unlock()
        if let d { isds_close(d) }
    }

    // run state shared between main and q, guarded by runLock
    private let runLock = NSLock()
    private var wantRun = false
    private var singleArmed = false     // a Single is waiting for its frame
    private var forceNext = false       // Force pressed: show the next record even if untriggered
    private var shadow = DeviceSettings()
    private var generation = 0          // bumps on every connect/disconnect

    // q-only state
    private var applied: DeviceSettings?
    private var appliedDevMode: Int32 = -1
    private var plan = (rate: UInt32(0), samples: UInt32(0), window: 0)
    private var trigSpan = 0.0          // queue: record time past the screen that holds a trigger edge (s)
    private var envLo: [Double] = [], envHi: [Double] = []   // queue: the trigger source's range lately
    private var envSource = -1
    private var lastTrigShown = Date.distantPast   // queue: when a triggered frame last went out
    private var heldRecords = 0                    // records the Auto hold kept off screen (for the log)
    private var swTrigger = false       // scope has no hardware trigger (e.g. ISDS205B)

    private var timer: Timer?
    private var waitCheckSeq = -1       // main: frameSeq a WAIT check is pending for
    private var autoConnect = true     // reconnect when a scope is plugged in
    private var handshakeFailures = 0
    private var captures = 0
    private var fpsStart = Date()

    init(autoStart: Bool = true) {
        timer = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { [weak self] _ in self?.tick() }
        guard autoStart else { return }
        if let setup = ProcessInfo.processInfo.environment["SCOPELET_SETUP"] { applyTestSetup(setup) }
        let demo = CommandLine.arguments.contains("--demo") || ProcessInfo.processInfo.environment["SCOPELET_DEMO"] == "1"
        DispatchQueue.main.async { demo ? self.startDemo() : self.connect() }
    }

    /// Test hook used by the screenshot checks, e.g. "tdiv=3,vdiv1=4,mode=normal,edge=fall,level=1,src=2,hpos=2"
    private func applyTestSetup(_ spec: String) {
        var s = settings
        for item in spec.split(separator: ",") {
            let kv = item.split(separator: "=", maxSplits: 1).map(String.init)
            guard kv.count == 2 else { continue }
            let v = kv[1]
            switch kv[0] {
            case "tdiv": s.tdivIndex = min(tdivTable.count - 1, max(0, Int(v) ?? s.tdivIndex))
            case "vdiv1": s.vdivIndex[0] = min(vdivTable.count - 1, max(0, Int(v) ?? 6))
            case "vdiv2": s.vdivIndex[1] = min(vdivTable.count - 1, max(0, Int(v) ?? 6))
            case "probe1": s.probe[0] = Int(v) ?? 1
            case "probe2": s.probe[1] = Int(v) ?? 1
            case "ac1": s.ac[0] = v == "1"
            case "ac2": s.ac[1] = v == "1"
            case "mode": s.trigMode = v == "normal" ? .normal : .auto
            case "edge": s.trigEdge = v == "fall" ? .fall : v == "any" ? .any : .rise
            case "level": s.trigLevels = [Double(v) ?? 0, Double(v) ?? 0]
            case "level1": s.trigLevels[0] = Double(v) ?? 0
            case "level2": s.trigLevels[1] = Double(v) ?? 0
            case "src": s.trigSource = v == "2" ? 1 : 0
            case "hpos": display.hposDiv = Double(v) ?? 0
            case "off1": display.offsetDiv[0] = Double(v) ?? 0
            case "off2": display.offsetDiv[1] = Double(v) ?? 0
            case "auto1": setAuto(0, v == "1")
            case "auto2": setAuto(1, v == "1")
            default: break
            }
        }
        settings = s
        shadow = s
    }

    // MARK: connection

    func connect() {
        guard connection == .disconnected else { return }
        autoConnect = true
        open(demo: false)
    }

    /// Connect button: also forgets earlier handshake failures.
    func userConnect() {
        handshakeFailures = 0
        connect()
    }

    /// The demo scope. "ISDS205B(1.1)" is a replica of a real ISDS205B (no
    /// hardware trigger); other model names get the generic simulator, whose
    /// scope triggers in hardware like the ISDS210/220.
    static let demoModel = "ISDS205B(1.1)"
    private var demoModel = ScopeEngine.demoModel

    func startDemo(model: String = ScopeEngine.demoModel) {
        closeIfOpen()
        autoConnect = false
        demoModel = model
        open(demo: true)
    }

    func disconnect() {
        autoConnect = false     // until the user presses Connect again
        closeIfOpen()
        statusText = "Disconnected"
    }

    private func closeIfOpen() {
        runLock.lock(); wantRun = false; singleArmed = false; generation += 1; runLock.unlock()
        withDev { isds_cancel($0) }
        running = false
        waiting = false
        connection = .disconnected
        info = nil
        frame = nil
        shownMeas = nil
        smoother.reset()
        q.async { [weak self] in self?.closeDev() }
    }

    private func open(demo: Bool) {
        connection = .connecting
        runLock.lock(); let gen = generation; runLock.unlock()
        let model = demoModel
        q.async { [weak self] in self?.openOnQueue(demo: demo, model: model, gen: gen) }
    }

    private func openOnQueue(demo: Bool, model: String, gen: Int) {
        var tr = isds_transport_t()
        var err = [CChar](repeating: 0, count: 256)
        let r: Int32 = demo ? isds_sim_open(&tr, model) : isds_usb_open(&tr, &err, Int32(err.count))
        if r < 0 {
            let msg = String(cString: err)
            DispatchQueue.main.async {
                self.connection = .disconnected
                if demo { self.statusText = "Demo device failed to start" }
                else if r == ISDS_ERR_NODEV { self.statusText = "No scope found. Plug it in, or use Demo mode." }
                else { self.statusText = "USB: \(msg)" }
            }
            return
        }
        var d: OpaquePointer?
        let rr = isds_open(&d, tr, isdsLog, nil)
        guard rr == 0, let d else {
            let e = String(cString: isds_strerror(rr))
            DispatchQueue.main.async {
                self.connection = .disconnected
                // a scope that was just plugged in may still be starting up: retry a few times
                self.handshakeFailures += 1
                if self.handshakeFailures >= 3 {
                    self.autoConnect = false
                    self.statusText = "Handshake failed (\(e)). Unplug the scope, plug it back in, then press Connect."
                } else {
                    self.statusText = "Scope found, retrying the handshake…"
                }
            }
            return
        }
        runLock.lock(); let stale = gen != generation; runLock.unlock()
        if stale { isds_close(d); return }
        devLock.lock(); _dev = d; devLock.unlock()
        DispatchQueue.main.async { self.handshakeFailures = 0 }
        applied = nil
        appliedDevMode = -1
        let inf = Self.readInfo(d)
        swTrigger = !inf.hwTrigger
        DispatchQueue.main.async {
            self.info = inf
            if self.settings.tdivIndex > inf.maxTdivIndex { self.settings.tdivIndex = inf.maxTdivIndex }
            self.connection = demo ? .demo(inf.model) : .connected(inf.model)
            self.statusText = demo ? "Demo: simulated \(inf.model), 1 kHz sine on CH1, 2 kHz square on CH2"
                                   : "Connected to \(inf.model)"
            self.run()
        }
    }

    private static func readInfo(_ d: OpaquePointer) -> DeviceInfo {
        let p = isds_get_info(d)!.pointee
        func str<T>(_ t: T) -> String {
            withUnsafeBytes(of: t) { raw in String(decoding: raw.prefix { $0 != 0 }, as: UTF8.self) }
        }
        var rates: [UInt32] = []
        withUnsafeBytes(of: p.rates) { raw in
            let arr = raw.bindMemory(to: UInt32.self)
            for i in 0..<Int(p.nrates) { rates.append(arr[i]) }
        }
        let fam = ["ISDS205", "ISDS210", "ISDS220", "ISDS2062", "CARD"][Int(isds_family(d).rawValue)]
        // slowest time/div whose 10 divisions fit in one record at the slowest rate
        let usable = Double(isds_max_samples(d) - (isds_family(d) == ISDS_FAMILY_205 ? 2052 : 0))
        let slowest = Double(rates.filter { $0 > 0 }.min() ?? 1)
        let maxT = tdivTable.lastIndex { $0 * 10 * slowest <= usable * 1.0001 } ?? 0
        return DeviceInfo(manufacturer: str(p.manufacturer), model: str(p.model), proto: Int(p.proto),
                          hw: Int(p.hw_ver), sw: Int(p.sw_ver), rates: rates, bits: Int(p.bits),
                          depthK: Int(p.depth_k), family: fam, hasACDC: p.acdc != 0,
                          uid: p.has_uid != 0 ? String(format: "%08X-%08X", p.uid0, p.uid1) : nil,
                          hwTrigger: p.trig_sources != 0, maxTdivIndex: maxT)
    }

    // MARK: acquisition control (main thread)

    func run() {
        guard connection.isOpen, !running else { return }
        runLock.lock(); wantRun = true; singleArmed = false; forceNext = false; runLock.unlock()
        running = true
        loop()
    }

    func single() {
        guard connection.isOpen else { return }
        runLock.lock(); wantRun = false; singleArmed = true; forceNext = false; runLock.unlock()
        withDev { isds_cancel($0) }
        running = true
        q.async { [weak self] in self?.captureOnQueue(single: true) }
    }

    func stop() {
        runLock.lock(); wantRun = false; singleArmed = false; runLock.unlock()
        withDev { isds_cancel($0) }
        running = false
        waiting = false
    }

    func forceTrigger() {
        runLock.lock(); forceNext = true; runLock.unlock()
        withDev { _ = isds_force_trigger($0) }
    }

    private func loop() {
        q.async { [weak self] in
            guard let self else { return }
            self.runLock.lock(); let go = self.wantRun; self.runLock.unlock()
            guard go else { return }
            self.captureOnQueue(single: false)
            self.loop()
        }
    }

    private func settingsChanged(old: DeviceSettings) {
        runLock.lock(); shadow = settings; runLock.unlock()
        // a capture waiting for a hardware trigger would hold back the new settings:
        // interrupt it (a free-running scope finishes its record within a second)
        if running && (old.trigMode == .normal || settings.trigMode == .normal) && (info?.hwTrigger ?? true) {
            withDev { isds_cancel($0) }
        }
        if !running && connection.isOpen {
            q.async { [weak self] in self?.applyOnQueue(single: false) }
        }
    }

    private func tick() {
        if connection == .disconnected && autoConnect {
            // look for a scope quietly; only start connecting once one is there
            q.async { [weak self] in
                guard isds_usb_present() != 0 else { return }
                DispatchQueue.main.async { if self?.autoConnect == true { self?.connect() } }
            }
        }
        // keep-alive, like the vendor software (once a second, also while capturing)
        if connection.isOpen { withDev { _ = isds_heartbeat_send($0) } }
        let dt = Date().timeIntervalSince(fpsStart)
        if dt >= 1 { fps = Double(captures) / dt; captures = 0; fpsStart = Date() }
    }

    // MARK: device queue

    /// Pick a sample rate and record length for the requested time/div.
    private func makePlan(_ s: DeviceSettings, d: OpaquePointer) -> (UInt32, UInt32, Int) {
        let info = isds_get_info(d)!.pointee
        var rates: [UInt32] = []
        withUnsafeBytes(of: info.rates) { raw in
            let arr = raw.bindMemory(to: UInt32.self)
            for i in 0..<Int(info.nrates) where arr[i] > 0 { rates.append(arr[i]) }
        }
        let p = Self.plan(windowT: tdivTable[s.tdivIndex] * 10, rates: rates,
                          fam205: isds_family(d) == ISDS_FAMILY_205,
                          maxN: isds_max_samples(d), minN: isds_min_samples(d),
                          trigSpan: swTrigger ? trigSpan : 0)
        return (p.rate, p.samples, p.window)
    }

    /// Sample rate, record length and screen window (samples) for a screen of
    /// `windowT` seconds. A record holds the screen plus as much again, or plus
    /// `trigSpan` seconds if that is more: a scope that triggers in software
    /// (the ISDS205) has to find a trigger edge inside the record, so the record
    /// must reach past at least one edge. The fastest rate whose record fits is
    /// used, but never one that leaves fewer than 150 samples on screen.
    static func plan(windowT: Double, rates: [UInt32], fam205: Bool, maxN: UInt32, minN: UInt32,
                     trigSpan: Double = 0) -> (rate: UInt32, samples: UInt32, window: Int) {
        let sorted = rates.filter { $0 > 0 }.sorted(by: >)
        guard !sorted.isEmpty else { return (1, minN, 10) }
        let guardS: UInt32 = fam205 ? 2052 : 0        // ISDS205 drops 2052 guard samples
        let usable = Double(maxN - min(maxN, guardS))
        let floorRate = sorted.last { windowT * Double($0) >= 150 } ?? sorted[0]
        var rate = floorRate
        for r in sorted where r >= floorRate {
            // the ISDS205 returns a fixed 1020 samples at 48 MSa/s
            let room = (fam205 && r >= 48_000_000) ? 1020.0 : usable
            let win = windowT * Double(r)
            if win + max(win, trigSpan * Double(r)) <= room { rate = r; break }
        }
        var window = max(10, Int((windowT * Double(rate)).rounded()))
        if fam205 && rate >= 48_000_000 { window = min(window, 1020) }   // fixed 1020 at 48 MHz
        let extra = max(Double(window), trigSpan * Double(rate))
        var need = UInt32(min(Double(maxN), Double(window) + extra + Double(guardS)))
        need = max(need, minN)
        var n: UInt32
        if fam205 {
            // the ISDS205 streams while it records, so a capture takes as long as
            // its record: keep it short. Any multiple of 4096 samples is accepted.
            n = (need + 4095) / 4096 * 4096
        } else {
            n = 1024
            while n < need { n *= 2 }
        }
        return (rate, min(n, maxN), window)
    }

    /// Software trigger: a new plan when what the trigger needs has changed.
    private func refreshPlan(_ s: DeviceSettings, d: OpaquePointer) {
        let p = makePlan(s, d: d)
        guard p.0 != plan.rate || p.1 != plan.samples || p.2 != plan.window else { return }
        if p.0 != plan.rate { isds_set_samplerate(d, p.0) }
        plan = (p.0, p.1, p.2)
        let text = Self.fmtRate(Double(p.0)) + " · " + Self.fmtCount(Int(p.1))
        DispatchQueue.main.async { self.acqText = text }
    }

    /// Software trigger: learn how much signal past the screen a record needs to
    /// hold a trigger edge. With two or more edges in the record, 1.25 times the
    /// longest gap between them (growing at once, shrinking by half). Without an
    /// edge on screen, twice as much as now, but only while the signal's range
    /// lately spans the level: a longer record cannot find a level it never crosses.
    private func learnTrigSpan(_ scan: TriggerScan, found: Bool, n: Int, window: Int, rate: Double,
                               s: DeviceSettings, waiting: Bool) {
        if envSource != s.trigSource { envLo = []; envHi = []; envSource = s.trigSource }
        envLo.append(scan.mn); envHi.append(scan.mx)
        if envLo.count > 30 { envLo.removeFirst(); envHi.removeFirst() }
        let cap = waiting ? 2.0 : 0.1            // Auto mode keeps 10 screens a second
        let xs = scan.crossings
        if xs.count >= 2 {
            var gap = 0
            for k in 1..<xs.count { gap = max(gap, xs[k] - xs[k - 1]) }
            let want = min(cap, 1.25 * Double(gap) / rate)
            trigSpan = want >= trigSpan ? want : max(want, trigSpan * 0.5)
        } else if !found {
            let crossesAtTimes = (envLo.min() ?? 0) < s.trigLevel && (envHi.max() ?? 0) > s.trigLevel
            if crossesAtTimes {
                trigSpan = min(cap, max(trigSpan, Double(max(0, n - window)) / rate) * 2)
            }
        }
    }

    private func applyOnQueue(single: Bool) {
        guard let d = dev else { return }
        runLock.lock(); let s = shadow; runLock.unlock()
        if applied == nil { trigSpan = 0; envLo = []; envHi = []; envSource = -1 }
        let p = makePlan(s, d: d)
        let prev = applied
        if prev == nil || p.0 != plan.rate { isds_set_samplerate(d, p.0) }
        for c in 0..<2 {
            let probeChanged = prev == nil || prev!.probe[c] != s.probe[c]
            if probeChanged { isds_set_probe(d, Int32(c), Int32(s.probe[c])) }
            if probeChanged || prev!.vdivIndex[c] != s.vdivIndex[c] {
                // ask for +/- 4 divisions (the screen height) at the probe tip
                let mv = Int32((s.voltsPerDiv(c) * 4 * 1000).rounded())
                isds_set_range_mv(d, Int32(c), -mv, mv)
            }
            if prev == nil || prev!.ac[c] != s.ac[c] { isds_set_coupling(d, Int32(c), s.ac[c] ? 1 : 0) }
        }
        let devMode: Int32 = single ? Int32(ISDS_TRIG_SINGLE) : Int32(s.trigMode.rawValue)
        if devMode != appliedDevMode { isds_set_trigger_mode(d, devMode); appliedDevMode = devMode }
        if prev == nil || prev!.trigEdge != s.trigEdge { isds_set_trigger_style(d, s.trigEdge.rawValue) }
        if prev == nil || prev!.trigSource != s.trigSource { isds_set_trigger_source(d, Int32(s.trigSource)) }
        let rangeChanged = prev == nil || prev!.vdivIndex != s.vdivIndex || prev!.probe != s.probe
        if prev == nil || prev!.trigLevel != s.trigLevel || prev!.trigSource != s.trigSource || rangeChanged {
            isds_set_trigger_level(d, s.trigLevel)
        }
        plan = (p.0, p.1, p.2)
        applied = s
        let text = Self.fmtRate(Double(p.0)) + " · " + Self.fmtCount(Int(p.1))
        DispatchQueue.main.async { self.acqText = text }
    }

    private func captureOnQueue(single: Bool) {
        guard let d = dev else { return }
        // forget a cancel that was meant for an earlier capture
        runLock.lock()
        let s = shadow
        let gen = generation
        if (!single && !wantRun) || (single && !singleArmed) { runLock.unlock(); return }
        isds_clear_cancel(d)
        runLock.unlock()

        if applied != s || (single ? Int32(ISDS_TRIG_SINGLE) : Int32(s.trigMode.rawValue)) != appliedDevMode {
            applyOnQueue(single: single)
        }
        if swTrigger { refreshPlan(s, d: d) }
        let recordMs = Int(Double(plan.samples) / Double(max(plan.rate, 1)) * 1000)
        if s.trigMode == .normal || single {
            // show WAIT if no trigger arrives soon after arming (once per displayed frame)
            DispatchQueue.main.async {
                let seq = self.frameSeq
                guard self.waitCheckSeq != seq else { return }
                self.waitCheckSeq = seq
                DispatchQueue.main.asyncAfter(deadline: .now() + .milliseconds(recordMs + 300)) {
                    if self.frameSeq == seq && self.running { self.waiting = true }
                    if self.waitCheckSeq == seq { self.waitCheckSeq = -1 }
                }
            }
        }
        let timeout: Int32 = (s.trigMode == .auto && !single) ? Int32(recordMs + 3000) : -1
        var cap = isds_capture_t()
        let capturedWith = applied ?? s
        let r = isds_capture(d, plan.samples, timeout, &cap)
        if r == ISDS_ERR_CANCEL {
            if single {
                // Stop ends a Single; a settings change only interrupts it: re-arm
                runLock.lock(); let rearm = singleArmed && gen == generation; runLock.unlock()
                if rearm { rearmSingle() }
            }
            return
        }
        if r < 0 {
            let msg = String(cString: isds_strerror(r))
            if r == ISDS_ERR_NODEV || r == ISDS_ERR_IO {
                closeDev()
                DispatchQueue.main.async {
                    self.runLock.lock(); self.wantRun = false; self.runLock.unlock()
                    self.running = false
                    self.connection = .disconnected
                    self.info = nil
                    self.statusText = "Scope disconnected (\(msg))"
                }
            } else {
                DispatchQueue.main.async { self.statusText = "Capture problem: \(msg)" }
            }
            return
        }
        defer { isds_capture_free(&cap) }
        let n = Int(cap.n)
        var chs: [[Double]] = []
        for c in 0..<2 {
            if let p = isds_capture_volts(&cap, Int32(c)) { chs.append(Array(UnsafeBufferPointer(start: p, count: n))) }
            else { chs.append([Double](repeating: 0, count: n)) }
        }
        let rate = Double(cap.sample_rate)
        let window = min(plan.window, n)
        var center = n / 2
        var triggered = false
        if cap.trig_index >= 0 && Int(cap.trig_index) < n { center = Int(cap.trig_index) }
        runLock.lock(); let forced = forceNext; forceNext = false; runLock.unlock()
        let scan = Self.scanTrigger(chs[s.trigSource], level: s.trigLevel, edge: s.trigEdge)
        let found = Self.pickTrigger(scan.crossings, n: n, near: center, margin: window / 2)
        if swTrigger {
            learnTrigSpan(scan, found: found != nil, n: n, window: window, rate: rate, s: s,
                          waiting: s.trigMode == .normal || single)
        }
        if let t = found {
            center = t; triggered = true
        } else if s.trigMode == .normal || single {
            if swTrigger && !forced {
                // the scope free-runs: a record without a crossing is not shown in
                // Normal / Single, the next one is taken instead
                if single {
                    runLock.lock(); let again = singleArmed && gen == generation; runLock.unlock()
                    if again { rearmSingle() }
                }
                return
            }
            triggered = cap.trig_info != 0
        } else if swTrigger {
            // Auto mode works like a scope's auto trigger: an untriggered record is shown
            // only when no trigger has come for a while (0.2 s and one record), so a
            // record that missed the edge does not make the trace jump
            let hold = 0.2 + Double(n) / max(rate, 1)
            if Date().timeIntervalSince(lastTrigShown) < hold {
                runLock.lock(); heldRecords += 1; runLock.unlock()
                return
            }
        }
        if triggered { lastTrigShown = Date() }
        let lo = max(0, min(n - window, center - window / 2))
        let meas = (0..<2).map { Self.measure(chs[$0][lo..<(lo + window)], rate: rate,
                                              lsb: isds_capture_lsb(&cap, Int32($0))) }
        let clipped = (0..<2).map { isds_capture_clipped(&cap, Int32($0), UInt32(lo), UInt32(window)) != 0 }
        let lsbs = (0..<2).map { isds_capture_lsb(&cap, Int32($0)) }
        var recLo = [0.0, 0.0], recHi = [0.0, 0.0]
        for c in 0..<2 where n > 0 {
            var a = chs[c][0], b = chs[c][0]
            for x in chs[c] { if x < a { a = x } else if x > b { b = x } }
            recLo[c] = a; recHi[c] = b
        }
        let recClipped = (0..<2).map { isds_capture_clipped(&cap, Int32($0), 0, UInt32(n)) != 0 }
        let f = Frame(ch: chs, sampleRate: rate, center: center, window: window, triggered: triggered,
                      meas: meas, clipped: clipped, lsb: lsbs, captured: capturedWith,
                      recLo: recLo, recHi: recHi, recClipped: recClipped)
        DispatchQueue.main.async {
            self.runLock.lock(); let still = gen == self.generation; self.runLock.unlock()
            guard still else { return }
            if single {
                self.runLock.lock(); let armed = self.singleArmed; self.singleArmed = false; self.runLock.unlock()
                guard armed else { return }        // stopped while this record was on its way
                self.running = false
            }
            self.frame = f
            self.frameSeq += 1
            self.frameArrived(f)
            self.waiting = false
            self.captures += 1
            if self.statusText.hasPrefix("Capture problem") { self.statusText = "" }
        }
    }

    private func rearmSingle() {
        q.async { [weak self] in self?.captureOnQueue(single: true) }
    }

    // MARK: readout and channel Auto (main thread)

    /// Switch a channel's Auto on or off (the Auto button).
    func setAuto(_ c: Int, _ on: Bool) {
        display.auto[c] = on
        autoFresh[c] = on
        if on { sourcePinned = false; autoSeen[c] = [] }
    }

    /// Trigger source picked by hand: Auto leaves it alone until an Auto is switched on again.
    func userSetSource(_ c: Int) {
        sourcePinned = true
        settings.trigSource = c
    }

    /// No signal to trigger on: nothing periodic, and no bigger than noise.
    static func silent(_ m: Measurements, lsb: Double) -> Bool {
        m.freq == nil && m.vpp < max(0.05, 4 * lsb)
    }

    /// Volts/div changed by hand: that channel's Auto lets go.
    func userSetVdiv(_ c: Int, _ index: Int) {
        display.auto[c] = false
        settings.vdivIndex[c] = min(vdivTable.count - 1, max(0, index))
    }

    /// Trace moved by hand: that channel's Auto lets go.
    func userSetOffset(_ c: Int, _ div: Double) {
        if display.offsetDiv[c] != div { display.auto[c] = false }
        display.offsetDiv[c] = div
    }

    /// A channel's trigger level moved by hand: that channel's Auto lets go.
    func userSetLevel(_ c: Int, _ volts: Double) {
        if settings.trigLevels[c] != volts { display.auto[c] = false }
        settings.trigLevels[c] = volts
    }

    /// A channel's trigger level at the middle of its signal, on the slider's steps.
    func setLevelToMiddle(_ c: Int) {
        guard let m = frame?.meas[c] else { return }
        settings.trigLevels[c] = Self.middleLevel(m, vdiv: settings.voltsPerDiv(c))
    }

    static func middleLevel(_ m: Measurements, vdiv: Double) -> Double {
        let step = vdiv / 25
        let v = (((m.vmax + m.vmin) / 2) / step).rounded() * step
        return v == 0 ? 0 : v                                  // not -0.0
    }

    /// Test hook: SCOPELET_LOG=1 writes every frame's raw reading and every change
    /// of the shown readout to stderr.
    private static let logReadout = ProcessInfo.processInfo.environment["SCOPELET_LOG"] == "1"
    private let logStart = Date()

    private func frameArrived(_ f: Frame) {
        let s = settings
        var published = false
        // the readout only takes records made with the current settings
        if f.captured.vdivIndex == s.vdivIndex && f.captured.probe == s.probe &&
           f.captured.ac == s.ac && f.captured.tdivIndex == s.tdivIndex {
            let res = (0..<2).map { s.voltsPerDiv($0) / 100 }
            if smoother.add(f.meas, res: res) { shownMeas = smoother.shown; published = true }
        }
        if Self.logReadout { logFrame(f, published: published) }
        if display.auto.contains(true) { runChannelAuto(f) }
    }

    private func logFrame(_ f: Frame, published: Bool) {
        let src = f.captured.trigSource, c = f.ch[src], n = c.count
        // a frame triggered on a real rising edge is low just before the trigger
        // point and high just after it (2.5 µs either side at 16 MSa/s)
        let pre = n > 0 ? c[max(0, f.center - 40)] : 0, post = n > 0 ? c[min(n - 1, f.center + 40)] : 0
        let m = f.meas[src]
        runLock.lock(); let held = heldRecords; heldRecords = 0; runLock.unlock()
        var line = String(format: "t=%.3f src=%d trig=%d level=%.3f f=%.3f vpp=%.3f pre=%.3f post=%.3f vdiv=%g rate=%.0f n=%d win=%d held=%d",
                          Date().timeIntervalSince(logStart), src + 1, f.triggered ? 1 : 0, f.captured.trigLevel,
                          m.freq ?? -1, m.vpp, pre, post, f.captured.voltsPerDiv(src),
                          f.sampleRate, n, f.window, held)
        if published, let sm = shownMeas?[src] {
            let r = settings.voltsPerDiv(src) / 100
            line += " SHOWN " + [sm.freq.map(Fmt.freq) ?? "--", Fmt.volts(sm.vpp, res: r), Fmt.volts(sm.vmax, res: r),
                                 Fmt.volts(sm.vmin, res: r), Fmt.volts(sm.mean, res: r),
                                 Fmt.volts(sm.rms, res: r)].joined(separator: " | ")
        }
        FileHandle.standardError.write((line + "\n").data(using: .utf8)!)
    }

    /// Channel Auto, like the vendor software's: volts/div and position follow
    /// the signal. The scope has no offset of its own, so its range is always
    /// +/- 4 divisions around 0 V: the signal's peak has to fit that range, and
    /// then the trace is moved to the middle of the screen.
    private func runChannelAuto(_ f: Frame) {
        var s = settings, disp = display
        for c in 0..<2 where disp.auto[c] && disp.enabled[c] {
            // judge only records made with this channel's current range
            guard f.captured.vdivIndex[c] == s.vdivIndex[c], f.captured.probe[c] == s.probe[c],
                  f.captured.ac[c] == s.ac[c], c < f.meas.count else { continue }
            let cur = s.vdivIndex[c]
            if autoSeenKey[c].probe != s.probe[c] || autoSeenKey[c].ac != s.ac[c] {
                autoSeenKey[c] = (s.probe[c], s.ac[c]); autoSeen[c] = []
            }
            if c < f.recClipped.count && f.recClipped[c] {
                // too big for the range somewhere in the record: one step out, then look again
                s.vdivIndex[c] = Self.autoVdiv(Measurements(), clipped: true, current: cur, probe: Double(s.probe[c]))
                autoSeen[c] = []
                continue
            }
            // Judge the signal by whole records of the last 0.3 s, not by the screen: at a
            // fast time base the screen can show a flat part of a slower signal, and the
            // record that follows another part. Act once 20 ms of signal is seen (one
            // record at 1 ms/div and slower), or after watching for 0.25 s.
            let now = Date()
            autoSeen[c].append(Seen(t: now, lo: f.recLo[c], hi: f.recHi[c],
                                    dur: Double(f.ch[c].count) / max(1, f.sampleRate)))
            while autoSeen[c].count > 1 && now.timeIntervalSince(autoSeen[c][0].t) > 0.3 { autoSeen[c].removeFirst() }
            let seen = autoSeen[c]
            guard seen.reduce(0, { $0 + $1.dur }) >= 0.02 || now.timeIntervalSince(seen[0].t) >= 0.25 else { continue }
            var m = Measurements()
            m.vmin = seen.map(\.lo).min()!; m.vmax = seen.map(\.hi).max()!; m.vpp = m.vmax - m.vmin
            let want = Self.autoVdiv(m, clipped: false, current: cur, probe: Double(s.probe[c]))
            s.vdivIndex[c] = want
            var moved = want != cur
            let vd = vdivTable[want] * Double(s.probe[c])
            var target = (max(-4, min(4, -((m.vmax + m.vmin) / 2) / vd)) * 10).rounded() / 10
            if target == 0 { target = 0 }                   // not -0.0
            if abs(disp.offsetDiv[c] - target) > 0.3 { disp.offsetDiv[c] = target; moved = true }
            // the channel's trigger level: the middle of the signal when Auto is
            // switched on and whenever it rescales or re-centres, and again if the
            // signal changes so much that the level is no longer inside its middle
            // 80 % (by more than an ADC step or two, so noise doesn't move it)
            if m.vpp > 0 {
                let lv = s.trigLevels[c], margin = 2 * (c < f.lsb.count ? f.lsb[c] : 0)
                let outside = lv < m.vmin + 0.1 * m.vpp - margin || lv > m.vmax - 0.1 * m.vpp + margin
                if autoFresh[c] || moved || outside { s.trigLevels[c] = Self.middleLevel(m, vdiv: vd) }
            }
            autoFresh[c] = false
        }
        // In Auto trigger mode a silent trigger source triggers at random. If a channel
        // under Auto carries a periodic signal and the source has none, trigger on that
        // channel instead (after a few frames, so a dropout doesn't flip it), unless the
        // user picked the source since an Auto was last switched on.
        let src = settings.trigSource, other = 1 - src
        if settings.trigMode == .auto && !sourcePinned && disp.auto[other] && disp.enabled[other] &&
           f.captured.trigSource == src && f.captured.vdivIndex == settings.vdivIndex &&
           f.captured.probe == settings.probe && f.meas.count == 2 && f.lsb.count == 2 &&
           f.meas[other].freq != nil && Self.silent(f.meas[src], lsb: f.lsb[src]) {
            idleSourceFrames += 1
            if idleSourceFrames >= 4 { s.trigSource = other; idleSourceFrames = 0 }
        } else {
            idleSourceFrames = 0
        }
        if s != settings { settings = s }
        if disp != display { display = disp }
    }

    /// The volts/div index channel Auto wants for a signal measured at `current`.
    static func autoVdiv(_ m: Measurements, clipped: Bool, current: Int, probe: Double) -> Int {
        let last = vdivTable.count - 1
        if clipped { return min(last, current + 1) }          // true size unknown: one step out
        let peak = max(abs(m.vmax), abs(m.vmin))
        // fits: the peak inside the +/- 4 division range and the trace at most
        // 6.5 divisions tall; going to a smaller step needs a clear margin, so
        // a signal near a boundary does not flip between two steps
        func fits(_ i: Int, strict: Bool) -> Bool {
            let vd = vdivTable[i] * probe
            return peak <= 4 * vd * (strict ? 0.85 : 0.95) && m.vpp <= vd * (strict ? 5.5 : 6.5)
        }
        var i = current
        if !fits(i, strict: false) {
            while i < last && !fits(i, strict: false) { i += 1 }
        } else {
            while i > 0 && fits(i - 1, strict: true) { i -= 1 }
        }
        return i
    }

    // MARK: signal helpers

    /// Software trigger: the level crossing nearest to `near`, at least `margin` samples from either end.
    /// Every trigger edge in a record, and the record's range.
    struct TriggerScan { var crossings: [Int] = []; var mn = 0.0; var mx = 0.0 }

    /// The software trigger, on a whole record. An edge counts only with a real
    /// swing: a rising one must come from below level - 3 % of the signal's span
    /// and go on to level + 6 %; its position is its last crossing of the level on
    /// the way. Noise or ringing that only touches the level does not count. Near
    /// the signal's ends the band shrinks, so a level there can still trigger.
    static func scanTrigger(_ v: [Double], level: Double, edge: TrigEdge) -> TriggerScan {
        var r = TriggerScan()
        guard v.count > 4 else { return r }
        var mn = Double.infinity, mx = -Double.infinity
        for x in v { mn = min(mn, x); mx = max(mx, x) }
        r.mn = mn; r.mx = mx
        guard level > mn, level < mx else { return r }
        let span = mx - mn
        let riseArm = max(level - span * 0.03, (level + mn) / 2), riseFire = min(level + span * 0.06, (level + mx) / 2)
        let fallArm = min(level + span * 0.03, (level + mx) / 2), fallFire = max(level - span * 0.06, (level + mn) / 2)
        var armedRise = false, armedFall = false
        var crossRise = -1, crossFall = -1      // latest crossing of the level since arming
        for i in 1..<v.count {
            let x = v[i], p = v[i - 1]
            if x < riseArm { armedRise = true; crossRise = -1 }
            if x > fallArm { armedFall = true; crossFall = -1 }
            if armedRise && p < level && x >= level { crossRise = i }
            if armedFall && p > level && x <= level { crossFall = i }
            var hitRise = -1, hitFall = -1
            if armedRise && crossRise >= 0 && x >= riseFire {
                if edge != .fall { hitRise = crossRise }
                armedRise = false; crossRise = -1
            }
            if armedFall && crossFall >= 0 && x <= fallFire {
                if edge != .rise { hitFall = crossFall }
                armedFall = false; crossFall = -1
            }
            if hitRise >= 0 && hitFall >= 0 {
                r.crossings.append(min(hitRise, hitFall)); r.crossings.append(max(hitRise, hitFall))
            } else if hitRise >= 0 { r.crossings.append(hitRise) } else if hitFall >= 0 { r.crossings.append(hitFall) }
        }
        return r
    }

    /// The trigger edge nearest `near` that leaves `margin` samples on either side.
    static func pickTrigger(_ xs: [Int], n: Int, near: Int, margin: Int) -> Int? {
        let lo = max(1, margin), hi = min(n - 1, n - margin)
        guard lo < hi else { return nil }
        var best: Int? = nil, bestDist = Int.max
        for t in xs where t >= lo && t < hi {
            let dist = abs(t - near)
            if dist < bestDist { bestDist = dist; best = t } else if t > near { break }
        }
        return best
    }

    static func findTrigger(_ v: [Double], level: Double, edge: TrigEdge, near: Int, margin: Int) -> Int? {
        pickTrigger(scanTrigger(v, level: level, edge: edge).crossings, n: v.count, near: near, margin: margin)
    }

    /// `lsb`: volts per ADC step. A frequency is only measured on a signal that spans
    /// several steps, so an idle input's last-bit noise does not read as kilohertz.
    static func measure(_ v: ArraySlice<Double>, rate: Double, lsb: Double = 0) -> Measurements {
        guard !v.isEmpty else { return Measurements() }
        var m = Measurements()
        var mn = Double.infinity, mx = -Double.infinity, sum = 0.0, sq = 0.0
        for x in v { mn = min(mn, x); mx = max(mx, x); sum += x; sq += x * x }
        m.vmin = mn; m.vmax = mx; m.vpp = mx - mn
        m.mean = sum / Double(v.count)
        m.rms = (sq / Double(v.count)).squareRoot()
        let mid = (mn + mx) / 2, hyst = max((mx - mn) * 0.1, lsb * 1.5)
        if m.vpp > 0.02 && m.vpp >= lsb * 6 {
            var state = v.first! > mid
            var first = -1, last = -1, count = 0
            var i = 0
            for x in v {
                if !state && x > mid + hyst {
                    state = true
                    if first < 0 { first = i } else { count += 1 }
                    last = i
                } else if state && x < mid - hyst { state = false }
                i += 1
            }
            if count > 0 && last > first { m.freq = Double(count) * rate / Double(last - first) }
        }
        return m
    }

    static func fmtRate(_ r: Double) -> String {
        if r >= 1e6 { return String(format: "%g MSa/s", r / 1e6) }
        if r >= 1e3 { return String(format: "%g kSa/s", r / 1e3) }
        return String(format: "%g Sa/s", r)
    }

    static func fmtCount(_ n: Int) -> String { n >= 1024 ? "\(n / 1024)K" : "\(n)" }

    // MARK: export

    func csvText() -> String? {
        guard let f = frame else { return nil }
        var s = "time_s,ch1_v,ch2_v\n"
        let n = f.ch[0].count
        s.reserveCapacity(n * 30)
        for i in 0..<n {
            let t = Double(i - f.center) / f.sampleRate
            s += String(format: "%.9g,%.5f,%.5f\n", t, f.ch[0][i], f.ch[1][i])
        }
        return s
    }

    func logLines() -> [String] { LogSink.shared.snapshot() }
}
