# Which D3D11/DXGI/D3D10 interface IIDs appear in a PE file (the game exe): the interfaces it names in
# QueryInterface/GetBuffer/CreateDXGIFactory calls. IIDs from __CRT_UUID_DECL in DXVK's MinGW headers.
#   python -I iid_scan.py <directx dir> <exe> [more files...]
import sys, re, struct, pathlib
D = pathlib.Path(sys.argv[1])
iids = {}
for h in sorted(D.glob("*.h")):
    t = h.read_text(encoding="utf-8", errors="replace")
    for m in re.finditer(r"__CRT_UUID_DECL\((\w+),\s*([^)]*)\)", t):
        parts = [int(x.strip(), 0) for x in m.group(2).split(",")]
        if len(parts) != 11: continue
        b = struct.pack("<IHH8B", *parts)
        iids[b] = m.group(1)
iids[struct.pack("<IHH8B", 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46)] = "IUnknown"
for f in sys.argv[2:]:
    data = pathlib.Path(f).read_bytes()
    found = {}
    for b, n in iids.items():
        k = data.count(b)
        if k: found[n] = k
    print("%s: %d of %d known IIDs present" % (pathlib.Path(f).name, len(found), len(iids)))
    for n in sorted(found): print("  %s (x%d)" % (n, found[n]))
