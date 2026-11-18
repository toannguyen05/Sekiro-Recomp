// Guest setjmp/longjmp on the host's _setjmp/_longjmp, with the translator's fix 7 (ios/windows/recomp_win.py).
//
// MSVC's longjmp loads the registers its _setjmp saved in the jmp_buf and jumps to setjmp's return address (through
// RtlUnwindEx when the buffer records a frame). Translated code can't jump into the middle of a translated
// function, so every call of _setjmp is translated as
//     if (_setjmp(rt_setjmp_slot(c))) { rt_setjmp_resume(c); <reload the register cache> } else F__setjmp(c);
// in the calling function's own host frame, and the guest longjmp is N_longjmp: it finds the host jmp_buf that
// was registered for the guest one and _longjmps there. Host frames in between (translated functions the guest
// longjmp skips) are dropped, as their guest frames are; C++ destructors in them are not run (MSVC's unwinding
// longjmp would run them).
//
// _JUMP_BUFFER (x64): Frame +0, Rbx +8, Rsp +0x10, Rbp +0x18, Rsi +0x20, Rdi +0x28, R12-R15 +0x30..+0x48,
// Rip +0x50, MxCsr +0x58, FpCsr +0x5C, Xmm6-Xmm15 +0x60..+0xF0.
#include "rt.h"
#include <setjmp.h>
#include <string.h>

#define NJB 256
typedef struct { uint64_t guest; jmp_buf hb; } HostJmp;
static __thread HostJmp jbs[NJB];
static __thread int njbs;
static __thread uint64_t lj_buf, lj_value;

// the host jmp_buf for the guest jmp_buf in rcx, at the guest _setjmp call (c->rsp: just below the caller's frame)
int *rt_setjmp_slot(CPU *c) {
    uint64_t g = c->rcx;
    // buffers in guest stack frames that have since returned (below the current stack pointer) can't be longjmp
    // targets any more: forget them, so the table holds the live ones only
    int k = 0;
    for (int i = 0; i < njbs; i++) {
        uint64_t a = jbs[i].guest;
        if (a != g && a >= c->stack_lo && a < c->rsp) continue;
        if (k != i) jbs[k] = jbs[i];
        k++;
    }
    njbs = k;
    for (int i = 0; i < njbs; i++) if (jbs[i].guest == g) return (int *)jbs[i].hb;
    if (njbs == NJB) {   // only heap buffers can pile up like this: reuse the oldest slot
        static int warned; if (!warned++) rt_log("[rt] setjmp: %d live jmp_bufs, reusing the oldest\n", NJB);
        memmove(&jbs[0], &jbs[1], (NJB - 1) * sizeof jbs[0]);
        njbs--;
    }
    jbs[njbs].guest = g;
    return (int *)jbs[njbs++].hb;
}

// back at the setjmp call after a longjmp: the guest registers it saved, and setjmp's result
void rt_setjmp_resume(CPU *c) {
    uint64_t jb = lj_buf;
    c->rbx = rd64(jb + 0x08); c->rsp = rd64(jb + 0x10); c->rbp = rd64(jb + 0x18);
    c->rsi = rd64(jb + 0x20); c->rdi = rd64(jb + 0x28);
    c->r12 = rd64(jb + 0x30); c->r13 = rd64(jb + 0x38); c->r14 = rd64(jb + 0x40); c->r15 = rd64(jb + 0x48);
    c->mxcsr = rd32(jb + 0x58); c->fcw = rd16(jb + 0x5C);
    for (int k = 0; k < 10; k++) memcpy(&c->xmm[6 + k], (const void *)(uintptr_t)(jb + 0x60 + 16 * (uint64_t)k), 16);
    c->rax = lj_value;
}

// longjmp(jmp_buf, value): MSVC's (vcruntime longjmp.asm), replaced (tools/native.txt)
void N_longjmp(CPU *c) {
    uint64_t g = c->rcx;
    uint32_t v = (uint32_t)c->rdx;
    for (int i = njbs - 1; i >= 0; i--)
        if (jbs[i].guest == g) {
            lj_buf = g; lj_value = v ? v : 1;
            _longjmp(jbs[i].hb, 1);
        }
    rt_log("[rt] longjmp to jmp_buf 0x%llx, which no translated setjmp registered\n", (unsigned long long)g);
    rt_backtrace(c);
    abort();
}
