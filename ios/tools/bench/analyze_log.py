#!/usr/bin/env python3
"""Summarizes benchmark logs (Documents/Sekiro-recomp.log pulled by ios/windows/device-log.sh) and compares them.

    python3 ios/tools/bench/analyze_log.py LOG [LOG...] [--from S] [--to S] [--md]

Reads the lines ios/runtime/perf_ios.c writes every 5 s ([fps], [ft] with SEKIRO_BENCH=1, [cpu], [power], [sync]) and
boot_ios.m's [perf] (thermal state, speed probes). The window is --from/--to seconds (the t= of the lines, seconds
since the app started); by default it starts 20 s after the frame rate first reached 20 fps (the end of loading) and
runs to the end of the log. With several logs the first is the reference: each other column has its change in %.
A change is only a result when it is larger than the spread of two runs of the same build (an A/A pair).
"""
import re, statistics, sys

NUM = r"(-?[\d.]+)"


def parse(path):
    d = {"ft": [], "fps": [], "cpu": [], "power": [], "sync": [], "syncg": [], "perf": [], "ab": ""}
    last_t = 0.0
    for line in open(path, errors="replace"):
        m = re.search(r"\bt=" + NUM, line)
        t = float(m.group(1)) if m else None
        if t is not None: last_t = t
        if line.startswith("[bench] A/B launch"):
            d["ab"] = line.split(":", 1)[1].strip()
        elif line.startswith("[ft] "):
            vals = line.split()[2:]
            d["ft"].append((t, [int(v) / 10.0 for v in vals if v.isdigit()]))
        elif line.startswith("[fps] "):
            m = re.match(r"\[fps\] " + NUM + r" fps, avg " + NUM + r" ms, worst " + NUM + " ms", line)
            if m:
                rec = {"t": t if t is not None else last_t, "fps": float(m.group(1)), "worst": float(m.group(3))}
                m2 = re.search(r"p50 " + NUM + " p95 " + NUM + " p99 " + NUM + r" ms, 1% low " + NUM, line)
                if m2: rec.update(p50=float(m2.group(1)), p95=float(m2.group(2)), p99=float(m2.group(3)), low1=float(m2.group(4)))
                d["fps"].append(rec)
        elif line.startswith("[cpu] "):
            m = re.match(r"\[cpu\] t=" + NUM + " frames " + NUM + r" \(" + NUM + r"/s\) (ms/frame|ms/window):(.*)\| total " + NUM, line)
            if m:
                groups = dict((g, float(v)) for g, v in re.findall(r" ([\w/.-]+) " + NUM + r"(?:\(\d+\))?", m.group(5)))
                d["cpu"].append({"t": float(m.group(1)), "frames": float(m.group(2)), "fps": float(m.group(3)),
                                 "per_frame": m.group(4) == "ms/frame", "groups": groups, "total": float(m.group(6))})
        elif line.startswith("[power] ") and "proc_pid_rusage" not in line:
            m = re.match(r"\[power\] t=" + NUM + r" (per frame|per window): " + NUM + r"M instr \(P " + NUM + r"%\), " + NUM
                         + r"M cycles \(P " + NUM + r"%\), IPC " + NUM + r" \| energy " + NUM + r" mJ \(P " + NUM + r"%\) = " + NUM
                         + r" W \| cpu " + NUM + r" ms \(P-cores " + NUM + r"%\)", line)
            if m:
                v = [float(x) for x in m.groups()[2:]]
                d["power"].append({"t": float(m.group(1)), "per_frame": m.group(2) == "per frame", "instr": v[0], "instr_p": v[1],
                                   "cycles": v[2], "cycles_p": v[3], "ipc": v[4], "mj": v[5], "mj_p": v[6], "watts": v[7],
                                   "cpu_ms": v[8], "pcore_pct": v[9]})
        elif line.startswith("[sync] ") and "per second:" in line:
            rec = {"t": t}
            for key, pat in (("cs_slow", r"cs slow " + NUM), ("cs_park_ms", r"parked " + NUM + " for " + NUM),
                             ("hmu", r"handle mutex contended " + NUM), ("hmu_ms", r"handle mutex contended " + NUM + r" \(" + NUM),
                             ("waits", r"\| waits " + NUM), ("lockfree", r"lock-free " + NUM), ("hmu_contended", r"handle mutex contended " + NUM), ("polls", r"failed polls " + NUM), ("blocked", r"blocked " + NUM + " for"),
                             ("woken", r"threads woken " + NUM), ("yield", r"SwitchToThread " + NUM), ("sleep0", r"Sleep\(0\) " + NUM)):
                m = re.search(pat, line)
                if m: rec[key] = float(m.group(m.lastindex))
            d["sync"].append(rec)
        elif line.startswith("[sync] ") and "{" in line:
            rec = {"t": t}
            for g, body in re.findall(r" ([\w]+)\{([^}]*)\}", line):
                m = re.search(r"waits " + NUM + " blocked " + NUM + r" ms, polls " + NUM + r" \| cs " + NUM + " parked " + NUM
                              + r" ms \| mutex " + NUM + r" ms \| srw " + NUM + r" ms cv " + NUM + r" ms \| sleep0 " + NUM
                              + r" sleepN " + NUM + r" ms yield " + NUM, body)
                if m: rec[g] = [float(x) for x in m.groups()]
            d["syncg"].append(rec)
        elif line.startswith("[perf] ") and "thermal=" in line:
            m = re.search(r"thermal=(\d)", line); p = re.search(r"probe cpu=" + NUM, line)
            d["perf"].append({"t": last_t, "thermal": int(m.group(1)), "probe": float(p.group(1)) if p else None})
    return d


def window(d, lo, hi):
    if lo is None:
        steady = [c["t"] for c in d["cpu"] if c["fps"] >= 20]
        lo = steady[0] + 20 if steady else 0
    if hi is None: hi = float("inf")
    pick = lambda xs: [x for x in xs if x.get("t") is not None and lo <= x["t"] <= hi]
    w = {k: pick(v) for k, v in d.items() if k not in ("ft", "ab")}
    w["ab"] = d["ab"]
    w["ft"] = [v for t, vals in d["ft"] if t is not None and lo <= t <= hi for v in vals]
    w["lo"], w["hi"] = lo, hi
    return w


def pct(xs, q):
    if not xs: return None
    s = sorted(xs); return s[min(len(s) - 1, int(len(s) * q))]


def summarize(w):
    r = {}
    ft = w["ft"]
    if ft:
        r["frames"] = len(ft); r["fps"] = 1000 * len(ft) / sum(ft)
        r["p50 ms"], r["p95 ms"], r["p99 ms"] = pct(ft, .5), pct(ft, .95), pct(ft, .99)
        worst = sorted(ft)[-max(1, len(ft) // 100):]
        r["1% low fps"] = 1000 / statistics.mean(worst)
        worst01 = sorted(ft)[-max(1, len(ft) // 1000):]
        r["0.1% low fps"] = 1000 / statistics.mean(worst01)
        r[">25 ms frames"] = sum(1 for x in ft if x > 25); r[">50 ms frames"] = sum(1 for x in ft if x > 50)
    elif w["fps"]:
        r["fps"] = statistics.mean(x["fps"] for x in w["fps"])
        for k, n in (("p95", "p95 ms"), ("p99", "p99 ms"), ("low1", "1% low fps")):
            vals = [x[k] for x in w["fps"] if k in x]
            if vals: r[n + " (window mean)"] = statistics.mean(vals)
    cpu = [c for c in w["cpu"] if c["per_frame"]]
    if cpu:
        fr = sum(c["frames"] for c in cpu)
        groups = sorted({g for c in cpu for g in c["groups"]})
        for g in groups:
            r["cpu " + g + " ms/f"] = sum(c["groups"].get(g, 0) * c["frames"] for c in cpu) / fr
        r["cpu total ms/f"] = sum(c["total"] * c["frames"] for c in cpu) / fr
    pw = [p for p in w["power"] if p["per_frame"]]
    if pw:
        for k, n in (("instr", "instr M/f"), ("cycles", "cycles M/f"), ("ipc", "IPC"), ("mj", "energy mJ/f"),
                     ("watts", "power W"), ("pcore_pct", "P-core time %"), ("instr_p", "P-core instr %")):
            r[n] = statistics.mean(p[k] for p in pw)
    if w["sync"]:
        for k in ("cs_slow", "cs_park_ms", "hmu", "hmu_ms", "waits", "lockfree", "polls", "blocked", "woken", "yield", "sleep0"):
            vals = [s[k] for s in w["sync"] if k in s]
            if vals: r["sync " + k + "/s"] = statistics.mean(vals)
    mains = [s["main"] for s in w["syncg"] if "main" in s]
    if mains:
        r["main blocked in waits ms/f"] = statistics.mean(m[1] for m in mains)
        r["main parked in cs ms/f"] = statistics.mean(m[4] for m in mains)
        r["main hmu wait ms/f"] = statistics.mean(m[5] for m in mains)
    if w["perf"]:
        r["thermal max"] = max(p["thermal"] for p in w["perf"])
        pr = [p["probe"] for p in w["perf"] if p["probe"]]
        if pr: r["cpu probe ms (clock)"] = statistics.mean(pr)
    return r


def main(argv):
    md = "--md" in argv
    lo = float(argv[argv.index("--from") + 1]) if "--from" in argv else None
    hi = float(argv[argv.index("--to") + 1]) if "--to" in argv else None
    skip = {argv.index(f) + 1 for f in ("--from", "--to") if f in argv}
    logs = [a for i, a in enumerate(argv) if not a.startswith("--") and i not in skip]
    if not logs: sys.exit(__doc__)
    res, wins = [], []
    for p in logs:
        w = window(parse(p), lo, hi); wins.append(w); res.append(summarize(w))
    keys = []
    for r in res:
        for k in r:
            if k not in keys: keys.append(k)
    names = [p.rsplit("/", 1)[-1] for p in logs]
    rows = [["metric"] + names]
    rows.append(["window (s)"] + ["%.0f-%s" % (w["lo"], "end" if w["hi"] == float("inf") else "%.0f" % w["hi"]) for w in wins])
    if any(w["ab"] for w in wins): rows.append(["A/B side"] + [w["ab"] or "-" for w in wins])
    for k in keys:
        row = [k]
        base = res[0].get(k)
        for i, r in enumerate(res):
            v = r.get(k)
            if v is None: row.append("-"); continue
            s = ("%.0f" % v) if isinstance(v, int) or abs(v) >= 1000 else ("%.2f" % v)
            if i and isinstance(base, (int, float)) and base and isinstance(v, (int, float)):
                s += " (%+.1f%%)" % (100.0 * (v - base) / abs(base))
            row.append(s)
        rows.append(row)
    if md:
        print("| " + " | ".join(rows[0]) + " |"); print("|" + "---|" * len(rows[0]))
        for row in rows[1:]: print("| " + " | ".join(row) + " |")
    else:
        widths = [max(len(r[i]) for r in rows) for i in range(len(rows[0]))]
        for row in rows: print("  ".join(c.ljust(widths[i]) for i, c in enumerate(row)))


if __name__ == "__main__":
    main(sys.argv[1:])
