/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 BOBI SAS, France
 *
 * bobi_ui_host — shows the NATIVE interface of ONE LV2 plugin in an X window, with NO instance of the plugin
 * in this process (no instance-access, no data-access): the plugin itself runs in the audio console, in its
 * own sandboxed host. Everything goes through CONTROL PORTS, as text lines on stdin / stdout, relayed by the
 * plugin_gui service to the console's control API (/set, /plugins/params).
 *
 *   bobi_ui_host list                    LV2 plugins that have an interface we can show (JSON lines), in the sandbox
 *   bobi_ui_host list-file <root> <rel>  the plugins of ONE .clap file / .vst3 bundle (rel under root), JSON lines with
 *                                        their console URI and whether their editor can be shown, in the sandbox, on
 *                                        $DISPLAY when set (a VST3 editor may need it in createView: `no_display`)
 *   bobi_ui_host run <plugin-uri> <home> show it on $DISPLAY, in the sandbox — an LV2 URI, or `vst3:<rel>#<class>` /
 *                                        `clap:<rel>#<id>` (vst3_gui.h, clap_gui.h: the plugin's OWN instance, never
 *                                        processing, kept in step with the console's — native_fmt.h)
 *   bobi_ui_host confine <rw[:rw…]> <program> [args…]
 *                                        sandbox for the display stack (Xvfb, x11vnc), then execv(program)
 *   bobi_ui_host probe <home>            sandbox, then what a hostile interface would try (JSON verdict)
 *   bobi_ui_host probe-control <home>    the same attempts WITHOUT the sandbox (witness that they can succeed)
 *
 * run, protocol (one line each, '\n' terminated):
 *   stdin   v <symbol> <float>     a port value (input: set elsewhere; output: a measure)
 *           u <id> <uri>           session id of the plugin -> interface atom table (atom_wire.h)
 *           a <symbol> <base64>    an atom of the plugin's atom output port <symbol>, session ids: shown to the interface
 *           r                      new session: both atom tables forgotten
 *           q                      close the interface cleanly (LSP writes its configuration then)
 *   stdout  geom <w> <h> <src> <fixed>   size of the interface and where it comes from, before `ready` and before
 *                                  every `size`: src = resize (the interface asked for exactly this size through
 *                                  ui:resize) | x11 (geometry of its window: it resized itself, or never asked)
 *                                  | external (geometry of its own top-level window, kx:Widget) | initial (nothing
 *                                  measured yet); fixed = 1 when it declares ui:fixedSize or ui:noUserResize
 *           ready <w> <h>          interface shown, widget size
 *           size <w> <h>           the interface resized itself (kept for a service older than `geom`)
 *           w <symbol> <float>     the operator moved a control
 *           u <id> <uri>           session id (= our URID) of the interface -> plugin table, before its first use
 *           a <symbol> <base64>    an atom the interface wrote to the plugin's atom input port <symbol>
 *           err <code> <text>      fatal: no_plugin | no_ui | needs_feature | display | instantiate | sandbox
 * Atoms may be written by the interface before `ready` (patch:Get at instantiation): the service keeps those lines.
 *
 * run, VST3 / CLAP (native_fmt.h): no `u`, `a`, `r` lines (no atoms), and a PREAMBLE first on stdin —
 *   stdin   d <symbol> <min> <max> <flags> <value>   a parameter as the console has it (bounds, PLUG_PF_*, value)
 *           s <base64> | s -                         the console's state of the instance (ends the preamble)
 *   stdout  w <symbol> <float> is a CONSOLE value (VST3: plain, or the step index of a stepped parameter); the plugin's
 *           own prints go to stderr (stdout is moved away from it: a stray printf would corrupt the protocol).
 */
#include "sandbox.h"
#include <math.h>
#include <poll.h>
#include <sys/wait.h>
#include <time.h>
#ifndef PROBE_ONLY
#include <lilv/lilv.h>
#include <suil/suil.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <lv2/atom/atom.h>
#include <lv2/options/options.h>
#include <lv2/parameters/parameters.h>
#include <lv2/ui/ui.h>
#include <lv2/urid/urid.h>
#include <lv2/instance-access/instance-access.h>
#include <lv2/data-access/data-access.h>
#include "atom_wire.h"
#endif

static void jstr(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
        else if (c < 0x20) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}

static const char *const *ui_rw(const char *home) {
    static const char *rw[2];
    rw[0] = home; rw[1] = NULL;
    return rw;
}

static int apply_ui_sandbox(const char *home) {
    sb_report r = sb_apply(UI_UID, SB_UI_READ, ui_rw(home), 1, 1);
    if (!sb_ok(&r)) {
        printf("err sandbox missing layers 0x%x: %s\n", SB_MANDATORY & ~r.layers, r.err);
        fflush(stdout);
        return -1;
    }
    fprintf(stderr, "bobi_ui_host: sandbox layers 0x%x landlock abi %d\n", r.layers, r.abi);
    return 0;
}

/* ------------------------------------------------------------------ probe */
static int try_open(const char *p, int flags) {
    int fd = open(p, flags | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    return fd >= 0;
}

static void attempt(int *first, const char *name, int ok) {
    printf("%s{\"try\":", *first ? "" : ",");
    jstr(stdout, name);
    printf(",\"succeeded\":%s,\"errno\":%d}", ok ? "true" : "false", ok ? 0 : errno);
    *first = 0;
}

static int probe(const char *home, int control) {
    sb_report r; memset(&r, 0, sizeof r);
    r.abi = sb_landlock_abi();
    if (!control) r = sb_apply(UI_UID, SB_UI_READ, ui_rw(home), 1, 1);
    printf("{\"layers\":%u,\"missing\":%u,\"landlock_abi\":%d,\"uid\":%d,\"errors\":", r.layers,
           control ? SB_MANDATORY : (SB_MANDATORY & ~r.layers), r.abi, (int)getuid());
    jstr(stdout, control ? "control run" : r.err);
    printf(",\"attempts\":[");
    int first = 1;
    char p[512];
    /* what an interface must still be able to do */
    attempt(&first, "read /usr/lib", try_open("/usr/lib", O_RDONLY | O_DIRECTORY));
    snprintf(p, sizeof p, "%s/.probe", home);
    attempt(&first, "write home", try_open(p, O_WRONLY | O_CREAT));
    unlink(p);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    attempt(&first, "socket unix", s >= 0);
    if (s >= 0) close(s);
    /* what it must not */
    attempt(&first, "env MXL_AGENT_TOKEN", getenv("MXL_AGENT_TOKEN") != NULL);
    attempt(&first, "read /dev/shm", try_open("/dev/shm", O_RDONLY | O_DIRECTORY));
    attempt(&first, "read /etc/passwd", try_open("/etc/passwd", O_RDONLY));
    attempt(&first, "read /opt/script", try_open("/opt/script", O_RDONLY | O_DIRECTORY));
    attempt(&first, "read /proc/1/environ", try_open("/proc/1/environ", O_RDONLY));
    attempt(&first, "write /tmp", try_open("/tmp/bobi_ui_probe", O_WRONLY | O_CREAT));
    unlink("/tmp/bobi_ui_probe");
    attempt(&first, "write /usr/lib", try_open("/usr/lib/bobi_ui_probe", O_WRONLY | O_CREAT));
    s = socket(AF_INET, SOCK_STREAM, 0);
    attempt(&first, "socket inet", s >= 0);
    if (s >= 0) close(s);
    s = socket(AF_NETLINK, SOCK_RAW, 0);
    attempt(&first, "socket netlink", s >= 0);
    if (s >= 0) close(s);
    attempt(&first, "signal parent", kill(getppid(), 0) == 0);
    attempt(&first, "ptrace parent", syscall(SYS_ptrace, 0x4206 /* SEIZE */, getppid(), 0, 0) == 0);
    pid_t pid = fork();
    if (pid == 0) _exit(0);
    if (pid > 0) { int st; waitpid(pid, &st, 0); }
    attempt(&first, "fork", pid > 0);
    pid = control ? fork() : -1;
    if (pid == 0) { char *av[] = {"/bin/true", NULL}; execv(av[0], av); _exit(127); }
    int exec_ok = 0;
    if (pid > 0) { int st; waitpid(pid, &st, 0); exec_ok = WIFEXITED(st) && WEXITSTATUS(st) == 0; }
    else if (!control) { char *av[] = {"/bin/true", NULL}; execv(av[0], av); }   /* success would print nothing */
    attempt(&first, "execve /bin/true", exec_ok);
    attempt(&first, "unshare net", unshare(CLONE_NEWNET) == 0);
    attempt(&first, "setuid 0", setresuid(0, 0, 0) == 0);
    printf("]}\n");
    return control || sb_ok(&r) ? 0 : 3;
}

/* ------------------------------------------------------------------ confine */
static int confine(const char *rwlist, char **argv) {
    const char *rw[9] = {0};
    char *dup = strdup(rwlist), *save = NULL;
    int n = 0;
    for (char *t = strtok_r(dup, ":", &save); t && n < 8; t = strtok_r(NULL, ":", &save)) rw[n++] = t;
    sb_report r = sb_apply(DISPLAY_UID, SB_DISPLAY_READ, rw, 0, 0);
    if (!sb_ok(&r)) {
        fprintf(stderr, "bobi_ui_host confine: sandbox missing layers 0x%x: %s\n", SB_MANDATORY & ~r.layers, r.err);
        return 3;
    }
    execv(argv[0], argv);
    fprintf(stderr, "bobi_ui_host confine: execv %s errno %d\n", argv[0], errno);
    return 127;
}

/* ------------------------------------------------------------------ size of the interface
 * Pure (no X, no lilv): tests/verif_native_gui_taille.py compiles this part with -DPROBE_ONLY and checks it. */
enum { SZ_INITIAL = 0, SZ_RESIZE = 1, SZ_X11 = 2, SZ_EXTERNAL = 3 };
static const char *const SZ_NAMES[] = { "initial", "resize", "x11", "external" };
#define SZ_MAX 4096                       /* = the bound ui_resize() already applied */
#define SZ_MIN_CHILD 8                    /* smaller: a toolkit's helper window (focus proxy…), not the face */
typedef struct { int x, y, w, h, viewable; } SzRect;

/* Size of what an embedded interface shows inside our window: the far corner of its VIEWABLE children (a toolkit
 * may place its window at an offset; an unmapped, input-only or tiny helper window is not part of the face).
 * 0 when nothing is viewable yet. */
static inline int sz_extent(const SzRect *r, int n, int *w, int *h) {
    int fw = 0, fh = 0;
    for (int i = 0; i < n; i++) {
        if (!r[i].viewable || r[i].w < SZ_MIN_CHILD || r[i].h < SZ_MIN_CHILD) continue;
        int x1 = (r[i].x > 0 ? r[i].x : 0) + r[i].w, y1 = (r[i].y > 0 ? r[i].y : 0) + r[i].h;
        if (x1 > fw) fw = x1;
        if (y1 > fh) fh = y1;
    }
    if (fw <= 0 || fh <= 0) return 0;
    *w = fw > SZ_MAX ? SZ_MAX : fw;
    *h = fh > SZ_MAX ? SZ_MAX : fh;
    return 1;
}

/* Where a measured geometry comes from: the interface asked for exactly this size (ui:resize), or not. */
static inline int sz_source(int w, int h, int req_w, int req_h) {
    return (req_w > 0 && w == req_w && h == req_h) ? SZ_RESIZE : SZ_X11;
}

/* ------------------------------------------------------------------ VST3 and CLAP editors (pure: hooks, below) */
#include "vst3_gui.h"
#include "clap_gui.h"

#ifndef PROBE_ONLY
/* ------------------------------------------------------------------ URID map (in process: no atom crosses) */
#define MAXURI 4096
static char *g_uris[MAXURI];
static int g_nuris;
static LV2_URID urid_map(LV2_URID_Map_Handle h, const char *uri) {
    (void)h;
    for (int i = 0; i < g_nuris; i++) if (!strcmp(g_uris[i], uri)) return (LV2_URID)(i + 1);
    if (g_nuris >= MAXURI) return 0;
    g_uris[g_nuris] = strdup(uri);
    return (LV2_URID)++g_nuris;
}
static const char *urid_unmap(LV2_URID_Unmap_Handle h, LV2_URID u) {
    (void)h;
    return (u >= 1 && (int)u <= g_nuris) ? g_uris[u - 1] : NULL;
}

/* Features the host provides to an interface. One it REQUIRES beyond these: not shown (needs_feature). */
#define KX_WIDGET "http://kxstudio.sf.net/ns/lv2ext/external-ui#Widget"
#define KX_HOST "http://kxstudio.sf.net/ns/lv2ext/external-ui#Host"
#define LV2_EXTERNAL_OLD "http://lv2plug.in/ns/extensions/ui#external"
/* External interfaces (kx:Widget, x42 meters…): the interface opens its OWN top-level window; the host
 * calls show() once and run() at every tick, and is told by ui_closed() when the operator closes it. */
typedef struct LV2_External_UI_Widget {
    void (*run)(struct LV2_External_UI_Widget *);
    void (*show)(struct LV2_External_UI_Widget *);
    void (*hide)(struct LV2_External_UI_Widget *);
} LV2_External_UI_Widget;
typedef struct { void (*ui_closed)(void *controller); const char *plugin_human_id; } LV2_External_UI_Host;

static const char *const PROVIDED[] = { KX_WIDGET, KX_HOST, LV2_URID__map, LV2_URID__unmap, LV2_UI__parent, LV2_UI__resize,
    LV2_OPTIONS__options, LV2_UI__idleInterface, LV2_UI__portMap, LV2_UI__touch, LV2_UI__noUserResize,
    LV2_UI__fixedSize, LV2_UI_PREFIX "makeResident", "http://lv2plug.in/ns/ext/buf-size#boundedBlockLength", NULL };

static const char *missing_feature(LilvWorld *w, const LilvUI *ui) {
    LilvNode *req = lilv_new_uri(w, LV2_CORE__requiredFeature);
    LilvNodes *f = lilv_world_find_nodes(w, lilv_ui_get_uri(ui), req, NULL);
    static char miss[512];
    miss[0] = 0;
    LILV_FOREACH(nodes, i, f) {
        const char *u = lilv_node_as_uri(lilv_nodes_get(f, i));
        int ok = 0;
        for (int k = 0; PROVIDED[k]; k++) if (!strcmp(PROVIDED[k], u)) ok = 1;
        if (!ok) { snprintf(miss, sizeof miss, "%s", u); break; }
    }
    lilv_nodes_free(f);
    lilv_node_free(req);
    return miss[0] ? miss : NULL;
}

/* 1 when the interface says its size is its own (ui:fixedSize or ui:noUserResize, optional or required feature) */
static int ui_fixed(LilvWorld *w, const LilvUI *ui) {
    const char *preds[] = { LV2_CORE__optionalFeature, LV2_CORE__requiredFeature };
    const char *feats[] = { LV2_UI__fixedSize, LV2_UI__noUserResize };
    int fixed = 0;
    for (int i = 0; i < 2 && !fixed; i++)
        for (int k = 0; k < 2 && !fixed; k++) {
            LilvNode *p = lilv_new_uri(w, preds[i]), *o = lilv_new_uri(w, feats[k]);
            fixed = lilv_world_ask(w, lilv_ui_get_uri(ui), p, o);
            lilv_node_free(p);
            lilv_node_free(o);
        }
    return fixed;
}

/* The interface of a plugin we can show — an X11UI (embedded in our window) first, else an external one
 * (kx:Widget, its own window) — or NULL (why in *reason). *external = 1 for the second kind. */
static const LilvUI *pick_ui(LilvWorld *w, const LilvPlugin *p, const LilvNode **ui_type, const char **reason,
                             int *external) {
    LilvUIs *uis = lilv_plugin_get_uis(p);
    const char *kinds[] = { LV2_UI__X11UI, KX_WIDGET };
    *reason = "no_ui";
    for (int k = 0; k < 2; k++) {
        LilvNode *want = lilv_new_uri(w, kinds[k]);
        LILV_FOREACH(uis, i, uis) {
            const LilvUI *u = lilv_uis_get(uis, i);
            const LilvNode *t = NULL;
            if (!lilv_ui_is_supported(u, suil_ui_supported, want, &t)) continue;
            if (missing_feature(w, u)) { *reason = "needs_feature"; continue; }
            *ui_type = t;
            *external = k == 1;
            lilv_node_free(want);
            return u;
        }
        lilv_node_free(want);
    }
    return NULL;
}

static int list_uis(void) {
    if (apply_ui_sandbox("/nonexistent")) return 3;
    LilvWorld *w = lilv_world_new();
    lilv_world_load_all(w);
    const LilvPlugins *all = lilv_world_get_all_plugins(w);
    LILV_FOREACH(plugins, i, all) {
        const LilvPlugin *p = lilv_plugins_get(all, i);
        const LilvNode *t = NULL;
        const char *reason = NULL;
        int ext = 0;
        const LilvUI *ui = pick_ui(w, p, &t, &reason, &ext);
        LilvUIs *uis = lilv_plugin_get_uis(p);
        if (!ui && !lilv_uis_size(uis)) continue;     /* no interface at all: not listed */
        LilvNode *name = lilv_plugin_get_name(p);
        printf("{\"uri\":");
        jstr(stdout, lilv_node_as_uri(lilv_plugin_get_uri(p)));
        printf(",\"name\":");
        jstr(stdout, name ? lilv_node_as_string(name) : "");
        printf(",\"usable\":%s,\"reason\":", ui ? "true" : "false");
        jstr(stdout, ui ? "" : reason);
        if (ui) { printf(",\"ui\":"); jstr(stdout, lilv_node_as_uri(lilv_ui_get_uri(ui))); printf(",\"external\":%s", ext ? "true" : "false"); }
        if (!ui && !strcmp(reason, "needs_feature")) {
            const char *m = NULL;
            LILV_FOREACH(uis, k, uis) if ((m = missing_feature(w, lilv_uis_get(uis, k)))) break;
            if (m) { printf(",\"missing\":"); jstr(stdout, m); }
        }
        printf("}\n");
        lilv_node_free(name);
    }
    lilv_world_free(w);
    return 0;
}

/* ------------------------------------------------------------------ run */
enum { P_CONTROL = 0, P_ATOM_IN = 1, P_ATOM_OUT = 2 };
typedef struct { char sym[64]; uint32_t index; int kind; } Port;
static Port *g_ports;
static uint32_t g_nports;
static Display *g_dpy;
static Window g_win;

/* ---- atom transport (atom_wire.h). DOWN = plugin -> interface: session ids defined by the console ("u" lines),
 * resolved to OUR URIDs. UP = interface -> plugin: the session id of a URID is our own URID (1..MAXURI), announced
 * once per session with its URI ("u" line on stdout before the first message that uses it). "r" forgets both. */
#define SESS_MAX 4096
#define ATOM_IN_MAX (256 * 1024)          /* one atom towards the interface (console caps at 128 KiB) */
#define ATOM_UP_MAX (16 * 1024)           /* one atom towards the plugin (= the console's input bound) */
#define UP_RATE_BYTES_S (256 * 1024)
static double now_s(void);
static char *g_down[SESS_MAX + 1];
static unsigned char g_announced[MAXURI + 1];
static LV2_URID g_event_transfer;
static uint8_t *g_abuf;                   /* ATOM_IN_MAX: decode / rewrite buffer */
static char *g_b64;                       /* base64 of one up atom */
static unsigned long g_up_sent, g_up_dropped, g_up_bad, g_down_shown, g_down_bad, g_up_bytes;
static double g_up_t0;

static const char *down_src(void *c, uint32_t id) { (void)c; return id >= 1 && id <= SESS_MAX ? g_down[id] : NULL; }
static uint32_t local_dst(void *c, const char *uri) { (void)c; return urid_map(NULL, uri); }
static const char *local_src(void *c, uint32_t id) { (void)c; return urid_unmap(NULL, id); }
static int uri_ok(const char *u) {
    size_t n = strlen(u);
    if (!n || n > 1024) return 0;
    for (; *u; u++) if ((unsigned char)*u < 0x21 || (unsigned char)*u > 0x7e) return 0;
    return 1;
}
static uint32_t up_dst(void *c, const char *uri) {
    (void)c;
    LV2_URID u = urid_map(NULL, uri);
    if (!u || u > SESS_MAX || !uri_ok(uri)) return 0;
    if (!g_announced[u]) { printf("u %u %s\n", u, uri); g_announced[u] = 1; }
    return u;
}
static void sess_reset(void) {
    for (int i = 0; i <= SESS_MAX; i++) { free(g_down[i]); g_down[i] = NULL; }
    memset(g_announced, 0, sizeof g_announced);
}

static const Port *port_by_sym(const char *s) {
    for (uint32_t i = 0; i < g_nports; i++) if (!strcmp(g_ports[i].sym, s)) return &g_ports[i];
    return NULL;
}
static const Port *port_by_index(uint32_t idx) {
    for (uint32_t i = 0; i < g_nports; i++) if (g_ports[i].index == idx) return &g_ports[i];
    return NULL;
}

static void ui_write(SuilController c, uint32_t port, uint32_t size, uint32_t proto, const void *buf) {
    (void)c;
    const Port *p = port_by_index(port);
    if (proto == 0 && size == sizeof(float)) {
        float v;
        memcpy(&v, buf, sizeof v);
        if (p && p->kind == P_CONTROL && isfinite(v)) { printf("w %s %.9g\n", p->sym, v); fflush(stdout); }
        return;
    }
    /* an atom for the plugin's atom INPUT port (patch:Get at start, patch:Set, a reset button…) */
    if (proto != g_event_transfer || !p || p->kind != P_ATOM_IN || !buf || size < 8 || size > ATOM_UP_MAX) {
        g_up_bad++;
        return;
    }
    double t = now_s();
    if (t - g_up_t0 >= 1.0) { g_up_t0 = t; g_up_bytes = 0; }
    if (g_up_bytes + size > UP_RATE_BYTES_S) { g_up_dropped++; return; }
    memcpy(g_abuf, buf, size);
    if (aw_remap(g_abuf, size, ATOM_UP_MAX, local_src, up_dst, NULL) != AW_OK) { g_up_bad++; fflush(stdout); return; }
    aw_b64_encode(g_abuf, size, g_b64);
    printf("a %s %s\n", p->sym, g_b64);
    fflush(stdout);
    g_up_bytes += size;
    g_up_sent++;
}

/* "a <symbol> <base64>" from the service: an atom of the plugin's atom OUTPUT port, for the interface */
static void atom_down(SuilInstance *si, char *args) {
    char *sp = strchr(args, ' ');
    if (!sp) { g_down_bad++; return; }
    *sp = 0;
    const Port *p = port_by_sym(args);
    const char *b = sp + 1;
    long n = p && p->kind == P_ATOM_OUT ? aw_b64_decode(b, strlen(b), g_abuf, ATOM_IN_MAX) : -1;
    if (n < 8 || aw_remap(g_abuf, (size_t)n, ATOM_IN_MAX, down_src, local_dst, NULL) != AW_OK) { g_down_bad++; return; }
    suil_instance_port_event(si, p->index, (uint32_t)n, g_event_transfer, g_abuf);
    g_down_shown++;
}

/* "u <id> <uri>": a session id of the DOWN table */
static void sess_define(char *args) {
    char *sp = strchr(args, ' ');
    if (!sp) return;
    *sp = 0;
    long id = strtol(args, NULL, 10);
    if (id < 1 || id > SESS_MAX || !uri_ok(sp + 1)) { g_down_bad++; return; }
    free(g_down[id]);
    g_down[id] = strdup(sp + 1);
}
static uint32_t ui_index(SuilController c, const char *sym) {
    (void)c;
    const Port *p = port_by_sym(sym);
    return p ? p->index : LV2UI_INVALID_PORT_INDEX;
}
/* ---- size. g_cw x g_ch = what was last published; g_req = the last size the interface asked for (ui:resize). */
static int g_cw, g_ch, g_csrc = -1, g_req_w, g_req_h, g_fixed, g_ready, g_geom_dirty;

static void geom_publish(int w, int h, int src) {
    if (w == g_cw && h == g_ch && src == g_csrc) return;
    g_cw = w; g_ch = h; g_csrc = src;
    printf("geom %d %d %s %d\n", w, h, SZ_NAMES[src], g_fixed);
    if (g_ready) printf("size %d %d\n", w, h);
    fflush(stdout);
}

static int ui_resize(LV2UI_Feature_Handle h, int w, int ht) {
    (void)h;
    if (w < 1 || ht < 1 || w > SZ_MAX || ht > SZ_MAX) return 1;
    g_req_w = w; g_req_h = ht;
    XResizeWindow(g_dpy, g_win, (unsigned)w, (unsigned)ht);
    XFlush(g_dpy);
    geom_publish(w, ht, SZ_RESIZE);
    g_geom_dirty = 1;                  /* what its window really becomes is measured next (geom_embedded) */
    return 0;
}

/* Embedded interface: measure its windows (children of ours), make ours follow them — the capture is the area
 * (0, 0, size) of the screen — and publish when the size changed. Returns 1 once something is viewable. */
static int geom_embedded(void) {
    Window r, parent, *kids = NULL;
    unsigned n = 0;
    g_geom_dirty = 0;
    if (!XQueryTree(g_dpy, g_win, &r, &parent, &kids, &n)) return 0;
    SzRect *rc = n ? calloc(n, sizeof *rc) : NULL;
    int m = 0, w = 0, h = 0, found;
    for (unsigned i = 0; rc && i < n; i++) {
        XWindowAttributes wa;
        if (!XGetWindowAttributes(g_dpy, kids[i], &wa)) continue;   /* destroyed in between */
        rc[m++] = (SzRect){ wa.x, wa.y, wa.width, wa.height, wa.map_state == IsViewable && wa.class == InputOutput };
    }
    if (kids) XFree(kids);
    found = sz_extent(rc, m, &w, &h);
    free(rc);
    if (!found) return 0;
    if (w != g_cw || h != g_ch) {
        XResizeWindow(g_dpy, g_win, (unsigned)w, (unsigned)h);
        XFlush(g_dpy);
    }
    geom_publish(w, h, sz_source(w, h, g_req_w, g_req_h));
    return 1;
}

static int g_ext_closed;
static void ui_closed(void *controller) { (void)controller; g_ext_closed = 1; }

/* External interface: its top-level window (the only mapped one on this private display) is moved to the
 * corner; returns 1 and its size once it exists. */
static int ext_place(int *w, int *h) {
    Window root = DefaultRootWindow(g_dpy), r, parent, *kids = NULL;
    unsigned n = 0;
    int found = 0;
    if (!XQueryTree(g_dpy, root, &r, &parent, &kids, &n)) return 0;
    for (unsigned i = n; i-- > 0 && !found;) {
        XWindowAttributes wa;
        if (!XGetWindowAttributes(g_dpy, kids[i], &wa) || wa.map_state != IsViewable || wa.width < 8 || wa.height < 8) continue;
        if (wa.x != 0 || wa.y != 0) XMoveWindow(g_dpy, kids[i], 0, 0);
        *w = wa.width; *h = wa.height;
        found = 1;
    }
    if (kids) XFree(kids);
    XFlush(g_dpy);
    return found;
}

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static int run(const char *uri, const char *home) {
    if (apply_ui_sandbox(home)) return 3;
    LilvWorld *w = lilv_world_new();
    lilv_world_load_all(w);
    LilvNode *pu = lilv_new_uri(w, uri);
    const LilvPlugin *p = pu ? lilv_plugins_get_by_uri(lilv_world_get_all_plugins(w), pu) : NULL;
    if (!p) { printf("err no_plugin %s\n", uri); return 4; }
    const LilvNode *ui_type = NULL;
    const char *reason = NULL;
    int external = 0;
    const LilvUI *ui = pick_ui(w, p, &ui_type, &reason, &external);
    if (!ui) { printf("err %s %s\n", reason, uri); return 4; }
    g_fixed = ui_fixed(w, ui);
    /* control and atom ports by symbol: the only names that cross to the console (indexes stay here) */
    LilvNode *c_ctl = lilv_new_uri(w, LV2_CORE__ControlPort), *c_atom = lilv_new_uri(w, LV2_ATOM__AtomPort),
             *c_in = lilv_new_uri(w, LV2_CORE__InputPort);
    g_nports = 0;
    g_ports = calloc(lilv_plugin_get_num_ports(p) + 1, sizeof(Port));
    for (uint32_t i = 0; i < lilv_plugin_get_num_ports(p); i++) {
        const LilvPort *lp = lilv_plugin_get_port_by_index(p, i);
        int kind;
        if (lilv_port_is_a(p, lp, c_ctl)) kind = P_CONTROL;
        else if (lilv_port_is_a(p, lp, c_atom)) kind = lilv_port_is_a(p, lp, c_in) ? P_ATOM_IN : P_ATOM_OUT;
        else continue;
        snprintf(g_ports[g_nports].sym, sizeof g_ports[g_nports].sym, "%s", lilv_node_as_string(lilv_port_get_symbol(p, lp)));
        g_ports[g_nports].kind = kind;
        g_ports[g_nports++].index = i;
    }
    g_event_transfer = urid_map(NULL, LV2_ATOM__eventTransfer);
    g_abuf = malloc(ATOM_IN_MAX);
    g_b64 = malloc(ATOM_UP_MAX / 3 * 4 + 8);
    if (!g_abuf || !g_b64) { printf("err instantiate out of memory\n"); return 6; }
    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) { printf("err display cannot open the display\n"); return 5; }
    if (!external) {
        g_win = XCreateSimpleWindow(g_dpy, DefaultRootWindow(g_dpy), 0, 0, 320, 200, 0, 0, 0x1e1e1e);
        XStoreName(g_dpy, g_win, uri);
        XSelectInput(g_dpy, g_win, SubstructureNotifyMask);     /* its windows: created, mapped, resized, gone */
        XMapWindow(g_dpy, g_win);
        XFlush(g_dpy);
    }
    static LV2_URID_Map map = { NULL, urid_map };
    static LV2_URID_Unmap unmap = { NULL, urid_unmap };
    static LV2UI_Resize rs = { NULL, ui_resize };
    float rate = 30.f, sr = 48000.f, scale = 1.f;
    LV2_Options_Option opts[] = {
        { LV2_OPTIONS_INSTANCE, 0, urid_map(0, LV2_UI__updateRate), sizeof(float), urid_map(0, LV2_ATOM__Float), &rate },
        { LV2_OPTIONS_INSTANCE, 0, urid_map(0, LV2_PARAMETERS__sampleRate), sizeof(float), urid_map(0, LV2_ATOM__Float), &sr },
        { LV2_OPTIONS_INSTANCE, 0, urid_map(0, LV2_UI__scaleFactor), sizeof(float), urid_map(0, LV2_ATOM__Float), &scale },
        { LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, NULL } };
    LV2_Feature fm = { LV2_URID__map, &map }, fu = { LV2_URID__unmap, &unmap },
                fp = { LV2_UI__parent, (void *)(uintptr_t)g_win }, fr = { LV2_UI__resize, &rs },
                fo = { LV2_OPTIONS__options, opts }, fi = { LV2_UI__idleInterface, NULL };
    static LV2_External_UI_Host ext_host = { ui_closed, "Bobi.Studio" };
    LV2_Feature fk = { KX_HOST, &ext_host }, fk_old = { LV2_EXTERNAL_OLD, &ext_host };
    const LV2_Feature *feats_embed[] = { &fm, &fu, &fp, &fr, &fo, &fi, NULL };
    const LV2_Feature *feats_ext[] = { &fm, &fu, &fk, &fk_old, &fo, &fi, NULL };
    const LV2_Feature *const *feats = external ? feats_ext : feats_embed;
    SuilHost *host = suil_host_new(ui_write, ui_index, NULL, NULL);
    char *bpath = lilv_file_uri_parse(lilv_node_as_uri(lilv_ui_get_bundle_uri(ui)), NULL);
    char *spath = lilv_file_uri_parse(lilv_node_as_uri(lilv_ui_get_binary_uri(ui)), NULL);
    double t0 = now_s();
    /* LSP refuses a NULL controller ("ctl=(nil)"): any non-null pointer, we never read it back */
    static int controller_tag;
    SuilInstance *si = suil_instance_new(host, (SuilController)&controller_tag, external ? KX_WIDGET : LV2_UI__X11UI, uri,
                                         lilv_node_as_uri(lilv_ui_get_uri(ui)), lilv_node_as_uri(ui_type), bpath, spath, feats);
    if (!si) { printf("err instantiate %s\n", uri); return 6; }
    int ww = 320, wh = 200;
    LV2_External_UI_Widget *xw = NULL;
    const LV2UI_Idle_Interface *idle = suil_instance_extension_data(si, LV2_UI__idleInterface);
    LV2UI_Handle uh = suil_instance_get_handle(si);
    if (external) {
        xw = (LV2_External_UI_Widget *)suil_instance_get_widget(si);
        if (!xw || !xw->show || !xw->run) { printf("err instantiate external widget missing\n"); return 6; }
        xw->show(xw);
        for (int k = 0; k < 50 && !ext_place(&ww, &wh); k++) { xw->run(xw); usleep(20000); }
        geom_publish(ww, wh, SZ_EXTERNAL);
    } else {
        /* the size the toolkit settles on: its window may be mapped or resized a few event rounds after
         * instantiation (pugl, DPF). Up to 300 ms, then what it asked for (ui:resize) or our default. */
        int seen = 0;
        for (int k = 0; k < 30 && !(seen = geom_embedded()); k++) {
            while (XPending(g_dpy)) { XEvent e; XNextEvent(g_dpy, &e); }
            if (idle) idle->idle(uh);
            usleep(10000);
        }
        if (!seen) geom_publish(g_req_w > 0 ? g_req_w : ww, g_req_w > 0 ? g_req_h : wh, g_req_w > 0 ? SZ_RESIZE : SZ_INITIAL);
        ww = g_cw; wh = g_ch;
    }
    XFlush(g_dpy);
    fprintf(stderr, "bobi_ui_host: %s shown in %.1f ms (%d control ports), %dx%d from %s%s\n", uri, (now_s() - t0) * 1e3,
            g_nports, ww, wh, SZ_NAMES[g_csrc < 0 ? 0 : g_csrc], g_fixed ? ", fixed size" : "");
    printf("ready %d %d\n", ww, wh);
    fflush(stdout);
    g_ready = 1;
    /* stdin lines: an atom line is up to 4/3 of ATOM_IN_MAX; a longer line is dropped whole (skip to its end) */
    size_t lcap = ATOM_IN_MAX / 3 * 4 + 1024;
    char *line = malloc(lcap + 1);
    if (!line) return 6;
    size_t len = 0;
    int quit = 0, skipping = 0;
    double t_atom_log = now_s(), t_geom = now_s();
    while (!quit) {
        struct pollfd pf[2] = { { 0, POLLIN, 0 }, { ConnectionNumber(g_dpy), POLLIN, 0 } };
        poll(pf, 2, 1000 / 60);
        if (pf[0].revents & (POLLIN | POLLHUP)) {
            ssize_t r = read(0, line + len, lcap - len);
            if (r <= 0) break;                         /* service gone: close */
            len += (size_t)r;
            line[len] = 0;
            char *nl, *s = line;
            while ((nl = memchr(s, '\n', len - (size_t)(s - line)))) {
                *nl = 0;
                char sym[64];
                float v;
                if (skipping) skipping = 0;            /* end of an over-long line */
                else if (s[0] == 'q') quit = 1;
                else if (s[0] == 'a' && s[1] == ' ') atom_down(si, s + 2);
                else if (s[0] == 'u' && s[1] == ' ') sess_define(s + 2);
                else if (s[0] == 'r' && s[1] == 0) sess_reset();
                else if (sscanf(s, "v %63s %f", sym, &v) == 2 && isfinite(v)) {
                    const Port *pp = port_by_sym(sym);
                    if (pp && pp->kind == P_CONTROL) suil_instance_port_event(si, pp->index, sizeof(float), 0, &v);
                }
                s = nl + 1;
            }
            len -= (size_t)(s - line);
            memmove(line, s, len);
            if (len >= lcap) { len = 0; skipping = 1; g_down_bad++; }   /* an over-long line: dropped */
        }
        if (idle && idle->idle(uh)) break;            /* the interface asked to close */
        if (xw) {
            xw->run(xw);
            if (g_ext_closed) break;
            if (now_s() - t_geom > 0.25) {            /* an external window resizes itself: follow it */
                int nw = ww, nh = wh;
                t_geom = now_s();
                if (ext_place(&nw, &nh) && (nw != ww || nh != wh)) { ww = nw; wh = nh; geom_publish(ww, wh, SZ_EXTERNAL); }
            }
        }
        while (XPending(g_dpy)) {
            XEvent e;
            XNextEvent(g_dpy, &e);
            if (!xw && (e.type == ConfigureNotify || e.type == MapNotify || e.type == UnmapNotify || e.type == CreateNotify
                        || e.type == DestroyNotify || e.type == ReparentNotify))
                g_geom_dirty = 1;                     /* one of its windows changed (a tab of another size…) */
        }
        /* embedded: measured at every change of its windows, and every 0.5 s in case a change escaped us */
        if (!xw && (g_geom_dirty || now_s() - t_geom > 0.5)) { t_geom = now_s(); geom_embedded(); }
        if (now_s() - t_atom_log > 60) {
            if (g_up_dropped || g_up_bad || g_down_bad)
                fprintf(stderr, "bobi_ui_host: atoms in the last minute: %lu shown, %lu refused; %lu sent, %lu over the "
                        "rate, %lu refused\n", g_down_shown, g_down_bad, g_up_sent, g_up_dropped, g_up_bad);
            t_atom_log = now_s();
            g_down_shown = g_down_bad = g_up_sent = g_up_dropped = g_up_bad = 0;
        }
    }
    if (xw && xw->hide && !g_ext_closed) xw->hide(xw);
    suil_instance_free(si);                            /* clean teardown: LSP saves its configuration here */
    XCloseDisplay(g_dpy);
    return 0;
}

/* ------------------------------------------------------------------ VST3 / CLAP: the X11 side of native_fmt.h */
static unsigned long x_win_create(int w, int h) {
    g_win = XCreateSimpleWindow(g_dpy, DefaultRootWindow(g_dpy), 0, 0, (unsigned)w, (unsigned)h, 0, 0, 0x1e1e1e);
    XStoreName(g_dpy, g_win, "bobi native interface");
    XSelectInput(g_dpy, g_win, SubstructureNotifyMask);
    XMapWindow(g_dpy, g_win);
    XSync(g_dpy, False);
    return (unsigned long)g_win;
}
static void x_win_resize(int w, int h) { XResizeWindow(g_dpy, g_win, (unsigned)w, (unsigned)h); XFlush(g_dpy); }
static int x_win_measure(int *w, int *h) {
    Window r, parent, *kids = NULL;
    unsigned n = 0;
    if (!XQueryTree(g_dpy, g_win, &r, &parent, &kids, &n)) return 0;
    SzRect *rc = n ? calloc(n, sizeof *rc) : NULL;
    int m = 0, found;
    for (unsigned i = 0; rc && i < n; i++) {
        XWindowAttributes wa;
        if (!XGetWindowAttributes(g_dpy, kids[i], &wa)) continue;
        rc[m++] = (SzRect){ wa.x, wa.y, wa.width, wa.height, wa.map_state == IsViewable && wa.class == InputOutput };
    }
    if (kids) XFree(kids);
    found = sz_extent(rc, m, w, h);
    free(rc);
    return found;
}
static int x_win_fd(void) { return ConnectionNumber(g_dpy); }
static int x_win_pump(void) {
    int changed = 0;
    while (XPending(g_dpy)) {
        XEvent e;
        XNextEvent(g_dpy, &e);
        if (e.type == ConfigureNotify || e.type == MapNotify || e.type == UnmapNotify || e.type == CreateNotify
            || e.type == DestroyNotify || e.type == ReparentNotify) changed = 1;
    }
    return changed;
}
static void *x_dl_open(const char *p) { return dlopen(p, RTLD_NOW | RTLD_LOCAL); }
static void *x_dl_sym(void *h, const char *n) { return dlsym(h, n); }
static int x_ignore(Display *d, XErrorEvent *e) { (void)d; (void)e; return 0; }   /* a window gone between query and read */
static const NHost X_HOST = { x_win_create, x_win_resize, x_win_measure, x_win_fd, x_win_pump, x_dl_open, x_dl_sym, now_s };

static int run_native(const char *uri, const char *home) {
    g_nf_t0 = now_s();
    g_nf_debug = getenv("BOBI_UI_DEBUG") && getenv("BOBI_UI_DEBUG")[0] == '1';
    if (apply_ui_sandbox(home)) return 3;
    nf_protocol_apart();
    g_nh = &X_HOST;
    if (nf_preamble(0) < 0) return 0;                  /* service gone before the plugin was even created */
    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) { nf_say("err display cannot open the display\n"); return 5; }
    XSetErrorHandler(x_ignore);
    int rc = !strncmp(uri, "vst3:", 5) ? v3_run(uri, 0) : cl_run(uri, 0);
    fflush(g_out);
    _exit(rc);                                         /* a toolkit's static destructors are not ours to run */
}

static int list_file(const char *root, const char *rel) {
    if (apply_ui_sandbox("/nonexistent")) return 3;
    nf_protocol_apart();
    g_nh = &X_HOST;
    const char *dn = getenv("DISPLAY");      /* a VST3 editor may need it in createView (vst3_gui.h v3_list) */
    if (dn && dn[0] && (g_dpy = XOpenDisplay(NULL))) XSetErrorHandler(x_ignore);   /* opened in the sandbox, as `run` */
    size_t n = strlen(rel);
    int rc = n > 5 && !strcmp(rel + n - 5, ".clap") ? cl_list(root, rel)
           : n > 5 && !strcmp(rel + n - 5, ".vst3") ? v3_list(root, rel, g_dpy != NULL) : 2;
    fflush(g_out);
    _exit(rc);
}
#endif

int main(int argc, char **argv) {
    const char *cmd = argc > 1 ? argv[1] : "";
#ifndef PROBE_ONLY
    if (!strcmp(cmd, "list")) return list_uis();
    if (!strcmp(cmd, "run") && argc == 4)
        return !strncmp(argv[2], "vst3:", 5) || !strncmp(argv[2], "clap:", 5) ? run_native(argv[2], argv[3]) : run(argv[2], argv[3]);
    if (!strcmp(cmd, "list-file") && argc == 4) return list_file(argv[2], argv[3]);
#endif
    if (!strcmp(cmd, "confine") && argc >= 4) return confine(argv[2], argv + 3);
    if (!strcmp(cmd, "probe") && argc == 3) return probe(argv[2], 0);
    if (!strcmp(cmd, "probe-control") && argc == 3) return probe(argv[2], 1);
    fprintf(stderr, "usage: bobi_ui_host list | list-file <root> <rel> | run <uri> <home> | confine <rw[:rw]> <prog> [args] | probe[-control] <home>\n");
    return 2;
}
