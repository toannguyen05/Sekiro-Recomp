#!/usr/bin/env bash
# Builds ios/build/Sekiro.ipa on Windows (Git Bash), without a Mac, with the Windows iOS toolchain from TheosWin
# (LLVM 19, ld64.lld) and its iOS 26.5 SDK. Adapted from DOOM-Recomp's ios/windows/build-ipa.sh.
#   ios/windows/build-ipa.sh ["C:/Program Files (x86)/Steam/steamapps/common/Sekiro"]
# Needs the Steamless-unpacked exe (sekiro.exe.unpacked.exe in the game folder, or UNPACKED_EXE=...).
# The .ipa contains code translated from your copy of the game and that unpacked exe: don't share it.
set -euo pipefail
R="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$R"

GAME="${1:-${SEKIRO_DIR:-C:/Program Files (x86)/Steam/steamapps/common/Sekiro}}"
UNPACKED="${UNPACKED_EXE:-$GAME/sekiro.exe.unpacked.exe}"
THEOS_DIR="${THEOS_DIR:-$HOME/.theos}"
TC="${TC:-$THEOS_DIR/toolchain/windows/iphone/bin}"
SDK="${SDK:-$THEOS_DIR/sdks/iPhoneOS26.5.sdk}"
BUNDLE_ID="${BUNDLE_ID:-com.recomp.sekiro}"
JOBS="${JOBS:-$(nproc)}"
OUT=ios/build
# the KosmicKrisp Vulkan driver for iOS (DOOM-Recomp's "KosmicKrisp for iOS" workflow builds it)
for v in "${VULKAN_DYLIB:-}" "$OUT/libvulkan_kosmickrisp.dylib" ../DOOM-Recomp/ios/build/libvulkan_kosmickrisp.dylib; do
  [ -n "$v" ] && [ -f "$v" ] && { VULKAN_DYLIB="$v"; break; }
done
# DXVK (D3D11/DXGI on Vulkan): its Windows build, translated like the game's DLLs
DXVK_VERSION=2.7.1
DXVK="$OUT/dxvk-$DXVK_VERSION/x64"
PY=.venv/Scripts/python.exe
# -mcpu: the translated code keeps x86's memory order with an acquire load or release store for each guest access.
# The default arm64 iOS CPU (apple-a7, ARMv8.0) makes those LDAR, which waits for every earlier STLR, and atomics
# LDAXR/STLXR loops. Apple M3 and later (the iPad's M4) have RCpc and LSE: LDAPR, which x86's order allows to pass
# an earlier store, and single-instruction atomics. CPU_TARGET= chooses another (apple-a14 for an A14/M1 device).
CPU_TARGET="${CPU_TARGET:-apple-m3}"
CC=("$TC/clang.exe" -target arm64-apple-ios26.0 -mcpu="$CPU_TARGET" -isysroot "$SDK" -iframework "$SDK/System/Library/SubFrameworks")
say() { printf '\n==> %s\n' "$*"; }
die() { printf '\nerror: %s\n' "$*" >&2; exit 1; }
# objects built with other compiler flags are rebuilt (the staleness checks below only compare file times)
mkdir -p "$OUT"
if [ "$(cat "$OUT/.cc-flags" 2>/dev/null)" != "${CC[*]}" ]; then
  find "$OUT" -name '*.o' -delete 2>/dev/null || true
  rm -f "$OUT"/lib*.a
  printf '%s' "${CC[*]}" > "$OUT/.cc-flags"
fi
# stale TARGET DEP...: TARGET is missing or older than a DEP
stale() { local t="$1"; shift; [ -e "$t" ] || return 0; local d; for d in "$@"; do [ "$d" -nt "$t" ] && return 0; done; return 1; }

[ -x "$TC/clang.exe" ] || die "no toolchain at $TC (TheosWin: setup-extras.sh --toolchain)"
[ -f "$SDK/SDKSettings.json" ] || die "no iOS SDK at $SDK (TheosWin: setup-extras.sh --sdks 26.5)"
[ -f framework/recomp.mk ] || die "framework/ is empty: git submodule update --init"
SDK_VERSION="$(sed -n 's/.*"Version" *: *"\([0-9.]*\)".*/\1/p' "$SDK/SDKSettings.json" | head -1)"

say "game files ($GAME)"
check() {   # check SHA256 FILE
  [ -f "$2" ] || die "$2 not found"
  [ "$(sha256sum "$2" | cut -d' ' -f1)" = "$1" ] || die "$2 is not the expected version"
  echo "  $(basename "$2") ok"
}
# the Steam version this port is written for, and its Steamless-unpacked exe
check 637aca527538c0ec6e1f136c8ed66046e95dfbdbb1f51926e134d9916398b856 "$GAME/sekiro.exe"
check cb7bc9612136bf9c207d5f884ab930f5b4fc0d538ef30cebfc80936eba302bfd "$UNPACKED"
check 172af44f922d86fe41dcbf002eeab490afaf42e959387c6c34db232d9593e042 "$GAME/fmodex64.dll"
check eb29f17182e75ecd2a411743ba55327536f64af940d2f695fc5cc84f1ec18761 "$GAME/fmod_event64.dll"
check 988e8226d129b03011a96f51b476e86d38c0c3e817266375a78a7cf3b85d93c4 "$GAME/oo2core_6_win64.dll"
check c50d3f534986cb6b3f0eb32ecc9abc036d2bb670f85280c3ec10c5fdfe4f6b97 "$GAME/bink2w64.dll"

say "DXVK $DXVK_VERSION"
if [ ! -f "$DXVK/d3d11.dll" ]; then
  mkdir -p "$OUT"
  curl -fsSL -o "$OUT/dxvk-$DXVK_VERSION.tar.gz" "https://github.com/doitsujin/dxvk/releases/download/v$DXVK_VERSION/dxvk-$DXVK_VERSION.tar.gz"
  [ "$(sha256sum "$OUT/dxvk-$DXVK_VERSION.tar.gz" | cut -d' ' -f1)" = d85ce7c79f57ecd765aaa1b9e7007cb875e6fde9f6d331df799bce73d513ce87 ] \
    || die "dxvk-$DXVK_VERSION.tar.gz: unexpected checksum"
  tar -xzf "$OUT/dxvk-$DXVK_VERSION.tar.gz" -C "$OUT"
fi
check 523da2cd765dd51d99fe1644b24f9ee7ee6247e4c98953bcc449ce84cd303405 "$DXVK/d3d11.dll"
check ec02eb37620ff52361cb45376a4611fc4210d96e71d0363f1cc9807f151c01be "$DXVK/dxgi.dll"
[ -n "${VULKAN_DYLIB:-}" ] || die "no libvulkan_kosmickrisp.dylib: set VULKAN_DYLIB (DOOM-Recomp's KosmicKrisp workflow builds it)"
echo "  Vulkan driver: $VULKAN_DYLIB"

if [ ! -x "$PY" ]; then
  say "Python packages (.venv: Capstone, LIEF)"
  py -3 -m venv .venv
  "$PY" -m pip install --quiet --disable-pip-version-check "capstone==5.0.6" "lief==0.16.6"
fi

say "translate (framework/tools/recomp64.py, through ios/windows/recomp_win.py)"
TR_DEPS=(framework/tools/recomp64.py framework/tools/pe.py ios/windows/recomp_win.py)
RECOMP=("$PY" -X utf8 ios/windows/recomp_win.py)
PATCH_OPT=(); grep -q '^[0-9a-f]' tools/patches.txt 2>/dev/null && PATCH_OPT=(--patches tools/patches.txt)
NATIVE_OPT=(); grep -q '^[0-9a-f]' tools/native.txt 2>/dev/null && NATIVE_OPT=(--native tools/native.txt)
PROBE_OPT=(); grep -q '^[0-9a-f]' tools/probes.txt 2>/dev/null && PROBE_OPT=(--probes tools/probes.txt)   # debug logging
if stale gen/tables.c "$UNPACKED" tools/patches.txt tools/native.txt tools/probes.txt "${TR_DEPS[@]}"; then
  "${RECOMP[@]}" "$UNPACKED" gen ${PATCH_OPT[@]+"${PATCH_OPT[@]}"} ${NATIVE_OPT[@]+"${NATIVE_OPT[@]}"} ${PROBE_OPT[@]+"${PROBE_OPT[@]}"}
else echo "  gen/ up to date"; fi
# The DLLs all prefer 0x180000000, where iOS has its dyld shared cache: each is rebased into the guest strip
# (0x140000000-0x158000000) after the exe image, which ends at 0x14429f000.
module() {   # module NAME DLL DIR BASE [translator options]
  local name="$1" dll="$2" dir="$3" base="$4"; shift 4
  if stale "$dir/tables.c" "$dll" "${TR_DEPS[@]}"; then
    "${RECOMP[@]}" "$dll" "$dir" --module "$name" --rebase "$base" "$@"
  else echo "  $dir/ up to date"; fi
}
module fmodex64 "$GAME/fmodex64.dll" gen_fmodex64 145000000
module fmod_event64 "$GAME/fmod_event64.dll" gen_fmod_event64 145400000
module oo2core_6_win64 "$GAME/oo2core_6_win64.dll" gen_oo2core 145800000
module bink2w64 "$GAME/bink2w64.dll" gen_bink 145c00000 --no-abi-trim
# DXVK's DLLs, after them in the strip (dxgi 0x2d4000 bytes, d3d11 0x442000)
module dxgi "$DXVK/dxgi.dll" gen_dxgi 146000000
module d3d11 "$DXVK/d3d11.dll" gen_d3d11 146400000

# lib NAME DIR EXTRA_CFLAGS...: compile DIR/code_*.c + DIR/tables.c into $OUT/libNAME.a
lib() {
  local name="$1" dir="$2"; shift 2
  local srcs=("$dir"/code_*.c "$dir/tables.c") todo=() s
  mkdir -p "$OUT/$dir"
  for s in "${srcs[@]}"; do
    stale "$OUT/${s%.c}.o" "$s" framework/runtime/cpu.h framework/runtime/tables.h && todo+=("${s%.c}")
  done
  echo "  lib$name: ${#todo[@]} of ${#srcs[@]} files to compile"
  if [ ${#todo[@]} -gt 0 ]; then
    printf '%s\n' "${todo[@]}" | xargs -P "$JOBS" -I{} "${CC[@]}" -O2 -g0 -w -DRT_RELAX_FP -Iframework/runtime "$@" \
      -c {}.c -o "$OUT/{}.o"
  fi
  local objs=("${srcs[@]/#/$OUT/}"); objs=("${objs[@]/%.c/.o}")
  if stale "$OUT/lib$name.a" "${objs[@]}"; then rm -f "$OUT/lib$name.a"; "$TC/llvm-ar.exe" rcs "$OUT/lib$name.a" "${objs[@]}"; fi
}
say "compile the translated code ($JOBS jobs)"
lib game gen
lib fmodex64 gen_fmodex64
lib fmod_event64 gen_fmod_event64
lib oo2core_6_win64 gen_oo2core
lib bink2w64 gen_bink -DRT_TSO=0
lib dxgi gen_dxgi
lib d3d11 gen_d3d11

say "runtime sources (patched rt.c, steam.c)"
mkdir -p "$OUT/app"
# SEKIRO_DIAG=1: a diagnostics build (what a stalled game runs and polls, the files it reads, the watchdog every
# 15 s instead of 60). Off by default: the sampler and the call counting cost CPU the game needs.
DIAG="${SEKIRO_DIAG:-0}"
# patched sources are written to .tmp and replace the previous one only when they differ (no needless recompiles)
keep() { if cmp -s "$1.tmp" "$1"; then rm -f "$1.tmp"; else mv "$1.tmp" "$1"; fi; }
tr -d '\r' < framework/runtime/rt.c > "$OUT/rt.c.tmp"
tr -d '\r' < ios/patches/framework/0001-ios-claim-guest-strip.patch | patch -s "$OUT/rt.c.tmp"
# module DLLs from the app bundle ($RT_MODULE_DIR) first; refused if not the translated file; TLS callbacks
tr -d '\r' < ios/patches/framework/0003-module-dir-and-tls-callbacks.patch | patch -s "$OUT/rt.c.tmp"
# SEKIRO_PROFILE=1: the functions the game's main thread spends its time in ([profile] lines every 15 s; light)
[ "${SEKIRO_PROFILE:-0}" = 1 ] && { tr -d '\r' < ios/patches/framework/0010-main-thread-profiler.patch | patch -s "$OUT/rt.c.tmp"; }
# diagnostics: what the game's main thread keeps running, and every thread's native calls ([sample] lines every 15 s)
[ "$DIAG" = 1 ] && { tr -d '\r' < ios/patches/framework/0006-main-thread-sampler.patch | patch -s "$OUT/rt.c.tmp"; }
# rt_backtrace only lists return addresses below DOOM's .text end (0x1fc3000): use the whole image
sed -i 's/v < gimage_base + 0x1fc3000)/v < gimage_base + gimage_size)/' "$OUT/rt.c.tmp"
# the watchdog (what each guest thread runs or waits for, with its stack): an iOS app can't be given RT_WATCHDOG,
# and on the device a hang is otherwise invisible
WD=60; [ "$DIAG" = 1 ] && WD=15
sed -i "s/const char \*e = getenv(\"RT_WATCHDOG\");/const char *e = getenv(\"RT_WATCHDOG\"); if (!e) e = \"$WD\";/" "$OUT/rt.c.tmp"
grep -q "if (!e) e = \"$WD\";" "$OUT/rt.c.tmp" || die "rt.c: watchdog default not applied"
keep "$OUT/rt.c"
if stale "$OUT/steam.c" framework/runtime/steam.c "$0"; then
  # offline Steam answers after 0.3 s instead of 10 s (SEKIRO_ONLINE_LOGIN=1: the original delay)
  tr -d '\r' < framework/runtime/steam.c | sed 's|^#define OFFLINE_DELAY_MS 10000.*|static int offline_delay_ms(void) { const char *e = getenv("SEKIRO_ONLINE_LOGIN"); return e \&\& *e == 0x31 ? 10000 : 300; }\n#define OFFLINE_DELAY_MS offline_delay_ms()|' > "$OUT/steam.c"
  grep -q offline_delay_ms "$OUT/steam.c" || die "steam.c: OFFLINE_DELAY_MS not found"
fi
# kernel32.c: GetEnvironmentVariable gives DXVK its DXVK_* settings (the runtime reports every variable unset)
if stale "$OUT/kernel32.c" framework/runtime/kernel32.c ios/patches/framework/0004-environment-dxvk-settings.patch; then
  tr -d '\r' < framework/runtime/kernel32.c > "$OUT/kernel32.c.tmp"
  tr -d '\r' < ios/patches/framework/0004-environment-dxvk-settings.patch | patch -s "$OUT/kernel32.c.tmp"
  mv "$OUT/kernel32.c.tmp" "$OUT/kernel32.c"
fi
# files.c: every failed CreateFile is logged with its Windows and host paths (a stall is often a missing file)
tr -d '\r' < framework/runtime/files.c > "$OUT/files.c.tmp"
tr -d '\r' < ios/patches/framework/0005-log-failed-file-opens.patch | patch -s "$OUT/files.c.tmp"
# diagnostics: the files opened and the reads (offsets: which archive entries)
[ "$DIAG" = 1 ] && { tr -d '\r' < ios/patches/framework/0008-diag-log-opens-and-reads.patch | patch -s "$OUT/files.c.tmp"; }
keep "$OUT/files.c"
# handles.c: ExitThread signals the thread's handle (a wait on a thread ended by _endthreadex hung forever)
tr -d '\r' < framework/runtime/handles.c > "$OUT/handles.c.tmp"
tr -d '\r' < ios/patches/framework/0002-exitthread-signals-thread-handle.patch | patch -s "$OUT/handles.c.tmp"
# the game's threads run at user-initiated QoS (performance cores and clocks when busy)
tr -d '\r' < ios/patches/framework/0009-guest-thread-qos.patch | patch -s "$OUT/handles.c.tmp"
# diagnostics: the objects threads poll, who made them, how often they were set ([sample] poll lines every 15 s)
[ "$DIAG" = 1 ] && { tr -d '\r' < ios/patches/framework/0007-diagnose-polled-objects.patch | patch -s "$OUT/handles.c.tmp"; }
keep "$OUT/handles.c"

# the app: iOS layer, the framework runtime (as the DOOM iOS target), the game's own sources
APP_SRC=(ios/runtime/cocoa_ios.m ios/runtime/boot_ios.m ios/runtime/display_ios.c ios/runtime/vk_ios.c
  $(printf 'framework/runtime/%s ' teb.c vulkan.c window.c bcrypt.c input.c xaudio2.c pdh.c \
    system.c dinput.c sockets.c wasapi.c fiber.c user32.c native.c spvfix.c xreverb.c winhttp.m gamepad.m gpucapture.m)
  "$OUT/rt.c" "$OUT/steam.c" "$OUT/handles.c" "$OUT/kernel32.c" "$OUT/files.c"
  src/game.c src/sekiro_win32.c src/sekiro_native.c src/sekiro_setjmp.c src/ucrt.c)
APP_CFLAGS=(-O1 -g0 -w -include ios/runtime/ios_compat.h -DRT_RELAX_FP -DkAudioUnitSubType_DefaultOutput=kAudioUnitSubType_RemoteIO
  -Iframework/runtime -Iframework/third_party/vulkan/include)
say "compile the app"
HDRS=(framework/runtime/*.h ios/runtime/ios_compat.h)
todo=()
for s in "${APP_SRC[@]}"; do
  b="$(basename "${s%.*}")"
  stale "$OUT/app/$b.o" "$s" "${HDRS[@]}" && todo+=("$s")
done
echo "  ${#todo[@]} of ${#APP_SRC[@]} files to compile"
for s in ${todo[@]+"${todo[@]}"}; do
  b="$(basename "${s%.*}")"; arc=(); [ "${s##*.}" = m ] && arc=(-fobjc-arc)
  "${CC[@]}" "${APP_CFLAGS[@]}" ${arc[@]+"${arc[@]}"} -c "$s" -o "$OUT/app/$b.o" &
  while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done
done
while [ "$(jobs -rp | wc -l)" -gt 0 ]; do wait -n; done

say "link $OUT/Sekiro"
APP_OBJ=(); for s in "${APP_SRC[@]}"; do b="$(basename "${s%.*}")"; APP_OBJ+=("$OUT/app/$b.o"); done
MODS=("$OUT/libfmodex64.a" "$OUT/libfmod_event64.a" "$OUT/liboo2core_6_win64.a" "$OUT/libbink2w64.a" "$OUT/libdxgi.a" "$OUT/libd3d11.a")
if stale "$OUT/Sekiro" "${APP_OBJ[@]}" "$OUT/libgame.a" "${MODS[@]}"; then
  "${CC[@]}" -fuse-ld=lld -o "$OUT/Sekiro" "${APP_OBJ[@]}" -L"$OUT" -lgame \
    $(printf -- '-Wl,-force_load,%s ' "${MODS[@]}") -Wl,-export_dynamic \
    -Wl,-rpath,@executable_path/Frameworks -Wl,-adhoc_codesign \
    -framework UIKit -framework Foundation -framework Metal -framework QuartzCore -framework AudioToolbox \
    -framework CoreAudio -framework AVFAudio -framework GameController -framework CoreHaptics -framework CoreMotion \
    -framework CoreGraphics -framework CoreFoundation -framework IOSurface
fi
ls -la "$OUT/Sekiro"

say "package"
cp -p "$UNPACKED" "$OUT/sekiro.unpacked.exe"   # rt_game.image (src/game.c), loaded from the app bundle
# DXVK's DLL files are mapped from the bundle at run time ($RT_MODULE_DIR, framework patch 0003)
EXTRA=(--resource "$OUT/sekiro.unpacked.exe" --resource "$DXVK/d3d11.dll" --resource "$DXVK/dxgi.dll" --framework "$VULKAN_DYLIB")
"$PY" -I ios/windows/make_ipa.py Sekiro "$OUT/Sekiro" ios/app/Info.plist "$BUNDLE_ID" "$SDK_VERSION" "$OUT/Sekiro.ipa" "${EXTRA[@]}"
echo
echo "built $R/$OUT/Sekiro.ipa"
echo "Install it with iloader (Import IPA), copy the Sekiro folder into the app's Documents/Sekiro, open the app,"
echo "then read Documents/Sekiro-recomp.log (README.md, milestone M2)."
