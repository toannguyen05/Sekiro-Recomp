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
import re as _re
from capstone import x86 as _X86

# Translator fix (applied here, the framework stays unmodified; worth sending upstream): FuncGen.gen() collects
# branch-target labels from Capstone's "jump" group, but Capstone 5 puts loop/loope/loopne in "branch_relative"
# only, so a loop back-edge became a goto to a label that was never emitted (in sekiro.exe: OpenSSL's rdrand
# retry loop and its AES table-prefetch loop; DOOM has none). Their targets are added before generation. This
# runs at import, so the spawned workers (which re-import this module) get it too.
_gen = R.FuncGen.gen

# Translator fix 5: OpenSSL's perlasm code ("CRYPTOGAMS by <appro@openssl.org>") calls its own internal routines
# with private register conventions: _vpaes_preheat returns its constants in xmm9-xmm15, which the Win64 ABI has
# callee-saved. The register cache's ABI trim (callee-saved registers are not reloaded after a call) kept the
# caller's stale xmm9-15 and stored them back over the callee's before the next call, so vpaes AES computed wrong
# blocks: Sekiro's archive entries (AES-encrypted DCX headers) decrypted to garbage and nothing past them loaded.
# The code from the start of .text to past the last CRYPTOGAMS module, where the linker put OpenSSL's objects, is
# translated without the trim, as Bink is; everything else keeps it. Checked on the PC against FIPS-197.
def _asm_range(pe):
    if not hasattr(pe, "_asm_range"):
        code, r = pe.read_code(), None
        last = code.rfind(b"CRYPTOGAMS by <appro@openssl.org>")
        if last >= 0: r = (pe.text_lo, (pe.text_lo + last + 0x10000) & ~0xFFF)
        pe._asm_range = r
    return pe._asm_range

# Translator fix 7: setjmp/longjmp. MSVC's longjmp loads the registers saved in the jmp_buf and jumps to setjmp's
# return address (through RtlUnwindEx when the buffer records a frame), which translated code can't do: the
# translated function that called setjmp is a host frame further down. So at each call of the CRT's _setjmp the
# translation first does a host _setjmp, in that function's own frame (rt_setjmp_slot: one host jmp_buf per guest
# jmp_buf and thread); the native longjmp (N_longjmp, src/sekiro_setjmp.c) _longjmps back there, rt_setjmp_resume
# loads the guest registers from the jmp_buf with rax = the value, and the function reloads its whole register
# cache and goes on as after setjmp returned. Sekiro longjmps while loading a map and aborted in RtlUnwindEx.
# _setjmp is found by its code (vcruntime setjmp.asm); calls to a "jmp _setjmp" alias are instrumented too, the
# alias itself is not (a host _setjmp there would be in a frame that is gone at once).
_SETJMP_CODE = bytes.fromhex("488911" "48895908" "48896918" "48897120" "48897928" "4c896130" "4c896938" "4c897140" "4c897948")
def _setjmp_funcs(tr):
    if not hasattr(tr, "_setjmp"):
        pe, s = tr.pe, set()
        code = pe.read_code()
        k = code.find(_SETJMP_CODE)
        if k >= 0:
            sj = pe.text_lo + k
            s.add(sj)
            for f in getattr(tr, "funcs_set", None) or tr.funcs:
                o = f - pe.text_lo
                if 0 <= o and o + 5 <= len(code) and code[o] == 0xE9 and f + 5 + _struct.unpack_from("<i", code, o + 1)[0] == sj:
                    s.add(f)
        tr._setjmp = s
    return tr._setjmp
_DECL_G = _re.compile(r"^    uint64_t (R_\w+ = C\.\w+(?:, R_\w+ = C\.\w+)*);$", _re.M)
_DECL_X = _re.compile(r"^    XMM (X_\d+ = C\.xmm\[\d+\](?:, X_\d+ = C\.xmm\[\d+\])*);$", _re.M)
def _instrument_setjmp(self, text):
    sj = _setjmp_funcs(self.tr)
    if not sj or self.addr in sj or not any("F_%x(c);" % a in text for a in sj): return text
    reload = ""
    for m in _DECL_G.finditer(text): reload += "".join("%s; " % d for d in m.group(1).split(", "))
    for m in _DECL_X.finditer(text): reload += "".join("%s; " % d for d in m.group(1).split(", "))
    for a in sj:
        text = text.replace("F_%x(c);" % a, "if (_setjmp(rt_setjmp_slot(c))) { rt_setjmp_resume(c); %s} else F_%x(c);" % (reload, a))
    return "extern int _setjmp(int *) __attribute__((returns_twice));\nint *rt_setjmp_slot(CPU *c);\nvoid rt_setjmp_resume(CPU *c);\n" + text

def _gen_with_loop_labels(self):
    # (fix 4, below) a switch case must target a decoded instruction, or its label is never emitted and the C does
    # not compile: drop cases that are not (an over-read table entry); a jump there would reach bad_jump instead
    for a, tb in list(self.tables.items()):
        self.tables[a] = [t for t in tb if t in self.addrs]
    for i in self.ins:
        if i.mnemonic in ("loop", "loope", "loopne") and i.operands and i.operands[0].type == _X86.X86_OP_IMM \
                and i.operands[0].imm in self.addrs:
            self.labels.add(i.operands[0].imm)
    # (fix 5) no ABI trim in OpenSSL's assembly
    r, trim = _asm_range(self.pe), R.ABI_TRIM
    if trim and r and r[0] <= self.addr < r[1]: R.ABI_TRIM = False
    _CUR[0] = self   # (optimization 9) for cache_registers, which _gen calls last
    try: text = _gen(self)
    finally: R.ABI_TRIM = trim
    text = _instrument_setjmp(self, text)
    # A switch's default case is an indirect jump like any other: a target that is not one of the function's own
    # cases (GCC's cold partition, another function) is a tail jump through call_ind, not an error. bad_jump with t
    # is emitted only there (already wrapped with the register flush of a call barrier).
    return _re.sub(r"\bbad_jump\(c, t, 0x[0-9a-f]+ull\);", "call_ind(c, t);", text)
R.FuncGen.gen = _gen_with_loop_labels

# Translator fix 2: discover() takes a branch target as a function start only when it is a .pdata start or outside
# every .pdata range, which holds for compiled code. Hand-written assembly (OpenSSL) also jumps or calls into the
# middle of another function: in sekiro.exe bn_mul_mont's "jne .Lmul4x_enter" into bn_mul4x_mont (RSA, used at
# startup) ran into "call to untranslated code". Every call/jump target that lies inside another function's .pdata
# range becomes an extra entry, translated from there to the end of that range. The existing functions keep their
# regions, so nothing they translate changes.
import bisect as _bisect, capstone as _cs, struct as _struct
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
                if opst.startswith("0x") and (mn == "call" or mn[0] == "j"): t = int(opst, 16)
                elif mn == "lea": t = R.lea_target(a, sz, opst)   # a code address taken (callback, thunk)
                else: continue
                if t is None or t in self.funcs_set or t in extra or any(l <= t < h for l, h in own): continue
                cv = cover(t)
                if cv and pe.is_code(t): extra[t] = cv[1]
    # Code addresses stored in data (relocated pointers: constructor lists, vtables, callback tables). In DXVK's
    # dxgi.dll the static constructors are GCC thunks ("lea rcx, obj; jmp ctor") with no .pdata of their own,
    # inside another function's range, reached only through .ctors: DllMain hit "indirect call to unknown address".
    for slot in pe.relocs:
        try: v = _struct.unpack("<Q", pe.read(slot, 8))[0]
        except KeyError: continue
        if v in self.funcs_set or v in extra: continue
        cv = cover(v)
        if cv and pe.is_code(v): extra[v] = cv[1]
    for t, end in extra.items():
        self.regions[t] = [(t, end)]
    self.funcs = sorted(set(self.funcs) | set(extra))
    self.funcs_set = set(self.funcs)
    print("inner entries (branch targets inside another function): %d" % len(extra))
    r = _asm_range(pe)
    if r: print("OpenSSL assembly: 0x%x-0x%x translated without the ABI trim (fix 5)" % r)
R.Translator.discover = _discover_with_inner_entries

# Translator fix 3: tzcnt. The translator leaves it unsupported, since the emulated CPU has no BMI1, but tzcnt is
# encoded as `rep bsf` and compilers emit it without a CPU check: DXVK's bit::tzcnt (its inline asm handles the
# zero input itself) and GCC's __builtin_ctz (333 sites in DXVK's d3d11/dxgi). With tzcnt's own semantics, which
# give the same result as bsf for any nonzero input, every use is correct: zero gives the operand width, CF
# tells the source was zero, ZF that the result is zero.
_alu = R.FuncGen.alu
def _alu_with_tzcnt(self, i, m, ops):
    if m == "tzcnt" and len(ops) == 2:
        d, s = ops; n = d.size
        v = "(%s)%s" % ("uint64_t" if n == 8 else "uint32_t", self.rd(s))
        self.e("{ uint64_t v = %s; uint64_t r = v ? (uint64_t)__builtin_ctz%s(v) : %d; cf = v == 0; zf = r == 0; %s }"
               % (v, "ll" if n == 8 else "", n * 8, self.wr(d, "r")))
        return True
    return _alu(self, i, m, ops)
R.FuncGen.alu = _alu_with_tzcnt

# Translator fix 4: GCC's switch tables. FuncGen.jump_table() knows MSVC's (mov r32,[B+I*4+rva]; add r,B; jmp r with
# B the image base, entries RVAs). GCC (MinGW: DXVK, libstdc++) emits lea B,[rip+T]; movsxd r,[B+I*4]; add r,B;
# jmp r, entries being int32 offsets from the table T. Unrecognised, the jmp became an indirect jump to "unknown
# address" (libstdc++'s ctype<wchar_t>::_M_convert_to_wmask in DXVK's dxgi.dll aborted its DllMain). The targets
# found here become the switch cases, as for MSVC's tables.
_jump_table = R.FuncGen.jump_table
def _jump_table_with_gcc(self, seen, i):
    return _jump_table(self, seen, i) or _gcc_table(self, seen, i) or _split_msvc_table(self, seen, i)

# Translator fix 6: an MSVC switch whose dispatch became a function of its own. The case table load
# (mov r32,[B+I*4+rva]) ends one function and "add r,B ; jmp r" starts the next: a spurious function start (a
# branch target decoded from table bytes by the leaf-function scan) landed right on the add. Each part alone is no
# table to jump_table(), so the jmp went through call_ind to a case label inside the function: "indirect call to
# unknown address" and abort (Sekiro: a Scaleform string hash at 0x142056734, on the first menu). The load is
# decoded from the bytes just before the function, the table read from it, and its cases become this function's
# labels, as for any switch.
_CSD = _cs.Cs(_cs.CS_ARCH_X86, _cs.CS_MODE_64)
_CSD.detail = True
def _split_msvc_table(self, seen, i):
    X = _X86
    r = i.operands[0].reg
    prev = sorted((x for x in seen.values() if x and x.address < i.address), key=lambda x: x.address)
    if not prev or prev[0].address != self.addr: return None
    add = prev[-1]
    if add.mnemonic != "add" or len(add.operands) != 2 or add.operands[0].type != X.X86_OP_REG \
            or add.operands[1].type != X.X86_OP_REG or not self.same_gpr(add.operands[0].reg, r): return None
    for x in prev[:-1]:   # nothing else in this function sets r before the add
        if x.operands and x.operands[0].type == X.X86_OP_REG and self.same_gpr(x.operands[0].reg, r): return None
    base_reg = add.operands[1].reg
    for back in range(4, 12):
        try: raw = self.pe.read(self.addr - back, back)
        except KeyError: continue
        ins = list(_CSD.disasm(raw, self.addr - back, 1))
        if not ins or ins[0].address + ins[0].size != self.addr: continue
        ld = ins[0]; ops = ld.operands
        if ld.mnemonic not in ("mov", "movsxd") or len(ops) != 2 or ops[0].type != X.X86_OP_REG or ops[1].type != X.X86_OP_MEM:
            continue
        mm = ops[1].mem
        if not (self.same_gpr(ops[0].reg, r) and mm.base and self.same_gpr(mm.base, base_reg) and mm.index and mm.scale == 4
                and 0 < mm.disp < self.pe.size):
            continue
        ta, tbl = self.pe.base + mm.disp, []
        while len(tbl) < 2048:
            try: v = _struct.unpack("<I", self.pe.read(ta + 4 * len(tbl), 4))[0]
            except KeyError: break
            t = self.pe.base + v
            if not self.in_region(t) or self.decode(t) is None: break
            tbl.append(t)
        return tbl or None
    return None

def _gcc_table(self, seen, i):
    X = _X86
    r = i.operands[0].reg
    # (the table's lea may be hoisted out of a loop, far above the jump)
    near = sorted((x for x in seen.values() if x and i.address - 4096 <= x.address < i.address), key=lambda x: x.address)
    prev = [x for x in near if x.address >= i.address - 64]
    for k in range(len(prev) - 1, -1, -1):
        x = prev[k]; ops = x.operands
        if x.mnemonic == "movsxd" and len(ops) == 2 and ops[0].type == X.X86_OP_REG and ops[1].type == X.X86_OP_MEM:
            mm = ops[1].mem
            if not (mm.index and mm.scale == 4 and mm.base and mm.base != X.X86_REG_RIP and mm.disp == 0): return None
            table = None   # the lea that loaded the base register with the table address
            for p in reversed([y for y in near if y.address < x.address]):
                po = p.operands
                if p.mnemonic == "lea" and len(po) == 2 and po[0].type == X.X86_OP_REG and self.same_gpr(po[0].reg, mm.base) \
                        and po[1].type == X.X86_OP_MEM and po[1].mem.base == X.X86_REG_RIP and not po[1].mem.index:
                    table = p.address + p.size + po[1].mem.disp
                    break
                if po and po[0].type == X.X86_OP_REG and self.same_gpr(po[0].reg, mm.base): return None
            if table is None: return None
            known = self.table_limit(prev, k, mm.index)
            if not known:
                # the bound check is often on another register or on memory (cmp ebp,N / cmp dword [rsi+4],N, the
                # index being a copy): the nearest "cmp x, N; ja default" (jae: N entries) guarding the switch
                guard = [y for y in prev[:k] if y.address >= x.address - 48]
                for j in range(len(guard) - 1, 0, -1):
                    cj, cmpi = guard[j], guard[j - 1]
                    if cj.mnemonic in ("ja", "jae") and cmpi.mnemonic == "cmp" and len(cmpi.operands) == 2 \
                            and cmpi.operands[1].type == X.X86_OP_IMM and 0 <= cmpi.operands[1].imm < 4096:
                        known = cmpi.operands[1].imm + (1 if cj.mnemonic == "ja" else 0)
                        break
            tbl = []
            for n in range(known or 2048):
                try: v = _struct.unpack("<i", self.pe.read(table + 4 * n, 4))[0]
                except KeyError: break
                t = (table + v) & 0xFFFFFFFFFFFFFFFF
                if not self.in_region(t):
                    # a case in GCC's cold partition (another region): with the table's size known, skip it,
                    # the switch's default jumps there (see _gen_with_loop_labels); unknown, it ends the table
                    if known: continue
                    break
                # without a bound check to size the table, stop at the first entry that is not code: the next
                # table (offsets from another base) would otherwise read as targets inside this function
                if not known and self.decode(t) is None: break
                tbl.append(t)
            return tbl or None
        if ops and ops[0].type == X.X86_OP_REG and self.same_gpr(ops[0].reg, r) and x.mnemonic not in ("add", "mov", "movsxd"):
            return None
    return None
R.FuncGen.jump_table = _jump_table_with_gcc

# Translator optimization 8: frame-pointer accesses are stack accesses. gen() gives rsp-relative accesses the plain
# accessors (this thread's stack needs no x86 ordering), but MSVC addresses the locals of functions with an rbp
# frame (C++ exception state, alloca) through rbp: in sekiro.exe 14% of the ordered loads and 29% of the ordered
# stores, each an acquire load or release store behind an alignment check (LDAPR/STLR, which also keep clang from
# combining or forwarding them). A forward dataflow over the function's instructions finds where rbp holds rsp + k
# on every path: set by mov rbp,rsp or lea rbp,[rsp+k], kept across calls (callee-saved in the Win64 ABI, as the
# register cache's ABI trim already assumes; not where the trim is off), ended by anything else that writes rbp
# (pop rbp, leave, mov rbp,rcx...). There, accesses based on rbp use the stack accessors, as rsp-relative ones do.
# RT_FRAME_ORDERED=1 in the translator's environment keeps them ordered.
_FRAME_ORDERED = os.environ.get("RT_FRAME_ORDERED") == "1"
_STK_RBP = _re.compile(r"\b(rd|wr)(8|16|32|64|f|d|x)\(\(uint64_t\)\(C\.rbp\b")
_RBP_REGS = {_X86.X86_REG_RBP, _X86.X86_REG_EBP, _X86.X86_REG_BP, _X86.X86_REG_BPL}
_JUMPS_REL = ("loop", "loope", "loopne", "jrcxz", "jecxz")
def _sets_frame(i):
    ops = i.operands
    if len(ops) != 2 or ops[0].type != _X86.X86_OP_REG or ops[0].reg != _X86.X86_REG_RBP: return False
    if i.mnemonic == "mov": return ops[1].type == _X86.X86_OP_REG and ops[1].reg == _X86.X86_REG_RSP
    if i.mnemonic == "lea" and ops[1].type == _X86.X86_OP_MEM:
        m = ops[1].mem
        return m.base == _X86.X86_REG_RSP and not m.index and not m.segment
    return False
def _writes_rbp(i):
    try:
        if any(r in _RBP_REGS for r in i.regs_access()[1]): return True
    except Exception:
        return True   # no register information: assume it does
    return any(op.type == _X86.X86_OP_REG and op.reg in _RBP_REGS and (op.access & _cs.CS_AC_WRITE) for op in i.operands)
def _rbp_frame(self):
    """Addresses of the instructions before which rbp is rsp + k on every path from the function's entry."""
    idx = {x.address: k for k, x in enumerate(self.ins)}
    if self.addr not in idx: return {}
    state = [None] * len(self.ins)   # None: not reached; 1: frame; 0: anything else
    state[idx[self.addr]] = 0
    work = [idx[self.addr]]
    while work:
        k = work.pop()
        i = self.ins[k]
        if _sets_frame(i): out = 1
        elif _writes_rbp(i) or (i.mnemonic == "call" and not R.ABI_TRIM): out = 0
        else: out = state[k]
        succ = []
        if (i.group(_cs.CS_GRP_JUMP) or i.mnemonic in _JUMPS_REL) and i.operands and i.operands[0].type == _X86.X86_OP_IMM:
            t = i.operands[0].imm
            if t in idx: succ.append(idx[t])
        succ.extend(idx[t] for t in self.tables.get(i.address, ()) if t in idx)
        if not self.ends_block(i) and i.address + i.size in idx: succ.append(idx[i.address + i.size])
        for s in succ:
            new = out if state[s] is None else min(state[s], out)
            if new != state[s]:
                state[s] = new
                work.append(s)
    return {self.ins[k].address for k, s in enumerate(state) if s == 1}
_insn = R.FuncGen.insn
_MARK = "/*@I%x*/"   # starts the C of each instruction, for optimization 9 (removed again in cache_registers)
def _insn_opt(self, i):
    frame = getattr(self, "_frame", None)
    if frame is None: frame = self._frame = set() if _FRAME_ORDERED else _rbp_frame(self)
    depth = getattr(self, "_depth", 0)
    if depth == 0 and _FLOW: self.out.append(_MARK % i.address)
    n0 = len(self.out)
    self._depth = depth + 1
    try: r = _insn(self, i)
    finally: self._depth = depth
    if i.address in frame:
        for k in range(n0, len(self.out)): self.out[k] = _STK_RBP.sub(r"\1s\2((uint64_t)(C.rbp", self.out[k])
    return r
R.FuncGen.insn = _insn_opt

# Translator optimization 9: store only the registers that changed before a call. The register cache stores every
# register the function writes anywhere into the CPU struct before each call and return, so that the callee sees the
# guest state (recomp64.cache_registers). But the struct already holds a register's value at the function's entry
# and after every call (volatile registers are reloaded from it, callee-saved ones are kept by the callee: the ABI
# trim's assumption), so only the registers written since then need storing: a forward dataflow over the function's
# instructions gives, for each call and return, the registers written on some path since the last call (from the
# instruction's own C, which names every register it writes: C.<reg> = ..., PUSH/POP for rsp). A typical call stored
# 10-16 registers (and so kept them live in host registers across the function); most now store 1-4. Functions with
# --patches or --probes keep the full stores (their C is not one block per instruction). RT_FLOW_FLUSH=0 in the
# translator's environment turns it off.
_FLOW = os.environ.get("RT_FLOW_FLUSH", "1") != "0"
_CUR = [None]   # the FuncGen being generated (gen -> cache_registers; one function at a time per process)
_MARK_LINE = _re.compile(r"^/\*@I([0-9a-f]+)\*/\n?", _re.M)
_EV_W_GPR = _re.compile(r"\bC\.(%s)(?:%s|\s*(?:\+\+|--))" % ("|".join(R.GPRS), R._ASSIGN))
_EV_W_XMM = _re.compile(r"\bC\.xmm\[(\d+)\](?:\.\w+(?:\[[^\]]*\])?)?%s" % R._ASSIGN)
_EV_ADDR = _re.compile(r"&\s*C\.(?:(%s)\b|xmm\[(\d+)\])" % "|".join(R.GPRS))
_EV_RSP = _re.compile(r"\b(?:PUSH\(c, |POP\(c\))")
_EV_RET = _re.compile(r"\breturn;")
_EV_GOTO = _re.compile(r"\bgoto L_([0-9a-f]+);")
_ANNOTATED = ("F_", "I_", "call_ind")   # barriers whose stores are limited (others: cpuid, errors... store all)
_ALL_REGS = frozenset(R.GPRS) | frozenset("x%d" % k for k in range(16))
def _events(t):
    ev = [(m.start(), 0, "w", m.group(1)) for m in _EV_W_GPR.finditer(t)]
    ev += [(m.start(), 0, "w", "x" + m.group(1)) for m in _EV_W_XMM.finditer(t)]
    ev += [(m.start(), 0, "w", m.group(1) or "x" + m.group(2)) for m in _EV_ADDR.finditer(t)]
    ev += [(m.start(), 0, "w", "rsp") for m in _EV_RSP.finditer(t)]
    ev += [(m.start(), 1, "b", m) for m in R._BARRIER.finditer(t)]
    ev += [(m.start(), 1, "r", m) for m in _EV_RET.finditer(t)]
    ev.sort(key=lambda e: (e[0], e[1]))
    return ev
def _flow_annotate(g, text):
    """text with /*D:regs*/ before each call barrier and return: the registers that may differ from the CPU struct
    there. None when the function can't be analysed (the caller then stores everything, as before)."""
    parts = _MARK_LINE.split(text)   # head, addr, chunk, addr, chunk...
    head, chunks = parts[0], [(int(parts[k], 16), parts[k + 1]) for k in range(1, len(parts), 2)]
    if not chunks or R.PATCHES.keys() & g.addrs or R.PROBES.keys() & g.addrs: return None
    order = [a for a, _ in chunks]
    if len(set(order)) != len(order) or set(order) != g.addrs: return None
    pos = {a: k for k, a in enumerate(order)}
    byaddr = {i.address: i for i in g.ins}
    info = []
    for k, (a, t) in enumerate(chunks):
        i = byaddr[a]
        ev = _events(t)
        bars = [e for e in ev if e[2] == "b"]
        reset = None   # a call: after its one barrier the struct and the locals agree again
        if i.mnemonic == "call" and len(bars) == 1 and bars[0][3].group(1).startswith(_ANNOTATED): reset = bars[0][0]
        pre = {e[3] for e in ev if e[2] == "w" and (reset is None or e[0] < reset)}
        post = {e[3] for e in ev if e[2] == "w" and reset is not None and e[0] > reset}
        succ = {pos[int(x, 16)] for x in _EV_GOTO.findall(t) if int(x, 16) in pos}
        if not g.ends_block(i) and k + 1 < len(chunks): succ.add(k + 1)
        info.append((ev, reset, frozenset(pre), frozenset(post), succ))
    state = [None] * len(chunks)
    entry = pos.get(g.addr)
    if entry is None: return None
    state[entry] = frozenset()
    work = [entry]
    while work:
        k = work.pop()
        ev, reset, pre, post, succ = info[k]
        out = post if reset is not None else state[k] | pre
        for s in succ:
            new = out if state[s] is None else state[s] | out
            if new != state[s]:
                state[s] = new
                work.append(s)
    res = [head]
    for k, (a, t) in enumerate(chunks):
        ev, reset, pre, post, succ = info[k]
        cur = set(_ALL_REGS if state[k] is None else state[k])
        ins, after_bar = [], None
        for p, _, kind, v in ev:
            if kind == "w": cur.add(v)
            elif kind == "b":
                if v.group(1).startswith(_ANNOTATED): ins.append((p, set(cur)))
                if p == reset: cur = set()
                after_bar = v.end()
            else:
                # right after a barrier (a tail call, an error exit), the struct is already up to date
                ins.append((p, set() if after_bar is not None and not t[after_bar:p].strip() else set(cur)))
        o, last = [], 0
        for p, s in ins:
            o.append(t[last:p]); o.append("/*D:%s*/" % ",".join(sorted(s))); last = p
        o.append(t[last:])
        res.append("".join(o))
    return "".join(res)
_ANN_BARRIER = _re.compile(r"(?:/\*D:([\w,]*)\*/)?(" + R._BARRIER.pattern + ")")
_ANN_RETURN = _re.compile(r"(?:/\*D:([\w,]*)\*/)?\breturn;")
_cache_registers = R.cache_registers
def _cache_registers_flow(text):
    g, _CUR[0] = _CUR[0], None
    ann = _flow_annotate(g, text) if g is not None and _FLOW and "/*@I" in text else None
    if ann is None: return _cache_registers(_MARK_LINE.sub("", text))
    # recomp64.cache_registers, with the stores before an annotated barrier or return limited to its registers
    text = _re.sub(r"\bPUSH\(c, ", "PUSHL(", ann)
    text = _re.sub(r"\bPOP\(c\)", "POPL()", text)
    text = R._GPR_RE.sub(r"R_\1", text)
    text = R._XMM_RE.sub(r"X_\1", text)
    GPRS = R.GPRS
    used_g = set(_re.findall(r"\bR_(\w+)\b", text)) & set(GPRS)
    used_x = set(int(x) for x in _re.findall(r"\bX_(\d+)\b", text))
    dirty_g = set(R._GPR_W.findall(text)) & set(GPRS)
    dirty_x = set(int(x) for x in R._XMM_W.findall(text))
    if _re.search(r"\b(PUSHL\(|POPL\(\))", text):
        used_g.add("rsp"); dirty_g.add("rsp")
    if not used_g and not used_x:
        return _re.sub(r"/\*D:[\w,]*\*/", "", text)
    order_g = [r for r in GPRS if r in used_g]
    def store(a):
        s = set(a.split(",")) if a else set()
        return "".join("C.%s = R_%s; " % (r, r) for r in GPRS if r in dirty_g and r in s) \
             + "".join("C.xmm[%d] = X_%d; " % (x, x) for x in sorted(dirty_x) if "x%d" % x in s)
    flush = store(",".join(_ALL_REGS))
    reload = "".join("R_%s = C.%s; " % (r, r) for r in order_g) + "".join("X_%d = C.xmm[%d]; " % (x, x) for x in sorted(used_x))
    reload_v = "".join("R_%s = C.%s; " % (r, r) for r in order_g if r in R._VOLATILE_G) \
             + "".join("X_%d = C.xmm[%d]; " % (x, x) for x in sorted(used_x) if x in R._VOLATILE_X)
    text = _ANN_BARRIER.sub(lambda m: "{ %s%s %s}" % (flush if m.group(1) is None else store(m.group(1)), m.group(2),
                                                      reload if m.group(3) in R._FULL_RELOAD or not R.ABI_TRIM else reload_v), text)
    text = _ANN_RETURN.sub(lambda m: "{ %sreturn; }" % (flush if m.group(1) is None else store(m.group(1))), text)
    decl = ""
    if order_g: decl += "    uint64_t %s;\n" % ", ".join("R_%s = C.%s" % (r, r) for r in order_g)
    if used_x: decl += "    XMM %s;\n" % ", ".join("X_%d = C.xmm[%d]" % (x, x) for x in sorted(used_x))
    i = text.index("c->fn = ")
    j = text.index("\n", i) + 1
    text = text[:j] + decl + text[j:]
    if text.rstrip().endswith("}"):
        k = text.rstrip().rfind("}")
        text = text[:k] + "    " + flush + "\n" + text[k:]
    return text
R.cache_registers = _cache_registers_flow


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
