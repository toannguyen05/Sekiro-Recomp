// Win32 imports of sekiro.exe that the framework runtime doesn't implement, and the graphics entry points.
// Milestone M2 (see README.md): get the game as far as creating its DirectX 11 device. Graphics are not
// implemented, so the D3D11/DXGI entry points log that they were reached and fail the way a PC without a
// DirectX 11 GPU would. Imports not listed here and not in the runtime log "[rt] unimplemented import" once and
// return 0; the log of a run is the to-do list for the next step.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"   // CC_MD5 / CC_SHA1 (CryptoAPI hashes)
#include "rt.h"
#include "game.h"
#include "handles.h"
#include <CommonCrypto/CommonDigest.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

void *rt_heap_alloc(size_t n, int zero);   // framework/runtime/kernel32.c
void rt_heap_free(void *p);
void I_kernel32_dll_GetDiskFreeSpaceA(CPU *c);
void I_kernel32_dll_GetDiskFreeSpaceExA(CPU *c);
void I_kernel32_dll_GetLocaleInfoA(CPU *c);

#define E_FAIL 0x80004005u
#define DXGI_ERROR_UNSUPPORTED 0x887A0004u

// ---------------- graphics ----------------
// d3d11.dll and dxgi.dll are DXVK's, translated as modules (M3): CreateDXGIFactory and D3D11CreateDevice are
// their exports. The other DirectX DLLs the game imports from are not part of DXVK:
void I_d3d9_dll_D3DPERF_GetStatus(CPU *c) { RET(0); }   // no graphics debugger attached
// ---- d3dcompiler_43: D3DGetBlobPart, and the ID3DBlob it returns ----
// The GX layer takes each built-in vertex shader's input signature with D3DGetBlobPart for CreateInputLayout; a
// failure there failed GXInitialize ("ASSERT: result_forGXInitialize"). As in Wine: signature parts come back as a
// DXBC container holding just those chunks, the debug/legacy/XNA parts as the chunk's data. The container
// checksum is left zero: DXVK, which reads these, skips it.
typedef struct { uint64_t vtbl; uint32_t refs, pad; uint64_t data, size; } Blob;   // guest-visible COM object
static uint64_t blob_vtbl;
static void blob_query_interface(CPU *c) {   // (this, riid, ppv): IUnknown, ID3D10Blob
    static const uint8_t iid_unknown[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46 };
    static const uint8_t iid_blob[16] = { 0x08, 0xFB, 0xA5, 0x8B, 0x95, 0x51, 0xE2, 0x40, 0xAC, 0x58, 0x0D, 0x98, 0x9C, 0x3A, 0x01, 0x02 };
    if (A2 && (!memcmp(PTR(A1), iid_unknown, 16) || !memcmp(PTR(A1), iid_blob, 16))) {
        ((Blob *)PTR(A0))->refs++; wr64(A2, A0); RET(0); return;
    }
    if (A2) wr64(A2, 0);
    RET(0x80004002u);   // E_NOINTERFACE
}
static void blob_add_ref(CPU *c) { RET(__atomic_add_fetch(&((Blob *)PTR(A0))->refs, 1, __ATOMIC_SEQ_CST)); }
static void blob_release(CPU *c) {
    Blob *b = PTR(A0);
    uint32_t n = __atomic_sub_fetch(&b->refs, 1, __ATOMIC_SEQ_CST);
    if (!n) { free(PTR(b->data)); free(b); }
    RET(n);
}
static void blob_pointer(CPU *c) { RET(((Blob *)PTR(A0))->data); }
static void blob_size(CPU *c) { RET(((Blob *)PTR(A0))->size); }
static uint64_t new_blob(void *data, size_t size) {
    if (!blob_vtbl) {   // the guest-visible vtable, made once (a racing second copy is dropped)
        uint64_t *v = malloc(5 * sizeof *v);
        v[0] = rt_host_fn(blob_query_interface, "ID3DBlob::QueryInterface");
        v[1] = rt_host_fn(blob_add_ref, "ID3DBlob::AddRef");
        v[2] = rt_host_fn(blob_release, "ID3DBlob::Release");
        v[3] = rt_host_fn(blob_pointer, "ID3DBlob::GetBufferPointer");
        v[4] = rt_host_fn(blob_size, "ID3DBlob::GetBufferSize");
        uint64_t expected = 0;
        if (!__atomic_compare_exchange_n(&blob_vtbl, &expected, G(v), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) free(v);
    }
    Blob *b = calloc(1, sizeof *b);
    b->vtbl = blob_vtbl; b->refs = 1; b->data = G(data); b->size = size;
    return G(b);
}
#define FOURCC(a, b, c_, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c_) << 16 | (uint32_t)(d) << 24)
static int blob_part_wants(uint32_t part, uint32_t tag) {
    uint32_t ISGN = FOURCC('I','S','G','N'), ISG1 = FOURCC('I','S','G','1'), OSGN = FOURCC('O','S','G','N'),
             OSG5 = FOURCC('O','S','G','5'), OSG1 = FOURCC('O','S','G','1'), PCSG = FOURCC('P','C','S','G'),
             PSG1 = FOURCC('P','S','G','1');
    int in = tag == ISGN || tag == ISG1, out = tag == OSGN || tag == OSG5 || tag == OSG1, pc = tag == PCSG || tag == PSG1;
    switch (part) {
    case 0: return in;                     // D3D_BLOB_INPUT_SIGNATURE_BLOB
    case 1: return out;                    // OUTPUT_SIGNATURE_BLOB
    case 2: return in || out;              // INPUT_AND_OUTPUT_SIGNATURE_BLOB
    case 3: return pc;                     // PATCH_CONSTANT_SIGNATURE_BLOB
    case 4: return in || out || pc;        // ALL_SIGNATURE_BLOB
    case 5: return tag == FOURCC('S','D','B','G');   // DEBUG_INFO
    case 6: return tag == FOURCC('A','o','n','9');   // LEGACY_SHADER
    case 7: return tag == FOURCC('X','N','A','P');   // XNA_PRESHADER
    case 8: return tag == FOURCC('X','N','A','S');   // XNA_SHADER
    }
    return 0;
}
// D3DGetBlobPart(data, size, part, flags, **blob)
void I_d3dcompiler_43_dll_D3DGetBlobPart(CPU *c) {
    const uint8_t *src = PTR(A0); size_t srcsize = A1; uint32_t part = (uint32_t)A2; uint64_t out = AN(4);
    if (!src || !out || srcsize < 32 || rd32(A0) != FOURCC('D','X','B','C')) { if (out) wr64(out, 0); RET(0x80070057u); return; }   // E_INVALIDARG
    uint32_t total = rd32(A0 + 24), n = rd32(A0 + 28);
    if (total > srcsize || 32 + 4ull * n > total) { wr64(out, 0); RET(0x80070057u); return; }
    uint32_t pick[64]; int k = 0; size_t body = 0;
    for (uint32_t i = 0; i < n && k < 64; i++) {
        uint32_t off = rd32(A0 + 32 + 4ull * i);
        if (off + 8ull > total) continue;
        uint32_t tag = rd32(A0 + off), len = rd32(A0 + off + 4);
        if (off + 8ull + len > total || !blob_part_wants(part, tag)) continue;
        pick[k++] = off; body += 8 + len;
    }
    if (!k) { wr64(out, 0); RET(E_FAIL); return; }
    uint8_t *dst; size_t size;
    if (k == 1 && part >= 5) {   // the chunk's data only
        size = rd32(A0 + pick[0] + 4);
        dst = malloc(size ? size : 1);
        memcpy(dst, src + pick[0] + 8, size);
    } else {                     // a DXBC container with the chosen chunks
        size = 32 + 4ull * k + body;
        dst = calloc(1, size);
        uint32_t *h = (uint32_t *)dst;
        h[0] = FOURCC('D','X','B','C'); h[5] = 1; h[6] = (uint32_t)size; h[7] = (uint32_t)k;   // checksum h[1..4] left 0
        size_t o = 32 + 4ull * k;
        for (int i = 0; i < k; i++) {
            uint32_t len = rd32(A0 + pick[i] + 4);
            h[8 + i] = (uint32_t)o;
            memcpy(dst + o, src + pick[i], 8 + len);
            o += 8 + len;
        }
    }
    wr64(out, new_blob(dst, size));
    RET(0);
}
void I_d3dx11_43_dll_D3DX11SaveTextureToFileW(CPU *c) { RET(E_FAIL); }

// ---------------- AMD GPU Services: no AMD driver, as on any other PC ----------------
// agsInit(**context, *config, *gpuInfo) -> AGS_FAILURE
void I_amd_ags_x64_dll_agsInit(CPU *c) { if (A0) wr64(A0, 0); RET(1); }
void I_amd_ags_x64_dll_agsDeInit(CPU *c) { RET(0); }
void I_amd_ags_x64_dll_agsSetDisplayMode(CPU *c) { RET(1); }

// ---------------- ws2_32 by ordinal -> the runtime's wsock32 implementations ----------------
// The two DLLs share ordinals except 10-12: ws2_32 10 ioctlsocket, 11 inet_addr, 12 inet_ntoa;
// wsock32 10 inet_addr, 11 inet_ntoa, 12 ioctlsocket.
#define WS(n, w) void I_wsock32_dll__##w(CPU *c); void I_ws2_32_dll__##n(CPU *c) { I_wsock32_dll__##w(c); }
WS(2, 2) WS(3, 3) WS(4, 4) WS(5, 5) WS(6, 6) WS(7, 7) WS(8, 8) WS(9, 9)
WS(10, 12) WS(11, 10) WS(12, 11)
WS(14, 14) WS(15, 15) WS(16, 16) WS(17, 17) WS(18, 18) WS(19, 19) WS(20, 20) WS(21, 21) WS(23, 23)
WS(52, 52) WS(57, 57) WS(111, 111) WS(112, 112) WS(115, 115) WS(116, 116)
// __WSAFDIsSet(socket, fd_set *): fd_set is { u_int fd_count; SOCKET fd_array[64]; } (array at +8 on x64)
void I_ws2_32_dll__151(CPU *c) {
    uint32_t n = rd32(A1);
    for (uint32_t i = 0; i < n && i < 64; i++) if (rd64(A1 + 8 + 8 * i) == A0) { RET(1); return; }
    RET(0);
}

// ---------------- oleaut32 by ordinal: 2 SysAllocString, 6 SysFreeString ----------------
void I_oleaut32_dll__2(CPU *c) {
    if (!A0) { RET(0); return; }
    size_t n = w16len(PTR(A0));
    uint8_t *p = rt_heap_alloc(4 + 2 * n + 2, 0);
    if (!p) { RET(0); return; }
    *(uint32_t *)p = (uint32_t)(2 * n);
    memcpy(p + 4, PTR(A0), 2 * n);
    p[4 + 2 * n] = p[5 + 2 * n] = 0;
    RET(G(p + 4));
}
void I_oleaut32_dll__6(CPU *c) { if (A0) rt_heap_free(PTR(A0 - 4)); }

// ---------------- kernel32 ----------------
void I_kernel32_dll_GetLocalTime(CPU *c) {   // SYSTEMTIME: year, month, weekday, day, hour, min, sec, ms
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm; localtime_r(&ts.tv_sec, &tm);
    uint64_t p = A0;
    wr16(p, (uint16_t)(tm.tm_year + 1900)); wr16(p + 2, (uint16_t)(tm.tm_mon + 1)); wr16(p + 4, (uint16_t)tm.tm_wday);
    wr16(p + 6, (uint16_t)tm.tm_mday); wr16(p + 8, (uint16_t)tm.tm_hour); wr16(p + 10, (uint16_t)tm.tm_min);
    wr16(p + 12, (uint16_t)tm.tm_sec); wr16(p + 14, (uint16_t)(ts.tv_nsec / 1000000));
}
void I_kernel32_dll_GetSystemDefaultLCID(CPU *c) { RET(0x409); }
void I_kernel32_dll_IsValidLocale(CPU *c) { RET(1); }
// GetSystemDefaultLocaleName(buf, n)
void I_kernel32_dll_GetSystemDefaultLocaleName(CPU *c) {
    static const char v[] = "en-US";
    if ((int)A1 < (int)sizeof v) { set_last_error(122); RET(0); return; }
    for (size_t i = 0; i < sizeof v; i++) wr16(A0 + 2 * i, (uint8_t)v[i]);
    RET(sizeof v);
}
// GetLocaleInfoW(lcid, type, buf, n): the runtime's en-US GetLocaleInfoA, widened
void I_kernel32_dll_GetLocaleInfoW(CPU *c) {
    uint32_t type = (uint32_t)A1; uint64_t buf = A2; int n = (int)A3;
    char tmp[64] = "";
    c->r8 = G(tmp); c->r9 = sizeof tmp;
    I_kernel32_dll_GetLocaleInfoA(c);
    int len = (int)(uint32_t)c->rax;   // with the terminator
    if (!len) return;
    if (type & 0x20000000u) {          // LOCALE_RETURN_NUMBER: a DWORD in the buffer
        if (n < 2) { set_last_error(122); RET(0); return; }
        wr32(buf, (uint32_t)strtoul(tmp, NULL, (type & 0xFFFF) == 1 ? 16 : 10));
        RET(2); return;
    }
    if (!n) { RET(len); return; }
    if (n < len) { set_last_error(122); RET(0); return; }
    for (int i = 0; i < len; i++) wr16(buf + 2 * (uint64_t)i, (uint8_t)tmp[i]);
    RET(len);
}
// the W path functions: the A implementation with the path converted to UTF-8
static void with_utf8_path(CPU *c, void (*fn)(CPU *)) {
    char *p = A0 ? w16_to_utf8(PTR(A0)) : NULL;
    if (p) c->rcx = G(p);
    fn(c);
    free(p);
}
void I_kernel32_dll_GetDiskFreeSpaceW(CPU *c) { with_utf8_path(c, I_kernel32_dll_GetDiskFreeSpaceA); }
void I_kernel32_dll_GetDiskFreeSpaceExW(CPU *c) { with_utf8_path(c, I_kernel32_dll_GetDiskFreeSpaceExA); }
void I_kernel32_dll_GetNumaHighestNodeNumber(CPU *c) { if (A0) wr32(A0, 0); RET(1); }
// HeapQueryInformation(heap, class, info, len, *retLen): HeapCompatibilityInformation = 2 (low-fragmentation heap)
void I_kernel32_dll_HeapQueryInformation(CPU *c) {
    if (A2 && A3 >= 4) wr32(A2, 2);
    if (AN(4)) wr64(AN(4), 4);
    RET(1);
}
void I_kernel32_dll_SetHandleInformation(CPU *c) { RET(1); }
void I_kernel32_dll_SetConsoleCtrlHandler(CPU *c) { RET(1); }
void I_kernel32_dll_SetConsoleMode(CPU *c) { RET(1); }
void I_kernel32_dll_SetProcessAffinityMask(CPU *c) { RET(1); }
// GetThreadTimes(thread, *creation, *exit, *kernel, *user)
void I_kernel32_dll_GetThreadTimes(CPU *c) {
    if (A1) wr64(A1, 0);
    if (A2) wr64(A2, 0);
    if (A3) wr64(A3, 0);
    if (AN(4)) wr64(AN(4), 0);
    RET(1);
}
// FreeLibraryAndExitThread(module, code): the CRT's _endthreadex ends every _beginthreadex thread with it (the
// first device run aborted on the int3 after it when it returned). Translated modules are never unloaded.
void I_kernel32_dll_ExitThread(CPU *c);
void I_kernel32_dll_FreeLibraryAndExitThread(CPU *c) { c->rcx = A1; I_kernel32_dll_ExitThread(c); }
// GetFileInformationByHandle(file, BY_HANDLE_FILE_INFORMATION *): attributes, 3 FILETIMEs, volume serial,
// size high/low, link count, file index high/low (52 bytes, 4-byte aligned fields)
static uint64_t ts_filetime(struct timespec t) { return ((uint64_t)t.tv_sec + 11644473600ull) * 10000000ull + (uint64_t)t.tv_nsec / 100; }
void I_kernel32_dll_GetFileInformationByHandle(CPU *c) {
    HObj *o = h_get(A0); struct stat st;
    if (!o || o->type != HT_FILE || fstat(o->fd, &st)) { set_last_error(6); RET(0); return; }   // ERROR_INVALID_HANDLE
    uint64_t p = A1;
    wr32(p, S_ISDIR(st.st_mode) ? 0x10 : 0x20);   // FILE_ATTRIBUTE_DIRECTORY / ARCHIVE
    uint64_t ft[3] = { ts_filetime(st.st_birthtimespec), ts_filetime(st.st_atimespec), ts_filetime(st.st_mtimespec) };
    for (int i = 0; i < 3; i++) { wr32(p + 4 + 8 * i, (uint32_t)ft[i]); wr32(p + 8 + 8 * i, (uint32_t)(ft[i] >> 32)); }
    wr32(p + 28, 0xD00F2016u);   // the runtime's GetVolumeInformation serial
    wr32(p + 32, (uint32_t)((uint64_t)st.st_size >> 32)); wr32(p + 36, (uint32_t)st.st_size);
    wr32(p + 40, (uint32_t)st.st_nlink);
    wr32(p + 44, (uint32_t)((uint64_t)st.st_ino >> 32)); wr32(p + 48, (uint32_t)st.st_ino);
    RET(1);
}
// EnumSystemLocalesW(callback, flags): one installed locale, en-US (as the runtime's GetLocaleInfo answers)
void I_kernel32_dll_EnumSystemLocalesW(CPU *c) {
    static const char id[] = "00000409";
    uint16_t *w = rt_heap_alloc(sizeof id * 2, 0);
    for (size_t i = 0; i < sizeof id; i++) w[i] = (uint8_t)id[i];
    uint64_t arg = G(w);
    guest_call(c, A0, 1, &arg);
    rt_heap_free(w);
    RET(1);
}
// ExpandEnvironmentStringsA(src, dst, n): no %VARIABLES% are expanded
void I_kernel32_dll_ExpandEnvironmentStringsA(CPU *c) {
    const char *s = PTR(A0); size_t len = strlen(s) + 1;
    if (A1 && (uint32_t)A2 >= len) memcpy(PTR(A1), s, len);
    RET(len);
}

// ---------------- advapi32: random numbers, user name ----------------
void I_advapi32_dll_SystemFunction036(CPU *c) { arc4random_buf(PTR(A0), (uint32_t)A1); RET(1); }   // RtlGenRandom
// CryptAcquireContext(*prov, container, provider, type, flags): a provider good for CryptGenRandom
void I_advapi32_dll_CryptAcquireContextA(CPU *c) { if (A0) wr64(A0, 0x5250524F56ull); RET(1); }
void I_advapi32_dll_CryptAcquireContextW(CPU *c) { if (A0) wr64(A0, 0x5250524F56ull); RET(1); }
void I_advapi32_dll_CryptGenRandom(CPU *c) { arc4random_buf(PTR(A2), (uint32_t)A1); RET(1); }
void I_advapi32_dll_CryptReleaseContext(CPU *c) { RET(1); }
// the CRT looks RtlGenRandom up in kernel32 first
void I_kernel32_dll_SystemFunction036(CPU *c) { I_advapi32_dll_SystemFunction036(c); }

// ---------------- advapi32: CryptoAPI hashes (CALG_MD5, CALG_SHA1, CALG_SHA_256/384/512) on CommonCrypto ----------------
// Sekiro hashes with SHA-1 through a CRYPT_VERIFYCONTEXT provider during startup (after loading its first archive
// entries); a failed CryptCreateHash made it abort (ExitProcess(3)). HMAC and keyed hashes are not supported.
// A hash is finished by the first HP_HASHVAL read, as on Windows; later CryptHashData calls fail.
#define CALG_MD5 0x8003u
#define CALG_SHA1 0x8004u
#define CALG_SHA_256 0x800Cu
#define CALG_SHA_384 0x800Du
#define CALG_SHA_512 0x800Eu
#define NTE_BAD_HASH 0x80090002u
#define NTE_BAD_ALGID 0x80090008u
#define NTE_BAD_HASH_STATE 0x8009000Cu
#define NTE_BAD_TYPE 0x8009000Au
#define CAPI_HASH_MAGIC 0x48534843u
typedef struct {
    uint32_t magic, alg, digest_len, done;
    union { CC_MD5_CTX md5; CC_SHA1_CTX sha1; CC_SHA256_CTX sha256; CC_SHA512_CTX sha512; } u;
    uint8_t digest[64];
} CapiHash;
static CapiHash *capi_hash(uint64_t h) { CapiHash *x = PTR(h); return x && x->magic == CAPI_HASH_MAGIC ? x : NULL; }
static void capi_finish(CapiHash *h) {
    if (h->done) return;
    switch (h->alg) {
    case CALG_MD5: CC_MD5_Final(h->digest, &h->u.md5); break;
    case CALG_SHA1: CC_SHA1_Final(h->digest, &h->u.sha1); break;
    case CALG_SHA_256: CC_SHA256_Final(h->digest, &h->u.sha256); break;
    case CALG_SHA_384: CC_SHA384_Final(h->digest, &h->u.sha512); break;
    case CALG_SHA_512: CC_SHA512_Final(h->digest, &h->u.sha512); break;
    }
    h->done = 1;
}
// CryptCreateHash(prov, algid, key, flags, *phHash)
void I_advapi32_dll_CryptCreateHash(CPU *c) {
    uint32_t alg = (uint32_t)A1, len = 0;
    switch (alg) {
    case CALG_MD5: len = 16; break; case CALG_SHA1: len = 20; break; case CALG_SHA_256: len = 32; break;
    case CALG_SHA_384: len = 48; break; case CALG_SHA_512: len = 64; break;
    }
    if (!len || A2) {
        rt_log("[advapi32] CryptCreateHash(algid 0x%x%s) not supported\n", alg, A2 ? ", keyed" : "");
        set_last_error(NTE_BAD_ALGID); RET(0); return;
    }
    CapiHash *h = calloc(1, sizeof *h);
    if (!h) { set_last_error(8); RET(0); return; }   // ERROR_NOT_ENOUGH_MEMORY
    h->magic = CAPI_HASH_MAGIC; h->alg = alg; h->digest_len = len;
    switch (alg) {
    case CALG_MD5: CC_MD5_Init(&h->u.md5); break;
    case CALG_SHA1: CC_SHA1_Init(&h->u.sha1); break;
    case CALG_SHA_256: CC_SHA256_Init(&h->u.sha256); break;
    case CALG_SHA_384: CC_SHA384_Init(&h->u.sha512); break;
    case CALG_SHA_512: CC_SHA512_Init(&h->u.sha512); break;
    }
    wr64(AN(4), G(h));
    RET(1);
}
// CryptHashData(hash, data, len, flags)
void I_advapi32_dll_CryptHashData(CPU *c) {
    CapiHash *h = capi_hash(A0); const void *d = PTR(A1); CC_LONG n = (CC_LONG)(uint32_t)A2;
    if (!h) { set_last_error(NTE_BAD_HASH); RET(0); return; }
    if (h->done) { set_last_error(NTE_BAD_HASH_STATE); RET(0); return; }
    switch (h->alg) {
    case CALG_MD5: CC_MD5_Update(&h->u.md5, d, n); break;
    case CALG_SHA1: CC_SHA1_Update(&h->u.sha1, d, n); break;
    case CALG_SHA_256: CC_SHA256_Update(&h->u.sha256, d, n); break;
    case CALG_SHA_384: CC_SHA384_Update(&h->u.sha512, d, n); break;
    case CALG_SHA_512: CC_SHA512_Update(&h->u.sha512, d, n); break;
    }
    RET(1);
}
// CryptGetHashParam(hash, param, data, *len, flags): HP_ALGID 1, HP_HASHVAL 2, HP_HASHSIZE 4
void I_advapi32_dll_CryptGetHashParam(CPU *c) {
    CapiHash *h = capi_hash(A0); uint32_t param = (uint32_t)A1; uint64_t out = A2, plen = A3;
    if (!h || !plen) { set_last_error(!h ? NTE_BAD_HASH : 87); RET(0); return; }
    uint8_t v[64]; uint32_t n;
    switch (param) {
    case 1: n = 4; memcpy(v, &h->alg, 4); break;
    case 4: n = 4; memcpy(v, &h->digest_len, 4); break;
    case 2: n = h->digest_len; if (out) { capi_finish(h); memcpy(v, h->digest, n); } break;
    default: set_last_error(NTE_BAD_TYPE); RET(0); return;
    }
    uint32_t have = rd32(plen);
    wr32(plen, n);
    if (!out) { RET(1); return; }
    if (have < n) { set_last_error(234); RET(0); return; }   // ERROR_MORE_DATA
    memcpy(PTR(out), v, n);
    RET(1);
}
// CryptSetHashParam(hash, param, data, flags): HP_HASHVAL sets the value (for signing a precomputed hash)
void I_advapi32_dll_CryptSetHashParam(CPU *c) {
    CapiHash *h = capi_hash(A0);
    if (!h) { set_last_error(NTE_BAD_HASH); RET(0); return; }
    if ((uint32_t)A1 != 2 || !A2) { set_last_error(NTE_BAD_TYPE); RET(0); return; }
    memcpy(h->digest, PTR(A2), h->digest_len); h->done = 1;
    RET(1);
}
void I_advapi32_dll_CryptDestroyHash(CPU *c) {
    CapiHash *h = capi_hash(A0);
    if (!h) { set_last_error(NTE_BAD_HASH); RET(0); return; }
    h->magic = 0; free(h);
    RET(1);
}
// GetUserNameW(buf, *len)
void I_advapi32_dll_GetUserNameW(CPU *c) {
    static const char v[] = "Player";
    uint32_t n = A1 ? rd32(A1) : 0;
    if (A1) wr32(A1, sizeof v);
    if (n < sizeof v) { set_last_error(122); RET(0); return; }
    for (size_t i = 0; i < sizeof v; i++) wr16(A0 + 2 * i, (uint8_t)v[i]);
    RET(1);
}

// Security descriptors: the runtime ignores SECURITY_ATTRIBUTES, so building one just succeeds
void I_advapi32_dll_InitializeSecurityDescriptor(CPU *c) { memset(PTR(A0), 0, 40); wr8(A0, 1); RET(1); }   // revision 1
void I_advapi32_dll_SetSecurityDescriptorDacl(CPU *c) { RET(1); }

// ---------------- what DXVK's d3d11/dxgi import besides the CRT (src/ucrt.c) ----------------
void I_kernel32_dll_GetModuleHandleExW(CPU *c);
void I_kernel32_dll_DeviceIoControl(CPU *c) { set_last_error(50); RET(0); }   // ERROR_NOT_SUPPORTED
void I_kernel32_dll_GetHandleInformation(CPU *c) { if (A1) wr32(A1, 0); RET(1); }
// GetModuleHandleExA(flags, name or address, *module): the runtime's W version
void I_kernel32_dll_GetModuleHandleExA(CPU *c) {
    if ((A0 & 4) || !A1) { I_kernel32_dll_GetModuleHandleExW(c); return; }   // FROM_ADDRESS, or the exe
    uint16_t *w = utf8_to_w16(PTR(A1));
    c->rdx = G(w);
    I_kernel32_dll_GetModuleHandleExW(c);
    free(w);
}
// thread contexts and unwinding: only C++ exception handling (libgcc's SEH unwinder) uses them, unsupported
void I_kernel32_dll_GetThreadContext(CPU *c) { rt_log("[win32] GetThreadContext: not supported\n"); set_last_error(50); RET(0); }
void I_kernel32_dll_SetThreadContext(CPU *c) { rt_log("[win32] SetThreadContext: not supported\n"); set_last_error(50); RET(0); }
void I_kernel32_dll_RtlUnwindEx(CPU *c) { rt_log("[win32] RtlUnwindEx: exceptions are not supported\n"); rt_backtrace(c); abort(); }
void I_advapi32_dll_AllocateLocallyUniqueId(CPU *c) {   // LUID { low, high }
    static uint64_t next = 0x10000;
    uint64_t v = __atomic_add_fetch(&next, 1, __ATOMIC_RELAXED);
    wr32(A0, (uint32_t)v); wr32(A0 + 4, (uint32_t)(v >> 32));
    RET(1);
}
void I_advapi32_dll_RegNotifyChangeKeyValue(CPU *c) { RET(0); }   // accepted; the key never changes
// Monitor EDID (SetupAPI) and display paths (DisplayConfig): not available, DXVK then uses its defaults
void I_setupapi_dll_SetupDiGetClassDevsW(CPU *c) { set_last_error(13); RET((uint64_t)-1); }   // INVALID_HANDLE_VALUE
void I_setupapi_dll_SetupDiEnumDeviceInterfaces(CPU *c) { set_last_error(259); RET(0); }     // ERROR_NO_MORE_ITEMS
void I_setupapi_dll_SetupDiGetDeviceInterfaceDetailW(CPU *c) { set_last_error(13); RET(0); }
void I_setupapi_dll_SetupDiOpenDevRegKey(CPU *c) { set_last_error(13); RET((uint64_t)-1); }
void I_user32_dll_GetDisplayConfigBufferSizes(CPU *c) { RET(50); }   // ERROR_NOT_SUPPORTED
void I_user32_dll_QueryDisplayConfig(CPU *c) { RET(50); }
void I_user32_dll_DisplayConfigGetDeviceInfo(CPU *c) { RET(50); }

// ---------------- ole32, imm32 ----------------
void I_ole32_dll_CoCreateGuid(CPU *c) {
    uint8_t g[16]; arc4random_buf(g, sizeof g);
    g[7] = (uint8_t)((g[7] & 0x0F) | 0x40);   // version 4 (Data3 is little-endian)
    g[8] = (uint8_t)((g[8] & 0x3F) | 0x80);
    memcpy(PTR(A0), g, sizeof g);
    RET(0);
}
void I_imm32_dll_ImmDisableIME(CPU *c) { RET(1); }

// ---------------- input/audio odds and ends seen at startup ----------------
void I_user32_dll_GetMessageExtraInfo(CPU *c) { RET(0); }
void I_user32_dll_SendInput(CPU *c) { RET((uint32_t)A0); }   // (synthesized input, nothing to inject into): all "sent"
void I_winmm_dll_waveInGetNumDevs(CPU *c) { RET(0); }         // no capture devices (voice chat)
// PropVariantClear(pv): what the game clears comes from the WASAPI property store (a device name string, a format
// blob), small allocations it makes once per device: reset to VT_EMPTY, their memory is not reclaimed
void I_ole32_dll_PropVariantClear(CPU *c) { uint64_t p = A0; if (p) { wr64(p, 0); wr64(p + 8, 0); wr64(p + 16, 0); } RET(0); }

// ---------------- shell32: CommandLineToArgvW(cmdline, *argc) ----------------
// Windows rules: blanks separate arguments; quotes group; 2n backslashes + quote = n backslashes and a quote
// toggle, 2n+1 backslashes + quote = n backslashes and a literal quote. One LocalFree-able block.
void I_shell32_dll_CommandLineToArgvW(CPU *c) {
    const uint16_t *s = PTR(A0);
    size_t n = s ? w16len(s) : 0;
    uint16_t *buf = malloc((n + 1 + strlen(rt_game.exe) + 1) * sizeof *buf);   // room for the empty-line case
    size_t *start = malloc((n / 2 + 2) * sizeof *start);
    if (!buf || !start) { free(buf); free(start); RET(0); return; }
    size_t o = 0, argc = 0, i = 0;
    while (i < n) {
        while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
        if (i >= n) break;
        start[argc++] = o;
        int quoted = 0;
        while (i < n && (quoted || (s[i] != ' ' && s[i] != '\t'))) {
            size_t bs = 0;
            while (i < n && s[i] == '\\') { bs++; i++; }
            if (i < n && s[i] == '"') {
                for (size_t k = 0; k < bs / 2; k++) buf[o++] = '\\';
                if (bs % 2) buf[o++] = '"';
                else if (quoted && i + 1 < n && s[i + 1] == '"') { buf[o++] = '"'; i++; }
                else quoted = !quoted;
                i++;
            } else {
                for (size_t k = 0; k < bs; k++) buf[o++] = '\\';
                if (i < n && (quoted || (s[i] != ' ' && s[i] != '\t'))) buf[o++] = s[i++];
            }
        }
        buf[o++] = 0;
    }
    if (!argc) {   // empty command line: the program name only
        const char *e = rt_game.exe;
        start[argc++] = o;
        while (*e) buf[o++] = (uint8_t)*e++;
        buf[o++] = 0;
    }
    size_t head = (argc + 1) * 8;
    uint8_t *blk = rt_heap_alloc(head + o * 2, 0);
    if (!blk) { free(buf); free(start); RET(0); return; }
    memcpy(blk + head, buf, o * 2);
    for (size_t k = 0; k < argc; k++) wr64(G(blk) + 8 * k, G(blk + head + 2 * start[k]));
    wr64(G(blk) + 8 * argc, 0);
    if (A1) wr32(A1, (uint32_t)argc);
    free(buf); free(start);
    RET(G(blk));
}
