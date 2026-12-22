#!/usr/bin/env python3
"""Simulated Instrustar ISDS device (D4A2:5661, "Ver5" protocol) for driving the
vendor libvdso.so inside the test container. Logs every bulk transfer."""
import math
import os
import queue
import random
import socket
import struct
import sys
import threading
import time

SOCK = os.environ.get("DEVSIM_SOCK", "/tmp/devsim.sock")
LOG = open(os.environ.get("DEVSIM_LOG", "/work/devsim.log"), "w", buffering=1)
T0 = time.time()

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import devmodel  # noqa: E402  (capability block + command responses live here)

ctrl_q = queue.Queue()   # EP 0x81 responses
data_q = queue.Queue()   # EP 0x82 sample data


def log(msg):
    LOG.write("%8.3f %s\n" % (time.time() - T0, msg))


def hx(b, n=64):
    s = b[:n].hex(" ")
    return s + (" ..(%d)" % len(b) if len(b) > n else "")


class State:
    phase = "reset"


dev = devmodel.Device()


def on_out(ep, data):
    log("OUT ep%02x len=%d: %s" % (ep, len(data), hx(data)))
    for kind, payload in dev.on_out(bytes(data)):
        if kind == "ctrl":
            log("  -> queue ctrl len=%d: %s" % (len(payload), hx(payload)))
            ctrl_q.put(payload)
        elif kind == "data":
            log("  -> queue data len=%d" % len(payload))
            data_q.put(payload)


def handle(conn):
    try:
        hdr = b""
        while len(hdr) < 10:
            c = conn.recv(10 - len(hdr))
            if not c:
                return
            hdr += c
        typ = chr(hdr[0]); ep = hdr[1]
        length, timeout = struct.unpack("<iI", hdr[2:10])
        if typ == "M":
            txt = b""
            while len(txt) < length:
                txt += conn.recv(length - len(txt))
            log("=== " + txt.decode(errors="replace"))
            conn.sendall(struct.pack("<i", 0))
            return
        if typ == "O":
            data = b""
            while len(data) < length:
                c = conn.recv(length - len(data))
                if not c:
                    break
                data += c
            on_out(ep, data)
            conn.sendall(struct.pack("<i", 0))
            return
        # IN
        q = ctrl_q if ep == 0x81 else data_q
        try:
            payload = q.get(timeout=max(timeout, 1) / 1000.0)
        except queue.Empty:
            conn.sendall(struct.pack("<ii", -7, 0))  # LIBUSB_ERROR_TIMEOUT
            return
        if len(payload) > length:
            # split oversized payloads across reads
            rest = payload[length:]
            payload = payload[:length]
            # push the remainder back to the front
            with q.mutex:
                q.queue.appendleft(rest)
        log("IN  ep%02x max=%d -> %d: %s" % (ep, length, len(payload), hx(payload, 32)))
        conn.sendall(struct.pack("<ii", 0, len(payload)) + payload)
    except Exception as e:  # keep the simulator alive
        log("handler error: %r" % e)
    finally:
        conn.close()


def main():
    try:
        os.unlink(SOCK)
    except FileNotFoundError:
        pass
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(SOCK)
    s.listen(64)
    log("devsim listening on %s" % SOCK)
    while True:
        conn, _ = s.accept()
        threading.Thread(target=handle, args=(conn,), daemon=True).start()


if __name__ == "__main__":
    main()
