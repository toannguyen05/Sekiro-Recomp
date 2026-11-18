# Emits a C translation unit that forces the layout of every struct/union typedef'd in the D3D11/DXGI headers,
# for clang -fdump-record-layouts-simple on two targets (Win64 vs arm64 iOS).   layout_tu.py <directx dir> <out.c>
import sys, re, pathlib
D = pathlib.Path(sys.argv[1])
HEADERS = ["d3dcommon.h", "dxgitype.h", "dxgiformat.h", "dxgicommon.h", "dxgi.h", "dxgi1_2.h", "dxgi1_3.h", "dxgi1_4.h",
           "dxgi1_5.h", "dxgi1_6.h", "d3d11.h", "d3d11_1.h", "d3d11_2.h", "d3d11_3.h", "d3d11_4.h"]
names = []
for h in HEADERS:
    t = (D / h).read_text(encoding="utf-8", errors="replace")
    for m in re.finditer(r"typedef\s+(?:struct|union)\s+(\w+)\s*\{", t):
        n = m.group(1)
        if n.endswith("Vtbl") or n.startswith("_") or n in names: continue
        names.append(n)
out = ['#include <windows.h>', '#include <d3d11_4.h>', '#include <dxgi1_6.h>', '']
out += ["int s_%s = sizeof(%s);" % (n, n) for n in names]
pathlib.Path(sys.argv[2]).write_text("\n".join(out) + "\n")
print(len(names), "records")
