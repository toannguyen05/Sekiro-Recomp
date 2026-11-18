# Sekiro on iOS: an experiment

An experimental port of Sekiro: Shadows Die Twice (Steam, x86-64 Windows) to iOS. It uses NightSight's
[Recomp-Framework](https://github.com/NightSightProductions/Recomp-Framework) (`framework/`), the same way
[DOOM-Recomp](https://github.com/NightSightProductions/DOOM-Recomp) runs DOOM (2016). The iOS layer in
`ios/runtime` comes from DOOM-Recomp's iOS port (PR #4). Everything here builds on Windows; no Mac is needed.

**This is not a playable port.** Graphics (DirectX 11) aren't implemented. Personal use only: the build contains
code translated from your copy of the game, so don't share the .ipa, `gen*/`, or the unpacked exe.

## Milestones

| | Goal | Status |
|---|---|---|
| M0 | A translatable exe: Steam's `sekiro.exe` is encrypted by SteamStub (`.bind` section, `.text` entropy 8.0). Unpack it with Steamless. | done |
| M1 | Translate and compile the CPU side for iOS arm64. | done: 237,006 functions, 0 translator errors |
| M2 | Boot on the device up to graphics: data files, Oodle, FMOD and Steam initialize, then `CreateDXGIFactory` / `D3D11CreateDevice` are reached and fail cleanly. | **done** (see below) |
| M3 | DirectX 11 on Vulkan (DXVK built natively for iOS) on KosmicKrisp. | not started; the hard part (plan below) |
| M4 | Touch controls, performance, game-specific patches. | |

## M2 result (iPad Pro M4, iPadOS 27.0.1)
The game boots up to graphics in about a second:
- the CRT;
- offline Steam (`SteamAPI_Init`);
- the engine's job and work pools (`FD4JobWorker`, `EzWorkPool`) and the cheat-detection thread;
- `CreateDXGIFactory`, then the game window;
- the resource threads (`Core.Res.*`);
- RSA decryption of the archive headers;
- the level-load threads (`LoadProcess_M1`–`M5`);
- **`D3D11CreateDevice`**, then the render thread (`GXRenderThread`).

It then crashes on the main thread reading `[[0x143f3b400] + 0xa0] + 0x110`: a graphics object that the failed
device creation left NULL. That is the expected end of M2.

The only unimplemented import called on the way is `SteamAPI_RestartAppIfNecessary`, which correctly returns 0.

The device runs needed these fixes, all in this repository:

| Run | Stopped at | Fix |
|---|---|---|
| 1 | abort after a thread ended | `FreeLibraryAndExitThread` and four more imports |
| 2 | hang: main thread waiting for an exited thread | framework patch `0002` (`ExitThread`) |
| 3 | "call to untranslated code" in OpenSSL | inner entries (translator fix 2) |
| 4 | Dantelion heap panic during RSA | native `bn_mul_mont` |
| 5 | NULL graphics object after `D3D11CreateDevice` failed | M2 reached; graphics are M3 |

## M3 plan (graphics)
KosmicKrisp at the pinned Mesa commit already advertises most of what DXVK's D3D11 needs:
- features: `geometryShader`, `tessellationShader`, `dualSrcBlend`, `multiViewport`, `shaderCullDistance`,
  `robustBufferAccess2`/`nullDescriptor`, `depthClipEnable`, BC textures (where the GPU has them);
- extensions: `EXT_robustness2`, `vertex_attribute_divisor`, `depth_clip_enable`, `KHR_maintenance5`/`6`,
  `EXT_extended_dynamic_state3`, `shader_stencil_export`.

Missing: `EXT_transform_feedback` (only D3D11 stream output), plus some optional extensions.

The work:
1. Build DXVK's `d3d11` and `dxgi` natively for iOS arm64 (dxvk-native). Add a WSI backend that turns the
   game's window into the CAMetalLayer surface the framework already creates for Vulkan games.
2. A COM thunk layer. The game calls D3D11/DXGI methods through vtables with the Win64 convention, from
   translated code. Each interface needs guest-callable vtables of thunks: Win64 arguments from the CPU state, a
   call to the DXVK object, and interface pointers wrapped and unwrapped. These would be generated from the
   headers, as `framework/tools/gen_vk.py` does for Vulkan.
3. Route `CreateDXGIFactory`/`D3D11CreateDevice` (`src/sekiro_win32.c`) to it.
4. Embed the KosmicKrisp dylib (`VULKAN_DYLIB=`), already built by DOOM-Recomp's workflow.

## What M2 contains
- `src/game.c` holds the game settings (`RtGame`). `.image` loads the unpacked exe that is bundled in the app,
  so the device only needs the normal Steam folder.
- `src/sekiro_win32.c` holds the imports the runtime lacks:
  - D3D11/DXGI stubs that log `[sekiro] M2 reached` and fail like a PC without a DirectX 11 GPU.
  - AMD AGS reports "no AMD driver".
  - ws2_32 imports by ordinal are forwarded to the runtime's wsock32 code. Ordinals 10–12 differ between the two DLLs.
  - SysAllocString and SysFreeString (oleaut32 by ordinal).
  - Random numbers, locale, time, disk space, CommandLineToArgvW and a few others.
- `ios/runtime/boot_ios.m` is DOOM's, made game-agnostic. It loads `rt_game.image` from the bundle and refuses an
  exe whose SizeOfImage doesn't match the translation.
- `ios/windows/recomp_win.py` runs the translator on Windows. It applies two translator fixes, both worth
  sending upstream:
  - Capstone 5 puts `loop` in the `branch_relative` group, not `jump`. Loop targets got no label, so two
    OpenSSL functions failed to compile.
  - Branch targets that lie inside another function's `.pdata` range become extra entries (203 in the exe).
    Hand-written assembly jumps into the middle of other functions, such as OpenSSL's `bn_mul_mont` into
    `bn_mul4x_mont`. Before the fix this gave "call to untranslated code".
- `src/sekiro_native.c` (`tools/native.txt`) replaces OpenSSL's `bn_mul_mont` with native C. It uses CIOS
  Montgomery multiplication, checked against a big-integer reference. With the translated assembly, the game's
  heap panicked ("block not in use passed to Free") during its RSA work at startup.
- Translated DLLs, each rebased into the guest strip claimed at startup (0x140000000–0x158000000; the exe image
  ends at 0x14429f000):

  | DLL | base |
  |---|---|
  | fmodex64 | 0x145000000 |
  | fmod_event64 | 0x145400000 |
  | oo2core_6_win64 | 0x145800000 |
  | bink2w64 | 0x145c00000 (`--no-abi-trim`, `RT_TSO=0`; the same file as DOOM's) |

  `steam_api64` is handled by the runtime's Steam layer, which runs offline on iOS.
- Framework fixes are applied at build time to copies in `ios/build/`; the submodule stays unmodified:
  - `0001`: iOS guest strip (from DOOM).
  - `0002`: `ExitThread` signals the thread's handle. Without it, a wait on a thread ended by the CRT's
    `_endthreadex` never returned, and Sekiro hung at startup. Worth sending upstream.
  - `rt_backtrace` covers the whole image.
  - The watchdog (`[watchdog]` lines: what each guest thread runs or waits for) runs every 15 s.
- Any other import the game calls logs `[rt] unimplemented import <name>` once and returns 0.
- C++/SEH exceptions are not supported by the runtime. `RaiseException` logs a backtrace and aborts.

## Build (Windows, Git Bash)
Setup, as for DOOM-Recomp's `ios/windows`:
- the TheosWin toolchain in `~/.theos/toolchain/windows/iphone` and `~/.theos/sdks/iPhoneOS26.5.sdk`;
- Python 3;
- `git submodule update --init`.

Then run:
```
bash ios/windows/build-ipa.sh "C:/Program Files (x86)/Steam/steamapps/common/Sekiro"
```
The script expects `sekiro.exe.unpacked.exe` (from Steamless) in the game folder, or `UNPACKED_EXE=...`. It
checks every input file against the version the port was made from.

Options (environment variables):
- `BUNDLE_ID`: the app's bundle identifier.
- `JOBS`: the number of parallel compiles.
- `VULKAN_DYLIB`: the KosmicKrisp dylib, to embed. Not needed until M3.

## Test M2
1. Install `ios/build/Sekiro.ipa` with iloader (Import IPA).
2. Copy the Sekiro game folder (about 14 GB) into the app's `Documents/Sekiro`. On Windows, use Apple Devices,
   then Files. The steamless exe doesn't need to be on the device.
3. Open the app and wait until it quits or stops responding. Then get `Documents/Sekiro-recomp.log`. With
   the device on USB, `bash ios/windows/device-log.sh` pulls the log and the app's crash reports into
   `ios/build/device/` (it uses pymobiledevice3).
   - M2 is reached when the log has a `[sekiro] M2 reached` line.
   - If it doesn't, the last lines show what to fix next: unimplemented imports, an exception backtrace, a
     `bad_insn`, or a missing function.
