# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
"""The interface <-> console link, through the console's control API (:8082): CONTROL PORTS (Link, below) and LV2
ATOMS (AtomLink, 2026-10-18: meters, curves, patch:Get / patch:Set — POST /plugins/atoms).

    console -> interface   GET /plugins/params?id=<element>&values=1 every POLL_S: the current value of every port
                           (inputs set elsewhere — fiche, scene, macro — and outputs: meters, gain reduction)
    interface -> console   POST /set {sets:[{path: <element path>.params.values.<symbol>, value}], gui: <tag>}: the
                           same path the fiche writes, so the console bounds it, stores it in its document and its
                           journal of scenes / tool memories sees it like any other setting. `gui` = the session's
                           tag (not secret, given by the orchestrator): the console groups the operator's sets of one
                           gesture into ONE event under it, which the orchestrator's operations journal attributes to
                           the user who opened the session (2026-10-18). Same field in /plugins/atoms (patch:Set).

Never in the console's audio thread: the console answers both from its control threads (nice 10).

The interface writes a value continuously while a knob is dragged; the console's answer to the poll that follows
can still carry the value from before. Pushing it back would make the knob jump: a symbol written by the interface
is NOT pushed back to it for HOLD_S, unless the console's value equals what was written (then it is acknowledged).
"""
import json
import re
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
                 clock=time.monotonic, poll_s=POLL_S, gui=""):
        self.base = "http://%s:8082" % console_ip
        self.gui = gui or ""
        self.eid, self.path, self.uri = element_id, element_path, uri
        self.push, self.ended, self.log = push, ended, log or (lambda m: None)
        self.http = http or _http
        self.clock, self.poll_s = clock, poll_s
        self.inputs = set()            # symbols the interface may write (input control ports)
        self.params = []               # the console's description of the ports / parameters (describe)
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
        self.params = [p for p in r.get("params") or [] if isinstance(p, dict)]
        self.inputs = {p.get("symbol") for p in self.params if not p.get("output")}
        return r.get("values") or {}

    def baseline(self, values):
        """VST3 / CLAP: the interface already holds these values (preamble + the console's state): they are not
        pushed; only a value that changes from now on is."""
        for sym, v in (values or {}).items():
            if isinstance(v, (int, float)) and v == v:
                self.sent[sym] = float(v)

    def fetch_state(self):
        """The console's opaque state of this element (POST /plugins/save_state), base64, or "" (refused, absent, too
        slow: the interface then starts from the values alone)."""
        try:
            st, r = self.http("POST", self.base + "/plugins/save_state", {"id": self.eid}, timeout=5.0)
        except Exception as e:                                        # noqa: BLE001
            st, r = 0, {"error": str(e)[:200]}
        if st == 200 and isinstance(r, dict) and isinstance(r.get("state"), str):
            return r["state"]
        self.log("console state unavailable (%s %s): the interface starts from the values" % (st, (r or {}).get("error")
                                                                                              if isinstance(r, dict) else ""))
        return ""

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
                body = {"sets": sets}
                if self.gui:
                    body["gui"] = self.gui
                st, r = self.http("POST", self.base + "/set", body)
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


SYM_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]{0,47}$")
URI_RE = re.compile(r"^[\x21-\x7e]{1,1024}$")
B64_RE = re.compile(r"^[A-Za-z0-9+/]*={0,2}$")
DOWN_B64_MAX = (128 * 1024 + 2) // 3 * 4       # one atom towards the interface (console: PLUG_ATOM_REC_MAX_OUT)
UP_B64_MAX = (16 * 1024 + 2) // 3 * 4          # one atom towards the plugin (console: PLUG_ATOM_REC_MAX_IN)
UP_QUEUE_MAX = 96 * 1024                       # base64 waiting for the next exchange (console: REQ_MAX_B64)
SESS_MAX = 4096


class AtomLink:
    """LV2 ATOMS between the plugin (in the console) and its interface (bobi_ui_host), both ways, through the console's
    POST /plugins/atoms — the same direct path as the port values (container -> console on the cluster network). One
    exchange per period (poll_hz), sooner when the interface has written something: it carries what the interface
    wrote and brings back what the plugin wrote since the last one. Representation and session tables:
    plugins/audio_console/src/atom_wire.py and image/atom_wire.h. Everything received is checked again here (symbol,
    session id, URI, base64 and its size) before a line is written to the interface; bobi_ui_host walks the atom itself.

    `push_line(text)` writes one line to the interface. The session is `sid` (empty = ask the console for a new one);
    losing an answer (error, timeout) may lose table definitions: the session is then restarted on both sides ("r")."""

    def __init__(self, console_ip, element_id, push_line, *, log=None, http=None, clock=time.monotonic, poll_s=POLL_S,
                 gui="", path=""):
        self.base = "http://%s:8082" % console_ip
        self.gui, self.path = gui or "", path or ""
        self.eid, self.push_line, self.log = element_id, push_line, log or (lambda m: None)
        self.http = http or _http
        self.clock, self.poll_s = clock, poll_s
        self.sid = ""
        self.cond = threading.Condition()
        self.urids, self.msgs, self.queued = {}, [], 0
        self.stopped = False
        self.none = False                 # the plugin has no atom port: nothing to exchange
        self.c = {"exchanges": 0, "errors": 0, "resets": 0, "down_msgs": 0, "down_bytes": 0, "down_refused": 0,
                  "up_msgs": 0, "up_bytes": 0, "up_dropped": 0, "up_refused": 0}
        self.window = []                  # (time, base64 bytes received) of the last second
        self.last_ms = None
        self.console_stats = {}

    # -- interface -> console
    def from_ui(self, words):
        """A `u` or `a` line of bobi_ui_host (split in at most 3 words). False when refused."""
        if len(words) != 3:
            self.c["up_refused"] += 1
            return False
        with self.cond:
            if words[0] == "u":
                try:
                    i = int(words[1])
                except ValueError:
                    i = 0
                if not 1 <= i <= SESS_MAX or not URI_RE.match(words[2]):
                    self.c["up_refused"] += 1
                    return False
                self.urids[str(i)] = words[2]
                return True
            if words[0] == "a":
                b = words[2]
                if not SYM_RE.match(words[1]) or len(b) > UP_B64_MAX or len(b) % 4 or not B64_RE.match(b):
                    self.c["up_refused"] += 1
                    return False
                if self.queued + len(b) > UP_QUEUE_MAX:
                    self.c["up_dropped"] += 1            # the console is not keeping up: dropped, never waited for
                    return False
                self.msgs.append([words[1], b])
                self.queued += len(b)
                self.cond.notify()
                return True
        self.c["up_refused"] += 1
        return False

    # -- console -> interface
    def apply(self, r):
        """Answer of one exchange -> lines for the interface. Returns False when the plugin has no atom port."""
        if not isinstance(r, dict):
            return True
        if r.get("ports") == [] or r.get("s") is None:
            self.none = True
            return False
        s = r.get("s")
        if not isinstance(s, str) or len(s) > 64:
            return True
        if r.get("reset") and self.sid:
            self.push_line("r")                          # the console started a new session: forget both tables
            self.c["resets"] += 1
        self.sid = s
        urids = r.get("urids") if isinstance(r.get("urids"), dict) else {}
        for k in sorted(urids, key=lambda x: int(x) if str(x).isdigit() else 0)[:SESS_MAX]:
            u = urids[k]
            if str(k).isdigit() and 1 <= int(k) <= SESS_MAX and isinstance(u, str) and URI_RE.match(u):
                self.push_line("u %d %s" % (int(k), u))
            else:
                self.c["down_refused"] += 1
        got = 0
        for m in r.get("msgs") if isinstance(r.get("msgs"), list) else []:
            if not (isinstance(m, list) and len(m) == 2 and isinstance(m[0], str) and isinstance(m[1], str)
                    and SYM_RE.match(m[0]) and len(m[1]) <= DOWN_B64_MAX and len(m[1]) % 4 == 0 and B64_RE.match(m[1])):
                self.c["down_refused"] += 1
                continue
            self.push_line("a %s %s" % (m[0], m[1]))
            self.c["down_msgs"] += 1
            got += len(m[1])
        self.c["down_bytes"] += got
        now = self.clock()
        self.window = [w for w in self.window if now - w[0] <= 1.0] + [(now, got)]
        if isinstance(r.get("stats"), dict):
            self.console_stats = r["stats"]
        return True

    def restart(self):
        """An answer was lost: definitions may be lost with it. New session on both sides."""
        if self.sid:
            self.push_line("r")
            self.c["resets"] += 1
        self.sid = ""

    def loop(self):
        while not self.stopped:
            with self.cond:
                if not self.msgs:
                    self.cond.wait(self.poll_s)
                if self.stopped:
                    return
                urids, msgs, self.urids, self.msgs, self.queued = self.urids, self.msgs, {}, [], 0
            body = {"id": self.eid, "s": self.sid, "urids": urids, "msgs": msgs}
            if self.gui and msgs:
                body["gui"], body["path"] = self.gui, self.path
            t0 = self.clock()
            try:
                st, r = self.http("POST", self.base + "/plugins/atoms", body)
            except Exception as e:                                    # noqa: BLE001
                st, r = 0, {"error": str(e)[:200]}
            self.last_ms = round((self.clock() - t0) * 1e3, 2)
            self.c["exchanges"] += 1
            if st == 200:
                self.c["up_msgs"] += len(msgs)
                self.c["up_bytes"] += sum(len(m[1]) for m in msgs)
                if not self.apply(r):
                    return                                            # no atom port on this plugin
            else:
                self.c["errors"] += 1
                if self.c["errors"] in (1, 30) or self.c["errors"] % 600 == 0:
                    self.log("atoms: console answered %s (%s)" % (st, (r or {}).get("error") if isinstance(r, dict) else ""))
                self.restart()
                time.sleep(0.5)
            dt = self.poll_s - (self.clock() - t0)
            if dt > 0 and not self.msgs:
                with self.cond:
                    if not self.msgs and not self.stopped:
                        self.cond.wait(dt)

    def status(self):
        now = self.clock()
        return dict(self.c, sid=bool(self.sid), none=self.none, last_ms=self.last_ms,
                    down_b64_bytes_s=sum(w[1] for w in self.window if now - w[0] <= 1.0),
                    console={k: self.console_stats.get(k) for k in ("out_msgs", "out_bytes", "rate_dropped", "in_msgs",
                                                                     "in_full", "in_bad", "in_unknown_uri", "patch_set",
                                                                     "rate_out_bytes_s", "host")})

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
