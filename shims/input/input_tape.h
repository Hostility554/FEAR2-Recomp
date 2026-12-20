#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace switch_ui {
// One bounded, little-endian route. Only the input thread touches the samples.
struct InputTape {
    struct Sample {
        uint64_t buttons;
        int32_t lx,ly,rx,ry;
        uint32_t ms,reserved;
    };
    struct Header { uint32_t magic,count,duration,version; };
    static_assert(sizeof(Sample)==32 && sizeof(Header)==16);
    enum Mode { Idle, Recording, Playing, Manual };
    enum Result { None, Stored, WriteError, ReadError, Finished, Stopped };
    static constexpr uint32_t limit=300000, capacity=65536, magic=0x32525046;
    std::atomic<int> mode{Idle}, result{None};
    std::atomic<unsigned> seconds{0};
    std::vector<Sample> samples;
    uint64_t start=0, pausedAt=0;
    uint32_t duration=0, cursor=0;
    bool armed=false;
    static std::string path() {
        const char* dir=std::getenv("FEAR2_DATA_DIR");
        return dir && *dir ? std::string(dir)+"/input-route.bin" : "";
    }
    bool store() {
        const auto file=path(), tmp=file+".tmp", bak=file+".bak";
        if (file.empty() || samples.empty()) return false;
        auto* f=std::fopen(tmp.c_str(),"wb");
        if (!f) return false;
        Header h{magic,uint32_t(samples.size()),duration,1};
        bool ok=std::fwrite(&h,sizeof h,1,f)==1 &&
            std::fwrite(samples.data(),sizeof(Sample),h.count,f)==h.count;
        if (std::fclose(f) || !ok) return false;
        if (!std::rename(tmp.c_str(),file.c_str())) return true;
        std::remove(bak.c_str());
        if (std::rename(file.c_str(),bak.c_str())) return false;
        if (std::rename(tmp.c_str(),file.c_str())) {
            std::rename(bak.c_str(),file.c_str());
            return false;
        }
        std::remove(bak.c_str());
        return true;
    }
    bool read() {
        auto* f=std::fopen(path().c_str(),"rb");
        if (!f) return false;
        Header h{};
        bool ok=std::fread(&h,sizeof h,1,f)==1 && h.magic==magic && h.version==1 &&
            h.count && h.count<=capacity && h.duration && h.duration<=limit;
        if (ok) {
            samples.resize(h.count);
            ok=std::fread(samples.data(),sizeof(Sample),h.count,f)==h.count &&
               std::fgetc(f)==EOF && !std::ferror(f);
        }
        std::fclose(f);
        if (!ok || samples.front().ms) return false;
        uint32_t prev=0;
        for (const auto& s:samples) {
            if (s.ms<prev || s.ms>=h.duration || s.reserved) return false;
            for (auto axis:{s.lx,s.ly,s.rx,s.ry}) if (axis < -32768 || axis>32767) return false;
            prev=s.ms;
        }
        duration=h.duration;
        return true;
    }
    bool arm(Mode next) {
        if (mode!=Idle) return false;
        samples.clear();
        if (next==Playing && !read()) { result=ReadError; return false; }
        if (next==Recording) samples.reserve(capacity);
        cursor=0; seconds=0; armed=true; result=None; mode=next;
        return true;
    }
    // Physical Minus only. Recorded Minus events still reach the game.
    bool toggleManual(uint64_t now) {
        if (armed) return false;
        if (mode==Playing && now-start<duration) {
            pausedAt=now;
            seconds=unsigned((pausedAt-start)/1000);
            mode=Manual;
            return true;
        }
        if (mode==Manual) {
            start+=now-pausedAt;
            mode=Playing;
            return true;
        }
        return false;
    }
    void stop(uint64_t now, bool complete=false) {
        if (mode==Idle) return;
        if (mode==Recording && !samples.empty()) {
            duration=uint32_t(std::min<uint64_t>(limit,std::max<uint64_t>(samples.back().ms+1,now-start)));
            result=store() ? Stored : WriteError;
        } else result=complete ? Finished : Stopped;
        mode=Idle;
    }
    bool tick(uint64_t now,Sample& input) {
        if (armed) { start=now; armed=false; }
        if (mode==Manual) return true;
        const auto elapsed=now-start;
        seconds=unsigned(elapsed/1000);
        if (mode==Recording) {
            if (elapsed>=limit || samples.size()>=capacity) { stop(now); return false; }
            input.ms=uint32_t(elapsed);
            if (!samples.empty()) {
                const auto& s=samples.back();
                if (s.buttons==input.buttons && s.lx==input.lx && s.ly==input.ly &&
                    s.rx==input.rx && s.ry==input.ry) return true;
            }
            samples.push_back(input);
        } else if (mode==Playing) {
            if (elapsed>=duration) { stop(now,true); return false; }
            // Coalesce late analog updates, preserving short button transitions.
            bool edge=false;
            while (cursor+1<samples.size() && samples[cursor+1].ms<=elapsed) {
                if (samples[cursor+1].buttons!=samples[cursor].buttons) {
                    if (edge) break;
                    edge=true;
                }
                ++cursor;
            }
            input=samples[cursor];
        }
        return true;
    }
};
inline InputTape tape;
inline std::atomic<bool> controllerEnabled{true};
}
