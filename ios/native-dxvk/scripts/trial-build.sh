#!/usr/bin/env bash
# Trial compile of DXVK 2.7.1 "native" (d3d11 + dxgi + core) for arm64-apple-ios with the TheosWin toolchain.
# Feasibility evidence only: compiles every translation unit to an object file and records the errors.
#   trial-build.sh <dxvk source dir> <build dir> [extra clang flags...]
set -uo pipefail
SRC="$1"; OUT="$2"; shift 2
EXTRA=("$@")
TC="${TC:-$HOME/.theos/toolchain/windows/iphone/bin}"
SDK="${SDK:-$HOME/.theos/sdks/iPhoneOS26.5.sdk}"
GLSLC="${GLSLC:-$LOCALAPPDATA/Android/Sdk/ndk/30.0.16248370/shader-tools/windows-x86_64/glslc.exe}"   # the Android NDK's glslc
JOBS="${JOBS:-$(nproc)}"
mkdir -p "$OUT/gen" "$OUT/obj" "$OUT/log"

# generated headers (meson: vcs_tag, configure_file)
printf '#pragma once\n#define DXVK_VERSION "v2.7.1-ios-trial"\n' > "$OUT/gen/version.h"
printf '#pragma once\n#define DXVK_TARGET "aarch64"\n#define DXVK_COMPILER "clang"\n#define DXVK_COMPILER_VERSION "19"\n' > "$OUT/gen/buildenv.h"

# GLSL -> SPIR-V headers (meson uses glslangValidator --vn NAME; glslc -mfmt=c gives the initializer list)
shaders=$(ls "$SRC"/src/dxvk/shaders/*.{frag,vert,comp,geom} "$SRC"/src/dxvk/hud/shaders/*.{frag,vert,comp} "$SRC"/src/d3d11/shaders/*.{frag,vert} 2>/dev/null)
nsh=0; nshfail=0
for s in $shaders; do
  n=$(basename "$s"); n="${n%.*}"
  if [ ! -f "$OUT/gen/$n.h" ]; then
    if "$GLSLC" --target-env=vulkan1.3 -mfmt=c -I"$(dirname "$s")" -o "$OUT/gen/$n.inc" "$s" 2> "$OUT/log/shader_$n.log"; then
      { printf '#pragma once\n#include <stdint.h>\nconst uint32_t %s[] =\n' "$n"; cat "$OUT/gen/$n.inc"; printf ';\n'; } > "$OUT/gen/$n.h"
    else nshfail=$((nshfail+1)); fi
  fi
  nsh=$((nsh+1))
done
echo "shaders: $nsh, failed: $nshfail"

# translation units of the d3d11 + dxgi build (from the meson.build files of DXVK 2.7.1)
cd "$SRC/src"
UNITS=$(
  printf 'util/%s\n' util_env.cpp util_string.cpp util_fps_limiter.cpp util_flush.cpp util_gdi.cpp util_luid.cpp \
    util_matrix.cpp util_shared_res.cpp util_sleep.cpp thread.cpp com/com_destruction_notifier.cpp com/com_guid.cpp \
    com/com_private_data.cpp config/config.cpp log/log.cpp log/log_debug.cpp sha1/sha1.c sha1/sha1_util.cpp sync/sync_recursive.cpp
  printf 'wsi/%s\n' wsi_platform.cpp ${WSI_EXTRA:-}
  printf 'spirv/%s\n' spirv_code_buffer.cpp spirv_compression.cpp spirv_module.cpp
  printf 'vulkan/%s\n' vulkan_loader.cpp vulkan_names.cpp
  ls dxvk/*.cpp dxvk/hud/*.cpp | grep -v 'dxvk_openvr\|dxvk_openxr'
  ls dxbc/*.cpp dxgi/*.cpp d3d11/*.cpp
  printf 'd3d10/%s\n' d3d10_blend.cpp d3d10_buffer.cpp d3d10_depth_stencil.cpp d3d10_device.cpp d3d10_input_layout.cpp \
    d3d10_multithread.cpp d3d10_query.cpp d3d10_rasterizer.cpp d3d10_sampler.cpp d3d10_texture.cpp d3d10_util.cpp \
    d3d10_view_dsv.cpp d3d10_view_rtv.cpp d3d10_view_srv.cpp
)
INC=(-I"$OUT/gen" -I"$SRC/include" -I"$SRC/include/vulkan/include" -I"$SRC/include/spirv/include"
     -I"$SRC/include/native" -I"$SRC/include/native/windows" -I"$SRC/include/native/directx")
WARN=(-Wall -Wextra -Wimplicit-fallthrough -Wno-missing-field-initializers -Wno-unused-parameter -Wno-misleading-indentation
      -Wno-cast-function-type -Wno-unused-private-field -Wno-microsoft-exception-spec -Wno-extern-c-compat
      -Wno-unused-const-variable -Wno-missing-braces)
BASE=(-target arm64-apple-ios26.0 -mcpu=apple-m3 -isysroot "$SDK" -O2 -g0 -fno-color-diagnostics "${WARN[@]}" "${INC[@]}" ${EXTRA[@]+"${EXTRA[@]}"})
export TC OUT
compile_one() {
  u="$1"; o="$OUT/obj/${u//\//_}.o"; l="$OUT/log/${u//\//_}.log"
  t="${u%%/*}"; [ "$t" = d3d10 ] && t=d3d11
  BASE+=(-I"$t")   # meson's implicit include directory: the source directory of the target (library)
  if [ "${u##*.}" = c ]; then "$TC/clang.exe" "${BASE[@]}" -std=c11 -c "$u" -o "$o" > "$l" 2>&1
  else "$TC/clang++.exe" "${BASE[@]}" -std=c++17 -c "$u" -o "$o" > "$l" 2>&1; fi
  echo "$? $u"
}
export -f compile_one
BASE_STR=$(printf '%q ' "${BASE[@]}")
export BASE_STR
compile_wrap() { eval "BASE=($BASE_STR)"; compile_one "$1"; }
export -f compile_wrap
printf '%s\n' $UNITS | xargs -P "$JOBS" -I{} bash -c 'compile_wrap "$@"' _ {} > "$OUT/results.txt"
ok=$(grep -c '^0 ' "$OUT/results.txt"); bad=$(grep -vc '^0 ' "$OUT/results.txt")
echo "units: $(printf '%s\n' $UNITS | wc -l), ok: $ok, failed: $bad"
grep -v '^0 ' "$OUT/results.txt" | sort -k2
