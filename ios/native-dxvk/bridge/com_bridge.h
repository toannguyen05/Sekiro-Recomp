// COM bridge runtime interface used by the generated thunks (prototype for design.md; compile check only).
// Guest code (translated, Win64 ABI) holds pointers to cb::Obj; the first qword is a guest vtable whose slots are
// rt_host_fn() addresses of the generated thunks. Each thunk reads its Win64 arguments from the CPU state, unwraps
// interface pointers (one load: Obj::native), calls DXVK native through a normal C++ virtual call and wraps the
// interface pointers it returns.
#pragma once
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <d3d10.h>
#include <cstdint>
#include <cstring>
#include <string>
extern "C" {
#include "cpu.h"          // framework/runtime/cpu.h: CPU, rd64/wr64 (guest memory is identity-mapped)
}
#undef C                  // cpu.h's "#define C (*c)" would clash with C++ code
#include "com_ifaces.h"

namespace cb {

  struct IfaceInfo { const char *name; int nslots; int base; gfn slots[MAX_SLOTS]; };
  extern const IfaceInfo g_ifaces[IF_COUNT];
  extern const GUID g_iids[IF_COUNT];

  // A guest-visible interface pointer. Weak: the DXVK object owns its lifetime; the destruction callback
  // (ID3DDestructionNotifier, implemented by every D3D11 and DXGI object of DXVK 2.7) frees it.
  struct Obj {
    uint64_t vtbl;        // guest vtable of 'iface' (array of rt_host_fn addresses)
    void    *native;      // DXVK's interface pointer
    int      iface;       // the leaf interface of its chain that DXVK implements (Texture2D1, Device5, ...)
    struct Ident *ident;  // the native object's identity (QI(IUnknown)): faces, destruction callback
  };

  // Win64 arguments by position (0 = this): rcx rdx r8 r9, then the stack above the return address and the
  // 32-byte shadow area. A float in position 1..3 is in xmm1..3; on the stack it is the low dword of its slot.
  static inline uint64_t a(CPU *c, int pos) {
    switch (pos) { case 0: return c->rcx; case 1: return c->rdx; case 2: return c->r8; case 3: return c->r9; }
    return rds64(c->rsp + 8 + 8 * (uint64_t)pos);
  }
  static inline float f(CPU *c, int pos) {
    if (pos <= 3) return c->xmm[pos].f[0];
    uint32_t u = (uint32_t)rds64(c->rsp + 8 + 8 * (uint64_t)pos); float v; std::memcpy(&v, &u, 4); return v;
  }
  static inline void st64(uint64_t g, uint64_t v) { wr64(g, v); }

  template<typename T> static inline T *self(CPU *c) { return static_cast<T *>(reinterpret_cast<Obj *>(c->rcx)->native); }
  template<typename T> static inline T *in(uint64_t g) { return g ? static_cast<T *>(reinterpret_cast<Obj *>(g)->native) : nullptr; }
  template<typename T> static inline T *const *in_array(uint64_t g, UINT n, T **tmp, UINT cap) {
    if (!g) return nullptr;
    if (n > cap) n = cap;
    for (UINT i = 0; i < n; i++) tmp[i] = in<T>(rd64(g + 8ull * i));
    return tmp;
  }

  uint64_t out(void *native, int iface);                     // find or make the Obj for a returned reference
  uint64_t out_iid(void *native, const GUID &iid, HRESULT *hr); // by IID (QueryInterface, GetParent, GetBuffer)
  void out_array(uint64_t g, IUnknown *const *natives, UINT n, int iface);
  const IUnknown *in_unknown(uint64_t g);                    // ours, or a native proxy of a guest IUnknown
  void unsupported(CPU *c, const char *what);
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC &d);     // WCHAR[] conversions (6 structs differ in layout)
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC1 &d);
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC2 &d);
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC3 &d);
  void to_guest(uint64_t g, const DXGI_OUTPUT_DESC &d);
  void to_guest(uint64_t g, const DXGI_OUTPUT_DESC1 &d);

  // a guest UTF-16 string as a native wchar_t (UTF-32) string
  class WStr {
  public:
    explicit WStr(uint64_t g) : m_null(!g) {
      for (const uint16_t *p = reinterpret_cast<const uint16_t *>(g); p && *p; p++) m_s.push_back(wchar_t(*p));
    }
    const wchar_t *get() const { return m_null ? nullptr : m_s.c_str(); }
  private:
    std::wstring m_s; bool m_null;
  };

}

namespace cb {
  void first_call(const char *method, CPU *c);   // logs a method's first call and its guest caller (bring-up)
}

// no C++ exception may unwind into translated code
#define CB_TRY try {
#define CB_CATCH(hr) } catch (...) { if (hr) c->rax = (uint32_t)E_FAIL; }
// each thunk logs its first call: which D3D11/DXGI methods the game uses, from where
#define CB_FIRST(name) do { static bool seen_; if (__builtin_expect(!seen_, 0)) { seen_ = true; cb::first_call(name, c); } } while (0)
