"""Exercise the production effect helpers without requiring a graphics device."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "shims/d3dx9/d3dx9.cpp").read_text()


def part(start, end):
    pos = src.index(start)
    return src[pos:src.index(end, pos)] + "\n"


code = """
#include "d3dx9/effect_value.h"
#include "d3d9/frame_window.h"
#include "d3d9/decal_depth.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
"""
code += part("enum RegSet", "struct Table {")
code += part("std::vector<float> pack(", "// Matrices arrive")
code += part("constexpr bool sampler_type(", "struct EffectShaders {")
code += part("struct EffectState {", "enum class EffectHandleType")
code += part("void resolve_binding(", "bool effect_render_state(")
# Run the real snapshot plan and restoration code with a minimal stateful device.
snapshot = part("bool effect_render_state(", "bool capture_effect_state(")
code += "enum { " + ",".join(sorted(set(re.findall(r"D3DRS_\w+", snapshot)))) + " };\n"
code += r"""
using DWORD=unsigned;
using BOOL=int;
using D3DRENDERSTATETYPE=int;
using D3DSAMPLERSTATETYPE=int;
constexpr int D3DSAMP_ADDRESSU=1, D3D_OK=0;
using HRESULT=int;
#define FAILED(hr) ((hr)<0)
struct Resource { int refs=0; void Release(){ --refs; } };
using IDirect3DBaseTexture9=Resource;
using IDirect3DVertexShader9=Resource;
using IDirect3DPixelShader9=Resource;
struct Preshader { unsigned output_regs; };
struct Table { bool pixel=false; std::vector<Constant> constants; };
struct IDirect3DDevice9 {
    Resource res;
    DWORD state[32]{}, sampler=8;
    bool fail=false;
    float vs=9, ps=11;
    int GetVertexShader(Resource** v){ *v=&res; ++res.refs; return 0; }
    int GetPixelShader(Resource** p){ return GetVertexShader(p); }
    int GetTexture(unsigned i,Resource** t){ assert(i==2); return GetVertexShader(t); }
    int GetRenderState(int i,DWORD* v){ *v=state[i]; return 0; }
    int GetSamplerState(unsigned i,int t,DWORD* v){ assert(i==2 && t==5); *v=sampler; return fail?-1:0; }
    int GetVertexShaderConstantF(unsigned,float* f,unsigned n){ assert(n==5); *f=vs; return 0; }
    int GetPixelShaderConstantF(unsigned,float* f,unsigned n){ assert(n==3); *f=ps; return 0; }
    int SetVertexShader(Resource* r){ assert(r==&res); return 0; }
    int SetPixelShader(Resource* r){ return SetVertexShader(r); }
    int SetTexture(unsigned i,Resource* r){ assert(i==2); return SetVertexShader(r); }
    int SetRenderState(int i,DWORD v){ state[i]=v; return 0; }
    int SetSamplerState(unsigned,int,DWORD v){ sampler=v; return 0; }
    int SetVertexShaderConstantF(unsigned,float* f,unsigned){ vs=*f; return 0; }
    int SetPixelShaderConstantF(unsigned,float* f,unsigned){ ps=*f; return 0; }
};
"""
code += part("struct EffectSnapshot;", "// The effect format stores") + snapshot
code += part("struct ConstantUpload {", "// BeginPass applies the whole pass.")
code += part("enum class EffectHandleType", "// Effect pools:")
code += r"""
#include <mutex>
#include <chrono>
#include <cstdlib>
namespace rt { void log(const char*,...) {} }
std::mutex g_effect_mu;
"""
code += part("bool set_effect_param_value(", "bool set_effect_param_matrices(")
code += r"""
// Optional isolated benchmark, not an estimate of console frame rate.
void bench_commands() {
    EffectMeta m;
    m.passes.resize(1);
    auto& pass=m.passes[0];
    for (auto op : {8,13,6,7,9,73,146,147})
        pass.states.push_back({uint32_t(op),0,0,uint32_t(op+1)});
    prepare_effect_commands(m);
    std::vector<EffectState> old;
    std::vector<RenderCommand> compact;
    uint64_t sums[2]={};
    for (int trial=0;trial<8;++trial) {
        const int packed=trial%2;
        uint64_t sum=0;
        const auto t=std::chrono::steady_clock::now();
        for (int i=0;i<500000;++i) {
            if (packed) {
                compact=pass.render_commands;
                for (const auto& c:compact) sum+=c.type+c.value;
                compact.clear();
            } else {
                old=pass.states;
                for (const auto& c:old) {
                    D3DRENDERSTATETYPE type;
                    if (effect_render_state(c.operation,type)) sum+=type+c.value;
                }
                old.clear();
            }
        }
        sums[packed]=sum;
        const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-t).count();
        if (trial>=2) printf("%s %.2f ns/pass\n",packed?"compact":"original",ns/500000.);
    }
    assert(sums[0] && sums[0]==sums[1]);
}
void test_owner() {
    auto& m=g_effect_meta[12];
    m.parsed=true;
    m.params.resize(1);
    g_effect_handles[27]={12,0,EffectHandleType::Parameter,&m};
    g_effect_meta.rehash(4096);
    const uint8_t bytes[]={9,1,2,4};
    assert(set_effect_param_value(12,27,bytes,4));
    assert(!set_effect_param_value(13,27,bytes,4));
    assert(set_effect_param_value(12,27,bytes+1,1));
    assert(m.params[0].read_value()==std::vector<uint8_t>({1,1,2,4}));
    g_effect_handles.erase(27);
    g_effect_meta.erase(12);
    assert(!set_effect_param_value(12,27,bytes,4));
}
void test_ui() {
    EffectMeta m;
    m.gfx=true;
    m.passes.resize(1);
    auto& states=m.passes[0].states;
    states={{8},{13},{146},{147}};
    m.params.resize(2);
    m.params[0].sampler_states={{164},{169}};
    states.push_back({8,0,0,47});
    m.params[0].sampler_states.push_back({169,0,0,91});
    for (int round=0;round<2;++round) {
        prepare_effect_commands(m);
        const auto& ops=m.passes[0].render_commands;
        assert(ops.size()==3 && ops[0].type==D3DRS_CULLMODE && ops[1].type==D3DRS_ALPHABLENDENABLE);
        assert(ops[2].type==ops[0].type && ops[2].value==47);
        const auto& tex=m.params[0].sampler_commands;
        assert(tex.size()==2 && tex[0].type==D3DSAMP_ADDRESSU+4 && tex[1].value==91);
    }
    states.pop_back();
    m.params[0].sampler_states.pop_back();
    EffectPassShaders p;
    Constant c{};
    c.resolved=true; c.set=RS_FLOAT4; c.parameter_index=0; c.reg=1; c.count=4;
    p.vertex_ctab.constants.push_back(c);
    p.pixel_pres=std::make_shared<Preshader>(Preshader{3});
    c.set=RS_SAMPLER; c.reg=2; c.texture_index=1;
    p.pixel_ctab.constants.push_back(c);
    EffectSnapshot snap;
    assert(snap.prepare(m,0,p));
    IDirect3DDevice9 d;
    d.fail=true;
    assert(!snap.capture(&d) && d.res.refs==0);
    d.fail=false;
    assert(snap.capture(&d) && d.res.refs==3);
    d.state[D3DRS_COLORWRITEENABLE]=15; d.state[D3DRS_STENCILENABLE]=1;
    d.state[D3DRS_CULLMODE]=2; d.state[D3DRS_ALPHABLENDENABLE]=1;
    d.sampler=0; d.vs=d.ps=0;
    assert(snap.restore(&d)==0 && !d.res.refs);
    assert(d.sampler==8 && d.vs==9 && d.ps==11);
    assert(d.state[D3DRS_COLORWRITEENABLE]==15 && d.state[D3DRS_STENCILENABLE]==1);
    assert(!d.state[D3DRS_CULLMODE] && !d.state[D3DRS_ALPHABLENDENABLE]);
    states.push_back({73});
    assert(!EffectSnapshot{}.prepare(m,0,p));
    states.pop_back();
    p.vertex_ctab.constants[0].set=RS_INT4;
    assert(!EffectSnapshot{}.prepare(m,0,p));
}
int main() {
    {
        PresResult cache;
        PresJob job{std::make_shared<Preshader>(),false,{0.f,1.f}};
        assert(!cache.matches(job));
        cache.remember(job);
        assert(cache.matches(job));
        job.inputs[0]=-0.f;
        assert(!cache.matches(job));
        job.inputs[0]=0.f;
        job.pres=std::make_shared<Preshader>();
        assert(!cache.matches(job));
        cache.key=job.pres.get(); // simulate allocator address reuse
        assert(!cache.matches(job));
        cache.remember(job);
        job.inputs.push_back(2.f);
        assert(!cache.matches(job));
    }
    test_ui(); test_owner();
    if (std::getenv("BENCH_EFFECT_COMMANDS")) bench_commands();
    d3d9::BoundTextures slots;
    for (unsigned reg : {0u,1u,15u,16u,257u}) {
        assert(!slots.unchanged(reg,0));
        assert(slots.unchanged(reg,0));
        assert(!slots.unchanged(reg,42));
        assert(slots.unchanged(reg,42));
    }
    slots.clear();
    assert(!slots.unchanged(0,42) && !slots.unchanged(257,42));
    std::weak_ptr<Preshader> weak;
    {
        EffectLease outer;
        outer.work->registers.assign(123,1);
        outer.work->jobs[1].pres=std::make_shared<Preshader>();
        weak=outer.work->jobs[1].pres;
        EffectLease inner;
        assert(outer.work!=inner.work && inner.work->registers.empty());
    }
    assert(weak.expired());
    {
        EffectLease reuse;
        assert(reuse.work->registers.empty() && reuse.work->registers.capacity()>=123);
    }
    EffectMeta m;
    m.params.resize(4);
    auto& a = m.params[0];
    auto& b = m.params[1];
    a.name = b.name = "tDiffuseMap";
    a.annotation = true;
    a.value = {1,2,3,4}; b.value = {5,6,7,8};
    a.shared = b.shared = std::make_shared<d3d9::SharedValue>();
    assert(a.read_value()[0] == 1 && b.read_value()[0] == 5);
    b.edit_value()[1] = 9;
    assert(a.read_value()[0] == 5 && a.read_value()[1] == 9);
    auto& sampler = m.params[2];
    sampler.name = "sDiffuseMapSampler"; sampler.type = 10;
    sampler.sampler_states.push_back({164,0,0,0,b.name});
    Constant binding{};
    binding.set = RS_SAMPLER; binding.name = sampler.name;
    resolve_binding(m, binding);
    assert(binding.parameter_index == 2 && binding.texture_index == 1);
    assert(sampler.sampler_states.front().operation==164);
    a.edit_value().resize(1152, 42);
    resolve_binding(m, binding);
    assert(m.params[binding.texture_index].read_value()[1151] == 42);
    assert(a.read_value().data() == b.read_value().data());
    assert(m.params[3].read_value().empty());

    unsigned tested = 0;
    for (int cls : {C_SCALAR, C_VECTOR, C_MATRIX_ROWS, C_MATRIX_COLUMNS})
    for (int rows = 1; rows <= 4; ++rows)
    for (int cols = 1; cols <= 4; ++cols)
    for (int elements : {1, 2, 24})
    for (int limit : {1, 4, 7, 128})
    for (bool floating : {true, false}) {
        if ((cls == C_SCALAR && cols > 1) || (cls <= C_VECTOR && rows > 1)) continue;
        Constant c{}; c.cls=cls; c.rows=rows; c.cols=cols; c.count=limit;
        std::vector<float> input(rows * cols * elements);
        std::vector<uint8_t> bytes(input.size() * 4);
        for (int i=0; i<int(input.size()); ++i) {
            int32_t v = i-64;
            input[i] = floating ? float(v)*0.125f : float(v);
            if (floating) std::memcpy(bytes.data()+i*4, &input[i], 4);
            else std::memcpy(bytes.data()+i*4, &v, 4);
        }
        auto ref = pack(c, input.data(), input.size());
        ref.resize(std::min(ref.size(), size_t(limit * 4)));
        std::vector<float> dst(4, 123);
        assert(append_registers(dst,c,bytes,floating) == ref.size()/4);
        assert(dst.size() == ref.size()+4 && dst[0] == 123);
        assert(!std::memcmp(dst.data()+4, ref.data(), ref.size()*4));
        c.reg=1;
        {
            RegisterPlan layout;
            Table tab;
            auto field=c;
            field.set=floating ? RS_FLOAT4 : RS_INT4;
            field.resolved=true; field.parameter_index=1;
            tab.constants.push_back(field);
            b.edit_value()=bytes;
            assert(layout.compile(m,tab,0)==floating);
            if (floating) {
                std::vector<float> fast(2048,55);
                assert(layout.pack(m,fast) && fast.size()==ref.size());
                assert(!std::memcmp(fast.data(),ref.data(),ref.size()*4));
                assert(layout.ranges.size()==1 && layout.ranges[0].reg==1);
                a.edit_value()[0]^=123;
                assert(layout.pack(m,fast) && std::memcmp(fast.data(),ref.data(),4));
                a.edit_value().resize(bytes.size()+4);
                assert(!layout.pack(m,fast) && fast.empty());
            }
        }
        std::vector<float> scratch;
        for (size_t room : {size_t(0),size_t(3),size_t(4),ref.size()+4}) {
            std::vector<float> got(4+room,123), expected=got;
            std::copy_n(ref.begin(),std::min(room,ref.size()),expected.begin()+4);
            gather_input(got,scratch,c,bytes,floating);
            assert(got==expected);
        }
        ++tested;
    }
    d3d9::FrameWindow w;
    uint64_t t = 1;
    assert(!w.record(t,0,0,false));
    for (unsigned i=1; i<=120; ++i) {
        t += i <= 114 ? 33000000 : 50000000;
        assert(w.record(t,1000000,i*325,false,t-11000000) == (i==120));
    }
    assert(w.percentile_ms(95)==33 && w.percentile_ms(99)==50 && w.missed==6);
    assert(w.over_25ms()==120);
    assert(w.draws==39000 && w.present==120000000);
    assert(w.split_frames==120 && w.draw_to_present==1200000000);
    assert(w.pre_draw+w.draw_to_present+w.present==w.total);
    assert(!w.record(t+33000000,1000000,39001,false) && w.n==1);
    assert(!w.split_frames && !w.pre_draw && !w.draw_to_present);
    assert(!w.record(t+34000000,500000,39001,false,t+33999999));
    assert(!w.record(t+35000000,0,39001,false,t+1) && !w.split_frames);
    assert(!w.record(t+50000000,1000000,39002,true));
    assert(!w.record(t+50000000000ull,0,39003,false) && w.n==0);
    t+=50000000000ull;
    for (unsigned i=0;i<120;++i) {
        t+=25000000+(i%2);
        assert(w.record(t,0,39003,false)==(i==119));
    }
    assert(w.over_25ms()==60 && !w.missed);
    printf("PASS: %u register layouts, shared values, cached bindings, UI snapshot/restore and frame timing\n",tested);
}
"""
with tempfile.TemporaryDirectory(dir=root / "build") as temp:
    path = Path(temp)
    (path / "test.cpp").write_text(code)
    subprocess.run(["g++", "-O2", "-std=gnu++17", "-I../../shims", "-I../../runtime/include", "test.cpp", "-o", "test.exe"],
                   cwd=path, check=True)
    subprocess.run([path / "test.exe"], cwd=path, check=True)
