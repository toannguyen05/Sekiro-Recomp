# Maps DXVK's COM methods to their addresses in the translated DLL (for decoding a call histogram of today's build).
# MinGW GCC uses the Itanium C++ ABI: a class's primary vtable is [offset-to-top = 0][&typeinfo][slot 0][slot 1]...,
# its typeinfo is [vptr][&"N4dxvk..E"][...], and the COM interface's slots come first, in declaration order.
#   python -I vtable_map.py <dll> <rebased base hex> <directx dir> CLASS=LEAF_INTERFACE ...
import sys, os, struct, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import com_parse

dll, rebase, hdrdir = sys.argv[1], int(sys.argv[2], 16), sys.argv[3]
pairs = [a.split("=") for a in sys.argv[4:]]
b = open(dll, "rb").read()
pe = struct.unpack_from("<I", b, 0x3C)[0]
nsec = struct.unpack_from("<H", b, pe + 6)[0]; optsz = struct.unpack_from("<H", b, pe + 20)[0]
base = struct.unpack_from("<Q", b, pe + 24 + 24)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + optsz + 40 * i
    name = b[o:o + 8].rstrip(b"\0").decode(); vs, va, rs, ro = struct.unpack_from("<IIII", b, o + 8)
    secs.append((name, va, vs, ro, rs))
def off2va(off):
    for n, va, vs, ro, rs in secs:
        if ro <= off < ro + rs: return base + va + (off - ro)
def va2off(v):
    r = v - base
    for n, va, vs, ro, rs in secs:
        if va <= r < va + rs: return ro + (r - va)
qwords = {}
for n, va, vs, ro, rs in secs:
    if n in (".rdata", ".data"):
        for o in range(ro, ro + rs - 7, 8):
            qwords.setdefault(struct.unpack_from("<Q", b, o)[0], []).append(o)
ifaces, _ = com_parse.parse([os.path.join(hdrdir, h) for h in ("d3dcommon.h", "dxgi.h", "dxgi1_2.h", "dxgi1_3.h", "dxgi1_4.h",
    "dxgi1_5.h", "dxgi1_6.h", "d3d11.h", "d3d11_1.h", "d3d11_2.h", "d3d11_3.h", "d3d11_4.h")])
for cls, leaf in pairs:
    mangled = ("N4dxvk%d%sE" % (len(cls), cls)).encode() + b"\0"
    so = b.find(mangled)
    if so < 0: print(cls, "no RTTI name"); continue
    name_va = off2va(so)
    found = False
    for ti_ref in qwords.get(name_va, []):        # typeinfo + 8 holds &name
        ti_va = off2va(ti_ref - 8)
        for vt_ref in qwords.get(ti_va, []):      # vtable + 8 holds &typeinfo
            if struct.unpack_from("<q", b, vt_ref - 8)[0] != 0: continue   # primary vtable: offset-to-top 0
            slots = ifaces[leaf]["slots"]
            addrs = [struct.unpack_from("<Q", b, vt_ref + 8 + 8 * k)[0] for k in range(len(slots))]
            print("%s (primary vtable at 0x%x, %d %s slots)" % (cls, off2va(vt_ref + 8) - base + rebase, len(slots), leaf))
            for k, (s, a) in enumerate(zip(slots, addrs)):
                print("  %3d %-28s %-34s F_%x" % (k, s["decl"], s["name"], a - base + rebase))
            found = True; break
        if found: break
    if not found: print(cls, "vtable not found")
