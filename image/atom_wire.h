/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 BOBI SAS, France
 *
 * atom_wire.h — LV2 atoms across the console <-> interface boundary, interface side (bobi_ui_host). The console's
 * side is plugins/audio_console/src/atom_wire.py: the SAME representation and the SAME walk.
 *
 * An atom keeps its LV2 binary layout byte for byte; every URID field (atom type, object id / class, property key and
 * context, URID values, sequence unit, vector element type, literal datatype / language) is rewritten from one URID
 * space to another through URIs: src(id) -> URI, dst(URI) -> id. Between the console and the interface the ids are
 * SESSION ids, each direction with its own table sent with the first message that uses an id.
 *
 * The walk is the defensive parser of what comes from a third-party plugin (or interface): every size is checked
 * against its container, nesting is bounded, an unknown id refuses the whole message. Rewritten IN PLACE: on error the
 * buffer is garbage and must be dropped. No allocation.
 */
#ifndef BOBI_ATOM_WIRE_H
#define BOBI_ATOM_WIRE_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define AW_NS "http://lv2plug.in/ns/ext/atom#"
#define AW_MAX_DEPTH 8

enum { AW_OK = 0, AW_TRUNCATED = -1, AW_BAD_SIZE = -2, AW_TOO_DEEP = -3, AW_UNKNOWN_URID = -4, AW_UNKNOWN_URI = -5,
       AW_BAD_VECTOR = -6, AW_TOO_BIG = -7, AW_OVERFLOW = -8 };

typedef const char *(*aw_src_fn)(void *ctx, uint32_t id);     /* id -> URI, NULL when unknown */
typedef uint32_t (*aw_dst_fn)(void *ctx, const char *uri);    /* URI -> id, 0 when impossible */

typedef struct { aw_src_fn src; aw_dst_fn dst; void *ctx; } aw_maps;

enum { AW_K_RAW, AW_K_OBJECT, AW_K_PROPERTY, AW_K_SEQ, AW_K_TUPLE, AW_K_VECTOR, AW_K_URID, AW_K_LITERAL };

static inline uint32_t aw_rd(const uint8_t *b, size_t o) { uint32_t v; memcpy(&v, b + o, 4); return v; }
static inline void aw_wr(uint8_t *b, size_t o, uint32_t v) { memcpy(b + o, &v, 4); }
static inline size_t aw_pad8(size_t n) { return (n + 7) & ~(size_t)7; }

static int aw_kind(const char *u) {
    static const struct { const char *s; int k; } t[] = {
        { AW_NS "Object", AW_K_OBJECT }, { AW_NS "Blank", AW_K_OBJECT }, { AW_NS "Resource", AW_K_OBJECT },
        { AW_NS "Property", AW_K_PROPERTY }, { AW_NS "Sequence", AW_K_SEQ }, { AW_NS "Tuple", AW_K_TUPLE },
        { AW_NS "Vector", AW_K_VECTOR }, { AW_NS "URID", AW_K_URID }, { AW_NS "Literal", AW_K_LITERAL } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(u, t[i].s)) return t[i].k;
    return AW_K_RAW;
}

/* rewrites the URID at b+o (0 stays 0) */
static int aw_map(uint8_t *b, size_t o, const aw_maps *m) {
    uint32_t u = aw_rd(b, o);
    if (!u) return AW_OK;
    const char *s = m->src(m->ctx, u);
    if (!s) return AW_UNKNOWN_URID;
    uint32_t d = m->dst(m->ctx, s);
    if (!d) return AW_UNKNOWN_URI;
    aw_wr(b, o, d);
    return AW_OK;
}

#define AW_TRY(x) do { int r_ = (x); if (r_) return r_; } while (0)

static int aw_atom(uint8_t *b, size_t off, size_t end, int depth, const aw_maps *m) {
    if (depth > AW_MAX_DEPTH) return AW_TOO_DEEP;
    if (off + 8 > end) return AW_TRUNCATED;
    uint32_t size = aw_rd(b, off), ty = aw_rd(b, off + 4);
    size_t body = off + 8, bend = body + (size_t)size;
    if (bend > end || bend < body) return AW_OVERFLOW;
    int kind = AW_K_RAW;
    if (ty) {
        const char *tu = m->src(m->ctx, ty);
        if (!tu) return AW_UNKNOWN_URID;
        kind = aw_kind(tu);
    }
    AW_TRY(aw_map(b, off + 4, m));
    size_t p;
    switch (kind) {
    case AW_K_OBJECT:
        if (size < 8) return AW_TRUNCATED;
        AW_TRY(aw_map(b, body, m));
        AW_TRY(aw_map(b, body + 4, m));
        for (p = body + 8; p < bend;) {
            if (p + 16 > bend) return AW_TRUNCATED;
            AW_TRY(aw_map(b, p, m));
            AW_TRY(aw_map(b, p + 4, m));
            uint32_t vs = aw_rd(b, p + 8);
            AW_TRY(aw_atom(b, p + 8, bend, depth + 1, m));
            p += aw_pad8(16 + (size_t)vs);
        }
        break;
    case AW_K_PROPERTY:
        if (size < 16) return AW_TRUNCATED;
        AW_TRY(aw_map(b, body, m));
        AW_TRY(aw_map(b, body + 4, m));
        AW_TRY(aw_atom(b, body + 8, bend, depth + 1, m));
        break;
    case AW_K_SEQ:
        if (size < 8) return AW_TRUNCATED;
        AW_TRY(aw_map(b, body, m));
        for (p = body + 8; p < bend;) {
            if (p + 16 > bend) return AW_TRUNCATED;
            uint32_t vs = aw_rd(b, p + 8);
            AW_TRY(aw_atom(b, p + 8, bend, depth + 1, m));
            p += aw_pad8(16 + (size_t)vs);
        }
        break;
    case AW_K_TUPLE:
        for (p = body; p < bend;) {
            if (p + 8 > bend) return AW_TRUNCATED;
            uint32_t vs = aw_rd(b, p);
            AW_TRY(aw_atom(b, p, bend, depth + 1, m));
            p += aw_pad8(8 + (size_t)vs);
        }
        break;
    case AW_K_VECTOR: {
        if (size < 8) return AW_TRUNCATED;
        uint32_t cs = aw_rd(b, body), ct = aw_rd(b, body + 4);
        int ck = AW_K_RAW;
        if (ct) {
            const char *cu = m->src(m->ctx, ct);
            if (!cu) return AW_UNKNOWN_URID;
            ck = aw_kind(cu);
        }
        size_t n = size - 8;
        if ((cs == 0 && n) || (cs && n % cs)) return AW_BAD_VECTOR;
        if (ck != AW_K_RAW && ck != AW_K_URID) return AW_BAD_VECTOR;   /* plain values only */
        AW_TRY(aw_map(b, body + 4, m));
        if (ck == AW_K_URID) {
            if (cs != 4) return AW_BAD_VECTOR;
            for (p = body + 8; p < bend; p += 4) AW_TRY(aw_map(b, p, m));
        }
        break;
    }
    case AW_K_URID:
        if (size != 4) return AW_BAD_SIZE;
        AW_TRY(aw_map(b, body, m));
        break;
    case AW_K_LITERAL:
        if (size < 8) return AW_TRUNCATED;
        AW_TRY(aw_map(b, body, m));
        AW_TRY(aw_map(b, body + 4, m));
        break;
    default:
        break;                                   /* plain data */
    }
    return AW_OK;
}

/* One atom (header + body, len bytes) rewritten in place. */
static int aw_remap(uint8_t *b, size_t len, size_t max, aw_src_fn src, aw_dst_fn dst, void *ctx) {
    if (len > max) return AW_TOO_BIG;
    if (len < 8) return AW_TRUNCATED;
    if ((size_t)aw_rd(b, 0) + 8 != len) return AW_BAD_SIZE;
    aw_maps m = { src, dst, ctx };
    return aw_atom(b, 0, len, 0, &m);
}

/* ---- base64 (RFC 4648, padded), the JSON transport of the bytes */
static const char aw_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t aw_b64_encode(const uint8_t *in, size_t n, char *out) {
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        out[o++] = aw_b64[v >> 18 & 63];
        out[o++] = aw_b64[v >> 12 & 63];
        out[o++] = i + 1 < n ? aw_b64[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? aw_b64[v & 63] : '=';
    }
    out[o] = 0;
    return o;
}

/* -> bytes decoded, or -1 (bad character, bad length, more than max) */
static long aw_b64_decode(const char *in, size_t n, uint8_t *out, size_t max) {
    if (n % 4) return -1;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 4) {
        uint32_t v = 0;
        int pad = 0;
        for (int k = 0; k < 4; k++) {
            char c = in[i + k];
            const char *q = c ? strchr(aw_b64, c) : NULL;
            if (c == '=' && i + 4 == n && k >= 2) { pad++; v <<= 6; continue; }
            if (!q || pad) return -1;
            v = v << 6 | (uint32_t)(q - aw_b64);
        }
        if (o + 3 - pad > max) return -1;
        out[o++] = v >> 16 & 255;
        if (pad < 2) out[o++] = v >> 8 & 255;
        if (pad < 1) out[o++] = v & 255;
    }
    return (long)o;
}
#endif
