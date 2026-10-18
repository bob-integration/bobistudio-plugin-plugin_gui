// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 BOBI SAS, France
//
// Panel showing ONE native plugin interface (plugin_gui) inside a console page. Loaded on demand by the console
// (/api/plugins/plugin_gui/ui/viewer_js) — the console carries only its button.
//
//   window.BobiNativeGui.open({ base, sid, w, h, title, onClosed }) -> { close(), detach() }
//     base  "/api/containers/<console>/native-gui" : every request goes through the orchestrator, with the
//           user's session (never a VNC port): <base>/view?sid= (picture), <base>/input?sid= (gestures),
//           <base>/heartbeat and <base>/close.
//
// Picture: frames of src/rfb.py (14-byte header, PNG / JPEG rectangles) decoded IN ORDER on a canvas.
// Gestures (iPad is the reference): one finger = the mouse (a tap clicks, a drag turns a knob), two fingers = pan
// and pinch-zoom of the panel (no click is sent), mouse wheel = the plugin's wheel, ctrl + wheel = zoom.
// Heartbeat every 3 s: the container stops the interface 15 s after the last one (tab closed, iPad asleep).
(function () {
  "use strict";
  if (window.BobiNativeGui) return;
  const P = "plugin.plugin_gui.";
  const T = (k, fb) => { const v = window.I18N && window.I18N[P + k]; return (v && v !== P + k) ? v : fb; };
  const fmt = (s, o) => String(s).replace(/\{(\w+)\}/g, (m, k) => (o && o[k] != null ? o[k] : m));
  const HB_MS = 3000, HDR = 14, TAP_HOLD_MS = 90, TAP_SLOP = 4, LOST_AFTER_MS = 20000;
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
    const st = { W: o.w || 320, H: o.h || 200, zoom: 1, ended: false, abort: new AbortController(), hb: null,
                 q: [], busy: false, mask: 0, last: [0, 0], draw: Promise.resolve(), retries: 0 };
    // ── DOM
    const panel = el("section", "bngui-panel", document.body);
    panel.setAttribute("role", "dialog");
    panel.setAttribute("aria-label", o.title || T("title", "Interface native"));
    const head = el("header", "bngui-head", panel);
    el("span", "bngui-title", head, o.title || T("title", "Interface native"));
    const tools = el("div", "bngui-tools", head);
    btn(tools, "−", T("zoom_out", "Réduire"), () => setZoom(st.zoom / 1.25));
    const zl = btn(tools, "100 %", T("fit", "Ajuster au panneau"), () => fit());
    btn(tools, "+", T("zoom_in", "Agrandir"), () => setZoom(st.zoom * 1.25));
    btn(tools, "⤢", T("maximize", "Agrandir le panneau"), () => { panel.classList.toggle("bngui-max"); fit(); });
    btn(tools, "✕ " + T("close", "Fermer"), T("close_hint", "Fermer l'interface native"), () => api.close());
    const body = el("div", "bngui-body", panel);
    const stage = el("div", "bngui-stage", body);
    const cv = el("canvas", "bngui-canvas", stage);
    cv.tabIndex = 0;
    const g = cv.getContext("2d");
    const msg = el("div", "bngui-msg", body, T("connecting", "Ouverture de l'interface…"));
    function size(w, h) {
      st.W = w; st.H = h; cv.width = w; cv.height = h;
      g.fillStyle = getComputedStyle(body).backgroundColor || "black";
      g.fillRect(0, 0, w, h);
      setZoom(st.zoom);
    }
    function setZoom(z) {
      st.zoom = Math.max(0.25, Math.min(4, z));
      cv.style.width = Math.round(st.W * st.zoom) + "px";
      cv.style.height = Math.round(st.H * st.zoom) + "px";
      zl.textContent = Math.round(st.zoom * 100) + " %";
    }
    function fit() {
      const r = body.getBoundingClientRect();
      if (r.width > 0 && r.height > 0) setZoom(Math.min(r.width / st.W, r.height / st.H, 2));
    }
    size(st.W, st.H);
    requestAnimationFrame(() => { if (st.W > body.clientWidth || st.H > body.clientHeight) fit(); });

    // ── picture
    function frameIn(t, x, y, w, h, p) {
      if (t === 1) {
        let j = {}; try { j = JSON.parse(new TextDecoder().decode(p)); } catch (e) { /* keep size */ }
        if (j.w && j.h && (j.w !== st.W || j.h !== st.H)) size(j.w, j.h);
        msg.hidden = true;
      } else if (t === 2 || t === 3) {
        const blob = new Blob([p], { type: t === 2 ? "image/png" : "image/jpeg" });
        st.draw = st.draw.then(() => createImageBitmap(blob)).then((bmp) => { g.drawImage(bmp, x, y); bmp.close && bmp.close(); })
          .catch(() => { /* one bad rectangle: the next frame repaints */ });
      } else if (t === 4) {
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
    const at = (e) => {
      const r = cv.getBoundingClientRect();
      return [Math.max(0, Math.min(st.W - 1, Math.round((e.clientX - r.left) / st.zoom))),
              Math.max(0, Math.min(st.H - 1, Math.round((e.clientY - r.top) / st.zoom)))];
    };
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
      if (e.ctrlKey) { setZoom(st.zoom * (e.deltaY < 0 ? 1.1 : 1 / 1.1)); return; }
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
          setZoom(pinch.z * c[2] / pinch.d);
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
        panel.remove();
        if (!was && o.onClosed) { try { o.onClosed({ reason: "closed", self: true }); } catch (e) { /* page gone */ } }
      },
      detach() { stop(); panel.remove(); },
    };
    st.hb = setInterval(beat, HB_MS);
    window.addEventListener("pagehide", () => api.close(), { once: true });
    view();
    return api;
  }

  window.BobiNativeGui = { open };
})();
