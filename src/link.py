# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
"""The interface <-> console link, by CONTROL PORTS only, through the console's control API (:8082).

    console -> interface   GET /plugins/params?id=<element>&values=1 every POLL_S: the current value of every port
                           (inputs set elsewhere — fiche, scene, macro — and outputs: meters, gain reduction)
    interface -> console   POST /set {sets:[{path: <element path>.params.values.<symbol>, value}]}: the same path
                           the fiche writes, so the console bounds it, stores it in its document and its journal
                           of scenes / tool memories sees it like any other setting

Never in the console's audio thread: the console answers both from its control threads (nice 10).

The interface writes a value continuously while a knob is dragged; the console's answer to the poll that follows
can still carry the value from before. Pushing it back would make the knob jump: a symbol written by the interface
is NOT pushed back to it for HOLD_S, unless the console's value equals what was written (then it is acknowledged).
"""
import json
import threading
import time
import urllib.error
import urllib.request

POLL_S = 1 / 30
HOLD_S = 0.4
EPS = 1e-6


def same(a, b):
    return abs(a - b) <= EPS * max(1.0, abs(a), abs(b))


class Link:
    """`push(symbol, value)` writes a line to the interface; `ended(reason)` tells the session it must stop."""

    def __init__(self, console_ip, element_id, element_path, uri, push, ended, *, log=None, http=None,
                 clock=time.monotonic, poll_s=POLL_S):
        self.base = "http://%s:8082" % console_ip
        self.eid, self.path, self.uri = element_id, element_path, uri
        self.push, self.ended, self.log = push, ended, log or (lambda m: None)
        self.http = http or _http
        self.clock, self.poll_s = clock, poll_s
        self.inputs = set()            # symbols the interface may write (input control ports)
        self.sent = {}                 # symbol -> last value given to the interface
        self.written = {}              # symbol -> (value, time) last written by the interface
        self.pending = {}              # symbol -> value waiting to be posted
        self.cond = threading.Condition()
        self.stopped = False
        self.sets_posted = self.polls = self.errors = self.pushed = 0
        self.last_set_ms = None        # duration of the last /set round trip (console hop), for the status

    # -- describe
    def describe(self):
        """First read: the ports (input / output) and their values. Raises when the element is not this plugin."""
        st, r = self.http("GET", "%s/plugins/params?id=%s" % (self.base, self.eid))
        if st == 404:
            raise LookupError("element_gone")
        if st != 200:
            raise LookupError("console_unreachable")
        if r.get("uri") != self.uri:
            raise LookupError("plugin_changed")
        self.inputs = {p["symbol"] for p in r.get("params") or [] if not p.get("output")}
        return r.get("values") or {}

    def apply_values(self, values, now=None):
        """Console values -> interface, minus what the interface is itself moving (HOLD_S)."""
        now = self.clock() if now is None else now
        for sym, v in values.items():
            if not isinstance(v, (int, float)):
                continue
            v = float(v)
            w = self.written.get(sym)
            if w is not None:
                if same(v, w[0]):
                    self.written.pop(sym, None)          # acknowledged by the console
                elif now - w[1] < HOLD_S:
                    continue                             # stale answer while the knob moves
                else:
                    self.written.pop(sym, None)          # the console kept another value (bounded): show it
            prev = self.sent.get(sym)
            if prev is not None and same(prev, v):
                continue
            self.sent[sym] = v
            self.pushed += 1
            self.push(sym, v)

    def from_ui(self, sym, value, now=None):
        """A value written by the interface. Only input ports, finite values."""
        if sym not in self.inputs or value != value or value in (float("inf"), float("-inf")):
            return False
        now = self.clock() if now is None else now
        with self.cond:
            self.written[sym] = (value, now)
            self.sent[sym] = value
            self.pending[sym] = value
            self.cond.notify()
        return True

    # -- threads
    def poll_loop(self):
        miss = 0
        while not self.stopped:
            t0 = self.clock()
            try:
                st, r = self.http("GET", "%s/plugins/params?id=%s&values=1" % (self.base, self.eid))
            except Exception as e:                                    # noqa: BLE001
                st, r = 0, {"error": str(e)}
            self.polls += 1
            if st == 404:
                return self.ended("element_gone")
            if st == 200 and r.get("uri") not in (None, self.uri):
                return self.ended("plugin_changed")
            if st == 200:
                miss = 0
                self.apply_values(r.get("values") or {})
            else:
                miss += 1
                self.errors += 1
                if miss == 30:
                    self.log("console %s unreachable (%s)" % (self.base, r.get("error") or st))
                if miss >= 300:                                       # ~10 s without the console
                    return self.ended("console_unreachable")
            dt = self.poll_s - (self.clock() - t0)
            if dt > 0:
                time.sleep(dt)

    def set_loop(self):
        while True:
            with self.cond:
                while not self.pending and not self.stopped:
                    self.cond.wait(0.5)
                if self.stopped:
                    return
                batch, self.pending = self.pending, {}
            sets = [{"path": "%s.params.values.%s" % (self.path, k), "value": v} for k, v in batch.items()]
            t0 = time.monotonic()
            try:
                st, r = self.http("POST", self.base + "/set", {"sets": sets})
            except Exception as e:                                    # noqa: BLE001
                st, r = 0, {"error": str(e)}
            self.last_set_ms = round((time.monotonic() - t0) * 1e3, 2)
            self.sets_posted += len(sets)
            if st != 200:
                self.errors += 1
                self.log("console refused %d setting(s): %s" % (len(sets), json.dumps(r)[:200]))

    def stop(self):
        with self.cond:
            self.stopped = True
            self.cond.notify_all()


def _http(method, url, body=None, timeout=2.0):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data, method=method,
                                 headers={"Content-Type": "application/json"} if data else {})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, json.loads(r.read() or b"{}")
    except urllib.error.HTTPError as e:
        try:
            return e.code, json.loads(e.read() or b"{}")
        except ValueError:
            return e.code, {}
