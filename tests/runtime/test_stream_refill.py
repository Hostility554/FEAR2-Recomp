"""Run the game's lifted stream poll, refill and buffer-end callback with a simulated SDL sink."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root/"generated/src/gen_0045.c").read_text()
audio = (root/"shims/audio/xaudio2.cpp").read_text()
def extract(name):
    i = src.index(f"void f_0060{name}(X86* c) {{")
    return src[i:src.index("\n}", i)+2]+"\n"
def part(a,b):
    i=audio.index(a)
    return audio[i:audio.index(b,i)]

with tempfile.TemporaryDirectory(dir=root/"build") as tmp:
    p=Path(tmp)
    (p/"lift.c").write_text('#include "recomp/ops.h"\nvoid f_00608028(X86*);\n'+
        "".join(map(extract,["5469","5496","55E5","80DB"])))
    (p/"voice.inc").write_text(part("std::atomic<pcm::Mixer*> mix_bus", "// SDL device")+
        part("struct VoiceLock", "#if defined(__SWITCH2__)\nvoid SDLCALL")+
        part("void SDLCALL mix_request(", "\n#endif")+
        part("uint32_t flush_voice(", "// IXAudio2Voice 2.3 starts")+
        part("uint32_t create_voice(", "uint32_t create_mix_voice("))
    def run(*args):
        subprocess.run(args,cwd=p,check=True)
    run("gcc","-I../../runtime/include","-c","lift.c")
    run("g++","-std=gnu++17","-I.","-I../../runtime/include","-I../../shims",
        "../../tests/runtime/test_stream_refill.cpp","lift.o","-o","test.exe")
    for legacy in (True,False):
        env=os.environ.copy()
        env.pop("FEAR2_DISABLE_STREAM_REFILL",None)
        if legacy: env["FEAR2_DISABLE_STREAM_REFILL"]="1"
        for output in ("legacy","mixer"):
            subprocess.run([p/"test.exe",output],cwd=p,check=True,env=env)
