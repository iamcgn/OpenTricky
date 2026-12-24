/*
 * d3d8_ctxproxy.c -- the Direct3D 11 immediate context on a second core.
 *
 * On a slow CPU (Xbox One: 1.75 GHz Jaguar) the pump thread is the frame's
 * limit, and about a third of it is the driver's share of the context calls.
 * This wraps the immediate context in an object with the same vtable
 * (ID3D11DeviceContext1): the calls a draw makes (state, uploads, Draw*) are
 * written to a ring and replayed, in order, by a worker thread on the real
 * context; every other method first waits for the worker to finish what is
 * queued, then runs on the real context from the calling thread, as before
 * (the generic thunks below), so reads (Get*, GetData, Map READ) see the
 * state they expect.
 *
 * Uploads: the pump's rings (vertex/index, constants) are mapped
 * NO_OVERWRITE at a known range, which it announces with
 * d3d8_ctxproxy_range(); the Map then returns a shadow of the buffer and the
 * Unmap queues "copy that range". A DISCARD of such a ring first waits for
 * the worker (the shadow's earlier lap must have been copied). A DISCARD Map
 * of a small buffer without a range gets scratch memory in the ring itself.
 * Any other Map is synchronous.
 *
 * XBOX_CTX_THREAD=1/0 turns it on/off (default: on in the UWP build).
 * XBOX_CTX_LOG=1: a line every 600 presents (commands, synchronous calls by
 * vtable slot, time waited).
 */
#define COBJMACROS
#define CINTERFACE
#include <windows.h>
#include <d3d11_1.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#define NSLOT (sizeof(ID3D11DeviceContext1Vtbl) / sizeof(void *))
#define SLOT(m) ((int)(offsetof(ID3D11DeviceContext1Vtbl, m) / sizeof(void *)))
#define MAXSLOT 160

typedef struct { const ID3D11DeviceContext1Vtbl *lpVtbl; } proxy_t;
static ID3D11DeviceContext1Vtbl g_vt;
static proxy_t g_proxy;
static int g_on;
__attribute__((used)) ID3D11DeviceContext1 *g_ctxp_real1;   /* the thunks' target */
#define REAL ((ID3D11DeviceContext *)g_ctxp_real1)

/* ---- ring ---- */
#define RING_BYTES (16u << 20)
#define RING_MASK  (RING_BYTES - 1u)
static uint8_t *g_ring;
static uint64_t g_w;                    /* producer: next write position */
static volatile LONG64 g_w_pub;         /* published to the worker */
static volatile LONG64 g_r;             /* worker: everything before it is done */
static volatile LONG g_sleeping;
static DWORD g_prod_tid;
static unsigned g_handovers, g_cmds, g_sync_n[MAXSLOT], g_drains;
static double g_wait_ms;

typedef struct { uint32_t op, bytes; } hdr_t;
enum {
    OP_PAD, OP_DATA, OP_OBJS, OP_OBJS1, OP_SHADER, OP_IL, OP_TOPO, OP_VB, OP_IB, OP_RT, OP_BLEND, OP_DS, OP_RS,
    OP_VP, OP_SCISSOR, OP_DRAW, OP_DRAWIDX, OP_CLEARRT, OP_CLEARDS, OP_BEGIN, OP_END, OP_UPLOAD, OP_COPY,
    OP_COPYREGION, OP_RESOLVE, OP_FLUSH, OP_UPDBUF, OP_UPLOADV
};

static double qpc_ms(void)
{
    static double k;
    LARGE_INTEGER t;
    if (k == 0.0) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); k = 1000.0 / (double)f.QuadPart; }
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * k;
}

static inline void publish(void)
{
    if ((uint64_t)g_w_pub == g_w) return;
    InterlockedExchange64(&g_w_pub, (LONG64)g_w);
    if (g_sleeping) WakeByAddressSingle((PVOID)&g_w_pub);
}

static void drain(void)
{
    unsigned spins = 0;
    double t0;
    publish();
    if ((uint64_t)g_r == g_w) return;
    t0 = qpc_ms();
    while ((uint64_t)g_r != g_w) {
        if (++spins < 4000u) YieldProcessor(); else SwitchToThread();
    }
    g_wait_ms += qpc_ms() - t0;
    g_drains++;
}

static inline void producer(void)
{
    DWORD tid = GetCurrentThreadId();
    if (tid != g_prod_tid) { MemoryBarrier(); g_prod_tid = tid; g_handovers++; }
}

static void wait_space(uint32_t n)
{
    while (g_w + n - (uint64_t)g_r > RING_BYTES) { publish(); YieldProcessor(); }
}

static void *emit(uint32_t op, uint32_t payload)
{
    uint32_t bytes = (uint32_t)(sizeof(hdr_t) + payload + 7u) & ~7u;
    uint32_t idx = (uint32_t)(g_w & RING_MASK);
    hdr_t *h;
    producer();
    if (idx + bytes > RING_BYTES) {
        wait_space(RING_BYTES - idx + bytes);
        h = (hdr_t *)(g_ring + idx);
        h->op = OP_PAD; h->bytes = RING_BYTES - idx;
        g_w += RING_BYTES - idx;
        idx = 0;
    } else wait_space(bytes);
    h = (hdr_t *)(g_ring + idx);
    h->op = op; h->bytes = bytes;
    g_w += bytes;
    g_cmds++;
    return h + 1;
}

/* A generic thunk landed here: finish what is queued, then the real call. */
__attribute__((used)) void ctxp_sync(int slot)
{
    producer();
    drain();
    if ((unsigned)slot < MAXSLOT) g_sync_n[slot]++;
}

#define REF(p) do { if (p) IUnknown_AddRef((IUnknown *)(p)); } while (0)
#define UNREF(p) do { if (p) IUnknown_Release((IUnknown *)(p)); } while (0)

/* ---- recorded methods ---- */
typedef struct { uint32_t slot, start, n, pad; void *o[1]; } c_objs;       /* then, for OP_OBJS1: first[n], num[n] */

/* What is bound, as the caller set it: reads (the save/restore around the
 * pump's passes) are answered from here instead of waiting for the worker. */
enum { SH_VSCB, SH_PSCB, SH_GSCB, SH_PSSRV, SH_VSSRV, SH_PSSAMP, SH_VSSAMP, SH_N };
static void *g_sh[SH_N][16];
static void *g_sh_shader[3], *g_sh_il, *g_sh_rt[8], *g_sh_dsv;
static UINT g_sh_topo, g_sh_nvp, g_sh_nsc;
static D3D11_VIEWPORT g_sh_vp[16];
static D3D11_RECT g_sh_sc[16];

static void sh_keep(void **slot, void *o) { REF(o); UNREF(*slot); *slot = o; }
static int sh_kind(int slot)
{
    if (slot == SLOT(VSSetConstantBuffers) || slot == SLOT(VSSetConstantBuffers1)) return SH_VSCB;
    if (slot == SLOT(PSSetConstantBuffers) || slot == SLOT(PSSetConstantBuffers1)) return SH_PSCB;
    if (slot == SLOT(GSSetConstantBuffers) || slot == SLOT(GSSetConstantBuffers1)) return SH_GSCB;
    if (slot == SLOT(PSSetShaderResources)) return SH_PSSRV;
    if (slot == SLOT(VSSetShaderResources)) return SH_VSSRV;
    if (slot == SLOT(PSSetSamplers)) return SH_PSSAMP;
    return SH_VSSAMP;
}
static void sh_objs(int slot, UINT start, UINT n, void *const *pp)
{
    int k = sh_kind(slot);
    UINT i;
    for (i = 0; i < n && start + i < 16u; i++) sh_keep(&g_sh[k][start + i], pp ? pp[i] : NULL);
}
/* 1 if answered from the tables (the whole range is in them) */
static int sh_get(int kind, UINT start, UINT n, void **out)
{
    UINT i;
    if (start + n > 16u || !out) return 0;
    producer();
    for (i = 0; i < n; i++) { out[i] = g_sh[kind][start + i]; REF(out[i]); }
    return 1;
}
#define GET_METHOD(name, type, kind) \
    static void STDMETHODCALLTYPE p_##name(ID3D11DeviceContext1 *This, UINT start, UINT n, type **out) \
    { (void)This; if (sh_get(kind, start, n, (void **)out)) return; \
      ctxp_sync(SLOT(name)); ID3D11DeviceContext_##name(REAL, start, n, out); }
GET_METHOD(VSGetConstantBuffers, ID3D11Buffer, SH_VSCB)
GET_METHOD(PSGetConstantBuffers, ID3D11Buffer, SH_PSCB)
GET_METHOD(PSGetShaderResources, ID3D11ShaderResourceView, SH_PSSRV)
GET_METHOD(PSGetSamplers, ID3D11SamplerState, SH_PSSAMP)

static void rec_objs(int slot, UINT start, UINT n, void *const *pp)
{
    c_objs *c = emit(OP_OBJS, (uint32_t)(offsetof(c_objs, o) + n * sizeof(void *)));
    UINT i;
    c->slot = (uint32_t)slot; c->start = start; c->n = n;
    for (i = 0; i < n; i++) { c->o[i] = pp ? pp[i] : NULL; REF(c->o[i]); }
    sh_objs(slot, start, n, pp);
}
#define OBJS_METHOD(name, type) \
    static void STDMETHODCALLTYPE p_##name(ID3D11DeviceContext1 *This, UINT start, UINT n, type *const *pp) \
    { (void)This; rec_objs(SLOT(name), start, n, (void *const *)pp); }
OBJS_METHOD(VSSetConstantBuffers, ID3D11Buffer)
OBJS_METHOD(PSSetConstantBuffers, ID3D11Buffer)
OBJS_METHOD(GSSetConstantBuffers, ID3D11Buffer)
OBJS_METHOD(PSSetShaderResources, ID3D11ShaderResourceView)
OBJS_METHOD(VSSetShaderResources, ID3D11ShaderResourceView)
OBJS_METHOD(PSSetSamplers, ID3D11SamplerState)
OBJS_METHOD(VSSetSamplers, ID3D11SamplerState)

static void rec_objs1(int slot, UINT start, UINT n, ID3D11Buffer *const *pp, const UINT *first, const UINT *num)
{
    c_objs *c;
    UINT i, *t;
    if (!first || !num) { rec_objs(slot == SLOT(VSSetConstantBuffers1) ? SLOT(VSSetConstantBuffers)
                                   : slot == SLOT(PSSetConstantBuffers1) ? SLOT(PSSetConstantBuffers)
                                   : SLOT(GSSetConstantBuffers), start, n, (void *const *)pp); return; }
    c = emit(OP_OBJS1, (uint32_t)(offsetof(c_objs, o) + n * (sizeof(void *) + 2 * sizeof(UINT))));
    c->slot = (uint32_t)slot; c->start = start; c->n = n;
    for (i = 0; i < n; i++) { c->o[i] = pp ? pp[i] : NULL; REF(c->o[i]); }
    t = (UINT *)&c->o[n];
    memcpy(t, first, n * sizeof(UINT));
    memcpy(t + n, num, n * sizeof(UINT));
    sh_objs(slot, start, n, (void *const *)pp);
}
#define OBJS1_METHOD(name) \
    static void STDMETHODCALLTYPE p_##name(ID3D11DeviceContext1 *This, UINT start, UINT n, ID3D11Buffer *const *pp, \
                                           const UINT *first, const UINT *num) \
    { (void)This; rec_objs1(SLOT(name), start, n, pp, first, num); }
OBJS1_METHOD(VSSetConstantBuffers1)
OBJS1_METHOD(PSSetConstantBuffers1)
OBJS1_METHOD(GSSetConstantBuffers1)

typedef struct { uint32_t slot, a; void *o; } c_obj;
#define SHADER_METHOD(name, type) \
    static void STDMETHODCALLTYPE p_##name(ID3D11DeviceContext1 *This, type *s, ID3D11ClassInstance *const *ci, UINT nci) \
    { c_obj *c; (void)This; \
      if (ci || nci) { ctxp_sync(SLOT(name)); ID3D11DeviceContext_##name(REAL, s, ci, nci); return; } \
      c = emit(OP_SHADER, sizeof *c); c->slot = SLOT(name); c->o = s; REF(s); sh_keep(&g_sh_shader[idx], s); }
#define idx 0
SHADER_METHOD(VSSetShader, ID3D11VertexShader)
#undef idx
#define idx 1
SHADER_METHOD(PSSetShader, ID3D11PixelShader)
#undef idx
#define idx 2
SHADER_METHOD(GSSetShader, ID3D11GeometryShader)
#undef idx
#define GETSHADER_METHOD(name, type, i) \
    static void STDMETHODCALLTYPE p_##name(ID3D11DeviceContext1 *This, type **s, ID3D11ClassInstance **ci, UINT *nci) \
    { (void)This; (void)ci; producer(); if (s) { *s = g_sh_shader[i]; REF(*s); } if (nci) *nci = 0; }
GETSHADER_METHOD(VSGetShader, ID3D11VertexShader, 0)
GETSHADER_METHOD(PSGetShader, ID3D11PixelShader, 1)
static void STDMETHODCALLTYPE p_IAGetInputLayout(ID3D11DeviceContext1 *This, ID3D11InputLayout **il)
{ (void)This; producer(); if (il) { *il = g_sh_il; REF(*il); } }
static void STDMETHODCALLTYPE p_IAGetPrimitiveTopology(ID3D11DeviceContext1 *This, D3D11_PRIMITIVE_TOPOLOGY *t)
{ (void)This; producer(); if (t) *t = (D3D11_PRIMITIVE_TOPOLOGY)g_sh_topo; }
static void STDMETHODCALLTYPE p_OMGetRenderTargets(ID3D11DeviceContext1 *This, UINT n, ID3D11RenderTargetView **rt,
                                                   ID3D11DepthStencilView **dsv)
{
    UINT i;
    (void)This;
    producer();
    for (i = 0; rt && i < n; i++) { rt[i] = i < 8u ? g_sh_rt[i] : NULL; REF(rt[i]); }
    if (dsv) { *dsv = g_sh_dsv; REF(*dsv); }
}
static void STDMETHODCALLTYPE p_RSGetViewports(ID3D11DeviceContext1 *This, UINT *n, D3D11_VIEWPORT *v)
{
    (void)This;
    producer();
    if (!n) return;
    if (v) { UINT k = *n < g_sh_nvp ? *n : g_sh_nvp; memcpy(v, g_sh_vp, k * sizeof *v); *n = k; }
    else *n = g_sh_nvp;
}
static void STDMETHODCALLTYPE p_RSGetScissorRects(ID3D11DeviceContext1 *This, UINT *n, D3D11_RECT *r)
{
    (void)This;
    producer();
    if (!n) return;
    if (r) { UINT k = *n < g_sh_nsc ? *n : g_sh_nsc; memcpy(r, g_sh_sc, k * sizeof *r); *n = k; }
    else *n = g_sh_nsc;
}

static void STDMETHODCALLTYPE p_IASetInputLayout(ID3D11DeviceContext1 *This, ID3D11InputLayout *il)
{ c_obj *c = emit(OP_IL, sizeof *c); (void)This; c->o = il; REF(il); sh_keep(&g_sh_il, il); }
static void STDMETHODCALLTYPE p_IASetPrimitiveTopology(ID3D11DeviceContext1 *This, D3D11_PRIMITIVE_TOPOLOGY t)
{ c_obj *c = emit(OP_TOPO, sizeof *c); (void)This; c->a = (uint32_t)t; g_sh_topo = (UINT)t; }
/* The last blend, depth-stencil and rasterizer state set: the pump reads them
 * back many times a frame (save/restore around its passes), and a read from
 * the real context would wait for the worker each time. */
static ID3D11RasterizerState *g_cur_rs;
static ID3D11DepthStencilState *g_cur_ds;
static UINT g_cur_ds_ref;
static ID3D11BlendState *g_cur_bs;
static FLOAT g_cur_bf[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
static UINT g_cur_bmask = 0xFFFFFFFFu;

static void STDMETHODCALLTYPE p_RSSetState(ID3D11DeviceContext1 *This, ID3D11RasterizerState *s)
{ c_obj *c = emit(OP_RS, sizeof *c); (void)This; c->o = s; REF(s); REF(s); UNREF(g_cur_rs); g_cur_rs = s; }
static void STDMETHODCALLTYPE p_RSGetState(ID3D11DeviceContext1 *This, ID3D11RasterizerState **s)
{ (void)This; producer(); if (s) { *s = g_cur_rs; REF(g_cur_rs); } }
static void STDMETHODCALLTYPE p_OMSetDepthStencilState(ID3D11DeviceContext1 *This, ID3D11DepthStencilState *s, UINT ref)
{ c_obj *c = emit(OP_DS, sizeof *c); (void)This; c->o = s; c->a = ref; REF(s); REF(s); UNREF(g_cur_ds); g_cur_ds = s; g_cur_ds_ref = ref; }
static void STDMETHODCALLTYPE p_OMGetDepthStencilState(ID3D11DeviceContext1 *This, ID3D11DepthStencilState **s, UINT *ref)
{ (void)This; producer(); if (s) { *s = g_cur_ds; REF(g_cur_ds); } if (ref) *ref = g_cur_ds_ref; }
static void STDMETHODCALLTYPE p_OMGetBlendState(ID3D11DeviceContext1 *This, ID3D11BlendState **s, FLOAT f[4], UINT *mask)
{ (void)This; producer(); if (s) { *s = g_cur_bs; REF(g_cur_bs); } if (f) memcpy(f, g_cur_bf, sizeof g_cur_bf); if (mask) *mask = g_cur_bmask; }
static void STDMETHODCALLTYPE p_Begin(ID3D11DeviceContext1 *This, ID3D11Asynchronous *q)
{ c_obj *c = emit(OP_BEGIN, sizeof *c); (void)This; c->o = q; REF(q); }
static void STDMETHODCALLTYPE p_End(ID3D11DeviceContext1 *This, ID3D11Asynchronous *q)
{ c_obj *c = emit(OP_END, sizeof *c); (void)This; c->o = q; REF(q); publish(); }

typedef struct { void *o; float f[4]; uint32_t mask, has_f; } c_blend;
static void STDMETHODCALLTYPE p_OMSetBlendState(ID3D11DeviceContext1 *This, ID3D11BlendState *s, const FLOAT f[4], UINT mask)
{
    c_blend *c = emit(OP_BLEND, sizeof *c);
    (void)This;
    c->o = s; c->mask = mask; c->has_f = f != NULL;
    if (f) memcpy(c->f, f, sizeof c->f);
    REF(s);
    REF(s); UNREF(g_cur_bs); g_cur_bs = s; g_cur_bmask = mask;
    if (f) memcpy(g_cur_bf, f, sizeof g_cur_bf);
    else g_cur_bf[0] = g_cur_bf[1] = g_cur_bf[2] = g_cur_bf[3] = 1.0f;
}

typedef struct { uint32_t start, n; void *o[1]; } c_vb;                     /* then strides[n], offsets[n] */
static void STDMETHODCALLTYPE p_IASetVertexBuffers(ID3D11DeviceContext1 *This, UINT start, UINT n, ID3D11Buffer *const *pp,
                                                   const UINT *strides, const UINT *offs)
{
    c_vb *c;
    UINT i, *t;
    (void)This;
    if (!pp || !strides || !offs) { ctxp_sync(SLOT(IASetVertexBuffers)); ID3D11DeviceContext_IASetVertexBuffers(REAL, start, n, pp, strides, offs); return; }
    c = emit(OP_VB, (uint32_t)(offsetof(c_vb, o) + n * (sizeof(void *) + 2 * sizeof(UINT))));
    c->start = start; c->n = n;
    for (i = 0; i < n; i++) { c->o[i] = pp[i]; REF(c->o[i]); }
    t = (UINT *)&c->o[n];
    memcpy(t, strides, n * sizeof(UINT));
    memcpy(t + n, offs, n * sizeof(UINT));
}

typedef struct { void *o; uint32_t fmt, off; } c_ib;
static void STDMETHODCALLTYPE p_IASetIndexBuffer(ID3D11DeviceContext1 *This, ID3D11Buffer *b, DXGI_FORMAT fmt, UINT off)
{ c_ib *c = emit(OP_IB, sizeof *c); (void)This; c->o = b; c->fmt = (uint32_t)fmt; c->off = off; REF(b); }

typedef struct { uint32_t n, pad; void *dsv; void *o[8]; } c_rt;
static void STDMETHODCALLTYPE p_OMSetRenderTargets(ID3D11DeviceContext1 *This, UINT n, ID3D11RenderTargetView *const *pp,
                                                   ID3D11DepthStencilView *dsv)
{
    c_rt *c;
    UINT i;
    (void)This;
    if (n > 8) { ctxp_sync(SLOT(OMSetRenderTargets)); ID3D11DeviceContext_OMSetRenderTargets(REAL, n, pp, dsv); return; }
    c = emit(OP_RT, sizeof *c);
    c->n = n; c->dsv = dsv; REF(dsv);
    for (i = 0; i < n; i++) { c->o[i] = pp ? pp[i] : NULL; REF(c->o[i]); }
    for (i = 0; i < 8u; i++) sh_keep(&g_sh_rt[i], i < n && pp ? pp[i] : NULL);
    sh_keep(&g_sh_dsv, dsv);
}

typedef struct { uint32_t n, pad; } c_arr;
static void STDMETHODCALLTYPE p_RSSetViewports(ID3D11DeviceContext1 *This, UINT n, const D3D11_VIEWPORT *v)
{
    c_arr *c = emit(OP_VP, (uint32_t)(sizeof *c + n * sizeof *v));
    (void)This;
    c->n = v ? n : 0;
    if (v) memcpy(c + 1, v, n * sizeof *v);
    g_sh_nvp = v ? (n < 16u ? n : 16u) : 0;
    if (v) memcpy(g_sh_vp, v, g_sh_nvp * sizeof *v);
}
static void STDMETHODCALLTYPE p_RSSetScissorRects(ID3D11DeviceContext1 *This, UINT n, const D3D11_RECT *r)
{
    c_arr *c = emit(OP_SCISSOR, (uint32_t)(sizeof *c + n * sizeof *r));
    (void)This;
    c->n = r ? n : 0;
    if (r) memcpy(c + 1, r, n * sizeof *r);
    g_sh_nsc = r ? (n < 16u ? n : 16u) : 0;
    if (r) memcpy(g_sh_sc, r, g_sh_nsc * sizeof *r);
}

typedef struct { uint32_t a, b; int32_t c; uint32_t pad; } c_draw;
static void STDMETHODCALLTYPE p_Draw(ID3D11DeviceContext1 *This, UINT n, UINT start)
{ c_draw *c = emit(OP_DRAW, sizeof *c); (void)This; c->a = n; c->b = start; publish(); }
static void STDMETHODCALLTYPE p_DrawIndexed(ID3D11DeviceContext1 *This, UINT n, UINT start, INT base)
{ c_draw *c = emit(OP_DRAWIDX, sizeof *c); (void)This; c->a = n; c->b = start; c->c = base; publish(); }

typedef struct { void *o; float f[4]; uint32_t flags, stencil; } c_clear;
static void STDMETHODCALLTYPE p_ClearRenderTargetView(ID3D11DeviceContext1 *This, ID3D11RenderTargetView *v, const FLOAT f[4])
{ c_clear *c = emit(OP_CLEARRT, sizeof *c); (void)This; c->o = v; memcpy(c->f, f, sizeof c->f); REF(v); publish(); }
static void STDMETHODCALLTYPE p_ClearDepthStencilView(ID3D11DeviceContext1 *This, ID3D11DepthStencilView *v, UINT flags,
                                                      FLOAT depth, UINT8 stencil)
{ c_clear *c = emit(OP_CLEARDS, sizeof *c); (void)This; c->o = v; c->f[0] = depth; c->flags = flags; c->stencil = stencil; REF(v); publish(); }

typedef struct { void *dst, *src; uint32_t dsub, x, y, z, ssub, has_box, fmt, pad; D3D11_BOX box; } c_copy;
static void STDMETHODCALLTYPE p_CopyResource(ID3D11DeviceContext1 *This, ID3D11Resource *dst, ID3D11Resource *src)
{ c_copy *c = emit(OP_COPY, sizeof *c); (void)This; c->dst = dst; c->src = src; REF(dst); REF(src); publish(); }
static void STDMETHODCALLTYPE p_CopySubresourceRegion(ID3D11DeviceContext1 *This, ID3D11Resource *dst, UINT dsub, UINT x, UINT y,
                                                      UINT z, ID3D11Resource *src, UINT ssub, const D3D11_BOX *box)
{
    c_copy *c = emit(OP_COPYREGION, sizeof *c);
    (void)This;
    c->dst = dst; c->src = src; c->dsub = dsub; c->x = x; c->y = y; c->z = z; c->ssub = ssub; c->has_box = box != NULL;
    if (box) c->box = *box;
    REF(dst); REF(src); publish();
}
static void STDMETHODCALLTYPE p_ResolveSubresource(ID3D11DeviceContext1 *This, ID3D11Resource *dst, UINT dsub,
                                                   ID3D11Resource *src, UINT ssub, DXGI_FORMAT fmt)
{
    c_copy *c = emit(OP_RESOLVE, sizeof *c);
    (void)This;
    c->dst = dst; c->src = src; c->dsub = dsub; c->ssub = ssub; c->fmt = (uint32_t)fmt;
    REF(dst); REF(src); publish();
}
typedef struct { void *res; uint32_t len, pad; } c_updbuf;
static void STDMETHODCALLTYPE p_UpdateSubresource(ID3D11DeviceContext1 *This, ID3D11Resource *res, UINT sub, const D3D11_BOX *box,
                                                  const void *data, UINT pitch, UINT dpitch)
{
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    (void)This;
    if (res && data && !sub && !box) ID3D11Resource_GetType(res, &dim);
    if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
        D3D11_BUFFER_DESC bd;
        ID3D11Buffer_GetDesc((ID3D11Buffer *)res, &bd);
        if (bd.ByteWidth <= 65536u) {
            c_updbuf *c = emit(OP_UPDBUF, (uint32_t)sizeof *c + bd.ByteWidth);
            c->res = res; c->len = bd.ByteWidth; REF(res);
            memcpy(c + 1, data, bd.ByteWidth);
            return;
        }
    }
    ctxp_sync(SLOT(UpdateSubresource));
    ID3D11DeviceContext_UpdateSubresource(REAL, res, sub, box, data, pitch, dpitch);
}
static void STDMETHODCALLTYPE p_Flush(ID3D11DeviceContext1 *This)
{ (void)This; emit(OP_FLUSH, 0); publish(); }

/* ---- Map / Unmap ---- */
typedef struct { uint32_t off, len; const uint8_t *src; } seg_t;
#define MAXSEG 24
typedef struct { ID3D11Resource *res; uint8_t *mem; UINT size, off, len, how; int mapped, nseg; seg_t seg[MAXSEG]; } shadow_t;
static shadow_t g_shadow[8];
static int g_nshadow;
static UINT g_hint_off, g_hint_len;
typedef struct { ID3D11Resource *res; void *mem; UINT len; } scratch_t;
static scratch_t g_scratch[4];
typedef struct { void *res; const uint8_t *src; uint32_t off, len, how, pad; } c_upload;

typedef struct { void *res; uint32_t how, n; } c_uploadv;    /* then seg_t[n] */
static int g_ref_pending, g_ref_on = -1;
static unsigned g_ref_bytes_kb;

/* A write of len bytes at dst, inside a ring Map this file answered with its
 * shadow. stable: src is title memory, which the title leaves alone until the
 * pump acknowledges what it has read (GET, written after
 * d3d8_ctxproxy_ack()): the worker then copies straight from src into the
 * buffer and the pump does not touch the bytes at all. Otherwise, and
 * whenever this file is off, a memcpy as before. XBOX_CTX_REF=0: always. */
void d3d8_ctxproxy_put(void *dst, const void *src, UINT len, int stable)
{
    int i;
    if (g_on) {
        if (g_ref_on < 0) { const char *e = getenv("XBOX_CTX_REF"); g_ref_on = !(e && e[0] == '0'); }
        for (i = 0; i < g_nshadow; i++) {
            shadow_t *s = &g_shadow[i];
            if (!s->mapped || (uint8_t *)dst < s->mem || (uint8_t *)dst >= s->mem + s->size) continue;
            if (s->nseg == MAXSEG) break;       /* cannot happen (16 groups and the indices) */
            s->seg[s->nseg].off = (uint32_t)((uint8_t *)dst - s->mem);
            s->seg[s->nseg].len = len;
            if (stable && g_ref_on && len >= 128u) {
                s->seg[s->nseg++].src = src;
                g_ref_pending = 1;
                g_ref_bytes_kb += len >> 10;
                return;
            }
            s->seg[s->nseg++].src = dst;
            break;
        }
    }
    memcpy(dst, src, len);
}

/* The pump is about to acknowledge the push buffer it has translated: the
 * copies queued by reference have been made by then. */
void d3d8_ctxproxy_ack(void)
{
    if (!g_ref_pending) return;
    g_ref_pending = 0;
    producer();
    drain();
}

void d3d8_ctxproxy_range(UINT off, UINT len)
{
    if (!g_on) return;
    g_hint_off = off; g_hint_len = len;
}

static shadow_t *shadow_get(ID3D11Resource *res)
{
    int i;
    D3D11_RESOURCE_DIMENSION dim;
    D3D11_BUFFER_DESC bd;
    for (i = 0; i < g_nshadow; i++) if (g_shadow[i].res == res) return &g_shadow[i];
    if (g_nshadow == 8) return NULL;
    ID3D11Resource_GetType(res, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_BUFFER) return NULL;
    ID3D11Buffer_GetDesc((ID3D11Buffer *)res, &bd);
    g_shadow[g_nshadow].mem = VirtualAlloc(NULL, bd.ByteWidth, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_shadow[g_nshadow].mem) return NULL;
    g_shadow[g_nshadow].res = res;
    g_shadow[g_nshadow].size = bd.ByteWidth;
    fprintf(stderr, "[CTXT] shadow of a %u KB ring\n", bd.ByteWidth / 1024u);
    return &g_shadow[g_nshadow++];
}

static HRESULT STDMETHODCALLTYPE p_Map(ID3D11DeviceContext1 *This, ID3D11Resource *res, UINT sub, D3D11_MAP how, UINT flags,
                                       D3D11_MAPPED_SUBRESOURCE *m)
{
    UINT hoff = g_hint_off, hlen = g_hint_len;
    (void)This;
    g_hint_len = 0;
    if (!sub && !flags && m && (how == D3D11_MAP_WRITE_DISCARD || how == D3D11_MAP_WRITE_NO_OVERWRITE)) {
        if (hlen) {
            shadow_t *s = shadow_get(res);
            if (s && hoff + hlen <= s->size) {
                producer();
                if (how == D3D11_MAP_WRITE_DISCARD) drain();    /* the previous lap is copied before it is written over */
                s->off = hoff; s->len = hlen; s->how = (UINT)how; s->mapped = 1; s->nseg = 0;
                m->pData = s->mem; m->RowPitch = m->DepthPitch = s->size;
                return S_OK;
            }
        } else if (how == D3D11_MAP_WRITE_DISCARD) {
            D3D11_RESOURCE_DIMENSION dim;
            ID3D11Resource_GetType(res, &dim);
            if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
                D3D11_BUFFER_DESC bd;
                int k;
                ID3D11Buffer_GetDesc((ID3D11Buffer *)res, &bd);
                for (k = 0; k < 4 && g_scratch[k].res; k++) ;
                if (bd.ByteWidth <= 65536u && k < 4) {
                    g_scratch[k].mem = emit(OP_DATA, bd.ByteWidth);
                    g_scratch[k].res = res; g_scratch[k].len = bd.ByteWidth;
                    m->pData = g_scratch[k].mem; m->RowPitch = m->DepthPitch = bd.ByteWidth;
                    return S_OK;
                }
            }
        }
    }
    ctxp_sync(SLOT(Map));
    return ID3D11DeviceContext_Map(REAL, res, sub, how, flags, m);
}

static void STDMETHODCALLTYPE p_Unmap(ID3D11DeviceContext1 *This, ID3D11Resource *res, UINT sub)
{
    int i;
    (void)This;
    if (!sub) {
        for (i = 0; i < g_nshadow; i++)
            if (g_shadow[i].res == res && g_shadow[i].mapped && g_shadow[i].nseg) {
                c_uploadv *c = emit(OP_UPLOADV, (uint32_t)(sizeof *c + g_shadow[i].nseg * sizeof(seg_t)));
                c->res = res; c->how = g_shadow[i].how; c->n = (uint32_t)g_shadow[i].nseg;
                memcpy(c + 1, g_shadow[i].seg, g_shadow[i].nseg * sizeof(seg_t));
                g_shadow[i].mapped = 0;
                REF(res);
                return;
            } else if (g_shadow[i].res == res && g_shadow[i].mapped) {
                c_upload *c = emit(OP_UPLOAD, sizeof *c);
                c->res = res; c->src = g_shadow[i].mem + g_shadow[i].off; c->off = g_shadow[i].off;
                c->len = g_shadow[i].len; c->how = g_shadow[i].how;
                g_shadow[i].mapped = 0;
                REF(res);
                return;
            }
        for (i = 0; i < 4; i++)
            if (g_scratch[i].res == res) {
                c_upload *c = emit(OP_UPLOAD, sizeof *c);
                c->res = res; c->src = g_scratch[i].mem; c->off = 0; c->len = g_scratch[i].len;
                c->how = D3D11_MAP_WRITE_DISCARD;
                g_scratch[i].res = NULL;
                REF(res);
                return;
            }
    }
    ctxp_sync(SLOT(Unmap));
    ID3D11DeviceContext_Unmap(REAL, res, sub);
}

static HRESULT STDMETHODCALLTYPE p_QueryInterface(ID3D11DeviceContext1 *This, REFIID iid, void **out)
{
    (void)This;
    if (!out) return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_ID3D11DeviceChild)
        || IsEqualGUID(iid, &IID_ID3D11DeviceContext) || IsEqualGUID(iid, &IID_ID3D11DeviceContext1)) {
        ID3D11DeviceContext1_AddRef(g_ctxp_real1);
        *out = &g_proxy;
        return S_OK;
    }
    *out = NULL;                        /* newer interfaces would bypass the queue: their users have fallbacks */
    return E_NOINTERFACE;
}

/* ---- worker ---- */
static void run(const hdr_t *h)
{
    ID3D11DeviceContext *x = REAL;
    const void *p = h + 1;
    UINT i;
    switch (h->op) {
    case OP_PAD: case OP_DATA: break;
    case OP_OBJS: {
        const c_objs *c = p;
        void *const *o = (void *const *)c->o;
        if (c->slot == (uint32_t)SLOT(VSSetConstantBuffers)) ID3D11DeviceContext_VSSetConstantBuffers(x, c->start, c->n, (ID3D11Buffer *const *)o);
        else if (c->slot == (uint32_t)SLOT(PSSetConstantBuffers)) ID3D11DeviceContext_PSSetConstantBuffers(x, c->start, c->n, (ID3D11Buffer *const *)o);
        else if (c->slot == (uint32_t)SLOT(GSSetConstantBuffers)) ID3D11DeviceContext_GSSetConstantBuffers(x, c->start, c->n, (ID3D11Buffer *const *)o);
        else if (c->slot == (uint32_t)SLOT(PSSetShaderResources)) ID3D11DeviceContext_PSSetShaderResources(x, c->start, c->n, (ID3D11ShaderResourceView *const *)o);
        else if (c->slot == (uint32_t)SLOT(VSSetShaderResources)) ID3D11DeviceContext_VSSetShaderResources(x, c->start, c->n, (ID3D11ShaderResourceView *const *)o);
        else if (c->slot == (uint32_t)SLOT(PSSetSamplers)) ID3D11DeviceContext_PSSetSamplers(x, c->start, c->n, (ID3D11SamplerState *const *)o);
        else ID3D11DeviceContext_VSSetSamplers(x, c->start, c->n, (ID3D11SamplerState *const *)o);
        for (i = 0; i < c->n; i++) UNREF(c->o[i]);
        break; }
    case OP_OBJS1: {
        const c_objs *c = p;
        const UINT *t = (const UINT *)&c->o[c->n];
        ID3D11Buffer *const *o = (ID3D11Buffer *const *)c->o;
        if (c->slot == (uint32_t)SLOT(VSSetConstantBuffers1)) ID3D11DeviceContext1_VSSetConstantBuffers1(g_ctxp_real1, c->start, c->n, o, t, t + c->n);
        else if (c->slot == (uint32_t)SLOT(PSSetConstantBuffers1)) ID3D11DeviceContext1_PSSetConstantBuffers1(g_ctxp_real1, c->start, c->n, o, t, t + c->n);
        else ID3D11DeviceContext1_GSSetConstantBuffers1(g_ctxp_real1, c->start, c->n, o, t, t + c->n);
        for (i = 0; i < c->n; i++) UNREF(c->o[i]);
        break; }
    case OP_SHADER: {
        const c_obj *c = p;
        if (c->slot == (uint32_t)SLOT(VSSetShader)) ID3D11DeviceContext_VSSetShader(x, c->o, NULL, 0);
        else if (c->slot == (uint32_t)SLOT(PSSetShader)) ID3D11DeviceContext_PSSetShader(x, c->o, NULL, 0);
        else ID3D11DeviceContext_GSSetShader(x, c->o, NULL, 0);
        UNREF(c->o);
        break; }
    case OP_IL: { const c_obj *c = p; ID3D11DeviceContext_IASetInputLayout(x, c->o); UNREF(c->o); break; }
    case OP_TOPO: { const c_obj *c = p; ID3D11DeviceContext_IASetPrimitiveTopology(x, (D3D11_PRIMITIVE_TOPOLOGY)c->a); break; }
    case OP_RS: { const c_obj *c = p; ID3D11DeviceContext_RSSetState(x, c->o); UNREF(c->o); break; }
    case OP_DS: { const c_obj *c = p; ID3D11DeviceContext_OMSetDepthStencilState(x, c->o, c->a); UNREF(c->o); break; }
    case OP_BEGIN: { const c_obj *c = p; ID3D11DeviceContext_Begin(x, c->o); UNREF(c->o); break; }
    case OP_END: { const c_obj *c = p; ID3D11DeviceContext_End(x, c->o); UNREF(c->o); break; }
    case OP_BLEND: { const c_blend *c = p; ID3D11DeviceContext_OMSetBlendState(x, c->o, c->has_f ? c->f : NULL, c->mask); UNREF(c->o); break; }
    case OP_VB: {
        const c_vb *c = p;
        const UINT *t = (const UINT *)&c->o[c->n];
        ID3D11DeviceContext_IASetVertexBuffers(x, c->start, c->n, (ID3D11Buffer *const *)c->o, t, t + c->n);
        for (i = 0; i < c->n; i++) UNREF(c->o[i]);
        break; }
    case OP_IB: { const c_ib *c = p; ID3D11DeviceContext_IASetIndexBuffer(x, c->o, (DXGI_FORMAT)c->fmt, c->off); UNREF(c->o); break; }
    case OP_RT: {
        const c_rt *c = p;
        ID3D11DeviceContext_OMSetRenderTargets(x, c->n, c->n ? (ID3D11RenderTargetView *const *)c->o : NULL, c->dsv);
        for (i = 0; i < c->n; i++) UNREF(c->o[i]);
        UNREF(c->dsv);
        break; }
    case OP_VP: { const c_arr *c = p; ID3D11DeviceContext_RSSetViewports(x, c->n, c->n ? (const D3D11_VIEWPORT *)(c + 1) : NULL); break; }
    case OP_SCISSOR: { const c_arr *c = p; ID3D11DeviceContext_RSSetScissorRects(x, c->n, c->n ? (const D3D11_RECT *)(c + 1) : NULL); break; }
    case OP_DRAW: { const c_draw *c = p; ID3D11DeviceContext_Draw(x, c->a, c->b); break; }
    case OP_DRAWIDX: { const c_draw *c = p; ID3D11DeviceContext_DrawIndexed(x, c->a, c->b, c->c); break; }
    case OP_CLEARRT: { const c_clear *c = p; ID3D11DeviceContext_ClearRenderTargetView(x, c->o, c->f); UNREF(c->o); break; }
    case OP_CLEARDS: { const c_clear *c = p; ID3D11DeviceContext_ClearDepthStencilView(x, c->o, c->flags, c->f[0], (UINT8)c->stencil); UNREF(c->o); break; }
    case OP_UPLOAD: {
        const c_upload *c = p;
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(x, c->res, 0, (D3D11_MAP)c->how, 0, &m))) {
            memcpy((uint8_t *)m.pData + c->off, c->src, c->len);
            ID3D11DeviceContext_Unmap(x, c->res, 0);
        }
        UNREF(c->res);
        break; }
    case OP_UPLOADV: {
        const c_uploadv *c = p;
        const seg_t *sg = (const seg_t *)(c + 1);
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(ID3D11DeviceContext_Map(x, c->res, 0, (D3D11_MAP)c->how, 0, &m))) {
            for (i = 0; i < c->n; i++) memcpy((uint8_t *)m.pData + sg[i].off, sg[i].src, sg[i].len);
            ID3D11DeviceContext_Unmap(x, c->res, 0);
        }
        UNREF(c->res);
        break; }
    case OP_COPY: { const c_copy *c = p; ID3D11DeviceContext_CopyResource(x, c->dst, c->src); UNREF(c->dst); UNREF(c->src); break; }
    case OP_COPYREGION: {
        const c_copy *c = p;
        ID3D11DeviceContext_CopySubresourceRegion(x, c->dst, c->dsub, c->x, c->y, c->z, c->src, c->ssub, c->has_box ? &c->box : NULL);
        UNREF(c->dst); UNREF(c->src);
        break; }
    case OP_RESOLVE: {
        const c_copy *c = p;
        ID3D11DeviceContext_ResolveSubresource(x, c->dst, c->dsub, c->src, c->ssub, (DXGI_FORMAT)c->fmt);
        UNREF(c->dst); UNREF(c->src);
        break; }
    case OP_FLUSH: ID3D11DeviceContext_Flush(x); break;
    case OP_UPDBUF: { const c_updbuf *c = p; ID3D11DeviceContext_UpdateSubresource(x, c->res, 0, NULL, c + 1, 0, 0); UNREF(c->res); break; }
    }
}

static DWORD WINAPI worker(void *arg)
{
    uint64_t r = 0;
    (void)arg;
    for (;;) {
        uint64_t w = (uint64_t)g_w_pub;
        if (r == w) {
            unsigned spins;
            for (spins = 0; spins < 3000u && (uint64_t)g_w_pub == w; spins++) YieldProcessor();
            if ((uint64_t)g_w_pub != w) continue;
            InterlockedExchange(&g_sleeping, 1);
            if ((uint64_t)g_w_pub == w) { LONG64 seen = (LONG64)w; WaitOnAddress((volatile VOID *)&g_w_pub, &seen, sizeof seen, 5); }
            g_sleeping = 0;
            continue;
        }
        while (r != w) {
            const hdr_t *h = (const hdr_t *)(g_ring + (r & RING_MASK));
            run(h);
            r += h->bytes;
            g_r = (LONG64)r;
        }
    }
}

/* ---- generic thunks: slot n -> wait for the worker, then the real method ---- */
__asm__(
    ".text\n"
    "ctxp_thunk_common:\n"
    "  mov %rax, 0x08(%rsp)\n"
    "  mov %rdx, 0x10(%rsp)\n"
    "  mov %r8,  0x18(%rsp)\n"
    "  mov %r9,  0x20(%rsp)\n"
    "  sub $0x68, %rsp\n"
    "  movdqu %xmm1, 0x20(%rsp)\n"
    "  movdqu %xmm2, 0x30(%rsp)\n"
    "  movdqu %xmm3, 0x40(%rsp)\n"
    "  mov %eax, %ecx\n"
    "  call ctxp_sync\n"
    "  movdqu 0x20(%rsp), %xmm1\n"
    "  movdqu 0x30(%rsp), %xmm2\n"
    "  movdqu 0x40(%rsp), %xmm3\n"
    "  add $0x68, %rsp\n"
    "  mov 0x08(%rsp), %rax\n"
    "  mov 0x10(%rsp), %rdx\n"
    "  mov 0x18(%rsp), %r8\n"
    "  mov 0x20(%rsp), %r9\n"
    "  mov g_ctxp_real1(%rip), %rcx\n"
    "  mov (%rcx), %r10\n"
    "  jmp *(%r10,%rax,8)\n"
    ".globl ctxp_thunk_0\nctxp_thunk_0:\n  mov $0, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_1\nctxp_thunk_1:\n  mov $1, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_2\nctxp_thunk_2:\n  mov $2, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_3\nctxp_thunk_3:\n  mov $3, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_4\nctxp_thunk_4:\n  mov $4, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_5\nctxp_thunk_5:\n  mov $5, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_6\nctxp_thunk_6:\n  mov $6, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_7\nctxp_thunk_7:\n  mov $7, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_8\nctxp_thunk_8:\n  mov $8, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_9\nctxp_thunk_9:\n  mov $9, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_10\nctxp_thunk_10:\n  mov $10, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_11\nctxp_thunk_11:\n  mov $11, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_12\nctxp_thunk_12:\n  mov $12, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_13\nctxp_thunk_13:\n  mov $13, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_14\nctxp_thunk_14:\n  mov $14, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_15\nctxp_thunk_15:\n  mov $15, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_16\nctxp_thunk_16:\n  mov $16, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_17\nctxp_thunk_17:\n  mov $17, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_18\nctxp_thunk_18:\n  mov $18, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_19\nctxp_thunk_19:\n  mov $19, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_20\nctxp_thunk_20:\n  mov $20, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_21\nctxp_thunk_21:\n  mov $21, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_22\nctxp_thunk_22:\n  mov $22, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_23\nctxp_thunk_23:\n  mov $23, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_24\nctxp_thunk_24:\n  mov $24, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_25\nctxp_thunk_25:\n  mov $25, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_26\nctxp_thunk_26:\n  mov $26, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_27\nctxp_thunk_27:\n  mov $27, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_28\nctxp_thunk_28:\n  mov $28, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_29\nctxp_thunk_29:\n  mov $29, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_30\nctxp_thunk_30:\n  mov $30, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_31\nctxp_thunk_31:\n  mov $31, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_32\nctxp_thunk_32:\n  mov $32, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_33\nctxp_thunk_33:\n  mov $33, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_34\nctxp_thunk_34:\n  mov $34, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_35\nctxp_thunk_35:\n  mov $35, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_36\nctxp_thunk_36:\n  mov $36, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_37\nctxp_thunk_37:\n  mov $37, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_38\nctxp_thunk_38:\n  mov $38, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_39\nctxp_thunk_39:\n  mov $39, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_40\nctxp_thunk_40:\n  mov $40, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_41\nctxp_thunk_41:\n  mov $41, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_42\nctxp_thunk_42:\n  mov $42, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_43\nctxp_thunk_43:\n  mov $43, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_44\nctxp_thunk_44:\n  mov $44, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_45\nctxp_thunk_45:\n  mov $45, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_46\nctxp_thunk_46:\n  mov $46, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_47\nctxp_thunk_47:\n  mov $47, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_48\nctxp_thunk_48:\n  mov $48, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_49\nctxp_thunk_49:\n  mov $49, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_50\nctxp_thunk_50:\n  mov $50, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_51\nctxp_thunk_51:\n  mov $51, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_52\nctxp_thunk_52:\n  mov $52, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_53\nctxp_thunk_53:\n  mov $53, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_54\nctxp_thunk_54:\n  mov $54, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_55\nctxp_thunk_55:\n  mov $55, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_56\nctxp_thunk_56:\n  mov $56, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_57\nctxp_thunk_57:\n  mov $57, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_58\nctxp_thunk_58:\n  mov $58, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_59\nctxp_thunk_59:\n  mov $59, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_60\nctxp_thunk_60:\n  mov $60, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_61\nctxp_thunk_61:\n  mov $61, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_62\nctxp_thunk_62:\n  mov $62, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_63\nctxp_thunk_63:\n  mov $63, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_64\nctxp_thunk_64:\n  mov $64, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_65\nctxp_thunk_65:\n  mov $65, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_66\nctxp_thunk_66:\n  mov $66, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_67\nctxp_thunk_67:\n  mov $67, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_68\nctxp_thunk_68:\n  mov $68, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_69\nctxp_thunk_69:\n  mov $69, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_70\nctxp_thunk_70:\n  mov $70, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_71\nctxp_thunk_71:\n  mov $71, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_72\nctxp_thunk_72:\n  mov $72, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_73\nctxp_thunk_73:\n  mov $73, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_74\nctxp_thunk_74:\n  mov $74, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_75\nctxp_thunk_75:\n  mov $75, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_76\nctxp_thunk_76:\n  mov $76, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_77\nctxp_thunk_77:\n  mov $77, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_78\nctxp_thunk_78:\n  mov $78, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_79\nctxp_thunk_79:\n  mov $79, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_80\nctxp_thunk_80:\n  mov $80, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_81\nctxp_thunk_81:\n  mov $81, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_82\nctxp_thunk_82:\n  mov $82, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_83\nctxp_thunk_83:\n  mov $83, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_84\nctxp_thunk_84:\n  mov $84, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_85\nctxp_thunk_85:\n  mov $85, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_86\nctxp_thunk_86:\n  mov $86, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_87\nctxp_thunk_87:\n  mov $87, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_88\nctxp_thunk_88:\n  mov $88, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_89\nctxp_thunk_89:\n  mov $89, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_90\nctxp_thunk_90:\n  mov $90, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_91\nctxp_thunk_91:\n  mov $91, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_92\nctxp_thunk_92:\n  mov $92, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_93\nctxp_thunk_93:\n  mov $93, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_94\nctxp_thunk_94:\n  mov $94, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_95\nctxp_thunk_95:\n  mov $95, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_96\nctxp_thunk_96:\n  mov $96, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_97\nctxp_thunk_97:\n  mov $97, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_98\nctxp_thunk_98:\n  mov $98, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_99\nctxp_thunk_99:\n  mov $99, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_100\nctxp_thunk_100:\n  mov $100, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_101\nctxp_thunk_101:\n  mov $101, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_102\nctxp_thunk_102:\n  mov $102, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_103\nctxp_thunk_103:\n  mov $103, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_104\nctxp_thunk_104:\n  mov $104, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_105\nctxp_thunk_105:\n  mov $105, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_106\nctxp_thunk_106:\n  mov $106, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_107\nctxp_thunk_107:\n  mov $107, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_108\nctxp_thunk_108:\n  mov $108, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_109\nctxp_thunk_109:\n  mov $109, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_110\nctxp_thunk_110:\n  mov $110, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_111\nctxp_thunk_111:\n  mov $111, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_112\nctxp_thunk_112:\n  mov $112, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_113\nctxp_thunk_113:\n  mov $113, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_114\nctxp_thunk_114:\n  mov $114, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_115\nctxp_thunk_115:\n  mov $115, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_116\nctxp_thunk_116:\n  mov $116, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_117\nctxp_thunk_117:\n  mov $117, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_118\nctxp_thunk_118:\n  mov $118, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_119\nctxp_thunk_119:\n  mov $119, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_120\nctxp_thunk_120:\n  mov $120, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_121\nctxp_thunk_121:\n  mov $121, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_122\nctxp_thunk_122:\n  mov $122, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_123\nctxp_thunk_123:\n  mov $123, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_124\nctxp_thunk_124:\n  mov $124, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_125\nctxp_thunk_125:\n  mov $125, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_126\nctxp_thunk_126:\n  mov $126, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_127\nctxp_thunk_127:\n  mov $127, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_128\nctxp_thunk_128:\n  mov $128, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_129\nctxp_thunk_129:\n  mov $129, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_130\nctxp_thunk_130:\n  mov $130, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_131\nctxp_thunk_131:\n  mov $131, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_132\nctxp_thunk_132:\n  mov $132, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_133\nctxp_thunk_133:\n  mov $133, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_134\nctxp_thunk_134:\n  mov $134, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_135\nctxp_thunk_135:\n  mov $135, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_136\nctxp_thunk_136:\n  mov $136, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_137\nctxp_thunk_137:\n  mov $137, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_138\nctxp_thunk_138:\n  mov $138, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_139\nctxp_thunk_139:\n  mov $139, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_140\nctxp_thunk_140:\n  mov $140, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_141\nctxp_thunk_141:\n  mov $141, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_142\nctxp_thunk_142:\n  mov $142, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_143\nctxp_thunk_143:\n  mov $143, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_144\nctxp_thunk_144:\n  mov $144, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_145\nctxp_thunk_145:\n  mov $145, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_146\nctxp_thunk_146:\n  mov $146, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_147\nctxp_thunk_147:\n  mov $147, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_148\nctxp_thunk_148:\n  mov $148, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_149\nctxp_thunk_149:\n  mov $149, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_150\nctxp_thunk_150:\n  mov $150, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_151\nctxp_thunk_151:\n  mov $151, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_152\nctxp_thunk_152:\n  mov $152, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_153\nctxp_thunk_153:\n  mov $153, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_154\nctxp_thunk_154:\n  mov $154, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_155\nctxp_thunk_155:\n  mov $155, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_156\nctxp_thunk_156:\n  mov $156, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_157\nctxp_thunk_157:\n  mov $157, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_158\nctxp_thunk_158:\n  mov $158, %eax\n  jmp ctxp_thunk_common\n"
    ".globl ctxp_thunk_159\nctxp_thunk_159:\n  mov $159, %eax\n  jmp ctxp_thunk_common\n");
extern void ctxp_thunk_0(void);
extern void ctxp_thunk_1(void);
extern void ctxp_thunk_2(void);
extern void ctxp_thunk_3(void);
extern void ctxp_thunk_4(void);
extern void ctxp_thunk_5(void);
extern void ctxp_thunk_6(void);
extern void ctxp_thunk_7(void);
extern void ctxp_thunk_8(void);
extern void ctxp_thunk_9(void);
extern void ctxp_thunk_10(void);
extern void ctxp_thunk_11(void);
extern void ctxp_thunk_12(void);
extern void ctxp_thunk_13(void);
extern void ctxp_thunk_14(void);
extern void ctxp_thunk_15(void);
extern void ctxp_thunk_16(void);
extern void ctxp_thunk_17(void);
extern void ctxp_thunk_18(void);
extern void ctxp_thunk_19(void);
extern void ctxp_thunk_20(void);
extern void ctxp_thunk_21(void);
extern void ctxp_thunk_22(void);
extern void ctxp_thunk_23(void);
extern void ctxp_thunk_24(void);
extern void ctxp_thunk_25(void);
extern void ctxp_thunk_26(void);
extern void ctxp_thunk_27(void);
extern void ctxp_thunk_28(void);
extern void ctxp_thunk_29(void);
extern void ctxp_thunk_30(void);
extern void ctxp_thunk_31(void);
extern void ctxp_thunk_32(void);
extern void ctxp_thunk_33(void);
extern void ctxp_thunk_34(void);
extern void ctxp_thunk_35(void);
extern void ctxp_thunk_36(void);
extern void ctxp_thunk_37(void);
extern void ctxp_thunk_38(void);
extern void ctxp_thunk_39(void);
extern void ctxp_thunk_40(void);
extern void ctxp_thunk_41(void);
extern void ctxp_thunk_42(void);
extern void ctxp_thunk_43(void);
extern void ctxp_thunk_44(void);
extern void ctxp_thunk_45(void);
extern void ctxp_thunk_46(void);
extern void ctxp_thunk_47(void);
extern void ctxp_thunk_48(void);
extern void ctxp_thunk_49(void);
extern void ctxp_thunk_50(void);
extern void ctxp_thunk_51(void);
extern void ctxp_thunk_52(void);
extern void ctxp_thunk_53(void);
extern void ctxp_thunk_54(void);
extern void ctxp_thunk_55(void);
extern void ctxp_thunk_56(void);
extern void ctxp_thunk_57(void);
extern void ctxp_thunk_58(void);
extern void ctxp_thunk_59(void);
extern void ctxp_thunk_60(void);
extern void ctxp_thunk_61(void);
extern void ctxp_thunk_62(void);
extern void ctxp_thunk_63(void);
extern void ctxp_thunk_64(void);
extern void ctxp_thunk_65(void);
extern void ctxp_thunk_66(void);
extern void ctxp_thunk_67(void);
extern void ctxp_thunk_68(void);
extern void ctxp_thunk_69(void);
extern void ctxp_thunk_70(void);
extern void ctxp_thunk_71(void);
extern void ctxp_thunk_72(void);
extern void ctxp_thunk_73(void);
extern void ctxp_thunk_74(void);
extern void ctxp_thunk_75(void);
extern void ctxp_thunk_76(void);
extern void ctxp_thunk_77(void);
extern void ctxp_thunk_78(void);
extern void ctxp_thunk_79(void);
extern void ctxp_thunk_80(void);
extern void ctxp_thunk_81(void);
extern void ctxp_thunk_82(void);
extern void ctxp_thunk_83(void);
extern void ctxp_thunk_84(void);
extern void ctxp_thunk_85(void);
extern void ctxp_thunk_86(void);
extern void ctxp_thunk_87(void);
extern void ctxp_thunk_88(void);
extern void ctxp_thunk_89(void);
extern void ctxp_thunk_90(void);
extern void ctxp_thunk_91(void);
extern void ctxp_thunk_92(void);
extern void ctxp_thunk_93(void);
extern void ctxp_thunk_94(void);
extern void ctxp_thunk_95(void);
extern void ctxp_thunk_96(void);
extern void ctxp_thunk_97(void);
extern void ctxp_thunk_98(void);
extern void ctxp_thunk_99(void);
extern void ctxp_thunk_100(void);
extern void ctxp_thunk_101(void);
extern void ctxp_thunk_102(void);
extern void ctxp_thunk_103(void);
extern void ctxp_thunk_104(void);
extern void ctxp_thunk_105(void);
extern void ctxp_thunk_106(void);
extern void ctxp_thunk_107(void);
extern void ctxp_thunk_108(void);
extern void ctxp_thunk_109(void);
extern void ctxp_thunk_110(void);
extern void ctxp_thunk_111(void);
extern void ctxp_thunk_112(void);
extern void ctxp_thunk_113(void);
extern void ctxp_thunk_114(void);
extern void ctxp_thunk_115(void);
extern void ctxp_thunk_116(void);
extern void ctxp_thunk_117(void);
extern void ctxp_thunk_118(void);
extern void ctxp_thunk_119(void);
extern void ctxp_thunk_120(void);
extern void ctxp_thunk_121(void);
extern void ctxp_thunk_122(void);
extern void ctxp_thunk_123(void);
extern void ctxp_thunk_124(void);
extern void ctxp_thunk_125(void);
extern void ctxp_thunk_126(void);
extern void ctxp_thunk_127(void);
extern void ctxp_thunk_128(void);
extern void ctxp_thunk_129(void);
extern void ctxp_thunk_130(void);
extern void ctxp_thunk_131(void);
extern void ctxp_thunk_132(void);
extern void ctxp_thunk_133(void);
extern void ctxp_thunk_134(void);
extern void ctxp_thunk_135(void);
extern void ctxp_thunk_136(void);
extern void ctxp_thunk_137(void);
extern void ctxp_thunk_138(void);
extern void ctxp_thunk_139(void);
extern void ctxp_thunk_140(void);
extern void ctxp_thunk_141(void);
extern void ctxp_thunk_142(void);
extern void ctxp_thunk_143(void);
extern void ctxp_thunk_144(void);
extern void ctxp_thunk_145(void);
extern void ctxp_thunk_146(void);
extern void ctxp_thunk_147(void);
extern void ctxp_thunk_148(void);
extern void ctxp_thunk_149(void);
extern void ctxp_thunk_150(void);
extern void ctxp_thunk_151(void);
extern void ctxp_thunk_152(void);
extern void ctxp_thunk_153(void);
extern void ctxp_thunk_154(void);
extern void ctxp_thunk_155(void);
extern void ctxp_thunk_156(void);
extern void ctxp_thunk_157(void);
extern void ctxp_thunk_158(void);
extern void ctxp_thunk_159(void);

static void (*const g_thunks[MAXSLOT])(void) = {
    ctxp_thunk_0,
    ctxp_thunk_1,
    ctxp_thunk_2,
    ctxp_thunk_3,
    ctxp_thunk_4,
    ctxp_thunk_5,
    ctxp_thunk_6,
    ctxp_thunk_7,
    ctxp_thunk_8,
    ctxp_thunk_9,
    ctxp_thunk_10,
    ctxp_thunk_11,
    ctxp_thunk_12,
    ctxp_thunk_13,
    ctxp_thunk_14,
    ctxp_thunk_15,
    ctxp_thunk_16,
    ctxp_thunk_17,
    ctxp_thunk_18,
    ctxp_thunk_19,
    ctxp_thunk_20,
    ctxp_thunk_21,
    ctxp_thunk_22,
    ctxp_thunk_23,
    ctxp_thunk_24,
    ctxp_thunk_25,
    ctxp_thunk_26,
    ctxp_thunk_27,
    ctxp_thunk_28,
    ctxp_thunk_29,
    ctxp_thunk_30,
    ctxp_thunk_31,
    ctxp_thunk_32,
    ctxp_thunk_33,
    ctxp_thunk_34,
    ctxp_thunk_35,
    ctxp_thunk_36,
    ctxp_thunk_37,
    ctxp_thunk_38,
    ctxp_thunk_39,
    ctxp_thunk_40,
    ctxp_thunk_41,
    ctxp_thunk_42,
    ctxp_thunk_43,
    ctxp_thunk_44,
    ctxp_thunk_45,
    ctxp_thunk_46,
    ctxp_thunk_47,
    ctxp_thunk_48,
    ctxp_thunk_49,
    ctxp_thunk_50,
    ctxp_thunk_51,
    ctxp_thunk_52,
    ctxp_thunk_53,
    ctxp_thunk_54,
    ctxp_thunk_55,
    ctxp_thunk_56,
    ctxp_thunk_57,
    ctxp_thunk_58,
    ctxp_thunk_59,
    ctxp_thunk_60,
    ctxp_thunk_61,
    ctxp_thunk_62,
    ctxp_thunk_63,
    ctxp_thunk_64,
    ctxp_thunk_65,
    ctxp_thunk_66,
    ctxp_thunk_67,
    ctxp_thunk_68,
    ctxp_thunk_69,
    ctxp_thunk_70,
    ctxp_thunk_71,
    ctxp_thunk_72,
    ctxp_thunk_73,
    ctxp_thunk_74,
    ctxp_thunk_75,
    ctxp_thunk_76,
    ctxp_thunk_77,
    ctxp_thunk_78,
    ctxp_thunk_79,
    ctxp_thunk_80,
    ctxp_thunk_81,
    ctxp_thunk_82,
    ctxp_thunk_83,
    ctxp_thunk_84,
    ctxp_thunk_85,
    ctxp_thunk_86,
    ctxp_thunk_87,
    ctxp_thunk_88,
    ctxp_thunk_89,
    ctxp_thunk_90,
    ctxp_thunk_91,
    ctxp_thunk_92,
    ctxp_thunk_93,
    ctxp_thunk_94,
    ctxp_thunk_95,
    ctxp_thunk_96,
    ctxp_thunk_97,
    ctxp_thunk_98,
    ctxp_thunk_99,
    ctxp_thunk_100,
    ctxp_thunk_101,
    ctxp_thunk_102,
    ctxp_thunk_103,
    ctxp_thunk_104,
    ctxp_thunk_105,
    ctxp_thunk_106,
    ctxp_thunk_107,
    ctxp_thunk_108,
    ctxp_thunk_109,
    ctxp_thunk_110,
    ctxp_thunk_111,
    ctxp_thunk_112,
    ctxp_thunk_113,
    ctxp_thunk_114,
    ctxp_thunk_115,
    ctxp_thunk_116,
    ctxp_thunk_117,
    ctxp_thunk_118,
    ctxp_thunk_119,
    ctxp_thunk_120,
    ctxp_thunk_121,
    ctxp_thunk_122,
    ctxp_thunk_123,
    ctxp_thunk_124,
    ctxp_thunk_125,
    ctxp_thunk_126,
    ctxp_thunk_127,
    ctxp_thunk_128,
    ctxp_thunk_129,
    ctxp_thunk_130,
    ctxp_thunk_131,
    ctxp_thunk_132,
    ctxp_thunk_133,
    ctxp_thunk_134,
    ctxp_thunk_135,
    ctxp_thunk_136,
    ctxp_thunk_137,
    ctxp_thunk_138,
    ctxp_thunk_139,
    ctxp_thunk_140,
    ctxp_thunk_141,
    ctxp_thunk_142,
    ctxp_thunk_143,
    ctxp_thunk_144,
    ctxp_thunk_145,
    ctxp_thunk_146,
    ctxp_thunk_147,
    ctxp_thunk_148,
    ctxp_thunk_149,
    ctxp_thunk_150,
    ctxp_thunk_151,
    ctxp_thunk_152,
    ctxp_thunk_153,
    ctxp_thunk_154,
    ctxp_thunk_155,
    ctxp_thunk_156,
    ctxp_thunk_157,
    ctxp_thunk_158,
    ctxp_thunk_159,
};

static void log_line(void)
{
    char b[400];
    int n = 0, i;
    static unsigned frames;
    static int on = -1;
    if (on < 0) { const char *e = getenv("XBOX_CTX_LOG"), *p = getenv("XBOX_PERF"); on = (e && e[0] == '1') || (p && p[0] == '1'); }
    if (++frames < 600u) return;
    if (on) {
        for (i = 0; i < MAXSLOT && n < 340; i++)
            if (g_sync_n[i]) n += snprintf(b + n, sizeof b - n, " %d:%.1f", i, g_sync_n[i] / (double)frames);
        b[n] = 0;
        fprintf(stderr, "[CTXT] per frame: %.0f commands, %.1f waits (%.2f ms), %.0f KB copied by the worker from title memory, thread changes %u; synchronous calls by slot:%s\n",
                g_cmds / (double)frames, g_drains / (double)frames, g_wait_ms / frames, g_ref_bytes_kb / (double)frames,
                g_handovers, n ? b : " none");
    }
    memset(g_sync_n, 0, sizeof g_sync_n);
    g_cmds = 0; g_drains = 0; g_wait_ms = 0.0; frames = 0; g_ref_bytes_kb = 0;
}

/* Before Present (and anything else that uses the immediate context behind
 * our back, like ResizeBuffers): everything queued has run. */
void d3d8_ctxproxy_finish(int present)
{
    if (!g_on) return;
    producer();
    drain();
    if (present) log_line();
}

int d3d8_ctxproxy_on(void) { return g_on; }

ID3D11DeviceContext *d3d8_ctxproxy_wrap(ID3D11DeviceContext *real)
{
    const char *e = getenv("XBOX_CTX_THREAD");
    void **v = (void **)&g_vt;
    unsigned i;
    HANDLE t;
#ifdef OT_UWP
    int want = !(e && e[0] == '0');
#else
    int want = e && e[0] == '1';
#endif
    if (!want || !real || NSLOT > MAXSLOT) return real;
    if (FAILED(ID3D11DeviceContext_QueryInterface(real, &IID_ID3D11DeviceContext1, (void **)&g_ctxp_real1)) || !g_ctxp_real1) {
        g_ctxp_real1 = NULL;
        return real;
    }
    ID3D11DeviceContext1_Release(g_ctxp_real1);     /* same object: the caller's reference is the one kept */
    g_ring = VirtualAlloc(NULL, RING_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_ring) return real;
    for (i = 0; i < NSLOT; i++) v[i] = (void *)g_thunks[i];
    g_vt.QueryInterface = p_QueryInterface;
#define REC(m) g_vt.m = p_##m
    REC(VSSetConstantBuffers); REC(PSSetConstantBuffers); REC(GSSetConstantBuffers);
    REC(PSSetShaderResources); REC(VSSetShaderResources); REC(PSSetSamplers); REC(VSSetSamplers);
    REC(VSSetConstantBuffers1); REC(PSSetConstantBuffers1); REC(GSSetConstantBuffers1);
    REC(VSSetShader); REC(PSSetShader); REC(GSSetShader);
    REC(IASetInputLayout); REC(IASetPrimitiveTopology); REC(RSSetState); REC(OMSetDepthStencilState);
    REC(Begin); REC(End); REC(OMSetBlendState); REC(IASetVertexBuffers); REC(IASetIndexBuffer);
    REC(OMSetRenderTargets); REC(RSSetViewports); REC(RSSetScissorRects); REC(Draw); REC(DrawIndexed);
    REC(ClearRenderTargetView); REC(ClearDepthStencilView); REC(CopyResource); REC(CopySubresourceRegion);
    REC(ResolveSubresource); REC(Flush); REC(Map); REC(Unmap);
    REC(RSGetState); REC(OMGetDepthStencilState); REC(OMGetBlendState);
    REC(VSGetConstantBuffers); REC(PSGetConstantBuffers); REC(PSGetShaderResources); REC(PSGetSamplers);
    REC(VSGetShader); REC(PSGetShader); REC(IAGetInputLayout); REC(IAGetPrimitiveTopology);
    REC(OMGetRenderTargets); REC(RSGetViewports); REC(RSGetScissorRects); REC(UpdateSubresource);
#undef REC
    g_proxy.lpVtbl = &g_vt;
    t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!t) return real;
    CloseHandle(t);
    _putenv("XBOX_FIX_PUMP_RING=0");    /* a wrap of the vertex ring is a DISCARD: no GPU queries per Map */
    g_on = 1;
    fprintf(stderr, "[CTXT] Direct3D context calls replayed on a second thread (%u vtable slots)\n", (unsigned)NSLOT);
    return (ID3D11DeviceContext *)&g_proxy;
}
