import Foundation

/// `Scopelet --selftest`: drives the acquisition engine against the simulated
/// scope without a window and checks run / stop / single / normal-mode / force.
enum SelfTest {
    static func run() -> Int32 {
        var failures = 0
        func check(_ ok: Bool, _ what: String) {
            print((ok ? "ok   " : "FAIL ") + what)
            if !ok { failures += 1 }
        }
        /// spin the main run loop until `cond` holds or `timeout` passes
        @discardableResult
        func wait(_ timeout: Double, _ cond: () -> Bool) -> Bool {
            let end = Date().addingTimeInterval(timeout)
            while Date() < end {
                if cond() { return true }
                RunLoop.main.run(until: Date().addingTimeInterval(0.02))
            }
            return cond()
        }
        func frames(_ e: ScopeEngine, during t: Double) -> Int {
            let start = e.frameSeq
            let end = Date().addingTimeInterval(t)
            while Date() < end { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
            return e.frameSeq - start
        }

        print("-- measurements")
        do {
            // an idle input on the real ISDS205B at 1 V/div: 0..2 ADC steps of 46 mV
            let lsb = 0.046
            var seed: UInt32 = 1
            let noise = (0..<20000).map { _ -> Double in
                seed = seed &* 1103515245 &+ 12345
                return Double((seed >> 16) % 3) * lsb - 0.16
            }
            check(ScopeEngine.measure(noise[...], rate: 16e6, lsb: lsb).freq == nil,
                  "no frequency on last-bit ADC noise")
            let sine = (0..<10000).map { (sin(2 * Double.pi * 1000 * Double($0) / 1e6) / lsb).rounded() * lsb }
            let f = ScopeEngine.measure(sine[...], rate: 1e6, lsb: lsb).freq ?? 0
            check(abs(f - 1000) < 2, "1 kHz sine measured on the same steps (\(f))")

            // the readout: 30 frames a second whose Vpp alternates between two ADC steps
            var sm = MeasSmoother()
            var shown = Set<String>()
            let t0 = Date()
            for k in 0..<90 {
                var m = Measurements()
                m.vpp = k % 2 == 0 ? 2.024 : 2.070
                m.vmax = m.vpp
                m.freq = k % 2 == 0 ? 1000.49 : 1000.51
                if sm.add([m, m], res: [0.01, 0.01], now: t0.addingTimeInterval(Double(k) / 30)), k >= 30,
                   let s = sm.shown {
                    shown.insert(Fmt.volts(s[0].vpp, res: 0.01) + " " + (s[0].freq.map(Fmt.freq) ?? "--"))
                }
            }
            check(shown.count == 1, "the readout holds still on a steady signal (\(shown.sorted()))")
            check(Fmt.volts(2.0471, res: 0.01) == "2.05 V" && Fmt.volts(-0.1234, res: 0.01) == "-120 mV" &&
                  Fmt.volts(0.0123, res: 0.0001) == "12.3 mV", "readings are rounded to 1/100 of a division")
            check(Fmt.freq(1000.5) == "1.0005 kHz" && Fmt.freq(999.95) == "999.95 Hz",
                  "frequency shows five digits (\(Fmt.freq(1000.5)), \(Fmt.freq(999.95)))")

            // the trigger: a 0-1.9 V square whose low level is noisy and rings after each
            // falling edge across a 0 V level; every trigger must land on a real rising edge
            var rngState: UInt64 = 0x9E3779B97F4A7C15
            func rnd() -> Double {
                rngState = rngState &* 6364136223846793005 &+ 1442695040888963407
                return Double(rngState >> 11) / Double(1 << 53)
            }
            var square = [Double](repeating: 0, count: 64000)
            for i in 0..<square.count {
                let ph = (i + 3000) % 16000
                if ph < 8000 { square[i] = 1.9 + (rnd() - 0.5) * 0.06; continue }
                let since = Double(ph - 8000)               // after the falling edge: damped ringing
                square[i] = -0.09 + 0.15 * exp(-since / 60) * cos(since / 9) + (rnd() - 0.5) * 0.09
                if rnd() < 0.002 { square[i] -= 0.07 }      // the odd negative spike
            }
            var off = 0, missed = 0
            for k in 0..<200 {
                let near = 8000 + (k * 997) % 48000
                guard let t = ScopeEngine.findTrigger(square, level: 0, edge: .rise, near: near, margin: 2000) else {
                    missed += 1; continue
                }
                if !(square[t - 40] < 0.5 && square[t + 40] > 1.5) { off += 1 }
            }
            check(off == 0 && missed == 0, "the trigger ignores ringing and noise at its level (\(off) false, \(missed) missed of 200)")
            let fallT = ScopeEngine.findTrigger(square, level: 0.95, edge: .fall, near: 30000, margin: 2000) ?? -1
            check(fallT > 0 && (fallT + 3000) % 16000 >= 8000 && (fallT + 3000) % 16000 < 8003,
                  "a falling-edge trigger lands on the falling edge (\(fallT))")
            let anyT = ScopeEngine.findTrigger(square, level: 0.95, edge: .any, near: 21000, margin: 2000) ?? -1
            check(anyT == 21000, "either-edge trigger picks the nearest edge (\(anyT))")
            let highT = ScopeEngine.findTrigger(square, level: 1.85, edge: .rise, near: 30000, margin: 2000)
            check(highT != nil, "a level near the top of the signal still triggers")

            var idle = Measurements(); idle.vmax = 0.002; idle.vmin = -0.0036; idle.vpp = 0.0056
            var idle1V = Measurements(); idle1V.vmax = -0.07; idle1V.vmin = -0.16; idle1V.vpp = 0.09
            var slow = Measurements(); slow.vmax = 1; slow.vmin = -1; slow.vpp = 2        // 50 Hz at 1 ms/div: no freq
            var sq = Measurements(); sq.vmax = 1.85; sq.vmin = -0.16; sq.vpp = 2.01; sq.freq = 1000.5
            check(ScopeEngine.silent(idle, lsb: 0.0003) && ScopeEngine.silent(idle1V, lsb: 0.031) &&
                  !ScopeEngine.silent(slow, lsb: 0.031) && !ScopeEngine.silent(sq, lsb: 0.031),
                  "a silent trigger source is told from a slow or a periodic signal")

            // the record plan for the ISDS205B: 48, 16, 8, 4 and 1 MSa/s, 1M samples
            let r205: [UInt32] = [48_000_000, 16_000_000, 8_000_000, 4_000_000, 1_000_000]
            func plan(_ tdiv: Double, _ span: Double) -> (rate: UInt32, samples: UInt32, window: Int) {
                ScopeEngine.plan(windowT: tdiv * 10, rates: r205, fam205: true, maxN: 1_048_576, minN: 4096, trigSpan: span)
            }
            let p1 = plan(1e-6, 0), p2 = plan(1e-6, 1.25e-3), p3 = plan(2e-5, 0), p4 = plan(2e-5, 1.25e-3)
            let p5 = plan(1e-3, 1.25e-3), p6 = plan(1e-5, 0.125)
            check(p1.rate == 48_000_000 && p1.window == 480 && p1.samples == 4096,
                  "plan: 1 µs/div takes 48 MSa/s for a fast signal (\(p1))")
            check(p2.rate == 16_000_000 && p2.window == 160 && p2.samples >= 160 + 20000 + 2052,
                  "plan: 1 µs/div drops to 16 MSa/s when an edge is 1.25 ms away (\(p2))")
            check(p3.rate == 16_000_000 && p3.window == 3200 && p3.samples == 12288,
                  "plan: 20 µs/div records twice the screen when edges are close (\(p3))")
            check(p4.rate == 16_000_000 && p4.samples >= 3200 + 20000 + 2052 && p4.samples % 4096 == 0,
                  "plan: 20 µs/div reaches 1.25 ms past the screen for a 1 kHz signal (\(p4))")
            check(p5.rate == 16_000_000 && p5.samples == 323_584, "plan: 1 ms/div is unchanged (\(p5))")
            check(p6.rate == 8_000_000 && p6.window == 800 && Double(p6.samples - 2052 - 800) >= 0.125 * 8e6,
                  "plan: a 10 Hz signal at 10 µs/div gets a 0.125 s record at 8 MSa/s (\(p6))")
            let p7 = plan(2e-6, 0.1), p8 = plan(2e-6, 0.5)
            check(p7.rate == 8_000_000 && p7.window == 160, "plan: 2 µs/div drops to 8 MSa/s for a 0.1 s gap (\(p7))")
            check(p8.rate == 8_000_000 && p8.samples == 1_048_576,
                  "plan: but no lower than 150 samples on screen; the longest record instead (\(p8))")

            var big = Measurements(); big.vmax = 3.3; big.vmin = 0; big.vpp = 3.3
            check(ScopeEngine.autoVdiv(big, clipped: false, current: 8, probe: 1) == 6, "Auto: a 0-3.3 V signal gets 1 V/div")
            var tiny = Measurements(); tiny.vmax = 0.003; tiny.vmin = -0.002; tiny.vpp = 0.005
            check(ScopeEngine.autoVdiv(tiny, clipped: false, current: 6, probe: 1) == 0, "Auto: an idle input goes to 10 mV/div")
            var dc = Measurements(); dc.vmax = 3.02; dc.vmin = 2.98; dc.vpp = 0.04
            check(ScopeEngine.autoVdiv(dc, clipped: false, current: 2, probe: 1) == 6,
                  "Auto: 3 V DC needs 1 V/div (the scope has no offset)")
            check(ScopeEngine.autoVdiv(dc, clipped: true, current: 2, probe: 1) == 3, "Auto: a clipped signal steps out one at a time")
            check(ScopeEngine.autoVdiv(big, clipped: false, current: 6, probe: 10) == 3,
                  "Auto: the probe factor counts (x10: 100 mV/div becomes 1 V/div)")
        }

        print("-- generic simulated scope with a hardware trigger (like the ISDS210/220)")
        let e = ScopeEngine(autoStart: false)
        e.startDemo(model: "ISDS205B")
        check(wait(5) { e.connection.isOpen }, "demo scope connects")
        check(wait(5) { e.frame != nil }, "auto mode delivers frames")
        if let f = e.frame {
            check(f.triggered, "frame is triggered on CH1 rising edge at 0 V")
            check(abs((f.meas[0].freq ?? 0) - 1000) < 5, "CH1 measures 1 kHz (\(f.meas[0].freq ?? 0))")
            check(abs(f.meas[0].vpp - 3.2) < 0.1, "CH1 measures 3.2 Vpp (\(f.meas[0].vpp))")
            check(abs((f.meas[1].freq ?? 0) - 2000) < 10, "CH2 measures 2 kHz (\(f.meas[1].freq ?? 0))")
            check(f.window == 30000 && f.sampleRate == 3_000_000, "1 ms/div uses 3 MSa/s, 30000-sample window")
        }
        check(frames(e, during: 1.0) >= 5, "continuous acquisition")

        // Normal mode with a level the signal never reaches: no new frames, WAIT
        e.settings.trigMode = .normal
        e.settings.trigLevel = 3.0
        wait(0.5) { false }
        check(frames(e, during: 1.0) == 0, "normal mode waits when the level is never crossed")
        check(e.waiting, "WAIT state shown")
        e.forceTrigger()
        check(wait(2) { !e.waiting }, "Force produces a frame")

        // back to a reachable level: frames resume (the waiting capture is re-armed)
        e.settings.trigLevel = 0.5
        check(frames(e, during: 1.0) >= 3, "frames resume after lowering the level")
        if let f = e.frame { check(f.triggered, "triggered at 0.5 V") }

        e.stop()
        wait(0.3) { false }
        check(!e.running && frames(e, during: 0.6) == 0, "Stop halts acquisition")

        // Single: exactly one frame, then stopped
        let before = e.frameSeq
        e.single()
        check(wait(3) { !e.running }, "Single finishes")
        check(e.frameSeq == before + 1, "Single captured exactly one frame (\(e.frameSeq - before))")
        check(frames(e, during: 0.6) == 0, "nothing after Single")

        // Single that never triggers, then Stop
        e.settings.trigLevel = 3.0
        e.single()
        wait(0.8) { false }
        check(e.running && e.waiting, "Single waits for a trigger")
        e.stop()
        check(wait(3) { !e.running }, "Stop cancels a waiting Single")

        // fastest time base
        e.settings.trigMode = .auto
        e.settings.trigLevel = 0
        e.settings.tdivIndex = 0
        e.run()
        check(wait(3) { e.frame?.sampleRate == 48_000_000 }, "1 µs/div uses 48 MSa/s")
        check(e.frame.map { $0.window == 480 } ?? false, "1 µs/div shows 480 samples")

        // slow time base
        e.settings.tdivIndex = 13       // 20 ms/div
        check(wait(4) { e.frame?.sampleRate == 93_750 }, "20 ms/div uses 93.75 kSa/s")

        e.disconnect()
        check(wait(3) { e.connection == .disconnected && !e.running }, "Disconnect")
        e.startDemo(model: "ISDS205B")
        check(wait(5) { e.frame != nil && e.running }, "reconnects to the demo scope")
        e.disconnect()
        wait(1) { false }

        replica205B(check: check, wait: wait, frames: frames)

        print(failures == 0 ? "self-test passed" : "self-test: \(failures) failed")
        return failures == 0 ? 0 : 1
    }

    /// The replica of a real ISDS205B(1.1): no hardware trigger (the scope
    /// free-runs and answers trigger commands with status 16), 1-48 MSa/s,
    /// 1M samples, and captures that take as long as their record.
    private static func replica205B(check: (Bool, String) -> Void,
                                    wait: (Double, () -> Bool) -> Bool,
                                    frames: (ScopeEngine, Double) -> Int) {
        print("-- replica of a real ISDS205B(1.1), software trigger")
        func ck(_ ok: Bool, _ what: String) { check(ok, what) }
        let e = ScopeEngine(autoStart: false)
        e.startDemo(model: "ISDS205B(1.1)")
        ck(wait(5) { e.connection.isOpen && e.info != nil }, "replica connects")
        ck(e.info.map { !$0.hwTrigger } ?? false, "reports no hardware trigger")
        ck(e.info?.maxTdivIndex == 15, "slowest time base is 100 ms/div (\(e.info?.maxTdivIndex ?? -1))")
        ck(wait(5) { e.frame != nil }, "auto mode delivers frames")
        if let f = e.frame {
            ck(f.triggered, "software trigger on CH1 rising edge at 0 V")
            ck(f.sampleRate == 16_000_000 && f.window == 160_000, "1 ms/div uses 16 MSa/s, 160000-sample window")
            ck(abs((f.meas[0].freq ?? 0) - 1000) < 5, "CH1 measures 1 kHz (\(f.meas[0].freq ?? 0))")
            ck(abs(f.meas[0].vpp - 3.2) < 0.15, "CH1 measures 3.2 Vpp (\(f.meas[0].vpp))")
        }
        ck(frames(e, 1.0) >= 8, "continuous acquisition")

        e.settings.trigMode = .normal
        e.settings.trigLevel = 3.0
        _ = wait(0.5) { false }
        ck(frames(e, 1.0) == 0, "normal mode shows no untriggered records")
        ck(e.waiting, "WAIT state shown")
        e.forceTrigger()
        ck(wait(2) { !e.waiting }, "Force shows the next record")
        e.settings.trigLevel = 0.5
        ck(frames(e, 1.0) >= 5, "frames resume after lowering the level")
        if let f = e.frame { ck(f.triggered, "triggered at 0.5 V") }

        e.stop()
        _ = wait(0.3) { false }
        let before = e.frameSeq
        e.single()
        ck(wait(3) { !e.running }, "Single finishes")
        ck(e.frameSeq == before + 1, "Single captured exactly one frame (\(e.frameSeq - before))")

        e.settings.trigLevel = 3.0
        e.single()
        _ = wait(0.8) { false }
        ck(e.running && e.waiting, "Single keeps waiting while records have no crossing")
        let b2 = e.frameSeq
        e.settings.trigLevel = 0.5
        ck(wait(3) { !e.running }, "a waiting Single picks up the new level")
        ck(e.frameSeq == b2 + 1, "and captures exactly one frame")
        e.settings.trigLevel = 3.0
        e.single()
        _ = wait(0.5) { false }
        e.stop()
        ck(wait(2) { !e.running } && frames(e, 0.5) == 0, "Stop cancels a waiting Single")

        e.settings.trigMode = .auto
        e.settings.trigLevel = 3.0
        e.run()
        _ = wait(0.5) { false }
        ck(frames(e, 1.0) >= 3 && e.frame?.triggered == false,
           "Auto free-runs when the level is out of reach (\(e.frame?.triggered == false ? "untriggered" : "triggered"))")
        e.settings.trigLevel = 0
        // fast time bases: the 1 kHz sine is longer than the screen, so a record has to
        // reach past one of its rising edges; then every frame is triggered
        func triggered(during t: Double) -> (Int, Int) {
            var seen = 0, trig = 0, last = e.frameSeq
            let end = Date().addingTimeInterval(t)
            while Date() < end {
                RunLoop.main.run(until: Date().addingTimeInterval(0.005))
                if e.frameSeq != last { last = e.frameSeq; seen += 1; if e.frame?.triggered == true { trig += 1 } }
            }
            return (trig, seen)
        }
        for (idx, name) in [(4, "20 µs"), (2, "5 µs"), (0, "1 µs")] {
            e.settings.tdivIndex = idx
            _ = wait(1.5) { false }
            let (trig, seen) = triggered(during: 1.0)
            ck(seen >= 5 && trig == seen, "\(name)/div syncs on the 1 kHz sine (\(trig) of \(seen) frames triggered, \(e.acqText))")
        }
        ck(e.frame?.sampleRate == 16_000_000 && e.frame?.window == 160,
           "1 µs/div: 16 MSa/s for a slow signal, so a record holds an edge (window \(e.frame?.window ?? 0))")
        e.settings.tdivIndex = 17
        ck(e.settings.tdivIndex == 15, "time/div stops at 100 ms/div")
        ck(wait(6) { e.frame?.sampleRate == 1_000_000 && e.frame?.window == 1_000_000 },
           "100 ms/div: 1 MSa/s, 1000000-sample window")

        // channel Auto: volts/div and position follow the signal (and the trigger level)
        e.settings.tdivIndex = 9
        e.settings.trigLevels = [3.0, 3.5]              // outside CH1's +/-1.6 V sine and CH2's 0-3.3 V square
        e.userSetVdiv(0, 8)
        e.userSetVdiv(1, 8)                             // 5 V/div: both traces tiny
        e.userSetOffset(0, 2)
        e.userSetOffset(1, 2)
        _ = wait(0.5) { false }
        e.setAuto(0, true)
        e.setAuto(1, true)
        ck(wait(5) { e.settings.vdivIndex == [6, 6] }, "Auto picks 1 V/div for both channels (\(e.settings.vdivIndex))")
        _ = wait(0.6) { false }
        ck(abs(e.display.offsetDiv[0]) <= 0.35, "Auto centres CH1's sine (offset \(e.display.offsetDiv[0]) div)")
        ck(abs(e.display.offsetDiv[1] + 1.65) <= 0.35,
           "Auto centres CH2's 0-3.3 V square (offset \(e.display.offsetDiv[1]) div)")
        ck(abs(e.settings.trigLevel) <= 0.3, "Auto moves the trigger level into the signal (\(e.settings.trigLevel) V)")
        ck(abs(e.settings.trigLevels[1] - 1.65) <= 0.2,
           "CH2's Auto sets CH2's own level to the middle of its signal (\(e.settings.trigLevels[1]) V)")
        ck(wait(2) { e.frame?.triggered == true }, "and the trace is triggered")
        let held = (e.settings.vdivIndex, e.display.offsetDiv, e.settings.trigLevels)
        _ = wait(1.5) { false }
        ck(e.settings.vdivIndex == held.0 && e.display.offsetDiv == held.1 && e.settings.trigLevels == held.2,
           "Auto holds still on a steady signal")
        e.settings.trigSource = 1
        ck(e.settings.trigLevel == held.2[1] && e.settings.trigLevels[0] == held.2[0],
           "switching the source uses that channel's level; each keeps its own")
        ck(wait(3) {
            guard let f = e.frame, f.captured.trigSource == 1, f.triggered else { return false }
            let c = f.ch[1], lv = f.captured.trigLevel
            return c[max(0, f.center - 20)] < lv && c[min(c.count - 1, f.center + 20)] > lv
        }, "CH2 as the source triggers on its rising edge at its own level")
        e.settings.trigSource = 0
        if let m = e.shownMeas?[0] {
            ck(abs((m.freq ?? 0) - 1000) < 1 && abs(m.vpp - 3.2) < 0.15, "the readout shows CH1's 1 kHz, 3.2 Vpp")
        } else { ck(false, "the readout shows values") }
        e.userSetVdiv(1, 5)
        ck(!e.display.auto[1] && e.display.auto[0], "turning Volts/div by hand switches that channel's Auto off")
        e.userSetLevel(0, 0.8)                          // inside the sine, off its middle
        ck(!e.display.auto[0], "moving a channel's trigger level by hand switches its Auto off")
        _ = wait(0.4) { false }
        e.setAuto(0, true)
        ck(wait(3) { abs(e.settings.trigLevels[0]) <= 0.3 },
           "switching Auto on puts the level in the middle of the signal (\(e.settings.trigLevels[0]) V)")
        e.userSetOffset(0, 1)
        ck(!e.display.auto[0], "moving the trace by hand switches Auto off")

        // channel Auto at a fast time base: the screen shows a sliver of the 1 kHz sine,
        // so Auto has to judge whole records, or it would zoom in on the sliver and put
        // the level wherever the sliver is
        e.setAuto(1, false)
        e.settings.trigSource = 0
        e.settings.tdivIndex = 0                            // 1 µs/div
        e.userSetVdiv(0, 8)                                 // 5 V/div
        e.userSetLevel(0, 1.2)
        _ = wait(1.0) { false }
        e.setAuto(0, true)
        var vdivs = Set<Int>()
        ck(wait(4) { vdivs.insert(e.settings.vdivIndex[0]); return e.settings.vdivIndex[0] == 6 },
           "1 µs/div: Auto picks 1 V/div for CH1 (\(e.settings.vdivIndex[0]))")
        _ = wait(1.0) { vdivs.insert(e.settings.vdivIndex[0]); return false }
        ck(vdivs.min() ?? 0 >= 6, "1 µs/div: and never zooms in past it on the way (\(vdivs.sorted()))")
        ck(abs(e.settings.trigLevels[0]) <= 0.3,
           "1 µs/div: Auto puts the level in the middle of the sine, not on the sliver (\(e.settings.trigLevels[0]) V)")
        ck(abs(e.display.offsetDiv[0]) <= 0.35, "1 µs/div: and centres the sine (offset \(e.display.offsetDiv[0]) div)")
        let (trigF, seenF) = triggered(during: 1.0)
        ck(seenF >= 5 && trigF == seenF, "1 µs/div: every frame triggered (\(trigF) of \(seenF))")
        e.disconnect()
        _ = wait(1) { false }
    }
}
