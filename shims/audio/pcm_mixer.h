#pragma once
// The guest submits private PCM copies. The audio callback only reads host
// memory and pulls every playing voice on the same output sample clock.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace pcm {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
struct Stats {
    std::atomic<unsigned> starts{0}, peak{0}, delayUs{0}, gapUs{0}, late{0}, errors{0};
    std::atomic<unsigned> windowGapUs{0}, callbackUs{0}, pulls{0}, direct{0};
    static void high(std::atomic<unsigned>& dst, unsigned n) {
        auto prev=dst.load(std::memory_order_relaxed);
        while (n>prev && !dst.compare_exchange_weak(prev,n,std::memory_order_relaxed)) {}
    }
    static unsigned elapsed(Time start,Time end) {
        return end>start ? unsigned(std::chrono::duration_cast<std::chrono::microseconds>(end-start).count()) : 0;
    }
};

class Channel {
    // XAudio permits at most 64 queued buffers. Completed storage is
    // reclaimed by the submitting thread on its next GetState.
    struct Block {
        std::vector<uint8_t> data;
        uint32_t frames=0;
    };
    std::array<Block,64> buffers;
    uint64_t read=0, write=0, retired=0, reclaimed=0;
    std::mutex mu;
    const unsigned channels, bits, rate, stride;
    bool playing=false;
    Time ready{};
    uint64_t phase=0;
    static constexpr uint64_t unit=uint64_t(1)<<32;

    template<int Bits> static float sample(const uint8_t* p) {
        if constexpr (Bits==16) { int16_t v; std::memcpy(&v,p,2); return v*(1.f/32768.f); }
        if constexpr (Bits==8) return (int(p[0])-128)*(1.f/128.f);
        float v; std::memcpy(&v,p,4);
        return std::isfinite(v) ? v : 0;
    }

    template<int Bits, bool Mono>
    void add(float* dst, unsigned frames, uint64_t step, float volume) {
        const auto& b=buffers[read%64];
        const auto* base=b.data.data();
        const auto* next=read+1<write ? buffers[(read+1)%64].data.data() : base+(b.frames-1)*stride;
        const uint64_t limit=uint64_t(b.frames)<<32;
        constexpr int bytes=Bits/8;
        for (unsigned i=0;i<frames;++i, phase+=step) {
            const auto* p=base+(phase>>32)*stride;
            const auto* q=phase+unit<limit ? p+stride : next;
            const float f=uint32_t(phase)*(1.f/4294967296.f);
            auto lerp=[&](int offset) {
                const float a=sample<Bits>(p+offset);
                return a+f*(sample<Bits>(q+offset)-a);
            };
            float l=lerp(0),r=Mono ? l : lerp(bytes);
            if (!Mono && channels>2) {
                // Center to both speakers, then fold surround pairs into stereo.
                const float center=.7071f*lerp(2*bytes);
                l+=center; r+=center;
                for (unsigned c=4;c<channels;++c) (c&1 ? r : l)+=.5f*lerp(c*bytes);
            }
            dst[2*i]+=l*volume;
            dst[2*i+1]+=r*volume;
        }
    }

public:
    std::atomic<float> gain{1}, ratio{1};
    std::atomic<uint64_t> consumed{0};
    // Times the mixer found this playing voice empty after it had played data (mid-line underruns).
    std::atomic<unsigned> starved{0};
    // Set when the guest destroyed this voice but its last audio may finish (dialogue tails):
    // the mixer keeps playing it and drops the channel once it runs out.
    std::atomic<bool> drain{false};
    bool empty() { std::lock_guard lock(mu); return read==write; }
    Channel(unsigned ch,unsigned width,unsigned hz)
        : channels(ch),bits(width),rate(hz),stride(ch*width/8) {}

    void start(bool on) {
        std::lock_guard lock(mu);
        if (playing!=on) {
            playing=on;
            ready=(on && read<write) ? Clock::now() : Time{};
        }
    }
    void clear() {
        {
            std::lock_guard lock(mu);
            phase=read=retired=write=reclaimed=0;
            ready={};
            consumed.store(0,std::memory_order_relaxed);
        }
        for (auto& b:buffers) std::vector<uint8_t>().swap(b.data);
    }
    // Called only by the guest under voice_mu. Allocate/copy outside the
    // mix lock, then publish the filled block with a short critical section.
    bool put(const uint8_t* data, unsigned bytes) {
        if (!bytes || bytes%stride) return false;
        retire();
        std::vector<uint8_t> copy(data,data+bytes);
        std::lock_guard lock(mu);
        if (write-read>=buffers.size()) return false;
        if (playing && read==write) ready=Clock::now();
        auto& block=buffers[write++%64];
        block.frames=bytes/stride;
        block.data.swap(copy);
        return true;
    }
    // No guest calls, SDL calls or memory allocations while mixing.
    bool render(float* dst,unsigned n,unsigned outputRate,Time now,Stats& stats) {
        std::lock_guard lock(mu);
        if (!playing || read==write) {
            if (playing && retired) starved.fetch_add(1,std::memory_order_relaxed);
            return false;
        }
        if (ready!=Time{}) {
            ++stats.starts;
            Stats::high(stats.delayUs,Stats::elapsed(ready,now));
            ready={};
        }
        const auto step=std::max<uint64_t>(1,uint64_t(unit*double(rate)*ratio.load()/outputRate+.5));
        const float volume=gain.load();
        while (n && read<write) {
            const uint64_t limit=uint64_t(buffers[read%64].frames)<<32;
            if (phase<limit) {
                const unsigned take=unsigned(std::min<uint64_t>(n,1+(limit-phase-1)/step));
                if (!volume) phase+=take*step;
                else if (bits==16 && channels<=2 && step==unit && uint32_t(phase)==0) {
                    // Exact sample positions. Avoid resampling and reading the
                    // following block on same-rate effects and dialogue.
                    const auto* src=buffers[read%64].data.data()+(phase>>32)*stride;
                    if (channels==1) {
                        for (unsigned i=0;i<take;i++) {
                            const float v=sample<16>(src+2*i)*volume;
                            dst[2*i]+=v; dst[2*i+1]+=v;
                        }
                    } else {
                        for (unsigned i=0;i<2*take;i++) dst[i]+=sample<16>(src+2*i)*volume;
                    }
                    phase+=take*unit;
                    stats.direct.fetch_add(1,std::memory_order_relaxed);
                }
                else if (bits==16) {
                    if (channels==1) add<16,true>(dst,take,step,volume);
                    else add<16,false>(dst,take,step,volume);
                } else if (bits==8) {
                    if (channels==1) add<8,true>(dst,take,step,volume);
                    else add<8,false>(dst,take,step,volume);
                } else {
                    if (channels==1) add<32,true>(dst,take,step,volume);
                    else add<32,false>(dst,take,step,volume);
                }
                n-=take; dst+=2*take;
            }
            if (phase<limit) break;
            phase-=limit;
            retired+=buffers[read++%64].data.size();
        }
        if (read==write) phase=0;
        consumed.store(retired+(phase>>32)*stride,std::memory_order_release);
        return true;
    }
    void retire() {
        // Only completed blocks may be freed. Leave live and pending PCM alone.
        uint64_t done;
        { std::lock_guard lock(mu); done=read; }
        while (reclaimed<done) std::vector<uint8_t>().swap(buffers[reclaimed++%64].data);
    }
};

class Mixer {
    std::mutex mu;
    std::vector<std::shared_ptr<Channel>> voices, snapshot;
    Time last{};
    unsigned previousFrames=0;
    float trim=1;
public:
    Stats stats;
    Mixer() { voices.reserve(256); snapshot.reserve(256); }
    void attach(const std::shared_ptr<Channel>& v) {
        std::lock_guard lock(mu);
        voices.push_back(v);
    }
    void detach(const std::shared_ptr<Channel>& v) {
        v->start(false);
        std::lock_guard lock(mu);
        auto i=std::find(voices.begin(),voices.end(),v);
        if (i!=voices.end()) { i->swap(voices.back()); voices.pop_back(); }
    }
    void callback(unsigned frames,unsigned hz) {
        const auto now=Clock::now();
        if (previousFrames) {
            const auto gap=Stats::elapsed(last,now);
            Stats::high(stats.gapUs,gap);
            Stats::high(stats.windowGapUs,gap);
            if (uint64_t(gap)*hz>uint64_t(previousFrames)*1600000) ++stats.late;
        }
        last=now; previousFrames=frames;
    }
    void render(float* dst,unsigned frames,unsigned rate) {
        std::fill_n(dst,frames*2,0.f);
        {
            std::lock_guard lock(mu);
            snapshot=voices;
        }
        unsigned active=0;
        const auto now=Clock::now();
        bool drained=false;
        for (auto& v:snapshot) {
            active+=v->render(dst,frames,rate,now,stats);
            if (v->drain.load(std::memory_order_relaxed) && v->empty()) drained=true;
        }
        snapshot.clear();
        if (drained) {
            std::lock_guard lock(mu);
            voices.erase(std::remove_if(voices.begin(),voices.end(),[](const std::shared_ptr<Channel>& v) {
                return v->drain.load(std::memory_order_relaxed) && v->empty();
            }),voices.end());
        }
        Stats::high(stats.peak,active);
        // Mix first, then limit the stereo pair together. Never clip after
        // each gunshot or change the stereo balance during overlapping hits.
        float peak=1.f;
        for (unsigned i=0;i<frames*2;++i) peak=std::max(peak,std::abs(dst[i]));
        trim=std::min(1.f/peak,trim+float(frames)/(rate*.15f));
        if (trim<1.f) for (unsigned i=0;i<frames*2;++i) dst[i]*=trim;
    }
};
} // namespace pcm
