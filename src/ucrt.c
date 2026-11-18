// The Universal CRT (api-ms-win-crt-*.dll) for translated DLLs built with MinGW-w64 against UCRT: what DXVK's
// d3d11.dll and dxgi.dll import (milestone M3). The game itself links its CRT statically and needs none of this.
// Windows types: long is 32-bit and wchar_t 16-bit (UTF-16). FILE* is opaque to the guest and here is the host's
// FILE*; file descriptors are the host's. Guest memory is host memory, so pointers pass through.
#include "rt.h"
#include "game.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>

void I_kernel32_dll_CreateThread(CPU *c);
void I_kernel32_dll_ExitThread(CPU *c);

#define CRT(set, name) void I_api_ms_win_crt_##set##_l1_1_0_dll_##name(CPU *c)

// errno as the guest sees it (_errno() returns its address), set from the host's after a failing call, with the
// host value mapped to the Windows one
static __thread int crt_errno;
static void crt_fail(int host) {
    int w;
    switch (host) {
    case EPERM: w = 1; break;   case ENOENT: w = 2; break;  case EINTR: w = 4; break;   case EIO: w = 5; break;
    case EBADF: w = 9; break;   case EAGAIN: w = 11; break; case ENOMEM: w = 12; break; case EACCES: w = 13; break;
    case EEXIST: w = 17; break; case ENOTDIR: w = 20; break; case EISDIR: w = 21; break; case EINVAL: w = 22; break;
    case EMFILE: w = 24; break; case ENOSPC: w = 28; break; case ESPIPE: w = 29; break; case EROFS: w = 30; break;
    case EDOM: w = 33; break;   case ERANGE: w = 34; break; case EILSEQ: w = 42; break; default: w = host; break;
    }
    crt_errno = w;
}

static void log_once(const char *what) {
    static const char *seen[64]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == what) return;
    if (n < 64) seen[n++] = what;
    rt_log("[ucrt] %s\n", what);
}

// ---------------- heap: the host allocator (guest pointers are host pointers) ----------------
static uint64_t alloc_result(void *p) { if (!p) crt_fail(ENOMEM); return G(p); }
CRT(heap, malloc) { RET(alloc_result(malloc(A0 ? A0 : 1))); }
CRT(heap, calloc) { RET(alloc_result(calloc(A0 ? A0 : 1, A1 ? A1 : 1))); }
CRT(heap, realloc) { RET(alloc_result(realloc(PTR(A0), A1 ? A1 : 1))); }
CRT(heap, free) { free(PTR(A0)); }
CRT(heap, _aligned_malloc) {   // (size, alignment)
    void *p = NULL; size_t al = A1 < sizeof(void *) ? sizeof(void *) : A1;
    if (posix_memalign(&p, al, A0 ? A0 : 1)) p = NULL;
    RET(alloc_result(p));
}
CRT(heap, _aligned_free) { free(PTR(A0)); }

// ---------------- strings ----------------
CRT(private, memchr) { RET(G(memchr(PTR(A0), (int)A1, A2))); }
CRT(private, memcmp) { RET((uint32_t)memcmp(PTR(A0), PTR(A1), A2)); }
CRT(private, memcpy) { memcpy(PTR(A0), PTR(A1), A2); RET(A0); }
CRT(private, memmove) { memmove(PTR(A0), PTR(A1), A2); RET(A0); }
CRT(private, strchr) { RET(G(strchr(PTR(A0), (int)(char)A1))); }
CRT(string, memset) { memset(PTR(A0), (int)A1, A2); RET(A0); }
CRT(string, strlen) { RET(strlen(PTR(A0))); }
CRT(string, strnlen) { RET(strnlen(PTR(A0), A1)); }
CRT(string, strcmp) { RET((uint32_t)strcmp(PTR(A0), PTR(A1))); }
CRT(string, strncmp) { RET((uint32_t)strncmp(PTR(A0), PTR(A1), A2)); }
CRT(string, strcoll) { RET((uint32_t)strcmp(PTR(A0), PTR(A1))); }   // "C" locale
CRT(string, strncpy) { strncpy(PTR(A0), PTR(A1), A2); RET(A0); }
CRT(string, _strdup) { RET(A0 ? G(strdup(PTR(A0))) : 0); }
CRT(string, strxfrm) {   // (dst, src, n): "C" locale, the string itself
    size_t len = strlen(PTR(A1));
    if (A0 && A2 > len) memcpy(PTR(A0), PTR(A1), len + 1);
    RET(len);
}
// UTF-16
static const uint16_t *W(uint64_t a) { return PTR(a); }
static uint16_t wlow(uint16_t ch) { return (uint16_t)towlower((wint_t)ch); }
CRT(string, wcslen) { RET(w16len(W(A0))); }
CRT(string, wcsnlen) { size_t n = 0; const uint16_t *s = W(A0); while (n < A1 && s[n]) n++; RET(n); }
CRT(string, wcscmp) {
    const uint16_t *a = W(A0), *b = W(A1);
    while (*a && *a == *b) { a++; b++; }
    RET((uint32_t)(*a < *b ? -1 : *a > *b));
}
CRT(string, wcscoll) { I_api_ms_win_crt_string_l1_1_0_dll_wcscmp(c); }
CRT(string, _wcsicmp) {
    const uint16_t *a = W(A0), *b = W(A1);
    while (*a && wlow(*a) == wlow(*b)) { a++; b++; }
    RET((uint32_t)(wlow(*a) < wlow(*b) ? -1 : wlow(*a) > wlow(*b)));
}
CRT(string, wcsxfrm) {   // (dst, src, n)
    size_t len = w16len(W(A1));
    if (A0 && A2 > len) memcpy(PTR(A0), PTR(A1), 2 * (len + 1));
    RET(len);
}
CRT(string, towlower) { RET((uint16_t)towlower((wint_t)(uint16_t)A0)); }
CRT(string, towupper) { RET((uint16_t)towupper((wint_t)(uint16_t)A0)); }
// ctype masks: _UPPER 1, _LOWER 2, _DIGIT 4, _SPACE 8, _PUNCT 0x10, _CONTROL 0x20, _BLANK 0x40, _HEX 0x80, _ALPHA 0x100
static uint32_t wclass(wint_t ch) {
    uint32_t m = 0;
    if (iswupper(ch)) m |= 1;
    if (iswlower(ch)) m |= 2;
    if (iswdigit(ch)) m |= 4;
    if (iswspace(ch)) m |= 8;
    if (iswpunct(ch)) m |= 0x10;
    if (iswcntrl(ch)) m |= 0x20;
    if (ch == ' ' || ch == '\t') m |= 0x40;
    if (iswxdigit(ch)) m |= 0x80;
    if (iswalpha(ch)) m |= 0x100;
    return m;
}
CRT(string, iswctype) { RET((wclass((wint_t)(uint16_t)A0) & (uint32_t)A1) != 0); }
CRT(string, wctype) {
    static const struct { const char *name; uint16_t mask; } t[] = {
        { "upper", 0x1 }, { "lower", 0x2 }, { "digit", 0x4 }, { "space", 0x8 }, { "punct", 0x10 }, { "cntrl", 0x20 },
        { "blank", 0x40 }, { "xdigit", 0x80 }, { "alpha", 0x103 }, { "alnum", 0x107 }, { "graph", 0x117 },
        { "print", 0x157 } };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(PTR(A0), t[i].name)) { RET(t[i].mask); return; }
    RET(0);
}

// ---------------- conversions ("C" locale: one byte is one UTF-16 unit, Latin-1) ----------------
CRT(convert, btowc) { RET((int32_t)A0 == -1 ? 0xFFFF : (uint8_t)A0); }
CRT(convert, wctob) { RET((uint16_t)A0 < 0x100 ? (uint64_t)(uint16_t)A0 : (uint64_t)(int64_t)-1); }
CRT(convert, mbrtowc) {   // (pwc, s, n, state)
    if (!A1) { RET(0); return; }
    if (!A2) { RET((uint64_t)-2); return; }
    uint8_t ch = rd8(A1);
    if (A0) wr16(A0, ch);
    RET(ch ? 1 : 0);
}
CRT(convert, mbsrtowcs) {   // (dst, &src, len, state)
    uint64_t src = rd64(A1), n = 0;
    for (;; n++) {
        uint8_t ch = rd8(src + n);
        if (A0 && n >= A2) break;
        if (A0) wr16(A0 + 2 * n, ch);
        if (!ch) { if (A0) wr64(A1, 0); RET(n); return; }
    }
    wr64(A1, src + n);
    RET(n);
}
CRT(convert, wcrtomb) {   // (s, wc, state)
    if (!A0) { RET(1); return; }
    if ((uint16_t)A1 > 0xFF) { crt_fail(EILSEQ); RET((uint64_t)-1); return; }
    wr8(A0, (uint8_t)A1);
    RET(1);
}
// strtoul: unsigned long is 32-bit. As in the UCRT, the magnitude is checked against ULONG_MAX before the sign is
// applied: "-1" is 0xFFFFFFFF, while "-4294967296" overflows (0xFFFFFFFF, ERANGE).
CRT(convert, strtoul) {
    const char *s = PTR(A0), *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = *p == '-';
    char *end;
    errno = 0;
    unsigned long long v = strtoull(s, &end, (int)A2);   // strtoull has already applied the sign
    int herr = errno;
    if (A1) wr64(A1, G(end));
    unsigned long long mag = neg ? 0 - v : v;
    if (herr == ERANGE || mag > 0xFFFFFFFFull) { crt_fail(ERANGE); RET(0xFFFFFFFFu); return; }
    RET((uint32_t)v);
}

// ---------------- environment, locale, time, random ----------------
CRT(environment, getenv) { RET(G(getenv(PTR(A0)))); }
CRT(locale, setlocale) { static const char C_[] = "C"; RET(G(C_)); }   // the "C" locale only
CRT(locale, ___mb_cur_max_func) { RET(1); }
static const char lc_dot[] = ".", lc_none[] = "";
static const uint16_t lcw_dot[] = { '.', 0 }, lcw_none[] = { 0 };
static const struct {   // Windows struct lconv
    const char *decimal_point, *thousands_sep, *grouping, *int_curr_symbol, *currency_symbol, *mon_decimal_point,
               *mon_thousands_sep, *mon_grouping, *positive_sign, *negative_sign;
    char int_frac_digits, frac_digits, p_cs_precedes, p_sep_by_space, n_cs_precedes, n_sep_by_space, p_sign_posn,
         n_sign_posn;
    const uint16_t *w_decimal_point, *w_thousands_sep, *w_int_curr_symbol, *w_currency_symbol,
                   *w_mon_decimal_point, *w_mon_thousands_sep, *w_positive_sign, *w_negative_sign;
} win_lconv = {
    lc_dot, lc_none, lc_none, lc_none, lc_none, lc_none, lc_none, lc_none, lc_none, lc_none,
    CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
    lcw_dot, lcw_none, lcw_none, lcw_none, lcw_none, lcw_none, lcw_none, lcw_none };
CRT(locale, localeconv) { RET(G(&win_lconv)); }
// struct tm: the same nine ints on both sides (the host's has more fields after them)
static void win_tm(uint64_t p, struct tm *t) {
    memset(t, 0, sizeof *t);
    int *f[9] = { &t->tm_sec, &t->tm_min, &t->tm_hour, &t->tm_mday, &t->tm_mon, &t->tm_year, &t->tm_wday, &t->tm_yday, &t->tm_isdst };
    for (int i = 0; i < 9; i++) *f[i] = (int32_t)rd32(p + 4 * (uint64_t)i);
}
CRT(time, strftime) {   // (s, max, fmt, tm)
    struct tm t; win_tm(A3, &t);
    RET(strftime(PTR(A0), A1, PTR(A2), &t));
}
CRT(time, wcsftime) {   // (s, max, fmt, tm), UTF-16
    struct tm t; win_tm(A3, &t);
    char *fmt = w16_to_utf8(PTR(A2)), out[512];
    size_t n = strftime(out, sizeof out, fmt, &t);
    free(fmt);
    if (!n || n >= A1) { RET(0); return; }
    for (size_t i = 0; i <= n; i++) wr16(A0 + 2 * i, (uint8_t)out[i]);
    RET(n);
}
CRT(utility, rand_s) { wr32(A0, arc4random()); RET(0); }
CRT(math, powf) { RETF(powf(AF(0), AF(1))); }
CRT(math, fmaxf) { RETF(fmaxf(AF(0), AF(1))); }
CRT(math, fminf) { RETF(fminf(AF(0), AF(1))); }

// ---------------- runtime: initializers, exit tables, threads, errors ----------------
CRT(runtime, _initterm) {   // (begin, end): call each non-null function pointer
    for (uint64_t p = A0, e = A1; p < e; p += 8) { uint64_t f = rd64(p); if (f) guest_call(c, f, 0, NULL); }
}
CRT(runtime, _initterm_e) {   // stops at the first nonzero result
    for (uint64_t p = A0, e = A1; p < e; p += 8) {
        uint64_t f = rd64(p);
        if (f) { uint32_t r = (uint32_t)guest_call(c, f, 0, NULL); if (r) { RET(r); return; } }
    }
    RET(0);
}
// _onexit_table_t { _PVFV *_first, *_last, *_end; }
CRT(runtime, _initialize_onexit_table) { if (A0) { wr64(A0, 0); wr64(A0 + 8, 0); wr64(A0 + 16, 0); } RET(0); }
CRT(runtime, _register_onexit_function) {
    uint64_t t = A0, first = rd64(t), last = rd64(t + 8), end = rd64(t + 16);
    if (last == end) {
        size_t n = first ? (end - first) / 8 : 0, nn = n ? 2 * n : 32;
        uint64_t nf = G(realloc(PTR(first), nn * 8));
        if (!nf) { RET((uint64_t)-1); return; }
        last = nf + (last - first); first = nf; end = nf + nn * 8;
        wr64(t, first); wr64(t + 16, end);
    }
    wr64(last, A1); wr64(t + 8, last + 8);
    RET(0);
}
CRT(runtime, _execute_onexit_table) {   // in reverse order of registration
    uint64_t t = A0, first = rd64(t), last = rd64(t + 8);
    wr64(t, 0); wr64(t + 8, 0); wr64(t + 16, 0);
    for (uint64_t p = last; p > first; ) { p -= 8; uint64_t f = rd64(p); if (f) guest_call(c, f, 0, NULL); }
    free(PTR(first));
    RET(0);
}
CRT(runtime, _errno) { RET(G(&crt_errno)); }
CRT(runtime, strerror) { RET(G(strerror((int)A0))); }
CRT(runtime, abort) { rt_log("[ucrt] abort() called\n"); rt_backtrace(c); abort(); }
CRT(runtime, _exit) { rt_log("[ucrt] _exit(%d)\n", (int)A0); _exit((int)A0); }
CRT(runtime, _assert) {   // (message, file, line)
    rt_log("[ucrt] assertion failed: %s (%s:%u)\n", (const char *)PTR(A0), (const char *)PTR(A1), (unsigned)A2);
    rt_backtrace(c);
    abort();
}
// _beginthreadex(security, stack, start, arg, flags, *tid) has CreateThread's arguments in the same order
CRT(runtime, _beginthreadex) { I_kernel32_dll_CreateThread(c); }
CRT(runtime, _endthreadex) { I_kernel32_dll_ExitThread(c); }
// setjmp/longjmp: a longjmp into translated code is not possible; setjmp returns 0 and longjmp aborts
CRT(private, __intrinsic_setjmpex) { log_once("setjmp: returns 0 (longjmp is not supported)"); RET(0); }
CRT(private, longjmp) { rt_log("[ucrt] longjmp: not supported\n"); rt_backtrace(c); abort(); }

// ---------------- stdio ----------------
// a Windows path through the runtime's mapping: relative names resolve against win_dir (the game folder),
// case-insensitively, and device names (NUL, CON...) are mapped
static char *host_file(const char *win) { return rt_host_path(win); }
static void host_mode(const char *m, char *out) {   // drop t, N, S, D, R, T and ",ccs=..."
    int k = 0;
    for (; *m && *m != ',' && k < 7; m++) if (strchr("rwa+bx", *m)) out[k++] = *m;
    out[k] = 0;
}
static FILE *open_file(const char *win, const char *mode) {
    char *p = host_file(win), m[8];
    host_mode(mode, m);
    errno = ENOENT;
    FILE *f = p ? fopen(p, m) : NULL;
    if (!f) { crt_fail(errno); rt_log("[ucrt] fopen(%s, %s) -> %s\n", win, mode, strerror(errno)); }
    free(p);
    return f;
}
CRT(stdio, fopen) { RET(G(open_file(PTR(A0), PTR(A1)))); }
CRT(stdio, _wfopen) {
    char *p = w16_to_utf8(PTR(A0)), *m = w16_to_utf8(PTR(A1));
    RET(G(open_file(p, m)));
    free(p); free(m);
}
CRT(math, _fdopen) { char m[8]; host_mode(PTR(A1), m); FILE *f = fdopen((int)A0, m); if (!f) crt_fail(errno); RET(G(f)); }
CRT(stdio, __acrt_iob_func) { RET(G(A0 == 0 ? stdin : A0 == 1 ? stdout : stderr)); }
CRT(stdio, fclose) { RET((uint32_t)fclose(PTR(A0))); }
CRT(stdio, fflush) { RET((uint32_t)fflush(PTR(A0))); }
CRT(stdio, fputc) { RET((uint32_t)fputc((int)A0, PTR(A1))); }
CRT(stdio, fputs) { RET((uint32_t)fputs(PTR(A0), PTR(A1))); }
CRT(stdio, fread) { RET(fread(PTR(A0), A1, A2, PTR(A3))); }
CRT(stdio, fwrite) { RET(fwrite(PTR(A0), A1, A2, PTR(A3))); }
CRT(stdio, ftell) { RET((uint64_t)(int64_t)(int32_t)ftello(PTR(A0))); }
CRT(stdio, _ftelli64) { RET((uint64_t)ftello(PTR(A0))); }
CRT(stdio, _fseeki64) { RET((uint32_t)fseeko(PTR(A0), (off_t)A1, (int)A2)); }
CRT(stdio, setvbuf) {   // Windows _IOFBF 0, _IOLBF 0x40, _IONBF 4
    int m = (uint32_t)A2 == 4 ? _IONBF : (uint32_t)A2 == 0x40 ? _IOLBF : _IOFBF;
    RET((uint32_t)setvbuf(PTR(A0), PTR(A1), m, A3));
}
CRT(stdio, _fileno) { RET((uint32_t)fileno(PTR(A0))); }
CRT(stdio, _get_osfhandle) {   // the runtime's std handles for 0-2 (GetStdHandle), none for other descriptors
    int fd = (int)A0;
    RET(fd >= 0 && fd <= 2 ? 0x5354443000000000ull + ((uint64_t)fd << 32) : (uint64_t)-1);
}
CRT(stdio, _read) { ssize_t r = read((int)A0, PTR(A1), (uint32_t)A2); if (r < 0) crt_fail(errno); RET((uint32_t)r); }
CRT(stdio, _write) { ssize_t r = write((int)A0, PTR(A1), (uint32_t)A2); if (r < 0) crt_fail(errno); RET((uint32_t)r); }
CRT(stdio, _lseeki64) { off_t r = lseek((int)A0, (off_t)A1, (int)A2); if (r < 0) crt_fail(errno); RET((uint64_t)r); }
CRT(filesystem, _lock_file) { flockfile(PTR(A0)); }
CRT(filesystem, _unlock_file) { funlockfile(PTR(A0)); }
CRT(filesystem, remove) {
    char *p = host_file(PTR(A0));
    int r = p ? unlink(p) : (errno = ENOENT, -1);
    if (r) crt_fail(errno);
    RET((uint32_t)r);
    free(p);
}
// _fstat64(fd, struct _stat64 *): dev u32 @0, ino u16 @4, mode u16 @6, nlink/uid/gid i16 @8/10/12, rdev u32 @16,
// size i64 @24, atime/mtime/ctime i64 @32/40/48
CRT(filesystem, _fstat64) {
    struct stat st;
    if (fstat((int)A0, &st)) { crt_fail(errno); RET((uint64_t)-1); return; }
    uint64_t p = A1;
    memset(PTR(p), 0, 56);
    uint16_t mode = (S_ISDIR(st.st_mode) ? 0x4000 : S_ISCHR(st.st_mode) || S_ISFIFO(st.st_mode) ? 0x2000 : 0x8000) | 0x100 | 0x80;
    wr32(p, (uint32_t)st.st_dev); wr16(p + 6, mode); wr16(p + 8, (uint16_t)st.st_nlink);
    wr64(p + 24, (uint64_t)st.st_size); wr64(p + 32, (uint64_t)st.st_atime); wr64(p + 40, (uint64_t)st.st_mtime);
    wr64(p + 48, (uint64_t)st.st_ctime);
    RET(0);
}

// ---------------- printf: Windows varargs from guest memory ----------------
// A Windows va_list points at consecutive 8-byte slots (a variadic callee spills its register arguments to the
// home area), so each argument is the next slot. long is 32-bit; %p prints 16 uppercase hex digits.
typedef struct { char *p; size_t n, cap; } Buf;
static void put(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) { b->cap = 2 * (b->n + n + 1) + 64; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}
static void putf(Buf *b, const char *spec, ...) {
    va_list ap, ap2; va_start(ap, spec); va_copy(ap2, ap);
    char tmp[256]; int n = vsnprintf(tmp, sizeof tmp, spec, ap);
    if (n >= (int)sizeof tmp) { char *big = malloc((size_t)n + 1); vsnprintf(big, (size_t)n + 1, spec, ap2); put(b, big, (size_t)n); free(big); }
    else if (n > 0) put(b, tmp, (size_t)n);
    va_end(ap); va_end(ap2);
}
static void format_guest(Buf *b, const char *f, uint64_t va) {
    while (*f) {
        if (*f != '%') { const char *q = f; while (*q && *q != '%') q++; put(b, f, (size_t)(q - f)); f = q; continue; }
        const char *start = f++;
        if (*f == '%') { put(b, "%", 1); f++; continue; }
        char spec[48] = "%"; size_t k = 1;
        while (*f && strchr("-+ #0", *f)) { if (k < 8) spec[k++] = *f; f++; }
        if (*f == '*') { int w = (int)(int32_t)rd64(va); va += 8; f++; if (w < 0) { spec[k++] = '-'; w = -w; } k += (size_t)snprintf(spec + k, sizeof spec - k, "%d", w); }
        else while (isdigit((unsigned char)*f) && k < 20) spec[k++] = *f++;
        if (*f == '.') {
            f++;
            if (*f == '*') { int p = (int)(int32_t)rd64(va); va += 8; f++; if (p >= 0) k += (size_t)snprintf(spec + k, sizeof spec - k, ".%d", p); }
            else { spec[k++] = '.'; while (isdigit((unsigned char)*f) && k < 30) spec[k++] = *f++; }
        }
        int sz = 0, wide = 0, narrow = 0;   // sz: 0 int, 1 char, 2 short, 3 32-bit, 4 64-bit
        for (;;) {
            if (f[0] == 'h' && f[1] == 'h') { sz = 1; f += 2; }
            else if (*f == 'h') { sz = 2; narrow = 1; f++; }
            else if (f[0] == 'l' && f[1] == 'l') { sz = 4; f += 2; }
            else if (*f == 'l') { sz = 3; wide = 1; f++; }
            else if (f[0] == 'I' && f[1] == '6' && f[2] == '4') { sz = 4; f += 3; }
            else if (f[0] == 'I' && f[1] == '3' && f[2] == '2') { sz = 3; f += 3; }
            else if (*f == 'I' || *f == 'z' || *f == 'j' || *f == 't') { sz = 4; f++; }
            else if (*f == 'L') { f++; }
            else if (*f == 'w') { wide = 1; f++; }
            else break;
        }
        char conv = *f;
        if (!conv) { put(b, start, strlen(start)); return; }
        f++;
        spec[k] = 0;
        uint64_t v = 0;
        if (conv != 'n' && strchr("diouxXcCsSpfFeEgGaA", conv)) { v = rd64(va); va += 8; }
        switch (conv) {
        case 'd': case 'i': {
            int64_t s = sz == 1 ? (int8_t)v : sz == 2 ? (int16_t)v : sz == 4 ? (int64_t)v : (int32_t)v;
            strcat(spec, "lld"); putf(b, spec, (long long)s); break;
        }
        case 'o': case 'u': case 'x': case 'X': {
            uint64_t u = sz == 1 ? (uint8_t)v : sz == 2 ? (uint16_t)v : sz == 4 ? v : (uint32_t)v;
            size_t l = strlen(spec); spec[l] = 'l'; spec[l + 1] = 'l'; spec[l + 2] = conv; spec[l + 3] = 0;
            putf(b, spec, (unsigned long long)u); break;
        }
        case 'p': putf(b, "%016llX", (unsigned long long)v); break;
        case 'c': case 'C': {
            char s[8] = { 0 };
            int w16 = conv == 'C' ? !narrow : wide;
            if (w16) { uint16_t wc[2] = { (uint16_t)v, 0 }; char *u = w16_to_utf8(wc); snprintf(s, sizeof s, "%s", u); free(u); }
            else s[0] = (char)v;
            strcat(spec, "s"); putf(b, spec, s); break;
        }
        case 's': case 'S': {
            int w16 = conv == 'S' ? !narrow : wide;
            strcat(spec, "s");
            if (!v) putf(b, spec, "(null)");
            else if (w16) { char *u = w16_to_utf8(PTR(v)); putf(b, spec, u); free(u); }
            else putf(b, spec, (const char *)PTR(v));
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double d; memcpy(&d, &v, sizeof d);
            size_t l = strlen(spec); spec[l] = conv; spec[l + 1] = 0;
            putf(b, spec, d); break;
        }
        case 'n': { uint64_t p = rd64(va); va += 8; if (p) wr32(p, (uint32_t)b->n); break; }
        default: put(b, start, (size_t)(f - start)); break;
        }
    }
}
// __stdio_common_vfprintf(options, stream, format, locale, va_list)
CRT(stdio, __stdio_common_vfprintf) {
    Buf b = { 0 };
    format_guest(&b, PTR(A2), AN(4));
    size_t n = b.n;
    if (n) fwrite(b.p, 1, n, PTR(A1));
    free(b.p);
    RET((uint32_t)n);
}
// __stdio_common_vsprintf(options, buffer, count, format, locale, va_list). Option 2 (standard snprintf): always
// terminated, returns the full length. Otherwise the legacy _vsnprintf: -1 when the text does not fit.
CRT(stdio, __stdio_common_vsprintf) {
    Buf b = { 0 };
    format_guest(&b, PTR(A3), AN(5));
    size_t n = b.n, cnt = A2;
    char *dst = PTR(A1);
    int64_t r = (int64_t)n;
    if (dst && cnt) {
        if (A0 & 2) { size_t k = n < cnt - 1 ? n : cnt - 1; memcpy(dst, b.p ? b.p : "", k); dst[k] = 0; }
        else if (n < cnt) { memcpy(dst, b.p ? b.p : "", n); dst[n] = 0; }
        else { memcpy(dst, b.p, cnt); if (n > cnt) r = -1; }
    } else if (!(A0 & 2) && dst) r = -1;
    free(b.p);
    RET((uint64_t)r);
}
