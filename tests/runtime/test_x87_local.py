"""tools/x87_local.py must be bit-identical: transform the lifted trail loop blocks
(trail_native.h reference) and compare against the untransformed reference."""
from pathlib import Path
import tempfile, subprocess, sys, os, re
root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / 'tools'))
import x87_local
hdr = (root / 'runtime/include/recomp/trail_native.h').read_text()
ref = hdr[hdr.index('static int trail_loop_reference(X86* c) {'):hdr.index('#endif', hdr.index('static int trail_loop_reference'))]
loc = x87_local.process(ref).replace('trail_loop_reference', 'trail_loop_local')
assert loc.count('/* x87 run */') >= 3, loc.count('/* x87 run */')
test = (root / 'tests/runtime/test_trail_native.py').read_text()
code = re.search(r'code = r"""(.*?)"""', test, re.S).group(1)
code = code.replace('#include "recomp/trail_native.h"', '#include "recomp/trail_native.h"\n' + loc)
code = code.replace('trail_loop_native(&b)', 'trail_loop_local(&b)').replace('native == lifted', 'x87_local == lifted')
with tempfile.TemporaryDirectory(dir=root / 'build') as tmp:
    d = Path(tmp)
    (d / 'test.c').write_text(code)
    env = {**os.environ, 'TMP': str(d), 'TEMP': str(d)}
    subprocess.run(['gcc', '-O2', '-std=gnu11', '-ffp-contract=off', f'-I{root}/runtime/include', 'test.c', '-lm', '-o', 'test.exe'], cwd=d, check=True, env=env)
    subprocess.run([d / 'test.exe'], cwd=d, check=True)
print('runs transformed:', loc.count('/* x87 run */'))
