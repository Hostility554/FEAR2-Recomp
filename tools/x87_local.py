"""Localize the x87 stack inside straight-line runs of lifted instructions.

Within a run of consecutive instruction blocks that contains no label, branch, return or
call (only x87/integer/memory work), the push depth p at each instruction is a compile-time
constant, so ST(i) -> local slot (i - p) & 7 relative to c->ftop at the run start. Touched
slots are loaded once at the start; written slots and c->ftop are stored once at the end.
Same operations, same order, same rounding: results are bit-identical to the lifted code.

Usage: python tools/x87_local.py in.c out.c   (in == out allowed)
"""
import re, sys

BLOCK = re.compile(r"(    /\* [0-9A-F]{8}: [^\n]*\*/\n    \{\n(?:.*?\n)??    \}\n)", re.S)
ALLOWED_C = re.compile(r"fpush\(c,|fpop\(c\)|ST\(\d\)|fcom_sw\(c,|recomp_fround\(c,|c->(?:e[a-ds][xip]|e[sd]i|ebp|esp|fsw|fcw)\b")
MIN_X87 = 4

def safe(block):
    if re.search(r"\bgoto\b|\breturn\b|\bL_[0-9A-F]+:|recomp_call|f_[0-9A-F]{8}\(|imp_\w+\(|c->ftop|c->st\b|fpu_|recomp_rdf80|recomp_wrf80|fld1|ftop", block):
        return False
    rest = ALLOWED_C.sub("", block)
    return not re.search(r"\bc\b", rest)

def x87_count(block):
    return len(re.findall(r"fpush\(c,|fpop\(c\)|ST\(\d\)", block))

def rewrite(blocks):
    p = 0
    used, written = set(), set()
    out = []
    def slot(i):
        k = (i - p) & 7
        used.add(k)
        return f"x87_{k}"
    for b in blocks:
        res, i = [], 0
        while i < len(b):
            if b.startswith("fpush(c,", i):
                j = i + 8; depth = 1; k = j
                while depth:
                    if b[k] == "(": depth += 1
                    elif b[k] == ")": depth -= 1
                    k += 1
                inner = sub_st(b[j:k - 1])
                p += 1
                s = slot(0); written.add((0 - p) & 7)
                res.append(f"{s} = ({inner.strip()})")
                i = k
                continue
            if b.startswith("fpop(c)", i):
                p -= 1
                res.append("(void)0")
                i += 7
                continue
            m = re.match(r"ST\((\d)\)(\s*=(?!=))?", b[i:])
            if m:
                s = slot(int(m.group(1)))
                if m.group(2):
                    written.add((int(m.group(1)) - p) & 7)
                res.append(s + (m.group(2) or ""))
                i += m.end()
                continue
            res.append(b[i]); i += 1
        out.append("".join(res))
    # ST(i) inside fpush arguments read the pre-push depth.
    return out, p, used, written

def sub_st(text):
    return text  # replaced below via closure trick

def transform_run(blocks):
    global sub_st
    state = {}
    # Two passes: rewrite needs sub_st bound to the current depth; implement inline.
    p = [0]; used = set(); written = set()
    def slot(i):
        k = (i - p[0]) & 7
        used.add(k)
        return f"x87_{k}"
    def conv(b):
        res, i = [], 0
        while i < len(b):
            if b.startswith("fpush(c,", i):
                j = i + 8; depth = 1; k = j
                while depth:
                    if b[k] == "(": depth += 1
                    elif b[k] == ")": depth -= 1
                    k += 1
                inner = conv(b[j:k - 1])
                p[0] += 1
                k0 = (0 - p[0]) & 7; used.add(k0); written.add(k0)
                res.append(f"x87_{k0} = ({inner.strip()})")
                i = k
                continue
            if b.startswith("fpop(c)", i):
                p[0] -= 1
                res.append("(void)0")
                i += 7
                continue
            m = re.match(r"ST\((\d)\)", b[i:])
            if m:
                idx = int(m.group(1))
                k0 = (idx - p[0]) & 7; used.add(k0)
                after = b[i + m.end():]
                if re.match(r"\s*=(?!=)", after):
                    written.add(k0)
                res.append(f"x87_{k0}")
                i += m.end()
                continue
            res.append(b[i]); i += 1
        return "".join(res)
    body = [conv(b) for b in blocks]
    loads = "".join(f"    double x87_{k} = c->st[(x87_ft + {k}) & 7u];\n" for k in sorted(used))
    stores = "".join(f"    c->st[(x87_ft + {k}) & 7u] = x87_{k};\n" for k in sorted(written))
    top = "" if p[0] == 0 else f"    c->ftop = (x87_ft - {p[0]}u) & 7u;\n"
    return ("    { /* x87 run */\n    const unsigned x87_ft = c->ftop;\n" + loads + "".join(body)
            + stores + top + "    }\n")

def process(code):
    parts = BLOCK.split(code)
    # parts alternates: text, block, text, block, ...
    out = []
    run = []
    def flush():
        if not run:
            return
        if sum(x87_count(b) for b in run) >= MIN_X87 and any("ST(" in b or "fpush" in b for b in run):
            out.append(transform_run(run))
        else:
            out.extend(run)
        run.clear()
    n = 0
    for idx, part in enumerate(parts):
        if idx % 2 == 1:
            if safe(part):
                run.append(part)
            else:
                flush(); out.append(part)
        else:
            if part == "":
                continue
            flush(); out.append(part)
    flush()
    return "".join(out)

if __name__ == "__main__":
    src = open(sys.argv[1], encoding="utf-8").read()
    res = process(src)
    open(sys.argv[2], "w", encoding="utf-8").write(res)
    print("x87 runs:", res.count("/* x87 run */"))
