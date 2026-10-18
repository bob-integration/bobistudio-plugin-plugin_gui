/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 BOBI SAS, France
 *
 * vst3_gui.h — the EDITOR of a VST3 plugin (IPlugView, platform type X11EmbedWindowID) in bobi_ui_host, for a plugin
 * whose DSP runs in the audio console (plugins/audio_console/host/src/vst3.rs). The VST 3 API is defined by
 * Steinberg's pluginterfaces, MIT licence since VST SDK 3.8.0 (« Copyright (c) 2025, Steinberg Media Technologies
 * GmbH »); VST is a trademark of Steinberg Media Technologies GmbH. Like vst3.rs, no SDK header: the binary form is
 * COM-like (a pointer to a table of function pointers, FUnknown's three first, `this` first, 16-byte interface ids
 * in non-COM byte order on Linux), written out below for the interfaces needed, in C.
 *
 * Our instance (see native_fmt.h, « why a second instance »): component + edit controller, initialised and
 * connected like the console's, given the console's state, then ACTIVATED and fed SILENCE in small blocks (V3_FRAMES
 * samples, V3_PROCESS_HZ times a second): a console value reaches it as a VST3 host gives a value, to BOTH sides —
 * setParamNormalized on the controller AND an IParameterChanges point of the next block for the processor. Why the
 * processor too: Surge XT Effects applies a new effect type in process() (measured on the bench: the type set on the
 * controller alone left its editor on the old effect, 5 s later) — and once applied there, it announces the effect's
 * reset parameters (performEdit), which the console's fiche then follows. The editor is the controller's view.
 *   host provides  IHostApplication (+ IMessage / IAttributeList for the component <-> controller connection: JUCE
 *                  hands its processor over through it), IComponentHandler (beginEdit / performEdit / endEdit ->
 *                  relay; restartComponent(kParamValuesChanged) -> rescan), IPlugFrame (resizeView -> our window and
 *                  the published size) which also answers Linux::IRunLoop (the toolkit's descriptors and timers:
 *                  JUCE and DPF run their whole message loop through it), IBStream (state)
 *   host calls     IPluginFactory, IComponent, IEditController, IConnectionPoint, IPlugView
 * Every call is made on the main thread; performEdit / restartComponent may come from any thread: queued.
 */
#ifndef BOBI_VST3_GUI_H
#define BOBI_VST3_GUI_H
#include "native_fmt.h"

typedef void *V3P;
typedef int32_t v3_res;
enum { V3_OK = 0, V3_FALSE = 1, V3_INVALID = 2, V3_NOT_IMPL = 3, V3_NO_IFACE = -1 };
typedef uint8_t v3_tuid[16];
#define V3_UID(a, b, c, d) { (uint8_t)((a) >> 24), (uint8_t)((a) >> 16), (uint8_t)((a) >> 8), (uint8_t)(a), \
    (uint8_t)((b) >> 24), (uint8_t)((b) >> 16), (uint8_t)((b) >> 8), (uint8_t)(b), (uint8_t)((c) >> 24), (uint8_t)((c) >> 16), \
    (uint8_t)((c) >> 8), (uint8_t)(c), (uint8_t)((d) >> 24), (uint8_t)((d) >> 16), (uint8_t)((d) >> 8), (uint8_t)(d) }

static const v3_tuid V3_FUNKNOWN = V3_UID(0x00000000, 0x00000000, 0xC0000000, 0x00000046);
static const v3_tuid V3_COMPONENT = V3_UID(0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802);
static const v3_tuid V3_EDIT_CONTROLLER = V3_UID(0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E);
static const v3_tuid V3_AUDIO_PROCESSOR = V3_UID(0x42043F99, 0xB7DA453C, 0xA569E79D, 0x9AAEC33D);
static const v3_tuid V3_PARAMETER_CHANGES = V3_UID(0xA4779663, 0x0BB64A56, 0xB44384A8, 0x466FEB9D);
static const v3_tuid V3_PARAM_VALUE_QUEUE = V3_UID(0x01263A18, 0xED074F6F, 0x98C9D356, 0x4686F9BA);
static const v3_tuid V3_EVENT_LIST = V3_UID(0x3A2C4214, 0x346349FE, 0xB2C4F397, 0xB9695A44);
static const v3_tuid V3_CONNECTION_POINT = V3_UID(0x70A4156F, 0x6E6E4026, 0x989148BF, 0xAA60D8D1);
static const v3_tuid V3_HOST_APPLICATION = V3_UID(0x58E595CC, 0xDB2D4969, 0x8B6AAF8C, 0x36A664E5);
static const v3_tuid V3_COMPONENT_HANDLER = V3_UID(0x93A0BEA3, 0x0BD045DB, 0x8E890B0C, 0xC1E46AC6);
static const v3_tuid V3_BSTREAM = V3_UID(0xC3BF6EA2, 0x30994752, 0x9B6BF990, 0x1EE33E9B);
static const v3_tuid V3_MESSAGE = V3_UID(0x936F033B, 0xC6C047DB, 0xBB0882F8, 0x13C1E613);
static const v3_tuid V3_ATTRIBUTE_LIST = V3_UID(0x1E5F0AEB, 0xCC7F4533, 0xA2544011, 0x38AD5EE4);
static const v3_tuid V3_PLUG_VIEW = V3_UID(0x5BC32507, 0xD06049EA, 0xA6151B52, 0x2B755B29);
static const v3_tuid V3_PLUG_FRAME = V3_UID(0x367FAF01, 0xAFA94693, 0x8D4DA2A0, 0xED0882A3);
static const v3_tuid V3_RUN_LOOP = V3_UID(0x18C35366, 0x97764F1A, 0x9C5B8385, 0x7A871389);

#define V3_PLATFORM_X11 "X11EmbedWindowID"
#define V3_AUDIO_MODULE_CLASS "Audio Module Class"
#define V3_PF_PROGRAM_CHANGE (1 << 15)
#define V3_PF_BYPASS (1 << 16)
#define V3_RESTART_PARAM_VALUES (1 << 2)

static int v3_same(const uint8_t *a, const v3_tuid b) { return a && !memcmp(a, b, 16); }

/* ---- plugin-side tables */
typedef struct {
    v3_res (*query_interface)(V3P, const uint8_t *, V3P *);
    uint32_t (*add_ref)(V3P);
    uint32_t (*release)(V3P);
} V3Unk;
typedef struct { uint8_t cid[16]; int32_t cardinality; char category[32]; char name[64]; } V3ClassInfo;
typedef struct {
    V3Unk u;
    v3_res (*get_factory_info)(V3P, void *);
    int32_t (*count_classes)(V3P);
    v3_res (*get_class_info)(V3P, int32_t, V3ClassInfo *);
    v3_res (*create_instance)(V3P, const uint8_t *, const uint8_t *, V3P *);
} V3Factory;
typedef struct {
    V3Unk u;
    v3_res (*initialize)(V3P, V3P);
    v3_res (*terminate)(V3P);
    v3_res (*get_controller_class_id)(V3P, uint8_t *);
    v3_res (*set_io_mode)(V3P, int32_t);
    int32_t (*get_bus_count)(V3P, int32_t, int32_t);
    v3_res (*get_bus_info)(V3P, int32_t, int32_t, int32_t, void *);
    v3_res (*get_routing_info)(V3P, V3P, V3P);
    v3_res (*activate_bus)(V3P, int32_t, int32_t, int32_t, uint8_t);
    v3_res (*set_active)(V3P, uint8_t);
    v3_res (*set_state)(V3P, V3P);
    v3_res (*get_state)(V3P, V3P);
} V3Component;
typedef struct {
    uint32_t id;
    uint16_t title[128], short_title[128], units[128];
    int32_t step_count;
    double default_normalized_value;
    int32_t unit_id;
    int32_t flags;
} V3ParamInfo;
typedef struct {
    V3Unk u;
    v3_res (*initialize)(V3P, V3P);
    v3_res (*terminate)(V3P);
    v3_res (*set_component_state)(V3P, V3P);
    v3_res (*set_state)(V3P, V3P);
    v3_res (*get_state)(V3P, V3P);
    int32_t (*get_parameter_count)(V3P);
    v3_res (*get_parameter_info)(V3P, int32_t, V3ParamInfo *);
    v3_res (*get_param_string_by_value)(V3P, uint32_t, double, uint16_t *);
    v3_res (*get_param_value_by_string)(V3P, uint32_t, const uint16_t *, double *);
    double (*normalized_param_to_plain)(V3P, uint32_t, double);
    double (*plain_param_to_normalized)(V3P, uint32_t, double);
    double (*get_param_normalized)(V3P, uint32_t);
    v3_res (*set_param_normalized)(V3P, uint32_t, double);
    v3_res (*set_component_handler)(V3P, V3P);
    V3P (*create_view)(V3P, const char *);
} V3Controller;
typedef struct {
    V3Unk u;
    v3_res (*connect)(V3P, V3P);
    v3_res (*disconnect)(V3P, V3P);
    v3_res (*notify)(V3P, V3P);
} V3ConnPoint;
typedef struct { int32_t left, top, right, bottom; } V3Rect;
typedef struct {
    V3Unk u;
    v3_res (*is_platform_type_supported)(V3P, const char *);
    v3_res (*attached)(V3P, void *, const char *);
    v3_res (*removed)(V3P);
    v3_res (*on_wheel)(V3P, float);
    v3_res (*on_key_down)(V3P, uint16_t, int16_t, int16_t);
    v3_res (*on_key_up)(V3P, uint16_t, int16_t, int16_t);
    v3_res (*get_size)(V3P, V3Rect *);
    v3_res (*on_size)(V3P, V3Rect *);
    v3_res (*on_focus)(V3P, uint8_t);
    v3_res (*set_frame)(V3P, V3P);
    v3_res (*can_resize)(V3P);
    v3_res (*check_size_constraint)(V3P, V3Rect *);
} V3View;
typedef struct { V3Unk u; void (*on_fd_is_set)(V3P, int); } V3EventHandler;
typedef struct {
    int32_t media_type, direction, channel_count;
    uint16_t name[128];
    int32_t bus_type;
    uint32_t flags;
} V3BusInfo;
typedef struct { int32_t process_mode, symbolic_sample_size, max_samples_per_block; double sample_rate; } V3Setup;
typedef struct { int32_t num_channels; uint64_t silence_flags; float **channel_buffers32; } V3AudioBuffers;
typedef struct {
    int32_t process_mode, symbolic_sample_size, num_samples, num_inputs, num_outputs;
    V3AudioBuffers *inputs, *outputs;
    V3P input_parameter_changes, output_parameter_changes, input_events, output_events;
    void *process_context;
} V3ProcessData;
typedef struct {
    V3Unk u;
    v3_res (*set_bus_arrangements)(V3P, uint64_t *, int32_t, uint64_t *, int32_t);
    v3_res (*get_bus_arrangement)(V3P, int32_t, int32_t, uint64_t *);
    v3_res (*can_process_sample_size)(V3P, int32_t);
    uint32_t (*get_latency_samples)(V3P);
    v3_res (*setup_processing)(V3P, V3Setup *);
    v3_res (*set_processing)(V3P, uint8_t);
    v3_res (*process)(V3P, V3ProcessData *);
    uint32_t (*get_tail_samples)(V3P);
} V3Processor;
typedef struct { V3Unk u; void (*on_timer)(V3P); } V3TimerHandler;

#define V3VT(obj, T) (*(const T *const *)(obj))
static V3P v3_query(V3P o, const v3_tuid iid) {
    V3P out = NULL;
    if (o && V3VT(o, V3Unk)->query_interface(o, iid, &out) == V3_OK) return out;
    return NULL;
}
static void v3_release(V3P o) { if (o) V3VT(o, V3Unk)->release(o); }

/* ---- host-side objects: a table pointer, a reference count, the ids it answers to, its data */
typedef struct V3Obj {
    const void *vt;
    int refs;
    const uint8_t *iid;
    int owned;                                  /* freed at 0 (messages, attribute lists, streams) */
    void (*drop)(struct V3Obj *);
} V3Obj;
static v3_res v3o_query(V3P t, const uint8_t *iid, V3P *out);
static uint32_t v3o_add(V3P t) { return (uint32_t)__atomic_add_fetch(&((V3Obj *)t)->refs, 1, __ATOMIC_ACQ_REL); }
static uint32_t v3o_rel(V3P t) {
    V3Obj *o = t;
    int n = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL);
    if (n <= 0 && o->owned) { if (o->drop) o->drop(o); free(o); return 0; }
    return n < 0 ? 0 : (uint32_t)n;
}
#define V3_UNK { v3o_query, v3o_add, v3o_rel }

/* -- IAttributeList / IMessage */
enum { A_INT, A_FLT, A_STR, A_BIN };
typedef struct V3Attr { char *key; int kind; int64_t i; double f; void *b; uint32_t n; struct V3Attr *next; } V3Attr;
typedef struct { V3Obj o; V3Attr *head; } V3Attrs;
static void attrs_drop(V3Obj *o) {
    for (V3Attr *a = ((V3Attrs *)o)->head, *nx; a; a = nx) { nx = a->next; free(a->key); free(a->b); free(a); }
}
static V3Attr *attr_slot(V3P t, const char *k, int create) {
    V3Attrs *l = t;
    if (!k) return NULL;
    for (V3Attr *a = l->head; a; a = a->next) if (!strcmp(a->key, k)) { if (create) { free(a->b); a->b = NULL; a->n = 0; } return a; }
    if (!create) return NULL;
    V3Attr *a = calloc(1, sizeof *a);
    if (!a || !(a->key = strdup(k))) { free(a); return NULL; }
    a->next = l->head;
    l->head = a;
    return a;
}
static v3_res a_set_int(V3P t, const char *k, int64_t v) { V3Attr *a = attr_slot(t, k, 1); if (!a) return V3_INVALID; a->kind = A_INT; a->i = v; return V3_OK; }
static v3_res a_get_int(V3P t, const char *k, int64_t *v) { V3Attr *a = attr_slot(t, k, 0); if (!a || a->kind != A_INT || !v) return V3_FALSE; *v = a->i; return V3_OK; }
static v3_res a_set_flt(V3P t, const char *k, double v) { V3Attr *a = attr_slot(t, k, 1); if (!a) return V3_INVALID; a->kind = A_FLT; a->f = v; return V3_OK; }
static v3_res a_get_flt(V3P t, const char *k, double *v) { V3Attr *a = attr_slot(t, k, 0); if (!a || a->kind != A_FLT || !v) return V3_FALSE; *v = a->f; return V3_OK; }
static v3_res a_set_str(V3P t, const char *k, const uint16_t *s) {
    if (!s) return V3_INVALID;
    uint32_t n = 0;
    while (s[n] && n < (1u << 20)) n++;
    V3Attr *a = attr_slot(t, k, 1);
    if (!a || !(a->b = malloc((n + 1) * 2))) return V3_INVALID;
    memcpy(a->b, s, n * 2);
    ((uint16_t *)a->b)[n] = 0;
    a->kind = A_STR; a->n = n;
    return V3_OK;
}
static v3_res a_get_str(V3P t, const char *k, uint16_t *s, uint32_t bytes) {
    V3Attr *a = attr_slot(t, k, 0);
    if (!a || a->kind != A_STR || !s || bytes < 2) return V3_FALSE;
    uint32_t n = a->n < bytes / 2 - 1 ? a->n : bytes / 2 - 1;
    memcpy(s, a->b, n * 2);
    s[n] = 0;
    return V3_OK;
}
static v3_res a_set_bin(V3P t, const char *k, const void *d, uint32_t n) {
    if (!d && n) return V3_INVALID;
    V3Attr *a = attr_slot(t, k, 1);
    if (!a || (n && !(a->b = malloc(n)))) return V3_INVALID;
    if (n) memcpy(a->b, d, n);
    a->kind = A_BIN; a->n = n;
    return V3_OK;
}
static v3_res a_get_bin(V3P t, const char *k, const void **d, uint32_t *n) {
    V3Attr *a = attr_slot(t, k, 0);
    if (!a || a->kind != A_BIN || !d || !n) return V3_FALSE;
    *d = a->b; *n = a->n;
    return V3_OK;
}
static const struct {
    V3Unk u;
    v3_res (*si)(V3P, const char *, int64_t); v3_res (*gi)(V3P, const char *, int64_t *);
    v3_res (*sf)(V3P, const char *, double); v3_res (*gf)(V3P, const char *, double *);
    v3_res (*ss)(V3P, const char *, const uint16_t *); v3_res (*gs)(V3P, const char *, uint16_t *, uint32_t);
    v3_res (*sb)(V3P, const char *, const void *, uint32_t); v3_res (*gb)(V3P, const char *, const void **, uint32_t *);
} V3_ATTRS_VT = { V3_UNK, a_set_int, a_get_int, a_set_flt, a_get_flt, a_set_str, a_get_str, a_set_bin, a_get_bin };
static V3P v3_new_attrs(void) {
    V3Attrs *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->o = (V3Obj){ &V3_ATTRS_VT, 1, V3_ATTRIBUTE_LIST, 1, attrs_drop };
    return a;
}
typedef struct { V3Obj o; char id[128]; V3P attrs; } V3Msg;
static void msg_drop(V3Obj *o) { v3_release(((V3Msg *)o)->attrs); }
static const char *m_get_id(V3P t) { return ((V3Msg *)t)->id; }
static void m_set_id(V3P t, const char *id) { snprintf(((V3Msg *)t)->id, sizeof ((V3Msg *)t)->id, "%s", id ? id : ""); }
static V3P m_attrs(V3P t) { return ((V3Msg *)t)->attrs; }   /* not add-ref'd: the message owns it (SDK HostMessage) */
static const struct { V3Unk u; const char *(*g)(V3P); void (*s)(V3P, const char *); V3P (*a)(V3P); } V3_MSG_VT =
    { V3_UNK, m_get_id, m_set_id, m_attrs };
static V3P v3_new_msg(void) {
    V3Msg *m = calloc(1, sizeof *m);
    if (!m || !(m->attrs = v3_new_attrs())) { free(m); return NULL; }
    m->o = (V3Obj){ &V3_MSG_VT, 1, V3_MESSAGE, 1, msg_drop };
    return m;
}

/* -- IBStream (memory) */
typedef struct { V3Obj o; uint8_t *d; int64_t n, cap, pos; } V3Mem;
static void mem_drop(V3Obj *o) { free(((V3Mem *)o)->d); }
static v3_res s_read(V3P t, V3P buf, int32_t n, int32_t *got) {
    V3Mem *m = t;
    if (!buf || n < 0) return V3_INVALID;
    int64_t k = m->n - m->pos;
    if (k > n) k = n;
    if (k < 0) k = 0;
    memcpy(buf, m->d + m->pos, (size_t)k);
    m->pos += k;
    if (got) *got = (int32_t)k;
    return k == 0 && n > 0 ? V3_FALSE : V3_OK;
}
static v3_res s_write(V3P t, const void *buf, int32_t n, int32_t *put) {
    V3Mem *m = t;
    if (!buf || n < 0 || m->pos + n > NF_STATE_MAX) return V3_INVALID;
    if (m->pos + n > m->cap) {
        int64_t c = (m->pos + n) * 2;
        uint8_t *d = realloc(m->d, (size_t)c);
        if (!d) return V3_INVALID;
        m->d = d; m->cap = c;
    }
    memcpy(m->d + m->pos, buf, (size_t)n);
    m->pos += n;
    if (m->pos > m->n) m->n = m->pos;
    if (put) *put = n;
    return V3_OK;
}
static v3_res s_seek(V3P t, int64_t pos, int32_t mode, int64_t *res) {
    V3Mem *m = t;
    int64_t b = mode == 0 ? 0 : mode == 1 ? m->pos : mode == 2 ? m->n : -1;
    if (b < 0 || b + pos < 0 || b + pos > NF_STATE_MAX) return V3_INVALID;
    m->pos = b + pos;
    if (res) *res = m->pos;
    return V3_OK;
}
static v3_res s_tell(V3P t, int64_t *pos) { if (!pos) return V3_INVALID; *pos = ((V3Mem *)t)->pos; return V3_OK; }
static const struct {
    V3Unk u;
    v3_res (*r)(V3P, V3P, int32_t, int32_t *); v3_res (*w)(V3P, const void *, int32_t, int32_t *);
    v3_res (*s)(V3P, int64_t, int32_t, int64_t *); v3_res (*t)(V3P, int64_t *);
} V3_STREAM_VT = { V3_UNK, s_read, s_write, s_seek, s_tell };
/* a stream holding a copy of data (refs 1: released by the caller; a plugin that keeps it keeps it alive) */
static V3Mem *v3_new_stream(const uint8_t *data, long n) {
    V3Mem *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->o = (V3Obj){ &V3_STREAM_VT, 1, V3_BSTREAM, 1, mem_drop };
    if (n > 0) {
        if (!(m->d = malloc((size_t)n))) { free(m); return NULL; }
        memcpy(m->d, data, (size_t)n);
        m->n = m->cap = n;
    }
    return m;
}

/* -- IHostApplication */
static v3_res h_get_name(V3P t, uint16_t *name) {
    (void)t;
    const char *s = "Bobi.Studio native interface";
    if (!name) return V3_INVALID;
    int i = 0;
    for (; s[i] && i < 127; i++) name[i] = (uint16_t)s[i];
    name[i] = 0;
    return V3_OK;
}
static v3_res h_create(V3P t, const uint8_t *cid, const uint8_t *iid, V3P *out) {
    (void)t;
    if (!out) return V3_INVALID;
    *out = NULL;
    if (v3_same(cid, V3_MESSAGE) && (v3_same(iid, V3_MESSAGE) || v3_same(iid, V3_FUNKNOWN))) *out = v3_new_msg();
    else if (v3_same(cid, V3_ATTRIBUTE_LIST) && (v3_same(iid, V3_ATTRIBUTE_LIST) || v3_same(iid, V3_FUNKNOWN))) *out = v3_new_attrs();
    return *out ? V3_OK : V3_FALSE;
}
static const struct { V3Unk u; v3_res (*n)(V3P, uint16_t *); v3_res (*c)(V3P, const uint8_t *, const uint8_t *, V3P *); }
    V3_HOST_VT = { V3_UNK, h_get_name, h_create };
static V3Obj g_v3_host = { &V3_HOST_VT, 1, V3_HOST_APPLICATION, 0, NULL };

/* -- IComponentHandler: edits queued (any thread), drained by the main loop */
#define V3_EDITS_MAX 4096
static struct { uint32_t id; double x; } g_v3_edits[V3_EDITS_MAX];
static int g_v3_nedits;
static unsigned long g_v3_edits_lost, g_v3_begins, g_v3_ends;
static int g_v3_restart;
static pthread_mutex_t g_v3_lock = PTHREAD_MUTEX_INITIALIZER;
static v3_res ch_begin(V3P t, uint32_t id) { (void)t; (void)id; __atomic_add_fetch(&g_v3_begins, 1, __ATOMIC_RELAXED); return V3_OK; }
static v3_res ch_perform(V3P t, uint32_t id, double x) {
    (void)t;
    pthread_mutex_lock(&g_v3_lock);
    if (g_v3_nedits < V3_EDITS_MAX) { g_v3_edits[g_v3_nedits].id = id; g_v3_edits[g_v3_nedits].x = x; g_v3_nedits++; }
    else g_v3_edits_lost++;
    pthread_mutex_unlock(&g_v3_lock);
    return V3_OK;
}
static v3_res ch_end(V3P t, uint32_t id) { (void)t; (void)id; __atomic_add_fetch(&g_v3_ends, 1, __ATOMIC_RELAXED); return V3_OK; }
static v3_res ch_restart(V3P t, int32_t flags) { (void)t; __atomic_or_fetch(&g_v3_restart, flags, __ATOMIC_ACQ_REL); return V3_OK; }
static const struct { V3Unk u; v3_res (*b)(V3P, uint32_t); v3_res (*p)(V3P, uint32_t, double); v3_res (*e)(V3P, uint32_t);
                      v3_res (*r)(V3P, int32_t); } V3_HANDLER_VT = { V3_UNK, ch_begin, ch_perform, ch_end, ch_restart };
static V3Obj g_v3_handler = { &V3_HANDLER_VT, 1, V3_COMPONENT_HANDLER, 0, NULL };

/* -- Linux::IRunLoop */
static void rl_fd_cb(void *ctx, int fd, int revents) { (void)revents; V3VT(ctx, V3EventHandler)->on_fd_is_set(ctx, fd); }
static void rl_timer_cb(void *ctx, uint32_t id) { (void)id; V3VT(ctx, V3TimerHandler)->on_timer(ctx); }
static v3_res rl_reg_fd(V3P t, V3P handler, int fd) {
    (void)t;
    return handler && fd >= 0 && nf_fd_add(fd, POLLIN, rl_fd_cb, handler, handler) ? V3_OK : V3_INVALID;
}
static v3_res rl_unreg_fd(V3P t, V3P handler) { (void)t; return nf_fd_del(-1, handler) ? V3_OK : V3_INVALID; }
static v3_res rl_reg_timer(V3P t, V3P handler, uint64_t ms) {
    (void)t;
    return handler && nf_timer_add((double)ms / 1000.0, rl_timer_cb, handler, handler) ? V3_OK : V3_INVALID;
}
static v3_res rl_unreg_timer(V3P t, V3P handler) { (void)t; return nf_timer_del(0, handler) ? V3_OK : V3_INVALID; }
static const struct { V3Unk u; v3_res (*rf)(V3P, V3P, int); v3_res (*uf)(V3P, V3P); v3_res (*rt)(V3P, V3P, uint64_t);
                      v3_res (*ut)(V3P, V3P); } V3_RUNLOOP_VT = { V3_UNK, rl_reg_fd, rl_unreg_fd, rl_reg_timer, rl_unreg_timer };
static V3Obj g_v3_runloop = { &V3_RUNLOOP_VT, 1, V3_RUN_LOOP, 0, NULL };

/* -- IPlugFrame (answers IRunLoop too: JUCE and DPF ask the frame for it) */
static NFmt *g_v3_fmt;
static V3P g_v3_view;
static int g_v3_in_resize;
static unsigned long g_v3_resizes;
static v3_res fr_resize(V3P t, V3P view, V3Rect *r) {
    (void)t;
    if (!r || !view) return V3_INVALID;
    int w = r->right - r->left, h = r->bottom - r->top;
    if (w < 1 || h < 1 || w > 4096 || h > 4096) return V3_INVALID;
    g_v3_resizes++;
    nf_requested(g_v3_fmt, w, h);
    if (!g_v3_in_resize) {                       /* the SDK's host contract: onSize after the frame resized */
        g_v3_in_resize = 1;
        V3Rect rr = { 0, 0, w, h };
        V3VT(view, V3View)->on_size(view, &rr);
        g_v3_in_resize = 0;
    }
    return V3_OK;
}
static const struct { V3Unk u; v3_res (*r)(V3P, V3P, V3Rect *); } V3_FRAME_VT = { V3_UNK, fr_resize };
static V3Obj g_v3_frame = { &V3_FRAME_VT, 1, V3_PLUG_FRAME, 0, NULL };

static v3_res v3o_query(V3P t, const uint8_t *iid, V3P *out) {
    V3Obj *o = t;
    if (!out) return V3_INVALID;
    *out = NULL;
    if (v3_same(iid, V3_FUNKNOWN) || v3_same(iid, o->iid)) { v3o_add(t); *out = t; return V3_OK; }
    if (o == &g_v3_frame && v3_same(iid, V3_RUN_LOOP)) { v3o_add(&g_v3_runloop); *out = &g_v3_runloop; return V3_OK; }
    return V3_NO_IFACE;
}

/* -- IParameterChanges / IParamValueQueue (static, one point per parameter and block) and an empty IEventList */
#define V3_QUEUES 1024
typedef struct { V3Obj o; uint32_t id; int n; int32_t off; double v; } V3Queue;
typedef struct { V3Obj o; V3Queue *q; int n, cap; } V3Changes;
static uint32_t q_id(V3P t) { return ((V3Queue *)t)->id; }
static int32_t q_count(V3P t) { return ((V3Queue *)t)->n; }
static v3_res q_get(V3P t, int32_t i, int32_t *off, double *v) {
    V3Queue *q = t;
    if (i != 0 || q->n < 1 || !off || !v) return V3_INVALID;
    *off = q->off; *v = q->v;
    return V3_OK;
}
static v3_res q_add(V3P t, int32_t off, double v, int32_t *idx) {   /* the last value of the block is what counts */
    V3Queue *q = t;
    q->off = off; q->v = v; q->n = 1;
    if (idx) *idx = 0;
    return V3_OK;
}
static const struct { V3Unk u; uint32_t (*i)(V3P); int32_t (*c)(V3P); v3_res (*g)(V3P, int32_t, int32_t *, double *);
                      v3_res (*a)(V3P, int32_t, double, int32_t *); } V3_QUEUE_VT = { V3_UNK, q_id, q_count, q_get, q_add };
static int32_t c_count(V3P t) { return ((V3Changes *)t)->n; }
static V3P c_data(V3P t, int32_t i) { V3Changes *c = t; return i >= 0 && i < c->n ? &c->q[i] : NULL; }
static V3P c_add(V3P t, const uint32_t *id, int32_t *idx) {
    V3Changes *c = t;
    if (!id) return NULL;
    for (int i = 0; i < c->n; i++) if (c->q[i].id == *id) { if (idx) *idx = i; return &c->q[i]; }
    if (c->n >= c->cap) return NULL;
    V3Queue *q = &c->q[c->n];
    q->o = (V3Obj){ &V3_QUEUE_VT, 1, V3_PARAM_VALUE_QUEUE, 0, NULL };
    q->id = *id; q->n = 0;
    if (idx) *idx = c->n;
    c->n++;
    return q;
}
static const struct { V3Unk u; int32_t (*c)(V3P); V3P (*d)(V3P, int32_t); V3P (*a)(V3P, const uint32_t *, int32_t *); }
    V3_CHANGES_VT = { V3_UNK, c_count, c_data, c_add };
static V3Queue g_v3_qin[V3_QUEUES], g_v3_qout[V3_QUEUES];
static V3Changes g_v3_in = { { &V3_CHANGES_VT, 1, V3_PARAMETER_CHANGES, 0, NULL }, g_v3_qin, 0, V3_QUEUES };
static V3Changes g_v3_outc = { { &V3_CHANGES_VT, 1, V3_PARAMETER_CHANGES, 0, NULL }, g_v3_qout, 0, V3_QUEUES };
static int32_t e_count(V3P t) { (void)t; return 0; }
static v3_res e_get(V3P t, int32_t i, void *e) { (void)t; (void)i; (void)e; return V3_INVALID; }
static v3_res e_add(V3P t, void *e) { (void)t; (void)e; return V3_OK; }
static const struct { V3Unk u; int32_t (*c)(V3P); v3_res (*g)(V3P, int32_t, void *); v3_res (*a)(V3P, void *); }
    V3_EVENTS_VT = { V3_UNK, e_count, e_get, e_add };
static V3Obj g_v3_events = { &V3_EVENTS_VT, 1, V3_EVENT_LIST, 0, NULL };

/* ---- module (one per process: a run shows one plugin) */
static V3P v3_factory(const char *bundle, char *err, size_t en) {
    struct stat st;
    char so[1400];
    if (stat(bundle, &st)) { snprintf(err, en, "not found"); return NULL; }
    if (S_ISREG(st.st_mode)) snprintf(so, sizeof so, "%s", bundle);
    else {
        const char *base = strrchr(bundle, '/');
        base = base ? base + 1 : bundle;
        char stem[256];
        snprintf(stem, sizeof stem, "%s", base);
        char *dot = strstr(stem, ".vst3");
        if (dot) *dot = 0;
        snprintf(so, sizeof so, "%s/Contents/x86_64-linux/%s.so", bundle, stem);
        if (stat(so, &st)) {                    /* else the first .so of the folder */
            char dir[1300];
            snprintf(dir, sizeof dir, "%s/Contents/x86_64-linux", bundle);
            DIR *d = opendir(dir);
            struct dirent *e;
            so[0] = 0;
            while (d && (e = readdir(d)))
                if (strlen(e->d_name) > 3 && !strcmp(e->d_name + strlen(e->d_name) - 3, ".so") && (!so[0] || strcmp(e->d_name, so) < 0))
                    snprintf(so, sizeof so, "%s/%s", dir, e->d_name);
            if (d) closedir(d);
            if (!so[0]) { snprintf(err, en, "no x86_64-linux binary"); return NULL; }
        }
    }
    void *h = g_nh->dl_open(so);
    if (!h) { snprintf(err, en, "cannot load %s: %s", so, dlerror()); return NULL; }
    int (*entry)(void *) = (int (*)(void *))g_nh->dl_sym(h, "ModuleEntry");
    if (entry && !entry(h)) { snprintf(err, en, "ModuleEntry refused"); return NULL; }
    V3P (*gf)(void) = (V3P(*)(void))g_nh->dl_sym(h, "GetPluginFactory");
    V3P f = gf ? gf() : NULL;
    if (!f) snprintf(err, en, "no plugin factory");
    return f;
}

typedef struct {
    NFmt f;
    V3P comp, ctrl, cp_comp, cp_ctrl, view, proc;
    int separate, active;
    double t_block;
} V3Gui;

/* ---- the silent block (see the head of this file) */
#define V3_FRAMES 32
#define V3_PROCESS_HZ 50.0
#define V3_BUSES 8
#define V3_CH 16
static float g_v3_zero[V3_CH][V3_FRAMES], g_v3_sink[V3_BUSES][V3_CH][V3_FRAMES];
static float *g_v3_inp[V3_CH], *g_v3_outp[V3_BUSES][V3_CH];
static V3AudioBuffers g_v3_ib[V3_BUSES], g_v3_ob[V3_BUSES];
static int g_v3_nib, g_v3_nob;
static unsigned long g_v3_blocks, g_v3_block_errors;

static int v3_buses(V3P comp, int dir, V3AudioBuffers *b) {
    const V3Component *c = V3VT(comp, V3Component);
    int32_t n = c->get_bus_count(comp, 0 /* audio */, dir);
    if (n < 0) n = 0;
    if (n > V3_BUSES) n = V3_BUSES;
    for (int32_t i = 0; i < n; i++) {
        V3BusInfo bi;
        memset(&bi, 0, sizeof bi);
        int32_t ch = c->get_bus_info(comp, 0, dir, i, &bi) == V3_OK ? bi.channel_count : 0;
        if (ch < 0) ch = 0;
        if (ch > V3_CH) ch = V3_CH;
        b[i].num_channels = ch;
        b[i].silence_flags = 0;
        b[i].channel_buffers32 = dir == 0 ? g_v3_inp : g_v3_outp[i];
        c->activate_bus(comp, 0, dir, i, 1);
    }
    return n;
}
/* the console's arrangement (vst3.rs make): stereo main buses asked, what the plugin keeps otherwise, then
 * setupProcessing — BEFORE the state is given, as the console does (vst3.rs: make, then restore_state, then activate).
 * LSP 1.2.35 applies a restored state at once and divides by its sample rate: given the state before setupProcessing,
 * GOTT Compressor Stereo died of SIGFPE (dell-1, 2026-10-18; without a state it opened). 1 set up, 0 not. */
static int v3_setup(V3Gui *g) {
    g->proc = v3_query(g->comp, V3_AUDIO_PROCESSOR);
    if (!g->proc) return 0;
    for (int c = 0; c < V3_CH; c++) {
        g_v3_inp[c] = g_v3_zero[c];
        for (int b = 0; b < V3_BUSES; b++) g_v3_outp[b][c] = g_v3_sink[b][c];
    }
    const V3Processor *pr = V3VT(g->proc, V3Processor);
    const V3Component *c = V3VT(g->comp, V3Component);
    int32_t ni = c->get_bus_count(g->comp, 0, 0), no = c->get_bus_count(g->comp, 0, 1);
    if (ni > V3_BUSES) ni = V3_BUSES;
    if (no > V3_BUSES) no = V3_BUSES;
    uint64_t ia[V3_BUSES] = {0}, oa[V3_BUSES] = {0};
    for (int i = 0; i < ni; i++) pr->get_bus_arrangement(g->proc, 0, i, &ia[i]);
    for (int i = 0; i < no; i++) pr->get_bus_arrangement(g->proc, 1, i, &oa[i]);
    if (ni > 0) ia[0] = 3;
    if (no > 0) oa[0] = 3;
    if (pr->set_bus_arrangements(g->proc, ia, ni > 0 ? ni : 0, oa, no > 0 ? no : 0) != V3_OK && ni > 0 && no > 0) {
        ia[0] = oa[0] = 1ull << 19;              /* mono */
        pr->set_bus_arrangements(g->proc, ia, ni, oa, no);
    }
    g_v3_nib = v3_buses(g->comp, 0, g_v3_ib);
    g_v3_nob = v3_buses(g->comp, 1, g_v3_ob);
    V3Setup su = { 0 /* realtime */, 0 /* 32-bit */, V3_FRAMES, 48000.0 };
    return pr->setup_processing(g->proc, &su) == V3_OK;
}
/* then active (vst3.rs activate), once the editor is attached; 0 when not set up or refused */
static int v3_activate(V3Gui *g, int set_up) {
    if (!set_up || !g->proc || V3VT(g->comp, V3Component)->set_active(g->comp, 1) != V3_OK) return 0;
    V3VT(g->proc, V3Processor)->set_processing(g->proc, 1);
    return 1;
}
static void v3_deactivate(V3Gui *g) {
    if (g->active) {
        V3VT(g->proc, V3Processor)->set_processing(g->proc, 0);
        V3VT(g->comp, V3Component)->set_active(g->comp, 0);
        g->active = 0;
    }
    v3_release(g->proc);
    g->proc = NULL;
}
/* one silent block: the console values queued since the last one go to the processor */
static void v3_block(V3Gui *g) {
    memset(g_v3_zero, 0, sizeof g_v3_zero);
    g_v3_outc.n = 0;
    V3ProcessData pd = { 0, 0, V3_FRAMES, g_v3_nib, g_v3_nob, g_v3_ib, g_v3_ob, &g_v3_in, &g_v3_outc, &g_v3_events,
                         &g_v3_events, NULL };
    if (V3VT(g->proc, V3Processor)->process(g->proc, &pd) != V3_OK) g_v3_block_errors++;
    g_v3_blocks++;
    g_v3_in.n = 0;
}

static double v3_to_console(V3Gui *g, NParam *p, double x) {
    const V3Controller *e = V3VT(g->ctrl, V3Controller);
    if (p->steps > 0) return (double)lround(x * p->steps);
    return (double)(float)e->normalized_param_to_plain(g->ctrl, p->id, x);
}
static double v3_from_console(V3Gui *g, NParam *p, double v) {
    const V3Controller *e = V3VT(g->ctrl, V3Controller);
    double x = p->steps > 0 ? v / p->steps : e->plain_param_to_normalized(g->ctrl, p->id, v);
    return x < 0 ? 0 : x > 1 ? 1 : x;
}
static void v3_apply(NFmt *f, NParam *p, double v) {
    V3Gui *g = (V3Gui *)f;
    double x = v3_from_console(g, p, v);
    V3VT(g->ctrl, V3Controller)->set_param_normalized(g->ctrl, p->id, x);
    if (g->active) {                              /* and the processor, at the next block (as a VST3 host does) */
        int32_t i;
        V3P q = c_add(&g_v3_in, &p->id, &i);
        if (q) q_add(q, 0, x, &i);
    }
}
static void v3_batch_end(NFmt *f) {
    V3Gui *g = (V3Gui *)f;
    if (g->active && g_v3_in.n) { v3_block(g); g->t_block = g_nh->now(); }
}
static int v3_current(NFmt *f, NParam *p, double *v) {
    V3Gui *g = (V3Gui *)f;
    double x = V3VT(g->ctrl, V3Controller)->get_param_normalized(g->ctrl, p->id);
    if (!isfinite(x)) return 0;
    *v = v3_to_console(g, p, x);
    return 1;
}
static void v3_idle(NFmt *f) {
    V3Gui *g = (V3Gui *)f;
    static struct { uint32_t id; double x; } got[V3_EDITS_MAX];
    pthread_mutex_lock(&g_v3_lock);
    int n = g_v3_nedits;
    memcpy(got, g_v3_edits, (size_t)n * sizeof got[0]);
    g_v3_nedits = 0;
    pthread_mutex_unlock(&g_v3_lock);
    for (int i = 0; i < n; i++) {
        NParam *p = nf_by_id(got[i].id);
        if (p && isfinite(got[i].x)) nf_edit(p, v3_to_console(g, p, got[i].x < 0 ? 0 : got[i].x > 1 ? 1 : got[i].x));
        else g_nr.refused++;
    }
    int fl = __atomic_exchange_n(&g_v3_restart, 0, __ATOMIC_ACQ_REL);
    if (fl & V3_RESTART_PARAM_VALUES) nf_rescan(f);
    double now = g_nh->now();
    if (g->active && now - g->t_block >= 1.0 / V3_PROCESS_HZ) { g->t_block = now; v3_block(g); }
}

/* Our parameters: the console's mapping (vst3.rs make / read_params), recomputed with this instance's controller. */
static void v3_params(V3Gui *g) {
    const V3Controller *e = V3VT(g->ctrl, V3Controller);
    int32_t n = e->get_parameter_count(g->ctrl);
    if (n < 0) n = 0;
    if (n > 8192) n = 8192;
    for (int32_t i = 0; i < n; i++) {
        V3ParamInfo pi;
        memset(&pi, 0, sizeof pi);
        if (e->get_parameter_info(g->ctrl, i, &pi) != V3_OK || (pi.flags & (V3_PF_BYPASS | V3_PF_PROGRAM_CHANGE))) continue;
        double lo = e->normalized_param_to_plain(g->ctrl, pi.id, 0.0), hi = e->normalized_param_to_plain(g->ctrl, pi.id, 1.0);
        int steps = 0;
        if (pi.step_count > 0) {
            int integral = floor(lo) == lo && floor(hi) == hi && fabs(hi - lo) == (double)pi.step_count;
            if (!integral) steps = pi.step_count;
        }
        if (steps) nf_add(pi.id, steps, 0.0, (double)steps);
        else nf_add(pi.id, 0, (double)(float)lo, (double)(float)hi);
    }
}

/* Component + controller of class `cid`, initialised and connected, as the console does (vst3.rs instantiate). */
static int v3_instance(V3Gui *g, V3P factory, const uint8_t *cid, char *err, size_t en) {
    const V3Factory *f = V3VT(factory, V3Factory);
    if (f->create_instance(factory, cid, V3_COMPONENT, &g->comp) != V3_OK || !g->comp) { snprintf(err, en, "class not in the bundle"); return -1; }
    const V3Component *c = V3VT(g->comp, V3Component);
    if (c->initialize(g->comp, &g_v3_host) != V3_OK) { snprintf(err, en, "component refused initialize"); return -1; }
    g->ctrl = v3_query(g->comp, V3_EDIT_CONTROLLER);
    if (!g->ctrl) {
        uint8_t ccid[16] = {0}, zero[16] = {0};
        V3P x = NULL;
        if (c->get_controller_class_id(g->comp, ccid) == V3_OK && memcmp(ccid, zero, 16)
            && f->create_instance(factory, ccid, V3_EDIT_CONTROLLER, &x) == V3_OK && x) {
            if (V3VT(x, V3Controller)->initialize(x, &g_v3_host) == V3_OK) { g->ctrl = x; g->separate = 1; }
            else v3_release(x);
        }
    }
    if (!g->ctrl) { snprintf(err, en, "no edit controller"); return -1; }
    if (g->separate) {
        g->cp_comp = v3_query(g->comp, V3_CONNECTION_POINT);
        g->cp_ctrl = v3_query(g->ctrl, V3_CONNECTION_POINT);
        if (g->cp_comp && g->cp_ctrl) {
            V3VT(g->cp_comp, V3ConnPoint)->connect(g->cp_comp, g->cp_ctrl);
            V3VT(g->cp_ctrl, V3ConnPoint)->connect(g->cp_ctrl, g->cp_comp);
        }
    }
    V3VT(g->ctrl, V3Controller)->set_component_handler(g->ctrl, &g_v3_handler);
    return 0;
}

/* Rule 1: the console's state (component, controller) — `vst3.rs restore_state`, minus the `values` section, which is
 * the preamble's job. 1 restored, 0 not (no state, or refused). */
static int v3_restore(V3Gui *g) {
    const uint8_t *cs, *es;
    long cn, enn;
    if (!nf_section(g_nr.state, g_nr.state_len, "bobistudio-vst3-state-1", "component", &cs, &cn)) return 0;
    V3Mem *s = v3_new_stream(cs, cn);
    if (!s) return 0;
    v3_res r = V3VT(g->comp, V3Component)->set_state(g->comp, s);
    v3_release(s);
    if (r != V3_OK) { fprintf(stderr, "bobi_ui_host: component refused the console's state (%d)\n", r); return 0; }
    if ((s = v3_new_stream(cs, cn))) {
        V3VT(g->ctrl, V3Controller)->set_component_state(g->ctrl, s);
        v3_release(s);
    }
    if (g->separate && nf_section(g_nr.state, g_nr.state_len, "bobistudio-vst3-state-1", "controller", &es, &enn) && enn > 0
        && (s = v3_new_stream(es, enn))) {
        V3VT(g->ctrl, V3Controller)->set_state(g->ctrl, s);
        v3_release(s);
    }
    return 1;
}

static void v3_teardown(V3Gui *g) {
    v3_deactivate(g);
    if (g->view) {
        V3VT(g->view, V3View)->removed(g->view);
        V3VT(g->view, V3View)->set_frame(g->view, NULL);
        v3_release(g->view);
        g->view = g_v3_view = NULL;
    }
    if (g->cp_comp && g->cp_ctrl) {
        V3VT(g->cp_comp, V3ConnPoint)->disconnect(g->cp_comp, g->cp_ctrl);
        V3VT(g->cp_ctrl, V3ConnPoint)->disconnect(g->cp_ctrl, g->cp_comp);
    }
    v3_release(g->cp_comp);
    v3_release(g->cp_ctrl);
    if (g->ctrl) {
        V3VT(g->ctrl, V3Controller)->set_component_handler(g->ctrl, NULL);
        if (g->separate) V3VT(g->ctrl, V3Controller)->terminate(g->ctrl);
        v3_release(g->ctrl);
    }
    if (g->comp) {
        V3VT(g->comp, V3Component)->terminate(g->comp);
        v3_release(g->comp);
    }
}

static int v3_unhex(const char *s, uint8_t *u) {
    if (strlen(s) != 32) return 0;
    for (int i = 0; i < 16; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0;
        u[i] = (uint8_t)v;
    }
    return 1;
}

/* `run` for a vst3: URI. The preamble has been read (native_fmt.h). Returns the process exit code. */
static int v3_run(const char *uri, int in_fd) {
    char rel[1024], id[64], bundle[1400], err[512] = "";
    uint8_t cid[16];
    if (!nf_split_uri(uri, "vst3", rel, sizeof rel, id, sizeof id) || !v3_unhex(id, cid)) { nf_say("err no_plugin bad VST3 URI\n"); return 4; }
    if (!nf_locate("VST3_PATH", rel, bundle, sizeof bundle)) { nf_say("err no_plugin %s\n", uri); return 4; }
    V3P factory = v3_factory(bundle, err, sizeof err);
    if (!factory) { nf_say("err instantiate %s\n", err); return 6; }
    static V3Gui g;
    memset(&g, 0, sizeof g);
    g.f.apply = v3_apply; g.f.current = v3_current; g.f.idle = v3_idle; g.f.batch_end = v3_batch_end;
    g_v3_fmt = &g.f;
    if (v3_instance(&g, factory, cid, err, sizeof err)) { nf_say("err instantiate %s\n", err); return 6; }
    int set_up = v3_setup(&g);
    int restored = v3_restore(&g);
    __atomic_store_n(&g_v3_restart, 0, __ATOMIC_RELEASE);     /* raised by the restore itself */
    v3_params(&g);
    g.view = g_v3_view = V3VT(g.ctrl, V3Controller)->create_view(g.ctrl, "editor");
    if (!g.view) { nf_say("err no_ui %s\n", uri); v3_teardown(&g); return 4; }
    const V3View *v = V3VT(g.view, V3View);
    if (v->is_platform_type_supported(g.view, V3_PLATFORM_X11) != V3_OK) { nf_say("err no_ui %s (no X11 editor)\n", uri); v3_teardown(&g); return 4; }
    V3Rect r = {0, 0, 0, 0};
    v->set_frame(g.view, &g_v3_frame);
    if (v->get_size(g.view, &r) == V3_OK && r.right - r.left > 0 && r.bottom - r.top > 0) {
        g.f.req_w = r.right - r.left;
        g.f.req_h = r.bottom - r.top;
    }
    g.f.fixed = v->can_resize(g.view) != V3_OK;
    unsigned long win = g_nh->win_create(g.f.req_w > 0 ? g.f.req_w : 320, g.f.req_h > 0 ? g.f.req_h : 200);
    if (v->attached(g.view, (void *)(uintptr_t)win, V3_PLATFORM_X11) != V3_OK) { nf_say("err instantiate editor refused its window\n"); v3_teardown(&g); return 6; }
    g.active = v3_activate(&g, set_up);
    __atomic_store_n(&g_v3_restart, 0, __ATOMIC_RELEASE);
    if (!restored) nf_initial_values(&g.f);
    fprintf(stderr, "bobi_ui_host: VST3 %s, %s controller, state %s, %s\n", uri, g.separate ? "separate" : "single",
            restored ? "restored" : "not restored (values set)", g.active ? "active (silent blocks)" : "inactive");
    int rc = nf_loop(&g.f, in_fd);
    fprintf(stderr, "bobi_ui_host: closing: %lu blocks (%lu refused), %lu edits lost, %lu begin / %lu end, %lu resizes "
            "asked\n", g_v3_blocks, g_v3_block_errors, g_v3_edits_lost, g_v3_begins, g_v3_ends, g_v3_resizes);
    v3_teardown(&g);
    return rc;
}

/* `list-file <root> <rel>` for a .vst3 bundle: one JSON line per audio class (uri as the console writes it).
 * `display`: 1 when an X display is open in this process. Some editors are built by createView() itself and need the
 * display THERE, not at attached(): LSP (1.2.35) opens its toolkit's display in createView and returns NULL without
 * one (« [ERR] Can not open display ») — measured on dell-1 on 2026-10-18: its 128 VST3 classes all listed `no_ui` by
 * a catalog run with DISPLAY="", all usable with a display (GOTT Compressor Stereo opened at 959 x 795). So no view
 * without a display is NOT a verdict: `no_display` (the service retries), never `no_ui`. */
static int v3_list(const char *root, const char *rel, int display) {
    char bundle[1400], err[512] = "";
    snprintf(bundle, sizeof bundle, "%s/%s", root, rel);
    V3P factory = v3_factory(bundle, err, sizeof err);
    if (!factory) {
        fprintf(g_out, "{\"file\":"); nf_jstr(g_out, rel); fprintf(g_out, ",\"error\":"); nf_jstr(g_out, err); fprintf(g_out, "}\n");
        return 0;
    }
    const V3Factory *f = V3VT(factory, V3Factory);
    int32_t n = f->count_classes(factory);
    for (int32_t i = 0; i < n && i < 4096; i++) {   /* LSP 1.2.35: 396 classes (198 + 198 controllers); 256 cut 70 */
        V3ClassInfo ci;
        memset(&ci, 0, sizeof ci);
        if (f->get_class_info(factory, i, &ci) != V3_OK || strncmp(ci.category, V3_AUDIO_MODULE_CLASS, sizeof ci.category)) continue;
        char uri[1500], hex[33];
        for (int k = 0; k < 16; k++) sprintf(hex + 2 * k, "%02X", ci.cid[k]);
        snprintf(uri, sizeof uri, "vst3:%s#%s", rel, hex);
        char name[65];
        memcpy(name, ci.name, 64);
        name[64] = 0;
        static V3Gui g;
        memset(&g, 0, sizeof g);
        const char *reason = "";
        if (v3_instance(&g, factory, ci.cid, err, sizeof err)) reason = "instantiate_failed";
        else {
            V3P view = V3VT(g.ctrl, V3Controller)->create_view(g.ctrl, "editor");
            if (!view) reason = display ? "no_ui" : "no_display";
            else {
                if (V3VT(view, V3View)->is_platform_type_supported(view, V3_PLATFORM_X11) != V3_OK) reason = "no_ui";
                v3_release(view);
            }
        }
        v3_teardown(&g);
        fprintf(g_out, "{\"uri\":"); nf_jstr(g_out, uri);
        fprintf(g_out, ",\"name\":"); nf_jstr(g_out, name);
        fprintf(g_out, ",\"format\":\"vst3\",\"usable\":%s,\"reason\":", reason[0] ? "false" : "true"); nf_jstr(g_out, reason);
        fprintf(g_out, ",\"external\":false}\n");
        fflush(g_out);
    }
    return 0;
}
#endif
