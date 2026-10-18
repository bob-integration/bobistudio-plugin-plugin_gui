#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 BOBI SAS, France
"""Native interfaces of the audio console's LV2 plugins — THIN TEMPLATE.

The code lives in the modules pushed next to this script (`files` of the manifest, under /opt/script/plugin_gui/):
sessions (one interface per console, heartbeat), rfb (capture and re-encoding), link (ports <-> console),
service (processes, HTTP). This file checks the image (bobi-gui: Xvfb, x11vnc, bobi_ui_host) and starts the
service; without the image it says so on :8080 / :8082 instead of restarting in a loop.

⚠ `str.format` template: three substitutions only, every literal brace is DOUBLED.
"""
import json
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

CONFIG = {config}
HOSTNAME = "{hostname}"
PLUGIN_VERSION = "{plugin_version}"
NEEDED = ("/usr/local/bin/bobi_ui_host", "/usr/bin/Xvfb", "/usr/bin/x11vnc")


def log(msg):
    print("plugin_gui: %s" % msg, flush=True)


def serve_failure(code, detail):
    """Image without the display stack: the error is published (stable code, translated by the interface as
    plugin.plugin_gui.start.<code>), the process stays alive."""
    log("start refused [%s]: %s" % (code, detail))
    body = json.dumps({{"error_code": code, "error": detail, "running": False, "fps": 0,
                       "plugin_version": PLUGIN_VERSION, "hostname": HOSTNAME}}).encode()

    class H(BaseHTTPRequestHandler):
        def _s(self, c):
            self.send_response(c)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            self._s(200)

        def do_POST(self):
            self._s(503)

        def log_message(self, *a):
            pass
    for port in (int(CONFIG.get("metrics_port", 8080)), int(CONFIG.get("control_port", 8082))):
        srv = HTTPServer(("", port), H)
        threading.Thread(target=srv.serve_forever, daemon=True).start()
    while True:
        time.sleep(3600)


def limit_arenas():
    """Two malloc arenas instead of 8 per core: every HTTP request runs in its own thread, and glibc gave each new
    thread an arena that kept what a closed interface had freed (measured 2026-10-18: +18 MB of PSS per opened
    and closed interface, never given back). Set before the first thread."""
    try:
        import ctypes
        ctypes.CDLL("libc.so.6").mallopt(-8, 2)       # M_ARENA_MAX
    except (OSError, AttributeError):
        pass


def main():
    limit_arenas()
    missing =[p for p in NEEDED if not os.access(p, os.X_OK)]
    if missing:
        return serve_failure("image_without_display", "missing in the image: %s (bobi-gui image expected)"
                             % ", ".join(missing))
    from plugin_gui import service
    svc = service.Service(CONFIG, PLUGIN_VERSION)
    svc.prepare()
    srv = service.serve(svc, int(CONFIG.get("control_port", 8082)), int(CONFIG.get("metrics_port", 8080)))
    log("%s started: up to %d interface(s) at once, heartbeat %.0f s"
        % (PLUGIN_VERSION, svc.mgr.max_sessions, svc.mgr.hb_timeout))
    try:
        srv.serve_forever()
    finally:
        svc.mgr.stop_all()


if __name__ == "__main__":
    main()
