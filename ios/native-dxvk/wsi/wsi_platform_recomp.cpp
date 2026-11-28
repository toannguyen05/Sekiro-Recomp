// Prototype of a DXVK WSI backend for the Recomp-Framework iOS runtime (compile check for design.md).
// HWND = the framework's guest window handle (window.c, HWND_BASE + 16 * i), passed through D3D11/DXGI untouched.
// HMONITOR = display_ios.c's fake handle (HMON_BASE | (index + 1)), so a DXGI_OUTPUT_DESC.Monitor the game passes to
// GetMonitorInfoW (a guest user32 import) names the same display.
#if defined(DXVK_WSI_RECOMP)

#define VK_USE_PLATFORM_METAL_EXT 1
#include "../wsi_platform.h"
#include "../wsi_edid.h"
#include "../../util/log/log.h"

#include <cstring>

extern "C" {
  // Sekiro-Recomp/ios/runtime and framework/runtime, native-callable
  void* rt_window_metal_layer(uint64_t hwnd);                    // framework/runtime/window.c:472 (exists)
  int   rt_window_client_size(uint64_t hwnd, int* cw, int* ch);  // framework/runtime/window.c:480 (exists)
  int   rt_display_count(void);                                  // new: display_ios.c disp_count()
  int   rt_display_rect(int index, int32_t r[4]);                // new: rt_primary_rect() exists for display 0
  int   rt_display_mode(int index, int mode, uint32_t* w, uint32_t* h, uint32_t* hz);  // new: -1 current, -2 native
  void  rt_display_set_mode(int index, uint32_t w, uint32_t h);  // new: change_settings() + win_relayout(); 0x0 = native
}

namespace dxvk::wsi {

  constexpr uint64_t HmonBase = 0x4D4F4E0000000000ull;   // display_ios.c HMON_BASE

  static HMONITOR toHmonitor(int i) {
    return reinterpret_cast<HMONITOR>(HmonBase | uint64_t(i + 1));
  }

  static int fromHmonitor(HMONITOR h) {
    uint64_t v = reinterpret_cast<uint64_t>(h);
    if ((v & ~0xFFFFull) != HmonBase)
      return -1;
    int i = int(v & 0xFFFF) - 1;
    return i >= 0 && i < rt_display_count() ? i : -1;
  }

  static uint64_t fromHwnd(HWND h) {
    return reinterpret_cast<uint64_t>(h);
  }

  static bool getMode(HMONITOR hMonitor, int mode, WsiMode* pMode) {
    int i = fromHmonitor(hMonitor);
    uint32_t w = 0, h = 0, hz = 0;
    if (i < 0 || !rt_display_mode(i, mode, &w, &h, &hz))
      return false;
    pMode->width        = w;
    pMode->height       = h;
    pMode->refreshRate  = WsiRational { hz * 1000u, 1000u };
    pMode->bitsPerPixel = 32;
    pMode->interlaced   = false;
    return true;
  }

  class RecompWsiDriver : public WsiDriver {

  public:

    std::vector<const char*> getInstanceExtensions() override {
      return { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME };
    }

    HMONITOR getDefaultMonitor() override {
      return enumMonitors(0);
    }

    HMONITOR enumMonitors(uint32_t index) override {
      return int(index) < rt_display_count() ? toHmonitor(int(index)) : nullptr;
    }

    HMONITOR enumMonitors(const LUID* adapterLUID[], uint32_t numLUIDs, uint32_t index) override {
      return enumMonitors(index);
    }

    bool getDisplayName(HMONITOR hMonitor, WCHAR (&Name)[32]) override {
      int i = fromHmonitor(hMonitor);
      if (i < 0)
        return false;
      // WCHAR is wchar_t (4 bytes) in DXVK native: the COM bridge converts DXGI_OUTPUT_DESC to UTF-16
      std::memset(Name, 0, sizeof(Name));
      const char* prefix = "\\\\.\\DISPLAY";
      size_t n = 0;
      for (; prefix[n]; n++)
        Name[n] = WCHAR(prefix[n]);
      Name[n] = WCHAR('1' + i);
      return true;
    }

    bool getDesktopCoordinates(HMONITOR hMonitor, RECT* pRect) override {
      int i = fromHmonitor(hMonitor);
      int32_t r[4];
      if (i < 0 || !rt_display_rect(i, r))
        return false;
      pRect->left = r[0]; pRect->top = r[1]; pRect->right = r[2]; pRect->bottom = r[3];
      return true;
    }

    bool getDisplayMode(HMONITOR hMonitor, uint32_t modeNumber, WsiMode* pMode) override {
      return getMode(hMonitor, int(modeNumber), pMode);
    }

    bool getCurrentDisplayMode(HMONITOR hMonitor, WsiMode* pMode) override {
      return getMode(hMonitor, -1, pMode);
    }

    bool getDesktopDisplayMode(HMONITOR hMonitor, WsiMode* pMode) override {
      return getMode(hMonitor, -2, pMode);
    }

    WsiEdidData getMonitorEdid(HMONITOR hMonitor) override {
      return { };   // no EDID on an iPad: DXGI falls back to sRGB / Rec.709 metadata
    }

    void getWindowSize(HWND hWindow, uint32_t* pWidth, uint32_t* pHeight) override {
      int cw = 0, ch = 0;
      rt_window_client_size(fromHwnd(hWindow), &cw, &ch);
      if (pWidth)  *pWidth  = uint32_t(cw);
      if (pHeight) *pHeight = uint32_t(ch);
    }

    void resizeWindow(HWND hWindow, DxvkWindowState* pState, uint32_t width, uint32_t height) override {
      // ResizeTarget: the game sizes its own window through user32 (SetWindowPos), as today
    }

    bool setWindowMode(HMONITOR hMonitor, HWND hWindow, DxvkWindowState* pState, const WsiMode& mode) override {
      int i = fromHmonitor(hMonitor);
      if (i < 0)
        return false;
      rt_display_set_mode(i, mode.width, mode.height);   // emulated mode, scaled to the screen (as ChangeDisplaySettings today)
      return true;
    }

    bool enterFullscreenMode(HMONITOR hMonitor, HWND hWindow, DxvkWindowState* pState, bool modeSwitch) override {
      return true;   // the view is always full screen (letterboxed)
    }

    bool leaveFullscreenMode(HWND hWindow, DxvkWindowState* pState, bool restoreCoordinates) override {
      return true;
    }

    bool restoreDisplayMode() override {
      rt_display_set_mode(0, 0, 0);
      return true;
    }

    HMONITOR getWindowMonitor(HWND hWindow) override {
      return toHmonitor(0);
    }

    bool isWindow(HWND hWindow) override {
      int cw = 0, ch = 0;
      return rt_window_client_size(fromHwnd(hWindow), &cw, &ch) != 0;
    }

    bool isMinimized(HWND hWindow) override {
      return false;
    }

    bool isOccluded(HWND hWindow) override {
      return false;
    }

    void updateFullscreenWindow(HMONITOR hMonitor, HWND hWindow, bool forceTopmost) override {
    }

    VkResult createSurface(HWND hWindow, PFN_vkGetInstanceProcAddr pfnVkGetInstanceProcAddr,
                           VkInstance instance, VkSurfaceKHR* pSurface) override {
      auto pfnCreate = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(
        pfnVkGetInstanceProcAddr(instance, "vkCreateMetalSurfaceEXT"));
      void* layer = rt_window_metal_layer(fromHwnd(hWindow));   // the CAMetalLayer of cocoa_ios.m's RTView
      if (!pfnCreate || !layer) {
        Logger::err("Recomp WSI: no CAMetalLayer for this window");
        return VK_ERROR_INITIALIZATION_FAILED;
      }
      VkMetalSurfaceCreateInfoEXT info = { VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT };
      info.pLayer = reinterpret_cast<const CAMetalLayer*>(layer);
      return pfnCreate(instance, &info, nullptr, pSurface);
    }

  };

  static bool createRecompWsiDriver(WsiDriver** driver) {
    *driver = new RecompWsiDriver();
    return true;
  }

  WsiBootstrap RecompWSI = { "Recomp", createRecompWsiDriver };

  // without libdisplay-info (no EDID here)
  std::optional<WsiDisplayMetadata> parseColorimetryInfo(const WsiEdidData& edidData) {
    return std::nullopt;
  }

}

#endif
