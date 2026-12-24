/* SPDX-License-Identifier: GPL-3.0-only */
/* OpenTricky for Xbox One (developer mode): memcpy, memmove and memcmp.
 *
 * The UWP C runtime import library has none of the three. Without these,
 * mingw-w64 supplies its fallbacks: memcpy and memmove through memcpy_s (a
 * checked call into the CRT DLL for every copy, however small) and memcmp as
 * a loop over single bytes. The renderer copies vertex data and compares
 * state blocks thousands of times a frame; on the console's CPU the byte loop
 * alone was 9 % of the graphics thread.
 *
 * SSE2 only (every x86-64 CPU), unaligned 16-byte steps with an overlapping
 * last step: fast on any size and with no alignment requirement.
 */
#include <stddef.h>
#include <stdint.h>
#include <emmintrin.h>

#define NB __attribute__((no_builtin("memcpy", "memmove", "memcmp", "memset")))

NB void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;

    if (n >= 16) {
        const unsigned char *s_last = s + n - 16;
        unsigned char *d_last = d + n - 16;
        __m128i tail = _mm_loadu_si128((const __m128i *)s_last);
        while (n >= 64) {
            __m128i a = _mm_loadu_si128((const __m128i *)s);
            __m128i b = _mm_loadu_si128((const __m128i *)(s + 16));
            __m128i c = _mm_loadu_si128((const __m128i *)(s + 32));
            __m128i e = _mm_loadu_si128((const __m128i *)(s + 48));
            _mm_storeu_si128((__m128i *)d, a);
            _mm_storeu_si128((__m128i *)(d + 16), b);
            _mm_storeu_si128((__m128i *)(d + 32), c);
            _mm_storeu_si128((__m128i *)(d + 48), e);
            s += 64; d += 64; n -= 64;
        }
        while (n >= 16) {
            _mm_storeu_si128((__m128i *)d, _mm_loadu_si128((const __m128i *)s));
            s += 16; d += 16; n -= 16;
        }
        _mm_storeu_si128((__m128i *)d_last, tail);
        return dst;
    }
    if (n >= 8) {
        uint64_t a, b;
        __builtin_memcpy(&a, s, 8);
        __builtin_memcpy(&b, s + n - 8, 8);
        __builtin_memcpy(d, &a, 8);
        __builtin_memcpy(d + n - 8, &b, 8);
    } else if (n >= 4) {
        uint32_t a, b;
        __builtin_memcpy(&a, s, 4);
        __builtin_memcpy(&b, s + n - 4, 4);
        __builtin_memcpy(d, &a, 4);
        __builtin_memcpy(d + n - 4, &b, 4);
    } else if (n) {
        d[0] = s[0];
        if (n > 1) { d[n - 1] = s[n - 1]; d[n >> 1] = s[n >> 1]; }
    }
    return dst;
}

NB void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;

    if (n < 16 || d <= s || d >= s + n) {
        if (n < 16) {                   /* the small cases of memcpy read everything before they write */
            if (n >= 8) {
                uint64_t a, b;
                __builtin_memcpy(&a, s, 8);
                __builtin_memcpy(&b, s + n - 8, 8);
                __builtin_memcpy(d, &a, 8);
                __builtin_memcpy(d + n - 8, &b, 8);
            } else if (n >= 4) {
                uint32_t a, b;
                __builtin_memcpy(&a, s, 4);
                __builtin_memcpy(&b, s + n - 4, 4);
                __builtin_memcpy(d, &a, 4);
                __builtin_memcpy(d + n - 4, &b, 4);
            } else if (n) {
                unsigned char a = s[0], b = s[n - 1], c = s[n >> 1];
                d[0] = a; d[n - 1] = b; d[n >> 1] = c;
            }
            return dst;
        }
        if (d >= s + n || d + n <= s) return memcpy(dst, src, n);
        {   /* overlapping, destination below the source: forward, 16 at a time,
             * the last block read before the loop can write over it */
            __m128i tail = _mm_loadu_si128((const __m128i *)(s + n - 16));
            unsigned char *d_last = d + n - 16;
            while (n >= 16) {
                __m128i a = _mm_loadu_si128((const __m128i *)s);
                _mm_storeu_si128((__m128i *)d, a);
                s += 16; d += 16; n -= 16;
            }
            _mm_storeu_si128((__m128i *)d_last, tail);
            return dst;
        }
    }
    {   /* overlapping, destination above the source: backward */
        __m128i head = _mm_loadu_si128((const __m128i *)s);
        while (n >= 16) {
            __m128i a = _mm_loadu_si128((const __m128i *)(s + n - 16));
            _mm_storeu_si128((__m128i *)(d + n - 16), a);
            n -= 16;
        }
        _mm_storeu_si128((__m128i *)d, head);
    }
    return dst;
}

NB int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;

    while (n >= 16) {
        __m128i x = _mm_loadu_si128((const __m128i *)p), y = _mm_loadu_si128((const __m128i *)q);
        unsigned m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, y));
        if (m != 0xFFFFu) {
            unsigned i = (unsigned)__builtin_ctz(~m);
            return (int)p[i] - (int)q[i];
        }
        p += 16; q += 16; n -= 16;
    }
    while (n) {
        if (*p != *q) return (int)*p - (int)*q;
        p++; q++; n--;
    }
    return 0;
}
