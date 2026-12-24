/* SPDX-License-Identifier: MIT */
/*
 * mmio_emul.h -- one host instruction touching a trapped MMIO page, emulated.
 *
 * The MMIO apertures (NV2A, MCPX APU, AC'97) are PAGE_NOACCESS: a guest
 * access faults, the handler works out what the faulting host instruction
 * wanted, does it against the device model and steps over it. Each handler
 * knows the handful of forms GCC emits for the runtime's volatile accesses
 * (mov, movzx, a few test/cmp/or/and). Another compiler folds the same
 * accesses differently -- clang turns `if (*reg & 2)` into
 * `test byte ptr [mem], 2` (F6 /0), a form no handler knew, and the fault was
 * then fatal.
 *
 * This is the fallback the handlers call before giving up: a table-driven
 * emulator of every integer instruction with a memory operand a compiler
 * plausibly emits for such code (the ALU group both ways, the immediate
 * groups, test, mov, movzx/movsx/movsxd, inc/dec/not/neg, bt, xchg, and the
 * scalar/vector SSE loads and stores), with the arithmetic flags. It does not
 * replace the handlers' own decoders, whose bookkeeping stays as it is.
 *
 * Header-only (static functions): the three handlers live in three libraries.
 */
#ifndef XBOXRECOMP_MMIO_EMUL_H
#define XBOXRECOMP_MMIO_EMUL_H

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))

#include <windows.h>
#include <stdint.h>
#include <string.h>

typedef struct MmioEmulDev {
    void *user;
    uint64_t (*rd)(void *user, uint32_t off, unsigned size);            /* size 1, 2, 4 or 8 */
    void     (*wr)(void *user, uint32_t off, uint64_t val, unsigned size);
} MmioEmulDev;

static uint64_t *mmio_emul_reg(PCONTEXT c, int r)
{
    switch (r & 15) {
    case 0:  return (uint64_t *)&c->Rax;  case 1:  return (uint64_t *)&c->Rcx;
    case 2:  return (uint64_t *)&c->Rdx;  case 3:  return (uint64_t *)&c->Rbx;
    case 4:  return (uint64_t *)&c->Rsp;  case 5:  return (uint64_t *)&c->Rbp;
    case 6:  return (uint64_t *)&c->Rsi;  case 7:  return (uint64_t *)&c->Rdi;
    case 8:  return (uint64_t *)&c->R8;   case 9:  return (uint64_t *)&c->R9;
    case 10: return (uint64_t *)&c->R10;  case 11: return (uint64_t *)&c->R11;
    case 12: return (uint64_t *)&c->R12;  case 13: return (uint64_t *)&c->R13;
    case 14: return (uint64_t *)&c->R14;  default: return (uint64_t *)&c->R15;
    }
}

static uint64_t mmio_emul_mask(unsigned size)
{
    return size == 8 ? ~0ull : ((1ull << (size * 8)) - 1);
}

/* A register operand of `size` bytes. Without REX, byte registers 4..7 are
 * AH, CH, DH, BH. */
static uint64_t mmio_emul_get(PCONTEXT c, int r, unsigned size, int has_rex)
{
    if (size == 1 && !has_rex && r >= 4 && r <= 7)
        return (*mmio_emul_reg(c, r - 4) >> 8) & 0xFF;
    return *mmio_emul_reg(c, r) & mmio_emul_mask(size);
}

static void mmio_emul_set(PCONTEXT c, int r, unsigned size, int has_rex, uint64_t v)
{
    uint64_t *p;
    if (size == 1 && !has_rex && r >= 4 && r <= 7) {
        p = mmio_emul_reg(c, r - 4);
        *p = (*p & ~0xFF00ull) | ((v & 0xFF) << 8);
        return;
    }
    p = mmio_emul_reg(c, r);
    if (size == 1)      *p = (*p & ~0xFFull) | (v & 0xFF);
    else if (size == 2) *p = (*p & ~0xFFFFull) | (v & 0xFFFF);
    else if (size == 4) *p = v & 0xFFFFFFFFull;     /* a 32-bit write clears the top half */
    else                *p = v;
}

/* Bytes of the ModRM byte, SIB and displacement (the operand is memory). */
static int mmio_emul_modrm_len(const uint8_t *m)
{
    int mod = (m[0] >> 6) & 3, rm = m[0] & 7, len = 1;
    if (mod == 3) return 1;
    if (rm == 4) len++;
    if (mod == 1) len += 1;
    else if (mod == 2) len += 4;
    else if (rm == 5) len += 4;                             /* RIP-relative */
    else if (rm == 4 && (m[1] & 7) == 5) len += 4;          /* SIB, no base */
    return len;
}

#define MMIO_EMUL_CF 0x0001u
#define MMIO_EMUL_PF 0x0004u
#define MMIO_EMUL_AF 0x0010u
#define MMIO_EMUL_ZF 0x0040u
#define MMIO_EMUL_SF 0x0080u
#define MMIO_EMUL_OF 0x0800u

static void mmio_emul_flags_szp(PCONTEXT c, uint64_t r, unsigned size)
{
    uint64_t sign = 1ull << (size * 8 - 1);
    unsigned b = (unsigned)(r & 0xFF), par;
    r &= mmio_emul_mask(size);
    b ^= b >> 4; b ^= b >> 2; b ^= b >> 1;
    par = !(b & 1);
    c->EFlags &= ~(DWORD)(MMIO_EMUL_ZF | MMIO_EMUL_SF | MMIO_EMUL_PF);
    if (!r)       c->EFlags |= MMIO_EMUL_ZF;
    if (r & sign) c->EFlags |= MMIO_EMUL_SF;
    if (par)      c->EFlags |= MMIO_EMUL_PF;
}

/* The ALU operations by their /digit: add or adc sbb and sub xor cmp.
 * Returns the result (cmp: the left operand, unchanged) and sets the flags. */
static uint64_t mmio_emul_alu(PCONTEXT c, int op, uint64_t a, uint64_t b, unsigned size)
{
    uint64_t mask = mmio_emul_mask(size), sign = 1ull << (size * 8 - 1), r;
    unsigned cin = (c->EFlags & MMIO_EMUL_CF) ? 1u : 0u;
    int cf = 0, of = 0, af = 0;
    a &= mask; b &= mask;
    switch (op) {
    case 0: case 2:                                         /* add, adc */
        if (op == 0) cin = 0;
        r = (a + b + cin) & mask;
        cf = (r < a) || (cin && r == a);
        of = ((~(a ^ b)) & (a ^ r) & sign) != 0;
        af = ((a ^ b ^ r) & 0x10) != 0;
        break;
    case 3: case 5: case 7:                                 /* sbb, sub, cmp */
        if (op != 3) cin = 0;
        r = (a - b - cin) & mask;
        cf = (a < b) || (cin && a == b);
        of = ((a ^ b) & (a ^ r) & sign) != 0;
        af = ((a ^ b ^ r) & 0x10) != 0;
        break;
    case 1:  r = a | b; break;
    case 4:  r = a & b; break;
    default: r = a ^ b; break;                              /* 6: xor */
    }
    c->EFlags &= ~(DWORD)(MMIO_EMUL_CF | MMIO_EMUL_OF | MMIO_EMUL_AF);
    if (cf) c->EFlags |= MMIO_EMUL_CF;
    if (of) c->EFlags |= MMIO_EMUL_OF;
    if (af) c->EFlags |= MMIO_EMUL_AF;
    mmio_emul_flags_szp(c, r, size);
    return op == 7 ? a : r;
}

/* XMM register i of the context. */
static M128A *mmio_emul_xmm(PCONTEXT c, int i) { return &c->Xmm0 + (i & 15); }

/*
 * Emulates the instruction at ctx->Rip, whose memory operand is `off` in the
 * device, and steps Rip over it. FALSE (nothing changed) for an instruction
 * it does not know.
 */
static BOOL mmio_emulate(PCONTEXT ctx, uint32_t off, const MmioEmulDev *dev)
{
    const uint8_t *ip = (const uint8_t *)ctx->Rip, *op;
    int n = 0, has_66 = 0, rep = 0, rex = 0, has_rex = 0;
    int rex_w, rex_r, reg, digit, mlen;
    unsigned size;
    uint64_t a, b, r;

    for (;;) {
        uint8_t p = ip[n];
        if (p == 0x66) { has_66 = 1; n++; }
        else if (p == 0xF2 || p == 0xF3) { rep = p; n++; }
        else if (p == 0x2E || p == 0x3E || p == 0x26 || p == 0x36 || p == 0x64 || p == 0x65) n++;
        else if (p >= 0x40 && p <= 0x4F) { rex = p; has_rex = 1; n++; break; }     /* REX is last */
        else break;
    }
    rex_w = rex & 8;
    rex_r = rex & 4;
    op = ip + n;
    size = rex_w ? 8u : has_66 ? 2u : 4u;

    /* ── one-byte opcodes with ModRM ── */
    if (op[0] != 0x0F) {
        uint8_t o = op[0];
        if ((op[1] >> 6) == 3) return FALSE;                /* no memory operand: not ours */
        mlen = mmio_emul_modrm_len(op + 1);
        reg = ((op[1] >> 3) & 7) | (rex_r ? 8 : 0);
        digit = (op[1] >> 3) & 7;

        /* ALU r/m, r (00/01 ...) and r, r/m (02/03 ...) */
        if (o < 0x40 && (o & 7) < 4) {
            int alu = o >> 3;
            if (!(o & 1)) size = 1;
            a = dev->rd(dev->user, off, size);
            b = mmio_emul_get(ctx, reg, size, has_rex);
            if (o & 2) {                                    /* reg is the destination */
                r = mmio_emul_alu(ctx, alu, b, a, size);
                if (alu != 7) mmio_emul_set(ctx, reg, size, has_rex, r);
            } else {
                r = mmio_emul_alu(ctx, alu, a, b, size);
                if (alu != 7) dev->wr(dev->user, off, r, size);
            }
            ctx->Rip += n + 1 + mlen;
            return TRUE;
        }
        switch (o) {
        case 0x63:                                          /* movsxd r, r/m32 */
            a = dev->rd(dev->user, off, 4) & 0xFFFFFFFFull;
            mmio_emul_set(ctx, reg, size, has_rex, size == 8 ? (uint64_t)(int64_t)(int32_t)a : a);
            ctx->Rip += n + 1 + mlen;
            return TRUE;
        case 0x80: case 0x81: case 0x83: {                  /* ALU r/m, imm */
            int ilen;
            if (o == 0x80) size = 1;
            ilen = (o == 0x81) ? (size == 2 ? 2 : 4) : 1;
            if (o == 0x81) b = size == 2 ? *(const uint16_t *)(op + 1 + mlen)
                                         : (uint64_t)(int64_t)*(const int32_t *)(op + 1 + mlen);
            else           b = (uint64_t)(int64_t)*(const int8_t *)(op + 1 + mlen);
            a = dev->rd(dev->user, off, size);
            r = mmio_emul_alu(ctx, digit, a, b, size);
            if (digit != 7) dev->wr(dev->user, off, r, size);
            ctx->Rip += n + 1 + mlen + ilen;
            return TRUE;
        }
        case 0x84: case 0x85:                               /* test r/m, r */
            if (o == 0x84) size = 1;
            a = dev->rd(dev->user, off, size);
            b = mmio_emul_get(ctx, reg, size, has_rex);
            mmio_emul_alu(ctx, 4, a, b, size);
            ctx->Rip += n + 1 + mlen;
            return TRUE;
        case 0x86: case 0x87:                               /* xchg r/m, r */
            if (o == 0x86) size = 1;
            a = dev->rd(dev->user, off, size);
            b = mmio_emul_get(ctx, reg, size, has_rex);
            dev->wr(dev->user, off, b, size);
            mmio_emul_set(ctx, reg, size, has_rex, a);
            ctx->Rip += n + 1 + mlen;
            return TRUE;
        case 0x88: case 0x89:                               /* mov r/m, r */
            if (o == 0x88) size = 1;
            dev->wr(dev->user, off, mmio_emul_get(ctx, reg, size, has_rex), size);
            ctx->Rip += n + 1 + mlen;
            return TRUE;
        case 0x8A: case 0x8B:                               /* mov r, r/m */
            if (o == 0x8A) size = 1;
            mmio_emul_set(ctx, reg, size, has_rex, dev->rd(dev->user, off, size));
            ctx->Rip += n + 1 + mlen;
            return TRUE;
        case 0xC6: case 0xC7: {                             /* mov r/m, imm */
            int ilen;
            if (digit != 0) return FALSE;
            if (o == 0xC6) size = 1;
            ilen = size == 1 ? 1 : size == 2 ? 2 : 4;
            b = size == 1 ? op[1 + mlen] : size == 2 ? *(const uint16_t *)(op + 1 + mlen)
                          : (uint64_t)(int64_t)*(const int32_t *)(op + 1 + mlen);
            dev->wr(dev->user, off, b & mmio_emul_mask(size), size);
            ctx->Rip += n + 1 + mlen + ilen;
            return TRUE;
        }
        case 0xF6: case 0xF7: {                             /* test imm, not, neg */
            int ilen = 0;
            if (o == 0xF6) size = 1;
            a = dev->rd(dev->user, off, size);
            if (digit == 0 || digit == 1) {
                ilen = size == 1 ? 1 : size == 2 ? 2 : 4;
                b = size == 1 ? op[1 + mlen] : size == 2 ? *(const uint16_t *)(op + 1 + mlen)
                              : (uint64_t)(int64_t)*(const int32_t *)(op + 1 + mlen);
                mmio_emul_alu(ctx, 4, a, b, size);
            } else if (digit == 2) {
                dev->wr(dev->user, off, ~a & mmio_emul_mask(size), size);
            } else if (digit == 3) {
                r = mmio_emul_alu(ctx, 5, 0, a, size);
                dev->wr(dev->user, off, r, size);
            } else {
                return FALSE;                               /* mul, div: never on a register */
            }
            ctx->Rip += n + 1 + mlen + ilen;
            return TRUE;
        }
        case 0xFE: case 0xFF: {                             /* inc, dec (CF untouched) */
            DWORD cf = ctx->EFlags & MMIO_EMUL_CF;
            if (digit > 1) return FALSE;
            if (o == 0xFE) size = 1;
            a = dev->rd(dev->user, off, size);
            r = mmio_emul_alu(ctx, digit == 0 ? 0 : 5, a, 1, size);
            ctx->EFlags = (ctx->EFlags & ~(DWORD)MMIO_EMUL_CF) | cf;
            dev->wr(dev->user, off, r, size);
            ctx->Rip += n + 1 + mlen;
            return TRUE;
        }
        default:
            return FALSE;
        }
    }

    /* ── two-byte opcodes (0F xx) ── */
    {
        uint8_t o = op[1];
        if ((op[2] >> 6) == 3) return FALSE;
        mlen = mmio_emul_modrm_len(op + 2);
        reg = ((op[2] >> 3) & 7) | (rex_r ? 8 : 0);
        digit = (op[2] >> 3) & 7;

        switch (o) {
        case 0xB6: case 0xB7:                               /* movzx */
            a = dev->rd(dev->user, off, o == 0xB6 ? 1 : 2) & (o == 0xB6 ? 0xFFu : 0xFFFFu);
            mmio_emul_set(ctx, reg, size, has_rex, a);
            ctx->Rip += n + 2 + mlen;
            return TRUE;
        case 0xBE: case 0xBF:                               /* movsx */
            a = dev->rd(dev->user, off, o == 0xBE ? 1 : 2);
            a = o == 0xBE ? (uint64_t)(int64_t)(int8_t)a : (uint64_t)(int64_t)(int16_t)a;
            mmio_emul_set(ctx, reg, size, has_rex, a & mmio_emul_mask(size));
            ctx->Rip += n + 2 + mlen;
            return TRUE;
        case 0xA3:                                          /* bt r/m, r */
            a = dev->rd(dev->user, off, size);
            b = mmio_emul_get(ctx, reg, size, has_rex) & (size * 8 - 1);
            ctx->EFlags = (ctx->EFlags & ~(DWORD)MMIO_EMUL_CF) | (((a >> b) & 1) ? MMIO_EMUL_CF : 0);
            ctx->Rip += n + 2 + mlen;
            return TRUE;
        case 0xBA:                                          /* bt r/m, imm8 */
            if (digit != 4) return FALSE;
            a = dev->rd(dev->user, off, size);
            b = op[2 + mlen] & (size * 8 - 1);
            ctx->EFlags = (ctx->EFlags & ~(DWORD)MMIO_EMUL_CF) | (((a >> b) & 1) ? MMIO_EMUL_CF : 0);
            ctx->Rip += n + 2 + mlen + 1;
            return TRUE;

        /* SSE loads: the rest of the register is cleared by the scalar forms */
        case 0x10: case 0x28: case 0x6F: case 0x6E: case 0x7E: case 0x11: case 0x29: case 0x7F: case 0xD6: {
            M128A *x = mmio_emul_xmm(ctx, reg);
            unsigned bytes;
            int store;
            if (o == 0x10 || o == 0x11) {                   /* movups/movss/movupd/movsd */
                bytes = rep == 0xF3 ? 4u : rep == 0xF2 ? 8u : 16u;
                store = o == 0x11;
            } else if (o == 0x28 || o == 0x29) {            /* movaps/movapd */
                bytes = 16; store = o == 0x29;
            } else if (o == 0x6F || o == 0x7F) {            /* movdqa/movdqu (not the MMX movq) */
                if (!has_66 && rep != 0xF3) return FALSE;
                bytes = 16; store = o == 0x7F;
            } else if (o == 0x6E) {                         /* movd/movq xmm, r/m */
                if (!has_66) return FALSE;
                bytes = rex_w ? 8u : 4u; store = 0;
            } else if (o == 0x7E) {                         /* movd r/m, xmm; F3: movq xmm, m64 */
                if (rep == 0xF3) { bytes = 8; store = 0; }
                else if (has_66) { bytes = rex_w ? 8u : 4u; store = 1; }
                else return FALSE;
            } else {                                        /* D6: movq m64, xmm */
                if (!has_66) return FALSE;
                bytes = 8; store = 1;
            }
            if (store) {
                if (bytes == 16) {
                    dev->wr(dev->user, off, x->Low, 8);
                    dev->wr(dev->user, off + 8, (uint64_t)x->High, 8);
                } else {
                    dev->wr(dev->user, off, x->Low & mmio_emul_mask(bytes), bytes);
                }
            } else {
                if (bytes == 16) {
                    x->Low  = dev->rd(dev->user, off, 8);
                    x->High = (LONGLONG)dev->rd(dev->user, off + 8, 8);
                } else {
                    x->Low  = dev->rd(dev->user, off, bytes) & mmio_emul_mask(bytes);
                    x->High = 0;
                }
            }
            ctx->Rip += n + 2 + mlen;
            return TRUE;
        }
        default:
            return FALSE;
        }
    }
}

#endif /* _WIN32 && x86-64 */
#endif /* XBOXRECOMP_MMIO_EMUL_H */
