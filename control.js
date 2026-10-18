// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 BOBI SAS, France
//
// plugin_gui — page of the container: what is open right now (one interface at most per console) and which
// plugins can be shown. The interfaces themselves open from a console's plugin fiche (viewer.js), never here.
window.MXLPlugins = window.MXLPlugins || {};
window.MXLPlugins.plugin_gui = (function () {
  "use strict";
  let EL = null, VMID = null, BASE = null, timer = null, cat = null;
  const P = "plugin.plugin_gui.";
  const T = (k, fb) => { const v = window.I18N && window.I18N[P + k]; return (v && v !== P + k) ? v : fb; };
  const fmt = (s, o) => String(s).replace(/\{(\w+)\}/g, (m, k) => (o && o[k] != null ? o[k] : m));
  const esc = (s) => String(s == null ? "" : s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const api = (p) => (BASE ? BASE + "/plugin" + p : "/api/containers/" + VMID + "/plugin" + p);

  async function get(p) { const r = await fetch(api(p), { cache: "no-store" }); if (!r.ok) throw new Error("HTTP " + r.status); return r.json(); }

  // the interface's own size and where it comes from (0.1.3: service.size_state)
  function sizeCell(z) {
    if (!z) return "—";
    return esc(z.ui_w + " × " + z.ui_h) + " · " + esc(T("source." + z.source, z.source)) + (z.fixed ? " · " + esc(T("fixed", "taille fixe")) : "") +
      (z.clipped ? " · " + esc(fmt(T("clipped_to", "rognée à {w} × {h}"), { w: z.w, h: z.h })) : "");
  }
  function render(st) {
    if (!EL) return;
    const names = (cat && cat.plugins) || {};
    const rows = (st.sessions || []).map((s) => "<tr><td>" + esc(s.console) + "</td><td>" + esc((names[s.uri] || {}).name || s.uri) +
      "</td><td>" + esc(s.user) + "</td><td>" + esc(T("state." + s.state, s.state)) + "</td><td>" + Math.round(s.age_s) + " s</td><td>" +
      (s.viewer ? esc(T("viewer_on", "affichée")) : esc(T("viewer_off", "sans panneau"))) + "</td><td>" + sizeCell(s.size_info) + "</td><td>" +
      (s.last_set_ms != null ? s.last_set_ms + " ms" : "—") + "</td></tr>").join("");
    const unusable = cat ? Object.keys(cat.unusable || {}).length : 0;
    EL.innerHTML = '<div class="pgui-root">' +
      '<p class="pgui-lead">' + esc(T("lead", "Les interfaces natives s'ouvrent depuis la fiche d'un plugin, dans la page de la console. Une seule à la fois par console ; elles s'arrêtent seules quand leur page disparaît.")) + "</p>" +
      '<div class="pgui-kpis"><div><b>' + (st.sessions || []).length + " / " + esc(st.max_sessions) + "</b><span>" + esc(T("open_now", "ouvertes")) + "</span></div>" +
      "<div><b>" + esc(st.catalog_count) + "</b><span>" + esc(T("showable", "plugins affichables")) + "</span></div>" +
      "<div><b>" + unusable + "</b><span>" + esc(T("not_showable", "sans interface affichable")) + "</span></div></div>" +
      (st.catalog_error ? '<p class="pgui-err">' + esc(fmt(T("catalog_error", "Liste des plugins illisible : {e}"), { e: st.catalog_error })) + "</p>" : "") +
      (rows ? '<div class="pgui-scroll"><table class="pgui-table"><thead><tr><th>' + esc(T("col.console", "Console")) + "</th><th>" + esc(T("col.plugin", "Plugin")) +
        "</th><th>" + esc(T("col.user", "Ouverte par")) + "</th><th>" + esc(T("col.state", "État")) + "</th><th>" + esc(T("col.age", "Depuis")) +
        "</th><th>" + esc(T("col.viewer", "Panneau")) + "</th><th>" + esc(T("col.size", "Taille")) + "</th><th>" + esc(T("col.set", "Dernier réglage → console")) + "</th></tr></thead><tbody>" + rows + "</tbody></table></div>"
        : '<p class="pgui-empty">' + esc(T("none_open", "Aucune interface ouverte : rien ne tourne.")) + "</p>") + "</div>";
  }
  async function poll() {
    try {
      if (!cat) cat = await get("/catalog").catch(() => null);
      render(await get("/status"));
    } catch (e) {
      if (EL) EL.innerHTML = '<p class="pgui-err">' + esc(T("unreachable", "Conteneur injoignable")) + "</p>";
    }
    if (EL) timer = setTimeout(poll, 2000);
  }
  function mount(el, vmid, ctx) { EL = el; VMID = vmid; BASE = (ctx && ctx.base) || null; cat = null; poll(); }
  function unmount() { clearTimeout(timer); timer = null; if (EL) EL.innerHTML = ""; EL = null; }
  return { mount, unmount };
})();
