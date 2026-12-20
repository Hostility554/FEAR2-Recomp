"""Check the real DXVK equality gate and the captured wall/debris depth passes."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / 'build/src/dxvk-switch2/src/d3d9/d3d9_device.cpp').read_text()
i = src.index('bool D3D9DeviceEx::IsEqualDepthOverlay() const')
gate = src[i:src.index('\n  }',i)+4]
assert 'state.setDepthCompareOp(IsEqualDepthOverlay()' in src
assert 'if (IsEqualDepthOverlay())\n      depthBias -= 8.0f;' in src
code = """
#include <cassert>
#include <cstdlib>
enum { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DCMP_EQUAL };
struct D3D9DeviceEx {
    struct { unsigned renderStates[3] = {1,0,D3DCMP_EQUAL}; } m_state;
    bool IsEqualDepthOverlay() const;
};
""" + gate + """
int main(int argc, char**) {
    D3D9DeviceEx d;
    const bool relaxed = d.IsEqualDepthOverlay();
    assert(relaxed == (argc==2));
    // Solid part wrote its own depth, transparent corner left the wall behind.
    const auto lit = [=](int depth) { return relaxed ? 100-8 <= depth : 100 == depth; };
    assert(lit(100) && lit(130)==relaxed);
    d.m_state.renderStates[1]=1;
    assert(!d.IsEqualDepthOverlay());
}
"""
with tempfile.TemporaryDirectory(dir=root/'build') as tmp:
    path = Path(tmp)
    (path/'test.cpp').write_text(code)
    subprocess.run(['g++','-std=gnu++17','-D__SWITCH2__','test.cpp','-o','test.exe'],cwd=path,check=True)
    for flag in ('','0','1'):
        env = dict(os.environ)
        env.pop('FEAR2_RELAX_EQUAL_DEPTH',None)
        if flag:
            env['FEAR2_RELAX_EQUAL_DEPTH']=flag
        subprocess.run([path/'test.exe']+(['legacy'] if flag=='1' else []),env=env,check=True)

for folder, texture, base, lighting in [(sys.argv[1],'@45AF00','fe7ed0f30fca','7108ef9a1341'),
                                        (sys.argv[2],'@C1D900','2fdb2b506468','071041fdfff5')]:
    dump=Path(folder)
    draws=[s for s in (dump/'draws.txt').read_text().splitlines() if s.startswith('draw ') and texture in s]
    assert any('/'+base in s and 'z en1 wr1 fn4' in s for s in draws)
    assert any('/'+lighting in s and 'z en1 wr0 fn3' in s for s in draws)
    for key in ('033ad22bedc3',base):
        b=(dump/'shaders'/(key+'.ps')).read_bytes()
        words=struct.unpack('<%dI'%(len(b)//4),b)
        i=1
        while i<len(words):
            op=words[i]&65535
            if op==65: # texkill
                break
            i+=1+((words[i]>>16) if op==65534 else (words[i]>>24)&15)
        assert i<len(words)
print("PASS: captured cutout passes, exact depth default and legacy opt-in")
