"""Rank prof-pc samples (fear2.log) by host function, using nm -n output of the matching fear2.elf.
Usage: python symbolize_prof_pc.py fear2.log syms.txt [main_addr_hex]"""
import re, sys, bisect, collections
log, symf = sys.argv[1], sys.argv[2]
syms = []
for l in open(symf):
    a, t, n = l.split(None, 2)
    syms.append((int(a, 16), n.strip()))
syms.sort()
addrs = [a for a, _ in syms]
main = next(a for a, n in syms if n == "main")
def name(off):
    a = main + off
    i = bisect.bisect_right(addrs, a) - 1
    return syms[i][1] if i >= 0 else "?"
self_c, caller_c, pair_c = collections.Counter(), collections.Counter(), collections.Counter()
incl = collections.Counter()
total = 0
for l in open(log, encoding="utf-8", errors="replace"):
    m = re.search(r"prof-pc: tid \d+ pc main([+-]\d+) lr main([+-]\d+) samples (\d+)/", l)
    if m:
        pc, lr, n = int(m.group(1)), int(m.group(2)), int(m.group(3))
        s, c = name(pc), name(lr)
        self_c[s] += n; caller_c[c] += n; pair_c[(s, c)] += n; total += n
        continue
    m = re.search(r"prof-stack: tid \d+ pc main([+-]\d+) samples (\d+)/\d+ links(.*)", l)
    if m:
        n = int(m.group(2))
        seen = {name(int(m.group(1)))}
        for o in re.findall(r"main([+-]?\d+)", m.group(3)):
            seen.add(name(int(o)))
        for s in seen: incl[s] += n
def short(s): return s[:70]
print(f"total samples {total}")
print("== self (leaf host function)")
for s, n in self_c.most_common(40): print(f"{100*n/total:5.1f}% {n:5d} {short(s)}")
print("== leaf grouped by kind")
kinds = collections.Counter()
for s, n in self_c.items():
    k = ("lifted quick_f" if s.startswith("quick_f_") else "lifted f_" if s.startswith("f_") else
         "dxvk" if "dxvk" in s.lower() else "kernel/svc" if s.startswith(("svc", "__libnx", "_nv", "nv")) else
         "d3d bridge/shim" if ("d3d" in s.lower() or "bridge" in s.lower()) else "runtime/other")
    kinds[k] += n
for k, n in kinds.most_common(): print(f"{100*n/total:5.1f}% {k}")
if incl:
    st = sum(1 for _ in [0])
    print("== inclusive (stack chains, frame-pointer walk; partial)")
    for s, n in incl.most_common(30): print(f"{n:5d} {short(s)}")
