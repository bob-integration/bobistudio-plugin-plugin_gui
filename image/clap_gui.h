/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 BOBI SAS, France
 *
 * clap_gui.h — the GUI of a CLAP plugin (clap.gui, CLAP_WINDOW_API_X11, embedded) in bobi_ui_host, for a plugin whose
 * DSP runs in the audio console (plugins/audio_console/host/src/clap.rs). CLAP (https://github.com/free-audio/clap,
 * MIT — Copyright (c) 2021 Alexandre BIQUE) is a C ABI of plain structs: the few needed are written here from the
 * published headers (clap 1.2.x: entry.h, plugin-factory.h, plugin.h, host.h, events.h, stream.h, ext/params.h,
 * ext/state.h, ext/gui.h, ext/timer-support.h, ext/posix-fd-support.h, ext/thread-check.h, ext/log.h), like clap.rs.
 *
 * Our instance (native_fmt.h, « why a second instance »): created, initialised, given the console's clap.state, then
 * ACTIVATED and fed SILENCE in small blocks (CP_FRAMES samples, CP_PROCESS_HZ times a second, ~2 % of real time).
 * Why process at all, with no audio: DPF hands its GUI's edits to the host ONLY in process() (DistrhoPluginCLAP.cpp:
 * the UI event queue is emptied in process, never in params.flush) — measured on the bench with Dragonfly Room
 * Reverb: inactive, a knob moved in its GUI never reached the console. Parameters therefore cross through process():
 *   console -> GUI   input CLAP_EVENT_PARAM_VALUE events of the next block (one is run at once after a burst)
 *   GUI -> console   the block's output CLAP_EVENT_PARAM_VALUE events -> relay (host params.request_flush asks for a
 *                    block at once); host params.rescan(CLAP_PARAM_RESCAN_VALUES) -> every parameter re-read (rule 5)
 * A plugin that refuses activate() stays inactive and is driven by params.flush() instead (main thread), as CLAP
 * allows for an inactive plugin. The silent output goes nowhere; the console's instance makes the sound.
 * Host extensions: clap.gui (request_resize -> our window and the published size, closed), clap.params, clap.state,
 * clap.timer-support and clap.posix-fd-support (the toolkit's message loop: JUCE through clap-juce-extensions, DPF),
 * clap.thread-check (main thread = ours), clap.log, clap.latency (ignored: no audio here).
 */
#ifndef BOBI_CLAP_GUI_H
#define BOBI_CLAP_GUI_H
#include "native_fmt.h"
#include <stdbool.h>

typedef struct { uint32_t major, minor, revision; } clap_version_t;
typedef struct clap_host clap_host_t;
typedef struct clap_plugin clap_plugin_t;
typedef struct {
    clap_version_t clap_version;
    const char *id, *name, *vendor, *url, *manual_url, *support_url, *version, *description;
    const char *const *features;
} clap_plugin_descriptor_t;
struct clap_plugin {
    const clap_plugin_descriptor_t *desc;
    void *plugin_data;
    bool (*init)(const clap_plugin_t *);
    void (*destroy)(const clap_plugin_t *);
    bool (*activate)(const clap_plugin_t *, double, uint32_t, uint32_t);
    void (*deactivate)(const clap_plugin_t *);
    bool (*start_processing)(const clap_plugin_t *);
    void (*stop_processing)(const clap_plugin_t *);
    void (*reset)(const clap_plugin_t *);
    int32_t (*process)(const clap_plugin_t *, const void *);
    const void *(*get_extension)(const clap_plugin_t *, const char *);
    void (*on_main_thread)(const clap_plugin_t *);
};
struct clap_host {
    clap_version_t clap_version;
    void *host_data;
    const char *name, *vendor, *url, *version;
    const void *(*get_extension)(const clap_host_t *, const char *);
    void (*request_restart)(const clap_host_t *);
    void (*request_process)(const clap_host_t *);
    void (*request_callback)(const clap_host_t *);
};
typedef struct {
    clap_version_t clap_version;
    bool (*init)(const char *);
    void (*deinit)(void);
    const void *(*get_factory)(const char *);
} clap_plugin_entry_t;
typedef struct clap_plugin_factory {
    uint32_t (*get_plugin_count)(const struct clap_plugin_factory *);
    const clap_plugin_descriptor_t *(*get_plugin_descriptor)(const struct clap_plugin_factory *, uint32_t);
    const clap_plugin_t *(*create_plugin)(const struct clap_plugin_factory *, const clap_host_t *, const char *);
} clap_plugin_factory_t;
typedef struct { uint32_t size, time; uint16_t space_id, type; uint32_t flags; } clap_event_header_t;
typedef struct {
    clap_event_header_t header;
    uint32_t param_id;
    void *cookie;
    int32_t note_id;
    int16_t port_index, channel, key;
    double value;
} clap_event_param_value_t;
typedef struct clap_input_events {
    void *ctx;
    uint32_t (*size)(const struct clap_input_events *);
    const clap_event_header_t *(*get)(const struct clap_input_events *, uint32_t);
} clap_input_events_t;
typedef struct clap_output_events {
    void *ctx;
    bool (*try_push)(const struct clap_output_events *, const clap_event_header_t *);
} clap_output_events_t;
typedef struct {
    uint32_t id, flags;
    void *cookie;
    char name[256];
    char module[1024];
    double min_value, max_value, default_value;
} clap_param_info_t;
typedef struct {
    uint32_t (*count)(const clap_plugin_t *);
    bool (*get_info)(const clap_plugin_t *, uint32_t, clap_param_info_t *);
    bool (*get_value)(const clap_plugin_t *, uint32_t, double *);
    bool (*value_to_text)(const clap_plugin_t *, uint32_t, double, char *, uint32_t);
    bool (*text_to_value)(const clap_plugin_t *, uint32_t, const char *, double *);
    void (*flush)(const clap_plugin_t *, const clap_input_events_t *, const clap_output_events_t *);
} clap_plugin_params_t;
typedef struct clap_istream { void *ctx; int64_t (*read)(const struct clap_istream *, void *, uint64_t); } clap_istream_t;
typedef struct clap_ostream { void *ctx; int64_t (*write)(const struct clap_ostream *, const void *, uint64_t); } clap_ostream_t;
typedef struct {
    bool (*save)(const clap_plugin_t *, const clap_ostream_t *);
    bool (*load)(const clap_plugin_t *, const clap_istream_t *);
} clap_plugin_state_t;
typedef struct { const char *api; union { unsigned long x11; void *cocoa; void *win32; void *ptr; }; } clap_window_t;
typedef struct {
    bool can_resize_horizontally, can_resize_vertically, preserve_aspect_ratio;
    uint32_t aspect_ratio_width, aspect_ratio_height;
} clap_gui_resize_hints_t;
typedef struct {
    bool (*is_api_supported)(const clap_plugin_t *, const char *, bool);
    bool (*get_preferred_api)(const clap_plugin_t *, const char **, bool *);
    bool (*create)(const clap_plugin_t *, const char *, bool);
    void (*destroy)(const clap_plugin_t *);
    bool (*set_scale)(const clap_plugin_t *, double);
    bool (*get_size)(const clap_plugin_t *, uint32_t *, uint32_t *);
    bool (*can_resize)(const clap_plugin_t *);
    bool (*get_resize_hints)(const clap_plugin_t *, clap_gui_resize_hints_t *);
    bool (*adjust_size)(const clap_plugin_t *, uint32_t *, uint32_t *);
    bool (*set_size)(const clap_plugin_t *, uint32_t, uint32_t);
    bool (*set_parent)(const clap_plugin_t *, const clap_window_t *);
    bool (*set_transient)(const clap_plugin_t *, const clap_window_t *);
    void (*suggest_title)(const clap_plugin_t *, const char *);
    bool (*show)(const clap_plugin_t *);
    bool (*hide)(const clap_plugin_t *);
} clap_plugin_gui_t;
typedef struct { void (*on_timer)(const clap_plugin_t *, uint32_t); } clap_plugin_timer_support_t;
typedef struct {
    uint32_t id;
    char name[256];
    uint32_t flags, channel_count;
    const char *port_type;
    uint32_t in_place_pair;
} clap_audio_port_info_t;
typedef struct {
    uint32_t (*count)(const clap_plugin_t *, bool);
    bool (*get)(const clap_plugin_t *, uint32_t, bool, clap_audio_port_info_t *);
} clap_plugin_audio_ports_t;
typedef struct { float **data32; double **data64; uint32_t channel_count, latency; uint64_t constant_mask; } clap_audio_buffer_t;
typedef struct {
    int64_t steady_time;
    uint32_t frames_count;
    const void *transport;
    const clap_audio_buffer_t *audio_inputs;
    clap_audio_buffer_t *audio_outputs;
    uint32_t audio_inputs_count, audio_outputs_count;
    const void *in_events, *out_events;
} clap_process_t;
typedef struct { void (*on_fd)(const clap_plugin_t *, int, uint32_t); } clap_plugin_posix_fd_support_t;

#define CLAP_PARAM_IS_READONLY (1u << 3)
#define CLAP_PARAM_IS_BYPASS (1u << 4)
#define CLAP_EVENT_PARAM_VALUE 5
#define CLAP_PARAM_RESCAN_VALUES (1u << 0)
#define CLAP_POSIX_FD_READ (1u << 0)
#define CLAP_POSIX_FD_WRITE (1u << 1)
#define CLAP_POSIX_FD_ERROR (1u << 2)

/* ---- our side */
static const clap_plugin_t *g_cp;
static const clap_plugin_params_t *g_cp_params;
static const clap_plugin_timer_support_t *g_cp_timer;
static const clap_plugin_posix_fd_support_t *g_cp_fd;
static pthread_t g_cp_main;
static int g_cp_flags;                          /* raised from any thread, read by the main loop */
enum { CF_FLUSH = 1, CF_RESCAN = 2, CF_CALLBACK = 4, CF_CLOSED = 8 };
static NFmt *g_cp_fmt;
static unsigned long g_cp_logs, g_cp_resizes;

static void cl_log(const clap_host_t *h, int32_t sev, const char *msg) {
    (void)h;
    if (g_cp_logs++ < 200) fprintf(stderr, "bobi_ui_host: clap log [%d]: %s\n", sev, msg ? msg : "");
}
/* ONE thread here: the audio thread while inside start_processing / process / stop_processing, the main thread the
 * rest of the time (as the console's host does, clap.rs) */
static int g_cp_audio;
static bool cl_is_main(const clap_host_t *h) { (void)h; return pthread_equal(pthread_self(), g_cp_main) && !g_cp_audio; }
static bool cl_is_audio(const clap_host_t *h) { (void)h; return pthread_equal(pthread_self(), g_cp_main) && g_cp_audio; }
static void cl_rescan(const clap_host_t *h, uint32_t flags) {
    (void)h;
    if (flags & CLAP_PARAM_RESCAN_VALUES) __atomic_or_fetch(&g_cp_flags, CF_RESCAN, __ATOMIC_ACQ_REL);
}
static void cl_clear(const clap_host_t *h, uint32_t id, uint32_t flags) { (void)h; (void)id; (void)flags; }
static void cl_request_flush(const clap_host_t *h) { (void)h; __atomic_or_fetch(&g_cp_flags, CF_FLUSH, __ATOMIC_ACQ_REL); }
static void cl_mark_dirty(const clap_host_t *h) { (void)h; }
static void cl_latency_changed(const clap_host_t *h) { (void)h; }
static void cl_hints_changed(const clap_host_t *h) { (void)h; }
static uint32_t g_cp_want;                      /* a size asked for from another thread: w << 16 | h, applied by idle */
static bool cl_request_resize(const clap_host_t *h, uint32_t w, uint32_t ht) {
    (void)h;
    if (w < 1 || ht < 1 || w > 4096 || ht > 4096) return false;
    g_cp_resizes++;
    if (cl_is_main(h)) nf_requested(g_cp_fmt, (int)w, (int)ht);
    else __atomic_store_n(&g_cp_want, w << 16 | ht, __ATOMIC_RELEASE);   /* thread-safe by the spec: X stays on ours */
    return true;
}
static bool cl_request_show(const clap_host_t *h) { (void)h; return true; }
static bool cl_request_hide(const clap_host_t *h) { (void)h; return false; }
static void cl_closed(const clap_host_t *h, bool destroyed) { (void)h; (void)destroyed; __atomic_or_fetch(&g_cp_flags, CF_CLOSED, __ATOMIC_ACQ_REL); }
static void cl_timer_cb(void *ctx, uint32_t id) { (void)ctx; if (g_cp_timer && g_cp_timer->on_timer) g_cp_timer->on_timer(g_cp, id); }
static bool cl_reg_timer(const clap_host_t *h, uint32_t ms, uint32_t *id) {
    (void)h;
    if (!id) return false;
    uint32_t t = nf_timer_add((double)ms / 1000.0, cl_timer_cb, NULL, (void *)&g_cp);
    if (!t) return false;
    *id = t;
    return true;
}
static bool cl_unreg_timer(const clap_host_t *h, uint32_t id) { (void)h; return nf_timer_del(id, NULL) > 0; }
static short cl_events(uint32_t f) { return (short)((f & CLAP_POSIX_FD_READ ? POLLIN : 0) | (f & CLAP_POSIX_FD_WRITE ? POLLOUT : 0)); }
static void cl_fd_cb(void *ctx, int fd, int revents) {
    (void)ctx;
    uint32_t f = (revents & POLLIN ? CLAP_POSIX_FD_READ : 0) | (revents & POLLOUT ? CLAP_POSIX_FD_WRITE : 0)
               | (revents & (POLLERR | POLLHUP) ? CLAP_POSIX_FD_ERROR : 0);
    if (g_cp_fd && g_cp_fd->on_fd) g_cp_fd->on_fd(g_cp, fd, f);
}
static bool cl_reg_fd(const clap_host_t *h, int fd, uint32_t f) { (void)h; return fd >= 0 && nf_fd_add(fd, cl_events(f), cl_fd_cb, NULL, (void *)&g_cp); }
static bool cl_mod_fd(const clap_host_t *h, int fd, uint32_t f) { (void)h; return nf_fd_mod(fd, cl_events(f)); }
static bool cl_unreg_fd(const clap_host_t *h, int fd) { (void)h; return nf_fd_del(fd, NULL) > 0; }

static const struct { void (*log)(const clap_host_t *, int32_t, const char *); } H_LOG = { cl_log };
static const struct { bool (*m)(const clap_host_t *); bool (*a)(const clap_host_t *); } H_THREAD = { cl_is_main, cl_is_audio };
static const struct { void (*r)(const clap_host_t *, uint32_t); void (*c)(const clap_host_t *, uint32_t, uint32_t);
                      void (*f)(const clap_host_t *); } H_PARAMS = { cl_rescan, cl_clear, cl_request_flush };
static const struct { void (*d)(const clap_host_t *); } H_STATE = { cl_mark_dirty };
static const struct { void (*c)(const clap_host_t *); } H_LATENCY = { cl_latency_changed };
static const struct { void (*h)(const clap_host_t *); bool (*r)(const clap_host_t *, uint32_t, uint32_t);
                      bool (*s)(const clap_host_t *); bool (*hd)(const clap_host_t *); void (*c)(const clap_host_t *, bool); }
    H_GUI = { cl_hints_changed, cl_request_resize, cl_request_show, cl_request_hide, cl_closed };
static const struct { bool (*r)(const clap_host_t *, uint32_t, uint32_t *); bool (*u)(const clap_host_t *, uint32_t); }
    H_TIMER = { cl_reg_timer, cl_unreg_timer };
static const struct { bool (*r)(const clap_host_t *, int, uint32_t); bool (*m)(const clap_host_t *, int, uint32_t);
                      bool (*u)(const clap_host_t *, int); } H_FD = { cl_reg_fd, cl_mod_fd, cl_unreg_fd };

static const void *cl_get_ext(const clap_host_t *h, const char *id) {
    (void)h;
    if (!id) return NULL;
    if (!strcmp(id, "clap.log")) return &H_LOG;
    if (!strcmp(id, "clap.thread-check")) return &H_THREAD;
    if (!strcmp(id, "clap.params")) return &H_PARAMS;
    if (!strcmp(id, "clap.state")) return &H_STATE;
    if (!strcmp(id, "clap.latency")) return &H_LATENCY;
    if (!strcmp(id, "clap.gui")) return &H_GUI;
    if (!strcmp(id, "clap.timer-support")) return &H_TIMER;
    if (!strcmp(id, "clap.posix-fd-support")) return &H_FD;
    return NULL;
}
static void cl_req_restart(const clap_host_t *h) { (void)h; }          /* never active: nothing to restart */
static void cl_req_process(const clap_host_t *h) { (void)h; }
static void cl_req_callback(const clap_host_t *h) { (void)h; __atomic_or_fetch(&g_cp_flags, CF_CALLBACK, __ATOMIC_ACQ_REL); }
static clap_host_t g_cp_host = { {1, 2, 0}, NULL, "Bobi.Studio native interface", "BOBI SAS", "https://bob-i.tv", "1.0",
                                 cl_get_ext, cl_req_restart, cl_req_process, cl_req_callback };

/* ---- events */
#define CP_EV_MAX NF_PARAMS_MAX
static clap_event_param_value_t g_cp_in[CP_EV_MAX];
static uint32_t g_cp_nin;
static uint32_t cl_in_size(const clap_input_events_t *l) { (void)l; return g_cp_nin; }
static const clap_event_header_t *cl_in_get(const clap_input_events_t *l, uint32_t i) { (void)l; return i < g_cp_nin ? &g_cp_in[i].header : NULL; }
static bool cl_out_push(const clap_output_events_t *l, const clap_event_header_t *e) {
    (void)l;
    if (!e) return false;
    if (e->space_id == 0 && e->type == CLAP_EVENT_PARAM_VALUE && e->size >= sizeof(clap_event_param_value_t)) {
        const clap_event_param_value_t *pv = (const clap_event_param_value_t *)e;
        NParam *p = nf_by_id(pv->param_id);
        if (p) nf_edit(p, pv->value); else g_nr.refused++;
    }
    return true;                                 /* gestures and the rest: accepted, nothing to do */
}
static const clap_input_events_t g_cp_inl = { NULL, cl_in_size, cl_in_get };
static const clap_output_events_t g_cp_outl = { NULL, cl_out_push };
static unsigned long g_cp_flushes;

static void cl_flush(void) {
    if (g_cp_params && g_cp_params->flush) { g_cp_flushes++; g_cp_params->flush(g_cp, &g_cp_inl, &g_cp_outl); }
    g_cp_nin = 0;
}

/* ---- the silent block (see the head of this file) */
#define CP_FRAMES 32
#define CP_PROCESS_HZ 50.0
#define CP_PORTS_MAX 8
#define CP_CH_MAX 16
static int g_cp_active;
static float g_cp_zero[CP_CH_MAX][CP_FRAMES], g_cp_sink[CP_PORTS_MAX][CP_CH_MAX][CP_FRAMES];
static float *g_cp_inp[CP_CH_MAX], *g_cp_outp[CP_PORTS_MAX][CP_CH_MAX];
static clap_audio_buffer_t g_cp_ibuf[CP_PORTS_MAX], g_cp_obuf[CP_PORTS_MAX];
static uint32_t g_cp_nib, g_cp_nob;
static int64_t g_cp_steady;
static unsigned long g_cp_blocks, g_cp_block_errors;

static uint32_t cl_ports(int input, clap_audio_buffer_t *b) {
    const clap_plugin_audio_ports_t *ap = g_cp->get_extension ? g_cp->get_extension(g_cp, "clap.audio-ports") : NULL;
    uint32_t n = ap && ap->count ? ap->count(g_cp, input) : 0;
    if (n > CP_PORTS_MAX) n = CP_PORTS_MAX;
    for (uint32_t i = 0; i < n; i++) {
        clap_audio_port_info_t pi;
        memset(&pi, 0, sizeof pi);
        uint32_t ch = ap->get && ap->get(g_cp, i, input, &pi) ? pi.channel_count : 0;
        if (ch > CP_CH_MAX) ch = CP_CH_MAX;
        memset(&b[i], 0, sizeof b[i]);
        b[i].channel_count = ch;
        b[i].data32 = input ? g_cp_inp : g_cp_outp[i];          /* inputs: one shared silence, never written by us */
    }
    return n;
}

/* activate + start_processing; 0 when the plugin refuses (then: params.flush, inactive) */
static int cl_activate(void) {
    for (int c = 0; c < CP_CH_MAX; c++) {
        g_cp_inp[c] = g_cp_zero[c];
        for (int p = 0; p < CP_PORTS_MAX; p++) g_cp_outp[p][c] = g_cp_sink[p][c];
    }
    g_cp_nib = cl_ports(1, g_cp_ibuf);
    g_cp_nob = cl_ports(0, g_cp_obuf);
    if (!g_cp->activate || !g_cp->activate(g_cp, 48000.0, 1, CP_FRAMES)) return 0;
    g_cp_audio = 1;
    if (g_cp->start_processing && !g_cp->start_processing(g_cp)) {
        g_cp_audio = 0;
        if (g_cp->deactivate) g_cp->deactivate(g_cp);
        return 0;
    }
    g_cp_audio = 0;
    return 1;
}
static void cl_deactivate(void) {
    if (!g_cp_active) return;
    g_cp_audio = 1;
    if (g_cp->stop_processing) g_cp->stop_processing(g_cp);
    g_cp_audio = 0;
    if (g_cp->deactivate) g_cp->deactivate(g_cp);
    g_cp_active = 0;
}
/* one silent block: the queued console values in, the plugin's edits out */
static void cl_process(void) {
    memset(g_cp_zero, 0, sizeof g_cp_zero);                      /* a plugin that wrote its input gets silence again */
    clap_process_t pr = { g_cp_steady, CP_FRAMES, NULL, g_cp_ibuf, g_cp_obuf, g_cp_nib, g_cp_nob, &g_cp_inl, &g_cp_outl };
    g_cp_audio = 1;
    int32_t st = g_cp->process ? g_cp->process(g_cp, &pr) : 0;
    g_cp_audio = 0;
    g_cp_steady += CP_FRAMES;
    g_cp_blocks++;
    if (st == 0) g_cp_block_errors++;                            /* CLAP_PROCESS_ERROR */
    g_cp_nin = 0;
}

typedef struct { NFmt f; const clap_plugin_gui_t *gui; double t_flush; } ClapGui;

static void cl_send(void) { if (g_cp_active) cl_process(); else cl_flush(); }

static void cl_apply(NFmt *f, NParam *p, double v) {
    (void)f;
    if (g_cp_nin >= CP_EV_MAX) cl_send();
    clap_event_param_value_t *e = &g_cp_in[g_cp_nin++];
    memset(e, 0, sizeof *e);
    e->header.size = sizeof *e; e->header.type = CLAP_EVENT_PARAM_VALUE;
    e->param_id = p->id; e->note_id = -1; e->port_index = e->channel = e->key = -1; e->value = v;
}
static void cl_batch_end(NFmt *f) { (void)f; cl_send(); }
static int cl_current(NFmt *f, NParam *p, double *v) {
    (void)f;
    double x;
    if (!g_cp_params || !g_cp_params->get_value || !g_cp_params->get_value(g_cp, p->id, &x) || !isfinite(x)) return 0;
    *v = x;
    return 1;
}
static void cl_idle(NFmt *f) {
    ClapGui *g = (ClapGui *)f;
    int fl = __atomic_exchange_n(&g_cp_flags, 0, __ATOMIC_ACQ_REL);
    if (fl & CF_CALLBACK && g_cp->on_main_thread) g_cp->on_main_thread(g_cp);
    double now = g_nh->now();
    /* active: a silent block CP_PROCESS_HZ times a second, at once when asked or when console values wait;
     * inactive: flushed when asked, or every 250 ms anyway (allowed at any time on the main thread) */
    if (g_cp_active ? (fl & CF_FLUSH || g_cp_nin || now - g->t_flush >= 1.0 / CP_PROCESS_HZ)
                    : (fl & CF_FLUSH || g_cp_nin || now - g->t_flush > 0.25)) {
        g->t_flush = now;
        cl_send();
    }
    if (fl & CF_RESCAN) nf_rescan(f);
    if (fl & CF_CLOSED) f->closed = 1;
    uint32_t want = __atomic_exchange_n(&g_cp_want, 0, __ATOMIC_ACQ_REL);
    if (want) nf_requested(f, (int)(want >> 16), (int)(want & 0xffff));
}

static const clap_plugin_factory_t *cl_factory(const char *path, char *err, size_t en) {
    void *h = g_nh->dl_open(path);
    if (!h) { snprintf(err, en, "cannot load %s: %s", path, dlerror()); return NULL; }
    const clap_plugin_entry_t *e = g_nh->dl_sym(h, "clap_entry");
    if (!e || e->clap_version.major < 1 || !e->init || !e->get_factory) { snprintf(err, en, "not a CLAP 1.x plugin"); return NULL; }
    if (!e->init(path)) { snprintf(err, en, "clap_entry.init refused"); return NULL; }
    const clap_plugin_factory_t *f = e->get_factory("clap.plugin-factory");
    if (!f || !f->create_plugin) snprintf(err, en, "no plugin factory");
    return f && f->create_plugin ? f : NULL;
}

static void cl_params(void) {
    if (!g_cp_params || !g_cp_params->count || !g_cp_params->get_info) return;
    uint32_t n = g_cp_params->count(g_cp);
    for (uint32_t i = 0; i < n && i < 4096; i++) {
        clap_param_info_t pi;
        memset(&pi, 0, sizeof pi);
        if (!g_cp_params->get_info(g_cp, i, &pi) || (pi.flags & CLAP_PARAM_IS_BYPASS)) continue;
        if (!isfinite(pi.min_value) || !isfinite(pi.max_value) || !isfinite(pi.default_value)) continue;
        nf_add(pi.id, 0, (double)(float)pi.min_value, (double)(float)pi.max_value);
    }
}

static int64_t cl_read(const clap_istream_t *s, void *buf, uint64_t n) {
    long *pos = s->ctx;
    const uint8_t *b;
    long len;
    if (!nf_section(g_nr.state, g_nr.state_len, "bobistudio-clap-state-1", "clap", &b, &len)) return -1;
    uint64_t k = (uint64_t)(len - *pos) < n ? (uint64_t)(len - *pos) : n;
    memcpy(buf, b + *pos, (size_t)k);
    *pos += (long)k;
    return (int64_t)k;
}
/* Rule 1: the console's clap.state blob. 1 restored. */
static int cl_restore(void) {
    const uint8_t *b;
    long len, pos = 0;
    const clap_plugin_state_t *st = g_cp->get_extension ? g_cp->get_extension(g_cp, "clap.state") : NULL;
    if (!st || !st->load || !nf_section(g_nr.state, g_nr.state_len, "bobistudio-clap-state-1", "clap", &b, &len)) return 0;
    clap_istream_t is = { &pos, cl_read };
    if (!st->load(g_cp, &is)) { fprintf(stderr, "bobi_ui_host: plugin refused the console's state\n"); return 0; }
    return 1;
}

static const clap_plugin_t *cl_create(const char *path, const char *id, char *err, size_t en) {
    const clap_plugin_factory_t *f = cl_factory(path, err, en);
    if (!f) return NULL;
    g_cp_host.host_data = &g_cp_host;
    const clap_plugin_t *p = f->create_plugin(f, &g_cp_host, id);
    if (!p) { snprintf(err, en, "plugin %.400s not in the file", id); return NULL; }
    if (!p->init || !p->init(p)) { snprintf(err, en, "plugin refused init"); if (p->destroy) p->destroy(p); return NULL; }
    return p;
}

/* `run` for a clap: URI. The preamble has been read. */
static int cl_run(const char *uri, int in_fd) {
    char rel[1024], id[512], path[1400], err[512] = "";
    g_cp_main = pthread_self();
    if (!nf_split_uri(uri, "clap", rel, sizeof rel, id, sizeof id)) { nf_say("err no_plugin bad CLAP URI\n"); return 4; }
    if (!nf_locate("CLAP_PATH", rel, path, sizeof path)) { nf_say("err no_plugin %s\n", uri); return 4; }
    static ClapGui g;
    memset(&g, 0, sizeof g);
    g.f.apply = cl_apply; g.f.current = cl_current; g.f.batch_end = cl_batch_end; g.f.idle = cl_idle;
    g_cp_fmt = &g.f;
    if (!(g_cp = cl_create(path, id, err, sizeof err))) { nf_say("err instantiate %s\n", err); return 6; }
    g_cp_params = g_cp->get_extension(g_cp, "clap.params");
    g_cp_timer = g_cp->get_extension(g_cp, "clap.timer-support");
    g_cp_fd = g_cp->get_extension(g_cp, "clap.posix-fd-support");
    g.gui = g_cp->get_extension(g_cp, "clap.gui");
    if (!g.gui || !g.gui->is_api_supported || !g.gui->is_api_supported(g_cp, "x11", false) || !g.gui->create(g_cp, "x11", false)) {
        nf_say("err no_ui %s\n", uri);
        g_cp->destroy(g_cp);
        return 4;
    }
    int restored = cl_restore();
    __atomic_and_fetch(&g_cp_flags, ~CF_RESCAN, __ATOMIC_ACQ_REL);   /* raised by the restore itself */
    cl_params();
    uint32_t w = 0, h = 0;
    if (g.gui->get_size && g.gui->get_size(g_cp, &w, &h) && w > 0 && h > 0 && w <= 4096 && h <= 4096) { g.f.req_w = (int)w; g.f.req_h = (int)h; }
    g.f.fixed = !(g.gui->can_resize && g.gui->can_resize(g_cp));
    clap_window_t win = { "x11", { 0 } };
    win.x11 = g_nh->win_create(g.f.req_w > 0 ? g.f.req_w : 320, g.f.req_h > 0 ? g.f.req_h : 200);
    if (!g.gui->set_parent(g_cp, &win)) { nf_say("err instantiate GUI refused its window\n"); g.gui->destroy(g_cp); g_cp->destroy(g_cp); return 6; }
    if (g.gui->show) g.gui->show(g_cp);
    g_cp_active = cl_activate();
    if (!restored) nf_initial_values(&g.f);
    fprintf(stderr, "bobi_ui_host: CLAP %s, state %s, %s, %s, %s\n", uri, restored ? "restored" : "not restored (values set)",
            g_cp_timer ? "timers" : "no timer", g_cp_fd ? "descriptors" : "no descriptor",
            g_cp_active ? "active (silent blocks)" : "inactive (params.flush)");
    int rc = nf_loop(&g.f, in_fd);
    fprintf(stderr, "bobi_ui_host: closing: %lu blocks (%lu refused), %lu flushes, %lu resizes asked\n", g_cp_blocks,
            g_cp_block_errors, g_cp_flushes, g_cp_resizes);
    if (g.gui->hide) g.gui->hide(g_cp);
    g.gui->destroy(g_cp);
    cl_deactivate();
    nf_timer_del(0, (void *)&g_cp);
    nf_fd_del(-1, (void *)&g_cp);
    g_cp->destroy(g_cp);
    return rc;
}

/* `list-file <root> <rel>` for a .clap file */
static int cl_list(const char *root, const char *rel) {
    char path[1400], err[512] = "";
    snprintf(path, sizeof path, "%s/%s", root, rel);
    g_cp_main = pthread_self();
    const clap_plugin_factory_t *f = cl_factory(path, err, sizeof err);
    if (!f) {
        fprintf(g_out, "{\"file\":"); nf_jstr(g_out, rel); fprintf(g_out, ",\"error\":"); nf_jstr(g_out, err); fprintf(g_out, "}\n");
        return 0;
    }
    uint32_t n = f->get_plugin_count ? f->get_plugin_count(f) : 0;
    for (uint32_t i = 0; i < n && i < 256; i++) {
        const clap_plugin_descriptor_t *d = f->get_plugin_descriptor ? f->get_plugin_descriptor(f, i) : NULL;
        if (!d || !d->id || !d->id[0]) continue;
        char uri[1600];
        snprintf(uri, sizeof uri, "clap:%s#%s", rel, d->id);
        const char *reason = "";
        g_cp_host.host_data = &g_cp_host;
        const clap_plugin_t *p = f->create_plugin(f, &g_cp_host, d->id);
        if (!p || !p->init || !p->init(p)) reason = "instantiate_failed";
        else {
            const clap_plugin_gui_t *gui = p->get_extension ? p->get_extension(p, "clap.gui") : NULL;
            if (!gui || !gui->is_api_supported || !gui->is_api_supported(p, "x11", false)) reason = "no_ui";
        }
        if (p && p->destroy) p->destroy(p);
        fprintf(g_out, "{\"uri\":"); nf_jstr(g_out, uri);
        fprintf(g_out, ",\"name\":"); nf_jstr(g_out, d->name && d->name[0] ? d->name : d->id);
        fprintf(g_out, ",\"format\":\"clap\",\"usable\":%s,\"reason\":", reason[0] ? "false" : "true"); nf_jstr(g_out, reason);
        fprintf(g_out, ",\"external\":false}\n");
        fflush(g_out);
    }
    return 0;
}
#endif
