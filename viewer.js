// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 BOBI SAS, France
//
// Panel showing ONE native plugin interface (plugin_gui) inside a console page. Loaded on demand by the console
// (/api/plugins/plugin_gui/ui/viewer_js) — the console carries only its button.
//
//   window.BobiNativeGui.open({ base, sid, w, h, uri, title, onClosed }) -> { close(), detach() }
//     base  "/api/containers/<console>/native-gui" : every request goes through the orchestrator, with the
//           user's session (never a VNC port): <base>/view?sid= (picture), <base>/input?sid= (gestures),
//           <base>/heartbeat and <base>/close.
//     uri   the plugin's URI: the panel size the operator chose for THIS plugin is remembered (0.1.3)
//   window.BobiNativeGui.geo : the pure geometry below (scale, coordinates, panel memory), run by
//           tests/verif_native_gui_taille.py in node.
//
// Size (0.1.3): the container publishes the interface's REAL size (bobi_ui_host: what the interface asked for
// through ui:resize, else the geometry of its window) and every change it makes to it (a tab of another size);
// the panel takes that size plus its own frame, within the browser window. The picture is shown 1:1 when it fits,
// else reduced proportionally to fit ("Fit"); "1:1" shows it at its real size with scrolling. Gestures are
// converted from the canvas as it is DRAWN on screen (whatever the scale), never from a zoom value.
// Panel (0.1.3): moved by its title bar (mouse at once; finger after a long press, so that a touch never moves it
// by accident), resized by the grip in its corner; its position and, per plugin, its size are remembered in this
// browser (localStorage), and it is brought back into the window when the window shrinks.
// Gestures (iPad is the reference): one finger = the mouse (a tap clicks, a drag turns a knob), two fingers = pan
// and pinch-zoom of the picture (no click is sent), mouse wheel = the plugin's wheel, ctrl + wheel = zoom.
// Heartbeat every 3 s: the container stops the interface 15 s after the last one (tab closed, iPad asleep).
(function () {
  "use strict";
  if (window.BobiNativeGui) return;
  const P = "plugin.plugin_gui.";
  const T = (k, fb) => { const v = window.I18N && window.I18N[P + k]; return (v && v !== P + k) ? v : fb; };
  const fmt = (s, o) => String(s).replace(/\{(\w+)\}/g, (m, k) => (o && o[k] != null ? o[k] : m));
  const HB_MS = 3000, HDR = 14, TAP_HOLD_MS = 90, TAP_SLOP = 4, LOST_AFTER_MS = 20000, LONG_PRESS_MS = 350, DRAG_SLOP = 8;
  const STORE_KEY = "bobi.ngui.panel";
  const REASONS = {
    closed: "Interface fermée.", replaced: "Fermée : {by} a ouvert {name} sur cette console.",
    heartbeat: "Fermée : la page ne donnait plus signe de vie.", ui_closed: "Le plugin a fermé son interface.",
    element_gone: "Le plugin a été retiré de la console.", plugin_changed: "Le plugin de cet emplacement a changé.",
    console_unreachable: "La console ne répond plus.", unknown: "Cette interface n'existe plus.",
    start_failed: "L'interface n'a pas pu démarrer.", shutdown: "Le conteneur d'interfaces s'est arrêté.",
    lost: "Liaison perdue avec l'interface.",
  };
  const reasonText = (info) => fmt(T("closed." + (info && info.reason || "unknown"), REASONS[(info && info.reason) || "unknown"] || REASONS.unknown),
    { by: (info && info.by) || "?", name: (info && (info.name || info.uri)) || "?" });

  const KEYS = { Backspace: 0xff08, Tab: 0xff09, Enter: 0xff0d, Escape: 0xff1b, Delete: 0xffff, Home: 0xff50,
    ArrowLeft: 0xff51, ArrowUp: 0xff52, ArrowRight: 0xff53, ArrowDown: 0xff54, PageUp: 0xff55, PageDown: 0xff56,
    End: 0xff57, Shift: 0xffe1, Control: 0xffe3, Alt: 0xffe9, Meta: 0xffe7 };
  const keysym = (e) => KEYS[e.key] || (e.key && e.key.length === 1 ? (e.key.charCodeAt(0) < 256 ? e.key.charCodeAt(0) : 0x01000000 | e.key.charCodeAt(0)) : 0);

  // ── geometry: pure, no DOM ────────────────────────────────────────────────────────────────────────────────
  const clamp = (v, lo, hi) => Math.max(lo, Math.min(hi, v));
  const num = (v) => typeof v === "number" && isFinite(v);
  const GEO = {
    MIN_W: 280, MIN_H: 180, MARGIN: 8, MIN_SCALE: 0.1, MAX_SCALE: 4, MAX_SIZES: 40,
    // Scale showing a w x h interface in an area aw x ah: 1 when it fits, else the largest that fits, never more
    // than 1 (an enlarged picture of a few pixels gains nothing and blurs).
    fitScale(w, h, aw, ah) {
      if (!(w > 0 && h > 0 && aw > 0 && ah > 0)) return 1;
      return clamp(Math.min(1, aw / w, ah / h), GEO.MIN_SCALE, 1);
    },
    // A point of the screen (clientX / clientY) -> the interface pixel under it. `box` = where the canvas CONTENT
    // is drawn on screen {left, top, width, height} in CSS pixels, W x H = its pixels. The ratio is read from the
    // drawn box, never from a zoom value: rounding of the CSS size, a border, a browser zoom… cannot shift a click.
    toUi(cx, cy, box, W, H) {
      const sx = box.width > 0 ? W / box.width : 1, sy = box.height > 0 ? H / box.height : 1;
      return [clamp(Math.floor((cx - box.left) * sx), 0, Math.max(0, W - 1)),
              clamp(Math.floor((cy - box.top) * sy), 0, Math.max(0, H - 1))];
    },
    // A panel rectangle {x, y, w, h} brought inside a vw x vh window: never larger than it, never past its edges
    // (the title bar, and so the means to move it, always on screen).
    clampRect(r, vw, vh) {
      const m = GEO.MARGIN, aw = Math.max(1, vw - 2 * m), ah = Math.max(1, vh - 2 * m);
      const w = clamp(num(r.w) ? r.w : GEO.MIN_W, Math.min(GEO.MIN_W, aw), aw);
      const h = clamp(num(r.h) ? r.h : GEO.MIN_H, Math.min(GEO.MIN_H, ah), ah);
      return { x: Math.round(clamp(num(r.x) ? r.x : vw - m - w, m, Math.max(m, vw - m - w))),
               y: Math.round(clamp(num(r.y) ? r.y : vh - m - h, m, Math.max(m, vh - m - h))),
               w: Math.round(w), h: Math.round(h) };
    },
    // Panel size that shows a uiW x uiH interface 1:1, its frame (title bar, borders, padding) being chromeW x
    // chromeH — within the window (clampRect does the rest).
    panelFor(uiW, uiH, chromeW, chromeH, vw, vh) {
      const m = GEO.MARGIN;
      return { w: Math.min(Math.max(GEO.MIN_W, uiW + chromeW), vw - 2 * m), h: Math.min(Math.max(GEO.MIN_H, uiH + chromeH), vh - 2 * m) };
    },
    // Memory of this browser: {x, y} of the panel, and the size chosen per plugin {uri: [w, h]}. Anything
    // unreadable is forgotten, never trusted (it would place the panel off screen).
    load(storage) {
      const mem = { pos: null, sizes: {} };
      let j = null;
      try { j = JSON.parse(storage.getItem(STORE_KEY) || "null"); } catch (e) { return mem; }
      if (!j || typeof j !== "object") return mem;
      if (num(j.x) && num(j.y)) mem.pos = { x: j.x, y: j.y };
      if (j.sizes && typeof j.sizes === "object")
        Object.keys(j.sizes).forEach((u) => { const s = j.sizes[u]; if (Array.isArray(s) && num(s[0]) && num(s[1]) && s[0] > 0 && s[1] > 0) mem.sizes[u] = [s[0], s[1]]; });
      return mem;
    },
    save(storage, mem) {
      const keys = Object.keys(mem.sizes || {});
      const sizes = {};
      keys.slice(Math.max(0, keys.length - GEO.MAX_SIZES)).forEach((u) => { sizes[u] = mem.sizes[u]; });   // the latest only
      mem.sizes = sizes;
      const j = { v: 1, sizes };
      if (mem.pos) { j.x = Math.round(mem.pos.x); j.y = Math.round(mem.pos.y); }
      try { storage.setItem(STORE_KEY, JSON.stringify(j)); return true; } catch (e) { return false; }
    },
    remember(mem, uri, w, h) {           // most recent last (save keeps the latest MAX_SIZES)
      if (!uri) return;
      delete mem.sizes[uri];
      mem.sizes[uri] = [Math.round(w), Math.round(h)];
    },
  };
  const store = () => { try { return window.localStorage || null; } catch (e) { return null; } };
  const NOSTORE = { getItem: () => null, setItem: () => { throw new Error("no storage"); } };

  function el(tag, cls, parent, text) {
    const n = document.createElement(tag);
    if (cls) n.className = cls;
    if (text != null) n.textContent = text;
    if (parent) parent.appendChild(n);
    return n;
  }
  function btn(parent, label, title, onClick) {
    const b = el("button", "bngui-btn", parent, label); b.type = "button";
    if (title) { b.title = title; b.setAttribute("aria-label", title); }
    b.addEventListener("click", onClick);
    return b;
  }

  function open(o) {
    const st = { W: o.w || 320, H: o.h || 200, zoom: 1, mode: "fit", ended: false, abort: new AbortController(), hb: null,
                 q: [], busy: false, mask: 0, last: [0, 0], draw: Promise.resolve(), retries: 0,
                 uri: o.uri || "", info: null, want: null, userSized: false, max: null };
    const storage = store() || NOSTORE;
    const mem = GEO.load(storage);
    // ── DOM
    const panel = el("section", "bngui-panel", document.body);
    panel.setAttribute("role", "dialog");
    panel.setAttribute("aria-label", o.title || T("title", "Interface native"));
    const head = el("header", "bngui-head", panel);
    head.title = T("move_hint", "Déplacer le panneau : glisser la barre de titre (au doigt : appui long)");
    el("span", "bngui-title", head, o.title || T("title", "Interface native"));
    const tools = el("div", "bngui-tools", head);
    btn(tools, "−", T("zoom_out", "Réduire"), () => setZoom(st.zoom / 1.25, "manual"));
    const bFit = btn(tools, T("fit_short", "Ajuster"), T("fit", "Ajuster au panneau"), () => { st.mode = "fit"; refit(); });
    const b11 = btn(tools, "1:1", T("one_to_one", "Taille réelle (1:1), avec défilement"), () => setZoom(1, "manual"));
    btn(tools, "+", T("zoom_in", "Agrandir"), () => setZoom(st.zoom * 1.25, "manual"));
    btn(tools, "⤢", T("maximize", "Agrandir le panneau"), () => toggleMax());
    btn(tools, "✕ " + T("close", "Fermer"), T("close_hint", "Fermer l'interface native"), () => api.close());
    const body = el("div", "bngui-body", panel);
    const stage = el("div", "bngui-stage", body);
    const cv = el("canvas", "bngui-canvas", stage);
    cv.tabIndex = 0;
    const g = cv.getContext("2d");
    const msg = el("div", "bngui-msg", body, T("connecting", "Ouverture de l'interface…"));
    const foot = el("footer", "bngui-foot", panel);              // status line: size and scale; the grip in its corner
    const sizeLbl = el("span", "bngui-size", foot, "");
    const grip = el("div", "bngui-grip", panel);
    grip.setAttribute("role", "separator");
    grip.title = T("resize_hint", "Redimensionner le panneau (double appui : taille de l'interface)");
    grip.setAttribute("aria-label", grip.title);

    // ── panel rectangle
    const vw = () => document.documentElement.clientWidth || window.innerWidth;
    const vh = () => window.innerHeight || document.documentElement.clientHeight;
    function place(r, keepWant) {
      const c = GEO.clampRect(r, vw(), vh());
      panel.style.left = c.x + "px"; panel.style.top = c.y + "px";
      panel.style.width = c.w + "px"; panel.style.height = c.h + "px";
      if (!keepWant) st.want = { x: r.x, y: r.y, w: r.w, h: r.h };
      st.rect = c;
      return c;
    }
    // frame of the panel around the picture at 1:1: everything that is not the interface's pixels
    function chrome() {
      const cs = getComputedStyle(stage);
      const sx = (parseFloat(cs.paddingLeft) || 0) + (parseFloat(cs.paddingRight) || 0) + (cv.offsetWidth - cv.clientWidth);
      const sy = (parseFloat(cs.paddingTop) || 0) + (parseFloat(cs.paddingBottom) || 0) + (cv.offsetHeight - cv.clientHeight);
      const sb = 2;                                                   // a hair against a scroll bar from rounding
      return [panel.offsetWidth - body.clientWidth + sx + sb, panel.offsetHeight - body.clientHeight + sy + sb];
    }
    // the panel takes the interface's size (unless the operator chose one for this plugin)
    function sizeToContent() {
      if (st.userSized || st.max) return;
      // up to three passes: at its new width the title bar may wrap onto another line (or stop wrapping)
      // the corner that stays put: the top left once the operator has placed the panel, else the bottom right
      // (where it opens by default)
      for (let i = 0; i < 3; i++) {
        const c = chrome(), s = GEO.panelFor(st.W, st.H, c[0], c[1], vw(), vh()), r = st.rect || {};
        if (r.w === Math.round(s.w) && r.h === Math.round(s.h)) break;
        if (mem.pos) place({ x: r.x, y: r.y, w: s.w, h: s.h });
        else place({ x: r.x + r.w - s.w, y: r.y + r.h - s.h, w: s.w, h: s.h });
      }
    }
    function initialRect() {
      const s = st.uri && mem.sizes[st.uri];
      if (s) st.userSized = true;
      const w = s ? s[0] : Math.min(1120, vw() * 0.96), h = s ? s[1] : Math.min(640, vh() * 0.72);
      const m = GEO.MARGIN, pos = mem.pos || { x: vw() - m - w, y: vh() - m - h };   // bottom right by default
      place({ x: pos.x, y: pos.y, w, h });
    }
    function toggleMax() {
      if (st.max) { const r = st.max; st.max = null; panel.classList.remove("bngui-max"); place(r); }
      else { st.max = st.want; panel.classList.add("bngui-max"); place({ x: 0, y: 0, w: vw(), h: vh() }, true); }
      refit();
    }
    function persistPos() { if (st.rect) { mem.pos = { x: st.rect.x, y: st.rect.y }; GEO.save(storage, mem); } }
    function persistSize() { if (st.rect && st.uri) { GEO.remember(mem, st.uri, st.rect.w, st.rect.h); GEO.save(storage, mem); } }

    // ── picture size and scale
    function size(w, h) {
      st.W = w; st.H = h; cv.width = w; cv.height = h;
      g.fillStyle = getComputedStyle(body).backgroundColor || "black";
      g.fillRect(0, 0, w, h);
      setZoom(st.zoom, st.mode);
      sizeToContent();
      refit();
    }
    function label() {
      const i = st.info, src = i && i.source ? T("source." + i.source, i.source) : "";
      sizeLbl.textContent = st.W + " × " + st.H + " · " + Math.round(st.zoom * 100) + " %" + (i && i.clipped ? " · " + T("clipped", "rognée") : "");
      sizeLbl.title = fmt(T("size_hint", "Taille de l'interface : {w} × {h} ({src})"), { w: (i && i.ui_w) || st.W, h: (i && i.ui_h) || st.H, src: src || "?" });
      bFit.setAttribute("aria-pressed", String(st.mode === "fit"));
      b11.setAttribute("aria-pressed", String(st.mode !== "fit" && st.zoom === 1));
      // « Ajuster » never scrolls: a scrollbar appearing at 100 % shrank the room, the fit dropped to 95 %, the bar went
      // away, the fit went back to 100 %… the picture flickered for ever (2026-10-18, operator's video, ZamDelay)
      body.classList.toggle("bngui-body--fit", st.mode === "fit");
    }
    function setZoom(z, mode) {
      if (mode) st.mode = mode;
      st.zoom = clamp(z, GEO.MIN_SCALE, GEO.MAX_SCALE);
      cv.style.width = (st.W * st.zoom) + "px";
      cv.style.height = (st.H * st.zoom) + "px";
      label();
    }
    function refit() {
      if (st.mode !== "fit") { label(); return; }
      const cs = getComputedStyle(stage);
      const px = (parseFloat(cs.paddingLeft) || 0) + (parseFloat(cs.paddingRight) || 0) + (cv.offsetWidth - cv.clientWidth);
      const py = (parseFloat(cs.paddingTop) || 0) + (parseFloat(cs.paddingBottom) || 0) + (cv.offsetHeight - cv.clientHeight);
      setZoom(GEO.fitScale(st.W, st.H, body.clientWidth - px, body.clientHeight - py));
    }
    initialRect();
    size(st.W, st.H);
    const ro = window.ResizeObserver ? new ResizeObserver(() => refit()) : null;
    if (ro) ro.observe(body);
    const onWinResize = () => { place(st.max ? { x: 0, y: 0, w: vw(), h: vh() } : st.want, true); refit(); };
    window.addEventListener("resize", onWinResize);

    // ── moving: the title bar. Mouse / pen at once; a finger after LONG_PRESS_MS without moving (a touch that
    // slides first is not a move: nothing happens), so that the panel never follows a stray touch.
    let mv = null;
    head.addEventListener("pointerdown", (e) => {
      if (e.target.closest("button") || st.max) return;
      if (e.pointerType === "mouse" && e.button !== 0) return;
      e.preventDefault();
      try { head.setPointerCapture(e.pointerId); } catch (x) { /* already gone */ }
      mv = { id: e.pointerId, x: e.clientX, y: e.clientY, r: st.rect, on: e.pointerType !== "touch", timer: null };
      if (!mv.on) {
        const me = mv;
        me.timer = setTimeout(() => { if (mv === me) { me.on = true; panel.classList.add("bngui-moving"); } }, LONG_PRESS_MS);
      } else panel.classList.add("bngui-moving");
    });
    head.addEventListener("pointermove", (e) => {
      if (!mv || e.pointerId !== mv.id) return;
      const dx = e.clientX - mv.x, dy = e.clientY - mv.y;
      if (!mv.on) { if (Math.hypot(dx, dy) > DRAG_SLOP) { clearTimeout(mv.timer); mv = null; } return; }
      place({ x: mv.r.x + dx, y: mv.r.y + dy, w: mv.r.w, h: mv.r.h });
    });
    const moveEnd = (e) => {
      if (!mv || e.pointerId !== mv.id) return;
      clearTimeout(mv.timer);
      const was = mv.on;
      mv = null;
      panel.classList.remove("bngui-moving");
      if (was) persistPos();
    };
    head.addEventListener("pointerup", moveEnd);
    head.addEventListener("pointercancel", moveEnd);
    // ── resizing: the grip (its own target, 44 px: no long press needed). Double tap: back to the interface's size.
    let rz = null;
    grip.addEventListener("pointerdown", (e) => {
      if (st.max || (e.pointerType === "mouse" && e.button !== 0)) return;
      e.preventDefault(); e.stopPropagation();
      try { grip.setPointerCapture(e.pointerId); } catch (x) { /* already gone */ }
      rz = { id: e.pointerId, x: e.clientX, y: e.clientY, r: st.rect, moved: false };
    });
    grip.addEventListener("pointermove", (e) => {
      if (!rz || e.pointerId !== rz.id) return;
      const dx = e.clientX - rz.x, dy = e.clientY - rz.y;
      if (Math.hypot(dx, dy) > 2) rz.moved = true;
      place({ x: rz.r.x, y: rz.r.y, w: rz.r.w + dx, h: rz.r.h + dy });
    });
    let rzMoved = false;
    const rzEnd = (e) => {
      if (!rz || e.pointerId !== rz.id) return;
      rzMoved = rz.moved;
      rz = null;
      if (rzMoved) { st.userSized = true; persistSize(); }
    };
    grip.addEventListener("pointerup", rzEnd);
    grip.addEventListener("pointercancel", rzEnd);
    let lastTap = 0;
    grip.addEventListener("click", () => {
      if (rzMoved) { rzMoved = false; lastTap = 0; return; }      // the end of a resize, not a tap
      const t = Date.now();
      if (t - lastTap < 350) {                       // double tap / double click: forget the chosen size
        if (st.uri) { delete mem.sizes[st.uri]; GEO.save(storage, mem); }
        st.userSized = false; st.mode = "fit"; sizeToContent();
      }
      lastTap = t;
    });

    // ── picture
    function sizeInfo(p) {
      let j = null; try { j = JSON.parse(new TextDecoder().decode(p)); } catch (e) { /* none (container older than 0.1.3) */ }
      return j && typeof j === "object" ? j : null;
    }
    function frameIn(t, x, y, w, h, p) {
      if (t === 1) {
        const j = sizeInfo(p) || {};
        st.info = j.source ? j : st.info;
        if (j.uri && !st.uri) {                     // a console older than 0.1.3 does not give the uri: the stream does
          st.uri = j.uri;
          const s = mem.sizes[st.uri];
          if (s && !st.max) { st.userSized = true; place({ x: st.rect.x, y: st.rect.y, w: s[0], h: s[1] }); }
        }
        if (j.w && j.h && (j.w !== st.W || j.h !== st.H)) size(j.w, j.h); else label();
        msg.hidden = true;
      } else if (t === 2 || t === 3) {
        const blob = new Blob([p], { type: t === 2 ? "image/png" : "image/jpeg" });
        st.draw = st.draw.then(() => createImageBitmap(blob)).then((bmp) => { g.drawImage(bmp, x, y); bmp.close && bmp.close(); })
          .catch(() => { /* one bad rectangle: the next frame repaints */ });
      } else if (t === 4) {
        const j = p && p.length ? sizeInfo(p) : null;
        if (j) st.info = j;
        size(w, h);
      } else if (t === 9) {
        let j = {}; try { j = JSON.parse(new TextDecoder().decode(p)); } catch (e) { /* unknown */ }
        end(j);
      }
    }
    async function view() {
      let r;
      try {
        r = await fetch(o.base + "/view?sid=" + encodeURIComponent(o.sid), { cache: "no-store", signal: st.abort.signal });
      } catch (e) { return retry(); }
      if (r.status === 410) return end({ reason: "unknown" });
      if (!r.ok || !r.body) return retry();
      const rd = r.body.getReader();
      let buf = new Uint8Array(0);
      for (;;) {
        let chunk;
        try { chunk = await rd.read(); } catch (e) { break; }
        if (chunk.done) break;
        const n = new Uint8Array(buf.length + chunk.value.length); n.set(buf); n.set(chunk.value, buf.length); buf = n;
        while (buf.length >= HDR) {
          const dv = new DataView(buf.buffer, buf.byteOffset, buf.length);
          const len = dv.getUint32(10);
          if (buf.length < HDR + len) break;
          frameIn(dv.getUint8(0), dv.getUint16(2), dv.getUint16(4), dv.getUint16(6), dv.getUint16(8), buf.slice(HDR, HDR + len));
          buf = buf.slice(HDR + len);
          st.retries = 0;
        }
        if (st.ended) return;
      }
      retry();
    }
    // The picture stream breaks when the orchestrator restarts or another controller takes over (HA): keep trying
    // as long as the container may still hold the session (it stops it 15 s after the last heartbeat), then give
    // up. The new controller rebuilds the binding from its table or from the container (app/native_gui.py).
    function retry() {
      if (st.ended) return;
      const now = Date.now();
      if (!st.retries++) st.lostAt = now;
      if (now - st.lostAt > LOST_AFTER_MS) return end({ reason: "lost" });
      msg.hidden = false; msg.textContent = T("reconnecting", "Liaison interrompue, reprise…");
      setTimeout(() => { if (!st.ended) view(); }, 1000);
    }

    // ── gestures -> container (one request in flight, pointer moves coalesced)
    function push(type, a, b, c) {
      const last = st.q[st.q.length - 1];
      if (type === 1 && last && last[0] === 1 && last[1] === a) { last[2] = b; last[3] = c; }
      else st.q.push([type, a, b, c]);
      flush();
    }
    function flush() {
      if (st.busy || !st.q.length || st.ended) return;
      const evs = st.q.splice(0, 64), ab = new ArrayBuffer(evs.length * 6), dv = new DataView(ab);
      evs.forEach((e, i) => {
        dv.setUint8(i * 6, e[0]); dv.setUint8(i * 6 + 1, e[1]);
        if (e[0] === 1) { dv.setUint16(i * 6 + 2, e[2]); dv.setUint16(i * 6 + 4, e[3]); }
        else { dv.setUint16(i * 6 + 2, (e[2] >>> 16) & 0xffff); dv.setUint16(i * 6 + 4, e[2] & 0xffff); }
      });
      st.busy = true;
      fetch(o.base + "/input?sid=" + encodeURIComponent(o.sid), { method: "POST", body: ab, headers: { "Content-Type": "application/octet-stream" } })
        .then((r) => { if (r.status === 410) end({ reason: "unknown" }); }).catch(() => { /* next gesture retries */ })
        .then(() => { st.busy = false; flush(); });
    }
    // where the canvas content is DRAWN (inside its border), in CSS pixels
    const drawn = () => {
      const r = cv.getBoundingClientRect(), bx = (cv.offsetWidth - cv.clientWidth) / 2, by = (cv.offsetHeight - cv.clientHeight) / 2;
      return { left: r.left + bx, top: r.top + by, width: r.width - 2 * bx, height: r.height - 2 * by };
    };
    const at = (e) => GEO.toUi(e.clientX, e.clientY, drawn(), st.W, st.H);
    const ptr = (mask, p) => { st.mask = mask; st.last = p; push(1, mask, p[0], p[1]); };
    // mouse / pen: straight through
    const BTN = [1, 2, 4];
    cv.addEventListener("pointerdown", (e) => {
      if (e.pointerType === "touch") return;
      cv.focus(); cv.setPointerCapture(e.pointerId); e.preventDefault();
      ptr(st.mask | (BTN[e.button] || 1), at(e));
    });
    cv.addEventListener("pointermove", (e) => { if (e.pointerType !== "touch") ptr(st.mask, at(e)); });
    cv.addEventListener("pointerup", (e) => { if (e.pointerType !== "touch") ptr(st.mask & ~(BTN[e.button] || 1), at(e)); });
    cv.addEventListener("contextmenu", (e) => e.preventDefault());
    cv.addEventListener("wheel", (e) => {
      e.preventDefault();
      if (e.ctrlKey) { setZoom(st.zoom * (e.deltaY < 0 ? 1.1 : 1 / 1.1), "manual"); return; }
      const p = at(e), b = e.deltaY < 0 ? 8 : 16;
      push(1, st.mask | b, p[0], p[1]); push(1, st.mask, p[0], p[1]);
    }, { passive: false });
    // touch: one finger = mouse (down delayed TAP_HOLD_MS so that a second finger can still make it a pan / zoom)
    const tc = new Map();
    let tmode = null, tstart = null, pinch = null;
    const cen = () => { const a = [...tc.values()]; return [(a[0].x + a[1].x) / 2, (a[0].y + a[1].y) / 2, Math.hypot(a[0].x - a[1].x, a[0].y - a[1].y)]; };
    function touchDown(e) {
      tc.set(e.pointerId, { x: e.clientX, y: e.clientY });
      if (tc.size === 1) {
        tmode = "wait"; tstart = { e: { clientX: e.clientX, clientY: e.clientY }, t: performance.now() };
        setTimeout(() => { if (tmode === "wait" && tc.size === 1) { tmode = "mouse"; ptr(1, at(tstart.e)); } }, TAP_HOLD_MS);
      } else if (tc.size === 2) {
        if (tmode === "mouse") ptr(0, st.last);          // a drag turned into a pan: let go of the knob
        tmode = "pan";
        const c = cen(); pinch = { x: c[0], y: c[1], d: c[2], z: st.zoom };
      }
    }
    function touchMove(e) {
      const t = tc.get(e.pointerId);
      if (!t) return;
      t.x = e.clientX; t.y = e.clientY;
      if (tmode === "wait" && Math.hypot(e.clientX - tstart.e.clientX, e.clientY - tstart.e.clientY) > TAP_SLOP) {
        tmode = "mouse"; ptr(1, at(tstart.e));
      }
      if (tmode === "mouse") ptr(1, at(e));
      else if (tmode === "pan" && tc.size === 2) {
        const c = cen();
        if (pinch.d > 0) {
          const r = body.getBoundingClientRect(), z0 = st.zoom;
          setZoom(pinch.z * c[2] / pinch.d, "manual");
          const k = st.zoom / z0, ox = c[0] - r.left, oy = c[1] - r.top;     // zoom around the fingers
          body.scrollLeft = (body.scrollLeft + ox) * k - ox; body.scrollTop = (body.scrollTop + oy) * k - oy;
        }
        body.scrollLeft -= c[0] - pinch.x; body.scrollTop -= c[1] - pinch.y;
        pinch.x = c[0]; pinch.y = c[1];
      }
    }
    function touchUp(e) {
      if (!tc.has(e.pointerId)) return;
      tc.delete(e.pointerId);
      if (tmode === "wait") { const p = at(tstart.e); ptr(1, p); ptr(0, p); tmode = null; }   // a tap: click
      else if (tmode === "mouse" && tc.size === 0) { ptr(0, at(e)); tmode = null; }
      else if (tc.size === 0) tmode = null;
    }
    cv.addEventListener("pointerdown", (e) => { if (e.pointerType === "touch") { e.preventDefault(); cv.setPointerCapture(e.pointerId); touchDown(e); } });
    cv.addEventListener("pointermove", (e) => { if (e.pointerType === "touch") { e.preventDefault(); touchMove(e); } });
    cv.addEventListener("pointerup", (e) => { if (e.pointerType === "touch") touchUp(e); });
    cv.addEventListener("pointercancel", (e) => { if (e.pointerType === "touch") touchUp(e); });
    // keyboard: only while the canvas has the focus
    const key = (down) => (e) => { const k = keysym(e); if (!k) return; e.preventDefault(); push(2, down ? 1 : 0, k, 0); };
    cv.addEventListener("keydown", key(true));
    cv.addEventListener("keyup", key(false));

    // ── life
    function beat() {
      fetch(o.base + "/heartbeat", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ sid: o.sid }) })
        .then((r) => (r.status === 410 ? r.json().then((j) => end((j && j.closed) || { reason: "unknown" })) : null))
        .catch(() => { /* a missed beat: the container tolerates five */ });
    }
    function stop() {
      st.ended = true;
      clearInterval(st.hb);
      try { st.abort.abort(); } catch (e) { /* done */ }
    }
    function teardown() {
      window.removeEventListener("resize", onWinResize);
      if (ro) ro.disconnect();
      panel.remove();
    }
    function end(info) {
      if (st.ended) return;
      stop();
      msg.hidden = false;
      msg.textContent = reasonText(info);
      panel.classList.add("bngui-ended");
      if (o.onClosed) { try { o.onClosed(info || {}); } catch (e) { /* page gone */ } }
    }
    const api = {
      close() {
        const was = st.ended;
        stop();
        if (!was) fetch(o.base + "/close", { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify({ sid: o.sid }), keepalive: true }).catch(() => {});
        teardown();
        if (!was && o.onClosed) { try { o.onClosed({ reason: "closed", self: true }); } catch (e) { /* page gone */ } }
      },
      detach() { stop(); teardown(); },
    };
    st.hb = setInterval(beat, HB_MS);
    window.addEventListener("pagehide", () => api.close(), { once: true });
    view();
    return api;
  }

  window.BobiNativeGui = { open, geo: GEO };
})();
