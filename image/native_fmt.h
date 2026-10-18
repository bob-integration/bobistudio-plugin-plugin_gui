/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 BOBI SAS, France
 *
 * native_fmt.h — what the VST3 (vst3_gui.h) and CLAP (clap_gui.h) interface hosts of bobi_ui_host share: the
 * parameter RELAY between the plugin's own interface and the console's instance, the run loop the interface's
 * toolkit registers its descriptors and timers with, the preamble the service sends before the plugin is created,
 * and the main loop.
 *
 * WHY A SECOND INSTANCE. An LV2 interface needs no plugin in its process: it talks ports. A VST3 editor IS a part
 * of the plugin's edit controller, a CLAP GUI a part of the plugin itself: the interface cannot exist without an
 * instance. So this process creates its OWN instance — never activated, never processing, no audio — and the DSP
 * stays in the console. The two are kept in step through the console's control API, exactly like the LV2 ports:
 *
 *   interface -> console   an edit (VST3 IComponentHandler::performEdit, CLAP output CLAP_EVENT_PARAM_VALUE of a
 *                          flush) -> `w p<id> <console value>` -> the service posts /set (same path as the fiche,
 *                          journalled under the operator by the console + orchestrator, like an LV2 port)
 *   console -> interface   `v p<id> <console value>` (the service re-reads /plugins/params?values=1) -> VST3
 *                          setParamNormalized on our controller, CLAP input CLAP_EVENT_PARAM_VALUE through flush()
 *
 * Console value = the domain the console's host publishes (plugins/audio_console/host/src/vst3.rs, clap.rs): CLAP
 * plain value; VST3 plain value (normalizedParamToPlain), or the STEP INDEX for a stepped parameter whose plain values
 * are not the integers 0..stepCount. Each side computes it with the SAME plugin binary; the console's bounds of every
 * parameter arrive in the preamble (`d`) and a parameter whose bounds we compute differently is NOT relayed at all
 * (`mismatch`, counted, logged): a value read in another domain would land elsewhere in the DSP.
 *
 * RULES (each learnt from a real plugin, see vst3.rs: Surge XT Effects resets the parameters of its effect whenever
 * its effect type is SET — even to the same type):
 *   1. Our instance starts from the console's STATE (preamble `s`: component + controller, or the CLAP blob), never by
 *      setting the parameters one by one. Only when there is no state are the console's values set, stepped
 *      parameters (types, modes) first.
 *   2. A value is never set on a side that already holds it: `last` = the value both sides are known to hold (the
 *      console's, from the preamble, then every value exchanged). A console value equal to `last` is not set here; an
 *      edit of the interface equal to `last` is not posted.
 *   3. An edit that repeats, within ECHO_S, a value we set from the console is that value coming back (JUCE
 *      re-announces what the host set, from its timer: LATE — a fader moved in the fiche sends A then B, the echo of A
 *      may arrive after B was set; posted, it would drag the console back to A). The last NF_ECHO_KEEP values set are
 *      remembered per parameter: not posted.
 *   4. A burst of console values is applied stepped parameters first (a type before the values that belong to it).
 *   5. What the interface's plugin changes ITSELF (a type that resets its parameters, a preset chosen in the
 *      interface) is posted like an edit: VST3 performEdit, restartComponent(kParamValuesChanged) and CLAP rescan
 *      re-read every parameter and post those that moved away from `last`. That is what makes the console's fiche
 *      follow an effect-type change — made in the interface, or in the fiche: our instance processes silence
 *      (vst3_gui.h, clap_gui.h), so it applies the new type like the console's does and announces the reset.
 *      Never re-read on our own initiative (a timer after a console value, say): measured on the bench, an instance
 *      that had not applied the change yet posted its OLD effect's values over the console's new effect.
 *
 * Pure C (no X, no lilv): compiled with -DPROBE_ONLY by tests/verif_native_gui_formats.py against fake plugins.
 */
#ifndef BOBI_NATIVE_FMT_H
#define BOBI_NATIVE_FMT_H
#include <dirent.h>
#include <dlfcn.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "atom_wire.h"                      /* base64 */

#define NF_PF_OUTPUT 1u                     /* = the console's PLUG_PF_* (tools/plugin_shm.h) */
#define NF_PF_TOGGLED 2u
#define NF_PF_INTEGER 4u
#define NF_PF_ENUM 8u
#define NF_PARAMS_MAX 1024
#define NF_STATE_MAX (1 << 20)              /* = the console's PLUG_STATE_MAX */
#define NF_ECHO_S 1.0
#define NF_ECHO_KEEP 4
#define NF_PREAMBLE_S 10.0
#define NF_FDS_MAX 32
#define NF_TIMERS_MAX 64

/* ------------------------------------------------------------------ platform hooks
 * bobi_ui_host fills them with Xlib and dlopen (uihost.c); the guard fills them with fakes. */
typedef struct {
    unsigned long (*win_create)(int w, int h);  /* our parent window, mapped, w x h */
    void (*win_resize)(int w, int h);
    int (*win_measure)(int *w, int *h);         /* far corner of the interface's visible windows under ours; 0 = none */
    int (*win_fd)(void);                         /* the display connection, or -1 */
    int (*win_pump)(void);                       /* reads its events; 1 when one of the interface's windows changed */
    void *(*dl_open)(const char *path);
    void *(*dl_sym)(void *h, const char *name);
    double (*now)(void);
} NHost;

static double g_nf_t0;                          /* the run started (uihost.c), for the opening time logged */
static FILE *g_out;                             /* the protocol (stdout of the service); plugins' prints go to stderr */
static const NHost *g_nh;

/* The protocol keeps its own descriptor; fd 1 becomes stderr for everything the plugin prints (a stray printf of a
 * plugin would otherwise land in the middle of the protocol). Called after the sandbox, which closes every descriptor
 * above 2. */
static void nf_protocol_apart(void) {
    int p = dup(1);
    if (p >= 0 && dup2(2, 1) >= 0 && (g_out = fdopen(p, "w"))) return;
    g_out = stdout;
}

static void nf_say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_out ? g_out : stdout, fmt, ap);
    va_end(ap);
    fflush(g_out ? g_out : stdout);
}

/* ------------------------------------------------------------------ the relay */
typedef struct {
    char sym[64];
    uint32_t id;                                /* the format's parameter id (VST3 ParamID, CLAP clap_id) */
    double cmin, cmax, cval;                    /* the console's bounds and value (preamble) */
    unsigned cflags;                            /* NF_PF_* as the console publishes them */
    int steps;                                  /* VST3: console value = step index 0..steps; 0 = plain */
    double lo, hi;                              /* our own bounds in the console domain */
    int mapped;                                 /* bounds agree: relayed both ways */
    double last;                                /* rule 2 */
    double applied[NF_ECHO_KEEP], applied_t[NF_ECHO_KEEP];   /* rule 3: the last values set from the console */
    int napplied;
} NParam;

typedef struct {
    NParam p[NF_PARAMS_MAX];
    int n;
    /* the console's view (preamble), before our parameters are known */
    struct { char sym[64]; double min, max, val; unsigned flags; } c[NF_PARAMS_MAX];
    int nc;
    uint8_t *state;                             /* console state (decoded), NULL = none */
    long state_len;
    unsigned long posted, echo, unchanged, applied_n, same, refused, mismatch, rescans;
} NRelay;

static NRelay g_nr;
static int g_nf_debug;                          /* BOBI_UI_DEBUG=1: every relay decision on stderr (bench) */
#define NF_DBG(...) do { if (g_nf_debug) fprintf(stderr, "bobi_ui_host: relay " __VA_ARGS__); } while (0)

static int nf_discrete(const NParam *p) {
    return p->steps > 0 || (p->cflags & (NF_PF_INTEGER | NF_PF_ENUM | NF_PF_TOGGLED));
}

/* two console values are the same setting (float32 on the console's side, integers rounded) */
static int nf_same(const NParam *p, double a, double b) {
    if (!isfinite(a) || !isfinite(b)) return 0;
    if (nf_discrete(p)) return lround(a) == lround(b);
    double m = fabs(a) > fabs(b) ? fabs(a) : fabs(b);
    return fabs(a - b) <= 1e-5 * (m > 1.0 ? m : 1.0);
}

/* bounds agree (the console stores them as float32, sorted) */
static int nf_bounds_agree(double lo, double hi, double cmin, double cmax) {
    double a = lo < hi ? lo : hi, b = lo < hi ? hi : lo;
    double tol = 1e-4 * (fabs(a) + fabs(b) > 1.0 ? fabs(a) + fabs(b) : 1.0);
    return fabs(a - cmin) <= tol && fabs(b - cmax) <= tol;
}

static NParam *nf_by_sym(const char *s) {
    for (int i = 0; i < g_nr.n; i++) if (!strcmp(g_nr.p[i].sym, s)) return &g_nr.p[i];
    return NULL;
}
static NParam *nf_by_id(uint32_t id) {
    for (int i = 0; i < g_nr.n; i++) if (g_nr.p[i].id == id) return &g_nr.p[i];
    return NULL;
}

/* One of OUR parameters (the format code calls this once per parameter it exposes): bound to the console's
 * parameter of the same symbol when the bounds agree. */
static NParam *nf_add(uint32_t id, int steps, double lo, double hi) {
    if (g_nr.n >= NF_PARAMS_MAX) return NULL;
    NParam *p = &g_nr.p[g_nr.n];
    memset(p, 0, sizeof *p);
    snprintf(p->sym, sizeof p->sym, "p%u", id);
    p->id = id; p->steps = steps; p->lo = lo; p->hi = hi;
    for (int k = 0; k < g_nr.nc; k++) {
        if (strcmp(g_nr.c[k].sym, p->sym)) continue;
        p->cmin = g_nr.c[k].min; p->cmax = g_nr.c[k].max; p->cval = g_nr.c[k].val; p->cflags = g_nr.c[k].flags;
        p->last = p->cval;
        p->mapped = nf_bounds_agree(lo, hi, p->cmin, p->cmax);
        if (!p->mapped) {
            g_nr.mismatch++;
            fprintf(stderr, "bobi_ui_host: %s not relayed: bounds here [%g, %g], in the console [%g, %g]\n", p->sym,
                    lo, hi, p->cmin, p->cmax);
        }
        break;
    }
    g_nr.n++;
    return p;
}

/* format callbacks, set by vst3_gui.h / clap_gui.h */
typedef struct NFmt {
    void (*apply)(struct NFmt *f, NParam *p, double v);       /* set console value v on our instance */
    int (*current)(struct NFmt *f, NParam *p, double *v);     /* our instance's value, console domain */
    void (*batch_end)(struct NFmt *f);                        /* after a burst of apply() (CLAP: flush) */
    void (*idle)(struct NFmt *f);                             /* edits, restarts, flush requests */
    int closed;                                               /* the interface asked to be closed */
    int req_w, req_h;                                         /* the size the plugin asked for (view / request_resize) */
    int fixed;
} NFmt;

/* An edit made in the interface (rules 2, 3): posted, or not. */
static void nf_edit(NParam *p, double v) {
    if (!p || !p->mapped || (p->cflags & NF_PF_OUTPUT) || !isfinite(v)) { g_nr.refused++; return; }
    double now = g_nh->now();
    for (int k = 0; k < NF_ECHO_KEEP && k < p->napplied; k++)
        if (nf_same(p, v, p->applied[k]) && now - p->applied_t[k] < NF_ECHO_S) {
            g_nr.echo++;
            NF_DBG("edit %s %g: echo\n", p->sym, v);
            return;
        }
    if (nf_same(p, v, p->last)) { g_nr.unchanged++; NF_DBG("edit %s %g: unchanged\n", p->sym, v); return; }
    NF_DBG("edit %s %g: posted (was %g)\n", p->sym, v, p->last);
    p->last = v;
    g_nr.posted++;
    nf_say("w %s %.9g\n", p->sym, v);
}

/* Rule 5: the plugin says its values changed (or we look anyway): every writable parameter re-read. */
static void nf_rescan(NFmt *f) {
    g_nr.rescans++;
    for (int i = 0; i < g_nr.n; i++) {
        NParam *p = &g_nr.p[i];
        double v;
        if (p->mapped && !(p->cflags & NF_PF_OUTPUT) && f->current(f, p, &v)) nf_edit(p, v);
    }
}

/* A console value (rule 2: only a change; never set what our instance already holds). */
static int nf_console(NFmt *f, NParam *p, double v) {
    if (!p || !p->mapped || !isfinite(v)) { g_nr.refused++; return 0; }
    if (nf_same(p, v, p->last)) { g_nr.same++; NF_DBG("console %s %g: known\n", p->sym, v); return 0; }
    p->last = v;
    double cur;
    if (f->current(f, p, &cur) && nf_same(p, v, cur)) { g_nr.same++; NF_DBG("console %s %g: already held\n", p->sym, v); return 0; }
    NF_DBG("console %s %g: set (instance had %g)\n", p->sym, v, cur);
    p->applied[p->napplied % NF_ECHO_KEEP] = v;
    p->applied_t[p->napplied % NF_ECHO_KEEP] = g_nh->now();
    p->napplied++;
    g_nr.applied_n++;
    f->apply(f, p, v);
    return 1;
}

/* Rule 4: discrete parameters first. */
typedef struct { NParam *p; double v; } NSet;
static void nf_console_batch(NFmt *f, NSet *b, int n) {
    int any = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++)
            if (b[i].p && (nf_discrete(b[i].p) ? 0 : 1) == pass) any |= nf_console(f, b[i].p, b[i].v);
    if (any && f->batch_end) f->batch_end(f);
}

/* Rule 1, no state: the console's values (stepped first), only where ours differ. */
static void nf_initial_values(NFmt *f) {
    NSet *b = calloc((size_t)g_nr.n + 1, sizeof *b);
    int n = 0;
    if (!b) return;
    for (int i = 0; i < g_nr.n; i++) {
        NParam *p = &g_nr.p[i];
        if (!p->mapped || (p->cflags & NF_PF_OUTPUT)) continue;
        p->last = NAN;                          /* unknown on our side: compare with what our instance holds */
        b[n].p = p; b[n].v = p->cval; n++;
    }
    nf_console_batch(f, b, n);
    for (int i = 0; i < n; i++) b[i].p->last = b[i].p->cval;
    free(b);
}

/* ------------------------------------------------------------------ the preamble
 *   d <symbol> <min> <max> <flags> <value>     a parameter as the console has it
 *   s <base64> | s -                           the console's state of the instance; ends the preamble
 * Returns 0, or -1 (stdin closed). A preamble that never ends: no state after NF_PREAMBLE_S. */
static char *g_nf_line;
static size_t g_nf_cap = (NF_STATE_MAX / 3 + 2) * 4 + 4096, g_nf_len;

/* next complete line of fd (blocking up to `timeout_s`, < 0 = no wait): 1 line, 0 none yet, -1 closed */
static int nf_getline(int fd, char **out, double timeout_s) {
    if (!g_nf_line && !(g_nf_line = malloc(g_nf_cap + 1))) return -1;
    for (;;) {
        char *nl = g_nf_len ? memchr(g_nf_line, '\n', g_nf_len) : NULL;
        if (nl) {
            static char *cur;
            static size_t ccap;
            size_t n = (size_t)(nl - g_nf_line);
            if (n + 1 > ccap) { free(cur); ccap = n + 1; cur = malloc(ccap); if (!cur) return -1; }
            memcpy(cur, g_nf_line, n);
            cur[n] = 0;
            g_nf_len -= n + 1;
            memmove(g_nf_line, nl + 1, g_nf_len);
            *out = cur;
            return 1;
        }
        if (g_nf_len >= g_nf_cap) g_nf_len = 0;               /* a line longer than any we accept: dropped */
        struct pollfd pf = { fd, POLLIN, 0 };
        int r = poll(&pf, 1, timeout_s < 0 ? 0 : (int)(timeout_s * 1000));
        if (r <= 0) return 0;
        ssize_t k = read(fd, g_nf_line + g_nf_len, g_nf_cap - g_nf_len);
        if (k <= 0) return -1;
        g_nf_len += (size_t)k;
        timeout_s = -1;
    }
}

static int nf_preamble(int fd) {
    double t_end = g_nh->now() + NF_PREAMBLE_S;
    for (;;) {
        char *l;
        double left = t_end - g_nh->now();
        if (left <= 0) { fprintf(stderr, "bobi_ui_host: no state from the service, values only\n"); return 0; }
        int r = nf_getline(fd, &l, left);
        if (r < 0) return -1;
        if (r == 0) continue;
        if (l[0] == 'd' && l[1] == ' ' && g_nr.nc < NF_PARAMS_MAX) {
            char sym[64];
            double mn, mx, v;
            unsigned fl;
            if (sscanf(l + 2, "%63s %lf %lf %u %lf", sym, &mn, &mx, &fl, &v) == 5 && isfinite(mn) && isfinite(mx) && isfinite(v)) {
                snprintf(g_nr.c[g_nr.nc].sym, sizeof g_nr.c[0].sym, "%s", sym);
                g_nr.c[g_nr.nc].min = mn; g_nr.c[g_nr.nc].max = mx; g_nr.c[g_nr.nc].val = v; g_nr.c[g_nr.nc].flags = fl;
                g_nr.nc++;
            }
        } else if (l[0] == 's' && l[1] == ' ') {
            const char *b = l + 2;
            size_t n = strlen(b);
            if (strcmp(b, "-") && n) {
                g_nr.state = malloc(NF_STATE_MAX);
                g_nr.state_len = g_nr.state ? aw_b64_decode(b, n, g_nr.state, NF_STATE_MAX) : -1;
                if (g_nr.state_len <= 0) {
                    fprintf(stderr, "bobi_ui_host: console state unreadable, values only\n");
                    free(g_nr.state); g_nr.state = NULL; g_nr.state_len = 0;
                }
            }
            return 0;
        } else if (l[0] == 'q') {
            return -1;
        }
    }
}

/* Section `name` of the console's packed state (plugins/audio_console/host/src/plugin.rs state_pack: a magic line,
 * then `--<name> <len>\n<bytes>`). Walked defensively: a bad header ends the walk. 1 found (*b, *n), 0 not. */
static int nf_section(const uint8_t *s, long len, const char *magic, const char *name, const uint8_t **b, long *n) {
    size_t ml = strlen(magic);
    if (!s || len < (long)ml + 1 || memcmp(s, magic, ml) || s[ml] != '\n') return 0;
    long i = (long)ml + 1;
    while (i < len) {
        const uint8_t *nl = memchr(s + i, '\n', (size_t)(len - i));
        if (!nl || nl - (s + i) > 200 || s[i] != '-' || i + 2 > len || s[i + 1] != '-') return 0;
        char head[208];
        size_t hl = (size_t)(nl - (s + i));
        memcpy(head, s + i + 2, hl - 2);
        head[hl - 2] = 0;
        char *sp = strrchr(head, ' ');
        if (!sp) return 0;
        *sp = 0;
        char *end;
        long sl = strtol(sp + 1, &end, 10);
        long body = (long)(nl - s) + 1;
        if (*end || sl < 0 || body + sl > len) return 0;
        if (!strcmp(head, name)) { *b = s + body; *n = sl; return 1; }
        i = body + sl;
    }
    return 0;
}

/* ------------------------------------------------------------------ the run loop (descriptors and timers the
 * interface's toolkit registers: VST3 Linux::IRunLoop, CLAP posix-fd-support / timer-support) */
typedef void (*nf_fd_cb)(void *ctx, int fd, int revents);
typedef void (*nf_timer_cb)(void *ctx, uint32_t id);
typedef struct { int fd; short events; nf_fd_cb cb; void *ctx; void *key; int live; } NFd;
typedef struct { uint32_t id; double period, next; nf_timer_cb cb; void *ctx; void *key; int live; } NTimer;
static NFd g_fds[NF_FDS_MAX];
static NTimer g_timers[NF_TIMERS_MAX];
static uint32_t g_timer_seq;
static unsigned long g_timer_calls, g_fd_calls;

static int nf_fd_add(int fd, short events, nf_fd_cb cb, void *ctx, void *key) {
    for (int i = 0; i < NF_FDS_MAX; i++)
        if (!g_fds[i].live) { g_fds[i] = (NFd){ fd, events, cb, ctx, key, 1 }; return 1; }
    return 0;
}
static int nf_fd_del(int fd, void *key) {          /* fd < 0: every descriptor of `key` */
    int n = 0;
    for (int i = 0; i < NF_FDS_MAX; i++)
        if (g_fds[i].live && (fd < 0 ? g_fds[i].key == key : g_fds[i].fd == fd)) { g_fds[i].live = 0; n++; }
    return n;
}
static int nf_fd_mod(int fd, short events) {
    for (int i = 0; i < NF_FDS_MAX; i++) if (g_fds[i].live && g_fds[i].fd == fd) { g_fds[i].events = events; return 1; }
    return 0;
}
static uint32_t nf_timer_add(double period_s, nf_timer_cb cb, void *ctx, void *key) {
    if (period_s < 0.001) period_s = 0.001;
    for (int i = 0; i < NF_TIMERS_MAX; i++)
        if (!g_timers[i].live) {
            g_timers[i] = (NTimer){ ++g_timer_seq, period_s, g_nh->now() + period_s, cb, ctx, key, 1 };
            return g_timers[i].id;
        }
    return 0;
}
static int nf_timer_del(uint32_t id, void *key) {   /* id 0: every timer of `key` */
    int n = 0;
    for (int i = 0; i < NF_TIMERS_MAX; i++)
        if (g_timers[i].live && (id ? g_timers[i].id == id : g_timers[i].key == key)) { g_timers[i].live = 0; n++; }
    return n;
}
/* seconds until the next timer (capped) */
static double nf_timer_wait(double cap) {
    double now = g_nh->now(), w = cap;
    for (int i = 0; i < NF_TIMERS_MAX; i++)
        if (g_timers[i].live && g_timers[i].next - now < w) w = g_timers[i].next - now;
    return w < 0 ? 0 : w;
}
/* due timers fired once each (a callback may add or remove timers: the slots are re-checked) */
static void nf_timers_run(void) {
    double now = g_nh->now();
    for (int i = 0; i < NF_TIMERS_MAX; i++) {
        NTimer *t = &g_timers[i];
        if (!t->live || t->next > now) continue;
        t->next = now + t->period;
        uint32_t id = t->id;
        g_timer_calls++;
        t->cb(t->ctx, id);
    }
}

/* ------------------------------------------------------------------ size (same lines as the LV2 path) */
static int g_ncw = -1, g_nch = -1, g_ncsrc = -1, g_nready;
static const char *const NF_SZ_NAMES[] = { "initial", "resize", "x11", "external" };
static void nf_geom(int w, int h, int src, int fixed) {
    if (w == g_ncw && h == g_nch && src == g_ncsrc) return;
    g_ncw = w; g_nch = h; g_ncsrc = src;
    nf_say("geom %d %d %s %d\n", w, h, NF_SZ_NAMES[src], fixed);
    if (g_nready) nf_say("size %d %d\n", w, h);
}
/* what the interface shows: its windows under ours (x11) when measurable — "resize" when that is exactly the size
 * it asked for (VST3 getSize / resizeView, CLAP get_size / request_resize) — else the size it asked for */
static int nf_measure_publish(NFmt *f) {
    int w = 0, h = 0;
    if (g_nh->win_measure && g_nh->win_measure(&w, &h) && w > 0 && h > 0) {
        if (w != g_ncw || h != g_nch) g_nh->win_resize(w, h);
        nf_geom(w, h, (f->req_w > 0 && w == f->req_w && h == f->req_h) ? 1 : 2, f->fixed);
        return 1;
    }
    return 0;
}
/* the plugin asked for a size (VST3 resizeView, CLAP request_resize): our window follows, published at once */
static void nf_requested(NFmt *f, int w, int h) {
    if (w < 1 || h < 1 || w > 4096 || h > 4096) return;
    f->req_w = w; f->req_h = h;
    g_nh->win_resize(w, h);
    nf_geom(w, h, 1, f->fixed);
}

/* ------------------------------------------------------------------ the main loop
 * stdin: `v <symbol> <float>` (console value), `q` (close). Returns when the service is gone, `q`, or the interface
 * closed itself. Before `ready`: up to 300 ms for the toolkit to map its windows (timers and descriptors run). */
static int nf_loop(NFmt *f, int in_fd) {
    int quit = 0, geom_dirty = 1;
    double t0 = g_nf_t0 > 0 ? g_nf_t0 : g_nh->now(), t_geom = 0, t_log = g_nh->now();
    NSet *batch = calloc(NF_PARAMS_MAX, sizeof *batch);
    if (!batch) return 6;
    while (!quit && !f->closed) {
        struct pollfd pf[2 + NF_FDS_MAX];
        int map[2 + NF_FDS_MAX], np = 0;
        pf[np] = (struct pollfd){ in_fd, POLLIN, 0 }; map[np++] = -1;
        int xfd = g_nh->win_fd ? g_nh->win_fd() : -1;
        if (xfd >= 0) { pf[np] = (struct pollfd){ xfd, POLLIN, 0 }; map[np++] = -2; }
        for (int i = 0; i < NF_FDS_MAX; i++)
            if (g_fds[i].live) { pf[np] = (struct pollfd){ g_fds[i].fd, g_fds[i].events, 0 }; map[np++] = i; }
        double wait = nf_timer_wait(1.0 / 60);
        poll(pf, (nfds_t)np, (int)(wait * 1000));
        int nb = 0;
        if (pf[0].revents & (POLLIN | POLLHUP)) {
            char *l;
            int r;
            while ((r = nf_getline(in_fd, &l, -1)) == 1) {
                char sym[64];
                double v;
                if (l[0] == 'q') quit = 1;
                else if (sscanf(l, "v %63s %lf", sym, &v) == 2 && nb < NF_PARAMS_MAX) {
                    NParam *p = nf_by_sym(sym);
                    int k;
                    for (k = 0; k < nb && batch[k].p != p; k++) ;
                    batch[k].p = p; batch[k].v = v;          /* the latest value of a symbol in the burst */
                    if (k == nb) nb++;
                }
            }
            if (r < 0) quit = 1;
        }
        if (nb) nf_console_batch(f, batch, nb);
        for (int i = 1; i < np; i++) {
            if (!pf[i].revents || map[i] < 0) continue;
            NFd *d = &g_fds[map[i]];
            if (d->live && d->fd == pf[i].fd) { g_fd_calls++; d->cb(d->ctx, d->fd, pf[i].revents); }
        }
        nf_timers_run();
        if (g_nh->win_pump && g_nh->win_pump()) geom_dirty = 1;
        f->idle(f);
        double now = g_nh->now();
        if (!g_nready) {
            int seen = nf_measure_publish(f);
            if (seen || now - t_log > 0.3) {
                if (!seen) nf_geom(f->req_w > 0 ? f->req_w : 320, f->req_h > 0 ? f->req_h : 200, f->req_w > 0 ? 1 : 0, f->fixed);
                nf_say("ready %d %d\n", g_ncw, g_nch);
                g_nready = 1;
                fprintf(stderr, "bobi_ui_host: shown in %.1f ms, %dx%d from %s%s; %d parameters, %d relayed, %lu refused "
                        "(bounds differ)\n", (now - t0) * 1e3, g_ncw, g_nch, NF_SZ_NAMES[g_ncsrc], f->fixed ? ", fixed size" : "",
                        g_nr.n, g_nr.n - (int)g_nr.mismatch, g_nr.mismatch);
                t_geom = now;
            }
        } else if (geom_dirty || now - t_geom > 0.5) {
            geom_dirty = 0;
            t_geom = now;
            nf_measure_publish(f);
        }
        if (now - t_log > 60) {
            t_log = now;
            fprintf(stderr, "bobi_ui_host: relay in the last minute: %lu posted, %lu echoes, %lu unchanged; %lu set from the "
                    "console, %lu already held, %lu refused; %lu rescans; %lu timer and %lu descriptor calls\n", g_nr.posted,
                    g_nr.echo, g_nr.unchanged, g_nr.applied_n, g_nr.same, g_nr.refused, g_nr.rescans, g_timer_calls, g_fd_calls);
            g_nr.posted = g_nr.echo = g_nr.unchanged = g_nr.applied_n = g_nr.same = g_nr.refused = g_nr.rescans = 0;
            g_timer_calls = g_fd_calls = 0;
        }
    }
    free(batch);
    return 0;
}

/* ------------------------------------------------------------------ files */
/* `<scheme>:<rel>#<id>` -> rel, id (rel: no leading slash, no `..`, no empty segment). 1 ok, 0 not. */
static int nf_split_uri(const char *uri, const char *scheme, char *rel, size_t rn, char *id, size_t in) {
    size_t sl = strlen(scheme);
    if (strncmp(uri, scheme, sl) || uri[sl] != ':') return 0;
    const char *r = uri + sl + 1, *h = strrchr(r, '#');
    if (!h || h == r || !h[1] || (size_t)(h - r) >= rn || strlen(h + 1) >= in || r[0] == '/') return 0;
    memcpy(rel, r, (size_t)(h - r));
    rel[h - r] = 0;
    snprintf(id, in, "%s", h + 1);
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", rel);
    char *save = NULL;
    for (char *t = strtok_r(tmp, "/", &save); t; t = strtok_r(NULL, "/", &save)) if (!strcmp(t, "..")) return 0;
    if (strstr(rel, "//") || rel[strlen(rel) - 1] == '/') return 0;
    return 1;
}

/* absolute path of `rel` under the first directory of the env list `var` that has it */
static int nf_locate(const char *var, const char *rel, char *out, size_t n) {
    const char *v = getenv(var);
    char list[2048];
    snprintf(list, sizeof list, "%s", v ? v : "");
    char *save = NULL;
    for (char *d = strtok_r(list, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
        struct stat st;
        if (d[0] != '/') continue;
        snprintf(out, n, "%s/%s", d, rel);
        if (!stat(out, &st)) return 1;
    }
    return 0;
}

static void nf_jstr(FILE *f, const char *s) {
    fputc('"', f);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
        else if (c < 0x20) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}
#endif
