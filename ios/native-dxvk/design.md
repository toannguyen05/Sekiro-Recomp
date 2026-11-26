# Native DXVK for Sekiro-Recomp on iOS: feasibility study and design

**Status (2026-11-19): done and the default build.** M1–M4 below: `build-dxvk-native.sh` builds DXVK native, the
bridge (`bridge/`) and the generated thunks into one static library that `ios/windows/build-ipa.sh` links (the
translated DLLs only with `DXVK_NATIVE=0`); `vk_ios.c` took over vulkan.c's fixes (`RT_DXVK_NATIVE`). The first
device run went to gameplay. Sekiro calls 111 methods, all generated thunks (none of §4.5's hand-written cases).
Measured at 60 fps against the translated DXVK: dxvk-cs 26 → 22 % of a core, GXWorkers 130 → 117 % summed,
dxvk-queue 4 → 0 %, fewer hitches; the main thread (game code) is unchanged, so the gain was ~0.2 core, at the low
end of §6's estimate. The prototypes in `proto/` are the study's; the build uses `bridge/` and `wsi/`.

Scope: replace the translated DXVK 2.7.1 Windows DLLs (`dxgi.dll`, `d3d11.dll`, x86 → arm64 by the translator) with
DXVK built from source as native arm64 iOS code, called by the translated game through generated Win64 COM thunks.
No repository was changed. Everything below was checked against the sources; experiments ran in this scratchpad
(paths in Appendix A). Paths are relative to `Sekiro-Recomp/` unless they start with `dxvk/` (DXVK v2.7.1, commit
c3dd74b, cloned with submodules into `scratchpad/dxvknative/dxvk`).

## Verdict

- **Feasible, no hard blocker found.** DXVK native (core, DXBC, SPIR-V, DXGI, D3D11, D3D10 sources) compiles for
  `arm64-apple-ios26.0` with TheosWin clang++ 19 and the iOS 26.5 SDK's libc++ on this PC: **154 translation units,
  0 errors, ~20 s** (24 jobs), after a ~40-line portability patch plus a new 200-line WSI backend. It **links** into an
  iOS executable (4.2 MB, only libc++ and libSystem), and so does the complete chain *generated COM thunks + bridge
  runtime + DXVK native* (4.4 MB).
- **The COM boundary is regular enough to generate.** The MinGW/widl headers DXVK ships contain C vtable structs with
  every Win64 slot in order. A 180-line prototype generator produced thunks for **95 interfaces (2,202 vtable slots,
  393 unique methods)**; the output compiles for iOS. Of 226 D3D11/DXGI structs/unions, **220 have identical Win64 and
  arm64 layouts**; the 6 that differ are the DXGI adapter/output descriptions (WCHAR is 4 bytes natively). Only 2
  methods take a float argument, 1 takes a struct by value (LUID). 10–15 methods need hand-written thunks
  (private-data interfaces, one guest callback, event handles); M0 shows which of them Sekiro calls at all.
- **What the game reaches is small:** it imports only `D3D11CreateDevice` and `CreateDXGIFactory`, and the only
  interface IIDs in its image are IDXGIFactory, IDXGIDevice, ID3D11Texture2D and ID3D11InfoQueue: the D3D11.0 /
  DXGI 1.0 surface (45 interfaces, 237 methods). The generator covers everything anyway.
- **Gain (estimate, to be measured first, M0):** ~0.3–0.7 of a core less CPU at the median gameplay load (dxvk-cs
  31 %, render workers 84 % summed today), more in heavy scenes; DXBC→SPIR-V compiles 2.5–4x faster (fewer/shorter
  hitches, KosmicKrisp's own pipeline compiles unchanged); C++ exceptions inside DXVK work (today they abort). FPS
  rises only where the CPU side is on the critical path: likely +5–20 % in the 40–49 fps scenes, ~0 on the 28 fps
  plateau, which looks GPU/pacing-bound.
- **Biggest risks:** the bridge's object identity/lifetime rules and array-length table (all D3D11 semantics pass
  through it); guest-side fixes that live in `framework/runtime/vulkan.c` today and must move to `ios/runtime/vk_ios.c`
  (above all VK_SUBOPTIMAL_KHR, which makes DXVK recreate its swapchain); 512 KB default `std::thread` stacks on iOS.
- **Effort:** ~4–6 developer-weeks to a native build at parity, first native frame after ~2–3 weeks. Keep the
  translated DXVK path behind a build switch for A/B testing.

## 0. What was checked

| Experiment | Result | Evidence |
|---|---|---|
| Trial build of DXVK native for arm64-apple-ios26.0 (TheosWin clang++ 19, `-std=c++17 -O2 -mcpu=apple-m3`) | 1st try: most units failed, on 5 portability problems (§2.3); after the patch 154/154 compile, only 8 `-Wunused-lambda-capture` warnings | `scripts/trial-build.sh`, `build/t4/log`, `dxvk-2.7.1-ios.patch` |
| Link test: DXVK native static + stubs, calling CreateDXGIFactory1/D3D11CreateDevice | links; 1 duplicate symbol fixed (`Logger::s_instance`) | `proto/link_test.cpp`, `build/t4/link_test` |
| DXVK's 55 GLSL shaders (53 core + 2 d3d11) with the Android NDK's `glslc` (shaderc 2022.3) | 55/55 | `build/t4/gen/*.h` |
| Generated COM thunks + bridge runtime + DXVK native | compile and link | `scripts/gen_com.py`, `proto/com_bridge.*`, `build/gen_com/` |
| Struct layouts, Win64 vs arm64 iOS, same headers (clang `-fdump-record-layouts-simple`) | 226 records, 220 identical, 6 differ | `scripts/layout_tu.py`, `layout_cmp.py`, `build/layout/` |
| IIDs in `ios/build/sekiro.unpacked.exe` | 4 of 207 known D3D/DXGI IIDs | `scripts/iid_scan.py` |
| RTTI vtable map of the translated d3d11.dll (decodes a call histogram today) | e.g. `ID3D11DeviceContext::DrawIndexed` = `F_1465e5660` | `scripts/vtable_map.py`, `build/vtmap_d3d11.txt` |
| meson 1.6.1 + cross file on this Windows host | stops at `dxvk/meson.build:163` (SDL/GLFW required); linker misdetected as lld-link | `build/meson1/meson-logs` |
| CPU per thread vs fps on the device | 71 gameplay windows of `[perf]`/`[fps]` lines | `ios/build/device/Sekiro-recomp.log` |

## 1. Today's path and where the CPU goes

```
game (translated)            translated DXVK (dxgi 0x146000000, d3d11 0x146400000)      native
GXWorker x7 / main / render ─call [vtbl+k]→ call_ind_slow → rt_find_func (binary search) → D3D11 (deferred ctx)
                                                                       ↓ CS chunks
                                     dxvk-cs, dxvk-queue, dxvk-submit (guest threads) ─→ I_vulkan_1_dll_* thunks
                                                                                      → vk_ios.c → KosmicKrisp
```

- A COM call into DXVK goes through `call_ind_slow` (`framework/runtime/rt.c:90`): the target is outside the exe's
  `.text`, so `rt_find_func` loops over the modules and binary-searches the module's function table (14,500 entries
  for d3d11, 9,708 for dxgi, per the log; `rt.c:79-88`). DXVK's own virtual calls (every CS command's `exec`,
  std::function) take the same path.
- Every aligned guest access is an acquire load or release store (`framework/runtime/cpu.h:61-117`); the x86 code
  grows 3.3x: 5.42 MB of x86 `.text` (d3d11.dll 3.21 + dxgi.dll 2.21) became 18.0 MB of arm64 (`libd3d11.a` 10.75 +
  `libdxgi.a` 7.27). The native build of the same sources is 1.81 MB of `__text` (one copy of the core, no static
  libstdc++/Win32 parts).
- Measured on the iPad (median of 71 gameplay windows, % of one core): fps 28.2 (21.6–49.4), game main 36 % (21–78),
  **dxvk-cs 31 % (22–74)**, **GXWorker:1..7 summed 84 % (60–143)**, GXRenderThread 4 % (0–21), KosmicKrisp's
  `q:com.Metal4.SubmissionQueue` 30 % (7–70), dxvk-queue/submit 6 %, process total ~2.6 cores (1.5–4.1).

## 2. Building DXVK native for arm64-apple-ios on this PC

### 2.1 Parts needed (the d3d11 + dxgi targets of `dxvk/src/meson.build`)

| Library | Sources (`dxvk/src/...`) | Size | Notes |
|---|---|---|---|
| util | 19 files of `util/meson.build` (env, string, thread, com, config, log, sha1, sync) | 8 kLOC | |
| wsi | `wsi_platform.cpp` + new `recomp/wsi_platform_recomp.cpp` | 3 kLOC | Win32/SDL/GLFW backends not built |
| spirv, vulkan | 3 + 2 files | 7.7 kLOC | |
| dxvk (core) | 50 + 4 HUD files, 53 GLSL shaders | 60 kLOC | `dxvk_openvr/openxr.cpp` are Windows-only |
| dxbc | 13 files | 15 kLOC | DXBC → SPIR-V |
| dxgi | 10 files | 6 kLOC | `dxgi_format.cpp` is shared with d3d11: compiled once in one image |
| d3d11 (+ d3d10) | 37 + 14 files, 2 GLSL shaders | 35 kLOC | the d3d11 target compiles the d3d10 sources too |

d3d9/d3d8/dxso are not needed (`-Denable_d3d9=false`). libdisplay-info (EDID parsing, `wsi_edid.cpp`) is not needed:
an iPad has no EDID; the WSI file defines `parseColorimetryInfo` (`dxvk/src/wsi/wsi_edid.h:35`) returning nothing,
and DXGI falls back to sRGB/Rec.709 metadata.

### 2.2 Toolchain and C++ library

- Flags as in `ios/windows/build-ipa.sh:32`: `clang++.exe -target arm64-apple-ios26.0 -mcpu=apple-m3 -isysroot
  iPhoneOS26.5.sdk -std=c++17` (DXVK's default, `dxvk/meson.build:1`), plus the include dirs of
  `dxvk/meson.build:144-148` (`include/native`, `include/native/windows`, `include/native/directx`), Vulkan/SPIR-V
  headers from the submodules, and each library's own source directory (meson's implicit include directory: DXVK
  relies on it, e.g. `util/com/com_destruction_notifier.h:5` includes `"../util/thread.h"`).
- The SDK's libc++ (`usr/include/c++/v1`, `libc++.tbd`) had everything DXVK 2.7.1 uses at deployment target 26.0
  (no availability errors, no unresolved symbols at link time; e.g. `std::filesystem::create_directories`,
  `util_env.cpp:146`, needs iOS 13). Exceptions and RTTI stay on (DXVK throws `DxvkError`; the bridge uses
  `dynamic_cast`).
- DXVK already has arm64 paths (`dxvk/src/util/util_bit.h:3-11` `DXVK_ARCH_ARM64`, `sync/sync_spinlock.h:26` `yield`;
  `__builtin_ctz/clz` replace the x86 `tzcnt` asm that needed translator fix 3). The x86-only `-msse*` flags of
  `dxvk/meson.build:12-16` are simply not passed.

### 2.3 Source changes (all found by the trial build; `dxvk-2.7.1-ios.patch`, 40 lines)

| File | Problem on iOS | Change |
|---|---|---|
| `src/util/util_win32_compat.h:3` | `#if defined(__unix__)`: Apple defines neither `__unix__` nor `__linux__`, so `LoadLibraryA/GetProcAddress/FreeLibrary` were undeclared (`vulkan_loader.cpp`) | `|| defined(__APPLE__)` |
| `src/util/util_bit.h:163-205` | Darwin: `uint64_t` is `unsigned long long`, `size_t`/`uintptr_t` are `unsigned long`: `lzcnt(size_t)` (`util_small_vector.h:197`) and `tzcnt(uintptr_t)` (`dxvk/dxvk_bind_mask.h:147`) were ambiguous: 99 errors | `unsigned long` overloads of tzcnt/bsf/lzcnt under `__APPLE__` |
| `src/util/util_math.h:7` | `size_t` without `<cstddef>` (libc++ includes less transitively) | include it |
| `src/util/util_env.cpp:79-108` | `getExePath` has no Apple branch (falls off the end, UB) | `_NSGetExecutablePath`; better: return the guest exe name (see §2.5) |
| `src/util/util_env.cpp:130` | `pthread_setname_np(pthread_self(), name)`: Apple's takes only the name | Apple branch |
| `src/dxgi/dxgi_main.cpp:6`, `src/d3d11/d3d11_main.cpp:12` | each "DLL" defines `Logger::s_instance`: duplicate symbol in one image | `#ifndef DXVK_SINGLE_IMAGE` around dxgi's |
| `src/vulkan/vulkan_loader.cpp:12-42` | looks for `libvulkan.so` | on Apple, `dlsym(RTLD_DEFAULT, "vkGetInstanceProcAddr")`: the app exports it (`ios/runtime/vk_ios.c:152`, linked `-export_dynamic`) |
| `src/wsi/wsi_platform.h:105-116`, `wsi_platform.cpp:11-38` | only Win32/SDL3/SDL2/GLFW backends; non-Windows builds require `DXVK_WSI_DRIVER` | register `RecompWSI` under `DXVK_WSI_RECOMP`, default hint "Recomp" |
| new `src/wsi/recomp/wsi_platform_recomp.cpp` | | §3 (`proto/wsi_platform_recomp.cpp`, compiled) |

Recommended on top (compile fine as is, matter at run time):
- `src/util/thread.h:309`: non-Windows `dxvk::thread` is a `std::thread`, which on iOS gets the 512 KB secondary-thread
  stack. DXVK's pipeline workers (`dxvk_pipemanager.cpp:85`) run KosmicKrisp's SPIR-V→NIR→MSL compile inside
  `vkCreateGraphicsPipelines`; today those threads are guest threads with 8 MB host stacks
  (`framework/runtime/handles.c:388`). Use pthreads with `pthread_attr_setstacksize(8 MB)`, and map
  `ThreadPriority::Lowest` to `QOS_CLASS_UTILITY`.
- `src/util/util_win32_compat.h:25-68`: `CreateSemaphoreA/ReleaseSemaphore/SetEvent/CloseHandle` are stubs, so the
  frame-latency waitable object (`d3d11_swapchain.cpp:498`) and event-signalling APIs do nothing natively. Not
  reachable from Sekiro (§5); if a game needs them, back them with the framework's handle table.
- `src/dxgi/dxgi_swapchain_dispatcher.h:7-50`: the object the game sees as IDXGISwapChain deletes itself when its
  refcount hits 0 and forwards QueryInterface(ID3DDestructionNotifier) to the inner swapchain (with a warning). Give it
  its own notifier (10 lines) or let the bridge treat its final Release as destruction (§4.2).

### 2.4 Shaders

DXVK compiles 55 GLSL shaders to SPIR-V headers with `glslangValidator --vn NAME` (`dxvk/meson.build:185-199`).
`glslc --target-env=vulkan1.3 -mfmt=c` from the Android NDK already on this PC compiled all 55; a 3-line wrapper adds
`const uint32_t NAME[] = ... ;`. The headers are platform-independent: they can also be generated once per DXVK version.

### 2.5 Behavioural details of a native build

- `env::getExeName()` feeds DXVK's app profiles (`util/config/config.cpp:1417`), log names (`log/log.cpp:139`) and
  `VkApplicationInfo` (`dxvk_instance.cpp:223`, "sekiro.exe" in today's log, also what `vulkan.c:59` gives Mesa's
  driconf). Return the guest exe name (`rt_game.exe`) from the patched `getExePath` so profiles, logs and KosmicKrisp's
  driconf entries match today's. DXVK 2.7.1 has no Sekiro profile, so nothing else changes.
- Settings come from `getenv` directly (`util_env.cpp:21-36`); framework patch 0004 (DXVK_* through the guest's
  GetEnvironmentVariable) is not needed. `boot_ios.m:164` already sets `DXVK_LOG_LEVEL`; `dxvk.conf` is read from the
  current directory (the game folder) as today.
- Windows-only DXVK paths drop out: OpenVR/OpenXR providers (`dxvk_instance.cpp:44-47`), the failing LoadLibrary probes
  in today's log (openvr_api_dxvk, wineopenxr, libxess, dxgitrace, nvapi64), Win32 monitor/EDID code (the
  "GetDisplayConfigBufferSizes failed" errors in `ios/build/device/sekiro_dxgi.log`).
- DXVK's threads become native pthreads named dxvk-cs, dxvk-queue, dxvk-submit, dxvk-frame, dxvk-descriptor
  (`setThreadName`, patched); the `[perf]` lines keep working. They inherit the creating thread's QoS (D3D11CreateDevice
  runs on the game's main thread, user-interactive).

### 2.6 Meson or a hand-written build?

Meson works in principle (pip-installable) but needs, on this Windows host: (1) a `meson.build` change, since non-Windows
builds require SDL3/SDL2/GLFW (`dxvk/meson.build:150-164`; reproduced: "ERROR: SDL3, SDL2, or GLFW are required");
(2) a linker override: meson took the TheosWin clang (default target x86_64-pc-windows-msvc) for an lld-link toolchain
and passed `-Wl,/nologo` (log: "ld64.lld.real: error: unknown argument"); (3) `glslangValidator` on PATH; (4) static
libraries instead of `shared_library(... -Wl,--version-script)` (`src/d3d11/meson.build`, GNU-ld syntax).
**Recommendation: a hand-written build like `ios/windows/build-ipa.sh`**, which `scripts/trial-build.sh` already is in
essence (generated headers, shaders, parallel compile, one static archive). The file lists come from the
`meson.build` files; a small script can re-extract them on a DXVK update.

### 2.7 Vulkan: what moves from vulkan.c to vk_ios.c

Native DXVK calls `vk_ios.c`'s `vkGetInstanceProcAddr` (`vk_ios.c:152-184`) directly and never reaches the guest
thunks of `framework/runtime/vulkan.c`. Its fixes have to be native wrappers in `vk_ios.c`:

| Today in vulkan.c | Needed natively? |
|---|---|
| `vkAcquireNextImageKHR`/`vkQueuePresentKHR`: VK_SUBOPTIMAL_KHR → VK_SUCCESS (`:643-647`, `:817`) | **Yes**: DXVK recreates the swapchain on anything but VK_SUCCESS (`dxvk/src/dxvk/dxvk_presenter.cpp:109-116`) |
| `vk_open` environment (`:46-71`): `MESA_KK_VS_MATH_MODE=safe`, `DRIRC_CONFIGDIR`, `MESA_DRICONF_EXECUTABLE_OVERRIDE` | **Yes**, before the ICD is loaded (`boot_ios.m` or `vk_ios.c`) |
| Win32 surface → Metal surface (`:262-275`) | replaced by the WSI backend (§3) |
| RT_FPS counter, RT_SCREENSHOT (+ TRANSFER_SRC swapchain usage), `rt_gpu_capture_frame`, RT_VK_DUMP/F9/F10 (`:316-571`, `:651-834`) | port as needed (diagnostics) |
| non-blocking `vkGetQueryPoolResults` (`:850-898`) | not for DXVK: its calls use flags 0x1, no WAIT (today's log) |
| FIFO_RELAXED emulation (`:624-638`, `:656-665`) | not used: DXVK asks FIFO (log: present mode 2) |
| dropping unavailable extensions/features, `spvfix` | not needed: DXVK checks support itself; spvfix is for DOOM's shaders |

`vk_ios.c` must also intercept `vkGetDeviceProcAddr`: DXVK takes it from the instance (`vulkan_loader.cpp:75-79`) and
would bypass name-based hooks (today's `create_gfx` timing included) that are only applied in `vkGetInstanceProcAddr`.

## 3. WSI backend

DXVK's window system abstraction is `WsiDriver` (`dxvk/src/wsi/wsi_platform.h:9-98`, 20 methods); DXGI uses it for
every window, monitor and mode operation (`dxgi_swapchain.cpp:24-1027`, `dxgi_output.cpp:127-665`,
`dxgi_adapter.cpp:189`, `dxgi_factory.cpp:95-531`). The backend `proto/wsi_platform_recomp.cpp` (compiled in the
trial) maps it onto the framework:

| WsiDriver | Implementation |
|---|---|
| `getInstanceExtensions` | `VK_KHR_surface`, `VK_EXT_metal_surface` |
| `createSurface(hwnd, gipa, instance)` | `rt_window_metal_layer(hwnd)` (`framework/runtime/window.c:472`, the RTView's CAMetalLayer from `ios/runtime/cocoa_ios.m:240`) → `vkCreateMetalSurfaceEXT`, as `vulkan.c:262-275` does today |
| `getWindowSize`, `isWindow` | `rt_window_client_size` (`window.c:479`); it reads the cached rect, `GetClientRect` (`window.c:540`) calls `sync_rect` first: export a syncing variant |
| `enumMonitors`, `getDefaultMonitor`, `getWindowMonitor`, `getDesktopCoordinates`, `getDisplayName` | display_ios.c's display list; HMONITOR = its encoding `0x4D4F4E0000000000 | (i+1)` (`ios/runtime/display_ios.c:16`), so the `Monitor` of a DXGI_OUTPUT_DESC is a handle the game can pass to `GetMonitorInfoW` |
| `getDisplayMode(i)`, `getCurrentDisplayMode`, `getDesktopDisplayMode` | the same 22-mode list EnumDisplaySettings returns today (`display_ios.c:57-92, 175-198`) |
| `setWindowMode`, `restoreDisplayMode` | the emulated mode change of `change_settings` (`display_ios.c:207-221`: `cocoa_set_virtual_screen` + `win_relayout`), today reached through ChangeDisplaySettingsExW ("[display] display mode 1600x900 (emulated...)") |
| `enter/leaveFullscreenMode`, `updateFullscreenWindow`, `resizeWindow` | no-ops returning success (the view is always full screen, letterboxed; the game sizes its window through user32 as now) |
| `getMonitorEdid`, `isMinimized`, `isOccluded` | empty / false |

HWND is the guest's handle value (`HWND_BASE + 16*i`, `window.c:36`), passed through D3D11/DXGI untouched (HWND is a
pointer-sized `void*` in DXVK native, `windows_base.h:112`). New native-callable accessors are needed in
`display_ios.c` (its functions are static today): `rt_display_count`, `rt_display_rect`, `rt_display_mode(i, mode)`,
`rt_display_set_mode(i, w, h)`. `cocoa_window_layer` hops to the main thread with `dispatch_sync` (`cocoa_ios.m:40`),
exactly as the translated DXVK's surface creation does today.

## 4. The COM boundary

### 4.1 Call path

Guest code holds a pointer to a **`cb::Obj { uint64_t vtbl; void *native; int iface; Ident *ident; }`**. `vtbl` points
to a guest vtable: an array of `rt_host_fn` addresses (`framework/runtime/rt.c:37-45`, `HOSTFN_BASE` `rt.h:8`), one per
Win64 slot. A game call `call [rax+8k]` becomes `call_ind` → `call_ind_slow`, which recognises the host-function range
and runs `hostfns[i].fn(c); c->rsp += 8` (`rt.c:90-96`) without any search. The thunk reads the Win64 arguments from
the CPU state, unwraps interface pointers and makes an ordinary C++ virtual call into DXVK (AAPCS64). This is the
framework's existing pattern at scale: `src/sekiro_win32.c:34-68` (ID3DBlob), `framework/runtime/xaudio2.c:46,
825-848` (IXAudio2 vtables of host functions).

Generated example (`build/gen_com/com_thunks.cpp`), and its compiled hot path (11 instructions: two loads for `self`,
three argument loads, vtable load, slot load, `blr`):

```cpp
static void t_ID3D11DeviceContext_DrawIndexed(CPU *c) {
  auto *self = cb::self<ID3D11DeviceContext>(c);          // ((Obj *)c->rcx)->native
  UINT IndexCount = (UINT)(uint32_t)cb::a(c, 1);          // rdx
  UINT StartIndexLocation = (UINT)(uint32_t)cb::a(c, 2);  // r8
  INT BaseVertexLocation = (INT)(uint32_t)cb::a(c, 3);    // r9
  CB_TRY
  self->DrawIndexed(IndexCount, StartIndexLocation, BaseVertexLocation);
  CB_CATCH(0)
}
```

Why wrappers at all: a native C++ object has its own vptr at offset 0, while the guest dereferences offset 0 for a
guest vtable of guest-callable addresses; translated code can only call `gfn(CPU*)` entry points. Splitting lower
(translated D3D11 front end over a native DXVK core) is impossible: C++ object layouts (libstdc++ vs libc++, x86 vs
arm64) differ. The COM ABI is the only stable seam.

### 4.2 Identity and lifetime

- **One Obj per native interface pointer**, kept in a sharded map (64 mutex-protected shards). Every out-parameter
  (Create*, Get*, QueryInterface, GetParent, GetBuffer, GetDevice, GetResource, GetImmediateContext...) goes through
  `cb::out(native, iface)`: found → the same guest pointer; new → an Obj. The native reference is handed over as is
  (no extra AddRef); AddRef/Release thunks just forward. Unwrapping an argument is one load (`Obj::native`), no lookup.
- **Leaf vtables.** The Obj gets the vtable of the deepest interface DXVK implements for that chain, so a later
  QueryInterface for a newer version returns the *same* pointer with every slot present: D3D11Device is
  `ID3D11Device5` (`dxvk/src/d3d11/d3d11_device.h:51`), contexts `ID3D11DeviceContext4` (`d3d11_context.h:69`),
  textures `ID3D11Texture2D1` (`d3d11_texture.h:798`), DXGI factory/output/swapchain `IDXGIFactory7`/`IDXGIOutput6`/
  `IDXGISwapChain4` (`dxgi_factory.h:55`, `dxgi_output.h:27`, `dxgi_swapchain_dispatcher.h:7`), device
  `IDXGIDevice4` (`d3d11_device.h:891`), queries `ID3D11Query1` (`d3d11_query.h:18`). For abstract static types
  (IUnknown, ID3D11DeviceChild, ID3D11Resource, ID3D11View, ID3D11Asynchronous, IDXGIObject) the leaf is found with
  `dynamic_cast` on first sight (DXVK native has RTTI; no QueryInterface probing, which would spam DXVK's
  "Unknown interface query" warnings). Use the `dynamic_cast` result as the face pointer if it ever differs.
- **Identity** = `QueryInterface(IID_IUnknown)`. DXVK objects expose several faces at different addresses
  (D3D11DXGIDevice returns `this` for IUnknown/IDXGIDevice but `&m_d3d11Device` for ID3D11Device,
  `d3d11_device.cpp:3330-3420`; a texture's IDXGISurface2 is a member object, `d3d11_texture.h:632`). Faces are grouped
  under one `Ident` and live exactly as long as the object.
- **Destruction**: every D3D11/DXGI object class the game can obtain owns an `ID3DDestructionNotifier`
  (`src/util/com/com_destruction_notifier.h`; 25 headers declare `m_destructionNotifier`: 21 `d3d11_*.h`,
  `dxgi_{adapter,factory,output,swapchain}.h`); member faces (DXGI surface, annotation) forward to their parent. On
  first sight the bridge registers a callback on the identity; it runs from the object's destructor
  (`com_destruction_notifier.cpp:11-13`), on whatever thread released it last (often dxvk-cs), and erases and frees all
  faces before the memory can be reused. Public refcount 0 is not destruction (DXVK keeps private refs,
  `com_object.h:36-84`, `d3d11_device_child.h:75-104`): a getter may hand the same object out again, and the map still
  has its Obj. Since the callback may run inside a Release thunk, thunks never touch the Obj after the native call.
  A getter cannot race with destruction (it AddRefs a live object). The one self-deleting object is the swapchain
  dispatcher (§2.3).
- QueryInterface results with IIDs the bridge does not know (DXVK-private IDXGIVkInteropDevice, ID3D11VkExtDevice,
  ID3D11VideoDevice, ID3DLowLatencyDevice...) are released and answered E_NOINTERFACE.
- Interface pointers the game passes in are always its Obj pointers, except `SetPrivateDataInterface(guid, IUnknown*)`:
  a guest object needs a native proxy whose AddRef/Release run guest code with `guest_call`; on a DXVK thread with no
  guest CPU it needs one (`cpu_new` + `rt_set_cur`, as `xaudio2.c:419, 870` does for its audio thread).
  `GetPrivateData` then has to map stored interface pointers back. Debug builds can check every unwrapped pointer's
  vtable against the bridge's vtable block (two compares).

Prototype: `proto/com_bridge.cpp` (map, leaf/identity/destruction, IID table, WCHAR converters, the two entry points),
compiled and linked.

### 4.3 Marshalling rules (Win64 → AAPCS64)

| Parameter | Win64 source | Native |
|---|---|---|
| position 0..3 integer/pointer | rcx, rdx, r8, r9 | cast; 32-bit types truncated (upper halves undefined) |
| position ≥ 4 | `[rsp + 8 + 8n]` (return address + 32-byte shadow area; `AN()` in `rt.h:16`) | 62 of 393 methods; max 11 args (`UpdateTileMappings`) |
| FLOAT | xmm*n* for positions 1..3, low dword of the stack slot above | only `ClearDepthStencilView` (Depth, position 3 → xmm3) and `SetResourceMinLOD`; `GetResourceMinLOD` returns in xmm0 |
| struct by value | 8-byte LUID in a GPR | `IDXGIFactory4::EnumAdapterByLuid` only: memcpy |
| REFIID/REFGUID | pointer | `const GUID &` |
| data pointers (descs, initial data, `D3D11_MAPPED_SUBRESOURCE`, GetData, CheckFeatureSupport, viewports, blend factors) | pointer | passed through: guest memory is identity-mapped and layouts match (§4.4); Map returns DXVK's pointers, which guest code can use directly |
| `T *` interface | Obj* | `Obj::native` (95 params) |
| `T *const *` array | Obj*[] | unwrapped into a stack array of ≤128 (42 params) |
| `T **` out / out array | guest slot(s) | native temporaries, then `out()` stores Objs (77 + 36 params) |
| `void **` with REFIID | guest slot | `out_iid()` (14) |
| HWND, HANDLE, HMONITOR | 64-bit value | passed through (18) |
| LPCWSTR | UTF-16 | converted to `wchar_t` (7: annotations, by-name opens) |
| returns | HRESULT/ULONG/UINT/BOOL/enum in eax; UINT64/SIZE_T/pointers in rax; FLOAT in xmm0 | no D3D11/DXGI method returns a struct |

The vtable order is the Win64 order of the C vtable structs (`include/native/directx/d3d11.h:6643` and peers); the
native side is whatever clang does for DXVK's classes, reached through C++, so no ABI matching of vtables is needed.
`STDMETHODCALLTYPE` is empty in DXVK native (`windows_base.h:208`).

### 4.4 Types and layouts

DXVK native's `windows_base.h` uses fixed-width types: `LONG`/`ULONG` 32-bit (`:24-25`), `BOOL` = int32 (`:37`),
`HANDLE`/`HWND`/`HMONITOR` = `void*` (`:107-112`), enums are int-sized in both ABIs. The one mismatch is
`typedef wchar_t WCHAR` (`:30`): 4 bytes on Darwin, 2 on Windows. Compiling the same headers for
x86_64-pc-windows-msvc and arm64-apple-ios26.0 and comparing clang's record layouts: **226 records, 220 identical,
6 different**: `DXGI_ADAPTER_DESC/1/2/3` (Win64 304/312/320/320 bytes vs 560/568/576/576) and `DXGI_OUTPUT_DESC/1`
(96/152 vs 160/216). Exactly 6 methods return them (`IDXGIAdapter*::GetDesc*`, `IDXGIOutput::GetDesc`,
`IDXGIOutput6::GetDesc1`); the bridge converts with `static_assert`ed guest structs (`proto/com_bridge.cpp`).
Do not build with `-fshort-wchar`: libc++'s `basic_string<wchar_t>` is instantiated in the system dylib with 4-byte
`wchar_t`.

### 4.5 Hand-written or special cases (10–15)

- Array lengths: DXVK's headers have no SAL annotations, so the generator has a 15-rule table (method regex, array,
  count expression), including the `D3D11_KEEP_*` sentinels of `OMSetRenderTargetsAndUnorderedAccessViews` and the
  in/out count of `*GetShader(ppShader, ppClassInstances, pNumClassInstances)`. Unmatched `*const*` parameters stop the
  generator. (MinGW took some names from Wine's IDL: `resources`/`resource_count`, `present_queue`/`buffer_count`.)
- `SetPrivateDataInterface` ×3, and `GetPrivateData` ×3 for entries stored that way (guest IUnknowns, §4.2). Plain
  `SetPrivateData`/`GetPrivateData` blobs, e.g. debug names, are ordinary data pointers.
- `ID3DDestructionNotifier::RegisterDestructionCallback` (a guest callback).
- `IDXGIOutput1::DuplicateOutput`, `IDXGIOutput5::DuplicateOutput1` (desktop duplication, not bridged).
- Event/shared HANDLEs (`EnqueueSetEvent`, `ID3D11Fence::SetEventOnCompletion`, `Flush1`, `RegisterOcclusionStatusEvent`,
  `OpenSharedResource*`): E_NOTIMPL, or framework events if ever needed (§2.3).
- The two exports, `I_d3d11_dll_D3D11CreateDevice` (10 args, 6 on the stack) and `I_dxgi_dll_CreateDXGIFactory`:
  strong symbols that replace the weak defaults in `gen/tables.c:237335, 237340`; today the translated modules'
  forwarders provide them (`gen_d3d11/tables.c:22810`, `gen_dxgi/tables.c:13853`).

### 4.6 Threads, memory order, exceptions

- Thunks are reentrant and touch no shared state except the map; the 7 GXWorkers keep calling their deferred
  contexts in parallel, DXVK's own threads are plain native threads.
- Memory order across the seam is fine: the game publishes data with release stores (translated STLR) and DXVK reads
  it after the call on the same thread, or after its own mutexes/atomics; ARMv8 release/acquire orders the plain
  native accesses in between. DXVK no longer pays TSO emulation for its own data, and translating it with RT_TSO=0
  would not be a safe alternative: x86 acquire loads and release stores are plain MOVs.
- DXVK's `try/catch` works natively (today `RaiseException` aborts, README "What the port contains"); every thunk
  catches what is left (`CB_TRY/CB_CATCH`), so nothing unwinds into translated frames.
- Native code runs on the calling guest thread's host stack: 8 MB for game threads (`handles.c:388`), 64 MB for the
  main thread (`boot_ios.m:119`).

### 4.7 Generating the thunks

`scripts/gen_com.py` (prototype, 180 lines, cf. `framework/tools/gen_vk.py`, 71 lines for 747 Vulkan thunks) reads
`d3dcommon.h dxgi*.h d3d11*.h d3d10.h`: 95 interfaces (D3D11, DXGI, ID3DUserDefinedAnnotation, ID3DDeviceContextState,
ID3D10Multithread, ID3DDestructionNotifier, ID3D10Blob; no video/debug/duplication/media), 2,202 slots, 393 unique
thunks (one per declaring interface and method), largest vtable 149 slots (ID3D11DeviceContext4), 4,200 lines, a
273 KB object. Per class: data pointers 251, interface in 95 / out 77 / in-arrays 42 / out-arrays 36, by-IID 14,
handles 18, LPCWSTR 7, WCHAR structs 6, floats 2, LUID 1. The runtime cost is 393 `rt_host_fn` entries (table size 8192,
`rt.c:33`). Still to add: per-thunk names for `rt_host_name`, optional per-thunk counters (§5.2), Python tests (every
`**` classified, every array counted, golden output).

## 5. What the game uses

Static evidence:
- Graphics imports of `sekiro.unpacked.exe`: `d3d11.dll!D3D11CreateDevice`, `dxgi.dll!CreateDXGIFactory`
  (`gen/tables.c:238210, 238213`); plus `d3dcompiler_43!D3DGetBlobPart` (`src/sekiro_win32.c:89`, unaffected).
- IIDs in the image (`scripts/iid_scan.py`, 207 known): **IDXGIFactory, IDXGIDevice, ID3D11Texture2D, ID3D11InfoQueue**
  only. No IDXGIFactory1/2, ID3D11Device1, IDXGISwapChain1, so (unless IIDs are built at run time) no QueryInterface to
  newer versions: the reachable set is D3D11.0 + DXGI 1.0 (45 interfaces, 237 methods: ID3D11Device 43 slots,
  ID3D11DeviceContext 115, IDXGISwapChain 18, IDXGIOutput 19). ID3D11InfoQueue gets E_NOINTERFACE from DXVK; the "Unknown interface query 0ec870a6-..." in
  `sekiro_d3d11.log` is DXVK itself asking for ID3D12CommandQueue (`include/native/directx/d3d12.h:5441`).

Cheap runtime collection:
1. **Today, translated build** (diagnostic patch to `call_ind_slow`, ~20 lines): when the target lies in the dxgi/d3d11
   module ranges and the return address `rd64(c->rsp)` lies in the exe image, count the target in a fixed-size
   open-addressing table (relaxed atomics); dump with the watchdog every 15 s. (`c->fn` cannot tell the caller: translated
   callees overwrite it and do not restore it.) Decode offline with `scripts/vtable_map.py`, which finds DXVK's classes
   by their RTTI names (208 in d3d11.dll, 43 in dxgi.dll), reads their primary vtables and names each slot from the
   header slot lists: e.g. D3D11ImmediateContext's vtable at 0x1467cf070 (149 slots), DrawIndexed `F_1465e5660`,
   Map `F_146412290`, ExecuteCommandList `F_14640dd10`; all 218 mapped functions exist in `gen_d3d11/funcs.h`. Divided by
   presents this gives calls per frame per method, which also sizes the bridge overhead.
2. **Bridge build**: `CB_PROFILE` per-thunk counters (per-thread, merged at dump time to avoid contention among the
   GXWorkers) and a log line on each method's first call with its guest return address.

## 6. Expected benefit

Moves to native: the whole dxvk-cs thread except time inside KosmicKrisp; dxvk-queue/submit/frame; DXVK's part of
every D3D11 call on GXWorker:1..7 (deferred-context state tracking and CS-chunk recording), GXRenderThread and the
main thread (ExecuteCommandList, Map/Unmap, Present); DXBC→SPIR-V compilation in CreateXxShader on the game's loading
threads; DXGI factory/instance creation (6 vkCreateInstance at startup in the log, one per DXGI factory). Also
gone: the `call_ind_slow` binary search on every call into DXVK and on every DXVK-internal indirect call, and the
guest↔native Vulkan thunks between DXVK and KosmicKrisp. Unchanged: KosmicKrisp encoding and Metal submission (30 %
median), GPU time, KosmicKrisp's pipeline compiles (the 664 ms / 356 ms hitches in the log), the game's own code.

Estimate (savings per thread = share of its time in translated DXVK × (1 − 1/speedup), speedup 2.5–4x for
translated vs native DXVK; the shares are assumptions until M0 measures them):

| Thread (median today) | DXVK share | Saved |
|---|---|---|
| dxvk-cs (31 %, peaks 74 %) | 60–85 % | 11–20 points (27–47 at peaks) |
| GXWorkers summed (84 %) | 30–60 % | 15–38 points |
| main + GXRenderThread (40 %) | 10–30 % | 2–9 points |
| dxvk-queue/submit (6 %) | ~50 % | 2–3 points |
| **Total** | | **~0.3–0.7 core** of ~2.6 |

Frame rate: during the long 28 fps stretch (main ~23 %, dxvk-cs ~27 %, nothing saturated) the limit is the GPU or
present pacing, so expect little change there; in the 40–49 fps stretches (main 64–78 %, dxvk-cs 47–74 %) the CS
thread and the render workers are on the frame's critical path, so +5–20 % is plausible. Lower CPU load also leaves
thermal headroom (sustained clocks) and shortens DXBC-related hitches. The bridge costs ~20 instructions per call plus
a map lookup per returned interface pointer (~50 ns); with tens of thousands of calls per frame that is well under a
millisecond spread over 7–9 threads, small next to the translated DXVK work it replaces.

M0 pins this down before the port: sample each thread's host PC (`thread_get_state`, ~1 kHz, in `perf_thread`,
`boot_ios.m:87-113`) and classify it with `dladdr`: `F_1460xxxxx`/`F_1464xxxxx` (translated DXVK; the binary exports
its symbols), other `F_` (game), `call_ind_slow`/`I_*` (runtime), libvulkan_kosmickrisp.dylib, system. That gives the
DXVK share per thread, i.e. the upper bound of the gain. Metal HUD GPU time vs frame time tells GPU-bound from
CPU-bound scenes.

## 7. Risks

| Risk | Likelihood / impact | Mitigation |
|---|---|---|
| Bridge semantics wrong (array counts, out-params, identity for faces/abstract types, the self-deleting dispatcher) | medium / high | generator assertions; first-call logging; per-method A/B against the translated build; identity via QI(IUnknown) + destruction notifier |
| vulkan.c fixes forgotten (SUBOPTIMAL → swapchain recreated every frame; Mesa env vars) | high if missed / high | §2.7 checklist; port first (M2) |
| 512 KB `std::thread` stacks overflow in KosmicKrisp's compiler | medium / crash | pthread with 8 MB stacks (§2.3) |
| DXVK native is not supported upstream on Apple | low: same code paths as Linux aarch64, same Vulkan usage as today's translated DXVK | small patch, rebase per release; the portability fixes could go upstream |
| Faster CPU side exposes KosmicKrisp races (more frames in flight) | low / medium | DXVK frame latency settings; compare with the translated build |
| Guest callbacks or HANDLE semantics (private-data IUnknowns, destruction callbacks, waitable objects) | low for Sekiro (§5) | proxies with a per-thread guest CPU; framework events |
| WCHAR/string mismatches beyond the 6 structs | low (layout check covers all records) | keep `layout_tu.py`/`layout_cmp.py` as a build-time check |
| Maintenance: two DXVK builds, generator, patches | medium | build switch; generator driven by headers that change rarely |
| Gain smaller than hoped (GPU-bound) | medium | M0 before committing |

## 8. Plan

| Milestone | Work | Testable on the PC | Effort |
|---|---|---|---|
| **M0** measure | thread-PC sampler; `call_ind_slow` COM histogram + `vtable_map.py`; Metal HUD GPU vs frame time | patch builds, decoder runs on the DLLs | 2–3 d |
| **M1** DXVK native in the build | `DXVK_NATIVE=1` in `build-ipa.sh`: file lists, glslc headers, patch, `DXVK_SINGLE_IMAGE`, Recomp WSI, display_ios.c accessors, 8 MB thread stacks, exe-name override; drop the dxgi/d3d11 module translation, libs and DLL resources (`build-ipa.sh:105-106, 130-131, 207, 221`) | full compile + link of the app | 2–4 d |
| **M2** Vulkan layer | `vk_ios.c`: `vkGetDeviceProcAddr` hook, SUBOPTIMAL, env vars, FPS/screenshot/GPU capture | compiles | 2 d |
| **M3** COM bridge | generator hardening (names, counters, tests), runtime (map, leaf, identity, destruction, WCHAR, entry points, optional IUnknown proxy) | generator tests, compile, layout check, link | 5–8 d |
| **M4** bring-up | device: factory/device/swapchain → first frame → menus → gameplay; fix gaps with first-call logs and A/B against the translated build | — | 5–10 d |
| **M5** performance and polish | QoS of DXVK threads, profiling with `[perf]`, HUD, docs; keep or retire the translated path | — | 3–5 d |

Total ~4–6 weeks for one developer familiar with the framework. PC-side checks are compile/link-level only: nothing
here runs arm64 iOS code. An optional runtime harness on the PC would need WSL (no distribution installed today): DXVK
native for x86_64 Linux on lavapipe, driven by the thunks with synthetic Win64 CPU states like
`proto/bridge_link_test.cpp`; ~2–3 days, worthwhile if device iteration turns out slow.

## Appendix A: files from this study (scratchpad)

All under `<work dir>/`:

- `dxvk\`: DXVK v2.7.1 source with submodules (pristine); `dxvk-ios\`: the patched copy used for the trial;
  `dxvk-2.7.1-ios.patch`: the portability patch (§2.3, without the new WSI file).
- `proto\wsi_platform_recomp.cpp` (WSI backend), `proto\com_bridge.h`, `proto\com_bridge.cpp` (bridge runtime),
  `proto\link_test.cpp`, `proto\bridge_link_test.cpp` (link tests; the latter also shows the guest call path).
- `scripts\trial-build.sh` (hand-written iOS build of DXVK), `apply_ios_fixes.py` + `edits2..5.py` (the patch as
  edits), `gen_com.py` + `com_parse.py` (thunk generator), `com_stats.py`, `layout_tu.py` + `layout_cmp.py` (layout
  check), `iid_scan.py`, `vtable_map.py`, `ios-arm64.cross` (meson attempt).
- `build\t4\` (objects, logs, `libdxvk_native.a`, `link_test`), `build\gen_com\` (`com_thunks.cpp`, `com_ifaces.h`,
  `report.txt`, `bridge_link_test`), `build\layout\` (both layout dumps), `build\vtmap_d3d11.txt`, `build\com_stats.txt`,
  `build\meson1\meson-logs\meson-log.txt`.

Reproduce the trial build (Git Bash):
```
SP=<scratchpad>/dxvknative            # dxvk-ios = a copy of dxvk/ (git ls-files --recurse-submodules)
python -I $SP/scripts/apply_ios_fixes.py $SP/dxvk-ios $SP/scripts/edits2.py $SP/scripts/edits3.py \
  $SP/scripts/edits4.py $SP/scripts/edits5.py
mkdir -p $SP/dxvk-ios/src/wsi/recomp && cp $SP/proto/wsi_platform_recomp.cpp $SP/dxvk-ios/src/wsi/recomp/
WSI_EXTRA=recomp/wsi_platform_recomp.cpp bash $SP/scripts/trial-build.sh $SP/dxvk-ios $SP/build/t5 \
  -DDXVK_WSI_RECOMP -DDXVK_SINGLE_IMAGE
python -I $SP/scripts/gen_com.py $SP/dxvk/include/native/directx $SP/build/gen_com
```
