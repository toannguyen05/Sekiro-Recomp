"""Runs framework/tools/recomp64.py on Windows, with the same arguments and output.

recomp64.py translates in a pool of forked workers that inherit the translator state built by main(): the Translator
(function discovery) and the --native/--patches/--probes tables. Windows has no fork, so the workers here are spawned
and each rebuilds that state from the same command line before translating (about 10 s for DOOMx64vk.exe). The
framework stays unmodified.

    python -X utf8 ios/windows/recomp_win.py <recomp64.py arguments>
"""
import contextlib, io, os, sys, multiprocessing as mp

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "framework", "tools"))
import recomp64 as R
from capstone import x86 as _X86

# Translator fix (applied here, the framework stays unmodified; worth sending upstream): FuncGen.gen() collects
# branch-target labels from Capstone's "jump" group, but Capstone 5 puts loop/loope/loopne in "branch_relative"
# only, so a loop back-edge became a goto to a label that was never emitted (in sekiro.exe: OpenSSL's rdrand
# retry loop and its AES table-prefetch loop; DOOM has none). Their targets are added before generation. This
# runs at import, so the spawned workers (which re-import this module) get it too.
_gen = R.FuncGen.gen
def _gen_with_loop_labels(self):
    for i in self.ins:
        if i.mnemonic in ("loop", "loope", "loopne") and i.operands and i.operands[0].type == _X86.X86_OP_IMM \
                and i.operands[0].imm in self.addrs:
            self.labels.add(i.operands[0].imm)
    return _gen(self)
R.FuncGen.gen = _gen_with_loop_labels

# Translator fix 2: discover() takes a branch target as a function start only when it is a .pdata start or outside
# every .pdata range, which holds for compiled code. Hand-written assembly (OpenSSL) also jumps or calls into the
# middle of another function: in sekiro.exe bn_mul_mont's "jne .Lmul4x_enter" into bn_mul4x_mont (RSA, used at
# startup) ran into "call to untranslated code". Every call/jump target that lies inside another function's .pdata
# range becomes an extra entry, translated from there to the end of that range. The existing functions keep their
# regions, so nothing they translate changes.
import bisect as _bisect, capstone as _cs
_discover = R.Translator.discover
def _discover_with_inner_entries(self):
    _discover(self)
    pe = self.pe
    covered = sorted((s, e) for s, (e, u) in pe.pdata.items())
    cov_lo = [s for s, e in covered]
    def cover(a):
        k = _bisect.bisect_right(cov_lo, a) - 1
        return covered[k] if k >= 0 and covered[k][0] <= a < covered[k][1] else None
    lite = _cs.Cs(_cs.CS_ARCH_X86, _cs.CS_MODE_64)
    code = pe.read_code()
    extra = {}
    for f in self.funcs:
        own = self.regions[f]
        for lo, hi in own:
            for (a, sz, mn, opst) in lite.disasm_lite(code[lo - pe.text_lo:hi - pe.text_lo], lo):
                if not (opst.startswith("0x") and (mn == "call" or mn[0] == "j")): continue
                t = int(opst, 16)
                if t in self.funcs_set or t in extra or any(l <= t < h for l, h in own): continue
                cv = cover(t)
                if cv and pe.is_code(t): extra[t] = cv[1]
    for t, end in extra.items():
        self.regions[t] = [(t, end)]
    self.funcs = sorted(set(self.funcs) | set(extra))
    self.funcs_set = set(self.funcs)
    print("inner entries (branch targets inside another function): %d" % len(extra))
R.Translator.discover = _discover_with_inner_entries


def _arg(argv, flag):
    return argv[argv.index(flag) + 1] if flag in argv else None


def _load_tables(argv):
    """main()'s parsing of the --patches, --probes and --native files, into the module's tables."""
    if _arg(argv, "--patches"):
        for line in open(_arg(argv, "--patches")):
            line = line.split("#")[0].strip()
            if line: a, code = line.split(None, 1); R.PATCHES[int(a, 16)] = code
    if _arg(argv, "--probes"):
        for line in open(_arg(argv, "--probes")):
            line = line.strip()
            if line and not line.startswith("#"): a, code = line.split(None, 1); R.PROBES.setdefault(int(a, 16), []).append(code)
    if _arg(argv, "--native"):
        for line in open(_arg(argv, "--native")):
            line = line.split("#")[0].split()
            if line: R.NATIVE[int(line[0], 16)] = line[1]


def _init_worker(argv):
    """What a forked worker would have inherited from main()."""
    sys.argv = argv
    R.ABI_TRIM = "--no-abi-trim" not in argv
    _load_tables(argv)
    rebase = int(_arg(argv, "--rebase"), 16) if _arg(argv, "--rebase") else None
    with contextlib.redirect_stdout(io.StringIO()):   # discovery prints its summary; main() already did
        R.TR = R.Translator(argv[1], rebase)
    R.TR.funcs_set = set(R.TR.funcs)
    R.TR.funcs = R.TR.funcs_set


class _SpawnContext:
    """Stands in for mp.get_context("fork") inside recomp64.main()."""
    def Pool(self, jobs):
        jobs = int(os.environ.get("RECOMP_JOBS", "0")) or jobs
        return mp.get_context("spawn").Pool(jobs, initializer=_init_worker, initargs=(list(sys.argv),))


class _MP:
    def get_context(self, method):
        return _SpawnContext()


if __name__ == "__main__":
    if not sys.flags.utf8_mode:
        sys.exit("recomp_win.py: run with python -X utf8 (the generated sources are written as UTF-8)")
    sys.argv = [os.path.abspath(__file__)] + sys.argv[1:]
    R.mp = _MP()
    R.main()
