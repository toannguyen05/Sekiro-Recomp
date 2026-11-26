#!/usr/bin/env python3
"""Splits benchmark runs into the phase on performance cores and the phase after iOS lowers the CPU power, and compares
the runs phase by phase.

    python3 ios/tools/bench/phases.py LOG [LOG...] [--md]

In a run (Continue, untouched) the game first runs on the P-cores at ~4-5 W of CPU for about a minute, then iOS moves
it to the E-cores at ~1 W (CPU_BOTTLENECKS.md). The in-game start is the first [cpu] window with more than 30 ms of CPU
per frame at 20 fps or more with the GXWorker threads at work (over 5 ms per frame: not the title screen
or loading); the drop is the first later window under 1.6 W followed by another. The P phase is from
5 s after the start to 5 s before the drop, the E phase from 5 s after the drop to 10 s before the end (the closing).
"""
import re, statistics, sys

NUM = r"(-?[\d.]+)"


def parse(path):
    rows = {}   # t (rounded) -> facts of that 5 s window
    ft, label = [], ""
    for line in open(path, errors="replace"):
        m = re.search(r"\bt=" + NUM, line)
        t = round(float(m.group(1))) if m else None
        if line.startswith("[bench] A/B launch"):
            label = line.split(":", 2)[-1].strip()
        elif line.startswith("[cpu] ") and t is not None:
            m = re.match(r"\[cpu\] t=[\d.]+ frames " + NUM + r" \(" + NUM + r"/s\) ms/(frame|window):(.*)\| total " + NUM, line)
            if m and m.group(3) == "frame":
                g = dict((a, float(b)) for a, b in re.findall(r" ([\w/.-]+) " + NUM + r"(?:\(\d+\))?", m.group(4)))
                rows.setdefault(t, {}).update(fps=float(m.group(2)), main=g.get("main", 0), gxw=g.get("GXWorker", 0),
                                              fd4=g.get("FD4JobWorker", 0), cs=g.get("dxvk-cs", 0), total=float(m.group(5)))
        elif line.startswith("[power] ") and t is not None and "per frame" in line:
            m = re.search(r"per frame: " + NUM + r"M instr \(P " + NUM + r"%\).*?energy " + NUM + r" mJ.*?= " + NUM
                          + r" W.*?runnable " + NUM + " ms", line)
            if m:
                rows.setdefault(t, {}).update(instr=float(m.group(1)), pinstr=float(m.group(2)), mj=float(m.group(3)),
                                              watts=float(m.group(4)), runnable=float(m.group(5)))
        elif line.startswith("[sync] ") and "per second" in line and t is not None:
            d = {}
            for k, pat in (("cs_slow", r"cs slow " + NUM), ("waits", r"\| waits " + NUM), ("sleep0", r"Sleep\(0\) " + NUM),
                           ("naps", r"naps " + NUM)):
                mm = re.search(pat, line)
                if mm: d[k] = float(mm.group(1))
            rows.setdefault(t, {}).update(d)
        elif line.startswith("[ft] ") and t is not None:
            ft.append((t, [int(v) / 10.0 for v in line.split()[2:] if v.isdigit()]))
    return label, rows, ft


def phases(rows):
    ts = sorted(t for t in rows if "total" in rows[t] and "watts" in rows[t])
    # in the game: the GXWorker threads at work (the title screen and the loading have none)
    start = next((t for t in ts if rows[t]["total"] > 30 and rows[t]["fps"] >= 20 and rows[t].get("gxw", 0) > 5), None)
    if start is None: return None
    drop = None
    later = [t for t in ts if t > start + 10]
    for a, b in zip(later, later[1:]):
        if rows[a]["watts"] < 1.6 and rows[b]["watts"] < 1.6: drop = a; break
    end = ts[-1]
    return start, drop, end


def summary(rows, ft, lo, hi):
    sel = [rows[t] for t in sorted(rows) if lo <= t <= hi and "total" in rows[t]]
    if not sel: return {}
    mean = lambda k: statistics.mean(r[k] for r in sel if k in r) if any(k in r for r in sel) else None
    out = {k: mean(k) for k in ("fps", "main", "gxw", "fd4", "cs", "total", "instr", "pinstr", "mj", "watts", "runnable",
                                "cs_slow", "waits", "sleep0", "naps")}
    frames = [v for t, vals in ft if lo <= t <= hi for v in vals]
    if frames:
        s = sorted(frames)
        out["p50"] = s[len(s) // 2]; out["p99"] = s[min(len(s) - 1, len(s) * 99 // 100)]
        k = max(1, len(s) // 100); out["low1"] = 1000 / statistics.mean(s[-k:])
        out["fps_ft"] = 1000 * len(s) / sum(s)
    out["secs"] = hi - lo
    return out


KEYS = [("secs", "duration s", "%.0f"), ("fps_ft", "fps", "%.1f"), ("p50", "p50 ms", "%.1f"), ("p99", "p99 ms", "%.1f"),
        ("low1", "1% low fps", "%.1f"), ("main", "main ms/f", "%.1f"), ("gxw", "GXWorker ms/f", "%.1f"),
        ("fd4", "FD4JobWorker ms/f", "%.1f"), ("cs", "dxvk-cs ms/f", "%.1f"), ("total", "CPU total ms/f", "%.1f"),
        ("instr", "instr M/f", "%.0f"), ("mj", "energy mJ/f", "%.1f"), ("watts", "CPU W", "%.2f"),
        ("pinstr", "P-core instr %", "%.0f"), ("runnable", "runnable ms/f", "%.0f"), ("sleep0", "Sleep(0) /s", "%.0f"),
        ("naps", "naps /s", "%.0f"), ("cs_slow", "cs contended /s", "%.0f"), ("waits", "waits /s", "%.0f")]


def main(argv):
    md = "--md" in argv
    logs = [a for a in argv if not a.startswith("--")]
    if not logs: sys.exit(__doc__)
    cols = []
    for p in logs:
        label, rows, ft = parse(p)
        ph = phases(rows)
        name = p.rsplit("/", 1)[-1] + (" [" + label + "]" if label else "")
        if not ph: cols.append((name, "no game phase", {}, {})); continue
        start, drop, end = ph
        P = summary(rows, ft, start + 5, (drop - 5) if drop else end - 10)
        E = summary(rows, ft, drop + 5, end - 10) if drop else {}
        cols.append((name, "start %ds, drop %s" % (start, ("%ds (+%ds)" % (drop, drop - start)) if drop else "none"), P, E))
    for phase in ("P", "E"):
        print(("\n## " if md else "\n== ") + ("on P-cores (before the drop)" if phase == "P" else "after the drop (E-cores)"))
        hdr = ["metric"] + [c[0] for c in cols]
        rows_out = [hdr, ["phases"] + [c[1] for c in cols]]
        for k, name, fmt in KEYS:
            vals = [(c[2] if phase == "P" else c[3]).get(k) for c in cols]
            if all(v is None for v in vals): continue
            rows_out.append([name] + ["-" if v is None else fmt % v for v in vals])
        if md:
            print("| " + " | ".join(rows_out[0]) + " |"); print("|" + "---|" * len(hdr))
            for r in rows_out[1:]: print("| " + " | ".join(r) + " |")
        else:
            w = [max(len(r[i]) for r in rows_out) for i in range(len(hdr))]
            for r in rows_out: print("  ".join(c.ljust(w[i]) for i, c in enumerate(r)))


if __name__ == "__main__":
    main(sys.argv[1:])
