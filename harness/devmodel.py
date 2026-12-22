"""Device model for the simulated Instrustar scope. Builds the handshake/capability
blocks exactly as the vendor library parses them, and answers commands."""
import math
import os
import random
import struct

RESET = bytes([0xFF] * 5 + [0x11, 0x22, 0x33, 0x44, 0x55])


def be16(v):
    return struct.pack(">H", v & 0xFFFF)


def be32(v):
    return struct.pack(">i", v) if v < 0 else struct.pack(">I", v)


class Device:
    def __init__(self):
        e = os.environ.get
        self.proto = int(e("SIM_PROTO", "10"))
        self.manu = e("SIM_MANU", "instrustar").encode()
        self.model = e("SIM_MODEL", "ISDS205B").encode()
        self.hw = int(e("SIM_HW", "7"))
        self.sw = int(e("SIM_SW", "1"))
        self.phase = "reset"
        self.rates = [int(x) for x in e("SIM_RATES", "11718,23437,46875,93750,187500,375000,750000,1500000,3000000,6000000,12000000,24000000,48000000").split(",")]
        self.bits = int(e("SIM_BITS", "8"))
        self.sign = int(e("SIM_SIGN", "0"))
        self.atten = [100, 1000]            # x1.00, x10.00 (u16 /100)
        self.bias_mv = 1000
        # per gain step: (gainL/100, [rangeL per atten in mV], gainR/100, [rangeR per atten in mV])
        self.gains = [
            (100, [12, -40], 100, [-7, 25]),
            (200, [6, -20], 200, [-4, 13]),
            (500, [3, -9], 500, [-2, 6]),
            (1000, [1, -4], 1000, [-1, 3]),
        ]
        self.adc_cal = []
        self.mem_k = int(e("SIM_MEMK", "64"))
        self.min_uv = 1000
        self.in_min_mv, self.in_max_mv = -50000, 50000
        self.trig_types = 3
        self.trig_styles = 0x07
        self.trig_src = 0x06
        self.pretrig = 1
        self.triglevel = 1
        self.sense = 1
        self.force = 1
        self.holdoff = 1
        self.ext_types = 0
        self.ext_styles = 0
        self.acdc = 1
        self.tail = bytes.fromhex(e("SIM_TAIL", "")) if e("SIM_TAIL") else b""
        self.id0, self.id1 = 0x12345678, 0x9ABCDEF0
        self.sample = self.rates[0]
        self.capture_len = 0

    # ---------------- handshake ----------------
    def osc_block(self):
        b = bytearray([0x02, 2, 0x01, 0x02])
        b.append(len(self.rates))
        if self.proto > 9:
            # ver>9: each rate = data_array[idx] / divisor (2 bytes)
            for i, r in enumerate(self.rates):
                b += bytes([i, 1])
        else:
            for r in self.rates:
                b += be32(r)
        b.append(self.bits)
        b.append(self.sign)
        b += be32(-1000) + be32(1000)            # "real voltage of sample value" V*1000
        if self.proto > 6:
            b.append(len(self.atten))
            for a in self.atten:
                b += be16(a)
        else:
            b += be16(self.atten[0])
        b += be16(self.bias_mv)
        b.append(len(self.gains))
        for gl, rl, gr, rr in self.gains:
            b += be16(gl)
            for v in rl[:len(self.atten)]:
                b += be32(v)
            b += be16(gr)
            for v in rr[:len(self.atten)]:
                b += be32(v)
        if self.proto > 6:
            b.append(len(self.adc_cal))
            for v in self.adc_cal:
                b += bytes(v)
        b += be16(self.mem_k)
        b += be16(self.min_uv)
        b += be32(self.in_min_mv) + be32(self.in_max_mv)
        b.append(self.trig_types)
        b += be32(self.trig_styles) if self.proto > 9 else be16(self.trig_styles)
        b.append(self.trig_src)
        b.append(self.pretrig)
        b.append(self.triglevel)
        if self.proto > 9:
            b += bytes([self.sense, self.force, self.holdoff])
        if self.proto > 5:
            b += bytes([self.ext_types, self.ext_styles])
        if self.proto > 6:
            b.append(self.acdc)
        b += self.tail
        return bytes(b)

    def info_block(self):
        b = bytearray([self.proto])
        b += self.manu.ljust(16, b"\0")[:16]
        b += self.model.ljust(16, b"\0")[:16]
        b += bytes([self.hw, self.sw])
        if self.proto > 9:
            b.append(len(self.rates))            # data array count
            for r in self.rates:
                b += be32(r)
        b.append(1)                              # number of functions
        b.append(0x02)                           # bitmask: oscilloscope
        b += self.osc_block()
        if self.proto > 9:
            b += struct.pack("<II", self.id0, self.id1)
        return bytes(b)

    # ---------------- commands ----------------
    def on_out(self, d):
        if d == RESET:
            self.phase = "hs1"
            return [("ctrl", RESET)]
        if self.phase == "hs1" and len(d) == 5:
            self.R = d
            self.D = bytes(random.randrange(256) for _ in range(5))
            self.phase = "hs2"
            return [("ctrl", self.D)]
        if self.phase == "hs2" and len(d) == 10:
            self.phase = "hs3"
            return [("ctrl", self.info_block())]
        if self.phase == "hs3" and d == b"\xaa":
            self.phase = "run"
            return [("ctrl", b"\xaa")]
        if self.phase != "run" or len(d) < 8:
            return []
        return self.command(d)

    def value(self, d):
        return struct.unpack(">I" if self.proto > 9 else "<I", d[3:7])[0]

    def command(self, d):
        fid, tgt, cmd = d[0], d[1], d[2]
        if fid == 0x00 and cmd == 0xFE:          # heartbeat
            return [("ctrl", bytes(d[:8]))]
        if fid == 0x02 and cmd == 0x02:          # sample/capture
            n = self.value(d)
            self.capture_len = n
            pos = n // 2 if n else 0
            resp = []
            if not os.environ.get("SIM_NOREPLY02"):
                resp.append(("ctrl", bytes([fid, tgt, cmd, 0x01]) + struct.pack(">I", pos) + bytes([0x01, 0x80, 0x80])))
            if self.proto <= 10:
                if os.environ.get("SIM_DATAFIRST"):
                    resp.insert(0, ("data", self.waveform(n)))
                else:
                    resp.append(("data", self.waveform(n)))
            return resp
        if fid == 0x02 and cmd == 0x03:          # read data (proto > 10)
            return [("ctrl", bytes([fid, tgt, cmd, 0x01])), ("data", self.waveform(self.capture_len))]
        return [("ctrl", bytes([fid, tgt, cmd, 0x01]))]

    def waveform(self, n=1024):
        # 205-class layout: interleaved CH1,CH2 bytes; host skips 1028 pairs at
        # the start and 1024 at the end -> total pairs = n + 2052
        mode = os.environ.get("SIM_WAVE", "sine")
        out = bytearray()
        for i in range(n):
            if mode == "ramp":
                a = i & 0xFF; b = 255 - a
            else:
                a = 128 + int(100 * math.sin(2 * math.pi * i / 100))
                b = 128 + (60 if (i // 50) % 2 else -60)
            out += bytes([a & 0xFF, b & 0xFF])
        return bytes(out)
