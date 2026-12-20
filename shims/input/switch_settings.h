#pragma once
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include "../d3d9/capture.h"
#include "input_tape.h"

namespace switch_ui {
// One input-thread writer. The game and render threads only read the model.
enum Row { Aim, Tracking, Look, Counter, Generation, Controller, RecordRoute, ReplayRoute, Dump, RowCount };
inline std::atomic<bool> generation{false};
inline std::atomic<int> aim{95}, look{100}, selected{Aim};
inline std::atomic<bool> tracking{true}, counter{false}, open{false}, consuming{false};
enum Notice { None, Saved, SaveFailed, Busy, Captured, CaptureFailed, GenerationFailed };
inline std::atomic<int> notice{None};

inline int setting(const char* key, int fallback, int lo, int hi) {
    const char* value=std::getenv(key);
    if (!value) return fallback;
    char* end=nullptr;
    const long n=std::strtol(value,&end,10);
    return end==value || *end ? fallback : int(std::clamp(n,long(lo),long(hi)));
}
inline void load() {
    aim=setting("FEAR2_AIM_ASSIST_PERCENT",95,0,100);
    tracking=setting("FEAR2_AIM_TRACKING",!std::getenv("FEAR2_DISABLE_AIM_SLOWDOWN"),0,1);
    look=setting("FEAR2_LOOK_PERCENT",100,50,200);
    counter=setting("FEAR2_FPS_COUNTER",0,0,1);
    generation=setting("FEAR2_FRAME_GENERATION",0,0,1);
}

// Save only on close. Keep comments, unrelated options and the original file
// until the entire replacement is on disk. FAT rename may reject an existing file.
inline bool save() {
    const char* dir=std::getenv("FEAR2_DATA_DIR");
    if (!dir || !*dir) return false;
    const std::string path=std::string(dir)+"/env.txt", tmp=path+".quick-settings.tmp", bak=path+".quick-settings.bak";
    const char* keys[]={"FEAR2_AIM_ASSIST_PERCENT=","FEAR2_AIM_TRACKING=",
                        "FEAR2_LOOK_PERCENT=","FEAR2_FPS_COUNTER=","FEAR2_FRAME_GENERATION="};
    const int values[]={aim.load(),tracking.load(),look.load(),counter.load(),generation.load()};
    std::string old, result;
    auto* f=std::fopen(path.c_str(),"rb");
    const bool existed=f!=nullptr;
    if (!f && errno!=ENOENT) return false;
    if (f) {
        char buf[512];
        while (auto n=std::fread(buf,1,sizeof(buf),f)) old.append(buf,n);
        const bool error=std::ferror(f);
        if (std::fclose(f) || error) return false;
    }
    for (size_t i=0;i<old.size();) {
        size_t j=old.find('\n',i);
        j=j==std::string::npos ? old.size() : j+1;
        bool owned=false;
        for (auto key:keys) if (old.compare(i,std::char_traits<char>::length(key),key)==0) owned=true;
        if (!owned) result.append(old,i,j-i);
        i=j;
    }
    if (!result.empty() && result.back()!='\n') result+='\n';
    static_assert(std::size(keys)==std::size(values));
    for (size_t i=0;i<std::size(keys);++i) result+=keys[i]+std::to_string(values[i])+"\n";
    if (old==result) return true;
    f=std::fopen(tmp.c_str(),"wb");
    if (!f) return false;
    const bool wrote=std::fwrite(result.data(),1,result.size(),f)==result.size();
    if (std::fclose(f) || !wrote) return false;
    if (!std::rename(tmp.c_str(),path.c_str())) return true;
    if (!existed || (std::remove(bak.c_str()) && errno!=ENOENT) ||
        std::rename(path.c_str(),bak.c_str())) return false;
    if (std::rename(tmp.c_str(),path.c_str())) {
        std::rename(bak.c_str(),path.c_str());
        return false;
    }
    std::remove(bak.c_str());
    return true;
}

struct Controls {
    bool chord=false, draining=false, dirty=false, wasA=false, wasB=false;
    int direction=0;
    uint64_t repeat=0;

    void close() {
        open=false;
        draining=true;
        if (dirty) {
            dirty=!save();
            notice=dirty ? SaveFailed : Saved;
        }
    }
    // Consume both halves of the chord, even if they are released in
    // different polls. Require neutral controls before returning input.
    bool poll(uint64_t now, bool connected, bool plus, bool minus, bool neutral,
              int dir, bool a, bool b) {
        if (!connected) {
            tape.stop(now);
            if (open) close();
            chord=false;
            draining=false;
            return false;
        }
        const bool accept=a && !wasA, cancel=b && !wasB;
        wasA=a; wasB=b;
        if (chord) {
            chord=plus || minus;
            if (!chord && neutral) draining=false;
            return true;
        }
        if (draining) {
            if (neutral) draining=false;
            return true;
        }
        if (plus && minus) {
            chord=true;
            direction=0;
            if (open) close();
            else {
                tape.result=InputTape::None;
                tape.stop(now);
                selected=Aim; notice=None; open=true;
            }
            return true;
        }
        if (!open) return false;
        if (cancel) { close(); return true; }
        if (accept && (selected==RecordRoute || selected==ReplayRoute)) {
            if (tape.arm(selected==RecordRoute ? InputTape::Recording : InputTape::Playing)) {
                if (selected==RecordRoute) controllerEnabled=true;
                close();
            }
            return true;
        }
        if (accept && selected==Dump) {
            close();
            if (!shim::request_gpu_dump()) notice=Busy;
            return true;
        }
        const bool step=dir && (dir!=direction || now>=repeat);
        if (step) repeat=now+(dir!=direction ? 360 : 110);
        const bool edge=dir!=direction;
        direction=dir;
        if (step && (dir==1 || dir==-1)) {
            selected=(selected.load()+dir+RowCount)%RowCount;
        } else if ((step || accept) && selected==Controller) {
            if (edge || accept) controllerEnabled=accept ? !controllerEnabled.load() : dir==2;
        } else if ((step || accept) && selected<Controller) {
            const int sign=dir==-2 ? -1 : 1;
            auto change=[&](std::atomic<int>& value,int lo,int hi) {
                const int before=value.load();
                value=accept && before==hi ? lo : std::clamp(before+5*sign,lo,hi);
            };
            if (selected==Aim) change(aim,0,100);
            if (selected==Look) change(look,50,200);
            if (selected==Tracking && (edge || accept)) tracking=!tracking;
            if (selected==Counter && (edge || accept)) counter=!counter;
            if (selected==Generation && (edge || accept))
                generation=accept ? !generation.load() : dir==2;
            dirty=true;
        }
        return true;
    }
};
} // namespace switch_ui
