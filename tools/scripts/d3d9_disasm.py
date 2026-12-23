"""Minimal D3D9 shader bytecode disassembler (vs/ps 1.x-3.0) with CTAB constant names.
Usage: python d3d9_disasm.py shader.ps|shader.vs"""
import struct, sys
OPS = {0:'nop',1:'mov',2:'add',3:'sub',4:'mad',5:'mul',6:'rcp',7:'rsq',8:'dp3',9:'dp4',10:'min',11:'max',12:'slt',13:'sge',
       14:'exp',15:'log',16:'lit',17:'dst',18:'lrp',19:'frc',20:'m4x4',21:'m4x3',22:'m3x4',23:'m3x3',24:'m3x2',25:'call',
       26:'callnz',27:'loop',28:'ret',29:'endloop',30:'label',31:'dcl',32:'pow',33:'crs',34:'sgn',35:'abs',36:'nrm',37:'sincos',
       38:'rep',39:'endrep',40:'if',41:'ifc',42:'else',43:'endif',44:'break',45:'breakc',46:'mova',47:'defb',48:'defi',
       64:'texcoord',65:'texkill',66:'texld',81:'def',82:'texm3x3spec',88:'cmp',89:'bem',90:'dp2add',91:'dsx',92:'dsy',
       93:'texldd',94:'setp',95:'texldl',96:'breakp'}
REG = {0:'r',1:'v',2:'c',3:'t',4:'oPos',5:'oD',6:'oT',7:'i',8:'oC',9:'oDepth',10:'s',11:'c',12:'c',13:'c',14:'b',15:'aL',17:'vFace',18:'misc',19:'p'}
def regname(tok):
    t = ((tok >> 28) & 7) | ((tok >> 8) & 0x18)
    return REG.get(t, f'?{t}') + str(tok & 0x7FF), t
def dst(tok):
    n,_ = regname(tok)
    m = (tok >> 16) & 0xF
    mask = '' if m == 0xF else '.' + ''.join(c for i,c in enumerate('xyzw') if m & (1<<i))
    mod = (tok >> 20) & 0xF
    return n + mask + ('_sat' if mod & 1 else '') + ('_pp' if mod & 2 else '')
def src(tok, names):
    n,t = regname(tok)
    if t == 2 and (tok & 0x7FF) in names: n += f'({names[tok & 0x7FF]})'
    sw = (tok >> 16) & 0xFF
    s = ''.join('xyzw'[(sw >> (2*i)) & 3] for i in range(4))
    s = '' if s == 'xyzw' else '.' + (s[0] if len(set(s)) == 1 else s)
    mod = (tok >> 24) & 0xF
    pre = {1:'-',3:'1-',11:'abs(',12:'-abs(',13:'!'}.get(mod, '')
    return pre + n + s + (')' if mod in (11,12) else '')
def ctab(words):
    data = struct.pack(f'<{len(words)}I', *words)
    if data[:4] != b'CTAB': return {}
    size, creator, version, nconst, cinfo = struct.unpack_from('<5I', data, 4)
    names = {}
    for i in range(nconst):
        name_off, regset, regidx, regcount, res, type_off, default = struct.unpack_from('<IHHHHII', data, 4 + cinfo + 20*i)
        name = data[4+name_off:data.index(b'\0', 4+name_off)].decode('latin1')
        for k in range(max(1, regcount)):
            if regset == 2: names[regidx + k] = name + (f'[{k}]' if regcount > 1 else '')
    return names
def disasm(path):
    w = struct.unpack(f'<{len(open(path,"rb").read())//4}I', open(path,'rb').read())
    ver = w[0]; print(('ps' if ver >> 16 == 0xFFFF else 'vs') + f'_{(ver>>8)&0xFF}_{ver&0xFF}')
    i = 1; names = {}
    while i < len(w):
        tok = w[i]; op = tok & 0xFFFF
        if op == 0xFFFE:
            n = (tok >> 16) & 0x7FFF
            nm = ctab(list(w[i+1:i+1+n]))
            if nm: names.update(nm); print('// CTAB:', ', '.join(f'c{k}={v}' for k,v in sorted(nm.items())))
            i += 1 + n; continue
        if op == 0xFFFF: print('end'); break
        length = (tok >> 24) & 0xF
        args = list(w[i+1:i+1+length]); i += 1 + length
        name = OPS.get(op, f'op{op}')
        if op == 31:
            print(f'dcl_{args[0] & 0x1F} {dst(args[1])}'); continue
        if op == 81:
            f = struct.unpack('<4f', struct.pack('<4I', *args[1:5])); print(f'def {dst(args[0])}, ' + ', '.join(f'{x:g}' for x in f)); continue
        if not args: print(name); continue
        print(f'{name} {dst(args[0])}' + ''.join(', ' + src(a, names) for a in args[1:]))
if __name__ == '__main__':
    disasm(sys.argv[1])
