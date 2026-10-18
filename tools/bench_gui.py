#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
"""Bench of the native interface path (run by hand, needs a live plugin_gui service and a console).

    bench_gui.py BASE CONSOLE_IP ELEMENT_PATH URI MODE [args]
      BASE         http://<plugin_gui>:8082  (direct)  or a relay that mimics the orchestrator's (same paths)
      MODE shot OUT.png                     the interface as the browser would compose it
      MODE drag X Y SYMBOL [N]              N drag steps of 4 px: gesture -> picture (frame touching the knob) and
                                            gesture -> value read back from the console (/plugins/params?values=1)
      MODE set X Y SYMBOL V1 V2 [N]         value set on the console (/set) -> picture of the knob redrawn
      MODE rate SECONDS                     frames / bytes per second with no input (meters, graphs)
The session is opened with /open (console key "bench") and closed at the end.
"""
import io
import json
import socket
import statistics
import struct
import sys
import threading
import time
import urllib.parse
import urllib.request

HDR = struct.Struct(">BBHHHHI")


def http(method, url, body=None, raw=None, timeout=5):
    data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
    req = urllib.request.Request(url, data=data, method=method,
                                 headers={"Content-Type": "application/octet-stream" if raw is not None else "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            b = r.read()
            return r.status, (json.loads(b) if b and raw is None else b)
    except urllib.error.HTTPError as e:
        return e.code, e.read()


class Viewer(threading.Thread):
    def __init__(self, url):
        super().__init__(daemon=True)
        u = urllib.parse.urlparse(url)
        self.sock = socket.create_connection((u.hostname, u.port or 80))
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.sendall(("GET %s?%s HTTP/1.0\r\nHost: x\r\n\r\n" % (u.path, u.query)).encode())
        self.buf = b""
        self.frames = []          # (t, type, x, y, w, h, len)
        self.img = None
        self.hello = None
        self.bytes = 0
        self.lock = threading.Lock()
        self.closed = None

    def _need(self, n):
        while len(self.buf) < n:
            d = self.sock.recv(1 << 20)
            if not d:
                raise EOFError
            self.buf += d
            self.bytes += len(d)

    def run(self):
        from PIL import Image
        self._need(4)
        while b"\r\n\r\n" not in self.buf:
            self._need(len(self.buf) + 1)
        self.buf = self.buf.split(b"\r\n\r\n", 1)[1]
        try:
            while True:
                self._need(HDR.size)
                t, _, x, y, w, h, n = HDR.unpack(self.buf[:HDR.size])
                self._need(HDR.size + n)
                p = self.buf[HDR.size:HDR.size + n]
                self.buf = self.buf[HDR.size + n:]
                now = time.monotonic()
                if t == 1:
                    self.hello = json.loads(p)
                    self.img = Image.new("RGB", (self.hello["w"], self.hello["h"]))
                elif t in (2, 3) and self.img is not None:
                    with self.lock:
                        self.img.paste(Image.open(io.BytesIO(p)).convert("RGB"), (x, y))
                elif t == 4 and self.img is not None:
                    with self.lock:
                        im = Image.new("RGB", (w, h)); im.paste(self.img, (0, 0)); self.img = im
                elif t == 9:
                    self.closed = json.loads(p)
                    return
                with self.lock:
                    self.frames.append((now, t, x, y, w, h, n))
        except (EOFError, OSError):
            return


def main():
    base, cip, path, uri, mode = sys.argv[1:6]
    a = sys.argv[6:]
    eid = path.rsplit(".", 1)[-1]
    st, o = http("POST", base + "/open", {"console": "bench", "console_ip": cip, "element": eid, "path": path,
                                         "uri": uri, "user": "bench"}, timeout=30)
    if st != 200:
        sys.exit("open: %s %s" % (st, o))
    q = "sid=%s&console=bench" % o["sid"]
    hb = threading.Event()

    def beat():
        while not hb.wait(3):
            http("POST", base + "/heartbeat", {"sid": o["sid"], "console": "bench"})
    threading.Thread(target=beat, daemon=True).start()
    v = Viewer(base + "/view?" + q)
    v.start()
    time.sleep(1.5)

    def ptr(mask, x, y):
        http("POST", base + "/input?" + q, raw=struct.pack(">BBHH", 1, mask, x, y))

    def console_value(sym):
        s, r = http("GET", "http://%s:8082/plugins/params?id=%s&values=1" % (cip, eid))
        return (r.get("values") or {}).get(sym)
    import os
    if os.environ.get("BENCH_CLICK"):                 # e.g. close a plugin's own first-run dialog
        cx, cy = (int(c) for c in os.environ["BENCH_CLICK"].split(","))
        ptr(0, cx, cy); time.sleep(0.05); ptr(1, cx, cy); time.sleep(0.05); ptr(0, cx, cy); time.sleep(0.8)
    try:
        if mode == "shot":
            time.sleep(1.0)
            with v.lock:
                v.img.save(a[0])
            print("saved", a[0], v.hello)
        elif mode == "drag":
            X, Y, sym = int(a[0]), int(a[1]), a[2]
            n = int(a[3]) if len(a) > 3 else 20
            ptr(0, X, Y); time.sleep(0.1); ptr(1, X, Y); time.sleep(0.3)
            lat_img, lat_val, y = [], [], Y
            for i in range(n):
                y += -4 if (i // 10) % 2 == 0 else 4
                before = console_value(sym)
                k0 = len(v.frames)
                t0 = time.monotonic()
                ptr(1, X, y)
                got_img = got_val = None
                while time.monotonic() - t0 < 1.0 and (got_img is None or got_val is None):
                    with v.lock:
                        fr = v.frames[k0:]
                    for (t, ty, fx, fy, fw, fh, _) in fr:
                        if got_img is None and ty in (2, 3) and fx < X + 80 and fx + fw > X - 80 and fy < Y + 80 and fy + fh > Y - 80:
                            got_img = (t - t0) * 1e3
                    if got_val is None:
                        cv = console_value(sym)
                        if cv is not None and before is not None and abs(cv - before) > 1e-9:
                            got_val = (time.monotonic() - t0) * 1e3
                    time.sleep(0.002)
                if got_img is not None: lat_img.append(got_img)
                if got_val is not None: lat_val.append(got_val)
                time.sleep(0.25)
            ptr(0, X, y)
            for name, l in (("gesture->picture", lat_img), ("gesture->value in console", lat_val)):
                l.sort()
                print("%s: n=%d median=%.1f ms p90=%.1f max=%.1f" % (name, len(l), statistics.median(l), l[int(len(l) * .9) - 1], l[-1]) if l else name + ": none")
        elif mode == "set":
            X, Y, sym, v1, v2 = int(a[0]), int(a[1]), a[2], float(a[3]), float(a[4])
            n = int(a[5]) if len(a) > 5 else 16
            lat = []
            path_v = path + ".params.values." + sym
            for i in range(n):
                k0 = len(v.frames)
                t0 = time.monotonic()
                http("POST", "http://%s:8082/set" % cip, {"path": path_v, "value": v1 if i % 2 == 0 else v2})
                while time.monotonic() - t0 < 1.0:
                    with v.lock:
                        fr = v.frames[k0:]
                    hit = [t for (t, ty, fx, fy, fw, fh, _) in fr if ty in (2, 3) and fx < X + 60 and fx + fw > X - 60 and fy < Y + 60 and fy + fh > Y - 60]
                    if hit:
                        lat.append((hit[0] - t0) * 1e3)
                        break
                    time.sleep(0.002)
                time.sleep(0.3)
            lat.sort()
            print("console value -> picture: n=%d median=%.1f ms p90=%.1f max=%.1f" % (len(lat), statistics.median(lat), lat[int(len(lat) * .9) - 1], lat[-1]) if lat else "none")
        elif mode == "level":
            # a MEASURE interface (meter): an upstream setting (trim) is changed on the console; latency = first
            # picture after the change, and when the meter's OUTPUT port moved in the console (the DSP side)
            setp, v1, v2, sym = a[0], float(a[1]), float(a[2]), a[3]
            n = int(a[4]) if len(a) > 4 else 10
            lat_img, lat_dsp = [], []
            for i in range(n):
                before = console_value(sym)
                k0 = len(v.frames)
                t0 = time.monotonic()
                http("POST", "http://%s:8082/set" % cip, {"path": setp, "value": v1 if i % 2 == 0 else v2})
                gi = gd = None
                while time.monotonic() - t0 < 1.0 and (gi is None or gd is None):
                    with v.lock:
                        fr = [f for f in v.frames[k0:] if f[1] in (2, 3)]
                    if gi is None and fr:
                        gi = (fr[0][0] - t0) * 1e3
                    if gd is None:
                        cv = console_value(sym)
                        if cv is not None and before is not None and abs(cv - before) > 0.05 * max(abs(before), 1e-3):
                            gd = (time.monotonic() - t0) * 1e3
                    time.sleep(0.002)
                if gi is not None: lat_img.append(gi)
                if gd is not None: lat_dsp.append(gd)
                time.sleep(1.5)
            for name, l in (("console setting -> meter picture", lat_img), ("console setting -> meter port moved (DSP)", lat_dsp)):
                l.sort()
                print("%s: n=%d median=%.1f ms p90=%.1f max=%.1f" % (name, len(l), statistics.median(l), l[int(len(l) * .9) - 1], l[-1]) if l else name + ": none")
        elif mode == "rate":
            secs = float(a[0])
            k0, b0, t0 = len(v.frames), v.bytes, time.monotonic()
            time.sleep(secs)
            el = time.monotonic() - t0
            fr = [f for f in v.frames[k0:] if f[1] in (2, 3)]
            print("idle: %.1f frames/s, %.1f kB/s (png %d, jpeg %d)" % (len(fr) / el, (v.bytes - b0) / el / 1e3,
                  sum(1 for f in fr if f[1] == 2), sum(1 for f in fr if f[1] == 3)))
    finally:
        hb.set()
        print("close:", http("POST", base + "/close", {"sid": o["sid"], "console": "bench"}))
        time.sleep(0.5)
        print("viewer closed frame:", v.closed)


if __name__ == "__main__":
    main()
