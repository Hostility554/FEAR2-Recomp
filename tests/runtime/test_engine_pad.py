"""Run the Switch input pump against the project's lifted CLTInput code on a host."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "generated/src/gen_0015.c").read_text()
sdl = (root / "platform/sdl/sdl_main.cpp").read_text()
pump = sdl[sdl.index("bool controller_focus = true;"):].split("\n#endif\n\nvoid translate(", 1)[0]
names = "CA7E C754 C701 C71E C97C C7BA C8A9 CC3A CB92 CBCA B9A4 B654".split()
with tempfile.TemporaryDirectory(dir=root / "build") as tmp:
    path = Path(tmp)
    with (path / "devices.c").open("w") as f:
        f.write('#include "recomp/ops.h"\n#include <stdlib.h>\n')
        # No axis transforms or window geometry calls are expected in this fixture.
        for name in ["f_0046B880", "f_0046B4E1", "imp_user32_GetClientRect", "imp_user32_ClientToScreen"]:
            f.write(f"void {name}(X86* c) {{ abort(); }}\n")
        for suffix in names:
            start = src.index(f"void f_0046{suffix}(X86* c) {{")
            f.write(src[start:src.index("\n}", start)+2] + "\n")

        # Exercise the actual shot vector calculation. Supply a simulated target
        # and CRT math functions, retaining the native angle check and blend.
        f.write("""#include <math.h>
void recomp_div_error(X86* c, uint32_t addr){abort();}
void f_104B7092(X86* c){ST(0)=sqrt(ST(0)); c->esp+=4;}
void f_104B72AC(X86* c){ST(0)=acos(ST(0)); c->esp+=4;}
void imp_msvcr80_rand(X86* c){c->eax=16384; c->esp+=4;}
void f_1032B500(X86* c){wrf64(c->ecx+8,rdf64(c->esp+4)); c->esp+=12;}
void f_103877B0(X86* c){wr32(c->ecx+12,0);c->esp+=4;}
void f_10473940(X86* c){wr32(c->ecx+12,rd32(c->esp+4));c->esp+=8;}
void f_103AD580(X86* c){c->eax=rd32(0x56500); c->esp+=8;}
""")
        client = root / "generated-modules/gameclient/src"
        def emit(code):
            # Fit GameClient data in the small fixture, retaining real call sites.
            f.write(re.sub(r"0x10(4[C-F]|50)([0-9A-F]{4})u", r"0x\1\2u", code) + "\n")
        for file, name in [(root / "generated/src/gen_0010.c", "004489A6"),
                           (client / "gen_0000.c", "10301290"),
                           (client / "gen_0000.c", "103016B0"),
                           (client / "gen_0005.c", "10336A00"),
                           (client / "gen_0017.c", "103E0D10"),
                           (client / "gen_0005.c", "10336760"),
                           (client / "gen_0014.c", "103AC580"),
                           (client / "gen_0014.c", "103ABE40"),
                           (client / "gen_0019.c", "104116F0"),
                           (client / "gen_0026.c", "10472D40")]:
            code = file.read_text()
            start = code.index(f"void f_{name}(X86* c) {{")
            emit(code[start:code.index("\n}", start)+2])
        f.write('#include "aim_calls.h"\n')
        f.write("void test_register(X86* c){ f_104116F0(c); }\n")
        code = (client / "gen_0022.c").read_text()
        i = code.index("    /* 1042CD24: mov eax, [0x104FF338] */")
        j = code.index("L_1042D107:;", i)
        emit("void test_fire(X86* c){\nuint32_t cf=0,pf=0,af=0,zf=0,sf=0,of=0,fa=0,fb=0,fr=0;\n"
             + code[i:code.index("L_1042D052:;", i)] + code[j:code.index("\n}", j)+2])
    buttons = sorted(set(re.findall(r"HidNpadButton_\w+", pump)))
    (path / "pump.inc").write_text("enum { " + ",".join(
        f"{name}=1u<<{i}" for i, name in enumerate(buttons)) + " };\n" + pump)
    def run(*args):
        subprocess.run(args, cwd=path, check=True)
    run("gcc", "-I../../runtime/include", "-I../../shims/input",
        "-I../../generated-modules/gameclient/src", "-c", "devices.c")
    run("g++", "-std=gnu++17", "-I.", "-I../../runtime/include", "-I../../shims/input",
        "../../tests/runtime/test_engine_pad.cpp", "../../shims/input/engine_gamepad.cpp",
        "devices.o", "-o", "test.exe")
    # "L<n>" = new FEAR2_AIM_ASSIST_LEVEL preset; numbers = legacy FEAR2_AIM_ASSIST_PERCENT (kept exact).
    for setting, expected in [(None, 40), ("0", 0), ("50", 50), ("60", 60), ("120", 100), ("bad", 40), ("L2", 95)]:
        # LOW (L0) is covered by the overlay checks (15%, tracking off); its camera has no tracking to test.
        env = os.environ.copy()
        env.pop("FEAR2_AIM_ASSIST_PERCENT", None)
        env.pop("FEAR2_NATIVE_PAD", None)
        env.pop("FEAR2_DISABLE_AIM_SLOWDOWN", None)
        for key in ["FEAR2_AIM_ASSIST_LEVEL", "FEAR2_LOOK_SPEED", "FEAR2_AIM_TRACKING", "FEAR2_FPS_COUNTER", "FEAR2_LOOK_PERCENT", "FEAR2_FRAME_GENERATION","FEAR2_CPU_DETAIL","FEAR2_NATIVE_PHYSICS","FEAR2_ORIGINAL_COLLISION","FEAR2_CPU_MODE","FEAR2_GPU_CLOCK_MHZ","FEAR2_MOTION_BLUR","FEAR2_PHYSICS_RATE","FEAR2_PHYSICS_THREADS"]:
            env.pop(key, None)
        env["FEAR2_DATA_DIR"] = "."
        (path / "input-route.bin").write_bytes(b"invalid")
        config = path / "env.txt"
        config.write_text("# retain\nRECOMP_TRACE=0\nFEAR2_AIM_ASSIST_PERCENT=60")
        if setting is not None and setting.startswith("L"):
            env["FEAR2_AIM_ASSIST_LEVEL"] = setting[1:]
        elif setting is not None:
            env["FEAR2_AIM_ASSIST_PERCENT"] = setting
        subprocess.run([path / "test.exe", str(expected)], env=env, cwd=path, check=True)
        lines = config.read_text().splitlines()
        assert lines[:2]==["# retain", "RECOMP_TRACE=0"]
        level = 0 if expected <= 27 else 1 if expected <= 67 else 2
        assert lines[2:]==[f"FEAR2_AIM_ASSIST_LEVEL={level}",
                          "FEAR2_LOOK_SPEED=100", "FEAR2_FPS_COUNTER=1",
                          "FEAR2_NATIVE_PHYSICS=1", "FEAR2_CPU_DETAIL=1", "FEAR2_CPU_MODE=1", "FEAR2_GPU_CLOCK_MHZ=0", "FEAR2_MOTION_BLUR=0", "FEAR2_PHYSICS_RATE=0", "FEAR2_PHYSICS_THREADS=0"], lines
