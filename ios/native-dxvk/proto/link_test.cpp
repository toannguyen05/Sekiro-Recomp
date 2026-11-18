// Link test: DXVK native (d3d11 + dxgi + core, static) in an iOS executable, with the runtime's C API stubbed.
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <cstdio>

extern "C" {
  void* rt_window_metal_layer(uint64_t) { return nullptr; }
  int   rt_window_client_size(uint64_t, int* w, int* h) { *w = 1600; *h = 900; return 1; }
  int   rt_display_count(void) { return 1; }
  int   rt_display_rect(int, int32_t r[4]) { r[0] = 0; r[1] = 0; r[2] = 2420; r[3] = 1668; return 1; }
  int   rt_display_mode(int, int mode, uint32_t* w, uint32_t* h, uint32_t* hz) { if (mode > 0) return 0; *w = 2420; *h = 1668; *hz = 120; return 1; }
  void  rt_display_set_mode(int, uint32_t, uint32_t) { }
  __attribute__((visibility("default"))) void* vkGetInstanceProcAddr(void*, const char*) { return nullptr; }

  HRESULT __stdcall CreateDXGIFactory1(REFIID riid, void** ppFactory);
  HRESULT __stdcall D3D11CreateDevice(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
                                      ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
}

int main() {
  IDXGIFactory1* factory = nullptr;
  HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory));
  std::printf("CreateDXGIFactory1 -> %x\n", unsigned(hr));
  ID3D11Device* device = nullptr;
  hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr);
  std::printf("D3D11CreateDevice -> %x\n", unsigned(hr));
  return 0;
}
