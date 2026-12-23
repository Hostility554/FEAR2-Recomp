// A destroyed voice marked drain keeps playing its queued audio and leaves the mixer once empty.
#include "pcm_mixer.h"
#include <cassert>
#include <cstdio>
#include <vector>
int main() {
    pcm::Mixer mixer;
    auto ch = std::make_shared<pcm::Channel>(1, 16, 44100);
    std::vector<uint8_t> pcm16(44100 * 2);                     // 1 s of mono 16-bit
    for (size_t i = 0; i < pcm16.size(); i += 2) { pcm16[i] = 0x00; pcm16[i + 1] = 0x40; }   // +0.5 full scale
    assert(ch->put(pcm16.data(), unsigned(pcm16.size())));
    ch->start(true);
    mixer.attach(ch);
    std::vector<float> out(2 * 4410);
    for (int i = 0; i < 6; ++i) mixer.render(out.data(), 4410, 44100);  // 0.6 s played
    assert(ch->consumed.load() == 6u * 4410 * 2);
    ch->drain.store(true);                                    // guest DestroyVoice with 0.4 s left
    for (int i = 0; i < 4; ++i) {
        mixer.render(out.data(), 4410, 44100);
        assert(out[0] > 0.4f);                                // the tail is still audible
    }
    assert(ch->empty());
    mixer.render(out.data(), 4410, 44100);                    // empty + drain -> removed
    assert(ch.use_count() == 1);                              // the mixer no longer holds it
    assert(out[0] == 0.f);
    std::puts("PASS: drained voice plays its last 0.4 s, then leaves the mixer");
}
