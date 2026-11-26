#!/usr/bin/env bash
# DXVK 2.7.1 as native arm64 iOS code (core, DXBC, DXGI, D3D11/D3D10), the COM bridge and the generated Win64 COM
# thunks, in one static library: OUT/dxvk-native/libdxvk_native.a, for build-ipa.sh with DXVK_NATIVE=1
# (ios/native-dxvk/design.md). Run from Sekiro-Recomp/:
#   bash ios/native-dxvk/build-dxvk-native.sh OUT     (TC, SDK, JOBS, PY as in build-ipa.sh)
# The source is DXVK v2.7.1 with its submodules (cloned once into OUT/dxvk-src), dxvk-2.7.1-ios.patch applied and the
# Recomp WSI backend (wsi/) added. GLSL shaders go through the Android NDK's glslc (GLSLC=...).
set -euo pipefail
OUT="$1"
ND=ios/native-dxvk
B="$OUT/dxvk-native"
SRC="$OUT/dxvk-src"
if [ "$(uname -s)" = Darwin ]; then
  # macOS: Xcode's clang and ar, its iPhoneOS SDK; glslc from the Vulkan SDK or Homebrew (brew install shaderc), only
  # needed when the shaders' headers in OUT/dxvk-native/gen are missing
  SDK="${SDK:-$(xcrun --sdk iphoneos --show-sdk-path)}"
  CLANG="${CLANG:-$(xcrun --sdk iphoneos -f clang)}"
  CLANGXX="${CLANGXX:-$(xcrun --sdk iphoneos -f clang++)}"
  AR="${AR:-$(xcrun --sdk iphoneos -f ar)}"
  JOBS="${JOBS:-$(sysctl -n hw.ncpu)}"
  PY="${PY:-.venv-mac/bin/python}"
  GLSLC="${GLSLC:-$(command -v glslc || echo glslc)}"
else
  TC="${TC:-$HOME/.theos/toolchain/windows/iphone/bin}"
  SDK="${SDK:-$HOME/.theos/sdks/iPhoneOS26.5.sdk}"
  CLANG="${CLANG:-$TC/clang.exe}"; CLANGXX="${CLANGXX:-$TC/clang++.exe}"; AR="${AR:-$TC/llvm-ar.exe}"
  JOBS="${JOBS:-$(nproc)}"
  PY="${PY:-.venv/Scripts/python.exe}"
  GLSLC="${GLSLC:-$LOCALAPPDATA/Android/Sdk/ndk/30.0.16248370/shader-tools/windows-x86_64/glslc.exe}"
fi
die() { printf '\nerror: %s\n' "$*" >&2; exit 1; }
mkdir -p "$B/gen" "$B/obj" "$B/log" "$B/gen_com"

# ---- source ----
if [ ! -d "$SRC/.git" ]; then
  git clone --quiet --branch v2.7.1 --depth 1 --recurse-submodules --shallow-submodules https://github.com/doitsujin/dxvk.git "$SRC"
fi
[ "$(git -C "$SRC" rev-parse --short=7 HEAD)" = c3dd74b ] || die "$SRC is not DXVK v2.7.1 (c3dd74b)"
if ! git -C "$SRC" diff | cmp -s - "$ND/dxvk-2.7.1-ios.patch"; then
  echo "  applying dxvk-2.7.1-ios.patch"
  git -C "$SRC" checkout --quiet -- .
  git -C "$SRC" apply "$PWD/$ND/dxvk-2.7.1-ios.patch"   # git -C: a relative path would be taken from $SRC
fi
mkdir -p "$SRC/src/wsi/recomp"
cmp -s "$ND/wsi/wsi_platform_recomp.cpp" "$SRC/src/wsi/recomp/wsi_platform_recomp.cpp" \
  || cp "$ND/wsi/wsi_platform_recomp.cpp" "$SRC/src/wsi/recomp/wsi_platform_recomp.cpp"

# ---- flags; a change of them, of the patch or of the bridge header recompiles everything ----
INC=(-I"$B/gen" -I"$SRC/include" -I"$SRC/include/vulkan/include" -I"$SRC/include/spirv/include"
     -I"$SRC/include/native" -I"$SRC/include/native/windows" -I"$SRC/include/native/directx")
DEFS=(-DDXVK_WSI_RECOMP -DDXVK_SINGLE_IMAGE)
BASE=(-target arm64-apple-ios26.0 -mcpu=apple-m3 -isysroot "$SDK" -O2 -g0 -fno-color-diagnostics -w "${INC[@]}" "${DEFS[@]}")
STAMP="$(printf '%s\n' "${BASE[*]}" | cat - "$ND/dxvk-2.7.1-ios.patch" "$ND/wsi/wsi_platform_recomp.cpp" "$ND/bridge/com_bridge.h" \
  framework/runtime/cpu.h | sha1sum | cut -d' ' -f1)"
if [ "$(cat "$B/.stamp" 2>/dev/null)" != "$STAMP" ]; then
  rm -f "$B"/obj/*.o "$B/libdxvk_native.a"
  printf '%s' "$STAMP" > "$B/.stamp"
fi

# ---- generated headers (meson: vcs_tag, configure_file) and the GLSL shaders as SPIR-V arrays ----
printf '#pragma once\n#define DXVK_VERSION "v2.7.1-ios-native"\n' > "$B/gen/version.h.new"
cmp -s "$B/gen/version.h.new" "$B/gen/version.h" || mv "$B/gen/version.h.new" "$B/gen/version.h"; rm -f "$B/gen/version.h.new"
[ -f "$B/gen/buildenv.h" ] || printf '#pragma once\n#define DXVK_TARGET "aarch64"\n#define DXVK_COMPILER "clang"\n#define DXVK_COMPILER_VERSION "19"\n' > "$B/gen/buildenv.h"
nsh=0
for s in "$SRC"/src/dxvk/shaders/*.{frag,vert,comp,geom} "$SRC"/src/dxvk/hud/shaders/*.{frag,vert,comp} "$SRC"/src/d3d11/shaders/*.{frag,vert}; do
  [ -f "$s" ] || continue
  n="$(basename "$s")"; n="${n%.*}"
  if [ ! -f "$B/gen/$n.h" ]; then
    [ -x "$GLSLC" ] || die "no glslc at $GLSLC (the Android NDK's shader-tools; set GLSLC)"
    "$GLSLC" --target-env=vulkan1.3 -mfmt=c -I"$(dirname "$s")" -o "$B/gen/$n.inc" "$s" 2> "$B/log/shader_$n.log" || die "shader $n: $(cat "$B/log/shader_$n.log")"
    { printf '#pragma once\n#include <stdint.h>\nconst uint32_t %s[] =\n' "$n"; cat "$B/gen/$n.inc"; printf ';\n'; } > "$B/gen/$n.h"
  fi
  nsh=$((nsh + 1))
done

# ---- the translation units of DXVK's d3d11 + dxgi build (meson.build files of 2.7.1) ----
UNITS=$(
  cd "$SRC/src"
  printf 'util/%s\n' util_env.cpp util_string.cpp util_fps_limiter.cpp util_flush.cpp util_gdi.cpp util_luid.cpp \
    util_matrix.cpp util_shared_res.cpp util_sleep.cpp thread.cpp com/com_destruction_notifier.cpp com/com_guid.cpp \
    com/com_private_data.cpp config/config.cpp log/log.cpp log/log_debug.cpp sha1/sha1.c sha1/sha1_util.cpp sync/sync_recursive.cpp
  printf 'wsi/%s\n' wsi_platform.cpp recomp/wsi_platform_recomp.cpp
  printf 'spirv/%s\n' spirv_code_buffer.cpp spirv_compression.cpp spirv_module.cpp
  printf 'vulkan/%s\n' vulkan_loader.cpp vulkan_names.cpp
  ls dxvk/*.cpp dxvk/hud/*.cpp | grep -v 'dxvk_openvr\|dxvk_openxr'
  ls dxbc/*.cpp dxgi/*.cpp d3d11/*.cpp
  printf 'd3d10/%s\n' d3d10_blend.cpp d3d10_buffer.cpp d3d10_depth_stencil.cpp d3d10_device.cpp d3d10_input_layout.cpp \
    d3d10_multithread.cpp d3d10_query.cpp d3d10_rasterizer.cpp d3d10_sampler.cpp d3d10_texture.cpp d3d10_util.cpp \
    d3d10_view_dsv.cpp d3d10_view_rtv.cpp d3d10_view_srv.cpp
)

# ---- the COM thunks, generated from DXVK's MinGW headers ----
"$PY" -I "$ND/scripts/gen_com.py" "$SRC/include/native/directx" "$B/gen_com.new" > "$B/log/gen_com.txt"
for f in com_thunks.cpp com_ifaces.h; do
  cmp -s "$B/gen_com.new/$f" "$B/gen_com/$f" || cp "$B/gen_com.new/$f" "$B/gen_com/$f"
done
rm -rf "$B/gen_com.new"

# ---- compile: a list of "kind source object include-dir" lines, run in parallel ----
LIST="$B/units.txt"; : > "$LIST"
for u in $UNITS; do
  t="${u%%/*}"; [ "$t" = d3d10 ] && t=d3d11   # meson's implicit include directory: the library's source directory
  o="$B/obj/${u//\//_}.o"; s="$SRC/src/$u"
  if [ ! -f "$o" ] || [ "$s" -nt "$o" ]; then printf '%s %s %s %s\n' "${u##*.}" "$s" "$o" "$SRC/src/$t" >> "$LIST"; fi
done
for u in "$ND/bridge/com_bridge.cpp" "$B/gen_com/com_thunks.cpp"; do
  o="$B/obj/bridge_$(basename "${u%.*}").o"
  if [ ! -f "$o" ] || [ "$u" -nt "$o" ] || [ "$ND/bridge/com_bridge.h" -nt "$o" ]; then
    printf 'bridge %s %s %s\n' "$u" "$o" "$ND/bridge" >> "$LIST"
  fi
done
echo "  DXVK native: $(wc -l < "$LIST") of $(($(printf '%s\n' $UNITS | wc -l) + 2)) units to compile, $nsh shaders"
export CLANG CLANGXX
BASE_STR="$(printf '%q ' "${BASE[@]}")"; export BASE_STR
BRIDGE_INC="$(printf '%q ' -I"$B/gen_com" -Iframework/runtime)"; export BRIDGE_INC
compile_unit() {
  eval "BASE=($BASE_STR)"; eval "BINC=($BRIDGE_INC)"
  kind="$1" s="$2" o="$3" dir="$4"; l="${o%.o}.log"; l="${l/\/obj\//\/log\/}"
  case "$kind" in
    c) "$CLANG" "${BASE[@]}" -I"$dir" -std=c11 -c "$s" -o "$o" > "$l" 2>&1 ;;
    bridge) "$CLANGXX" "${BASE[@]}" "${BINC[@]}" -I"$dir" -std=c++17 -c "$s" -o "$o" > "$l" 2>&1 ;;
    *) "$CLANGXX" "${BASE[@]}" -I"$dir" -std=c++17 -c "$s" -o "$o" > "$l" 2>&1 ;;
  esac
  r=$?; [ $r -eq 0 ] || { echo "FAILED $s"; head -30 "$l"; }
  return $r
}
export -f compile_unit
if [ -s "$LIST" ]; then
  xargs -P "$JOBS" -L 1 "$BASH" -c 'compile_unit "$@"' _ < "$LIST" || die "DXVK native: compile errors (logs in $B/log)"
fi

# ---- archive ----
OBJS=("$B"/obj/*.o)
newest=0; for o in "${OBJS[@]}"; do [ "$o" -nt "$B/libdxvk_native.a" ] && newest=1; done
if [ ! -f "$B/libdxvk_native.a" ] || [ $newest = 1 ]; then
  rm -f "$B/libdxvk_native.a"; "$AR" rcs "$B/libdxvk_native.a" "${OBJS[@]}"
fi
echo "  $B/libdxvk_native.a ($(du -k "$B/libdxvk_native.a" | cut -f1) KB, ${#OBJS[@]} objects)"
