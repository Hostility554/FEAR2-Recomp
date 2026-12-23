"""Run the production window counters with a deterministic timer and parse their output."""
from pathlib import Path
import sys, subprocess, tempfile
root=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(root/"tools"))
from combat_windows import groups
source=(root/"runtime/src/cpu.cpp").read_text().split('#include "recomp/combat_probes.h"')[1].split('#endif')[0]
code=r'''
#include "recomp/combat_mode.h"
#include "recomp/combat_probes.h"
#include <cstdio>
#include <cassert>
uint64_t ticks=1;
uint64_t armGetSystemTick(){return ticks;}
uint64_t armTicksToNs(uint64_t t){return t;}
namespace rt {
template<class... A> void log(const char* fmt,A... a) {printf(fmt,a...);puts("");}
}
'''+source+r'''
int main(){
    fear2_probe_window(0,0,0);
    for(unsigned i=1;i<=5;i++){
        if(i==2) combat::configure(false,true);
        if(i==4) combat::configure(false,false);
        printf("[rt %u.000] perf: frame=%u ms avg=25 worst=26 draws=1111 pre-draw-ms=14 thread-cpu-ms=24 over25=1/120\n",i*4,i*120);
        for(int j=0;j<120;j++){
            auto t=fear2_probe_start();
            assert(bool(t)==(i<4));
            ticks+=1500000;
            if(t) {
                fear2_probe_finish(probe_004B9910,t);
                fear2_contact_finish(j%3?0x401234:0x405678,t+1497000);
                fear2_view_finish(159,0x10381224,0x103805D0,t);
                fear2_view_finish(0,0x10380F59,0x10401240,t+1000000);
            }
        }
        fear2_probe_window(i*120,120,0);
    }
}
'''
with tempfile.TemporaryDirectory(dir=root/'build') as d:
    (Path(d)/'test.cpp').write_text(code)
    subprocess.run(['g++','-std=gnu++17','-I../../runtime/include','test.cpp','-o','test.exe'],cwd=d,check=True)
    lines=subprocess.check_output([Path(d)/'test.exe'],text=True).splitlines()
lines+=['[rt 17.000] save-phases: native-physics=0 mixed=0 other-ms=1.000 004198F0=37.500']
views=[l for l in lines if 'client-view:' in l]
assert len(views)==2 and all(l.endswith('10381224>103805D0=1.500/120 10380F59>10401240=0.500/120') for l in views)
contacts=[l for l in lines if 'contact-sample:' in l]
assert len(contacts)==2 and all(l.endswith('00401234=3.000/80 00405678=3.000/40') for l in contacts)
modes,saves=groups(lines)
assert {k:[r["frame"] for r in v] for k,v in modes.items()}=={('1','1'):[120],('0','1'):[360],('0','0'):[600]}
assert modes['0','1'][0]['times']=={'004B9910':1.5}
assert not modes['0','0'][0]['times'] and saves['0'][0]['004198F0']==37.5
print('PASS timer aggregation, mixed windows, physics groups, disabled profiling and checkpoint parsing')
