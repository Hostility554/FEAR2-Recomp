// Read-only buffered MMIO for RIFF streams at arbitrary file offsets.
#include "../vfs.h"
#include <cstdio>

namespace {
constexpr uint32_t buffer_size = 8192;
struct WaveFile {
    FILE* file = nullptr;
    uint32_t buffer = 0, base = 0, count = 0, cursor = 0;
    ~WaveFile() {
        if (file) std::fclose(file);
        if (buffer) rt::heap_free(buffer);
    }
    bool seek(uint64_t pos) {
        if (pos>INT32_MAX || std::fseek(file,long(pos),SEEK_SET)) return false;
        base=uint32_t(pos);
        count=cursor=0;
        return true;
    }
    bool refill() {
        if (!seek(uint64_t(base)+count)) return false;
        count=uint32_t(std::fread(rt::host_ptr(buffer),1,buffer_size,file));
        return count!=0;
    }
    void info(uint32_t p,uint32_t handle) {
        std::memset(rt::host_ptr(p),0,72);
        wr32(p,0x10000); wr32(p+20,buffer_size); wr32(p+24,buffer);
        wr32(p+28,buffer+cursor); wr32(p+32,buffer+count); wr32(p+36,buffer+buffer_size);
        wr32(p+40,base); wr32(p+44,base+count); wr32(p+68,handle);
    }
};
std::mutex wave_mu;
std::unordered_map<uint32_t,WaveFile> waves;
uint32_t wave_id=0xAC100000;
WaveFile* wave(uint32_t h) {
    auto it=waves.find(h);
    return it==waves.end()?nullptr:&it->second;
}
}
STDCALL(winmm, mmioOpenA, 3) {
    if (!a[0] || (a[2]&3)) return 0;
    auto path=vfs::host_path(a.str(0));
    FILE* f=std::fopen(path.c_str(),"rb");
    if (!f) return 0;
    std::lock_guard lock(wave_mu);
    auto& w=waves[++wave_id];
    w.file=f;
    w.buffer=rt::heap_alloc(buffer_size);
    if (!w.buffer) { waves.erase(wave_id); return 0; }
    return wave_id;
}
STDCALL(winmm, mmioClose, 2) {
    std::lock_guard lock(wave_mu);
    return waves.erase(a[0])?0:5;
}
STDCALL(winmm, mmioSeek, 3) {
    std::lock_guard lock(wave_mu);
    auto w=wave(a[0]);
    if (!w || a[2]>2) return UINT32_MAX;
    int64_t offset=int32_t(a[1]);
    if (a[2]==1) offset+=w->base+w->cursor;
    if (a[2]==2) {
        if (std::fseek(w->file,0,SEEK_END)) return UINT32_MAX;
        offset+=std::ftell(w->file);
    }
    return w->seek(offset)?w->base:UINT32_MAX;
}
STDCALL(winmm, mmioRead, 3) {
    std::lock_guard lock(wave_mu);
    auto w=wave(a[0]);
    if (!w || !a[1] || a[2]>INT32_MAX || !w->seek(w->base+w->cursor)) return UINT32_MAX;
    uint32_t n=std::fread(rt::host_ptr(a[1]),1,a[2],w->file);
    w->base+=n;
    return n;
}
STDCALL(winmm, mmioGetInfo, 3) {
    std::lock_guard lock(wave_mu);
    auto w=wave(a[0]);
    if (!w || !a[1]) return 5;
    w->info(a[1],a[0]);
    return 0;
}
STDCALL(winmm, mmioAdvance, 3) {
    std::lock_guard lock(wave_mu);
    auto w=wave(a[0]);
    if (!w || !a[1] || !w->refill()) return 0x105;
    w->info(a[1],a[0]);
    return 0;
}
STDCALL(winmm, mmioSetInfo, 3) {
    std::lock_guard lock(wave_mu);
    auto w=wave(a[0]);
    if (!w || !a[1]) return 5;
    uint32_t pos=rd32(a[1]+28)-w->buffer;
    if (pos>w->count) return 11;
    w->cursor=pos;
    return 0;
}
STDCALL(winmm, mmioDescend, 4) {
    std::lock_guard lock(wave_mu);
    auto w=wave(a[0]);
    const uint32_t d=a[1], parent=a[2];
    if (!w || !d) return 5;
    uint64_t pos=w->base+w->cursor;
    const uint64_t limit=parent?uint64_t(rd32(parent+12))+rd32(parent+4):INT32_MAX;
    while (pos+8<=limit && w->seek(pos)) {
        uint32_t id,size,type=0;
        if (std::fread(&id,4,1,w->file)!=1 || std::fread(&size,4,1,w->file)!=1) break;
        pos+=8;
        if (pos+size>limit) break;
        if (!(a[3]&16) || id==rd32(d)) {
            bool container=id==0x46464952 || id==0x5453494C;
            if (container && (size<4 || std::fread(&type,4,1,w->file)!=1)) break;
            wr32(d,id); wr32(d+4,size); wr32(d+8,type); wr32(d+12,uint32_t(pos)); wr32(d+16,0);
            w->base=uint32_t(pos)+(container?4:0);
            return 0;
        }
        pos+=size+(size&1);
    }
    return 0x110;
}
STDCALL(winmm, mmioAscend, 3) {
    std::lock_guard lock(wave_mu);
    auto w=wave(a[0]);
    if (!w || !a[1]) return 5;
    const uint32_t size=rd32(a[1]+4);
    return w->seek(uint64_t(rd32(a[1]+12))+size+(size&1))?0:0x107;
}
