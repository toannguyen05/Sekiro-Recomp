# Parser for the widl-generated MinGW D3D/DXGI headers that DXVK native ships (include/native/directx).
# Each interface has a C vtable struct (typedef struct XVtbl { ... } XVtbl;) listing every slot in Win64 order,
# inherited ones included, with section comments naming the declaring interface. IIDs come from
# DEFINE_GUID(IID_X, ...) / __CRT_UUID_DECL(X, ...), bases from the C++ declaration (X : public Base).
import re, pathlib

VTBL = re.compile(r"typedef struct (\w+)Vtbl\s*\{\s*BEGIN_INTERFACE(.*?)END_INTERFACE\s*\}\s*\1Vtbl;", re.S)
SECTION = re.compile(r"/\*\*\*\s*(\w+) methods\s*\*\*\*/")
METHOD = re.compile(r"([\w\s\*]+?)\s*\(\s*STDMETHODCALLTYPE\s*\*\s*(\w+)\s*\)\s*\((.*?)\)\s*;", re.S)
UUID = re.compile(r"__CRT_UUID_DECL\((\w+),\s*([^)]*)\)")
BASE = re.compile(r"(?:MIDL_INTERFACE\(\"[0-9a-fA-F-]+\"\)|interface|struct)\s+(\w+)\s*:\s*public\s+(\w+)")

def split_params(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "([": depth += 1
        if ch in ")]": depth -= 1
        if ch == "," and depth == 0:
            out.append(cur); cur = ""
        else:
            cur += ch
    if cur.strip(): out.append(cur)
    return [" ".join(p.split()) for p in out]

def parse_param(p):
    # "const D3D11_BUFFER_DESC *pDesc", "ID3D11Buffer *const *ppBuffers", "const FLOAT ColorRGBA[4]", "REFIID riid"
    m = re.match(r"(.*?)(\w+)\s*(\[[^\]]*\])?$", p)
    typ, name, arr = m.group(1).strip(), m.group(2), m.group(3)
    if arr: typ += " " + arr   # array parameter = pointer
    return typ, name

def parse(headers):
    ifaces, order, uuids, bases = {}, [], {}, {}
    for h in headers:
        t = pathlib.Path(h).read_text(encoding="utf-8", errors="replace")
        for m in UUID.finditer(t):
            uuids[m.group(1)] = m.group(2)
        for m in BASE.finditer(t):
            bases.setdefault(m.group(1), m.group(2))
        for m in VTBL.finditer(t):
            name, body = m.group(1), m.group(2)
            if name in ifaces: continue
            slots, decl = [], name
            pos = 0
            # walk sections and methods in order
            tokens = sorted([(s.start(), "S", s) for s in SECTION.finditer(body)] + [(x.start(), "M", x) for x in METHOD.finditer(body)], key=lambda z: z[0])
            for _, kind, x in tokens:
                if kind == "S":
                    decl = x.group(1); continue
                ret, mname, params = " ".join(x.group(1).split()), x.group(2), split_params(x.group(3))
                ps = [parse_param(p) for p in params]
                assert ps and ps[0][1] == "This", (name, mname, params)
                slots.append({"name": mname, "ret": ret, "params": ps[1:], "decl": decl})
            ifaces[name] = {"name": name, "slots": slots, "header": pathlib.Path(h).name}
            order.append(name)
    for n in ifaces:
        ifaces[n]["base"] = bases.get(n)
        ifaces[n]["uuid"] = uuids.get(n)
    return ifaces, order
