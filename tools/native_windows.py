"""Summarize Switch perf windows. Example: python tools/native_windows.py ../Logs/fear2.log"""
import argparse
import re
from statistics import mean

def collect(lines, start):
    rows, checkpoints, hitches = [], [], []
    native, changed = True, 0.0
    for line in lines:
        timestamp = re.search(r"^\[rt\s+([\d.]+)\]", line)
        if not timestamp:
            continue
        t = float(timestamp[1])
        if "frame-gen:" in line:
            native, changed = "frame-gen: native" in line, t
        elif "checkpoint:" in line and "bytes=" in line:
            checkpoints.append(t)
        elif "hitch: frame=" in line:
            hitches.append((t,line))
        elif "perf: frame=" in line and native:
            x = {k:float(v) for k,v in re.findall(r"([\w-]+)=([0-9.]+)", line)}
            if not {"avg","draws","over25","worst","pre-draw-ms","thread-cpu-ms"} <= x.keys():
                continue
            begin = t - x["avg"] * .12
            if begin > max(changed,start) and x["draws"] >= 100 and x.get("fg-extra",0) == 0:
                rows.append(dict(x, begin=begin, end=t, segment=changed))
    # Checkpoint completion timestamps can cross window boundaries.
    for row in rows:
        row["save"] = any(row["begin"] <= t <= row["end"] for t in checkpoints)
    return rows, checkpoints, hitches

def report(label, rows):
    if not rows:
        return
    fps = 1000 / mean(row["avg"] for row in rows)
    ontime = 100 * (1 - sum(row["over25"] for row in rows) / (len(rows)*120))
    print(f"{label:24s} {len(rows):4d} windows  {fps:5.2f} FPS  {ontime:5.1f}% <=25ms  "
          f"pre {mean(r['pre-draw-ms'] for r in rows):5.2f}ms  "
          f"CPU {mean(r['thread-cpu-ms'] for r in rows):5.2f}ms")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log")
    parser.add_argument("--start", type=float, default=130, help="skip initial seconds")
    args = parser.parse_args()
    with open(args.log, encoding="utf-8", errors="replace") as log:
        rows, checkpoints, hitches = collect(log, args.start)
    report("Native >=100 draws", rows)
    report("Native >=1000 draws", [r for r in rows if r["draws"]>=1000])
    report("Native 100-599 draws", [r for r in rows if r["draws"]<600])
    for segment in sorted({r["segment"] for r in rows}):
        report(f"Native after {segment:.1f}s", [r for r in rows if r["segment"]==segment])
    print("Native windows with checkpoint completion (end seconds, worst frame ms)")
    print([(round(r["end"],1),r["worst"]) for r in rows if r["save"]])
    for t, line in hitches:
        if any(abs(t-c)<.5 for c in checkpoints):
            print(line.strip())
