# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
"""Sessions of native plugin interfaces — PURE logic (no process, no socket): tests/verif_plugin_gui.py drives it
with a fake launcher and a fake clock.

Rules decided by the operator (2026-10-18), enforced HERE and nowhere else:
  * ONE interface open at a time PER CONSOLE. Opening another one on the same console closes the previous one
    (whoever opened it); the new opener is told what was closed (`replaced`), the previous viewer is told why
    (`closed.reason = "replaced"`, with who and what).
  * Nothing runs without an open panel: a session whose browser stopped sending its heartbeat is stopped
    (HEARTBEAT_TIMEOUT_S), so is one closed by its panel.
  * A container serves every console that reaches it, within `max_sessions` interfaces at once (each one is a
    display, an interface process and a capture: ~150-250 MB).

A session is addressed by (sid, console key) TOGETHER: the sid is a random 128-bit token, and the console key is
set by the orchestrator from the route it checked the rights on — a sid presented for another console is unknown.
The sid is a SECRET: it is never listed (/status shows the session's `tag`, which is not). The `tag` is given by
the orchestrator at /open; the console journals the operator's sets under it (app/native_gui.py, 2026-10-18).
"""
import secrets
import threading
import time

HEARTBEAT_TIMEOUT_S = 15.0       # the panel beats every 3 s: five missed beats (a tab in the background on iPad)
TOMBSTONE_S = 120.0              # why a session ended stays readable that long (its viewer and heartbeat ask)
DEFAULT_MAX_SESSIONS = 4


class Busy(Exception):
    """Every slot is taken (max_sessions)."""


class Session:
    __slots__ = ("sid", "console", "console_ip", "element_id", "element_path", "uri", "user", "slot", "created",
                 "last_hb", "state", "closed", "rt", "tag")

    def __init__(self, sid, console, console_ip, element_id, element_path, uri, user, slot, now, tag=""):
        self.sid, self.console, self.console_ip, self.tag = sid, console, console_ip, tag
        self.element_id, self.element_path, self.uri, self.user = element_id, element_path, uri, user
        self.slot, self.created, self.last_hb = slot, now, now
        self.state = "starting"        # starting -> open -> closed
        self.closed = None             # {reason, by?, uri?, element?} once closed
        self.rt = None                 # launcher's runtime (processes, threads): opaque here

    def public(self, now):
        return {"tag": self.tag, "console": self.console, "element": self.element_id, "uri": self.uri,
                "user": self.user, "state": self.state, "age_s": round(now - self.created, 1),
                "heartbeat_age_s": round(now - self.last_hb, 1), "slot": self.slot}


class SessionManager:
    """`launcher.start(session)` raises on failure (its message is given back); `launcher.stop(session, reason)`
    must not raise. Both are called WITHOUT the manager's lock (starting a display takes a second)."""

    def __init__(self, launcher, *, clock=time.monotonic, max_sessions=DEFAULT_MAX_SESSIONS,
                 hb_timeout=HEARTBEAT_TIMEOUT_S, log=None):
        self.launcher, self.clock = launcher, clock
        self.max_sessions, self.hb_timeout = max(1, int(max_sessions)), float(hb_timeout)
        self.log = log or (lambda m: None)
        self.lock = threading.Lock()
        self.by_sid = {}
        self.by_console = {}
        self.tombs = {}                # sid -> (closed info, console, time)

    # -- helpers (lock held)
    def _free_slot(self):
        used = {s.slot for s in self.by_sid.values()}
        for k in range(self.max_sessions):
            if k not in used:
                return k
        return None

    def _retire(self, s, reason, **info):
        """Unregister `s` (lock held) and keep why; the caller stops its processes afterwards."""
        s.state = "closed"
        s.closed = dict(info, reason=reason)
        self.by_sid.pop(s.sid, None)
        if self.by_console.get(s.console) is s:
            self.by_console.pop(s.console, None)
        self.tombs[s.sid] = (s.closed, s.console, self.clock())

    def _purge_tombs(self, now):
        for sid in [k for k, (_, _, t) in self.tombs.items() if now - t > TOMBSTONE_S]:
            self.tombs.pop(sid, None)

    # -- API
    def open(self, console, console_ip, element_id, element_path, uri, user, tag=""):
        """-> (session, replaced) ; `replaced` = what was closed on this console ({uri, element, user}) or None.
        Raises Busy, or the launcher's exception (the session is then forgotten, the previous one stays closed:
        the operator asked for the new one, the old one is not resurrected behind his back)."""
        now = self.clock()
        with self.lock:
            self._purge_tombs(now)
            prev = self.by_console.get(console)
            replaced = None
            if prev is not None:
                replaced = {"uri": prev.uri, "element": prev.element_id, "user": prev.user}
                self._retire(prev, "replaced", by=user, uri=uri, element=element_id)
            slot = self._free_slot()
            if slot is None:
                busy = True
            else:
                busy = False
                s = Session(secrets.token_urlsafe(16), console, console_ip, element_id, element_path, uri, user,
                            slot, now, tag=tag)
                self.by_sid[s.sid] = s
                self.by_console[console] = s
        if prev is not None:
            self.log("console %s: interface %s closed, %s opens %s" % (console, prev.uri, user, uri))
            self.launcher.stop(prev, "replaced")
        if busy:
            raise Busy()
        try:
            self.launcher.start(s)
        except Exception as e:                                        # noqa: BLE001
            with self.lock:
                self._retire(s, "start_failed", error=str(e)[:200])
            self.launcher.stop(s, "start_failed")
            raise
        with self.lock:
            if s.state == "starting":
                s.state = "open"
        return s, replaced

    def get(self, sid, console):
        """Open (or starting) session for (sid, console), else None."""
        with self.lock:
            s = self.by_sid.get(sid)
            return s if s is not None and s.console == console else None

    def closed_info(self, sid, console):
        """Why (sid, console) ended, or None (unknown or still open)."""
        with self.lock:
            t = self.tombs.get(sid)
            return dict(t[0]) if t and t[1] == console else None

    def heartbeat(self, sid, console):
        """True when the session lives (its heartbeat is refreshed)."""
        with self.lock:
            s = self.by_sid.get(sid)
            if s is None or s.console != console:
                return False
            s.last_hb = self.clock()
            return True

    def close(self, sid, console, reason="closed"):
        with self.lock:
            s = self.by_sid.get(sid)
            if s is None or s.console != console:
                return False
            self._retire(s, reason)
        self.launcher.stop(s, reason)
        return True

    def end(self, s, reason, **info):
        """The launcher saw its session die (interface closed itself, crashed, plugin removed from the console)."""
        with self.lock:
            if self.by_sid.get(s.sid) is not s:
                return False
            self._retire(s, reason, **info)
        self.launcher.stop(s, reason)
        return True

    def reap(self):
        """Stops every session whose heartbeat is older than hb_timeout. -> list of stopped sids."""
        now = self.clock()
        with self.lock:
            self._purge_tombs(now)
            dead = [s for s in self.by_sid.values() if now - s.last_hb > self.hb_timeout]
            for s in dead:
                self._retire(s, "heartbeat")
        for s in dead:
            self.log("console %s: interface %s stopped, no heartbeat for %.0f s" % (s.console, s.uri, self.hb_timeout))
            self.launcher.stop(s, "heartbeat")
        return [s.sid for s in dead]

    def stop_all(self, reason="shutdown"):
        with self.lock:
            alive = list(self.by_sid.values())
            for s in alive:
                self._retire(s, reason)
        for s in alive:
            self.launcher.stop(s, reason)

    def status(self):
        now = self.clock()
        with self.lock:
            return {"max_sessions": self.max_sessions, "heartbeat_timeout_s": self.hb_timeout,
                    "sessions": [s.public(now) for s in self.by_sid.values()]}
