# Prototype generator of Win64 -> native COM thunks for DXVK native (D3D11 + DXGI), from the widl-generated MinGW
# headers in DXVK's include/native/directx (their C vtable structs list every Win64 slot in order).
#   python -I gen_com.py <dxvk>/include/native/directx <out dir>
# Output: com_thunks.cpp (one thunk per unique method, one guest vtable per interface, IID table) and a report.
import sys, os, re, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import com_parse

D, OUT = sys.argv[1], sys.argv[2]
os.makedirs(OUT, exist_ok=True)
HEADERS = ["d3dcommon.h", "dxgi.h", "dxgi1_2.h", "dxgi1_3.h", "dxgi1_4.h", "dxgi1_5.h", "dxgi1_6.h",
           "d3d11.h", "d3d11_1.h", "d3d11_2.h", "d3d11_3.h", "d3d11_4.h", "d3d10.h"]
ifaces, order = com_parse.parse([os.path.join(D, h) for h in HEADERS])

def wanted(n):
    if re.search(r"Video|Crypto|Authenticated|Decoder|DecodeSwapChain|OutputDuplication|SwapChainMedia|FactoryMedia", n): return False
    if n.startswith("ID3D10"): return n == "ID3D10Multithread"
    return n == "IUnknown" or n.startswith(("ID3D11", "IDXGI", "ID3DUserDefinedAnnotation", "ID3DDestructionNotifier",
                                            "ID3DDeviceContextState", "ID3D10Blob"))
sel = [n for n in order if wanted(n)]
if "IUnknown" not in ifaces:   # unknwn.h is outside directx/: the three IUnknown slots come first in every Vtbl
    ifaces["IUnknown"] = {"name": "IUnknown", "slots": ifaces["IDXGIObject"]["slots"][:3], "base": None, "uuid": None}
    sel.insert(0, "IUnknown")
isel = {n: i for i, n in enumerate(sel)}

# Array parameters: the D3D headers of DXVK carry no SAL annotations (_In_reads_(NumViews)), so the length of
# every interface-pointer array is given here (method regex, parameter, count expression over the other parameters).
ARRAYS = [
    (r"^(VS|HS|DS|GS|PS|CS)(Set|Get)ConstantBuffers1?$", "ppConstantBuffers", "NumBuffers"),
    (r"^(VS|HS|DS|GS|PS|CS)(Set|Get)ShaderResources$", "ppShaderResourceViews", "NumViews"),
    (r"^(VS|HS|DS|GS|PS|CS)(Set|Get)Samplers$", "ppSamplers", "NumSamplers"),
    (r"^(VS|HS|DS|GS|PS|CS)SetShader$", "ppClassInstances", "NumClassInstances"),
    (r"^(VS|HS|DS|GS|PS|CS)GetShader$", "ppClassInstances", "(pNumClassInstances ? *pNumClassInstances : 0u)"),
    (r"^IA(Set|Get)VertexBuffers$", "ppVertexBuffers", "NumBuffers"),
    (r"^OM(Set|Get)RenderTargets$", "ppRenderTargetViews", "NumViews"),
    (r"^OM(Set|Get)RenderTargetsAndUnorderedAccessViews$", "ppRenderTargetViews", "(NumRTVs == D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL ? 0u : NumRTVs)"),
    (r"^OM(Set|Get)RenderTargetsAndUnorderedAccessViews$", "ppUnorderedAccessViews", "(NumUAVs == D3D11_KEEP_UNORDERED_ACCESS_VIEWS ? 0u : NumUAVs)"),
    (r"^CS(Set|Get)UnorderedAccessViews$", "ppUnorderedAccessViews", "NumUAVs"),
    (r"^SO(Set|Get)Targets$", "ppSOTargets", "NumBuffers"),
    (r"^QueryResourceResidency$", "resources", "resource_count"),     # (MinGW took some names from Wine's IDL)
    (r"^(Offer|Reclaim)Resources$", "ppResources", "NumResources"),
    (r"^(Offer|Reclaim)Resources1$", "resources", "resource_count"),
    (r"^ResizeBuffers1$", "present_queue", "buffer_count"),
]
CAP = 128   # D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT: the largest array any of these takes
WCHAR_STRUCTS = {"DXGI_ADAPTER_DESC", "DXGI_ADAPTER_DESC1", "DXGI_ADAPTER_DESC2", "DXGI_ADAPTER_DESC3", "DXGI_OUTPUT_DESC", "DXGI_OUTPUT_DESC1"}
UNSUPPORTED = {("ID3DDestructionNotifier", "RegisterDestructionCallback")}   # guest callback: needs a guest-call trampoline
INT64_TYPES = {"UINT64", "SIZE_T", "INT64", "ULONGLONG", "LONGLONG", "UINT_PTR", "ULONG_PTR"}

def base_of(t): return re.sub(r"\bconst\b|\*|\[[^\]]*\]", "", t).strip()
def stars(t): return t.count("*") + (1 if "[" in t else 0)
def is_iface(b): return b in ifaces or b == "IUnknown"
def ctype(t):   # parameter type as a C++ cast target (array params decay to pointers)
    if "[" in t: return re.sub(r"\s*\[[^\]]*\]", "", t) + " *"
    return t

report = collections.Counter(); manual = []
def gen_thunk(decl, s):
    name = s["name"]; params = s["params"]
    fn = "t_%s_%s" % (decl, name)
    L = ["static void %s(CPU *c) {" % fn, "  CB_FIRST(\"%s::%s\");" % (decl, name), "  auto *self = cb::self<%s>(c);" % decl]
    if (decl, name) in UNSUPPORTED:
        manual.append("%s::%s" % (decl, name)); report["unsupported"] += 1
        return fn, ["static void %s(CPU *c) { cb::unsupported(c, \"%s::%s\"); }" % (fn, decl, name)]
    pnames = [p[1] for p in params]
    pre, args, post = [], [], []
    has_iid = next((p[1] for p in params if p[0] in ("REFIID",)), None)
    for i, (t, pn) in enumerate(params):
        pos = i + 1
        b, k = base_of(t), stars(t)
        src = "cb::a(c, %d)" % pos
        arr = next((cnt for rx, par, cnt in ARRAYS if par == pn and re.match(rx, name)), None)
        if k == 0 and b == "FLOAT":
            pre.append("  FLOAT %s = cb::f(c, %d);" % (pn, pos)); report["float"] += 1
        elif k == 0 and b in ("REFIID", "REFGUID"):
            pre.append("  const GUID &%s = *reinterpret_cast<const GUID *>(%s);" % (pn, src))
        elif k == 0 and b in ("LPCWSTR",) or (b == "WCHAR" and "const" in t and k == 1):
            pre.append("  cb::WStr %s(%s);   // UTF-16 -> wchar_t" % (pn, src)); args.append(pn + ".get()"); report["wstr"] += 1; continue
        elif k == 0 and b == "LUID":
            pre.append("  LUID %s; { uint64_t v = %s; std::memcpy(&%s, &v, 8); }   // 8-byte struct by value" % (pn, src, pn)); report["luid_byval"] += 1
        elif k == 0 and b in ("HWND", "HANDLE", "HMONITOR", "HDC", "HMODULE"):
            pre.append("  %s %s = reinterpret_cast<%s>(%s);" % (b, pn, b, src)); report["handle"] += 1
        elif k == 0:
            cast = "uint64_t" if b in INT64_TYPES else "uint32_t"
            pre.append("  %s %s = (%s)(%s)%s;" % (t, pn, t, cast, src))
        elif k == 1 and is_iface(b):
            if b == "IUnknown" and "const" in t and name == "SetPrivateDataInterface":
                pre.append("  const IUnknown *%s = cb::in_unknown(%s);   // ours, or a proxy for a guest object" % (pn, src)); report["guest_iunknown"] += 1
            else:
                pre.append("  %s *%s = cb::in<%s>(%s);" % (b, pn, b, src)); report["iface_in"] += 1
        elif k == 2 and is_iface(b) and re.search(r"\*\s*const\s*\*", t):
            assert arr, "no count for %s::%s %s" % (decl, name, pn)
            pre.append("  %s *a_%s[%d]; %s *const *%s = cb::in_array<%s>(%s, %s, a_%s, %d);" % (b, pn, CAP, b, pn, b, src, arr, pn, CAP))
            report["iface_array_in"] += 1
        elif k == 2 and is_iface(b) and b not in isel:
            manual.append("%s::%s (returns %s)" % (decl, name, b)); report["unsupported"] += 1
            return fn, ["static void %s(CPU *c) { cb::unsupported(c, \"%s::%s\"); }" % (fn, decl, name)]
        elif k == 2 and is_iface(b):
            if arr:
                pre.append("  uint64_t g_%s = %s; %s *o_%s[%d] = {};" % (pn, src, b, pn, CAP))
                args.append("g_%s ? o_%s : nullptr" % (pn, pn))
                post.append("  if (g_%s) cb::out_array(g_%s, reinterpret_cast<IUnknown *const *>(o_%s), %s, cb::IF_%s);" % (pn, pn, pn, arr, b))
                report["iface_out_array"] += 1
            else:
                pre.append("  uint64_t g_%s = %s; %s *o_%s = nullptr;" % (pn, src, b, pn))
                args.append("g_%s ? &o_%s : nullptr" % (pn, pn))
                post.append("  if (g_%s) cb::st64(g_%s, cb::out(o_%s, cb::IF_%s));" % (pn, pn, pn, b))
                report["iface_out"] += 1
            continue
        elif k == 2 and b == "void" and has_iid:
            pre.append("  uint64_t g_%s = %s; void *o_%s = nullptr;" % (pn, src, pn))
            args.append("g_%s ? &o_%s : nullptr" % (pn, pn))
            post.append("  if (g_%s) cb::st64(g_%s, cb::out_iid(o_%s, %s, &r));" % (pn, pn, pn, has_iid))
            report["out_iid"] += 1
            continue
        elif k == 1 and b in WCHAR_STRUCTS:
            pre.append("  uint64_t g_%s = %s; %s n_%s = {};" % (pn, src, b, pn))
            args.append("g_%s ? &n_%s : nullptr" % (pn, pn))
            post.append("  if (g_%s && SUCCEEDED(r)) cb::to_guest(g_%s, n_%s);   // WCHAR[] is 4 bytes per unit natively" % (pn, pn, pn))
            report["wchar_struct"] += 1
            continue
        else:   # data pointer: identity-mapped guest memory, identical layout (all other D3D11/DXGI structs)
            pre.append("  %s %s = (%s)(uintptr_t)%s;" % (ctype(t), pn, ctype(t), src)); report["data_ptr"] += 1
        args.append(pn)
    ret = s["ret"]
    call = "self->%s(%s)" % (name, ", ".join(args))
    if ret == "void":
        body = ["  %s;" % call]
        if post: body += post
    else:
        needs_r = any("&r" in x or "(r)" in x for x in post)
        body = ["  %s r = %s;" % (ret, call)] + post
        if ret == "FLOAT": body.append("  c->xmm[0].f[0] = r;")
        elif ret in INT64_TYPES or ret in ("HANDLE", "LPVOID", "void *", "HWND") or "*" in ret: body.append("  c->rax = (uint64_t)(uintptr_t)r;")
        else: body.append("  c->rax = (uint32_t)r;")
    if len(params) + 1 > 4: report["stack_args"] += 1
    pre = [x for x in pre if " a_" not in x] + [x for x in pre if " a_" in x]
    L += pre + ["  CB_TRY"] + body + ["  CB_CATCH(%s)" % ("0" if ret == "void" else "1")] + ["}"]
    return fn, L

out = ['// GENERATED by gen_com.py from DXVK 2.7.1 include/native/directx (MinGW/widl headers): do not edit.',
       '#include "com_bridge.h"', '']
thunk_of = {}
for n in sel:
    for s in ifaces[n]["slots"]:
        key = (s["decl"], s["name"])
        if key in thunk_of: continue
        decl = s["decl"] if s["decl"] in ifaces or s["decl"] == "IUnknown" else n
        fn, L = gen_thunk(decl, s)
        thunk_of[key] = fn
        out += L + [""]
# guest vtables: one per interface, every slot the Win64 order of the C vtable struct
out.append("namespace cb {")
out.append("  const IfaceInfo g_ifaces[IF_COUNT] = {")
for n in sel:
    I = ifaces[n]
    out.append("    { \"%s\", %d, %s, {%s} }," % (n, len(I["slots"]), "IF_%s" % I["base"] if I.get("base") in isel else "IF_NONE",
               ", ".join(thunk_of[(s["decl"], s["name"])] for s in I["slots"])))
out.append("  };")
out.append("  const GUID g_iids[IF_COUNT] = {")
for n in sel:
    out.append("    __uuidof(%s)," % n)
out.append("  };")
out.append("}")
open(os.path.join(OUT, "com_thunks.cpp"), "w", newline="\n").write("\n".join(out) + "\n")
maxslots = max(len(ifaces[n]["slots"]) for n in sel)
hdr = ["// GENERATED by gen_com.py: interface indices", "#pragma once", "namespace cb {", "  enum Iface : int { IF_NONE = -1,"]
hdr += ["    IF_%s," % n for n in sel] + ["    IF_COUNT };", "  constexpr int MAX_SLOTS = %d;" % maxslots, "}"]
open(os.path.join(OUT, "com_ifaces.h"), "w", newline="\n").write("\n".join(hdr) + "\n")
print("interfaces: %d, unique thunks: %d, vtable slots: %d, largest vtable: %d slots" % (len(sel), len(thunk_of), sum(len(ifaces[n]["slots"]) for n in sel), maxslots))
print("generated:", dict(report))
print("manual:", manual)
