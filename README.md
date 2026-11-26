# Sekiro on iOS: an experiment

An experimental port of Sekiro: Shadows Die Twice (Steam, x86-64 Windows) to iOS. It uses NightSight's
[Recomp-Framework](https://github.com/NightSightProductions/Recomp-Framework) (`framework/`), the same way
[DOOM-Recomp](https://github.com/NightSightProductions/DOOM-Recomp) runs DOOM (2016). The iOS layer in
`ios/runtime` comes from DOOM-Recomp's iOS port (PR #4). Everything here builds on Windows (no Mac is needed) or
on macOS with Xcode.

**The game plays** on an iPad Pro M4 (iPadOS 27.0.1): menus, a new game, maps, controller input. It runs at about
30–40 fps at 1280x960–1600x900 with the lowest settings, with hitches when new shaders compile. Personal use
only: the build contains code translated from your copy of the game, so don't share the .ipa, `gen*/`, or the
unpacked exe.

## Milestones

| | Goal | Status |
|---|---|---|
| M0 | A translatable exe: Steam's `sekiro.exe` is encrypted by SteamStub (`.bind` section, `.text` entropy 8.0). Unpack it with Steamless. | done |
| M1 | Translate and compile the CPU side for iOS arm64. | done: 237,006 functions, 0 translator errors |
| M2 | Boot on the device up to graphics: data files, Oodle, FMOD and Steam initialize, then `D3D11CreateDevice` is reached. | done |
| M3 | DirectX 11 through DXVK on KosmicKrisp (Vulkan on Metal), up to gameplay. | **done** (see below) |
| M4 | Performance, touch controls, game-specific patches. | in progress |

## How the graphics work (M3)
DXVK 2.7.1 is built from its source as native arm64 iOS code (`ios/native-dxvk`, see `design.md` there):
- `ios/native-dxvk/build-dxvk-native.sh` clones DXVK v2.7.1 into `ios/build/dxvk-src`, applies
  `dxvk-2.7.1-ios.patch` (Apple portability, 8 MB thread stacks, the guest exe's name, the Recomp WSI backend) and
  compiles core, DXBC, DXGI and D3D11 into `libdxvk_native.a` (about 20 s).
- The game reaches it through COM thunks generated from DXVK's MinGW headers (`scripts/gen_com.py`: 95 interfaces,
  393 methods): the game holds guest objects whose vtables are host functions; each thunk reads the Win64
  arguments, unwraps interface pointers and calls DXVK. `bridge/com_bridge.cpp` keeps one guest object per DXVK
  interface pointer (freed by DXVK's destruction notifier) and provides `D3D11CreateDevice` and
  `CreateDXGIFactory`. Each method logs its first call (`[d3d] first call: ...`).
- The WSI backend (`wsi/wsi_platform_recomp.cpp`) gives DXGI the runtime's windows, displays and emulated modes.
- `DXVK_NATIVE=0` builds the former path instead (DXVK's Windows DLLs translated like the game's own code, mapped from
  the app bundle, with `src/ucrt.c` as their UCRT): kept for comparison only.

Measured against the translated DXVK at 60 fps: dxvk-cs 26% → 22% of a core, the render workers 130% → 117% summed,
dxvk-queue 4% → 0%, and fewer hitches (DXBC → SPIR-V in native code).

- DXVK's Vulkan calls go straight to `ios/runtime/vk_ios.c`, the Vulkan loader (with `RT_DXVK_NATIVE` it also does
  what the framework's `vulkan-1` thunks did: Mesa's environment, `VK_SUBOPTIMAL_KHR` as success, `RT_FPS`). It
  loads the KosmicKrisp dylib from `Frameworks/` and adds what DXVK needs from a loader or a driver:
  - no layers (DXVK enumerates them first);
  - `fillModeNonSolid` and `VK_KHR_pipeline_library` reported but not requested (KosmicKrisp has neither; DXVK
    only needs them for wireframe and for graphics pipeline libraries, which it doesn't use here);
  - KosmicKrisp's driver ID reported as Honeykrisp's, so DXVK uses its path for tile-based GPUs (see M4);
  - every pipeline compile over 50 ms logged, with totals.
- `D3DGetBlobPart` and `ID3DBlob` (`src/sekiro_win32.c`) pull the input signatures out of the game's built-in
  shaders. GX initialization failed without them.

The device runs on the way to gameplay needed these fixes:

| Run | Stopped at | Fix |
|---|---|---|
| 1 | indirect call to an unknown address in `dxgi`'s DllMain | GCC static constructors and switch tables (translator fixes 2, 4) |
| 2 | NULL `vkEnumerateInstanceLayerProperties` | `vk_ios.c` reports no layers |
| 3 | DXVK: "No adapters found" | `fillModeNonSolid` and `VK_KHR_pipeline_library` (above) |
| 4 | crash: GXInitialize failed | `D3DGetBlobPart` + `ID3DBlob` |
| 5 | a switch with a case in GCC's cold section | translator fix 4 (cold cases, `call_ind` default) |
| 6 | black screen at 60 fps, nothing loading | OpenSSL's vpaes AES decrypted the archive headers wrong (translator fix 5) |
| 7 | `ExitProcess(3)` (abort) | CryptoAPI SHA-1 (`CryptCreateHash` and the rest) |
| 8 | indirect call into the middle of a function (Scaleform) | translator fix 6 |
| 9 | abort in `RtlUnwindEx` when entering a map | `setjmp`/`longjmp` (translator fix 7, native `longjmp`) |

## M4: performance
The CPU work (measurements, analysis, what was tried): `ios/perf/` (CPU_BOTTLENECKS.md first), the benchmark
protocol and tools: `ios/tools/bench/`.

Measured with the Metal HUD at the lowest settings, 1600x900: about 33 fps with 33.7 ms of GPU time per frame at
first; now 60 fps in menus and light scenes (12.9 ms of GPU time), about 30–55 fps in gameplay (median 34), where
the main thread mostly waits on DXVK for the GPU. Done so far:
- **Code built for the device's CPU** (`CPU_TARGET`, default `apple-m3`): the translated code keeps x86's memory
  order with an acquire load or release store per guest access; the default iOS CPU (apple-a7) made those LDAR,
  which waits for every earlier STLR, and atomics LL/SC loops. M3/M4 have LDAPR and LSE. KosmicKrisp too
  (DOOM-Recomp's `IOS_CPU`).
- **No present wait.** KosmicKrisp ends `vkWaitForPresentKHR` when the frame is on the screen, and DXVK held the
  game's `Present()` on it: a 48 fps ceiling on the 120 Hz screen with the GPU partly idle. `vk_ios.c` doesn't offer
  `VK_KHR_present_wait` (`RT_VK_PRESENT_WAIT=1` does).
- **The game's frame limiter sleeps** instead of spinning on `QueryPerformanceCounter` (a probe in
  `tools/probes.txt`): the main thread went from 85–99% of a core in menus to 15%, and the CPU's power budget is
  shared with the GPU.
- **Native CRT routines:** memcpy/memmove, memset, memcmp, memchr, strchr, strrchr, strstr, strcmp, strncmp,
  wcschr, wcsrchr, wcsstr, wcsncmp and the game's own out-of-line strcmp/strlen (`src/sekiro_native.c`,
  `tools/native.txt`), each matched against the translated routine on random cases on the PC.
- **Lighter Metal 4 submissions** (DOOM-Recomp `ios/patches/mesa/0003`): one commit per submit, the residency set
  committed only when it changed. Metal's submission queue went from 30–70% of a core to about 10–45%.
- **MetalFX** (DOOM-Recomp `ios/patches/mesa/0004`, `SEKIRO_METALFX=1`): the game renders at its own resolution and
  each frame is scaled up to the screen's pixels at present.
- **DXVK's tiler path.** DXVK 2.7.1 enables its path for tile-based GPUs (render pass load/store ops kept, no
  submission in the middle of a pass, render passes in primary command buffers) by driver, for Honeykrisp (Mesa on
  Apple GPUs under Linux) but not KosmicKrisp. `vk_ios.c` reports KosmicKrisp's driver ID as Honeykrisp's.
- **A pipeline cache.** KosmicKrisp created neither the device's implicit pipeline cache nor a disk cache, so
  every pipeline was compiled from scratch, on every launch. DOOM-Recomp's `ios/patches/mesa/0002` adds both;
  `boot_ios.m` puts the disk cache in `Library/Caches/mesa_shader_cache`. Without graphics pipeline libraries DXVK
  compiles a pipeline when a draw first needs it, so the first time a scene shows up it still hitches.
- **Async pipelines** (experimental, `dxvk.asyncPipelines = True` in `dxvk.conf`; off by default): a new pipeline
  goes to DXVK's compiler workers instead of being compiled on the CS thread, and draws that need it are skipped until
  it's ready (things appear a moment late instead of the frame stalling 50–600 ms). The workers keep their creator's
  QoS (the patch's `thread::set_priority` does nothing on Apple), so a compile shouldn't take longer than on the CS
  thread. Not measured on the device yet.
- **Game Mode** (`LSSupportsGameMode` in `ios/app/Info.plist`) and user-initiated QoS for the game's threads
  (framework patch `0009`; the main thread is user-interactive).
- The diagnostics are off unless `SEKIRO_DIAG=1` (below).

Known costs: the GPU work of the translated shaders (DXBC → SPIR-V → NIR → MSL, with D3D11's robustness),
first-time pipeline compiles, and the game's main thread (translated code, about half of a performance core at
60 fps). After about a minute of gameplay iOS lowers the performance cores' clocks (thermal state still nominal)
and moves the main thread to the efficiency cores: 40–55 fps from then on. DXVK runs natively (above).

Settings on the device without a new build:
- `Documents/Sekiro-recomp.env`: `NAME=VALUE` lines set before anything starts (`SEKIRO_METALFX=1`, `MESA_*`, `RT_*`).
- `Documents/Sekiro/dxvk.conf`: DXVK's options (its HUD, `dxgi.maxFrameRate`, `d3d11.samplerAnisotropy`, ...).
- `ios/windows/device-log.sh` pulls the logs; `pymobiledevice3 apps push` puts these files on the device.

## What the port contains
- `src/game.c` holds the game settings (`RtGame`). `.image` loads the unpacked exe that is bundled in the app, so
  the device only needs the normal Steam folder.
- `src/sekiro_win32.c` holds the imports the runtime lacks: `D3DGetBlobPart`, CryptoAPI hashes, AMD AGS ("no AMD
  driver"), ws2_32 imports by ordinal, `SysAllocString`/`SysFreeString`, random numbers, locale, time, disk space,
  `CommandLineToArgvW`, the Win32 calls DXVK makes, and a few others.
- `src/sekiro_native.c` and `src/sekiro_setjmp.c` replace guest functions with native code (`tools/native.txt`):
  - OpenSSL's `bn_mul_mont` (CIOS Montgomery multiplication, checked against a big-integer reference);
  - MSVC's `longjmp` (below).
- `ios/runtime/boot_ios.m` is DOOM's, made game-agnostic. It loads `rt_game.image` from the bundle and refuses an
  exe whose SizeOfImage doesn't match the translation.
- `ios/windows/recomp_win.py` runs the translator on Windows (spawned workers instead of fork) and applies
  translator fixes, all worth sending upstream:
  1. Capstone 5 puts `loop` in the `branch_relative` group, not `jump`: loop targets got no label.
  2. Code addresses inside another function's `.pdata` range (branch and `lea` targets, relocated pointers)
     become extra entries. Hand-written assembly jumps into the middle of other functions (OpenSSL), and GCC's
     static constructors are thunks with no `.pdata` of their own (DXVK).
  3. `tzcnt` with its own semantics (DXVK, GCC's `__builtin_ctz`).
  4. GCC switch tables (`lea B,[rip+T]; movsxd r,[B+I*4]; add r,B; jmp r`), cases in GCC's cold section, and a
     switch default through `call_ind`.
  5. No ABI trim in OpenSSL's assembly. The register cache doesn't reload callee-saved registers after a call,
     but `_vpaes_preheat` returns its constants in xmm9-xmm15: vpaes AES computed wrong blocks, the archive
     headers (AES-encrypted DCX) decrypted to garbage and nothing loaded. Checked on the PC against FIPS-197
     (the translated functions built as a Windows DLL and run with ctypes).
  6. An MSVC switch whose dispatch (`add r,B; jmp r`) became a function of its own: its table load is read from
     the bytes just before it.
  7. `setjmp`/`longjmp`: each call of the CRT's `_setjmp` also does a host `_setjmp` in the calling function's
     frame, and the native `longjmp` jumps back there and reloads the guest registers from the `jmp_buf`.
- Translated DLLs, each rebased into the guest strip claimed at startup (0x140000000–0x158000000; the exe image
  ends at 0x14429f000):

  | DLL | base |
  |---|---|
  | fmodex64 | 0x145000000 |
  | fmod_event64 | 0x145400000 |
  | oo2core_6_win64 | 0x145800000 |
  | bink2w64 | 0x145c00000 (`--no-abi-trim`, `RT_TSO=0`; the same file as DOOM's) |
  | dxgi (DXVK 2.7.1) | 0x146000000 |
  | d3d11 (DXVK 2.7.1) | 0x146400000 |

  `steam_api64` is handled by the runtime's Steam layer, which runs offline on iOS.
- Framework fixes are applied at build time to copies in `ios/build/`; the submodule stays unmodified:
  - `0001`: iOS guest strip (from DOOM).
  - `0002`: `ExitThread` signals the thread's handle (a wait on a thread ended by `_endthreadex` never returned).
  - `0003`: module DLLs from the app bundle first, checked against the translated file; TLS callbacks.
  - `0004`: `GetEnvironmentVariable` passes DXVK its `DXVK_*` settings.
  - `0005`: failed `CreateFile` calls are logged with their Windows and host paths.
  - `0009`: QoS for the game's threads; guest threads are named `g<tid>` until the game names them, and
    `SetThreadDescription` names the host thread (the per-thread `[perf]` lines; UIKit's thread is `ui-main`,
    system threads show their dispatch queue).
  - `0010`, only with `SEKIRO_PROFILE=1`: the functions the game's main thread spends its time in (`[profile]`).
  - Diagnostics, only with `SEKIRO_DIAG=1`: `0006` (what the main thread runs, by call chain, and every thread's
    native calls), `0007` (the objects threads poll, who made them, how often they were set), `0008` (files
    opened, and every read with its offset).
  - `rt_backtrace` covers the whole image; the watchdog (`[watchdog]` lines) runs every 60 s (15 s with
    `SEKIRO_DIAG=1`).
- C++/SEH exceptions are not supported by the runtime: `RaiseException` and `RtlUnwindEx` log a backtrace and abort.

## Build (Windows, Git Bash)
Setup, as for DOOM-Recomp's `ios/windows`:
- the TheosWin toolchain in `~/.theos/toolchain/windows/iphone` and `~/.theos/sdks/iPhoneOS26.5.sdk`;
- Python 3;
- `git submodule update --init`;
- the KosmicKrisp dylib built by DOOM-Recomp's "KosmicKrisp for iOS" workflow (with its `ios/patches/mesa/0002`),
  in `../DOOM-Recomp/ios/build/` or given as `VULKAN_DYLIB=`.

Then run:
```
bash ios/windows/build-ipa.sh "C:/Program Files (x86)/Steam/steamapps/common/Sekiro"
```
The script expects `sekiro.exe.unpacked.exe` (from Steamless) in the game folder, or `UNPACKED_EXE=...`. It
checks every input file against the version the port was made from, and downloads DXVK 2.7.1 (checked by hash).

Options (environment variables):
- `BUNDLE_ID`: the app's bundle identifier.
- `JOBS`: the number of parallel compiles.
- `VULKAN_DYLIB`: the KosmicKrisp dylib to embed.
- `SEKIRO_DIAG=1`: the diagnostics build (framework patches `0006`–`0008`).
- `SEKIRO_PROFILE=1`: the main thread's profile (framework patch `0010`; light).
- `CPU_TARGET`: the device's CPU for `-mcpu` (default `apple-m3`, for M3/M4 iPads; `apple-a14` for an A14/M1 one).

## Build (macOS)
The same scripts run on a Mac: with `uname` Darwin they use Xcode's clang, ar and ld (Apple's linker instead of
lld) and its iPhoneOS SDK, and Python in `.venv-mac`. Setup:
- Xcode with the iOS platform (`xcrun --sdk iphoneos --show-sdk-path` prints the SDK);
- `brew install bash gnu-sed` (the script restarts itself under Homebrew's bash; macOS's bash 3.2 has no `wait -n`);
- `git submodule update --init`;
- the KosmicKrisp dylib as `ios/build/libvulkan_kosmickrisp.dylib` or `VULKAN_DYLIB=` (for instance taken out of an
  earlier .ipa's `Payload/Sekiro.app/Frameworks/`).

Then `bash ios/windows/build-ipa.sh /path/to/Sekiro`. On an M1 Pro (8 cores) the first build takes about 5 minutes, a
build with nothing changed about 9 s. `device-log.sh` works the same way.

Instead of iloader, `ios/mac/install-device.sh` signs the .ipa with Xcode's Apple Development certificate, installs it
with devicectl, and copies the game folder and the settings into the app (only files that changed):
```
bash ios/mac/install-device.sh --game /path/to/Sekiro --env ios/build/deploy/Sekiro-recomp.env \
  --dxvk-conf ios/build/deploy/dxvk.conf --graphics ios/build/deploy/GraphicsConfig.xml.low
```
It takes the provisioning profile Xcode made for `com.recomp.sekiro.<team>` (with the increased memory limit, so no
GetMoreRam), and when there is none, or it ends within a day, has Xcode make one by building a placeholder project
(`brew install xcodegen`). A free account's profile lasts 7 days; run the script again (without `--game`) to renew.
With several paired devices (say an iPhone on Wi-Fi as well), both scripts take the one on USB, or the one named by
`DEVICE=` (its UDID, or for `install-device.sh` also its name, e.g. `DEVICE=iPad`).

## Test
1. Install `ios/build/Sekiro.ipa` with iloader (Import IPA).
2. Copy the Sekiro game folder (about 14 GB) into the app's `Documents/Sekiro`. On Windows, use Apple Devices,
   then Files. The steamless exe doesn't need to be on the device.
3. Play. With the device on USB, `bash ios/windows/device-log.sh` pulls `Documents/Sekiro-recomp.log`, DXVK's
   logs (`Documents/Sekiro/sekiro_d3d11.log`, `sekiro_dxgi.log`) and the app's crash reports into
   `ios/build/device/` (it uses pymobiledevice3). The log is rewritten at each launch.
