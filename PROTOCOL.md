# Instrustar ISDS USB oscilloscope protocol

This is the protocol that Instrustar's software uses to talk to its ISDS USB
oscilloscopes (ISDS205, 210, 220, 2062 and related models).

**How it was worked out.** Instrustar's SDK ([github.com/instrustar-dev/SDK](https://github.com/instrustar-dev/SDK))
includes a Linux x64 debug build of its driver library, `libvdso.so`. Its debug
information names the structs, fields and functions, which made the protocol
readable from the disassembly. Every detail below was then checked by running
that library against a simulated scope and recording the USB traffic (see
[harness/](harness/)). `tests/test_core.c` replays the recording.

**Checked on a real ISDS205B(1.1)** (protocol 10) in December 2026. What that
showed is marked *(real ISDS205B)*. The other models are untested; see "Open
questions" at the end.

All numbers on the wire are big-endian when the device's protocol version is
above 9, and little-endian otherwise. The examples use protocol 10.

## USB

| | |
|---|---|
| Vendor ID | `0xD4A2` |
| Product ID | `0x5661`: ISDS205/210/220/2062 family<br>`0x5662`: MSO20/21, a different firmware family, untested |
| Interface | 0, vendor-specific class |
| `0x01` bulk OUT | commands |
| `0x81` bulk IN | replies and notifications. The vendor reads it continuously in its own thread. |
| `0x82` bulk IN | sample data |

**Replies come in 64-byte pieces** *(real ISDS205B)*. The device sends every
message on `0x81` in pieces of at most 64 bytes, even over high-speed USB,
where each piece is a short packet and ends a transfer. A message longer than
64 bytes, such as the descriptor, therefore arrives as several transfers.
Keep reading while a transfer is exactly 64 bytes long, and join the pieces.
Instrustar's reader does the same: after a 64-byte read it reads up to 15
more. Reading only the first piece makes the descriptor look truncated.

The ISDS205B(1.1) enumerates as product `YX-DSO`, manufacturer
`YiXingDianZiKeJi`, high speed, 512-byte bulk endpoints, 500 mA.

## Handshake

1. Host sends `FF FF FF FF FF 11 22 33 44 55`. The device echoes it.
2. Host sends 5 random bytes `R`. The device answers with 5 bytes `D`.
3. Host sends `R ‖ D` (10 bytes). The device answers with its descriptor block (longer than 36 bytes; 307 bytes on the ISDS205B(1.1), as 64 + 64 + 64 + 64 + 51).
4. Host sends `AA`. Any answer means success.

The vendor retries the whole sequence up to 3 times. Before starting, empty
both IN pipes.

## Descriptor block

| Offset | Content |
|---|---|
| 0 | protocol version |
| 1–16 | manufacturer, NUL-padded (`instrustar`; the ISDS205B(1.1) says `YiXingDianZi`) |
| 17–32 | model, NUL-padded (e.g. `ISDS205B(1.1)`) |
| 33, 34 | hardware version, software version |
| (proto > 9) | `N`, then N × u32: the "data array" (used by the sample-rate table) |
| next | function count; function bitmask: bit0 generator, bit1 oscilloscope, bit2 recorder, bit3 logic analyser, bit4 I/O |
| next | one sub-block per function. Each starts with a type byte equal to its function bit (`0x01` generator, `0x02` scope, `0x04` recorder, `0x08` logic, `0x10` I/O). They come in the device's own order, **not** bit order: the ISDS205B(1.1) sends scope, recorder, generator. Walk them by type, as Instrustar's parser does. |
| (proto > 9, ≥ 8 bytes left) | unique ID: two u32, **little-endian**: the last 8 bytes of the block |

Oscilloscope sub-block (the debug info names it `oscillographdes`):

| Field | Encoding |
|---|---|
| type | `0x02` |
| channels | count, then one ID byte per channel |
| sample rates | count, then per rate: proto > 9 → `[index, divisor]` where rate = data_array[index] / divisor; else u32 Hz. Listed slowest first. |
| ADC | bits (8 or 12), signed flag |
| AdminV, AdmaxV | int32 mV each: the voltage of ADC code 0 and full scale |
| attenuators | proto > 6: count, then u16 each (×100, so `1000` = ×10); else a single u16 |
| AD bias | u16 mV |
| gain steps | count, then per step: u16 gain CH1 (×100), one int32 calibration offset per attenuator (mV), u16 gain CH2, CH2 offsets |
| ADC adjust | proto > 6: count K, then channels × K bytes |
| memory depth | u16, K samples per channel |
| min resolution | u16 µV |
| input range | int32 min mV, int32 max mV |
| trigger | kinds u8; styles (u32 if proto > 9, else u16); sources u8 bitmask; pre-trigger u8; level u8 |
| (proto > 9) | sense, force, holdoff: u8 each |
| (proto > 5) | external trigger count and styles: u8 each |
| (proto > 6) | AC/DC switch present: u8 |

Recorder sub-block (`recorddes`), as the ISDS205B(1.1) sends it. Several
fields can be a single `00` byte meaning "same as the scope block":

| Field | Encoding |
|---|---|
| type | `0x04` |
| channels | count, then one ID byte per channel |
| sample rates | count, then rates as in the scope block. ISDS205B(1.1): 13 rates from 32 kSa/s to 24 MSa/s |
| ADC | bits, signed flag |
| AdminV, AdmaxV | `00`, or two int32 mV |
| attenuators | proto > 6: `00`, or count then u16 each; else one u16 |
| AD bias | u16 mV |
| gain steps | `00`, or as in the scope block |
| min resolution | u16 µV |
| input range | `00`, or two int32 mV |
| packet size | u32 (32768 on the ISDS205B) |

The generator sub-block (`0x01`) follows. Its layout depends on the protocol
version and is not decoded here; the unique ID can be read from the last 8
bytes of the whole block.

What the ISDS205B(1.1) reports *(real ISDS205B)*: protocol 10, hardware 1,
software 1; data array [1 600 000, 48 000 000]; scope rates 1, 4, 8, 16 and
48 MSa/s; 8-bit unsigned ADC, AdminV −500 mV, AdmaxV +500 mV; attenuators
×2.65 and ×13.26; gain steps ×1.13, ×2.02, ×4.99, ×15.90 (CH1) and ×1.11,
×2.00, ×4.73, ×15.60 (CH2); depth 1024K; min resolution 100 µV; range
±6000 mV; every trigger field 0; AC/DC switch present.
[`core/isds205b_info.h`](core/isds205b_info.h) holds the whole block, with
the unique ID replaced.

## Command frames

```
[fid] [target] [cmd] [value: 4 bytes] [payload…]
```

* `fid`: `0x02` oscilloscope, `0x00` system.
* `target`: `0x01` CH1, `0x02` CH2, `0xFF` the whole scope.
* With no payload the frame is padded to 8 bytes (last byte 0). With a payload it is 7 + payload length.
* Payload elements (u16/u32) use the same byte order as `value`.
* Reply on `0x81`: `[fid] [target] [cmd] [status]`, where status 1 = OK and 16 (`0x10`) = not supported by this model. The ISDS205B(1.1) answers the trigger mode, level, source and edge commands (`11`, `13`, `14`, `18`) with 16 *(real ISDS205B)*.

| Command | Bytes (protocol 10) | Notes |
|---|---|---|
| reset | `02 ff 12` value 0 | |
| start channel | `02 01 01`, `02 02 01` | |
| stop channel | `02 ch 10` | sent CH2 first, then CH1, on close |
| sample rate | `02 ff 08` value 4, payload u32 Hz | e.g. `02 ff 08 00 00 00 04 02 dc 6c 00` = 48 MSa/s |
| attenuator | `02 ch 06` value 2, payload u16 (×100) | |
| gain | `02 ch 04` value 2, payload u16 (×100) | |
| AC/DC | `02 ch 19` value 1 = AC | |
| trigger mode | `02 ff 11` value | 0 auto, 1 normal, 2 single |
| trigger edge | `02 ff 18` value | 1 rising, 2 falling, 4 either; bits 0x08–0x100 are pulse-width conditions |
| trigger source | `02 ff 14` value | **2 = CH1, 4 = CH2** |
| trigger level | `02 ff 13` value = level in mV (int32), payload i16 `level_ad`, i16 `sense_ad` | see below |
| force trigger | `02 ff 25` value 1 | |
| capture (205 class) | `02 ff 02` value n | n = samples per channel |
| capture (210/220 class) | `02 ff 02` value n, payload u32 `pre`, u32 `x` | see below |
| read data (proto > 10) | `02 ff 03` | after the capture-done reply |
| heartbeat | `00 00 fe` value 2 | the vendor sends it about once a second; the device echoes it |

From protocol 12 on, rate, attenuator and gain are sent as value 1 with a
one-byte table index as the payload.

### Notifications on `0x81`

Messages with byte 2 = `0xFF` are unsolicited:

* `02 ff ff 10 …`: trigger info. Bytes 4–7 hold the u32 trigger position and byte 8 the mode. 8-bit models put the ADC values at bytes 9 and 10; 12-bit models put u16 values at bytes 9 and 11.
* `… 11`: trigger count. `… 12`: frequency-counter result.

## Default setup after the handshake

Byte-identical to what the vendor library sends:

```
02 ff 12 00 00 00 00 00              reset
02 01 01 00 00 00 00 00              start CH1
02 02 01 00 00 00 00 00              start CH2
02 ff 08 00 00 00 04 02 dc 6c 00     fastest sample rate
02 01 06 00 00 00 02 03 e8           CH1 attenuator = last entry (x10)
02 02 06 00 00 00 02 03 e8           CH2 attenuator
02 01 04 00 00 00 02 03 e8           CH1 gain = last step
02 02 04 00 00 00 02 03 e8           CH2 gain
02 01 19 00 00 00 00 00              CH1 DC
02 02 19 00 00 00 00 00              CH2 DC
02 ff 11 00 00 00 00 00              trigger mode auto
02 ff 18 00 00 00 01 00              rising edge
02 ff 14 00 00 00 02 00              source CH1
02 ff 13 00 00 00 00 00 80 00 00     level 0 V (ADC code 128, sense 0)
```

## Capturing

The software picks a code path by **model string**:

* `ISDS205*`, `MDSO*`: the "205" class.
* `ISDS210*`, `ISDS220*`, `ISDS2062*`, `*DDSO*`, `*HDSO*`, `ISMSO20A`: the "210/220" class.
* `*CARD*`: a third class, not covered here.

### 205 class

* Send `02 ff 02` with n. The device returns exactly 2n bytes on `0x82`, interleaved `[CH1, CH2]`, one byte per sample.
* For protocol ≤ 10, the vendor library completes a capture only if the device sends no control reply to the capture command. A reply makes the library stall.
* The first 1028 and the last 1024 sample pairs are guard samples. The host keeps (2n − 4096)/2 − 4 pairs starting at byte `0x808`. At 48 MSa/s it keeps exactly 1020. So n must be at least 4096.
* Warm-up: after start-up the vendor makes one full-depth capture at the second-fastest rate and throws it away.

On the real ISDS205B(1.1):

* **No reply** to the capture command, as expected above.
* **No hardware trigger.** The scope records as soon as it gets the capture command, in every trigger mode. The host has to find the trigger in the record. Scopelet searches for the edge and, in Normal and Single mode, skips records without one.
* **It sends the record while recording it.** A capture takes about n / rate + 5–8 ms from the command to the last byte. For example, 4096 samples take 6–10 ms at any rate, and 1M samples take 82 ms at 16 MSa/s and 1.06 s at 1 MSa/s.
* **n does not have to be a power of two.** Any multiple of 4096 up to 1 048 576 works.
* **To abandon a capture**, read and drop only the rest of the record. There is no trigger to wait for, so the rest arrives within the record's own duration.
* **The host must keep reads queued for the whole record.** The scope holds only about 4 KB (2048 sample pairs) for a host that falls behind. Whenever no IN transfer is pending on `0x82` long enough for that to fill, samples are lost, and the lost ones do not count toward n: the record simply comes out with pieces missing. Synchronous 128 KB reads in a loop lost 3–20 KB between reads at 16 MSa/s, 4–6 gaps in every 323 584-sample record, so a 1 kHz signal measured 1048–1097 Hz. When reads fall further behind, single bytes go missing too, which swaps CH1 and CH2 for the rest of the record (a rare two-sample spike seen in early tests was this).
* **How to read it.** The vendor library reads the whole record with one bulk transfer (timeout 5 s). Scopelet keeps 16 transfers of 64 KB queued until the record is complete. Both give records without gaps at every rate and length (hundreds of records tested, up to 1M samples), and the 1 kHz signal measures 1000.48–1000.52 Hz.
* **The record starts when reading starts.** Delaying the first read by 1–67 ms loses nothing; the capture just takes that much longer. Reading slowly mid-record (4 KB every 4 ms, about what full-speed USB carries) breaks the record every 2048 samples, with the channels swapped. This also explains the vendor's 1020 samples at 48 MSa/s: 2048 pairs of buffer minus the 1028 guard pairs.

### 210/220 class

* `pre` = pre-trigger % × n / 100 (210) or n / 2 (220).
* `x` = (rates[last] × n, computed in 32-bit with overflow) / current rate. The overflow is reproduced exactly, as the vendor code does it.
* For protocol > 10 the device replies `02 ff 02 01 [pos u32] [mode] [ad1] [ad2]` when the capture is done. The host then sends `02 ff 03` and the data follows.
* The data is a circular buffer. Fix it up as follows:
  1. Copy pair 3 over pairs 0–2, and pair n−4 over the last 3 pairs.
  2. Rotate left by `shift` × 2 bytes, where with the trigger position p:
     * n ≤ p: shift = pre
     * pre ≤ p: shift = p − pre
     * otherwise: shift = p + n − pre
  3. The trigger then sits at sample index `pre`.

## Converting samples to volts

For ADC code `raw`, attenuator `a` and gain step `g`:

```
Ad2V = (AdmaxV − AdminV) / 255             (4095 for 12-bit)
TZ   = (atten[a] / 100) / (gain[g] / 100)
bias = AdminV × TZ + cal[g][a]             (MDSO models: (cal/100 + AdminV) × TZ)
V    = (raw × Ad2V × TZ + bias) × probe
```

`cal` is CH1's or CH2's calibration table, depending on the channel.

On the real ISDS205B, with the inputs open, this leaves offsets of +5 mV
(±100 mV range), −6 mV (±0.5 V), −37 mV (±1 V), −13 mV (±2 V) and −0.12 V
(±5 V): 1–3 ADC steps. That also confirms the sign of `cal`: with the
opposite sign, the ±5 V range would read +0.53 V.

### Choosing attenuator and gain for a requested ±range

```
amp   = max(|min|, |max|) / probe
atten = first a with AdmaxV / gain[0] × atten[a] × 0.8 ≥ amp, else the last
target gain = ((AdmaxV − AdminV) / 2) / (amp / (atten[a] / 100))
gain  = the largest step ≤ target gain
```

These choices match the vendor library on the wire. For example, ±5 V gives
×10 with gain 2; ±100 mV gives ×1 with gain 10; ±20 V gives ×10 with gain 1.

### Trigger level

```
V2Ad(v)   = (int)((v / probe − bias) / (Ad2V × TZ))
level_ad  = V2Ad(level)
sense_ad  = V2Ad(level + senseV) − level_ad
senseV    = 0.4 × (requested range span of the channel) / 10      (0.4 division)
value     = (int)(level / probe × 1000)                            (mV)
```

The level frame is sent again whenever the trigger channel's range changes,
because the ADC code of the same voltage changes.

Vendor quirk: the library takes the sense band from CH1's range even when CH2
is the trigger source. With CH1 on ±20 V and CH2 on ±0.5 V it sends a band of
408 ADC codes, more than the whole 8-bit scale. This implementation uses the
trigger channel's own range.

## Open questions

Answered by the ISDS205B(1.1):

* **Protocol version.** It reports 10. Other models are unknown; class names in the full Windows app suggest ISDS205 v7, 210 v7/11, 220 v7 and 2062 v10/11.
* **ISDS205 capture reply.** There is none.
* **Auto trigger.** The ISDS205B has no hardware trigger at all (see "205 class").
* **Slow hosts.** The ISDS205B does not wait for the host: samples it cannot send in time are lost (see "205 class"). A full-speed host gets only about the first thousand samples of a record intact.

Still open:

* **Heartbeat.** The ISDS205B echoes it; whether it is required is unknown. It is sent anyway.
* **210/220 auto trigger.** Whether their firmware triggers by itself in auto mode. If no data arrives by the end of the record plus 250 ms, the core sends a forced trigger.
* **12-bit layout.** The ISDS2062 sample layout is assumed little-endian u16 & 0x0FFF.
* **Not covered.** ISMSO20A/DDSO/HDSO special cases, the MSO20/21 (PID 5662), and the generator, logic analyser and recorder functions (the ISDS205B's recorder lists 32 kSa/s to 24 MSa/s).
