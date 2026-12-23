// Standalone host checks. Use a simulated device clock, no audio hardware.
#include "../../shims/audio/pcm_mixer.h"
#include <cassert>
#include <cstdio>
#include <thread>

int main() {
    using pcm::Channel;
    pcm::Mixer mix;
    float out[1024];
    auto pull=[&](unsigned n,unsigned hz=48000) {
        mix.render(out,n,hz);
        bool any=false;
        for (unsigned i=0;i<2*n;++i) {
            assert(std::isfinite(out[i]) && std::abs(out[i])<=1.000001f);
            any|=out[i]!=0;
        }
        return any;
    };
    // One new independent effect every 50 ms for a minute. Voices overlap
    // for 250 ms each. All effects must start in their first output period.
    std::vector<int16_t> shot(12000,15000);
    std::vector<std::shared_ptr<Channel>> active;
    const auto begin=pcm::Clock::now();
    for (unsigned tick=0;tick<12000;++tick) {
        if (tick%10==0) {
            auto v=std::make_shared<Channel>(1,16,48000);
            mix.attach(v);
            v->start(true);
            assert(v->put(reinterpret_cast<uint8_t*>(shot.data()),unsigned(shot.size()*2)));
            active.push_back(v);
        }
        assert(pull(240));
        if (tick%10==0) assert(active.back()->consumed==480);
        if (active.front()->consumed==shot.size()*2) {
            mix.detach(active.front());
            active.erase(active.begin());
        }
        assert(active.size()<=5);
    }
    assert(mix.stats.starts==1200 && mix.stats.peak==5);
    for (auto& v:active) v->start(false);
    assert(!pull(512));
    for (auto& v:active) mix.detach(v);
    for (unsigned n=0;n<400;++n) assert(!pull(512));
    printf("PASS: 1200 staggered shots, 60 simulated seconds, immediate stop, no replay (%.1f ms host elapsed)\n",
        std::chrono::duration<double,std::milli>(pcm::Clock::now()-begin).count());

    auto v=std::make_shared<Channel>(1,16,22050);
    mix.attach(v);
    std::vector<int16_t> sound(22050,10000);
    assert(v->put(reinterpret_cast<uint8_t*>(sound.data()),44100));
    assert(!pull(512));
    v->start(true);
    for (int i=0;i<50;++i) assert(pull(480));
    assert(v->consumed>=22048 && v->consumed<=22050);
    v->start(false);
    const auto before=v->consumed.load();
    assert(!pull(512) && before==v->consumed);
    v->ratio=2.f;
    v->start(true);
    for (int i=0;i<25;++i) assert(pull(480));
    assert(v->consumed>=44098);
    pull(1); assert(v->consumed==44100 && !pull(1));
    v->clear();
    assert(v->consumed==0);
    mix.detach(v);

    for (unsigned ch : {1u,2u}) {
        auto direct=std::make_shared<Channel>(ch,16,44100);
        pcm::Stats stats;
        int16_t samples[]={-32768,32767,16384,-16384,0,12,-14,937};
        for (int i=0;i<2;i++) assert(direct->put(reinterpret_cast<uint8_t*>(samples),sizeof(samples)));
        direct->start(true);
        direct->gain=.5f;
        std::fill_n(out,32,0.f);
        assert(direct->render(out,16/ch,44100,pcm::Clock::now(),stats));
        for (unsigned i=0;i<16/ch;i++)
            for (unsigned lane=0;lane<2;lane++)
                assert(out[2*i+lane]==samples[(ch*i+(ch==2?lane:0))%8]/65536.f);
        assert(direct->consumed==32 && stats.direct==2);
        assert(direct->put(reinterpret_cast<uint8_t*>(samples),sizeof(samples)));
        direct->ratio=.5f;
        assert(direct->render(out,1,44100,pcm::Clock::now(),stats));
        direct->ratio=1;
        assert(direct->render(out,1,44100,pcm::Clock::now(),stats));
        assert(stats.direct==2); // fractional phase must still interpolate
    }
    puts("PASS: 44.1 kHz direct mono/stereo, block boundaries and fractional phase");

    auto stereo=std::make_shared<Channel>(2,32,44100);
    float input[2]={.5f,-.25f};
    for (int i=0;i<64;++i) assert(stereo->put(reinterpret_cast<uint8_t*>(input),8));
    assert(!stereo->put(reinterpret_cast<uint8_t*>(input),8));
    stereo->start(true); mix.attach(stereo);
    assert(pull(64,44100));
    for (int i=0;i<64;++i) assert(out[2*i]==.5f && out[2*i+1]==-.25f);
    assert(stereo->consumed==512);
    stereo->retire();
    assert(stereo->put(reinterpret_cast<uint8_t*>(input),8));
    stereo->clear();
    assert(!pull(1));
    mix.detach(stereo);
    puts("PASS: stereo, rate conversion, mid-stream pitch, pause/resume, ring limit and flush");

    std::atomic<bool> done{false};
    std::thread output([&] { while (!done) { pull(256); std::this_thread::yield(); } });
    for (int i=0;i<4000;++i) {
        auto c=std::make_shared<Channel>(1,16,44100);
        mix.attach(c);
        assert(c->put(reinterpret_cast<uint8_t*>(shot.data()),2048));
        c->start(true);
        c->gain=.6f;
        c->retire();
        if (i%3==0) c->clear();
        mix.detach(c);
    }
    done=true; output.join();
    assert(!pull(512));
    puts("PASS: 4000 concurrent attach/start/retire/detach cycles");
}
