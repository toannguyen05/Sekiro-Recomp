// Link test: generated thunks + bridge runtime + DXVK native, with the framework's runtime stubbed. It also shows the
// path of a guest call: guest code loads the vtable slot and does call_ind -> call_ind_slow -> host function.
#include "com_bridge.h"
#include <cstdarg>
#include <cstdio>
#include <vector>

static std::vector<gfn> g_host;   // rt.c: hostfns[] (HOSTFN_BASE + 16 * i)
extern "C" {
  uint64_t rt_host_fn(gfn f, const char *) { g_host.push_back(f); return 0x7FF000000000ull + 16ull * (g_host.size() - 1); }
  void rt_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); std::vfprintf(stderr, fmt, ap); va_end(ap); }
  void *rt_window_metal_layer(uint64_t) { return nullptr; }
  int rt_window_client_size(uint64_t, int *w, int *h) { *w = 1600; *h = 900; return 1; }
  int rt_display_count(void) { return 1; }
  int rt_display_rect(int, int32_t r[4]) { r[0] = 0; r[1] = 0; r[2] = 2420; r[3] = 1668; return 1; }
  int rt_display_mode(int, int mode, uint32_t *w, uint32_t *h, uint32_t *hz) { if (mode > 0) return 0; *w = 2420; *h = 1668; *hz = 120; return 1; }
  void rt_display_set_mode(int, uint32_t, uint32_t) { }
  __attribute__((visibility("default"))) void *vkGetInstanceProcAddr(void *, const char *) { return nullptr; }
  void I_dxgi_dll_CreateDXGIFactory(CPU *c);
  void I_d3d11_dll_D3D11CreateDevice(CPU *c);
}
namespace cb { void init(); }

// what translated code does for "call [rax + 8 * slot]": call_ind -> call_ind_slow -> hostfns[i].fn(c); rsp += 8
static void guest_call_slot(CPU *c, uint64_t obj, int slot) {
  uint64_t target = rd64(rd64(obj) + 8ull * slot);
  c->rcx = obj;
  c->rsp -= 8;                                       // the return address the guest's call pushed
  g_host[(target - 0x7FF000000000ull) / 16](c);
  c->rsp += 8;
}

int main() {
  cb::init();
  static uint8_t stack[1 << 16];
  CPU cpu = { }; CPU *c = &cpu;
  c->rsp = uint64_t(uintptr_t(stack + sizeof(stack) - 256));
  uint64_t factory = 0;
  GUID iid = __uuidof(IDXGIFactory);
  c->rcx = uint64_t(uintptr_t(&iid)); c->rdx = uint64_t(uintptr_t(&factory));
  I_dxgi_dll_CreateDXGIFactory(c);
  std::printf("CreateDXGIFactory -> %x, guest IDXGIFactory %llx\n", unsigned(c->rax), (unsigned long long)factory);
  if (factory) guest_call_slot(c, factory, 2);       // IUnknown::Release, slot 2
  return 0;
}
