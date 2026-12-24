/*
 * native_fast.c -- hand-written replacements for the hottest translated
 * functions (slow CPUs: the Xbox One's Jaguar cores).
 *
 * Each one does exactly what the translated function does to guest memory,
 * in the same order and with the same float operations, but as ordinary
 * compiled C with real SSE instead of the emulated register file. The
 * translated body stays in place behind it: XBOX_NATIVE_FAST=0 turns every
 * replacement off (tools/native_hooks.py inserts the calls).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xmmintrin.h>
#include "recomp/recomp_types.h"

static int s_on = -1;

static __thread int s_nested;   /* inside a self-check: let the translated body run */
static unsigned s_checked, s_bad;

/* 1 on (default), 0 off, 2 = XBOX_NATIVE_FAST=verify: each call runs the
 * native version, keeps what it wrote, runs the translated one on the same
 * input and compares; differences are logged ([NATIVE] lines). */
static int native_on(void)
{
    if (s_on < 0) {
        const char *e = getenv("XBOX_NATIVE_FAST");
        s_on = e && e[0] == '0' ? 0 : e && e[0] == 'v' ? 2 : 1;
        fprintf(stderr, "[NATIVE] native replacements: %s\n", s_on == 2 ? "verify" : s_on ? "on" : "off");
    }
    return s_nested ? 0 : s_on;
}

static void verify_note(const char *what, int bad)
{
    s_checked++;
    if (bad && s_bad++ < 20) fprintf(stderr, "[NATIVE] MISMATCH %s (call %u)\n", what, s_checked);
    if (!(s_checked % 20000u)) fprintf(stderr, "[NATIVE] verify: %u calls, %u mismatches\n", s_checked, s_bad);
}

#define HP(va) ((uint8_t *)XBOX_PTR(va))

static inline uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void wr16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }

/*
 * 0x000FB8C0 -- shadow silhouette of one mesh part. thiscall, ret 8:
 *   ecx      the part's shadow record
 *   [esp+4]  the light vector (16 bytes)
 *   [esp+8]  the part's vertices (8-byte steps, 16 bytes read at each)
 * Marks each triangle as facing the light or not (a byte, through three
 * pointers per triangle, into the edge records), then writes the list of
 * silhouette edges and counts them in [this+0x24].
 */
void sub_000FB8C0(void);
static int fb8c0(void);

int native_000FB8C0(void)
{
    int mode = native_on();
    if (mode != 2) return mode ? fb8c0() : 0;
    {
        uint32_t regs[7], this_va = g_ecx, n, nedge, out_va, edges_va;
        uint8_t self0[16], self1[0x2C], *self = HP(this_va), *outc, *edgec;
        memcpy(regs, g_regs, sizeof regs);
        memcpy(self0, self, 16);
        fb8c0();
        memcpy(self1, self, sizeof self1);
        n = rd32(self + 0x24); nedge = rd32(self + 0x20); edges_va = rd32(self + 0x10);
        out_va = rd32(self + rd32(HP(MEM32(MEM32(0x1E3C7Cu) + 0x720u) + 0x196008u)) * 4u + 0x18);
        outc = malloc(n * 8u + 8u); edgec = malloc(nedge * 8u + 8u);
        memcpy(outc, HP(out_va), n * 8u); memcpy(edgec, HP(edges_va), nedge * 8u);
        memcpy(self, self0, 16);
        memcpy(g_regs, regs, sizeof regs);
        s_nested = 1; sub_000FB8C0(); s_nested = 0;
        verify_note("FB8C0", memcmp(self1, self, sizeof self1) || memcmp(outc, HP(out_va), n * 8u) ||
                             memcmp(edgec, HP(edges_va), nedge * 8u));
        free(outc); free(edgec);
        return 1;
    }
}

static int fb8c0(void)
{
    uint32_t this_va, light_va, verts_va, ctx, tris_va, edges_va, out_va;
    uint8_t *self, *verts, *tri, *edge, *out;
    int32_t ntri, nedge, i;
    __m128 light, zero;

    this_va  = g_ecx;
    light_va = MEM32(g_esp + 4);
    verts_va = MEM32(g_esp + 8);
    self = HP(this_va);
    ctx = MEM32(MEM32(0x1E3C7Cu) + 0x720u);

    {   /* this[0..15] = light, w = 0, scaled by the float at 0x1C093C */
        __m128 v;
        memcpy(self, HP(light_va), 16);
        wr32(self + 0xC, 0);
        v = _mm_mul_ps(_mm_loadu_ps((const float *)self), _mm_set1_ps(MEMF(0x1C093Cu)));
        _mm_storeu_ps((float *)self, v);
    }
    if (MEM32(0x1EAC68u)) {
        uint32_t a = rd32(self + 0x10), b = a + rd32(self + 0x20) * 8u;
        for (; a != b; a += 8) MEM16(a) = 0;
    }

    tris_va = rd32(self + 0x14);
    ntri = (int32_t)rd32(self + 0x28);
    light = _mm_loadu_ps((const float *)self);
    zero = _mm_setzero_ps();
    verts = HP(verts_va);
    tri = HP(tris_va);
    do {                                /* as the original: the body runs once even for a count of 0 */
        __m128 v0 = _mm_loadu_ps((const float *)(verts + (uint32_t)rd16(tri) * 8u));
        __m128 a  = _mm_sub_ps(_mm_loadu_ps((const float *)(verts + (uint32_t)rd16(tri + 2) * 8u)), v0);
        __m128 b  = _mm_sub_ps(_mm_loadu_ps((const float *)(verts + (uint32_t)rd16(tri + 4) * 8u)), v0);
        __m128 t;
        uint8_t facing;
        b = _mm_shuffle_ps(b, b, 0xC9);
        t = _mm_shuffle_ps(a, a, 0xD2);
        a = _mm_mul_ps(a, b);
        b = _mm_mul_ps(b, t);
        a = _mm_shuffle_ps(a, a, 0xC9);
        a = _mm_sub_ps(a, b);
        a = _mm_mul_ps(a, light);
        t = _mm_shuffle_ps(a, a, 0x39);
        a = _mm_add_ps(a, t);
        t = _mm_shuffle_ps(t, t, 0x39);
        a = _mm_add_ps(a, t);
        facing = (uint8_t)(((_mm_movemask_ps(_mm_cmpgt_ps(a, zero)) & 1)) - 1);
        MEM8(rd32(tri + 8)) = facing;
        MEM8(rd32(tri + 0xC)) = facing;
        MEM8(rd32(tri + 0x10)) = facing;
        tri += 0x14;
    } while (--ntri > 0);

    edges_va = rd32(self + 0x10);
    wr32(self + 0x24, 0);
    out_va = rd32(self + rd32(HP(ctx + 0x196008u)) * 4u + 0x18);
    nedge = (int32_t)rd32(self + 0x20);
    if (nedge > 0) {
        uint32_t n = 0;
        edge = HP(edges_va);
        out = HP(out_va);
        if (MEM32(0x1EAC60u)) {
            for (i = 0; i < nedge; i++, edge += 8) {
                uint16_t d = (uint16_t)(rd16(edge + 4) >> 3), c = (uint16_t)(rd16(edge + 2) >> 3);
                wr16(out + 2, d); wr16(out, c);
                wr16(out + 4, (uint16_t)(d + 1)); wr16(out + 6, (uint16_t)(c + 1));
                out += 8;
                wr32(self + 0x24, ++n);
            }
        } else {
            for (i = 0; i < nedge; i++, edge += 8) {
                uint32_t k = ((uint32_t)rd16(edge) + 1u) & 0x300u;
                uint16_t c, d;
                if (!k) continue;
                k >>= 9;
                c = (uint16_t)(rd16(edge + k * 2 + 2) >> 3);
                d = (uint16_t)(rd16(edge + k * 2 + 4) >> 3);
                wr16(out + 2, d); wr16(out, c);
                wr16(out + 4, (uint16_t)(d + 1)); wr16(out + 6, (uint16_t)(c + 1));
                out += 8;
                wr32(self + 0x24, ++n);
            }
        }
    }
    g_esp += 12;                        /* ret 8 */
    return 1;
}

/*
 * 0x001033D0, the loop at 0x103585..0x10364E -- transforms a part's bone
 * records: each 0x40-byte source record (two points and a direction, with
 * the address of its 4x4 matrix at +0x3C) becomes a 0x80-byte record.
 * The registers the loop leaves behind are restored by the popad that
 * follows it, so only memory matters.
 */
static __thread struct { uint8_t *copy; uint32_t dst, len; } s_chk1033;

static void loop_1033D0(uint32_t src_va, uint32_t dst_va, uint32_t end_va)
{
    const __m128 bias = _mm_loadu_ps((const float *)HP(0x1EAD40u));
    __m128 m4 = _mm_setzero_ps(), m5 = m4, m6 = m4, m7 = m4;
    uint32_t last = 0;
    uint8_t *src = HP(src_va), *dst = HP(dst_va);
    do {
        uint32_t mva = rd32(src + 0x3C);
        __m128 r, x0, x1, x2, y1, y2, y3;
        if (mva != last) {
            const float *m = (const float *)HP(mva);
            m4 = _mm_loadu_ps(m); m5 = _mm_loadu_ps(m + 4); m6 = _mm_loadu_ps(m + 8); m7 = _mm_loadu_ps(m + 12);
            last = mva;
        }
        r  = _mm_loadu_ps((const float *)src);
        y1 = _mm_loadu_ps((const float *)(src + 0x10));
        x0 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0x00), m4);
        x1 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0x55), m5);
        x2 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0xAA), m6);
        x0 = _mm_add_ps(x0, m7);
        x0 = _mm_add_ps(x0, x1);
        x0 = _mm_add_ps(x0, x2);
        r  = y1;
        y1 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0x00), m4);
        y2 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0x55), m5);
        y3 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0xAA), m6);
        y1 = _mm_add_ps(y1, y2);
        y1 = _mm_add_ps(y1, y3);
        _mm_storeu_ps((float *)dst, x0);
        _mm_storeu_ps((float *)(dst + 0x10), y1);
        _mm_storeu_ps((float *)(dst + 0x40), _mm_add_ps(x0, bias));
        _mm_storeu_ps((float *)(dst + 0x50), y1);
        r  = _mm_loadu_ps((const float *)(src + 0x20));
        x0 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0x00), m4);
        x1 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0x55), m5);
        x2 = _mm_mul_ps(_mm_shuffle_ps(r, r, 0xAA), m6);
        x0 = _mm_add_ps(x0, x1);
        x0 = _mm_add_ps(x0, x2);
        _mm_storeu_ps((float *)(dst + 0x20), x0);
        src_va += 0x40; src += 0x40; dst += 0x80;
    } while (src_va != end_va);
}

/* 1: the loop is done, jump past it. 0: run the translated loop. */
int native_1033D0_loop(uint32_t src_va, uint32_t dst_va, uint32_t end_va)
{
    int mode = native_on();
    if (!mode) return 0;
    if (s_chk1033.copy) return 0;       /* verify: the translated loop coming round again */
    loop_1033D0(src_va, dst_va, end_va);
    if (mode != 2) return 1;
    s_chk1033.len = (end_va - src_va) / 0x40u * 0x80u;
    s_chk1033.dst = dst_va;
    s_chk1033.copy = malloc(s_chk1033.len + 16u);
    memcpy(s_chk1033.copy, HP(dst_va), s_chk1033.len);
    return 0;                           /* the translated loop writes the same records again */
}

void native_1033D0_check(void)
{
    if (!s_chk1033.copy) return;
    {   /* +0x30 and +0x60..0x7F of each record are not written by the loop */
        uint32_t i, bad = 0;
        const uint8_t *now = HP(s_chk1033.dst);
        for (i = 0; i < s_chk1033.len && !bad; i += 0x80)
            bad = memcmp(s_chk1033.copy + i, now + i, 0x30) || memcmp(s_chk1033.copy + i + 0x40, now + i + 0x40, 0x20);
        verify_note("1033D0 loop", (int)bad);
    }
    free(s_chk1033.copy);
    s_chk1033.copy = NULL;
}

/*
 * Catch-up ticks. Below 60 fps the title's main loop (0xAA1A0) runs several
 * logic ticks, then one render. Each tick rebuilds what only a render uses
 * (rider shadow volumes, queued mesh parts); all but the last tick's are
 * thrown away. A tick that is certain to be followed by another one before
 * the render (the timer queue [app+0x28] already holds its event and the
 * loop's tick limit [app+0x18] is not reached) is a catch-up tick:
 *   XBOX_SKIP_CATCHUP=1  no rider shadow volumes in it (0x1033D0)
 *   XBOX_SKIP_CATCHUP=2  and no mesh parts (0x1013D0)
 * [CATCHUP] lines count them; "bad" = renders that came right after a tick
 * taken for a catch-up one (must stay 0).
 */
static int s_skip = -1, s_tick_idx, s_catchup;
static unsigned s_nt, s_nc, s_nshadow, s_nmesh, s_nbad;

int native_skip_enabled(void)
{
    if (s_skip < 0) {
        const char *e = getenv("XBOX_SKIP_CATCHUP");
        s_skip = e ? atoi(e) : 0;
        if (s_skip) fprintf(stderr, "[CATCHUP] skip level %d\n", s_skip);
    }
    return s_skip > 0;
}

extern volatile int g_prof_phase;   /* xbox_profile.c */

void native_tick_begin(void)
{
    uint32_t app, timer;
    g_prof_phase = 1;
    s_catchup = 0;
    if (!native_skip_enabled()) return;
    app = MEM32(0x1E3C7Cu);
    if (app >= 0x1000u && MEM32(0x1BA53Cu) && (timer = MEM32(app + 0x28u)) >= 0x1000u)
        s_catchup = MEM32(timer + 0xCu) != MEM32(timer + 0x10u) && s_tick_idx + 1 < (int32_t)MEM32(app + 0x18u);
    s_tick_idx++;
    s_nt++; s_nc += (unsigned)s_catchup;
    if (!(s_nt % 1800u))
        fprintf(stderr, "[CATCHUP] ticks %u, catch-up %u, shadows skipped %u, parts skipped %u, bad %u (limit %d)\n",
                s_nt, s_nc, s_nshadow, s_nmesh, s_nbad, (int32_t)MEM32(app + 0x18u));
}

void native_render_begin(void)
{
    g_prof_phase = 2;
    if (s_catchup) s_nbad++;
    s_catchup = 0;
    s_tick_idx = 0;
}

int native_skip_shadow(void) { if (s_catchup && s_skip >= 1) { s_nshadow++; return 1; } return 0; }
int native_skip_mesh(void)   { if (s_catchup && s_skip >= 2) { s_nmesh++; return 1; } return 0; }
