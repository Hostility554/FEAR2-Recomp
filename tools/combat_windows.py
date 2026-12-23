"""Summarize only native-rendered, single-mode windows after the first save."""
from collections import defaultdict
from pathlib import Path
from statistics import mean
import argparse
import re
from native_windows import collect, report

def groups(lines, start=None):
    rows, saves, _ = collect(lines, 0)
    if start is None:
        start = saves[0] if saves else 0
    windows = {int(row["frame"]):row for row in rows if row["begin"] >= start}
    modes, phases = defaultdict(list), defaultdict(list)
    for line in lines:
        if "cpu-window:" in line:
            fields = dict(re.findall(r"([a-z-]+)=(\d+)",line))
            if fields.get("mixed") != "0" or fields.get("fg") != "0":
                continue
            row = windows.get(int(fields["frame"]))
            if not row:
                continue
            row["times"] = {addr:float(ms) for addr,ms in re.findall(r"([0-9A-F]{8})=([\d.]+)/\d+",line)}
            modes[fields["native-physics"],fields["detail"]].append(row)
        elif "save-phases:" in line and "mixed=0" in line:
            t = re.search(r"\[rt\s+([\d.]+)",line)
            if t and float(t[1]) >= start:
                phases[re.search(r"native-physics=(\d)",line)[1]].append(
                    {a:float(ms) for a,ms in re.findall(r"(other-ms|[0-9A-F]{8})=([\d.]+)",line)})
    return modes,phases

def ranked(values):
    keys = set().union(*values)
    return sorted(((mean(v.get(k,0) for v in values),k) for k in keys),reverse=True)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log",type=Path)
    parser.add_argument("--start",type=float)
    args=parser.parse_args()
    modes,phases=groups(args.log.read_text(errors="replace").splitlines(),args.start)
    print("Inclusive elapsed ms/frame. Nested and parallel timings overlap.")
    for (physics,detail),rows in sorted(modes.items()):
        print(f"Native physics {physics}, profiling {detail}")
        report("All",rows)
        for lo,hi in [(0,600),(600,1000),(1000,float("inf"))]:
            subset=[r for r in rows if lo<=r["draws"]<hi and not r["save"]]
            report(f"{lo} to <{hi} draws, no saves",subset)
            if subset and detail=="1":
                print("  "+" ".join(f"{a}={v:.3f}" for v,a in ranked([r["times"] for r in subset])[:8]))
    for mode,values in phases.items():
        print(f"Native physics {mode}, {len(values)} saves, mean ms per stage")
        print("  "+" ".join(f"{a}={v:.3f}" for v,a in ranked(values)))
