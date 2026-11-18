# Applies the iOS portability edits found by the trial compile to a copy of DXVK 2.7.1 (argv[1]).
# Each edit is (file, old, new); an edit whose 'new' text is already present is skipped.
import sys, pathlib

root = pathlib.Path(sys.argv[1])
EDITS = [
    # Apple defines neither __unix__ nor __linux__: dlopen-based LoadLibrary/GetProcAddress shims
    ("src/util/util_win32_compat.h", "#if defined(__unix__)\n", "#if defined(__unix__) || defined(__APPLE__)\n"),
    # libc++ does not pull <cstddef> in transitively here
    ("src/util/util_math.h", "#include <cmath>\n", "#include <cmath>\n#include <cstddef>\n"),
    # executable path and thread names on Darwin
    ("src/util/util_env.cpp", "#elif defined(__FreeBSD__)\n#include <sys/sysctl.h>",
     "#elif defined(__APPLE__)\n#include <mach-o/dyld.h>\n#include <pthread.h>\n#include <limits.h>\n#elif defined(__FreeBSD__)\n#include <sys/sysctl.h>"),
    ("src/util/util_env.cpp", "#elif defined(__FreeBSD__)\n    int mib[4]",
     "#elif defined(__APPLE__)\n    char exePath[PATH_MAX] = {};\n    uint32_t size = PATH_MAX;\n"
     "    if (_NSGetExecutablePath(exePath, &size) != 0)\n      return \"\";\n    return std::string(exePath);\n"
     "#elif defined(__FreeBSD__)\n    int mib[4]"),
    ("src/util/util_env.cpp", "    ::pthread_setname_np(pthread_self(), posixName.data());\n",
     "#ifdef __APPLE__\n    ::pthread_setname_np(posixName.data());\n#else\n    ::pthread_setname_np(pthread_self(), posixName.data());\n#endif\n"),
]
extra = sys.argv[2:]   # optional: additional edit files (python literal lists of tuples)
for e in extra:
    EDITS += eval(pathlib.Path(e).read_text(encoding="utf-8"))

for f, old, new in EDITS:
    p = root / f
    t = p.read_text(encoding="utf-8").replace("\r\n", "\n")
    if new in t:
        print("already:", f); continue
    if old not in t:
        print("NOT FOUND:", f, repr(old[:60])); continue
    p.write_text(t.replace(old, new, 1), encoding="utf-8", newline="\n")
    print("patched:", f)
