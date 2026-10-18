# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
"""Capture of a private display and its re-encoding for the browser.

x11vnc (local unix socket, never a network port) watches the X display and sends RAW rectangles; this client keeps
the framebuffer, tracks what changed, and the viewer stream sends the changed areas as PNG (small areas: knobs,
text — exact) or JPEG (large moving areas: graphs), a JPEG area being re-sent in PNG once it has stopped moving.
Why not relay RFB itself to a noVNC page: the orchestrator relays streams over plain HTTP (no WebSocket under
Waitress, app/plugin_streams.py), and RAW over the network is 4 MB per full screen — the re-encoding is where
the bandwidth is decided, so it is done here, where the pixels are.

Wire format of the view stream (big endian), one frame = 14-byte header + payload:
    type u8, flags u8, x u16, y u16, w u16, h u16, len u32
    0 KEEPALIVE   nothing changed for 1 s (the orchestrator relay times out after 3 s of silence)
    1 HELLO       payload JSON {w, h, ui_w, ui_h, source, fixed, clipped, uri, name}: size of the shown area (w x h;
                  ui_w x ui_h = the interface's own, larger only when clipped by the screen), where it comes from
                  (service.SIZE_SOURCES), (re)draw everything
    2 PNG / 3 JPEG  an image of rectangle (x, y, w, h)
    4 SIZE        the interface resized itself: w x h, payload the same size JSON as HELLO (0.1.3; empty before)
    9 CLOSED      payload JSON {reason, by?, uri?, element?}: the session ended, the stream stops
Input (POST body): a sequence of 6-byte events: 1 = pointer (mask u8, x u16, y u16), 2 = key (down u8, keysym u32
as 2 x u16 — big endian u32 split for alignment-free parsing).
"""
import io
import json
import socket
import struct
import threading
import time

HDR = struct.Struct(">BBHHHHI")
T_KEEPALIVE, T_HELLO, T_PNG, T_JPEG, T_SIZE, T_CLOSED = 0, 1, 2, 3, 4, 9
JPEG_MIN_AREA = 40000            # px: below, PNG (exact, small); above, JPEG (a moving graph)
JPEG_QUALITY = 80
REFINE_AFTER_S = 0.3             # a JPEG area that stopped moving is re-sent in PNG
MAX_RECTS = 8                    # beyond, one bounding box
EV_SIZE = 6


def frame(t, x=0, y=0, w=0, h=0, payload=b"", flags=0):
    return HDR.pack(t, flags, x, y, w, h, len(payload)) + payload


def closed_frame(info):
    return frame(T_CLOSED, payload=json.dumps(info or {}).encode())


def parse_input(body):
    """-> list of ('ptr', mask, x, y) | ('key', down, keysym). Truncated tail ignored, unknown types skipped."""
    out = []
    for k in range(0, len(body) - EV_SIZE + 1, EV_SIZE):
        t, a, b, c = struct.unpack_from(">BBHH", body, k)
        if t == 1:
            out.append(("ptr", a & 0x7F, b, c))
        elif t == 2:
            out.append(("key", 1 if a else 0, (b << 16) | c))
    return out


def merge(rects, W, H):
    """Clip to W x H, drop empties, collapse to one bounding box when it costs little or there are too many."""
    rs = []
    for x, y, w, h in rects:
        x0, y0, x1, y1 = max(0, x), max(0, y), min(W, x + w), min(H, y + h)
        if x1 > x0 and y1 > y0:
            rs.append((x0, y0, x1 - x0, y1 - y0))
    if len(rs) <= 1:
        return rs
    bx0 = min(r[0] for r in rs); by0 = min(r[1] for r in rs)
    bx1 = max(r[0] + r[2] for r in rs); by1 = max(r[1] + r[3] for r in rs)
    barea = (bx1 - bx0) * (by1 - by0)
    if len(rs) > MAX_RECTS or barea <= 1.5 * sum(r[2] * r[3] for r in rs):
        return [(bx0, by0, bx1 - bx0, by1 - by0)]
    return rs


class Capture:
    """RFB client of ONE x11vnc, over its unix socket. Thread `run()`; `mark_all()` / `take()` for the viewer."""

    def __init__(self, sock_path, log=None):
        self.path, self.log = sock_path, log or (lambda m: None)
        self.sock = None
        self.W = self.H = 0
        self.fb = bytearray()
        self.lock = threading.Lock()
        self.cond = threading.Condition(self.lock)
        self.dirty = []
        self.ui = (0, 0)                # interface size: everything outside is never sent
        self.want = threading.Event()   # a viewer is attached: ask x11vnc for updates
        self.stopped = False
        self.updates = 0

    # -- socket
    def _recv(self, n):
        b = bytearray(n)
        mv, got = memoryview(b), 0
        while got < n:
            r = self.sock.recv_into(mv[got:], n - got)
            if r == 0:
                raise EOFError("x11vnc closed")
            got += r
        return b

    def connect(self, timeout=5.0):
        t_end = time.monotonic() + timeout
        while True:
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.connect(self.path)
                break
            except OSError:
                s.close()
                if time.monotonic() > t_end:
                    raise
                time.sleep(0.05)
        self.sock = s
        ver = self._recv(12)
        if not ver.startswith(b"RFB "):
            raise ValueError("not an RFB server")
        s.sendall(b"RFB 003.008\n")
        n = self._recv(1)[0]
        types = self._recv(n) if n else b""
        if 1 not in types:
            raise ValueError("x11vnc asks for a password")
        s.sendall(b"\x01")
        if struct.unpack(">I", self._recv(4))[0] != 0:
            raise ValueError("RFB security failed")
        s.sendall(b"\x01")                                       # shared
        self.W, self.H = struct.unpack(">HH", self._recv(4))
        self._recv(16)
        self._recv(struct.unpack(">I", self._recv(4))[0])
        # 32 bpp, depth 24, little endian, true colour, R<<16 G<<8 B: bytes B G R X in memory
        s.sendall(struct.pack(">BxxxBBBBHHHBBBxxx", 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
        encs = [0, 1, -223]                                     # raw, copyrect, desktop size
        s.sendall(struct.pack(">BxH", 2, len(encs)) + b"".join(struct.pack(">i", e) for e in encs))
        with self.lock:
            self.fb = bytearray(self.W * self.H * 4)
        self.request(False)

    def request(self, incremental=True):
        self.sock.sendall(struct.pack(">BBHHHH", 3, 1 if incremental else 0, 0, 0, self.W, self.H))

    def pointer(self, mask, x, y):
        try:
            self.sock.sendall(struct.pack(">BBHH", 5, mask, x, y))
        except (OSError, AttributeError):
            pass

    def key(self, down, keysym):
        try:
            self.sock.sendall(struct.pack(">BBxxI", 4, down, keysym))
        except (OSError, AttributeError):
            pass

    # -- viewer side
    def set_ui(self, w, h):
        with self.cond:
            self.ui = (max(1, min(w, self.W or w)), max(1, min(h, self.H or h)))
            self.dirty = [(0, 0) + self.ui]
            self.cond.notify_all()

    def mark_all(self):
        with self.cond:
            self.dirty = [(0, 0) + self.ui]
            self.cond.notify_all()

    def take(self, timeout):
        """Wait for changes (≤ timeout) -> list of (x, y, w, h, raw BGRX bytes of that area) inside the interface."""
        with self.cond:
            if not self.dirty and not self.stopped:
                self.cond.wait(timeout)
            rects = merge(self.dirty, *self.ui)
            self.dirty = []
            out = []
            stride = self.W * 4
            for x, y, w, h in rects:
                buf = bytearray(w * h * 4)
                rw = w * 4
                for r in range(h):
                    o = (y + r) * stride + x * 4
                    buf[r * rw:(r + 1) * rw] = self.fb[o:o + rw]
                out.append((x, y, w, h, bytes(buf)))
            return out

    # -- capture loop
    def run(self):
        try:
            while not self.stopped:
                t = self._recv(1)[0]
                if t == 0:
                    self._update()
                    self.updates += 1
                    # pace: one outstanding request; none at all while no viewer looks (zero capture cost)
                    while not self.want.wait(0.5):
                        if self.stopped:
                            return
                    self.request(True)
                elif t == 1:                                    # colour map: unused in true colour
                    _, n = struct.unpack(">xHH", self._recv(5))
                    self._recv(n * 6)
                elif t == 2:                                    # bell
                    pass
                elif t == 3:                                    # cut text
                    self._recv(3)
                    self._recv(struct.unpack(">I", self._recv(4))[0])
                else:
                    raise ValueError("RFB message %d" % t)
        except (EOFError, OSError, ValueError) as e:
            if not self.stopped:
                self.log("capture ended: %s" % e)
        finally:
            with self.cond:
                self.stopped = True
                self.cond.notify_all()

    def _update(self):
        self._recv(1)
        n = struct.unpack(">H", self._recv(2))[0]
        changed = []
        for _ in range(n):
            x, y, w, h, enc = struct.unpack(">HHHHi", self._recv(12))
            if enc == 0:
                data = self._recv(w * h * 4)
                with self.lock:
                    stride, rw = self.W * 4, w * 4
                    for r in range(h):
                        o = (y + r) * stride + x * 4
                        self.fb[o:o + rw] = data[r * rw:(r + 1) * rw]
                changed.append((x, y, w, h))
            elif enc == 1:
                sx, sy = struct.unpack(">HH", self._recv(4))
                with self.lock:
                    stride, rw = self.W * 4, w * 4
                    rows = [bytes(self.fb[(sy + r) * stride + sx * 4:(sy + r) * stride + sx * 4 + rw]) for r in range(h)]
                    for r in range(h):
                        o = (y + r) * stride + x * 4
                        self.fb[o:o + rw] = rows[r]
                changed.append((x, y, w, h))
            elif enc == -223:
                with self.lock:
                    self.W, self.H = w, h
                    self.fb = bytearray(w * h * 4)
                changed.append((0, 0, w, h))
            else:
                raise ValueError("RFB encoding %d" % enc)
        if changed:
            with self.cond:
                self.dirty.extend(changed)
                self.cond.notify_all()

    def stop(self):
        self.stopped = True
        self.want.set()
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except (OSError, AttributeError):
            pass
        with self.cond:
            self.cond.notify_all()


def encode(x, y, w, h, raw, lossless=False):
    """-> (type, payload). PIL is in the image (bobi-compute)."""
    from PIL import Image
    im = Image.frombuffer("RGB", (w, h), raw, "raw", "BGRX", 0, 1)
    b = io.BytesIO()
    if not lossless and w * h >= JPEG_MIN_AREA:
        im.save(b, "JPEG", quality=JPEG_QUALITY)
        return T_JPEG, b.getvalue()
    im.save(b, "PNG", compress_level=1)
    return T_PNG, b.getvalue()
