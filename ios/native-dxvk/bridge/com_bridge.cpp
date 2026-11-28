// COM bridge runtime (prototype for design.md: compiled for arm64-apple-ios against DXVK native's headers).
// Identity: one cb::Obj per native interface pointer, found again through a sharded map, so every getter,
// QueryInterface and Create* returns the same guest pointer for the same DXVK interface pointer. Lifetime: the
// native object owns it; ID3DDestructionNotifier (all D3D11/DXGI objects of DXVK 2.7) frees its faces.
#include "com_bridge.h"
#include <mutex>
#include <unordered_map>
#include <vector>
#include <cstdlib>

extern "C" {
  uint64_t rt_host_fn(gfn f, const char *name);   // framework/runtime/rt.c:37
  void rt_log(const char *fmt, ...);
  HRESULT __stdcall CreateDXGIFactory(REFIID riid, void **ppFactory);              // DXVK native (dxgi_main.cpp)
  HRESULT __stdcall D3D11CreateDevice(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT,
                                      UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
}

namespace cb {

  struct Ident {                       // one per native COM identity (QueryInterface(IID_IUnknown))
    IUnknown *unk;
    std::vector<Obj *> faces;          // every interface pointer of this object the guest has seen
  };

  static uint64_t *g_vtbl_block;       // all guest vtables in one block: membership test for in_unknown
  static uint64_t g_vtbl[IF_COUNT], g_vtbl_lo, g_vtbl_hi;

  struct Shard { std::mutex mu; std::unordered_map<void *, Obj *> map; };
  static Shard g_shards[64];
  static Shard &shard(void *p) { return g_shards[(reinterpret_cast<uintptr_t>(p) >> 4) & 63]; }
  static std::mutex g_identMu;
  static std::unordered_map<IUnknown *, Ident *> g_idents;

  void init() {
    size_t total = 0;
    for (int i = 0; i < IF_COUNT; i++) total += size_t(g_ifaces[i].nslots);
    g_vtbl_block = static_cast<uint64_t *>(std::calloc(total, 8));
    uint64_t *v = g_vtbl_block;
    for (int i = 0; i < IF_COUNT; i++) {
      for (int k = 0; k < g_ifaces[i].nslots; k++) v[k] = rt_host_fn(g_ifaces[i].slots[k], g_ifaces[i].name);
      g_vtbl[i] = uint64_t(uintptr_t(v));
      v += g_ifaces[i].nslots;
    }
    g_vtbl_lo = uint64_t(uintptr_t(g_vtbl_block)); g_vtbl_hi = uint64_t(uintptr_t(v));
  }

  // The leaf interface of DXVK's class: the guest vtable must have every slot the object implements, so a later
  // QueryInterface for a derived version (ID3D11Device -> ID3D11Device1) can return the same Obj. Single chains
  // have one leaf; abstract bases are resolved per object with RTTI (DXVK native is compiled with it).
  template<typename T> static bool is(IUnknown *u) { return dynamic_cast<T *>(u) != nullptr; }
  static int leaf(void *native, int iface) {
    IUnknown *u = static_cast<IUnknown *>(native);
    switch (iface) {
      case IF_ID3D11Device: case IF_ID3D11Device1: case IF_ID3D11Device2: case IF_ID3D11Device3: case IF_ID3D11Device4:
        return IF_ID3D11Device5;
      case IF_ID3D11DeviceContext: case IF_ID3D11DeviceContext1: case IF_ID3D11DeviceContext2: case IF_ID3D11DeviceContext3:
        return IF_ID3D11DeviceContext4;
      case IF_ID3D11Texture2D: return IF_ID3D11Texture2D1;
      case IF_ID3D11Texture3D: return IF_ID3D11Texture3D1;
      case IF_ID3D11ShaderResourceView: return IF_ID3D11ShaderResourceView1;
      case IF_ID3D11RenderTargetView: return IF_ID3D11RenderTargetView1;
      case IF_ID3D11UnorderedAccessView: return IF_ID3D11UnorderedAccessView1;
      case IF_ID3D11BlendState: return IF_ID3D11BlendState1;
      case IF_ID3D11RasterizerState: case IF_ID3D11RasterizerState1: return IF_ID3D11RasterizerState2;
      case IF_ID3D11Query: case IF_ID3D11Predicate: return IF_ID3D11Query1;
      case IF_IDXGIFactory: case IF_IDXGIFactory1: case IF_IDXGIFactory2: case IF_IDXGIFactory3: case IF_IDXGIFactory4:
      case IF_IDXGIFactory5: case IF_IDXGIFactory6: return IF_IDXGIFactory7;
      case IF_IDXGIAdapter: case IF_IDXGIAdapter1: case IF_IDXGIAdapter2: case IF_IDXGIAdapter3: return IF_IDXGIAdapter4;
      case IF_IDXGIOutput: case IF_IDXGIOutput1: case IF_IDXGIOutput2: case IF_IDXGIOutput3: case IF_IDXGIOutput4:
      case IF_IDXGIOutput5: return IF_IDXGIOutput6;
      case IF_IDXGISwapChain: case IF_IDXGISwapChain1: case IF_IDXGISwapChain2: case IF_IDXGISwapChain3: return IF_IDXGISwapChain4;
      case IF_IDXGIDevice: case IF_IDXGIDevice1: case IF_IDXGIDevice2: case IF_IDXGIDevice3: return IF_IDXGIDevice4;
      case IF_IDXGISurface: case IF_IDXGISurface1: return IF_IDXGISurface2;
      case IF_IDXGIResource: return IF_IDXGIResource1;
      // abstract bases: what the object is
      case IF_IUnknown: case IF_IDXGIObject: case IF_IDXGIDeviceSubObject: case IF_ID3D11DeviceChild:
      case IF_ID3D11Resource: case IF_ID3D11View: case IF_ID3D11Asynchronous: {
        if (is<ID3D11Texture2D1>(u)) return IF_ID3D11Texture2D1;
        if (is<ID3D11Buffer>(u)) return IF_ID3D11Buffer;
        if (is<ID3D11ShaderResourceView1>(u)) return IF_ID3D11ShaderResourceView1;
        if (is<ID3D11RenderTargetView1>(u)) return IF_ID3D11RenderTargetView1;
        if (is<ID3D11DepthStencilView>(u)) return IF_ID3D11DepthStencilView;
        if (is<ID3D11UnorderedAccessView1>(u)) return IF_ID3D11UnorderedAccessView1;
        if (is<ID3D11Texture3D1>(u)) return IF_ID3D11Texture3D1;
        if (is<ID3D11Texture1D>(u)) return IF_ID3D11Texture1D;
        if (is<ID3D11Query1>(u)) return IF_ID3D11Query1;
        if (is<ID3D11Counter>(u)) return IF_ID3D11Counter;
        if (is<ID3D11DeviceContext4>(u)) return IF_ID3D11DeviceContext4;
        if (is<ID3D11Device5>(u)) return IF_ID3D11Device5;
        if (is<IDXGISwapChain4>(u)) return IF_IDXGISwapChain4;
        if (is<IDXGIFactory7>(u)) return IF_IDXGIFactory7;
        if (is<IDXGIAdapter4>(u)) return IF_IDXGIAdapter4;
        if (is<IDXGIOutput6>(u)) return IF_IDXGIOutput6;
        if (is<IDXGIDevice4>(u)) return IF_IDXGIDevice4;
        if (is<IDXGISurface2>(u)) return IF_IDXGISurface2;
        return iface;   // a state object, shader, input layout, ...: the static type is its only interface
      }
      default:
        return iface;
    }
  }

  static void onDestroyed(void *data) {   // runs in the DXVK object's destructor, on whatever thread released it last
    Ident *id = static_cast<Ident *>(data);
    std::vector<Obj *> faces;
    { std::lock_guard<std::mutex> g(g_identMu); faces.swap(id->faces); g_idents.erase(id->unk); }
    for (Obj *o : faces) {
      Shard &s = shard(o->native);
      { std::lock_guard<std::mutex> l(s.mu); s.map.erase(o->native); }
      delete o;
    }
    delete id;
  }

  static Ident *identOf(void *native) {
    IUnknown *unk = nullptr;
    static_cast<IUnknown *>(native)->QueryInterface(__uuidof(IUnknown), reinterpret_cast<void **>(&unk));
    if (!unk) unk = static_cast<IUnknown *>(native);
    else unk->Release();
    std::lock_guard<std::mutex> g(g_identMu);
    auto it = g_idents.find(unk);
    if (it != g_idents.end()) return it->second;
    Ident *id = new Ident { unk, { } };
    g_idents.emplace(unk, id);
    ID3DDestructionNotifier *dn = nullptr;
    if (SUCCEEDED(unk->QueryInterface(__uuidof(ID3DDestructionNotifier), reinterpret_cast<void **>(&dn))) && dn) {
      dn->RegisterDestructionCallback(onDestroyed, id, nullptr);
      dn->Release();
    }   // else: kept for the process lifetime (no DXVK 2.7 D3D11/DXGI object lacks the notifier)
    return id;
  }

  uint64_t out(void *native, int iface) {
    if (!native) return 0;
    Shard &s = shard(native);
    {
      std::lock_guard<std::mutex> l(s.mu);
      auto it = s.map.find(native);
      if (it != s.map.end()) return uint64_t(uintptr_t(it->second));
    }
    int lf = leaf(native, iface);
    Ident *id = identOf(native);
    Obj *o = new Obj { g_vtbl[lf], native, lf, id };
    {
      std::lock_guard<std::mutex> l(s.mu);
      auto r = s.map.emplace(native, o);
      if (!r.second) { delete o; return uint64_t(uintptr_t(r.first->second)); }   // another thread was first
    }
    std::lock_guard<std::mutex> g(g_identMu);
    id->faces.push_back(o);
    return uint64_t(uintptr_t(o));
  }

  static int ifaceOf(const GUID &iid) {
    for (int i = 0; i < IF_COUNT; i++) if (g_iids[i] == iid) return i;
    return IF_NONE;
  }

  uint64_t out_iid(void *native, const GUID &iid, HRESULT *hr) {
    if (!native) return 0;
    int i = ifaceOf(iid);
    if (i == IF_NONE) {   // a DXVK-private interface (IDXGIVkInteropDevice, ID3D11VkExtDevice, ...): not bridged
      static_cast<IUnknown *>(native)->Release();
      *hr = E_NOINTERFACE;
      return 0;
    }
    return out(native, i);
  }

  void out_array(uint64_t g, IUnknown *const *natives, UINT n, int iface) {
    for (UINT i = 0; i < n; i++) wr64(g + 8ull * i, out(natives[i], iface));
  }

  const IUnknown *in_unknown(uint64_t g) {
    if (!g) return nullptr;
    uint64_t vt = rd64(g);
    if (vt >= g_vtbl_lo && vt < g_vtbl_hi) return static_cast<IUnknown *>(reinterpret_cast<Obj *>(g)->native);
    rt_log("[d3d] a guest COM object passed to SetPrivateDataInterface: not supported yet\n");
    return nullptr;   // a native proxy calling the guest's AddRef/Release (guest_call) would go here
  }

  void unsupported(CPU *c, const char *what) {
    rt_log("[d3d] %s: not bridged\n", what);
    c->rax = uint32_t(E_NOTIMPL);
  }

  void first_call(const char *method, CPU *c) {
    rt_log("[d3d] first call: %s (from 0x%llx)\n", method, (unsigned long long)rds64(c->rsp));
  }

  static void init_once() {
    static std::once_flag once;
    std::call_once(once, [] {
      init();
      rt_log("[d3d] DXVK native: %d interfaces bridged\n", int(IF_COUNT));
    });
  }

  // WCHAR is wchar_t natively (4 bytes): the Win64 layouts of the 6 structs that hold WCHAR[] (all others match)
  struct G_ADAPTER_DESC { uint16_t Description[128]; UINT VendorId, DeviceId, SubSysId, Revision;
                          uint64_t DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory; LUID AdapterLuid; };
  static_assert(sizeof(G_ADAPTER_DESC) == 304, "Win64 DXGI_ADAPTER_DESC");
  struct G_OUTPUT_DESC { uint16_t DeviceName[32]; RECT DesktopCoordinates; BOOL AttachedToDesktop;
                         DXGI_MODE_ROTATION Rotation; uint64_t Monitor; };
  static_assert(sizeof(G_OUTPUT_DESC) == 96, "Win64 DXGI_OUTPUT_DESC");
  template<size_t N> static void utf16(uint16_t (&dst)[N], const WCHAR *src) {
    for (size_t i = 0; i < N; i++) dst[i] = uint16_t(src[i] < 0x10000 ? src[i] : 0xFFFD);   // names are ASCII
  }
  template<typename D> static void adapter(uint64_t g, const D &d) {
    G_ADAPTER_DESC *o = reinterpret_cast<G_ADAPTER_DESC *>(g);
    utf16(o->Description, d.Description);
    o->VendorId = d.VendorId; o->DeviceId = d.DeviceId; o->SubSysId = d.SubSysId; o->Revision = d.Revision;
    o->DedicatedVideoMemory = d.DedicatedVideoMemory; o->DedicatedSystemMemory = d.DedicatedSystemMemory;
    o->SharedSystemMemory = d.SharedSystemMemory; o->AdapterLuid = d.AdapterLuid;
  }
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC &d) { adapter(g, d); }
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC1 &d) { adapter(g, d); wr32(g + 304, d.Flags); }
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC2 &d) {
    adapter(g, d); wr32(g + 304, d.Flags); wr32(g + 308, d.GraphicsPreemptionGranularity); wr32(g + 312, d.ComputePreemptionGranularity);
  }
  void to_guest(uint64_t g, const DXGI_ADAPTER_DESC3 &d) {
    adapter(g, d); wr32(g + 304, d.Flags); wr32(g + 308, d.GraphicsPreemptionGranularity); wr32(g + 312, d.ComputePreemptionGranularity);
  }
  void to_guest(uint64_t g, const DXGI_OUTPUT_DESC &d) {
    G_OUTPUT_DESC *o = reinterpret_cast<G_OUTPUT_DESC *>(g);
    utf16(o->DeviceName, d.DeviceName);
    o->DesktopCoordinates = d.DesktopCoordinates; o->AttachedToDesktop = d.AttachedToDesktop; o->Rotation = d.Rotation;
    o->Monitor = uint64_t(uintptr_t(d.Monitor));   // display_ios.c's HMONITOR encoding (Recomp WSI)
  }
  void to_guest(uint64_t g, const DXGI_OUTPUT_DESC1 &d) {
    DXGI_OUTPUT_DESC base = { };
    std::memcpy(base.DeviceName, d.DeviceName, sizeof(base.DeviceName));
    base.DesktopCoordinates = d.DesktopCoordinates; base.AttachedToDesktop = d.AttachedToDesktop;
    base.Rotation = d.Rotation; base.Monitor = d.Monitor;
    to_guest(g, base);
    std::memcpy(reinterpret_cast<void *>(g + 96), &d.BitsPerColor, 152 - 96);   // the rest has the same layout
  }

}

// ---- the game's two graphics imports (sekiro.exe: d3d11.dll!D3D11CreateDevice, dxgi.dll!CreateDXGIFactory) ----
// They replace the translated DXVK modules' forwarders (gen_d3d11/tables.c, gen_dxgi/tables.c).
extern "C" void I_dxgi_dll_CreateDXGIFactory(CPU *c) {   // (REFIID riid, void **ppFactory)
  cb::init_once();
  const GUID &riid = *reinterpret_cast<const GUID *>(cb::a(c, 0));
  uint64_t g = cb::a(c, 1); void *f = nullptr;
  HRESULT hr = CreateDXGIFactory(riid, g ? &f : nullptr);
  if (g) wr64(g, SUCCEEDED(hr) ? cb::out_iid(f, riid, &hr) : 0);
  c->rax = uint32_t(hr);
}

extern "C" void I_d3d11_dll_D3D11CreateDevice(CPU *c) {
  // (pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion, ppDevice, pFeatureLevel,
  //  ppImmediateContext): 10 arguments, 6 of them on the stack
  cb::init_once();
  IDXGIAdapter *adapter = cb::in<IDXGIAdapter>(cb::a(c, 0));
  uint64_t gdev = cb::a(c, 7), gctx = cb::a(c, 9);
  ID3D11Device *dev = nullptr; ID3D11DeviceContext *ctx = nullptr;
  HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE(uint32_t(cb::a(c, 1))), reinterpret_cast<HMODULE>(cb::a(c, 2)),
    UINT(cb::a(c, 3)), reinterpret_cast<const D3D_FEATURE_LEVEL *>(cb::a(c, 4)), UINT(cb::a(c, 5)), UINT(cb::a(c, 6)),
    gdev ? &dev : nullptr, reinterpret_cast<D3D_FEATURE_LEVEL *>(cb::a(c, 8)), gctx ? &ctx : nullptr);
  if (gdev) wr64(gdev, cb::out(dev, cb::IF_ID3D11Device));
  if (gctx) wr64(gctx, cb::out(ctx, cb::IF_ID3D11DeviceContext));
  c->rax = uint32_t(hr);
}
