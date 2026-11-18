# Interface/method statistics for the D3D11 + DXGI COM boundary, and a classification of every parameter by how
# a Win64 -> native thunk has to marshal it.   python -I com_stats.py <dxvk>/include/native/directx
import sys, os, re, collections, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import com_parse

D = sys.argv[1]
HEADERS = ["d3dcommon.h", "dxgi.h", "dxgi1_2.h", "dxgi1_3.h", "dxgi1_4.h", "dxgi1_5.h", "dxgi1_6.h",
           "d3d11.h", "d3d11_1.h", "d3d11_2.h", "d3d11_3.h", "d3d11_4.h", "d3d10.h", "d3d11sdklayers.h"]
ifaces, order = com_parse.parse([os.path.join(D, h) for h in HEADERS])

VIDEO = re.compile(r"Video|Crypto|Authenticated|Decoder")
def wanted(n):
    if n.startswith("ID3D10") and n not in ("ID3D10Multithread",): return False
    if VIDEO.search(n): return False
    if n in ("ID3D11Debug", "ID3D11InfoQueue", "ID3D11SwitchToRef", "ID3D11TracingDevice", "ID3D11RefTrackingOptions",
             "ID3D11RefDefaultTrackingOptions"): return False
    return n.startswith(("ID3D11", "IDXGI", "ID3D10Multithread", "ID3DUserDefinedAnnotation", "ID3DDestructionNotifier", "ID3D10Blob"))
sel = [n for n in order if wanted(n)]

ENUM_PREFIX = ("D3D11_", "DXGI_", "D3D_", "D3D10_")
SCALAR = {"UINT", "INT", "BOOL", "UINT8", "UINT16", "UINT64", "SIZE_T", "DWORD", "LONG", "ULONG", "HRESULT", "UINT32", "INT64", "LUID", "WINBOOL"}
WCHAR_STRUCTS = {"DXGI_ADAPTER_DESC", "DXGI_ADAPTER_DESC1", "DXGI_ADAPTER_DESC2", "DXGI_ADAPTER_DESC3", "DXGI_OUTPUT_DESC", "DXGI_OUTPUT_DESC1"}
def is_iface(t):
    b = t.replace("const", "").replace("*", "").strip()
    return b in ifaces or b in ("IUnknown",)
def classify(typ, name, params, i):
    t = typ.replace("  ", " ")
    stars = t.count("*") + (1 if "[" in t else 0)
    base = re.sub(r"\bconst\b|\*|\[[^\]]*\]", "", t).strip()
    if stars == 0:
        if base == "FLOAT": return "float"
        if base in ("HWND", "HANDLE", "HMONITOR", "HDC", "HMODULE"): return "handle"
        if base in ("REFIID", "REFGUID"): return "guid_ref"
        if base in SCALAR or base.startswith(ENUM_PREFIX) or base.endswith("_FLAGS"): return "int"
        if base in ("PFN_DESTRUCTION_CALLBACK",): return "callback"
        if base in ("LPCWSTR",): return "wstr_in"
        if base in ("LPCSTR",): return "str_in"
        if base in ("LPSTR",): return "str_out"
        return "byvalue:" + base
    if base == "void":
        if stars == 2: return "void_out_iid" if any(p[0] in ("REFIID",) for p in params) else "void_pp"
        return "data_ptr"
    if is_iface(t):
        if stars == 1: return "iface_in"
        if "*const*" in t.replace(" ", ""): return "iface_array_in"
        if stars == 2:
            # out parameter: single (ppX) or array (getters with a count)
            return "iface_out_array" if any(re.match(r"Num|NumViews|NumBuffers|NumSamplers|NumRTVs|NumUAVs", p[1]) for p in params) and re.search(r"Get", "") is None else "iface_out"
    if base in WCHAR_STRUCTS: return "wchar_struct"
    if base == "WCHAR": return "wchar_buf"
    if base in ("HANDLE", "HWND", "HMONITOR"): return "handle_ptr"
    return "data_ptr"

stats = collections.Counter(); slots_total = 0; unique = {}
special = collections.defaultdict(list)
for n in sel:
    I = ifaces[n]
    slots_total += len(I["slots"])
    for s in I["slots"]:
        key = (s["decl"], s["name"])
        if key in unique: continue
        cls = []
        for i, (t, pn) in enumerate(s["params"]):
            c = classify(t, pn, s["params"], i)
            cls.append(c)
            stats[c] += 1
        s["cls"] = cls
        unique[key] = s
        nargs = len(s["params"]) + 1
        if nargs > 4: stats["methods_with_stack_args"] += 1
        if "float" in cls: stats["methods_with_float_args"] += 1
        if s["ret"] == "FLOAT": stats["methods_returning_float"] += 1
        for c in cls:
            if c in ("wchar_struct", "wchar_buf", "wstr_in", "callback", "handle", "handle_ptr", "void_pp") or c.startswith("byvalue"):
                special[c].append("%s::%s" % key)

print("interfaces selected: %d (of %d parsed)" % (len(sel), len(order)))
print("vtable slots in selected interfaces (inherited included): %d" % slots_total)
print("unique methods (declaring interface, name): %d" % len(unique))
decl_count = collections.Counter(k[0] for k in unique)
print("by declaring interface:", ", ".join("%s %d" % (k, v) for k, v in sorted(decl_count.items(), key=lambda kv: -kv[1])))
print("parameter classes:", dict(stats))
for c, l in special.items():
    print("special %s (%d): %s" % (c, len(l), ", ".join(sorted(set(l)))))
maxargs = max(len(s["params"]) + 1 for s in unique.values())
print("max args incl. this:", maxargs, [ "%s::%s" % k for k, s in unique.items() if len(s["params"]) + 1 == maxargs])
print("interfaces:", " ".join(sel))
json.dump({"sel": sel, "ifaces": {n: ifaces[n] for n in sel}}, open(sys.argv[2], "w") if len(sys.argv) > 2 else open(os.devnull, "w"), indent=1)
