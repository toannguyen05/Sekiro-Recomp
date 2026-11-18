# Compares two clang -fdump-record-layouts-simple dumps (Win64 vs arm64 iOS) of the same declarations.
import sys, re
def load(p):
    recs = {}
    t = open(p, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r"Type: (?:struct|union) (.+?)\n\nLayout: <ASTRecordLayout\n\s*Size:(\d+)\n(?:\s*DataSize:\d+\n)?\s*Alignment:(\d+)\n\s*FieldOffsets: \[([^\]]*)\]>", t):
        name = re.sub(r"\(anonymous at .*?directx\\", "(anon ", m.group(1))
        recs[name] = (int(m.group(2)) // 8, int(m.group(3)) // 8, m.group(4).replace(" ", ""))
    return recs
a, b = load(sys.argv[1]), load(sys.argv[2])
common = sorted(set(a) & set(b))
diff = [n for n in common if a[n] != b[n]]
print("records compared: %d, identical: %d, different: %d" % (len(common), len(common) - len(diff), len(diff)))
for n in diff:
    print("  %-40s win64 size %4d align %d offsets [%s]\n  %-40s ios   size %4d align %d offsets [%s]" % (n, *a[n], "", *b[n]))
