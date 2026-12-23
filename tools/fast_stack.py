"""Version hot lifted functions at build time. Leave original sources intact."""
import re
import sys
from pathlib import Path

FUNCTION = re.compile(r'^(?P<head>(?:static )?void (?P<name>(?:body|f)_[0-9A-F]{8})\(X86\* c\) \{)(?P<body>.*?)^\}', re.M | re.S)
EA = re.compile(r'const uint32_t (ea[012]) = (?:c->(esp|ebp)|\(uint32_t\)\(c->(esp|ebp) ([+-]) 0x([0-9A-F]+)u\));\n([^{}]*?)(?=[{}])')
ACCESS = re.compile(r'\b(?:rd|wr)(?:8|16|32|64|128|f32|f64)\((ea[012])(?=[,)])')
STACK = re.compile(r'\b(?:push32\(c,|pop32\(c\))')
FRAME = 'c->ebp = (uint32_t)(c->esp);'

# Each match is one straight-line series of complete lifted x86 instructions.
# Labels, pending calls, returns and nonstandard control flow split the series.
# Even ordered guest loads clobber the compiler's memory view of X86. Keep
# registers as local values within the series so that no guest memory access
# forces a reload from the unrelated, thread-owned register file.
INSN = re.compile(r'^    /\* [0-9A-F]{8}: [^\n]+\*/\n    \{\n(?:        [^\n]*\n)+    \}\n',re.M)
REG = re.compile(r'c->(e(?:[abcd]x|[sb]p|[sd]i)|xmm\[[0-7]\])')
UNSAFE = re.compile(r'\b(?:goto|break|continue|return|asm|recomp_trap|recomp_unimpl|recomp_div_error|recomp_call)\b|#|(?<!\w)c\b(?!->)')
PUSH = re.compile(r'local_push32\(c, ([^;\n]+)\);')
VEC = re.compile(r'        d\.f\[0\] = d\.f\[0\] ([+*-]) s\.f\[0\];\n'+''.join(
    rf'        d\.f\[{i}\] = d\.f\[{i}\] \1 s\.f\[{i}\];\n' for i in range(1,4)))
def vectorize(m):
    return ('        { frame_v4f x,y; memcpy(&x,&d,16); memcpy(&y,&s,16); '
            'x=x'+m[1]+'y; memcpy(&d,&x,16); }\n')

DEST = re.compile(r'(?:&\s*|SET_\w+\(\s*)c->(e\w+)|c->(e\w+)\s*(?:[-+*/&^|%<>]*=(?!=)|\+\+|--)')
def promote(series):
    if len(series)<2:
        return ''.join(series)
    text=''.join(series)
    used=set(REG.findall(text))
    if not used:
        return text
    # These register forms are written by whole-register moves, partial
    # writes or SET_* macros. Conservatively commit any ambiguous destinations.
    modified={a or b for a,b in DEST.findall(text)}
    init=[];end=[]
    for reg in sorted(used):
        orig='c->'+reg
        alias='cached_'+reg.replace('[','').replace(']','')
        init.append('        '+('XMM ' if reg.startswith('xmm') else 'uint32_t ')+alias+'='+orig+';')
        if reg.startswith('xmm') or reg in modified:
            end.append('        '+orig+'='+alias+';')
    if not end: return text
    text=REG.sub(lambda m:'cached_'+m[1].replace('[','').replace(']',''),text)
    return '    {\n'+'\n'.join(init)+'\n'+text+'\n'.join(end)+'\n    }\n'

def register_blocks(body):
    chunks=[];series=[];pos=0
    for m in INSN.finditer(body):
        if m.start()!=pos:
            chunks.extend((promote(series),body[pos:m.start()]))
            series=[]
        line=m[0]
        # All arguments are already evaluated before changing ESP.
        line=PUSH.sub(r'frame_store_push(&c->esp, \1);',line).replace('local_pop32(c)','frame_load_pop(&c->esp)')
        line=VEC.sub(vectorize,line)
        if UNSAFE.search(line):
            chunks.extend((promote(series),line))
            series=[]
        else:
            series.append(line)
        pos=m.end()
    return ''.join(chunks)+promote(series)+body[pos:]

def lower(body):
    # EBP is frequently a general register in optimized guest code.
    # Accept only a single canonical setup and no subsequent repurposing.
    frame = (body.count(FRAME)==1 and body.index(FRAME)<700 and
             not re.search(r'c->ebp\s*=(?!=)',body.replace(FRAME,'').replace('c->ebp = pop32(c);',''))
             and 'switch (c->eip)' not in body)
    def convert(m):
        ea, bare, base, sign, offset, tail = m.groups()
        if (base or bare)=='ebp' and (not frame or m.start()<body.index(FRAME)):
            return m[0]
        if (offset and 4096<int(offset,16)<0xfffff000) or 'const uint32_t ea' in tail:
            return m[0]
        return m[0][:m.start(6)-m.start()] + ACCESS.sub(
            lambda x: ('local_' if x[1]==ea else '')+x[0],tail)
    return STACK.sub(lambda x:'local_'+x[0],EA.sub(convert,body))

def version(source):
    counts=[0,0]
    def emit(m):
        body=m['body']
        if ('static ' in body or '#' in body or 'recomp_seh' in body
                or ('push32(' not in body and 'c->esp' not in body)):
            return m[0]
        fast=lower(body)
        sites=fast.count('local_')-body.count('local_')
        # Also cover SIMD-heavy routines using few stack slots.
        if sites<12 and body.count("c->xmm[")<18 and m['name']!='body_0060AF1B':
            return m[0]
        fast=register_blocks(fast)
        counts[0]+=1
        counts[1]+=sites
        # One predictable branch per invocation, none per memory access.
        return ('#ifndef RECOMP_WATCH\nstatic void quick_'+m['name']+'(X86* c) {'+fast+
                '}\n#endif\n'+m['head']+'\n#ifndef RECOMP_WATCH\n'
                '    if (fear2_perf_mode()) { quick_'+m['name']+'(c); return; }\n#endif'+body+'}')
    code=FUNCTION.sub(emit,source)
    return '#include "recomp/fast_stack.h"\n'+code,counts

if __name__=='__main__':
    src,out=map(Path,sys.argv[1:3])
    code=src.read_text(encoding='utf-8')
    if sys.argv[3:] == ['engine','0050']:
        anchor='const uint32_t v = rd32(ea0); push32(c, v);\n    }\n    /* 00628FC8: call 0x006278E1 */'
        if code.count(anchor)!=1:
            raise ValueError('missing renderer quality argument')
        code=code.replace(anchor,anchor.replace('rd32(ea0)','fear2_light_quality(rd32(ea0),c->esi)'))
    result,(funcs,sites)=version(code)
    if not funcs:
        raise ValueError('no eligible functions in '+str(src))
    data=result.encode('utf-8')
    if not out.exists() or out.read_bytes()!=data:
        out.write_bytes(data)
    print(f'{out.parent.name}/{out.name} {funcs} functions {sites} stack sites')
