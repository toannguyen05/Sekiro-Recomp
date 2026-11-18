// Native replacements for guest functions (tools/native.txt), the mechanism DOOM uses for memcpy and zlib
// (framework/runtime/native.c): the translator turns F_<addr> into a call to N_<name>, which takes the Win64
// arguments from c and returns in rax; the wrapper does the guest `ret`.
#include "rt.h"
#include <string.h>

// OpenSSL's bn_mul_mont(rp, ap, bp, np, n0, num) (x86_64-mont.pl, at its Win64 entry): rp = ap * bp / R mod np,
// R = 2^(64 num), n0[0] = -1/np mod 2^64. The game decrypts its archive headers with RSA at startup; with the
// translated assembly (its 4x/8x paths enter other functions halfway) the Dantelion heap then panicked on a
// corrupted block next to the bignum buffers. This is word-by-word Montgomery multiplication (CIOS), the same
// result in plain C. rp may alias ap or bp: it is written last. Returns 1 (done), as the assembly does.
void N_bn_mul_mont(CPU *c) {
    uint64_t *rp = PTR(A0); const uint64_t *ap = PTR(A1), *bp = PTR(A2), *np = PTR(A3);
    uint64_t n0 = rd64(AN(4));
    int num = (int)(uint32_t)AN(5);
    if (num <= 0 || num > 1024) { RET(0); return; }   // 0: the caller falls back to its generic code
    uint64_t t[num + 2], r[num];
    memset(t, 0, sizeof t);
    for (int i = 0; i < num; i++) {
        unsigned __int128 s; uint64_t carry = 0, bi = bp[i];
        for (int j = 0; j < num; j++) {   // t += ap * bp[i]
            s = (unsigned __int128)ap[j] * bi + t[j] + carry;
            t[j] = (uint64_t)s; carry = (uint64_t)(s >> 64);
        }
        s = (unsigned __int128)t[num] + carry;
        t[num] = (uint64_t)s; t[num + 1] = (uint64_t)(s >> 64);
        uint64_t m = t[0] * n0;           // t += m * np clears the low word; then shift t down one word
        s = (unsigned __int128)m * np[0] + t[0]; carry = (uint64_t)(s >> 64);
        for (int j = 1; j < num; j++) {
            s = (unsigned __int128)m * np[j] + t[j] + carry;
            t[j - 1] = (uint64_t)s; carry = (uint64_t)(s >> 64);
        }
        s = (unsigned __int128)t[num] + carry;
        t[num - 1] = (uint64_t)s;
        t[num] = t[num + 1] + (uint64_t)(s >> 64);
    }
    uint64_t borrow = 0;                  // t < 2 np: subtract np once when t >= np
    for (int j = 0; j < num; j++) {
        uint64_t d1 = t[j] - np[j], b1 = t[j] < np[j];
        r[j] = d1 - borrow;
        borrow = b1 | (d1 < borrow);
    }
    memcpy(rp, (t[num] || !borrow) ? r : t, (size_t)num * 8);
    RET(1);
}

// ---- MSVC C runtime memory and string routines (statically linked: VS2017 vcruntime and UCRT, x64) ----
// Identified by their code. The CPU the guest sees (rt.c cpu_cpuid) has SSE2..SSE4.1 but no SSE4.2, AVX or ERMS,
// so __isa_available_init leaves __isa_available at 1 and __favor without its fast-strings bit: the CRT runs its
// SSE2 paths (no rep movsb/stosb; the SSE4.2 pcmpistri paths of strrchr, strstr, wcsstr and wcsrchr are never
// taken, and couldn't be: pcmpistri isn't translated). Each replacement returns exactly what that path returns,
// including the upper half of rax, and leaves every other guest register alone. Checked on the PC against the
// translated routines on random cases (lengths, alignments, overlaps, values with high bits, page ends).
// Guest pointers are host pointers. Like the guest routines, the host's never read into a page past the bytes they
// must examine (the end of a string, n), so no access can fault that didn't before. Ordering against other threads comes from the guest's own locks and flags (release stores, acquire loads),
// which also order these plain accesses; none of these routines is a synchronization point by itself.
typedef uint16_t crt_wchar __attribute__((aligned(1)));   // a UTF-16 unit (wchar_t is 16-bit), maybe misaligned
#define CRT_SIGN32(r) ((r) < 0 ? 0xFFFFFFFFull : (uint64_t)((r) > 0))   // sbb eax,eax / or eax,1: -1 in eax only
#define CRT_SIGN64(r) ((r) < 0 ? ~0ull : (uint64_t)((r) > 0))           // sbb rax,rax / or rax,1: -1 in all of rax

// memcpy and memmove: one routine (memcpy.asm), which copies overlapping ranges correctly either way. Returns dst.
void N_crt_memmove(CPU *c) { if (A2) memmove(PTR(A0), PTR(A1), (size_t)A2); RET(A0); }
// memset (memset.asm): the low byte of the int value. Returns dst.
void N_crt_memset(CPU *c) { if (A2) memset(PTR(A0), (uint8_t)A1, (size_t)A2); RET(A0); }
// memcmp (memcmp.asm): unsigned bytes; -1, 0 or 1.
void N_crt_memcmp(CPU *c) { int r = A2 ? memcmp(PTR(A0), PTR(A1), (size_t)A2) : 0; RET(CRT_SIGN32(r)); }
// memchr: the low byte of the int value; NULL when n is 0 or nothing matches.
void N_crt_memchr(CPU *c) { RET(A2 ? memchr(PTR(A0), (uint8_t)A1, (size_t)A2) : NULL); }
// strchr (vcruntime strchr.c, SSE2): the low byte of c; c == 0 finds the terminator.
void N_crt_strchr(CPU *c) { RET(strchr(PTR(A0), (uint8_t)A1)); }
// strrchr (strrchr.c, SSE2 path): c == 0 (the whole int) finds the terminator; otherwise the last byte equal to the
// low byte of c before the terminator, so a c whose low byte is 0 (0x100) finds nothing.
void N_crt_strrchr(CPU *c) {
    const char *s = PTR(A0);
    uint32_t ch = (uint32_t)A1;
    if (!ch) RET(s + strlen(s));
    else RET((uint8_t)ch ? strrchr(s, (uint8_t)ch) : NULL);
}
// strstr (strstr.c, SSE2 path): the first occurrence; an empty needle gives the haystack.
void N_crt_strstr(CPU *c) { RET(strstr(PTR(A0), PTR(A1))); }
// strcmp and strncmp (UCRT strcmp.asm, strncmp.asm): unsigned bytes; -1 (all of rax), 0 or 1.
void N_crt_strcmp(CPU *c) { int r = strcmp(PTR(A0), PTR(A1)); RET(CRT_SIGN64(r)); }
void N_crt_strncmp(CPU *c) { int r = A2 ? strncmp(PTR(A0), PTR(A1), (size_t)A2) : 0; RET(CRT_SIGN64(r)); }
// The game's own out-of-line copies of the strcmp and strlen intrinsics (leaf functions in its string library,
// next to its strncmp/strstr/strchr thunks into the CRT): strcmp gives -1 (eax only), 0 or 1.
void N_dl_strcmp(CPU *c) { int r = strcmp(PTR(A0), PTR(A1)); RET(CRT_SIGN32(r)); }
void N_dl_strlen(CPU *c) { RET(strlen(PTR(A0))); }
// wcschr (wcschr.c, SSE2): the first unit equal to c, c == 0 finding the terminator.
void N_crt_wcschr(CPU *c) {
    const crt_wchar *s = PTR(A0);
    uint16_t ch = (uint16_t)A1;
    for (;; s++) {
        uint16_t u = *s;
        if (u == ch) { RET(s); return; }
        if (!u) { RET(0); return; }
    }
}
// wcsrchr (wcsrchr.c, the path without SSE4.2): the last unit equal to c, c == 0 finding the terminator.
void N_crt_wcsrchr(CPU *c) {
    const crt_wchar *s = PTR(A0), *r = NULL;
    uint16_t ch = (uint16_t)A1;
    for (;; s++) {
        uint16_t u = *s;
        if (u == ch) r = s;
        if (!u) break;
    }
    RET(r);
}
// wcsstr (wcsstr.c, SSE2 path): the first occurrence; an empty needle gives the haystack.
void N_crt_wcsstr(CPU *c) {
    const crt_wchar *h = PTR(A0), *n = PTR(A1);
    if (!*n) { RET(h); return; }
    for (; *h; h++) {
        if (*h != *n) continue;
        const crt_wchar *p = h, *q = n;
        while (*q && *p == *q) { p++; q++; }
        if (!*q) { RET(h); return; }
    }
    RET(0);
}
// wcsncmp (UCRT): while (--n && *a && *a == *b) a++, b++; return *a - *b (as int, in eax); 0 when n is 0.
void N_crt_wcsncmp(CPU *c) {
    const crt_wchar *a = PTR(A0), *b = PTR(A1);
    uint64_t n = A2;
    if (!n) { RET(0); return; }
    while (--n && *a && *a == *b) { a++; b++; }
    RET((uint32_t)((int)*a - (int)*b));
}
