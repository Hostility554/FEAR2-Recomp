"""Run the actual draw scope against a fake device and captured shader pairs."""
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[2]
dumps = [Path(arg).resolve() for arg in sys.argv[1:]]
assert dumps
bridge = (root / "shims/d3d9/bridge.cpp").read_text()
effects = (root / "shims/d3dx9/d3dx9.cpp").read_text()
reset = bridge[bridge.index("void reset_scene_bias("):bridge.index("#endif",bridge.index("void reset_scene_bias("))]
restore = effects[effects.index("HRESULT apply_effect_block("):effects.index("// BeginPass applies the whole pass.")]
scope = bridge[bridge.index("struct DecalDepthScope {"):bridge.index("void dev_draw_indexed_primitive(X86* c) {")]
code = r"""
#include "d3d9/decal_depth.h"
#include <cassert>
#include <fstream>
#include <iterator>
#include <iostream>
#include <vector>
#include <string>
using DWORD = uint32_t;
using HRESULT = int;
#define __SWITCH2__ 1
enum { D3DCLEAR_TARGET=1, D3DCLEAR_ZBUFFER=2, D3DCLEAR_STENCIL=4 };
#define FAILED(x) ((x)<0)
#define SUCCEEDED(x) ((x)>=0)
namespace rt { void log(const char*) {} }
enum { D3DRS_DEPTHBIAS, D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC,
       D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_SLOPESCALEDEPTHBIAS };
struct IDirect3DPixelShader9 { int refs = 0; void Release() { --refs; } };
struct IDirect3DDevice9 {
    DWORD states[8] = {0xbf000000u,1,0,4,1,1,3,0};
    IDirect3DPixelShader9 pixel;
    int GetPixelShader(IDirect3DPixelShader9** out) { ++pixel.refs; *out=&pixel; return 0; }
    int GetRenderState(int k, DWORD* out) { *out=states[k]; return 0; }
    int SetRenderState(int k, DWORD v) { states[k]=v; return 0; }
};
struct IDirect3DStateBlock9 {
    IDirect3DDevice9* d;
    DWORD bias;
    int Apply() { d->states[0]=bias; d->states[7]=0; d->states[4]=1; return 0; }
};
""" + reset + restore + scope + r"""
std::vector<uint8_t> read(std::string name) {
    std::ifstream in(name, std::ios::binary);
    assert(in);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
int main() {
    for (auto pair : {std::pair{"9379ae770534.vs","3dc5d65d8b1f.ps"},
                      std::pair{"de06623ad6f5.vs","7c43d7500a9e.ps"}}) {
        if (!std::ifstream(pair.first) || !std::ifstream(pair.second)) continue;
        auto vs=read(pair.first), ps=read(pair.second);
        auto match=[&] { return d3d9::world_decal(vs.data(),vs.size(),ps.data(),ps.size()); };
        assert(match());
        ps[8]^=1; assert(!match());
        if (std::ifstream("49a68aa7bdfe.ps")) { ps=read("49a68aa7bdfe.ps"); assert(!match()); }
    }
    IDirect3DDevice9 d;
    constexpr DWORD player=0xbf000000u, one=0x3f800000u;
    for (DWORD saved : {0u, player}) for (DWORD current : {0u, player, 0xb4400000u}) {
        IDirect3DStateBlock9 block{&d, saved};
        d.states[0]=current; d.states[7]=one; d.states[4]=0;
        assert(!apply_effect_block(&d, &block));
        assert(d.states[0]==current && d.states[7]==one && d.states[4]==1);
    }
    d.states[0]=player;
    reset_scene_bias(&d,0,7,one); assert(d.states[0]==player); // nonzero slope
    d.states[7]=0;
    reset_scene_bias(&d,1,7,one); assert(d.states[0]==player);
    reset_scene_bias(&d,0,7,0); assert(d.states[0]==player);
    for (DWORD flags : {1u,6u,7u}) {
        reset_scene_bias(&d,0,flags,one);
        assert(d.states[0]==(flags==7 ? 0u : player));
    }
    d.states[0]=0xb4400000u;
    reset_scene_bias(&d,0,7,one); assert(d.states[0]==0xb4400000u);
    d.states[0]=player;
    auto check=[&](bool expected) {
        const auto bias=d.states[0];
        { DecalDepthScope guard(&d); assert(d.states[0]==(expected ? 0 : bias)); }
        assert(d.states[0]==bias && !d.pixel.refs);
    };
    check(false);
    using d3d9::DepthPass;
    d3d9::active_depth={&d.pixel, DepthPass::Decal};
    check(true);
    for (int k=0;k<7;++k) { d.states[k]^=1; check(false); d.states[k]^=1; }
    d.states[5]=5; d.states[6]=2; check(false);
    float clip[16]{};
    clip[15]=128;
    assert(!d3d9::remote_sight(nullptr,64) && !d3d9::remote_sight(clip,60));
    clip[15]=INFINITY; assert(!d3d9::remote_sight(clip,64));
    for (auto kind : {DepthPass::Light, DepthPass::Sight}) {
        d3d9::active_depth={&d.pixel,kind};
        d.states[5]=kind==DepthPass::Light ? 2 : 5;
        check(true);
        for (int k=0;k<7;++k) { d.states[k]^=1; check(false); d.states[k]^=1; }
        d3d9::active_depth.pixel=&d; check(false);
    }
    d3d9::active_depth={&d.pixel,DepthPass::Water};
    d.states[5]=5; d.states[6]=6;
    d.states[0]=0; check(false); // ordinary water in frames 18053 and 20694
    d.states[0]=0xbf000000u;
    check(true);
    for (int k=0;k<7;++k) { d.states[k]^=1; check(false); d.states[k]^=1; }
    d3d9::active_depth.pixel=&d; check(false);
    std::string vertex,pixel;
    int expected, count=0, changed=0;
    while (std::cin >> vertex >> pixel >> clip[15] >> expected) {
        for (int k=0;k<7;++k) std::cin >> d.states[k];
        assert(std::cin);
        auto vs=read(vertex+".vs"), ps=read(pixel+".ps");
        auto kind=d3d9::light_pass(vs.data(),vs.size(),ps.data(),ps.size());
        if (d3d9::pool_refraction(vs.data(),vs.size(),ps.data(),ps.size())) {
            kind=DepthPass::Refraction;
            ps[8]^=1;
            assert(!d3d9::pool_refraction(vs.data(),vs.size(),ps.data(),ps.size()));
        }
        if (d3d9::pool_surface(vs.data(),vs.size(),ps.data(),ps.size())) {
            kind=DepthPass::Water;
            ps[8]^=1;
            assert(!d3d9::pool_surface(vs.data(),vs.size(),ps.data(),ps.size()));
        }
        if (kind==DepthPass::Sight && !d3d9::remote_sight(clip,64)) kind=DepthPass::None;
        d3d9::active_depth={kind==DepthPass::None ? nullptr : &d.pixel,kind};
        check(expected!=0);
        ++count; changed+=expected;
    }
    printf("PASS: original decals, bias restoration, %d draws, %d depth adjustments\n",count,changed);
}
"""
with tempfile.TemporaryDirectory(dir=root / "build") as tmp:
    path = Path(tmp)
    (path / "test.cpp").write_text(code)
    subprocess.run(["g++","-std=gnu++17","-I../../shims","-I../../runtime/include",
                    "test.cpp","-o","test.exe"], cwd=path, check=True)
    # Known problem draws from the seven 08:04 captures. Keep all other
    # biased passes (including the player's sight and opaque gun) intact.
    affected = {11289:{6769,6801}, 11426:{6439,6453}, 21204:{4472},
                22744:{9127}, 23128:{5843},
                23386:{8794,8814,8853,8867,8887,8902,8993},
                23981:{8310,8339,8359,8413}, 15613:{7037}, 15822:{6870},
                21612:set(), 21950:set(), 27526:{7684,7704}, 27671:{7435}}
    for dump in dumps:
        frame = int((dump/"capture.txt").read_text().splitlines()[0].split()[1])
        rows = []
        if frame in {12677,12887,18053,20694}:
            # Recheck every distinct shader pair against the pool signature
            # with identical water render state, including the two dry scenes.
            water = {18053:5273, 20694:1901}.get(frame)
            seen = set()
            for line in (dump/"draws.txt").read_text().splitlines():
                pair = re.search(r" shaders ([a-f0-9]{12})/([a-f0-9]{12}) ",line)
                if not pair or not line.startswith("draw "):
                    continue
                vs,ps = pair.groups()
                num = int(line.split()[1])
                if num == water:
                    assert "z en1 wr0 fn4 " in line and "blend en1 5/6 " in line and "bias 0 slope 0 " in line
                if (vs,ps) not in seen or num == water:
                    rows.append(f"{vs} {ps} 0 0 0 1 0 4 1 5 6")
                seen.add((vs,ps))
            assert rows and (("78b9371de1e8","254b039e488d") in seen)==(water is not None)
        if frame in affected:
            seen = set()
            w = 0.0
            lines = (dump/"draws.txt").read_text().splitlines()
            if frame in (21612,21950,27526,27671):
                # The capture records the first draw's bias, not the bias
                # before Clear. Check the evidence for a stale scene start.
                first = next(l for l in lines if l.startswith("draw "))
                assert next(l for l in lines if l.startswith("clear ")).startswith(
                    "clear rects 0 flags 7 color 00000000 z 1 stencil 0")
                assert (" bias -0.5 slope 0 " in first) == (frame in (21612,27526))
                zbuf = next(dump.glob("*960x540_fmt114.raw")).read_bytes()
                def depth(x,y):
                    return struct.unpack_from("<f",zbuf,4*(960*y+x))[0]
                if frame == 21612:
                    assert 400 < depth(250,344) < depth(340,344) < 420
                if frame == 21950:
                    assert depth(425,255) < 230 < 450 < depth(390,255)
                if frame == 27526:
                    assert all(depth(x,300)==0 for x in range(960))
                    assert all(depth(x,342)>0 for x in range(960))
                if frame == 27671:
                    assert all(depth(x,245)>0 for x in range(960))
            for line in lines:
                if "setvalue k_mObjectToClip " in line:
                    w = float(line.split()[-1])
                if not line.startswith("draw ") or (" bias -" not in line and frame not in (15613,15822,21612,21950,27526,27671)):
                    continue
                num = int(line.split()[1])
                vs,ps = line.split(" shaders ")[1].split()[0].split("/")
                if not re.fullmatch(r"[a-f0-9]{12}",vs) or not re.fullmatch(r"[a-f0-9]{12}",ps):
                    continue
                bias = struct.unpack("<I",struct.pack("<f",float(line.split(" bias ")[1].split()[0])))[0]
                z = re.search(r" z en(\d+) wr(\d+) fn(\d+)",line).groups()
                blend = re.search(r" blend en(\d+) (\d+)/(\d+)",line).groups()
                rows.append(" ".join(map(str,[vs,ps,w,int(num in affected[frame]),bias,*z,*blend])))
                seen.add(num)
            assert affected[frame] <= seen
        subprocess.run([path / "test.exe"], cwd=dump / "shaders", input="\n".join(rows),
                       text=True,check=True)
