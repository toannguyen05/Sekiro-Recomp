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
