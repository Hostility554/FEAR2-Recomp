"""Relaxed guest loads in the FAST variants (2026-12-23 experiment).

RECOMP_TSO turns every guest load into an acquire load (LDAPR on ARM64). Host PC samples showed ~31% of
lifted-code samples at or right after an LDAPR (vs ~5% expected from its static share). This pass rewrites
the guest loads inside quick_* bodies (the FAST CPU path) to the plain accessors from recomp/fast_stack.h
(local_rd*: same guest memory, ordinary loads). Stores keep release semantics (wr* -> STLR), BASE keeps full
TSO, and the game's cross-thread synchronisation goes through the kernel32 Interlocked/critical-section
shims, which are real atomics. CPU MODE BASE is the fallback.

2026-12-23: --stores also makes guest stores in quick_* bodies plain (local_wr*), BASE keeps release stores.
Usage: python tools/relax_loads.py in.c out.c [--stores]
"""
import re, sys

LOAD = re.compile(r"(?<![A-Za-z0-9_])rd(8|16|32|64|128|f32|f64)\(")
STORE = re.compile(r"(?<![A-Za-z0-9_])wr(8|16|32|64|128|f32|f64)\(")

def process(code, stores=False):
    out, pos, n = [], 0, 0
    for m in re.finditer(r"^static void quick_[A-Za-z0-9_]+\(X86\* c\) \{\n", code, re.M):
        start = m.end()
        end = code.find("\n}\n", start)
        if end < 0:
            continue
        out.append(code[pos:start])
        body, k = LOAD.subn(lambda mm: "local_rd" + mm.group(1) + "(", code[start:end])
        n += k
        if stores:
            body, k = STORE.subn(lambda mm: "local_wr" + mm.group(1) + "(", body)
            n += k
        out.append(body)
        pos = end
    out.append(code[pos:])
    return "".join(out), n

if __name__ == "__main__":
    src = open(sys.argv[1], encoding="utf-8").read()
    res, n = process(src, stores="--stores" in sys.argv[3:])
    open(sys.argv[2], "w", encoding="utf-8").write(res)
    print("relaxed loads:", n)
