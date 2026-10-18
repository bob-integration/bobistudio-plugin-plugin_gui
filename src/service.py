# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
"""plugin_gui service: native interfaces of the console's plugins (LV2, VST3, CLAP), on demand, for every console
that reaches this container.

    :8082 (control, joined by the orchestrator only — never a VNC port on the network)
      GET  /status            sessions, catalog size, limits                      (manifest: read_endpoints)
      GET  /catalog           plugins whose interface can be shown {uri: {name, external, format}} (read_endpoints)
      POST /open              {console, console_ip, element, path, uri, user, tag} -> {sid, w, h, replaced}
      POST /heartbeat         {sid, console} -> {ok} | 410 {closed}
      POST /close             {sid, console}
      POST /lookup            {sid, console} -> {ok, user, tag, element, path, uri} | 404: lets a newly active
                              controller rebuild a binding its HA replica did not have (app/native_gui.py)
      GET  /view?sid=&console=    the picture (src/rfb.py wire format), HTTP/1.0 close-delimited
      POST /input?sid=&console=   pointer / keyboard events (src/rfb.py)
    The last six are NOT declared in the manifest: the generic plugin proxy refuses them; they are reached only
    through the orchestrator's /api/containers/<console>/native-gui/… routes (app/native_gui.py), which check the
    session, the right (plugins.operate) and the console, and set `console` / `console_ip` themselves.
    :8080 metrics {fps: 0, sessions, …}

Per session, started at /open and stopped at close / heartbeat loss / replacement (nothing runs otherwise):
    Xvfb :N (confined)  ->  bobi_ui_host run <uri> (confined, the interface)  ->  x11vnc on a unix socket
    (confined)  ->  Capture (src/rfb.py)  ->  /view.   And Link (src/link.py): ports <-> console.

VST3 and CLAP (2026-10-18, image/native_fmt.h): the editor needs an instance of the plugin, so bobi_ui_host makes its
OWN, never processing, and the service gives it — before it is created — the console's parameters (bounds, flags,
values) and the console's opaque STATE of the instance (POST /plugins/save_state), the PREAMBLE (`d` lines, then `s`).
Values then cross exactly like LV2 ports (Link: /plugins/params?values=1, /set), symbols `p<id>`, console domain; the
host never sets a value its instance already holds and posts only what moved. No atoms for these formats.
"""
import json
import os
import re
import shutil
import signal
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

try:
    from . import link as lk, rfb, sessions as ss
except ImportError:
    import link as lk
    import rfb
    import sessions as ss

UI_HOST = "/usr/local/bin/bobi_ui_host"
XVFB, X11VNC = "/usr/bin/Xvfb", "/usr/bin/x11vnc"
RUN = "/run/plugin_gui"
# Home of every interface (the only place they may write): on the persistent state volume (manifest state_volume)
# when there is one, so that what an interface remembers (LSP: its first-run dialog, once per version) survives
# a recreation; the container's /run otherwise.
HOME = "/var/lib/bobi/ui_home" if os.path.isdir("/var/lib/bobi") else RUN + "/home"
LV2_PATH = os.environ.get("BOBI_LV2_PATH", "/usr/local/lib/lv2")
# the library's other formats, next to it (app/lv2_plugins.py CONTAINER_DIRS): one folder each, read-only
CLAP_PATH = os.environ.get("BOBI_CLAP_PATH", "/usr/local/lib/clap")
VST3_PATH = os.environ.get("BOBI_VST3_PATH", "/usr/local/lib/vst3")
NATIVE_SCHEMES = ("vst3:", "clap:")           # an instance in bobi_ui_host (native_fmt.h); anything else: LV2
STATE_B64_MAX = ((1 << 20) + 2) // 3 * 4      # the console's PLUG_STATE_MAX, in base64
DISPLAY_BASE = 20
SCREEN = "1920x1200x24+32"       # x24+32: a packed 24 bpp buffer gives skewed captures (prototype)
SCREEN_W, SCREEN_H = (int(v) for v in SCREEN.split("x")[:2])
SIZE_SOURCES = ("initial", "resize", "x11", "external")
UI_UID, DISPLAY_UID = 64991, 64992
READY_TIMEOUT_S = 15.0
X11VNC_OPTS = ["-defer", "5", "-wait", "5", "-nonap"]   # ~25 ms -> ~14 ms gesture to picture (prototype)
VIEW_IDLE_S = 1.0
TAG_RE = re.compile(r"^[0-9a-f]{12}$")


def log(msg):
    print("plugin_gui: %s" % msg, flush=True)


# Files an interface toolkit must find ALREADY THERE to remember anything. LSP (1.2.21, measured on dell-1 on
# 2026-10-18 with strace from the host): when its donation dialog is closed it wants to save its global
# configuration, and its save starts by OPENING THE EXISTING FILE for reading — absent, it gives up without a word
# (mkdir, lstat ENOENT, open ENOENT, nothing written). On a desktop the file exists from an earlier version; in a
# fresh home it never does, so the dialog came back at every opening. An empty file is enough: LSP reads it, then
# writes its whole configuration (3.8 kB, `lsp_plugins_version`) and the dialog is not shown again for that version.
SEED_FILES = (".config/lsp-plugins/lsp-plugins.cfg",)


def is_native(uri):
    """VST3 / CLAP: the editor needs the plugin's own instance (preamble, no atoms)."""
    return isinstance(uri, str) and uri.startswith(NATIVE_SCHEMES)


def preamble(params, values, state_b64):
    """Lines that open a VST3 / CLAP run (native_fmt.h): `d <symbol> <min> <max> <flags> <value>` per parameter the
    console publishes, then `s <base64>` (the console's state) or `s -`. Anything unexpected is left out: a symbol that
    is not one, a bound or a value that is not a finite number."""
    out = []
    for p in params or []:
        sym = p.get("symbol") if isinstance(p, dict) else None
        if not isinstance(sym, str) or not lk.SYM_RE.match(sym):
            continue
        try:
            mn, mx, fl = float(p.get("min")), float(p.get("max")), int(p.get("flags") or 0)
            v = float(values.get(sym, p.get("default", mn)))
        except (TypeError, ValueError):
            continue
        if all(x == x and abs(x) != float("inf") for x in (mn, mx, v)):
            out.append("d %s %.9g %.9g %d %.9g" % (sym, mn, mx, fl & 31, v))
    ok = isinstance(state_b64, str) and 0 < len(state_b64) <= STATE_B64_MAX and len(state_b64) % 4 == 0 \
        and lk.B64_RE.match(state_b64)
    out.append("s %s" % (state_b64 if ok else "-"))
    return out


def parse_geom(words):
    """`geom W H SOURCE FIXED` from bobi_ui_host (already split) -> (w, h, source, fixed) or None. Anything outside
    what the host can say is refused whole: the size decides the capture area and the browser panel."""
    if len(words) != 5 or words[0] != "geom" or words[3] not in SIZE_SOURCES or words[4] not in ("0", "1"):
        return None
    try:
        w, h = int(words[1]), int(words[2])
    except ValueError:
        return None
    if not (1 <= w <= 4096 and 1 <= h <= 4096):
        return None
    return w, h, words[3], words[4] == "1"


def capture_size(w, h, screen=(SCREEN_W, SCREEN_H)):
    """The area captured and shown for an interface of w x h: all of it, within the virtual screen (an interface
    larger than the screen is shown up to its edge, and said `clipped`)."""
    return min(w, screen[0]), min(h, screen[1])


def seed_home(home, uid, files=SEED_FILES):
    """Creates the missing SEED_FILES (empty, owned by the interface uid) and their folders. Never overwrites."""
    made = []
    for rel in files:
        p = os.path.join(home, rel)
        if os.path.exists(p):
            continue
        d = os.path.dirname(p)
        parts = os.path.relpath(d, home).split(os.sep)
        for i in range(1, len(parts) + 1):
            sub = os.path.join(home, *parts[:i])
            if not os.path.isdir(sub):
                os.mkdir(sub, 0o755)
                os.chown(sub, uid, uid)
        with open(p, "a"):
            pass
        os.chown(p, uid, uid)
        os.chmod(p, 0o644)
        made.append(rel)
    return made


class Runtime:
    """Everything one session runs. Owned by the Launcher."""

    def __init__(self):
        self.procs = []
        self.ui = None
        self.cap = None
        self.link = None
        self.size = (0, 0)              # area captured and shown (capture_size of the interface's own size)
        self.size_ui = (0, 0)           # the interface's own size, as bobi_ui_host measured it
        self.size_source = "initial"    # SIZE_SOURCES: where that size comes from
        self.fixed = False              # the interface declares ui:fixedSize / ui:noUserResize
        self.geom_seen = False          # the host speaks `geom` (an image older than 0.1.2 only says `size`)
        self.viewer = 0                 # generation of the attached viewer (a new GET replaces the old one)
        self.lock = threading.Lock()
        self.dir = None
        self.frames = 0
        self.bytes = 0
        self.atoms = None               # AtomLink (src/link.py)
        self.wlock = threading.Lock()   # one writer at a time on the interface's stdin (values and atoms threads)
        self.early = []                 # lines the interface wrote before `ready` (patch:Get at instantiation)


def apply_geom(rt, w, h, source, fixed):
    """A size measured by the host: kept as the interface's own, captured within the screen. -> True if changed."""
    old = (rt.size, rt.size_ui, rt.size_source, rt.fixed)
    rt.size_ui, rt.size_source, rt.fixed, rt.geom_seen = (w, h), source, bool(fixed), True
    rt.size = capture_size(w, h)
    if rt.cap is not None:
        rt.cap.set_ui(*rt.size)
    return old != (rt.size, rt.size_ui, rt.size_source, rt.fixed)


def size_state(rt):
    """What the session publishes about its size (/status, /open, the stream's HELLO and SIZE frames)."""
    return {"w": rt.size[0], "h": rt.size[1], "ui_w": rt.size_ui[0], "ui_h": rt.size_ui[1], "source": rt.size_source,
            "fixed": rt.fixed, "clipped": rt.size != rt.size_ui}


class Spawner:
    """Every child is started from THIS long-lived thread. The sandbox sets PR_SET_PDEATHSIG, and the kernel sends
    that signal when the parent THREAD exits, not the process: a child started from an HTTP request thread was
    killed the moment the request returned (measured 2026-10-18: every interface closed itself ~0 s after /open)."""

    def __init__(self):
        import queue
        self.q = queue.Queue()
        threading.Thread(target=self._run, name="spawner", daemon=True).start()

    def _run(self):
        while True:
            args, kw, box, ev = self.q.get()
            try:
                box.append(subprocess.Popen(args, **kw))
            except Exception as e:                                    # noqa: BLE001
                box.append(e)
            ev.set()

    def popen(self, args, **kw):
        box, ev = [], threading.Event()
        self.q.put((args, kw, box, ev))
        ev.wait()
        if isinstance(box[0], Exception):
            raise box[0]
        return box[0]


class Launcher:
    def __init__(self, cfg):
        self.cfg = cfg
        self.mgr = None                 # set by Service
        self.spawner = Spawner()

    def _spawn(self, rt, args, **kw):
        p = self.spawner.popen(args, start_new_session=True, **kw)
        rt.procs.append(p)
        return p

    def start(self, s):
        rt = s.rt = Runtime()
        disp = DISPLAY_BASE + s.slot
        rt.dir = "%s/s%d" % (RUN, s.slot)
        shutil.rmtree(rt.dir, ignore_errors=True)
        os.makedirs(rt.dir, mode=0o750)
        os.chown(rt.dir, DISPLAY_UID, DISPLAY_UID)
        for stale in ("/tmp/.X11-unix/X%d" % disp, "/tmp/.X%d-lock" % disp):
            try:
                os.unlink(stale)
            except OSError:
                pass
        xlog = open(rt.dir + "/display.log", "ab")
        self._spawn(rt, [UI_HOST, "confine", "/tmp:" + rt.dir, XVFB, ":%d" % disp, "-screen", "0", SCREEN,
                         "-nolisten", "tcp", "-nolisten", "local", "-noreset"],
                    stdout=xlog, stderr=subprocess.STDOUT, env={"PATH": "/usr/bin:/bin"})
        sock = "/tmp/.X11-unix/X%d" % disp
        t_end = time.monotonic() + 5
        while not os.path.exists(sock):
            if time.monotonic() > t_end or rt.procs[-1].poll() is not None:
                raise RuntimeError("display_failed")
            time.sleep(0.02)
        env = {"LV2_PATH": LV2_PATH, "CLAP_PATH": CLAP_PATH, "VST3_PATH": VST3_PATH, "DISPLAY": ":%d" % disp,
               "HOME": HOME, "TMPDIR": HOME, "LIBGL_ALWAYS_SOFTWARE": "1", "GALLIUM_DRIVER": "llvmpipe", "LP_NUM_THREADS": "1"}
        if os.environ.get("BOBI_UI_DEBUG") == "1":   # every relay decision of the host in the log (bench)
            env["BOBI_UI_DEBUG"] = "1"
        rt.link = lk.Link(s.console_ip, s.element_id, s.element_path, s.uri, push=lambda k, v: self._push(rt, k, v),
                          ended=lambda reason: self.mgr.end(s, reason), log=lambda m: log("%s: %s" % (s.console, m)),
                          poll_s=1.0 / max(5, min(60, float(self.cfg.get("poll_hz", 25)))), gui=s.tag)
        values, lines = self._console_view(s, rt)
        rt.ui = self._spawn(rt, [UI_HOST, "run", s.uri, HOME], env=env, stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        threading.Thread(target=self._ui_stderr, args=(s, rt.ui), daemon=True).start()
        for line in lines:
            self._line(rt, line)
        geoms = []
        ready = self._wait_ready(rt.ui, rt.early, geoms)
        if not ready[0]:
            raise RuntimeError(ready[1])
        if geoms:
            apply_geom(rt, *geoms[-1])
        else:                                         # an image older than `geom`: the bare size, source unknown
            rt.size_ui = ready[1]
            rt.size = capture_size(*ready[1])
        vsock = rt.dir + "/vnc.sock"
        self._spawn(rt, [UI_HOST, "confine", rt.dir, X11VNC, "-display", ":%d" % disp, "-rfbport", "0",
                         "-unixsock", vsock, "-forever", "-shared", "-nopw", "-quiet", "-nocursor", "-nobell",
                         "-noclipboard", "-nosetclipboard", "-nowf"] + X11VNC_OPTS,
                    stdout=xlog, stderr=subprocess.STDOUT, env={"PATH": "/usr/bin:/bin"})
        rt.cap = rfb.Capture(vsock, log=lambda m: log("%s: %s" % (s.console, m)))
        rt.cap.connect(timeout=5.0)
        rt.cap.set_ui(*rt.size)
        threading.Thread(target=rt.cap.run, name="cap-%d" % s.slot, daemon=True).start()
        self._link_up(s, rt, values)
        threading.Thread(target=rt.link.poll_loop, name="poll-%d" % s.slot, daemon=True).start()
        threading.Thread(target=rt.link.set_loop, name="set-%d" % s.slot, daemon=True).start()
        if rt.atoms is not None:
            threading.Thread(target=rt.atoms.loop, name="atoms-%d" % s.slot, daemon=True).start()
        threading.Thread(target=self._ui_stdout, args=(s, rt), daemon=True).start()
        log("console %s: %s opened by %s (display :%d, %dx%d from %s%s)" % (s.console, s.uri, s.user, disp, *rt.size_ui,
                                                                          rt.size_source, ", fixed" if rt.fixed else ""))

    def _console_view(self, s, rt):
        """VST3 / CLAP: the console's parameters, values and state, read BEFORE the plugin is created -> (values,
        preamble lines). LV2: (None, []) — its ports are read after `ready`, as before 0.1.4."""
        if not is_native(s.uri):
            return None, []
        try:
            values = rt.link.describe()
        except LookupError as e:
            raise RuntimeError(str(e))
        return values, preamble(rt.link.params, values, rt.link.fetch_state())

    def _link_up(self, s, rt, values):
        """After `ready`. VST3 / CLAP: the host holds the console's values (preamble) and its instance the console's
        state — nothing is pushed, only what changes from now on (rule 2 of native_fmt.h, on this side too); no atoms.
        LV2: every port value pushed once, then atoms (unchanged)."""
        if is_native(s.uri):
            rt.link.baseline(values)
        else:
            try:
                values = rt.link.describe()
            except LookupError as e:
                raise RuntimeError(str(e))
            rt.link.apply_values(values)
            rt.atoms = lk.AtomLink(s.console_ip, s.element_id, push_line=lambda t: self._line(rt, t),
                                   log=lambda m: log("%s: %s" % (s.console, m)), poll_s=rt.link.poll_s,
                                   gui=s.tag, path=s.element_path)
            for w in rt.early:                        # atoms written by the interface before it said ready
                rt.atoms.from_ui(w)
        rt.early = []

    def _wait_ready(self, p, early=None, geoms=None):
        """First line of the interface: `ready W H` or `err code text`. Atom lines (`u`, `a`) written before it —
        an interface asks the plugin for its state as it starts — are kept in `early` (at most 256), its `geom`
        lines in `geoms` (the last one is the size it settled on)."""
        t_end = time.monotonic() + READY_TIMEOUT_S
        buf = b""
        while time.monotonic() < t_end:
            if p.poll() is not None and not buf:
                return False, "ui_exited"
            import select
            r, _, _ = select.select([p.stdout], [], [], 0.2)
            if not r:
                continue
            c = os.read(p.stdout.fileno(), 1)
            if not c:
                return False, "ui_exited"
            if c != b"\n":
                buf += c
                continue
            line = buf.decode("utf-8", "replace").split()
            buf = b""
            if line[:1] == ["ready"] and len(line) == 3:
                return True, (int(line[1]), int(line[2]))
            if line[:1] == ["size"]:
                continue
            if line[:1] == ["geom"]:
                g = parse_geom(line)
                if g and geoms is not None:
                    geoms.append(g)
                continue
            if line[:1] in (["u"], ["a"]) and early is not None and len(early) < 256:
                early.append(line[:3])
                continue
            if line[:1] == ["err"]:
                return False, "ui_" + (line[1] if len(line) > 1 else "error")
        return False, "ui_timeout"

    def _push(self, rt, sym, v):
        self._line(rt, "v %s %.9g" % (sym, v))

    def _line(self, rt, text):
        """One line to the interface. Two threads write (values, atoms): a line longer than PIPE_BUF is not written
        atomically by the kernel, so they take turns."""
        data = (text + "\n").encode()
        with rt.wlock:
            try:
                ui = rt.ui
                if ui is not None:
                    ui.stdin.write(data)
            except (OSError, ValueError, AttributeError):
                pass

    def _ui_stdout(self, s, rt):
        f = rt.ui.stdout
        buf = b""
        while True:
            try:
                c = os.read(f.fileno(), 4096)
            except OSError:
                c = b""
            if not c:
                break
            buf += c
            if len(buf) > (1 << 20) and b"\n" not in buf:
                buf = b""                                 # a line longer than any atom we accept: dropped
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                w = line.decode("utf-8", "replace").split()
                if len(w) == 3 and w[0] in ("u", "a"):
                    if rt.atoms is not None:
                        rt.atoms.from_ui(w)
                elif len(w) == 3 and w[0] == "w":
                    try:
                        rt.link.from_ui(w[1], float(w[2]))
                    except ValueError:
                        pass
                elif w[:1] == ["geom"]:
                    g = parse_geom(w)
                    if g and apply_geom(rt, *g):
                        log("console %s: %s resized itself to %dx%d (%s)" % (s.console, s.uri, g[0], g[1], g[2]))
                elif len(w) == 3 and w[0] == "size" and not rt.geom_seen:      # image older than `geom`
                    try:
                        rt.size_ui = (int(w[1]), int(w[2]))
                        rt.size = capture_size(*rt.size_ui)
                        rt.cap.set_ui(*rt.size)
                    except ValueError:
                        pass
        self.mgr.end(s, "ui_closed")

    def _ui_stderr(self, s, p):
        for line in p.stderr:
            t = line.decode("utf-8", "replace").rstrip()
            if t and "sync.json" not in t:
                log("%s ui: %s" % (s.console, t[:200]))

    def stop(self, s, reason):
        rt = s.rt
        if rt is None:
            return
        if rt.link:
            rt.link.stop()
        if rt.atoms:
            rt.atoms.stop()
        if rt.ui and rt.ui.poll() is None:
            try:
                rt.ui.stdin.write(b"q\n")              # clean teardown (LSP saves its configuration)
                rt.ui.stdin.close()
                rt.ui.wait(1.0)
            except (OSError, ValueError, subprocess.TimeoutExpired):
                pass
        if rt.cap:
            rt.cap.stop()
        for p in reversed(rt.procs):
            if p.poll() is None:
                try:
                    os.killpg(p.pid, signal.SIGTERM)
                except OSError:
                    pass
        t_end = time.monotonic() + 1.0
        for p in rt.procs:
            try:
                p.wait(max(0.0, t_end - time.monotonic()))
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(p.pid, signal.SIGKILL)
                except OSError:
                    pass
        rt.cap = rt.link = rt.ui = rt.atoms = None   # the session, its links and its capture form a cycle: break it
        import gc
        gc.collect()                                  # the framebuffer (9 MB) goes now, not at the next GC pass
        if rt.dir:
            if reason not in ("closed", "replaced", "heartbeat", "shutdown"):
                # an end nobody asked for: what the display stack said is the only trace left
                try:
                    with open(rt.dir + "/display.log", "rb") as f:
                        tail = f.read()[-600:].decode("utf-8", "replace").strip()
                    if tail:
                        log("console %s: display log: %s" % (s.console, tail.replace("\n", " | ")))
                except OSError:
                    pass
            shutil.rmtree(rt.dir, ignore_errors=True)
        log("console %s: %s closed (%s)" % (s.console, s.uri, reason))


def library_files(roots=None, depth=3):
    """CLAP files and VST3 bundles of the library: [(root, path relative to it, signature)], hidden entries skipped,
    a vendor folder or two deep (as the console's host scans them, host/src/plugin.rs scan). The signature changes
    when the item is replaced (mtime and size of the entry and of the binaries a bundle holds)."""
    out = []
    for root, ext in roots or ((CLAP_PATH, ".clap"), (VST3_PATH, ".vst3")):
        def walk(rel, d):
            try:
                names = sorted(os.listdir(os.path.join(root, rel) if rel else root))
            except OSError:
                return
            for n in names:
                if n.startswith("."):
                    continue
                r = os.path.join(rel, n) if rel else n
                full = os.path.join(root, r)
                if n.endswith(ext) and len(n) > len(ext):
                    try:
                        st = os.stat(full)
                        sig = [st.st_mtime, st.st_size]
                        bins = os.path.join(full, "Contents", "x86_64-linux")
                        if os.path.isdir(bins):
                            for b in sorted(os.listdir(bins)):
                                bs = os.stat(os.path.join(bins, b))
                                sig += [b, bs.st_mtime, bs.st_size]
                    except OSError:
                        continue
                    out.append((root, r, tuple(sig)))
                elif d > 0 and os.path.isdir(full):
                    walk(r, d - 1)
        walk("", depth)
    return out


def parse_listing(text, fmt=None):
    """JSON lines of `bobi_ui_host list` / `list-file` -> (plugins {uri: {name, external, format}}, unusable {uri:
    {reason, missing}}). A line that is not a JSON object with a string uri is ignored; a VST3 / CLAP line must carry a
    URI of its own format (a plugin cannot announce itself under another file's name)."""
    plugins, unusable = {}, {}
    for line in text.splitlines():
        try:
            j = json.loads(line)
        except ValueError:
            continue
        if not isinstance(j, dict) or not isinstance(j.get("uri"), str):
            continue
        uri = j["uri"]
        if fmt and not uri.startswith(fmt + ":"):
            continue
        if j.get("usable"):
            plugins[uri] = {"name": str(j.get("name") or uri)[:200], "external": bool(j.get("external")),
                            "format": fmt or "lv2"}
        else:
            unusable[uri] = {"reason": j.get("reason"), "missing": j.get("missing")}
    return plugins, unusable


# The catalog's own display (0.1.6): never a session's (DISPLAY_BASE + slot). A VST3 editor may be built by createView()
# itself and need a display THERE: LSP 1.2.35 returns no view without one, and a catalog listed with DISPLAY="" called
# its 198 editors `no_ui` (measured on dell-1, 2026-10-18; image/vst3_gui.h v3_list). Small screen: nothing is shown.
CATALOG_DISPLAY = DISPLAY_BASE - 1
CATALOG_SCREEN = "640x480x24"
# One `list-file`: LSP's VST3 bundle builds its 198 editors one by one, ~0.4 s each with llvmpipe (51 s measured for
# 128 of them on dell-1) — the former 60 s killed it before the end.
LIST_FILE_TIMEOUT_S = 300
# Reasons that are not a verdict on the plugin: never kept, the file is listed again at the next look (30 s).
TRANSIENT_REASONS = ("no_display",)


class CatalogDisplay:
    """A confined Xvfb for `list-file` (same `confine` as a session's display), started at the first VST3 bundle a scan
    has to list and stopped at the end of that scan — by the scan's own thread, which outlives it (the sandbox sets
    PR_SET_PDEATHSIG: see Spawner). Nothing runs while no bundle changes."""

    def __init__(self, n=CATALOG_DISPLAY):
        self.n, self.p, self.dir = n, None, "%s/catalog" % RUN

    def name(self):
        """':N' once the server answers, '' when it cannot be started (said in the log; `no_display` follows)."""
        if self.p is not None and self.p.poll() is None:
            return ":%d" % self.n
        self.p = None
        sock = "/tmp/.X11-unix/X%d" % self.n
        try:
            shutil.rmtree(self.dir, ignore_errors=True)
            os.makedirs(self.dir, mode=0o750)
            os.chown(self.dir, DISPLAY_UID, DISPLAY_UID)
            for stale in (sock, "/tmp/.X%d-lock" % self.n):
                try:
                    os.unlink(stale)
                except OSError:
                    pass
            with open(self.dir + "/display.log", "ab") as xlog:
                self.p = subprocess.Popen([UI_HOST, "confine", "/tmp:" + self.dir, XVFB, ":%d" % self.n, "-screen", "0",
                                           CATALOG_SCREEN, "-nolisten", "tcp", "-nolisten", "local", "-noreset"],
                                          stdout=xlog, stderr=subprocess.STDOUT, env={"PATH": "/usr/bin:/bin"},
                                          start_new_session=True)
            t_end = time.monotonic() + 5
            while not os.path.exists(sock):
                if time.monotonic() > t_end or self.p.poll() is not None:
                    raise RuntimeError("display_failed")
                time.sleep(0.02)
            return ":%d" % self.n
        except (OSError, RuntimeError) as e:
            log("catalog: no display for the VST3 editors (%s)" % e)
            self.stop()
            return ""

    def stop(self):
        p, self.p = self.p, None
        if p is None:
            return
        try:
            os.killpg(p.pid, signal.SIGTERM)
            p.wait(2)
        except (OSError, subprocess.TimeoutExpired):
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except OSError:
                pass


class Catalog:
    """Plugins whose interface can be shown, listed by bobi_ui_host IN its sandbox; re-read when the library
    changes (mtime of the LV2, CLAP and VST3 folders, checked at most every 30 s). LV2: one `list` for the whole
    folder. CLAP / VST3: one `list-file` PER FILE (each plugin is loaded and instantiated to know whether its editor
    can be shown: a plugin that crashes takes only its own line with it), kept per file until the file changes.
    A VST3 bundle is listed on the catalog's display (CatalogDisplay). A scan can take minutes (LSP): it never holds
    a caller — get() answers what is known while another thread scans, and the scan publishes as it goes (what the
    cache already knows first, then each file listed)."""

    def __init__(self, run=subprocess.run, display=None):
        self.data = {"plugins": {}, "unusable": {}, "error": None}
        self.mtime = None
        self.t = 0.0
        self.lock = threading.Lock()
        self.files = {}                 # (root, rel) -> (signature, plugins, unusable)
        self.run = run
        self.display = display if display is not None else CatalogDisplay()
        self.scanning = False

    def _file(self, root, rel, sig):
        """-> (plugins, unusable, kept): kept False when a line is not a verdict (TRANSIENT_REASONS)."""
        k = (root, rel)
        c = self.files.get(k)
        if c and c[0] == sig:
            return c[1], c[2], True
        fmt = "clap" if rel.endswith(".clap") else "vst3"
        env = {"CLAP_PATH": CLAP_PATH, "VST3_PATH": VST3_PATH, "HOME": "/nonexistent", "DISPLAY": ""}
        if fmt == "vst3":
            env.update(DISPLAY=self.display.name(), LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe")
        try:
            out = self.run([UI_HOST, "list-file", root, rel], capture_output=True, timeout=LIST_FILE_TIMEOUT_S, env=env)
            plugins, unusable = parse_listing(out.stdout.decode("utf-8", "replace"), fmt)
            if out.returncode != 0 and not plugins:
                unusable["%s:%s" % (fmt, rel)] = {"reason": "list_failed_%d" % out.returncode, "missing": None}
        except (OSError, subprocess.TimeoutExpired) as e:
            plugins, unusable = {}, {"%s:%s" % (fmt, rel): {"reason": "list_failed", "missing": str(e)[:120]}}
        kept = not any(u.get("reason") in TRANSIENT_REASONS for u in unusable.values())
        if kept:
            self.files[k] = (sig, plugins, unusable)
        return plugins, unusable, kept

    def get(self):
        if not self.lock.acquire(blocking=False):
            return self.data                          # a scan is running in another thread
        try:
            now = time.monotonic()
            if now - self.t < 30 and self.mtime is not None:
                return self.data
            self.t = now
            m = []
            for base in (LV2_PATH, CLAP_PATH, VST3_PATH):
                try:
                    m.append(max([os.stat(base).st_mtime] + [os.stat(os.path.join(base, d)).st_mtime
                                                             for d in os.listdir(base)]))
                except OSError:
                    m.append(0)
            if m == self.mtime:
                return self.data
            self.mtime = m
            self.scanning = True
            try:
                out = self.run([UI_HOST, "list"], env={"LV2_PATH": LV2_PATH}, capture_output=True, timeout=60)
                plugins, unusable = parse_listing(out.stdout.decode("utf-8", "replace"))
                error = None if out.returncode == 0 else "list_failed_%d" % out.returncode
                files = library_files()
                todo, retry = [], False
                for root, rel, sig in files:          # what the cache knows: published at once
                    c = self.files.get((root, rel))
                    if c and c[0] == sig:
                        plugins.update(c[1])
                        unusable.update(c[2])
                    else:
                        todo.append((root, rel, sig))
                self.data = {"plugins": dict(plugins), "unusable": dict(unusable), "error": error}
                for root, rel, sig in todo:
                    fp, fu, kept = self._file(root, rel, sig)
                    retry = retry or not kept
                    plugins.update(fp)
                    unusable.update(fu)
                    self.data = {"plugins": dict(plugins), "unusable": dict(unusable), "error": error}
                seen = set((root, rel) for root, rel, _ in files)
                for k in [k for k in self.files if k not in seen]:
                    del self.files[k]                 # removed from the library
                if retry:
                    self.mtime = None                 # listed again at the next look
            except (OSError, subprocess.TimeoutExpired) as e:
                self.data = {"plugins": {}, "unusable": {}, "error": "list_failed: %s" % e}
            finally:
                self.display.stop()
                self.scanning = False
            return self.data
        finally:
            self.lock.release()


class Service:
    def __init__(self, cfg, version):
        self.cfg, self.version = cfg, version
        self.launcher = Launcher(cfg)
        self.mgr = ss.SessionManager(self.launcher, max_sessions=int(cfg.get("max_sessions", ss.DEFAULT_MAX_SESSIONS)),
                                     log=log)
        self.launcher.mgr = self.mgr
        self.catalog = Catalog()
        self.t0 = time.monotonic()

    def prepare(self):
        os.makedirs(RUN, exist_ok=True)
        os.makedirs(HOME, exist_ok=True)
        os.chown(HOME, UI_UID, UI_UID)
        os.chmod(HOME, 0o700)
        seed_home(HOME, UI_UID)
        os.makedirs("/tmp/.X11-unix", exist_ok=True)
        os.chmod("/tmp/.X11-unix", 0o1777)
        threading.Thread(target=self._reaper, name="reaper", daemon=True).start()
        threading.Thread(target=self.catalog.get, name="catalog", daemon=True).start()

    def _reaper(self):
        while True:
            time.sleep(1.0)
            try:
                self.mgr.reap()
            except Exception as e:                                    # noqa: BLE001
                log("reaper: %s" % e)

    # -- control API: (code, json)
    def get(self, path, q):
        if path == "/status":
            st = self.mgr.status()
            with self.mgr.lock:
                live = list(self.mgr.by_sid.values())
            for row, s in zip(st["sessions"], live):
                rt = s.rt
                if rt and rt.link:
                    row.update(size=list(rt.size), size_info=size_state(rt), frames=rt.frames, bytes=rt.bytes, viewer=bool(rt.viewer),
                               sets=rt.link.sets_posted, polls=rt.link.polls, pushed=rt.link.pushed, link_errors=rt.link.errors,
                               last_set_ms=rt.link.last_set_ms,
                               atoms=rt.atoms.status() if rt.atoms else None)
            c = self.catalog.data
            st.update(version=self.version, catalog_count=len(c["plugins"]), catalog_error=c["error"],
                      catalog_scanning=self.catalog.scanning,
                      uptime_s=round(time.monotonic() - self.t0))
            return 200, st
        if path == "/catalog":
            c = self.catalog.get()
            return 200, {"plugins": c["plugins"], "unusable": c["unusable"], "error": c["error"]}
        return 404, {"error": "not_found"}

    def post(self, path, body):
        body = body if isinstance(body, dict) else {}
        console = str(body.get("console") or "")
        if path == "/open":
            need = ("console", "console_ip", "element", "path", "uri")
            if any(not isinstance(body.get(k), str) or not body.get(k) for k in need):
                return 400, {"error": "bad_request"}
            if body["uri"] not in self.catalog.get()["plugins"]:
                return 404, {"error": "no_native_ui", "uri": body["uri"]}
            tag = body.get("tag") if isinstance(body.get("tag"), str) and TAG_RE.match(body["tag"]) else ""
            try:
                s, replaced = self.mgr.open(console, body["console_ip"], body["element"], body["path"], body["uri"],
                                            str(body.get("user") or "?"), tag=tag)
            except ss.Busy:
                return 503, {"error": "busy", "max_sessions": self.mgr.max_sessions}
            except Exception as e:                                    # noqa: BLE001
                log("console %s: %s could not open: %s" % (console, body["uri"], e))
                return 502, {"error": "start_failed", "reason": str(e)[:120]}
            return 200, {"sid": s.sid, "w": s.rt.size[0], "h": s.rt.size[1], "size": size_state(s.rt), "replaced": replaced,
                         "name": self.catalog.data["plugins"].get(s.uri, {}).get("name") or s.uri}
        sid = str(body.get("sid") or "")
        if path == "/heartbeat":
            if self.mgr.heartbeat(sid, console):
                return 200, {"ok": True}
            return 410, {"ok": False, "closed": self.mgr.closed_info(sid, console) or {"reason": "unknown"}}
        if path == "/close":
            return 200, {"ok": self.mgr.close(sid, console)}
        if path == "/lookup":
            s = self.mgr.get(sid, console)
            if s is None:
                return 404, {"ok": False}
            return 200, {"ok": True, "user": s.user, "tag": s.tag, "element": s.element_id, "path": s.element_path,
                         "uri": s.uri}
        return 404, {"error": "not_found"}

    # -- streams
    def view(self, q, write):
        """Writes frames until the session ends or the client goes. `write(bytes)` raises when the client is gone."""
        sid, console = q.get("sid", ""), q.get("console", "")
        s = self.mgr.get(sid, console)
        if s is None or s.rt is None or s.rt.cap is None:
            write(rfb.closed_frame(self.mgr.closed_info(sid, console) or {"reason": "unknown"}))
            return
        rt = s.rt
        with rt.lock:
            rt.viewer += 1
            me = rt.viewer
        cap = rt.cap
        name = self.catalog.data["plugins"].get(s.uri, {}).get("name") or s.uri
        hello = dict(size_state(rt), uri=s.uri, name=name)
        write(rfb.frame(rfb.T_HELLO, payload=json.dumps(hello).encode()))
        cap.mark_all()
        cap.want.set()
        size = size_state(rt)
        lossy, t_last = None, time.monotonic()
        try:
            while True:
                if rt.viewer != me:
                    return                                   # another viewer took over (page reloaded)
                if s.state == "closed" or cap.stopped:
                    write(rfb.closed_frame(s.closed or {"reason": "ended"}))
                    return
                if size_state(rt) != size:
                    size = size_state(rt)
                    write(rfb.frame(rfb.T_SIZE, w=size["w"], h=size["h"], payload=json.dumps(size).encode()))
                rects = cap.take(0.1)
                now = time.monotonic()
                if not rects:
                    if lossy and now - t_last > rfb.REFINE_AFTER_S:
                        x, y, w, h = lossy
                        lossy = None
                        with cap.lock:
                            rects = cap_rect(cap, x, y, w, h)
                        for x, y, w, h, raw in rects:
                            t, data = rfb.encode(x, y, w, h, raw, lossless=True)
                            write(rfb.frame(t, x, y, w, h, data))
                            rt.frames += 1
                            rt.bytes += len(data)
                        t_last = now
                    elif now - t_last > VIEW_IDLE_S:
                        write(rfb.frame(rfb.T_KEEPALIVE))
                        t_last = now
                    continue
                for x, y, w, h, raw in rects:
                    t, data = rfb.encode(x, y, w, h, raw)
                    if t == rfb.T_JPEG:
                        lossy = _union(lossy, (x, y, w, h))
                    write(rfb.frame(t, x, y, w, h, data))
                    rt.frames += 1
                    rt.bytes += len(data)
                t_last = now
        finally:
            with rt.lock:
                if rt.viewer == me:
                    rt.viewer = 0
                    cap.want.clear()

    def input(self, q, body):
        s = self.mgr.get(q.get("sid", ""), q.get("console", ""))
        if s is None or s.rt is None or s.rt.cap is None:
            return 410
        w, h = s.rt.size
        for ev in rfb.parse_input(body):
            if ev[0] == "ptr":
                s.rt.cap.pointer(ev[1], min(ev[2], max(0, w - 1)), min(ev[3], max(0, h - 1)))
            else:
                s.rt.cap.key(ev[1], ev[2])
        return 204

    def metrics(self):
        st = self.mgr.status()
        return {"fps": 0, "frame_index": 0, "plugin_version": self.version, "sessions": len(st["sessions"]),
                "max_sessions": st["max_sessions"], "catalog_count": len(self.catalog.data["plugins"]),
                "catalog_error": self.catalog.data["error"]}


def cap_rect(cap, x, y, w, h):
    """Raw bytes of one area of the capture (lock held by the caller)."""
    x, y = max(0, x), max(0, y)
    w, h = min(w, cap.ui[0] - x), min(h, cap.ui[1] - y)
    if w <= 0 or h <= 0:
        return []
    stride, rw = cap.W * 4, w * 4
    buf = bytearray(w * h * 4)
    for r in range(h):
        o = (y + r) * stride + x * 4
        buf[r * rw:(r + 1) * rw] = cap.fb[o:o + rw]
    return [(x, y, w, h, bytes(buf))]


def _union(a, b):
    if a is None:
        return b
    x0, y0 = min(a[0], b[0]), min(a[1], b[1])
    x1, y1 = max(a[0] + a[2], b[0] + b[2]), max(a[1] + a[3], b[1] + b[3])
    return (x0, y0, x1 - x0, y1 - y0)


def _query(path):
    if "?" not in path:
        return path, {}
    p, qs = path.split("?", 1)
    from urllib.parse import parse_qsl
    return p, dict(parse_qsl(qs))


def serve(svc, port=8082, metrics_port=8080):
    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _json(self, code, obj):
            b = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)

        def do_GET(self):
            path, q = _query(self.path)
            if path == "/view":
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Cache-Control", "no-store")
                self.end_headers()

                def write(b):
                    self.wfile.write(b)
                    self.wfile.flush()
                try:
                    svc.view(q, write)
                except (BrokenPipeError, ConnectionResetError, OSError):
                    pass
                self.close_connection = True
                return
            code, obj = svc.get(path, q)
            self._json(code, obj)

        def do_POST(self):
            path, q = _query(self.path)
            n = min(int(self.headers.get("Content-Length") or 0), 1 << 16)
            raw = self.rfile.read(n) if n else b""
            if path == "/input":
                code = svc.input(q, raw)
                self.send_response(code)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            try:
                body = json.loads(raw or b"{}")
            except ValueError:
                return self._json(400, {"error": "bad_json"})
            code, obj = svc.post(path, body)
            self._json(code, obj)

    class M(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_GET(self):
            b = json.dumps(svc.metrics()).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)

    ThreadingHTTPServer.daemon_threads = True
    ctl = ThreadingHTTPServer(("", port), H)
    met = ThreadingHTTPServer(("", metrics_port), M)
    threading.Thread(target=met.serve_forever, name="metrics", daemon=True).start()
    return ctl
