"""Validate the foreground clock policy against a mock clock service."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parents[2]
s=(root/'platform/switch/switch_platform.cpp').read_text()
code="""
#include <atomic>
#include <cassert>
using u32=unsigned;
using Result=unsigned;
using AppletHookType=int;
using AppletHookCookie=int;
enum {AppletHookType_OnResume,AppletHookType_OnFocusState,AppletFocusState_InFocus};
struct ClkrstSession {bool s;};
unsigned calls=0,rate=100,err=0;
int focus=AppletFocusState_InFocus;
int appletGetFocusState(){return focus;}
bool serviceIsActive(bool*s){return *s;}
Result clkrstGetClockRate(ClkrstSession*,u32* p){*p=rate;return err;}
Result clkrstSetClockRate(ClkrstSession*,u32 hz){calls++;rate=hz;return 0;}
#define R_FAILED(x) ((x)!=0)
#define R_SUCCEEDED(x) ((x)==0)
namespace rt {unsigned committed_bytes(){return 0;} void log(const char*,...){}}
"""
code+=s[s.index('ClkrstSession g_cpu_clock_session'):s.index('}  // namespace',s.index('ClkrstSession g_cpu_clock_session'))]
code+=s[s.index('bool sample_cpu_clock('):s.index('#endif',s.index('bool sample_cpu_clock('))]
bridge=(root/'shims/d3d9/bridge.cpp').read_text()
code+="""
namespace switch_platform { using ::sample_cpu_clock; }
namespace shim {
unsigned gap;
unsigned take_audio_gap_us(){auto val=gap;gap=0;return val;}
}
void present(unsigned frame,unsigned gap,unsigned audio,bool boundary){
    static unsigned pending_gap_us=0,gap_checks=0;
    static unsigned long long settle_until=0,next_read=0;
    static struct { unsigned long long previous; } window{1};
    const auto end_ns=window.previous+1000ull*gap;
    shim::gap=audio;
"""
code+=bridge[bridge.index('        if (end_ns-window.previous>=1000000000ull)'):bridge.index('        static uint64_t last_report',bridge.index('        if (end_ns-window.previous>=1000000000ull)'))]
code+=bridge[bridge.index('    bool checked_clock=false;'):bridge.index('    if (window.record(end_ns')]
code+='    if(boundary){'
i=bridge.index('        if (!checked_clock && !gap_checks && !settle_until)')
code+=bridge[i:bridge.index('        extras=0;',i)]+'}window.previous=end_ns;}'
code+="""
int main(){
    g_original_cpu_clock_hz=100;g_launch_rate=150;
    sample_cpu_clock(1);g_cpu_clock_session.s=true;
    sample_cpu_clock(2);assert(!calls);
    clock_event(AppletHookType_OnResume,nullptr);focus=0;sample_cpu_clock(3);assert(!calls);
    focus=AppletFocusState_InFocus;rate=90;
    clock_event(AppletHookType_OnFocusState,nullptr);sample_cpu_clock(4);assert(!calls);
    rate=100;err=1;clock_event(AppletHookType_OnResume,nullptr);sample_cpu_clock(5);assert(!calls);
    err=0;clock_event(AppletHookType_OnResume,nullptr);sample_cpu_clock(6);
    assert(calls==1 && rate==kCpuClockHz);
    rate=100;sample_cpu_clock(7);assert(calls==1);
    rate=150;sample_cpu_clock(8);
    rate=100;sample_cpu_clock(9,2872820,25000);assert(calls==1);
    rate=150;sample_cpu_clock(10);
    rate=100;sample_cpu_clock(11,2872820,1000000);assert(calls==1);
    rate=150;sample_cpu_clock(12);
    rate=100;sample_cpu_clock(13,2872820,2873870);assert(calls==2 && rate==kCpuClockHz);
    rate=100;sample_cpu_clock(14,2872820,2873870);assert(calls==2);
    rate=150;sample_cpu_clock(15);
    rate=90;sample_cpu_clock(16,2872820,2873870);assert(calls==2);
    rate=150;sample_cpu_clock(17);
    rate=100;present(18,1350000,1354000,false);assert(calls==3);
    rate=150;sample_cpu_clock(19);
    rate=100;present(20,1350000,20000,true);assert(calls==3);
    present(21,20000,1354000,false);assert(calls==4);
    rate=150;sample_cpu_clock(22);
    rate=100;present(23,1400000,1100000,false);assert(calls==4);
    for(unsigned i=24;i<=28;i++)present(i,23000,20000,false);
    present(29,23000,1400000,true);assert(calls==4);
    rate=150;sample_cpu_clock(30);
    rate=135;present(31,1203000,1205000,true);assert(calls==4);
    present(32,250000,0,false);assert(calls==4);
    rate=100;present(33,220000,0,false);assert(calls==5);
    rate=100;present(34,230000,0,true);assert(calls==5);
    for(int scenario=0;scenario<5;++scenario) {
        rate=150;sample_cpu_clock(35);rate=135;
        present(36,1203000,1205000,false);
        if(scenario==0)focus=0;
        if(scenario==1)rate=90;
        if(scenario==2)rate=150;
        if(scenario==3)err=1;
        present(37,scenario==4?6100000:220000,0,false);
        focus=AppletFocusState_InFocus;err=0;rate=100;
        present(38,220000,0,true);assert(calls==5);
    }
}
"""
with tempfile.TemporaryDirectory(dir=root/'build') as d:
    (Path(d)/'clock.cpp').write_text(code)
    subprocess.run(['g++','-std=c++17','clock.cpp','-o','clock.exe'],cwd=d,check=True)
    subprocess.run([Path(d)/'clock.exe'],cwd=d,check=True)
print("PASS clock service failure, background, reduced rate and one-shot resume")
