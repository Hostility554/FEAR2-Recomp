"""Summarise a Switch 2 fear2.log: FPS by load, hitches, saves, suspends,
clock changes and Quick Settings issue markers.

Usage: python analyze_fear2_log.py path/to/fear2.log [more logs...]
"""
import re
import sys

PERF = re.compile(
    r"\[rt\s+([\d.]+)\] perf: frame=(\d+) fps=([\d.]+).*?draws=([\d.]+).*?"
    r"pre-draw-ms=([\d.]+) draw-to-present-ms=([\d.]+).*?cpu-mode=(\d) mixed=(\d)")
STAMP = re.compile(r"\[rt\s+([\d.]+)\]")


def mean(rows, i):
    return sum(r[i] for r in rows) / len(rows) if rows else 0.0


def band(rows, name):
    if not rows:
        print(f"  {name:<24} none")
        return
    print(f"  {name:<24} n={len(rows):<4} fps={mean(rows, 2):6.2f} draws={mean(rows, 3):6.0f} "
          f"pre-draw={mean(rows, 4):6.2f} ms draw={mean(rows, 5):6.2f} ms")


def analyse(path):
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    print(f"== {path} ({len(lines)} lines)")
    for l in lines[:12]:
        if "build:" in l or "CPU clock" in l:
            print("  " + l.strip())
    perf = []
    for l in lines:
        m = PERF.search(l)
        if m:
            perf.append(tuple(float(x) for x in m.groups()))
    clean = [r for r in perf if not r[7]]
    if perf:
        print(f"  span {perf[0][0]:.0f}-{perf[-1][0]:.0f} s, {len(perf)} windows "
              f"({len(perf) - len(clean)} mixed-mode excluded)")
    band([r for r in clean if r[3] >= 200], "gameplay (>=200 draws)")
    band([r for r in clean if 500 <= r[3] < 1000], "mid (500-999 draws)")
    band([r for r in clean if r[3] >= 1000], "heavy (>=1000 draws)")
    for mode in sorted({int(r[6]) for r in clean}):
        band([r for r in clean if r[3] >= 200 and int(r[6]) == mode], f"cpu-mode {mode} gameplay")

    def grep(key):
        return [l for l in lines if key in l]

    hitches = grep("hitch: frame=")
    big = [l for l in hitches if float(re.search(r"total=([\d.]+)", l).group(1)) >= 250]
    saves = grep("save-stages:")
    print(f"  hitches {len(hitches)} (>=250 ms: {len(big)}), checkpoint saves {len(saves)}")
    for l in big:
        print("    " + l.strip()[:150])
    for key in ("suspend:", "Quick Settings CPU clock", "Quick Settings GPU clock", "GPU clock at start", "GPU clock session", "cpu-rate: frame=", "compiler threads",
                "Pipeline warm-up: compiled", "full restore fallback", "full restore totals", "commit stats", "physics: settings", "physics: step rate", "FATAL", "LoadLibraryA: failed"):
        hits = grep(key)
        if key == "cpu-rate: frame=":
            rates = [m.group(1) for m in (re.search(r" hz=(\d+)", l) for l in hits) if m]
            usual = max(set(rates), key=rates.count) if rates else ""
            hits = [l for l in hits if "reset" in l or f" hz={usual} " not in l]
        if hits:
            print(f"  {key.strip(':')}: {len(hits)}")
            for l in hits[:6 if "fallback" not in key else 24]:
                print("    " + l.strip()[:150])
    temps = [(float(STAMP.search(l).group(1)), float(m.group(1)), int(m.group(2)))
             for l in lines for m in [re.search(r"temp-c=([-\d.]+) battery=(-?\d+)%", l)] if m]
    temps = [t for t in temps if t[1] >= 0]
    if temps:
        hot = max(temps, key=lambda t: t[1])
        print(f"  temperature {temps[0][1]:.1f} -> {temps[-1][1]:.1f} C (max {hot[1]:.1f} at {hot[0]:.0f}s), "
              f"battery {temps[0][2]}% -> {temps[-1][2]}%")
    # Quick Settings CPU CLOCK TEST: each "clock-test: next window i/8 at N MHz"
    # line is followed by the perf line of the window that ran at N MHz.
    pending, last, ab = None, None, {}
    for l in lines:
        m = re.search(r"(clock|physics)-test: next window \d+/8 at (\d+) M?Hz(?: \(([\w ]+)\))?", l)
        if m:
            unit = "MHz" if m.group(1) == "clock" else "Hz"
            pending = f"{m.group(1)} {m.group(3) or ''} {m.group(2)} {unit}".replace("  ", " ")
            continue
        if ("clock-test: window" in l or "physics-test: window" in l) and "interrupted" in l:
            if last is not None and ab.get(last):
                ab[last].pop()  # that window had the panel open; it is repeated
            pending = None
            continue
        if "clock-test: done" in l or "physics-test: done" in l:
            pending = None
            continue
        p = PERF.search(l)
        if p and pending is not None:
            ab.setdefault(pending, []).append(tuple(float(x) for x in p.groups()))
            last, pending = pending, None
    # CPU MODE TEST pairs: windows with cpu-test>0, grouped by mode (0 BASE, 1 FAST).
    cpu_ab = {}
    for l in lines:
        p = PERF.search(l)
        t = re.search(r"cpu-test=(\d+)", l)
        if p and t and int(t.group(1)) > 1 and not int(p.group(8)):
            cpu_ab.setdefault("BASE" if p.group(7) == "0" else "FAST", []).append(tuple(float(x) for x in p.groups()))
    if cpu_ab:
        print("  CPU MODE TEST pairs:")
        for k in sorted(cpu_ab):
            band(cpu_ab[k], f"cpu {k}")
    autos = [l for l in lines if "auto-test: stage=" in l]
    if autos:
        print(f"  AUTO TEST: {autos[-1].strip()[autos[-1].find('auto-test'):]}")
    # Frame-interleaved experiments (on-device paired frame differences).
    res = [l for l in lines if "experiment-result:" in l]
    if res:
        print("  FRAME EXPERIMENTS (ON-OFF per adjacent frame pair; negative = ON is faster):")
        for l in res:
            m = re.search(r"experiment-result: ([\w-]+) pairs=(\d+) skipped=(\d+) on-ms=([\d.]+) off-ms=([\d.]+) "
                          r"diff-ms=([-+\d.]+) se-ms=([\d.]+) draws-on=([\d.]+) draws-off=([\d.]+)", l)
            if not m:
                continue
            name, n, skip, on, off, d, se = m.group(1), int(m.group(2)), int(m.group(3)), float(m.group(4)), float(m.group(5)), float(m.group(6)), float(m.group(7))
            verdict = "REAL" if se > 0 and abs(d) > 2 * se else "within noise"
            pct = 100 * d / off if off else 0
            print(f"    {name:13s} pairs={n:4d} (skipped {skip}) on={on:6.2f} ms off={off:6.2f} ms "
                  f"diff={d:+.3f} ms ({pct:+.1f}%) +/- {se:.3f} -> {verdict}")
    # Overlapping tests confound each other (same window pattern).
    overlap = 0
    active = False
    for l in lines:
        if re.search(r"(clock|physics)-test: next window", l):
            active = True
        elif re.search(r"(clock|physics)-test: done", l):
            active = False
        elif active:
            p = re.search(r"cpu-test=(\d+)", l)
            if p and int(p.group(1)) > 0:
                overlap += 1
    if overlap:
        print(f"  WARNING: {overlap} A/B windows also ran CPU MODE TEST - results are confounded")
    if ab:
        print("  A/B tests:")
        for mhz in sorted(ab):
            band(ab[mhz], str(mhz))
    # EXPERIMENTS (AUTO TEST stage 3): "experiment: next window i/8 NAME=on|off" precedes
    # the perf line of that window. Compare frame time at equal load: residual of each
    # window against a least-squares fit of frame ms vs draws over this run's FAST windows.
    fast = [r for r in clean if r[3] >= 500 and int(r[6]) == 1]
    if len(fast) >= 4:
        mx = sum(r[3] for r in fast) / len(fast); my = sum(1000.0 / r[2] for r in fast) / len(fast)
        sxx = sum((r[3] - mx) ** 2 for r in fast) or 1.0
        slope = sum((r[3] - mx) * (1000.0 / r[2] - my) for r in fast) / sxx
        fit = lambda d: my + slope * (d - mx)
    else:
        fit = None
    exp, pending, last = {}, None, None
    for l in lines:
        m = re.search(r"experiment: next window \d+/8 ([\w-]+)=(on|off)", l)
        if m:
            pending = (m.group(1), m.group(2)); continue
        if "experiment: window" in l and "interrupted" in l:
            if last and exp.get(last[0], {}).get(last[1]): exp[last[0]][last[1]].pop()
            pending = None; continue
        p = PERF.search(l)
        if p and pending:
            row = tuple(float(x) for x in p.groups())
            exp.setdefault(pending[0], {}).setdefault(pending[1], []).append(row)
            last, pending = pending, None
    if exp:
        print("  EXPERIMENTS (paired in the same fight; negative = ON is faster):")
        for name, sides in exp.items():
            on, off = sides.get("on", []), sides.get("off", [])
            band(on, f"exp {name} ON"); band(off, f"exp {name} OFF")
            if on and off and fit:
                ron = [1000.0 / r[2] - fit(r[3]) for r in on]; roff = [1000.0 / r[2] - fit(r[3]) for r in off]
                def mv(v):
                    m = sum(v) / len(v); var = sum((x - m) ** 2 for x in v) / max(1, len(v) - 1); return m, var / len(v)
                (m1, v1), (m0, v0) = mv(ron), mv(roff)
                d, se = m1 - m0, (v1 + v0) ** 0.5
                verdict = "REAL" if abs(d) > 2 * se else "within noise"
                print(f"    {name}: ON - OFF = {d:+.2f} ms/frame at equal load (+/- {se:.2f}, 1 s.e.) -> {verdict}")
    gpu = [int(m.group(1)) for l in lines for m in [re.search(r"gpu-mhz=(\d+)", l)] if m]
    if gpu:
        print(f"  GPU clock MHz: min {min(gpu)} max {max(gpu)} last {gpu[-1]}")
    # Heavy vs light breakdown from the cpu-window probes: which functions
    # grow when frames get slow. ms are per frame; calls are per window.
    cur, cpu_rows = None, []
    for l in lines:
        p = PERF.search(l)
        if p:
            cur = (float(p.group(3)), float(p.group(4)))
            continue
        if "cpu-window:" in l and cur:
            probes = {a: (float(b), int(n)) for a, b, n in re.findall(r"([0-9A-F]{8})=([\d.]+)/(\d+)", l)}
            cpu_rows.append((cur, probes))
            cur = None
    slow = [d for (fps, draws), d in cpu_rows if draws >= 1000 and fps < 33]
    light = [d for (fps, draws), d in cpu_rows if 300 <= draws < 700 and fps > 45]
    if slow and light:
        def avg(rows, key):
            return sum(r.get(key, (0, 0))[0] for r in rows) / len(rows)
        keys = set().union(*slow, *light)
        growth = sorted(((avg(slow, k) - avg(light, k), k) for k in keys), reverse=True)[:12]
        print(f"  slow (>=1000 draws, <33 fps, n={len(slow)}) vs light (300-699 draws, >45 fps, n={len(light)}), ms/frame:")
        for diff, k in growth:
            print(f"    {k} slow={avg(slow, k):6.2f} light={avg(light, k):6.2f} growth={diff:+.2f}")
    # Time inside generic COM/D3D methods per frame ("com:" lines follow each perf line).
    last, com = None, {"slow": [], "light": []}
    for l in lines:
        p = PERF.search(l)
        if p:
            last = (float(p.group(3)), float(p.group(4)), int(p.group(8)))
            continue
        m = re.search(r"com: frame=\d+ calls/frame=([\d.]+) ms/frame=([\d.]+)", l)
        if m and last and not last[2]:
            fps, draws = last[0], last[1]
            key = "slow" if draws >= 1000 and fps < 33 else "light" if 300 <= draws < 700 and fps > 45 else None
            if key:
                com[key].append((float(m.group(1)), float(m.group(2))))
    for key, rows in com.items():
        if rows:
            print(f"  D3D/COM calls ({key}): {sum(r[0] for r in rows)/len(rows):.0f} calls/frame, "
                  f"{sum(r[1] for r in rows)/len(rows):.2f} ms/frame (n={len(rows)})")
    # Per-target call timings (contact-sample lines): physics contacts are
    # sampled 1/64; the object-callback sites (00622D54, 00613756) time every call.
    targets = {}
    for l in grep("contact-sample:"):
        for addr, mean_us, count in re.findall(r"([0-9A-F]{8})=([\d.]+)/(\d+)", l):
            t = targets.setdefault(addr, [0.0, 0])
            t[0] += float(mean_us) * int(count)
            t[1] += int(count)
    if targets:
        top = sorted(targets.items(), key=lambda kv: kv[1][0], reverse=True)[:10]
        print("  call targets by total time (contact-sample):")
        for addr, (us, n) in top:
            print(f"    {addr} total={us/1000:8.1f} ms calls={n:7d} mean={us/max(n,1):7.2f} us")
    cuts = grep("audio-cut:")
    if cuts:
        print(f"  AUDIO CUTS (voice stopped/flushed/destroyed with audio still queued): {len(cuts)}")
        for l in cuts[:12]:
            print("    " + l.strip()[l.find("audio-cut"):][:170])
    autos = grep("marker: AUTO")
    if autos:
        kinds = {}
        for l in autos:
            m = re.search(r"marker: AUTO #\d+ (\S+)", l)
            if m:
                kinds[m.group(1)] = kinds.get(m.group(1), 0) + 1
        print(f"  AUTO MARKERS: {len(autos)} " + " ".join(f"{k}={v}" for k, v in sorted(kinds.items())))
        for l in autos[:15]:
            print("    " + l.strip()[:140])
    markers = grep("marker: ISSUE")
    if markers:
        print(f"  ISSUE MARKERS: {len(markers)}")
        for l in markers:
            t = float(STAMP.search(l).group(1))
            near = min(perf, key=lambda r: abs(r[0] - t)) if perf else None
            ctx = f" | nearest perf {near[0]:.0f}s fps={near[2]:.1f} draws={near[3]:.0f}" if near else ""
            print("    " + l.strip()[:120] + ctx)
    print(f"  last line: {lines[-1].strip()[:150] if lines else '(empty)'}")


if __name__ == "__main__":
    for p in sys.argv[1:] or ["fear2.log"]:
        analyse(p)
