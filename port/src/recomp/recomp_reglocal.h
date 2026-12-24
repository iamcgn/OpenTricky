/* Register-local mode for the translated code (tools/reglocal.py).
 *
 * The guest registers are thread-local globals; every use of one costs a TLS
 * lookup plus a memory access, and no value can stay in a host register
 * across a guest memory write. In this mode each translated function works
 * on local copies and only synchronises with the globals where control
 * leaves it: calls, indirect calls and returns. Included after every other
 * header of a chunk, so only the function bodies see the local names. */
#ifndef RECOMP_REGLOCAL_H
#define RECOMP_REGLOCAL_H

#undef eax
#undef ecx
#undef edx
#undef esp
#undef ebx
#undef esi
#undef edi

/* The registers stay the thread-local block, reached through one pointer
 * taken at entry: no TLS lookup per use, nothing to synchronise at calls.
 * (Local copies synchronised at every call measured slower on the Xbox One.) */
#define RL_ENTER uint32_t *const _rl = g_regs
#define eax _rl[0]
#define ecx _rl[1]
#define edx _rl[2]
#define esp _rl[3]
#define ebx _rl[4]
#define esi _rl[5]
#define edi _rl[6]
#define RL_OUT ((void)0)
#define RL_IN  ((void)0)
#define RL_CALL(f) (RL_OUT, f(), RL_IN)
#define RL_RET do { RL_OUT; return; } while (0)

#undef RECOMP_ICALL
#define RECOMP_ICALL(xbox_va) do { \
    uint32_t _va = (uint32_t)(xbox_va); \
    g_icall_trace[g_icall_trace_idx & (ICALL_TRACE_SIZE-1)] = _va; \
    g_icall_trace_idx++; \
    g_icall_count++; \
    if (_va >= 0x00400000 && _va < 0xFE000000) { esp += 4; eax = 0; break; } \
    void (*_fn)(void) = recomp_resolve_icall(_va); \
    if (_fn) { RL_OUT; _fn(); RL_IN; } \
    else { esp += 4; eax = 0; } \
} while(0)

#undef RECOMP_ICALL_SAFE
#define RECOMP_ICALL_SAFE(xbox_va, saved_esp) do { \
    uint32_t _va = (uint32_t)(xbox_va); \
    g_icall_trace[g_icall_trace_idx & (ICALL_TRACE_SIZE-1)] = _va; \
    g_icall_trace_idx++; \
    g_icall_count++; \
    if (_va >= 0x00400000 && _va < 0xFE000000) { esp = (saved_esp); eax = 0; break; } \
    void (*_fn)(void) = recomp_resolve_icall(_va); \
    if (_fn) { RL_OUT; _fn(); RL_IN; } \
    else { esp = (saved_esp); eax = 0; recomp_icall_miss_log_at(_va, __FILE__, __LINE__); } \
} while(0)

#undef RECOMP_ITAIL
#define RECOMP_ITAIL(xbox_va) do { \
    uint32_t _va = (uint32_t)(xbox_va); \
    void (*_fn)(void) = recomp_resolve_icall(_va); \
    if (_fn) { RL_OUT; _fn(); RL_IN; } \
    else { eax = 0; recomp_icall_miss_log_at(_va, __FILE__, __LINE__); } \
} while(0)

#ifdef HUD_READ_TOGO
#undef HUD_READ_TOGO
#define HUD_READ_TOGO() RL_CALL(sub_00031FC0)
#endif

#endif /* RECOMP_REGLOCAL_H */
