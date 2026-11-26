#!/usr/bin/env bash
# Builds ios/build/Sekiro.ipa on Windows (Git Bash), without a Mac, with the Windows iOS toolchain from TheosWin
# (LLVM 19, ld64.lld) and its iOS 26.5 SDK. Adapted from DOOM-Recomp's ios/windows/build-ipa.sh.
#   ios/windows/build-ipa.sh ["C:/Program Files (x86)/Steam/steamapps/common/Sekiro"]
# Needs the Steamless-unpacked exe (sekiro.exe.unpacked.exe in the game folder, or UNPACKED_EXE=...).
# The .ipa contains code translated from your copy of the game and that unpacked exe: don't share it.
set -euo pipefail
# On macOS (Xcode instead of TheosWin) the script needs bash 4.3+ (wait -n) and GNU sed (sed -i, \n in replacements):
#   brew install bash gnu-sed
# and runs itself again under Homebrew's bash when started by macOS's bash 3.2.
if [ "$(uname -s)" = Darwin ] && (( BASH_VERSINFO[0] < 4 || (BASH_VERSINFO[0] == 4 && BASH_VERSINFO[1] < 3) )); then
  for b in /opt/homebrew/bin/bash /usr/local/bin/bash; do [ -x "$b" ] && exec "$b" "$0" ${1+"$@"}; done
  echo "error: bash 4.3 or later needed (brew install bash gnu-sed)" >&2; exit 1
fi
R="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$R"

GAME="${1:-${SEKIRO_DIR:-C:/Program Files (x86)/Steam/steamapps/common/Sekiro}}"
UNPACKED="${UNPACKED_EXE:-$GAME/sekiro.exe.unpacked.exe}"
if [ "$(uname -s)" = Darwin ]; then
  # macOS: Xcode's clang, ar and ld (Apple's linker, no lld) and its iPhoneOS SDK; Python in .venv-mac
  MAC=1
  TC=
  SDK="${SDK:-$(xcrun --sdk iphoneos --show-sdk-path 2>/dev/null || true)}"
  CLANG="$(xcrun --sdk iphoneos -f clang 2>/dev/null || true)"
  CLANGXX="$(xcrun --sdk iphoneos -f clang++ 2>/dev/null || true)"
  AR="$(xcrun --sdk iphoneos -f ar 2>/dev/null || true)"
  LD_OPT=()
  PY=.venv-mac/bin/python
  JOBS="${JOBS:-$(sysctl -n hw.ncpu)}"
  sed() { gsed "$@"; }   # GNU sed for the edits of the framework's sources below
else
  MAC=0
  THEOS_DIR="${THEOS_DIR:-$HOME/.theos}"
  TC="${TC:-$THEOS_DIR/toolchain/windows/iphone/bin}"
  SDK="${SDK:-$THEOS_DIR/sdks/iPhoneOS26.5.sdk}"
  CLANG="$TC/clang.exe"; CLANGXX="$TC/clang++.exe"; AR="$TC/llvm-ar.exe"
  LD_OPT=(-fuse-ld=lld)
  PY=.venv/Scripts/python.exe
  JOBS="${JOBS:-$(nproc)}"
fi
BUNDLE_ID="${BUNDLE_ID:-com.recomp.sekiro}"
OUT=ios/build
# the KosmicKrisp Vulkan driver for iOS (DOOM-Recomp's "KosmicKrisp for iOS" workflow builds it)
for v in "${VULKAN_DYLIB:-}" "$OUT/libvulkan_kosmickrisp.dylib" ../DOOM-Recomp/ios/build/libvulkan_kosmickrisp.dylib; do
  [ -n "$v" ] && [ -f "$v" ] && { VULKAN_DYLIB="$v"; break; }
done
# DXVK (D3D11/DXGI on Vulkan): its Windows build, translated like the game's DLLs
DXVK_VERSION=2.7.1
DXVK="$OUT/dxvk-$DXVK_VERSION/x64"
# -mcpu: the translated code keeps x86's memory order with an acquire load or release store for each guest access.
# The default arm64 iOS CPU (apple-a7, ARMv8.0) makes those LDAR, which waits for every earlier STLR, and atomics
# LDAXR/STLXR loops. Apple M3 and later (the iPad's M4) have RCpc and LSE: LDAPR, which x86's order allows to pass
# an earlier store, and single-instruction atomics. CPU_TARGET= chooses another (apple-a14 for an A14/M1 device).
CPU_TARGET="${CPU_TARGET:-apple-m3}"
# DXVK is built from its source as native arm64 code (ios/native-dxvk, design.md there) and called by the game
# through generated COM thunks. DXVK_NATIVE=0 goes back to DXVK's Windows DLLs translated like the game's own code
# (kept for comparison only: slower, more hitches)
DXVK_NATIVE="${DXVK_NATIVE:-1}"
CC=("$CLANG" -target arm64-apple-ios26.0 -mcpu="$CPU_TARGET" -isysroot "$SDK" -iframework "$SDK/System/Library/SubFrameworks")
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

if [ "$MAC" = 1 ]; then
  [ -n "$CLANG" ] && [ -x "$CLANG" ] || die "no Xcode clang for iphoneos (install Xcode, then: sudo xcode-select -s /Applications/Xcode.app)"
  command -v gsed >/dev/null || die "no GNU sed: brew install gnu-sed"
  [ -f "$SDK/SDKSettings.json" ] || die "no iPhoneOS SDK at '$SDK' (Xcode's iOS platform)"
else
  [ -x "$CLANG" ] || die "no toolchain at $TC (TheosWin: setup-extras.sh --toolchain)"
  [ -f "$SDK/SDKSettings.json" ] || die "no iOS SDK at $SDK (TheosWin: setup-extras.sh --sdks 26.5)"
fi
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

if [ "$DXVK_NATIVE" != 1 ]; then
say "DXVK $DXVK_VERSION (Windows DLLs, translated)"
if [ ! -f "$DXVK/d3d11.dll" ]; then
  mkdir -p "$OUT"
  curl -fsSL -o "$OUT/dxvk-$DXVK_VERSION.tar.gz" "https://github.com/doitsujin/dxvk/releases/download/v$DXVK_VERSION/dxvk-$DXVK_VERSION.tar.gz"
  [ "$(sha256sum "$OUT/dxvk-$DXVK_VERSION.tar.gz" | cut -d' ' -f1)" = d85ce7c79f57ecd765aaa1b9e7007cb875e6fde9f6d331df799bce73d513ce87 ] \
    || die "dxvk-$DXVK_VERSION.tar.gz: unexpected checksum"
  tar -xzf "$OUT/dxvk-$DXVK_VERSION.tar.gz" -C "$OUT"
fi
check 523da2cd765dd51d99fe1644b24f9ee7ee6247e4c98953bcc449ce84cd303405 "$DXVK/d3d11.dll"
check ec02eb37620ff52361cb45376a4611fc4210d96e71d0363f1cc9807f151c01be "$DXVK/dxgi.dll"
fi
[ -n "${VULKAN_DYLIB:-}" ] || die "no libvulkan_kosmickrisp.dylib: set VULKAN_DYLIB (DOOM-Recomp's KosmicKrisp workflow builds it)"
echo "  Vulkan driver: $VULKAN_DYLIB"

if [ ! -x "$PY" ]; then
  say "Python packages (${PY%%/*}: Capstone, LIEF)"
  if [ "$MAC" = 1 ]; then python3 -m venv .venv-mac; else py -3 -m venv .venv; fi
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
# DXVK's DLLs, after them in the strip (dxgi 0x2d4000 bytes, d3d11 0x442000); not with DXVK_NATIVE=1
if [ "$DXVK_NATIVE" != 1 ]; then
  module dxgi "$DXVK/dxgi.dll" gen_dxgi 146000000
  module d3d11 "$DXVK/d3d11.dll" gen_d3d11 146400000
fi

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
    printf '%s\n' "${todo[@]}" | xargs -P "$JOBS" -I{} "${CC[@]}" -O2 -g0 -w -DRT_RELAX_FP "$@" -Iframework/runtime \
      -c {}.c -o "$OUT/{}.o"
  fi
  local objs=("${srcs[@]/#/$OUT/}"); objs=("${objs[@]/%.c/.o}")
  if stale "$OUT/lib$name.a" "${objs[@]}"; then rm -f "$OUT/lib$name.a"; "$AR" rcs "$OUT/lib$name.a" "${objs[@]}"; fi
}
say "compile the translated code ($JOBS jobs)"
# GAME_CFLAGS: extra flags for the game's translated code only (e.g. -DRT_ORDER_RELAXED, cpu.h's diagnostic that
# measures what x86 memory ordering costs); a change recompiles it
GAME_CFLAGS="${GAME_CFLAGS:-}"
# PGO=gen: the game's translated code instrumented (IR PGO, with indirect call target profiling); the app writes
# Documents/Sekiro.profraw every 60 s (perf_ios.c). PGO=use: compiled with ios/build/pgo/sekiro.profdata (made by
# ios/tools/bench/pgo-merge.sh from the pulled .profraw): block layout, branch weights, inlining and indirect call
# promotion from the measured run. Either recompiles the translated code (about 5-8 minutes).
PGO="${PGO:-}"; PGO_LD=(); PGO_APP=()
case "$PGO" in
  "") ;;
  gen) GAME_CFLAGS="$GAME_CFLAGS -fprofile-generate"; PGO_LD=(-fprofile-generate); PGO_APP=(-DRT_PGO_GEN) ;;
  use) [ -f "$OUT/pgo/sekiro.profdata" ] || die "PGO=use: no $OUT/pgo/sekiro.profdata (ios/tools/bench/pgo-merge.sh)"
       GAME_CFLAGS="$GAME_CFLAGS -fprofile-use=$R/$OUT/pgo/sekiro.profdata -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-profile-instr-missing" ;;
  *) die "PGO=$PGO: gen or use" ;;
esac
# CONST_FASTTAB=1 (ios patch 0017): the indirect call table of the translated code (call_ind) with the exe's .text bounds
# as constants and the table as a static array: three loads less per indirect call (rt_fast_lo, rt_fast_n and the
# table pointer the table load waited for). The game's code is compiled with a patched copy of cpu.h; rt.c checks the
# bounds at startup. Recompiles the translated code.
CONST_FASTTAB="${CONST_FASTTAB:-0}"; FAST_DEF=()
if [ "$CONST_FASTTAB" = 1 ]; then
  read -r TLO TSZ < <(sed -n 's/^  {"\.text", \(0x[0-9a-f]*\)ull, \(0x[0-9a-f]*\),.*/\1 \2/p' gen/tables.c | head -1)
  [ -n "${TLO:-}" ] && [ -n "${TSZ:-}" ] || die "CONST_FASTTAB: no .text section in gen/tables.c"
  FAST_DEF=(-DRT_FAST_LO="${TLO}ull" -DRT_FAST_N="$(( (TSZ + 15) / 16 ))ull")
  # all the framework's headers, so that a header including "cpu.h" (tables.h) gets the patched one too
  mkdir -p "$OUT/genhdr"
  for h in framework/runtime/*.h; do b="$(basename "$h")"; [ "$b" = cpu.h ] && continue
    tr -d '\r' < "$h" > "$OUT/genhdr/$b.tmp"
    if cmp -s "$OUT/genhdr/$b.tmp" "$OUT/genhdr/$b"; then rm -f "$OUT/genhdr/$b.tmp"; else mv "$OUT/genhdr/$b.tmp" "$OUT/genhdr/$b"; fi
  done
  tr -d '\r' < framework/runtime/cpu.h > "$OUT/genhdr/cpu.h.tmp"
  tr -d '\r' < ios/patches/framework/0017-const-fast-table-cpuh.patch | patch -s "$OUT/genhdr/cpu.h.tmp"
  if cmp -s "$OUT/genhdr/cpu.h.tmp" "$OUT/genhdr/cpu.h"; then rm -f "$OUT/genhdr/cpu.h.tmp"; else mv "$OUT/genhdr/cpu.h.tmp" "$OUT/genhdr/cpu.h"; fi
  GAME_CFLAGS="$GAME_CFLAGS -I$R/$OUT/genhdr ${FAST_DEF[*]}"
  echo "  CONST_FASTTAB: .text $TLO, ${FAST_DEF[1]#-DRT_FAST_N=} table entries"
fi
if [ "$(cat "$OUT/.game-cflags" 2>/dev/null)" != "$GAME_CFLAGS" ]; then
  rm -f "$OUT"/gen/*.o "$OUT/libgame.a"
  printf '%s' "$GAME_CFLAGS" > "$OUT/.game-cflags"
fi
lib game gen $GAME_CFLAGS
lib fmodex64 gen_fmodex64
lib fmod_event64 gen_fmod_event64
lib oo2core_6_win64 gen_oo2core
lib bink2w64 gen_bink -DRT_TSO=0
if [ "$DXVK_NATIVE" != 1 ]; then
  lib dxgi gen_dxgi
  lib d3d11 gen_d3d11
fi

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
# indirect calls into the translated modules (DXVK above all) found with one load instead of a binary search
tr -d '\r' < ios/patches/framework/0011-fast-module-lookup.patch | patch -s "$OUT/rt.c.tmp"
# the indirect call table as a static array when the code is built with constant bounds (CONST_FASTTAB=1; inert otherwise)
tr -d '\r' < ios/patches/framework/0017-const-fast-table-rt.patch | patch -s "$OUT/rt.c.tmp"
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
if stale "$OUT/kernel32.c" framework/runtime/kernel32.c ios/patches/framework/0004-environment-dxvk-settings.patch \
    ios/patches/framework/0012-perf-counters-kernel32.patch ios/patches/framework/0015-hot-sites-kernel32.patch \
    ios/patches/framework/0016-sleep0-nap.patch "$0"; then
  tr -d '\r' < framework/runtime/kernel32.c > "$OUT/kernel32.c.tmp"
  tr -d '\r' < ios/patches/framework/0004-environment-dxvk-settings.patch | patch -s "$OUT/kernel32.c.tmp"
  # which cores the game's main thread runs on, counted at its QueryPerformanceCounter calls (several a frame) for
  # the [perf] lines (rt_qpc_hook, ios/runtime/boot_ios.m)
  sed -i 's|^void I_kernel32_dll_QueryPerformanceCounter(CPU \*c) {|void rt_qpc_hook(void);\nvoid I_kernel32_dll_QueryPerformanceCounter(CPU *c) { rt_qpc_hook();|' "$OUT/kernel32.c.tmp"
  grep -q "{ rt_qpc_hook();" "$OUT/kernel32.c.tmp" || die "kernel32.c: QueryPerformanceCounter not found"
  # a thread named by the game (MSVC's thread-name exception) may join the frame work interval (rt_thread_named)
  sed -i 's|if (name \&\& (tid == 0xFFFFFFFFu \|\| tid == rt_thread_id())) pthread_setname_np(name);|if (name \&\& (tid == 0xFFFFFFFFu \|\| tid == rt_thread_id())) { void rt_thread_named(const char *); pthread_setname_np(name); rt_thread_named(name); }|' "$OUT/kernel32.c.tmp"
  grep -q "rt_thread_named(name)" "$OUT/kernel32.c.tmp" || die "kernel32.c: thread name exception not found"
  # counters of the contended critical sections, Sleep and SwitchToThread ([sync] lines, ios/runtime/perf_ios.c)
  tr -d '\r' < ios/patches/framework/0012-perf-counters-kernel32.patch | patch -s "$OUT/kernel32.c.tmp"
  # where contended critical sections and the main thread's Sleep(0) come from ([hot] lines)
  tr -d '\r' < ios/patches/framework/0015-hot-sites-kernel32.patch | patch -s "$OUT/kernel32.c.tmp"
  # Sleep(0) in a wait loop naps after 64 quick calls (SEKIRO_YIELD_NAP=1; off by default)
  tr -d '\r' < ios/patches/framework/0016-sleep0-nap.patch | patch -s "$OUT/kernel32.c.tmp"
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
# a thread naming itself (DXVK's dxvk-cs, ...) may join the frame work interval (rt_thread_named, boot_ios.m)
sed -i 's|pthread_setname_np(s); free(s);|{ void rt_thread_named(const char *); pthread_setname_np(s); rt_thread_named(s); } free(s);|' "$OUT/handles.c.tmp"
grep -q "rt_thread_named(s)" "$OUT/handles.c.tmp" || die "handles.c: SetThreadDescription not found"
# A new handle took the first free slot, scanning from slot 1 past every live handle under the handle lock: the
# game creates events every frame (make_event showed in the main thread's samples). Next fit: the scan starts after
# the last slot handed out and wraps around.
sed -i 's|^    for (int i = 1; i < NH; i++) if (!htab\[i\]) { htab\[i\] = o; o->handle = (uint64_t)i \* 4; pthread_mutex_unlock(&hmu); return (uint64_t)i \* 4; }$|    static int next = 1;\n    for (int k = 0; k < NH - 1; k++) { int i = 1 + (next - 1 + k) % (NH - 1); if (!htab[i]) { htab[i] = o; o->handle = (uint64_t)i * 4; next = i + 1; pthread_mutex_unlock(\&hmu); return (uint64_t)i * 4; } }|' "$OUT/handles.c.tmp"
grep -q "static int next = 1;" "$OUT/handles.c.tmp" || die "handles.c: h_new's slot search not found"
# counters of the handle mutex, the waits, wakes, SRW locks and condition variables ([sync] lines, perf_ios.c)
tr -d '\r' < ios/patches/framework/0013-perf-counters-handles.patch | patch -s "$OUT/handles.c.tmp"
# a wait on one event or semaphore that is already signaled returns without the handle mutex (SEKIRO_FASTWAIT=0: off)
tr -d '\r' < ios/patches/framework/0014-lock-free-signaled-waits.patch | patch -s "$OUT/handles.c.tmp"
# where waits come from ([hot] lines)
tr -d '\r' < ios/patches/framework/0015-hot-sites-handles.patch | patch -s "$OUT/handles.c.tmp"
# a wait on one event or semaphore that has to block sleeps on its value (SEKIRO_FUTEXWAIT=1; off by default)
tr -d '\r' < ios/patches/framework/0018-futex-waits.patch | patch -s "$OUT/handles.c.tmp"
# diagnostics: the objects threads poll, who made them, how often they were set ([sample] poll lines every 15 s)
[ "$DIAG" = 1 ] && { tr -d '\r' < ios/patches/framework/0007-diagnose-polled-objects.patch | patch -s "$OUT/handles.c.tmp"; }
# (0013) every acquisition of the handle mutex goes through hmu_lock, which counts the contended ones (and, 0014, fences)
sed -i 's/pthread_mutex_lock(&hmu)/hmu_lock()/g' "$OUT/handles.c.tmp"
grep -q "pthread_mutex_lock(&hmu)" "$OUT/handles.c.tmp" && die "handles.c: hmu_lock not applied"
# (0014) the event and semaphore stores the fast path races with are atomic: SetEvent's a release store, ResetEvent's
# a relaxed one, ReleaseSemaphore's count change a compare-and-swap (sem_release)
sed -i 's/if (o) { o->state = 1; h_wake(o); }/if (o) { __atomic_store_n(\&o->state, 1, __ATOMIC_RELEASE); h_wake(o); }/' "$OUT/handles.c.tmp"
grep -q "__atomic_store_n(&o->state, 1, __ATOMIC_RELEASE); h_wake(o); }" "$OUT/handles.c.tmp" || die "handles.c: SetEvent store not found"
sed -i 's/if (o) o->state = 0;/if (o) __atomic_store_n(\&o->state, 0, __ATOMIC_RELAXED);/' "$OUT/handles.c.tmp"
grep -q "if (o) __atomic_store_n(&o->state, 0, __ATOMIC_RELAXED);" "$OUT/handles.c.tmp" || die "handles.c: ResetEvent store not found"
sed -i 's/if (o) { if (A2) wr32(A2, (uint32_t)o->count); o->count += (int32_t)A1; if (o->max && o->count > o->max) o->count = o->max; wake_n(o, (int32_t)A1); }/if (o) { int64_t prev = sem_release(o, (int32_t)A1); if (A2) wr32(A2, (uint32_t)prev); wake_n(o, (int32_t)A1); }/' "$OUT/handles.c.tmp"
grep -q "int64_t prev = sem_release(o, (int32_t)A1);" "$OUT/handles.c.tmp" || die "handles.c: ReleaseSemaphore count change not found"
keep "$OUT/handles.c"

# the app: iOS layer, the framework runtime (as the DOOM iOS target), the game's own sources
APP_SRC=(ios/runtime/cocoa_ios.m ios/runtime/boot_ios.m ios/runtime/display_ios.c ios/runtime/vk_ios.c ios/runtime/perf_ios.c
  $(printf 'framework/runtime/%s ' teb.c vulkan.c window.c bcrypt.c input.c xaudio2.c pdh.c \
    system.c dinput.c sockets.c wasapi.c fiber.c user32.c native.c spvfix.c xreverb.c winhttp.m gamepad.m gpucapture.m)
  "$OUT/rt.c" "$OUT/steam.c" "$OUT/handles.c" "$OUT/kernel32.c" "$OUT/files.c"
  src/game.c src/sekiro_win32.c src/sekiro_native.c src/sekiro_setjmp.c src/ucrt.c)
APP_CFLAGS=(-O1 -g0 -w -include ios/runtime/ios_compat.h -DRT_RELAX_FP -DkAudioUnitSubType_DefaultOutput=kAudioUnitSubType_RemoteIO
  -Iios/runtime -Iframework/runtime -Iframework/third_party/vulkan/include)
[ "$DXVK_NATIVE" = 1 ] && APP_CFLAGS+=(-DRT_DXVK_NATIVE)   # vk_ios.c: the hooks vulkan.c's thunks do for the translated DXVK
APP_CFLAGS+=(${PGO_APP[@]+"${PGO_APP[@]}"})   # PGO=gen: perf_ios.c writes the profile
APP_CFLAGS+=(${FAST_DEF[@]+"${FAST_DEF[@]}"})   # CONST_FASTTAB=1: rt.c's static table and its check
if [ "$(cat "$OUT/.fasttab-app" 2>/dev/null)" != "${FAST_DEF[*]:-}" ]; then rm -f "$OUT/app/rt.o" "$OUT/Sekiro"; printf '%s' "${FAST_DEF[*]:-}" > "$OUT/.fasttab-app"; fi
if [ "$(cat "$OUT/.pgo-app" 2>/dev/null)" != "$PGO" ]; then rm -f "$OUT/app/perf_ios.o" "$OUT/Sekiro"; printf '%s' "$PGO" > "$OUT/.pgo-app"; fi
if [ "$(cat "$OUT/.dxvk-native" 2>/dev/null)" != "$DXVK_NATIVE" ]; then
  rm -f "$OUT/app/vk_ios.o" "$OUT/Sekiro"
  printf '%s' "$DXVK_NATIVE" > "$OUT/.dxvk-native"
fi
say "compile the app"
HDRS=(framework/runtime/*.h ios/runtime/ios_compat.h ios/runtime/rt_perf.h)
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

MODS=("$OUT/libfmodex64.a" "$OUT/libfmod_event64.a" "$OUT/liboo2core_6_win64.a" "$OUT/libbink2w64.a")
CXXLIB=()
if [ "$DXVK_NATIVE" = 1 ]; then
  say "DXVK native (ios/native-dxvk)"
  TC="$TC" SDK="$SDK" JOBS="$JOBS" PY="$PY" CLANG="$CLANG" CLANGXX="$CLANGXX" AR="$AR" \
    "$BASH" ios/native-dxvk/build-dxvk-native.sh "$OUT"
  # force_load: the bridge's D3D11CreateDevice/CreateDXGIFactory must replace gen/tables.c's weak import stubs
  MODS+=("$OUT/dxvk-native/libdxvk_native.a"); CXXLIB=(-lc++)
else
  MODS+=("$OUT/libdxgi.a" "$OUT/libd3d11.a")
fi

say "link $OUT/Sekiro"
APP_OBJ=(); for s in "${APP_SRC[@]}"; do b="$(basename "${s%.*}")"; APP_OBJ+=("$OUT/app/$b.o"); done
if stale "$OUT/Sekiro" "${APP_OBJ[@]}" "$OUT/libgame.a" "${MODS[@]}"; then
  "${CC[@]}" ${LD_OPT[@]+"${LD_OPT[@]}"} ${PGO_LD[@]+"${PGO_LD[@]}"} -o "$OUT/Sekiro" "${APP_OBJ[@]}" -L"$OUT" -lgame \
    $(printf -- '-Wl,-force_load,%s ' "${MODS[@]}") ${CXXLIB[@]+"${CXXLIB[@]}"} -Wl,-export_dynamic \
    -Wl,-rpath,@executable_path/Frameworks -Wl,-adhoc_codesign \
    -framework UIKit -framework Foundation -framework Metal -framework QuartzCore -framework AudioToolbox \
    -framework CoreAudio -framework AVFAudio -framework GameController -framework CoreHaptics -framework CoreMotion \
    -framework CoreGraphics -framework CoreFoundation -framework IOSurface
fi
ls -la "$OUT/Sekiro"

say "package"
cp -p "$UNPACKED" "$OUT/sekiro.unpacked.exe"   # rt_game.image (src/game.c), loaded from the app bundle
# DXVK's DLL files are mapped from the bundle at run time ($RT_MODULE_DIR, framework patch 0003)
EXTRA=(--resource "$OUT/sekiro.unpacked.exe" --framework "$VULKAN_DYLIB")
[ "$DXVK_NATIVE" = 1 ] || EXTRA+=(--resource "$DXVK/d3d11.dll" --resource "$DXVK/dxgi.dll")
"$PY" -I ios/windows/make_ipa.py Sekiro "$OUT/Sekiro" ios/app/Info.plist "$BUNDLE_ID" "$SDK_VERSION" "$OUT/Sekiro.ipa" "${EXTRA[@]}"
echo
echo "built $R/$OUT/Sekiro.ipa"
echo "Install it with iloader (Import IPA), copy the Sekiro folder into the app's Documents/Sekiro, open the app,"
echo "then read Documents/Sekiro-recomp.log (README.md, milestone M2)."
