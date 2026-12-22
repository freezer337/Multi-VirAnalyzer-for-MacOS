# Could an ESP32-S3 run the scope with a small screen?

**Not as a full scope.** The ESP32-S3's USB host runs only at full speed
(12 Mbit/s, about 1 MB/s at best). The ISDS205B sends each record while it
records it, at 2 MB/s or more, and testing showed that it **does not wait for
a slow host**: whatever the host doesn't read in time is lost. An ESP32-S3
would get only about the first thousand samples of each record intact.

A handheld screen for the scope is still realistic with an **ESP32-P4**
(high-speed USB) or a **Raspberry Pi**. See "What works instead" below.

## What the test showed

The question was whether the scope holds a record in its 1M-sample memory and
waits until the host reads it. This was tried on a Mac with a real ISDS205B,
by slowing down the reads in the USB transport:

* **The scope holds only about 4 KB** (2048 sample pairs) for a host that falls behind. Reading 4 KB every 4 ms, which is about what full-speed USB carries, broke the record every 2048 samples, and lost single bytes as well, which swaps the two channels.
* **The record starts when reading starts.** Delaying the first read by up to 67 ms lost nothing; the capture just took that much longer. So the first ~2048 pairs of a record arrive whole even for a slow host. The first 1028 of those are guard samples the host throws away, which leaves about 1020 usable samples, perhaps a few more at the slowest rate.
* **Even on a Mac, reads have to stay queued.** Ordinary back-to-back reads lost 3–20 KB between them at 16 MSa/s. Scopelet now keeps 16 reads queued for the whole record; Instrustar's library reads the whole record in one transfer.

About 1020 samples is a 1 ms window at the slowest rate (1 MSa/s), so a
full-speed host could at best show fast time bases, up to about 100 µs/div.
That is untested on a real ESP32-S3.

## What the job needs

* **A high-speed USB host** (480 Mbit/s). It drives three bulk pipes: `0x01` out, `0x81` in (read all the time), `0x82` in (samples, with reads queued for the whole record).
* **5 V on the USB socket.** The scope gets its power from USB.
* **The protocol.** It is in [`core/isds.c`](core/isds.c): plain C with nothing OS-specific apart from `malloc` and a millisecond clock. All USB access goes through four small functions (write, read control, read data, close), so a new platform only needs a new transport file.
* **Memory for a record.** 2 bytes per sample: 128 KB for 64K samples, 2 MB for the full 1M.
* **A small display.** About 240–320 pixels across, refreshed 10–30 times a second.

## What works instead

* **ESP32-P4.** It has high-speed USB 2.0 OTG, PSRAM for full-depth records and a MIPI-DSI display interface. Espressif's ESP32-P4 Function EV board comes with a 7" touch screen. The port is the one planned below, without the bandwidth limit.
* **Raspberry Pi** (Zero 2 W, 4 or 5) with a small screen. Linux plus libusb means the C core and the `isdsctl` tool compile unchanged, including the queued reader in [`core/isds_usb.c`](core/isds_usb.c); add a small SDL front end. This is the least work. For the Zero 2 W: build plan, screen and a USB speed test are in [PI_ZERO.md](PI_ZERO.md).
* **ESP32-S3, limited.** Two things might still work but are untested: short records at fast time bases (about 1020 samples, see above), and the scope's recorder mode, which lists rates from 32 kSa/s to 24 MSa/s. At its low rates the data would fit through full speed, but the recorder protocol has not been worked out.

## Porting, step by step (ESP32-P4)

1. **Enumerate.** In ESP-IDF, run the USB host example, plug in the scope and print its descriptors; you are looking for VID `d4a2`. Check that it runs at high speed.
2. **Handshake.** Send `FF FF FF FF FF 11 22 33 44 55` to endpoint `0x01` and read `0x81`. The 10 bytes come back, and after the next steps the descriptor block with the model name arrives in 64-byte pieces.
3. **Port the core.** Copy `core/isds.c` and `core/isds.h` unchanged and write `isds_esp_usb.c`. It needs:
   * a FreeRTOS task that keeps a transfer queued on `0x81` and pushes replies into a queue. This mirrors the reader thread in [`core/isds_usb.c`](core/isds_usb.c).
   * `usb_host_transfer_submit` for `0x01`, and for `0x82` several transfers kept submitted until the record is complete, as `core/isds_usb.c` does.
4. **Draw.** The Mac app's drawing logic ports directly ([`WaveformView.swift`](app/Sources/ScopeApp/WaveformView.swift)): min/max per pixel column, the software trigger and the measurements ([`ScopeEngine.swift`](app/Sources/ScopeApp/ScopeEngine.swift)).

## Hardware notes

* Feed VBUS from 5 V through a small power switch or polyfuse. A 5 V, 1 A supply covers the scope and the board with margin.
* Add a **rotary encoder** and a few buttons for volts/div, time/div and trigger level.

Reference: Espressif's [USB-OTG overview](https://docs.espressif.com/projects/esp-iot-solution/en/latest/usb/usb_overview/usb_otg.html)
and its [USB host controller notes](https://docs.espressif.com/projects/esp-idf/en/v5.3.2/esp32s3/api-reference/peripherals/usb_host/usb_host_notes_dwc_otg.html).
