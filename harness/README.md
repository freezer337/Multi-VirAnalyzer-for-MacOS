# Reverse-engineering harness

This is how the protocol was checked against Instrustar's own code without
running any vendor software on the Mac. Instrustar's SDK
([github.com/instrustar-dev/SDK](https://github.com/instrustar-dev/SDK)) ships a
Linux x64 build of its driver library, `libvdso.so`, with debug symbols. The
harness runs that library in a Linux container and replaces `libusb` with a
fake one, so every USB transfer goes to a simulated scope written in Python.

```
driver.cpp ──calls──▶ libvdso.so (Instrustar) ──libusb──▶ fakeusb.c ──socket──▶ devsim.py + devmodel.py
 (scripted API calls)                                     (fake libusb)           (simulated ISDS scope,
                                                                                    logs every transfer)
```

The scripts `t1.txt` … `t4.txt` call the SDK's API, for example `setsample`, `range`,
`trigmode`, `triglevel` and `capture`. `devsim.log` then shows the exact bytes
the vendor library sent for each call. The recording in `recordings/` is the
reference that `tests/test_core.c` compares against.

None of Instrustar's files are included here: `driver.cpp` needs `VdsoLib.h`
and `libvdso.so.1.0` from a checkout of the SDK, mounted at `/sdk`.

## Running it

Docker Desktop on Apple Silicon runs the amd64 container under emulation, which
is fast enough for this. Debuggers cannot attach under emulation, so everything
is learned from the USB traffic and from the disassembly.

```bash
git clone https://github.com/instrustar-dev/SDK /path/to/SDK
docker run -d --name isds-harness --platform linux/amd64 \
  -v "$PWD":/work -v /path/to/SDK:/sdk ubuntu:20.04 sleep infinity
docker exec isds-harness bash -c "apt-get update && apt-get install -y g++ python3 libusb-1.0-0-dev"
docker exec -e SIM_MODEL=ISDS205B isds-harness bash -c "cd /work && ./run.sh t4.txt"
```

Useful simulator switches (environment variables):

| Variable | Effect |
|---|---|
| `SIM_MODEL` | model string in the descriptor, e.g. `ISDS205B`, `ISDS220B` (selects the vendor's code path) |
| `SIM_PROTO` | protocol version byte (default 10) |
| `SIM_NOREPLY02=1` | do not acknowledge the capture command (what an ISDS205 with protocol ≤ 10 expects) |
| `SIM_WAVE=ramp` | ramp instead of sine/square, handy for checking sample order |
