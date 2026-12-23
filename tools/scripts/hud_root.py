"""Summarise "hud-root:" lines from fear2.log: map each sampled return address to the lifted
function that contains it (largest function start <= address) and rank the call chains.
Usage: python tools/scripts/hud_root.py ../Logs/fear2.log"""
import bisect, collections, glob, os, re, sys
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
starts = []
for d in ("generated/src", "generated-modules/gameclient/src", "generated-modules/clientfx/src",
          "generated-modules/gameserver/src"):
    for f in glob.glob(os.path.join(root, d, "gen_*.c")):
        for m in re.finditer(r"^void f_([0-9A-F]{8})\(X86\* c\) \{", open(f, encoding="utf-8", errors="replace").read(), re.M):
            starts.append(int(m.group(1), 16))
starts.sort()
def fn(a):
    i = bisect.bisect_right(starts, a) - 1
    return f"{starts[i]:08X}" if i >= 0 else "?"
chains, calls = collections.Counter(), []
for l in open(sys.argv[1], encoding="utf-8", errors="replace"):
    m = re.search(r"hud-root: frame=\d+ calls-per-frame=([\d.]+) chains(.*)", l)
    if not m:
        continue
    calls.append(float(m.group(1)))
    for n, addrs in re.findall(r"\[(\d+)\] ((?:[0-9A-F]{8}<?){6})", m.group(2)):
        chain = tuple(fn(int(a, 16)) + "@" + a for a in addrs.split("<") if a and a != "00000000")
        chains[chain] += int(n)
if calls:
    print(f"0058D890 calls per frame: min {min(calls):.1f} mean {sum(calls)/len(calls):.1f} max {max(calls):.1f} ({len(calls)} windows)")
for chain, n in chains.most_common(10):
    print(f"{n:7d}  " + "  <  ".join(chain))

# "hud-vm:" lines: true (non-recursive) Flash/AS VM time per frame and the call sites that enter it.
vm, roots = [], collections.Counter()
rootcalls = collections.Counter()
for l in open(sys.argv[1], encoding="utf-8", errors="replace"):
    m = re.search(r"hud-vm: frame=\d+ vm-ms-per-frame=([\d.]+) top-calls-per-frame=([\d.]+) roots\[ms/frame/calls\](.*)", l)
    if not m:
        continue
    vm.append((float(m.group(1)), float(m.group(2))))
    for ms, calls, a, b, c in re.findall(r"\[([\d.]+)/([\d.]+)\] ([0-9A-F]{8})<([0-9A-F]{8})<([0-9A-F]{8})", m.group(3)):
        key = tuple(fn(int(x, 16)) + "@" + x for x in (a, b, c) if x != "00000000")
        roots[key] += float(ms)
        rootcalls[key] += float(calls)
if vm:
    print(f"\nFlash/AS VM (top-level, no double counting): mean {sum(v for v, _ in vm)/len(vm):.2f} ms/frame, "
          f"max {max(v for v, _ in vm):.2f}; top-level entries {sum(c for _, c in vm)/len(vm):.1f}/frame ({len(vm)} windows)")
    for key, ms in roots.most_common(8):
        print(f"  {ms/len(vm):6.3f} ms/frame  {rootcalls[key]/len(vm):6.2f} calls/frame  " + "  <  ".join(key))
