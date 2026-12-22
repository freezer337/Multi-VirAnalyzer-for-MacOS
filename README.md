# Scopelet: Instrustar ISDS USB oscilloscopes on macOS

Instrustar's oscilloscope software, *Multi VirAnalyzer*, is Windows-only; I
could not find a macOS build from Instrustar. **Scopelet** is a native Mac app
for these scopes, built from a reverse-engineered description of the USB
protocol. It needs no Windows software and no drivers.

> Unofficial and open source. Not affiliated with or endorsed by Instrustar.
> No Instrustar code is included.

![Scopelet in demo mode](docs/screenshot.png)

## Status

* **Mac app** (Apple Silicon, macOS 13 or newer): working. Two channels, run/stop/single, auto and normal trigger, channel Auto, measurements, CSV and PNG export, and a demo mode.
* **Protocol** ([PROTOCOL.md](PROTOCOL.md)): checked byte for byte against Instrustar's own driver library, running against a simulated scope (127 unit checks).
* **Real hardware: tested on an ISDS205B(1.1).** Connecting, all five sample rates, all input ranges, records up to 1M samples, and stopping mid-record all work. Other models are untested. If something doesn't work, open **Window → Diagnostics**, copy the log and keep it: it shows exactly what the scope answered.

| Model family | Expected to work | Notes |
|---|---|---|
| ISDS205A/B/C/X, MDSO | yes (ISDS205B tested) | 8-bit, 2 channels |
| ISDS210, ISDS220 | yes | 8-bit, 2 channels |
| ISDS2062 | maybe | 12-bit sample layout is a guess |
| MSO20/21 (USB ID d4a2:5662) | unknown | different firmware family |

The signal generator, logic analyser and data recorder functions are not
implemented. This app covers the oscilloscope.

## Build and run

You need the Xcode Command Line Tools and Homebrew's libusb:

```bash
xcode-select --install
```

```bash
brew install libusb
```

Then, in this folder:

```bash
./build_app.sh
```

```bash
open build/Scopelet.app
```

Drag `build/Scopelet.app` into Applications to keep it. The app carries its
own copy of libusb, so it keeps working without Homebrew. To try it without a
scope, press **Demo**, or run `open build/Scopelet.app --args --demo`. Demo
mode copies a real ISDS205B(1.1): the same settings and timing, with a 1 kHz
sine on CH1 and a 2 kHz square wave on CH2.

## Using it

* **Connecting.** Plug the scope in and Scopelet connects by itself within a second. The status dot turns green.
* **Run / Stop** (Space), **Single** (S), **Force** trigger (F).
* **Volts/div and Time/div.** Use the − / + buttons. The app chooses the sample rate and record length for you; the top bar shows them.
* **Drag on the screen.** Near the right edge it moves a trigger level (T1 or T2), near the left edge it moves a trace, anywhere else it shifts the trigger point.
* **Trigger levels.** Each channel keeps its own trigger level, shown at the right edge of the screen as T1 and T2 in the channel's colour. The trigger uses the source channel's level: its marker is filled, the other one is outlined.
* **Auto** (beside each channel's name) sets that channel's Volts/div, moves its trace to the middle of the screen and puts its trigger level in the middle of the signal, and keeps them fitting while the signal changes. It judges the whole signal, not just what is on screen, so at a fast time base, where the screen shows only part of one period, it still picks the same settings as at a slow one. In Auto trigger mode, if the trigger source has no signal and this channel has one, Auto also moves the trigger to this channel (unless you picked the source yourself since). Changing Volts/div, moving the trace or moving its trigger level by hand switches it off.
* **Set level to 50%** (under Trigger) puts the source channel's trigger level in the middle of its signal.
* **Measurements** (bottom bar) are averaged over about 0.3 s and only change when the average moves by a whole step of the last digit, so they hold still on a steady signal. Voltages are shown to 1/100 of a division.
* **CLIP** appears beside a channel when the signal is bigger than the range. Increase Volts/div.
* **Probe ×1/×10/×100.** Set it to match your probe; all readings are at the probe tip.
* **Export.** File → Export Waveform as CSV (⌘E) or Save Screen as PNG (⌘S).

### Notes on the ISDS205B

* **The trigger is done on the Mac.** The ISDS205B has no hardware trigger: it records as soon as it is asked and answers trigger commands with "not supported". Scopelet finds the trigger edge in each record itself. In Normal and Single mode it skips records without one and shows WAIT, as a scope with a hardware trigger would. In Auto mode it skips them too, and shows an untriggered trace only when no trigger has come for about 0.2 s.
* **Fast time bases record past the screen.** To find a trigger edge, a record has to reach the next one. Below about 100 µs/div the screen is shorter than one period of a 1 kHz signal, so Scopelet learns the gap between edges and makes each record long enough to hold one; the top bar shows the record length. At 1 µs/div this means 16 MSa/s (160 samples on screen) for a slow signal, rather than 48 MSa/s, which leaves no room past the screen; a fast signal still gets 48 MSa/s. Tested on the real scope with a 1 kHz square wave: every frame triggered on its rising edge at 1, 5, 10, 20 and 50 µs/div, about 100–120 frames a second.
* **Slowest time base: 100 ms/div.** One second at the slowest rate (1 MSa/s) fills the scope's 1M-sample memory.
* **Small zero offset.** With nothing connected the reading sits slightly off 0 V: about +5 mV on the ±100 mV range, −6 mV on ±0.5 V, −37 mV on ±1 V, −13 mV on ±2 V and −0.12 V on ±5 V. That is 1–3 ADC steps, left over after the calibration stored in the scope, which Scopelet applies the way Instrustar's library does.
* **No offset in the scope.** Its range is always ±4 divisions around 0 V; Offset only moves the trace on screen. So the signal's peak has to fit the range: for a 0–2 V signal Auto picks 1 V/div, because at 0.5 V/div the 2 V top would sit at the very edge of the range.
* **The trigger needs a real edge.** An edge counts only if the signal swings clearly through the level, so noise or ringing at the level is ignored. Still, a level in the middle of the signal (Set level to 50%, or channel Auto) triggers most cleanly.
* **Records arrive whole.** The scope streams each record while recording it and holds only about 4 KB for a host that falls behind, so Scopelet keeps USB reads queued for the whole record. With a 1 kHz square wave the frequency reads 1000.48–1000.52 Hz in every record.

### Command-line tool

`build/isdsctl` is useful for scripting and for diagnosing a scope:

```bash
build/isdsctl info
```

```bash
build/isdsctl capture -r 1000000 -1 2000 -2 5000 -n 16384 -o capture.csv
```

Add `--sim` to either command to use the simulated scope (`--sim "ISDS205B(1.1)"`
for the copy of the real one), and `-v` to print the protocol log.

## Tests

```bash
./tests/run_tests.sh
```

This runs three sets of checks:

* **Core unit tests.** Wire frames are compared with the recording of the vendor library. Parsing (including the descriptor a real ISDS205B(1.1) sends), range choice, capture processing and cancel are also covered.
* **The CLI.** It runs against simulated ISDS205/210/220 scopes at protocol versions 7, 10 and 12.
* **`Scopelet --selftest`.** This drives the app's acquisition engine: run, stop, single, normal-mode waiting, force, reconnect, channel Auto, the trigger and the readout. It runs once against a simulated scope with a hardware trigger and once against the copy of the ISDS205B(1.1), which has none.

## Layout

| Path | What |
|---|---|
| `core/isds.c`, `isds.h` | protocol, capture processing, conversion to volts (portable C) |
| `core/isds_usb.c` | libusb transport (macOS, Linux) |
| `core/isds_sim.c` | simulated scope (demo mode and tests) |
| `cli/isdsctl.c` | command-line tool |
| `app/Sources/ScopeApp/` | SwiftUI app |
| `tests/` | unit tests |
| `harness/` | how the protocol was checked against Instrustar's library ([README](harness/README.md)) |
| [PROTOCOL.md](PROTOCOL.md) | the protocol, written up |
| [ESP32.md](ESP32.md) | a standalone scope screen with an ESP32-S3 |
| [PI_ZERO.md](PI_ZERO.md) | a handheld scope with a Raspberry Pi Zero 2 W: diagrams, screen, knobs and buttons, complete wiring (also as a [3D model](docs/pi-zero-wiring-3d.html)), setup, parts with shop links, first test |

## ESP32-S3

Short answer: not as a full scope. The ESP32-S3 can act as a USB host, but
only at full speed (12 Mbit/s, about 1 MB/s). The real ISDS205B sends a record
while it records it, at 2 MB/s or more, and testing showed that it does not
wait for a slow host: whatever the host doesn't read in time is lost. An
ESP32-S3 would get only about the first thousand samples of each record
intact. An ESP32-P4 (high-speed USB) or a Raspberry Pi can do it; the C core
in `core/` ports unchanged, and only the USB transport file needs rewriting.
Details are in [ESP32.md](ESP32.md).

## Raspberry Pi Zero 2 W

A good fit: high-speed USB, Linux and libusb, so the C core builds unchanged.
Suggested screen: a 3.5″ IPS SPI screen with the ST7796 chip (480×320, about
$10–15). It needs only 8 header pins, so your own knobs and buttons wire
straight to the Pi, and the Pi's only USB port stays free for the scope. Whether
the Pi's USB keeps up at 16 MSa/s (32 MB/s) still has to be tested;
[PI_ZERO.md](PI_ZERO.md) has the diagram, the front panel, the wiring, the
parts list and a five-minute test.

## License

[MIT](LICENSE): you may use, change and share this code, as long as you keep
the copyright notice.

## Third-party code

The app bundle includes [libusb](https://libusb.info) (LGPL-2.1) as a separate
dynamic library. It keeps its own license.
