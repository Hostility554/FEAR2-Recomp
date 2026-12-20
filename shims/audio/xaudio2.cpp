// Guest COM activation for the audio initialization paths used by FEAR2.
// XAudio2 2.3 source voices feed uncompressed samples to SDL.
// Streamed voices use the engine's OnBufferEnd callback for double buffering.
// Routing, effects, looping and other guest callbacks are still unimplemented.
#include <cstdlib>
#include <SDL3/SDL.h>
#include <condition_variable>
#include <deque>
#include <thread>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <algorithm>
#include <cstring>

#include "../guest_com.h"
#include "pcm_mixer.h"
#include "recomp/stall_ticks.h"

using namespace shim;

namespace {

constexpr uint32_t kSOk = 0;
constexpr uint32_t kENoInterface = 0x80004002u;
constexpr uint32_t kEInvalidArg = 0x80070057u;
constexpr uint32_t kDsErrUnsupported = 0x88780032u;

uint32_t ok(X86*, const Args&) { return kSOk; }
uint32_t get_volume(X86*, const Args& a);
uint32_t get_channel_volumes(X86*, const Args& a);

uint32_t get_frequency_ratio(X86*, const Args& a);
uint32_t get_effect_state(X86*, const Args& a);

uint32_t get_voice_details(X86*, const Args& a);

uint32_t get_device_count(X86*, const Args& a) {
    if (!a[1]) return kEInvalidArg;
    wr32(a[1], 1);
    return kSOk;
}

uint32_t get_device_details(X86*, const Args& a) {
    const uint32_t dst = a[2];
    if (!dst) return kEInvalidArg;

    // XAUDIO2_DEVICE_DETAILS: two 256-WCHAR strings, role, and a
    // WAVEFORMATEXTENSIBLE output format.
    std::memset(rt::host_ptr(dst), 0, 1068);
    const char16_t name[] = u"Switch 2 Audio";
    for (uint32_t i = 0; i < sizeof(name) / sizeof(name[0]); ++i) wr16(dst + 512 + 2 * i, name[i]);

    const uint32_t f = dst + 1028;
    wr16(f + 0, 0xFFFE);  // WAVE_FORMAT_EXTENSIBLE
    wr16(f + 2, 2);
    wr32(f + 4, 48000);
    wr32(f + 8, 192000);
    wr16(f + 12, 4);
    wr16(f + 14, 16);
    wr16(f + 16, 22);
    wr16(f + 18, 16);
    wr32(f + 20, 3);      // front-left | front-right
    static constexpr uint8_t kPcmSubtype[16] = {1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71};
    std::memcpy(rt::host_ptr(f + 24), kPcmSubtype, sizeof(kPcmSubtype));
    return kSOk;
}

// The mix bus lives as long as the SDL device. Render timing reads only
// the published pointer and atomics, never the guest voice map.
std::atomic<pcm::Mixer*> mix_bus{nullptr};
struct BufferEnd {
    uint64_t bytes;
    uint32_t context;
};
struct Source {
    SDL_AudioSpec spec{};
    SDL_AudioStream* stream = nullptr;
    std::shared_ptr<pcm::Channel> channel;
    float ratio = 1.f;
    uint32_t stride = 0;
    float gain = 1.0f;
    bool started = false;
    bool failed = false;
    uint64_t submitted = 0;
    std::deque<BufferEnd> ends;

    uint32_t callback = 0;
    uint32_t completions = 0;

    // The audio worker polls GetState before trying to fill the other half
    // (608230 -> 6055E5 -> 6080DB). OnBufferEnd advances context+138.
    // Only invoke this known leaf under voice_mu: it writes the ring state
    // and never calls back into audio. No guest calls on SDL threads.
    void complete(X86* cpu, uint32_t voice, uint32_t context) {
        if (!callback || !rt::guest_span_backed(context, 0x141) ||
            rd32(context + 0xdc) != voice) return;
        X86 local = *cpu;
        rt::invoke(&local, 0x00605496u, {callback, context}, true);
        ++completions;
    }

    uint64_t consumed(X86* cpu, uint32_t voice) {
        uint64_t done;
        if (channel) {
            done=channel->consumed.load(std::memory_order_acquire);
            if (!ends.empty() && ends.front().bytes<=done) channel->retire();
        } else {
            const int queued = SDL_GetAudioStreamQueued(stream);
            if (queued < 0 || uint64_t(queued) > submitted) return 0;
            done = submitted - queued;
        }
        while (!ends.empty() && ends.front().bytes <= done) {
            const auto context = ends.front().context;
            ends.pop_front();
            complete(cpu, voice, context);
        }
        return done;
    }
};
std::mutex voice_mu;
std::unordered_map<uint32_t, Source> sources;

// SDL device and source state are initialized under the guest voice lock.
SDL_AudioDeviceID g_device = 0;
SDL_AudioSpec g_device_spec{};

// Serialize guest bookkeeping separately from the audio callback. Include
// both waiting for voice_mu and executing the operation in render-thread timing.
struct VoiceLock {
#if defined(__SWITCH2__)
    rt::StallTimer timer{rt::stall_ticks.audio};
#endif
    std::lock_guard<std::mutex> lock{voice_mu};
};

#if defined(__SWITCH2__)
void SDLCALL mix_request(void* context, SDL_AudioStream* output, int bytes, int) {
    auto& mixer=*static_cast<pcm::Mixer*>(context);
    constexpr unsigned frameBytes=2*sizeof(float);
    if (bytes<=0) return;
    const auto rate=unsigned(g_device_spec.freq);
    unsigned remaining=unsigned(bytes)/frameBytes;
    mixer.callback(remaining,rate);
    // One producer on the SDL playback thread. Never queue speculative audio.
    static float stereo[512*2];
    while (remaining) {
        const unsigned n=std::min(remaining,512u);
        mixer.render(stereo,n,rate);
        if (!SDL_PutAudioStreamData(output,stereo,int(n*frameBytes))) {
            ++mixer.stats.errors;
            break;
        }
        remaining-=n;
    }
}
#endif

// Legacy fallback. SDL device pause/resume/destroy take the output device's lock, which SDL's
// audio thread holds while it mixes every stream. In a firefight the game
// starts/stops voices dozens of times per frame, and the profiler showed the
// game thread spending ~80% of its time blocked here. Those calls now run in
// order on this control thread; the game thread only queues them.
// One shared output device for every voice. Opening a device per voice
// (SDL_OpenAudioDeviceStream) on its first SubmitSourceBuffer cost the game
// thread ~40% of its time in firefights: each one-shot sound is a new voice.
// Voices are plain streams; Start binds them to this device, Stop unbinds
// (which keeps their queued audio, like a paused XAudio2 voice).
bool shared_device() {
    static const bool ok = [] {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return false;
        g_device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
        if (!g_device) return false;
        if (!SDL_GetAudioDeviceFormat(g_device, &g_device_spec, nullptr)) g_device_spec = {SDL_AUDIO_F32LE, 2, 48000};
#if defined(__SWITCH2__)
        if (!std::getenv("FEAR2_LEGACY_AUDIO")) {
            const SDL_AudioSpec stereo{SDL_AUDIO_F32,2,g_device_spec.freq};
            auto mixer=std::make_unique<pcm::Mixer>();
            auto* output=SDL_CreateAudioStream(&stereo,&g_device_spec);
            if (output && SDL_SetAudioStreamGetCallback(output,mix_request,mixer.get()) &&
                SDL_BindAudioStream(g_device,output)) {
                mix_bus.store(mixer.release(),std::memory_order_release);
                rt::log("XAudio2: single pull mixer active at %d Hz",stereo.freq);
            } else {
                rt::log("XAudio2: pull mixer unavailable, using legacy output: %s",SDL_GetError());
                if (output) SDL_DestroyAudioStream(output);
            }
        }
#endif
        SDL_ResumeAudioDevice(g_device);
        rt::log("XAudio2: shared output device %u (%d channels at %d Hz)", unsigned(g_device), g_device_spec.channels,
                g_device_spec.freq);
        return true;
    }();
    return ok;
}

struct AudioCommand {
    enum Op { Resume, Pause, Destroy } op;  // Resume = bind to the shared device, Pause = unbind
    SDL_AudioStream* stream;
};
// SDL threads/mutex/condition (native threads on Switch): std::thread crashed
// at creation on hardware.
SDL_Mutex* control_mu = nullptr;
SDL_Condition* control_cv = nullptr;
std::deque<AudioCommand> control_queue;

void run_audio_command(const AudioCommand& cmd) {
    switch (cmd.op) {
        case AudioCommand::Resume:
            if (!SDL_GetAudioStreamDevice(cmd.stream)) SDL_BindAudioStream(g_device, cmd.stream);
            break;
        case AudioCommand::Pause:
            if (SDL_GetAudioStreamDevice(cmd.stream)) SDL_UnbindAudioStream(cmd.stream);
            break;
        case AudioCommand::Destroy: SDL_DestroyAudioStream(cmd.stream); break;  // unbinds first
    }
}

int SDLCALL control_thread(void*) {
    for (;;) {
        SDL_LockMutex(control_mu);
        while (control_queue.empty()) SDL_WaitCondition(control_cv, control_mu);
        const AudioCommand cmd = control_queue.front();
        control_queue.pop_front();
        SDL_UnlockMutex(control_mu);
        run_audio_command(cmd);
    }
    return 0;
}

// Falls back to doing the call directly if the control thread can't start.
void queue_audio(AudioCommand::Op op, SDL_AudioStream* stream) {
    static const bool threaded = [] {
        control_mu = SDL_CreateMutex();
        control_cv = SDL_CreateCondition();
        if (!control_mu || !control_cv) return false;
        SDL_Thread* t = SDL_CreateThread(control_thread, "xaudio2-control", nullptr);
        if (!t) return false;
        SDL_DetachThread(t);
        return true;
    }();
    if (!threaded) {
        run_audio_command({op, stream});
        return;
    }
    SDL_LockMutex(control_mu);
    control_queue.push_back({op, stream});
    SDL_UnlockMutex(control_mu);
    SDL_SignalCondition(control_cv);
}

uint32_t destroy_voice(X86*, const Args& a) {
    VoiceLock lock;
    auto it = sources.find(a[0]);
    if (it != sources.end()) {
        if (it->second.channel) mix_bus.load()->detach(it->second.channel);
        if (it->second.stream) queue_audio(AudioCommand::Destroy, it->second.stream);
        sources.erase(it);
    }
    rt::heap_free(a[0]);
    return kSOk;
}

template<bool Start>
uint32_t run_voice(X86*, const Args& a) {
    VoiceLock lock;
    auto it = sources.find(a[0]);
    if (it == sources.end()) return kSOk;
    auto& v = it->second;
    if (v.started == Start) return kSOk;  // no change: skip the device call entirely
    v.started = Start;
    if (v.channel) v.channel->start(Start);
    if (v.stream) queue_audio(Start ? AudioCommand::Resume : AudioCommand::Pause, v.stream);
    return kSOk;
}

uint32_t flush_voice(X86*, const Args& a) {
    VoiceLock lock;
    auto it = sources.find(a[0]);
    if (it != sources.end()) {
        auto& v = it->second;
        if (v.channel) v.channel->clear();
        if (v.stream) SDL_ClearAudioStream(v.stream);
        v.ends.clear();
        v.submitted = 0;
        v.completions = 0;
    }
    return kSOk;
}

uint32_t submit_buffer(X86* c, const Args& a) {
    VoiceLock lock;
    auto it = sources.find(a[0]);
    if (it == sources.end() || it->second.failed) return kSOk;
    auto& v = it->second;
    const uint32_t buf = a[1];
    if (!buf) return kEInvalidArg;
    const uint32_t bytes = rd32(buf + 4), data = rd32(buf + 8);
    const uint32_t first = rd32(buf + 12), length = rd32(buf + 16);
    const uint32_t frames = bytes / v.stride;
    if (!data || first >= frames || length > frames - first) return kEInvalidArg;
    const uint32_t count = (length ? length : frames - first) * v.stride;
    const auto region = rt::vm_query(data);
    if (!region.committed || uint64_t(data) + bytes > uint64_t(region.base) + region.size)
        return kEInvalidArg;
    if (!v.stream && !v.channel) {
        if (shared_device()) {
            if (auto* bus=mix_bus.load(std::memory_order_acquire)) {
                v.channel=std::make_shared<pcm::Channel>(v.spec.channels,8*v.stride/v.spec.channels,v.spec.freq);
                v.channel->gain=v.gain;
                v.channel->ratio=v.ratio;
                v.channel->start(v.started);
                bus->attach(v.channel);
            } else {
                v.stream=SDL_CreateAudioStream(&v.spec,&g_device_spec);
                if (v.stream) {
                    SDL_SetAudioStreamGain(v.stream,v.gain);
                    if (v.started) queue_audio(AudioCommand::Resume,v.stream);
                }
            }
        }
        if (!v.channel && !v.stream) {
            rt::log("XAudio2: SDL output unavailable: %s", SDL_GetError());
            v.failed = true;
            return kSOk;
        }
    }
    const uint64_t pending = v.submitted - v.consumed(c, a[0]);
    if (v.ends.size() >= 64 || pending + count > 16u * 1024 * 1024) return kEInvalidArg;
    auto* pcmData=rt::host_ptr(data+first*v.stride);
    if (v.channel ? !v.channel->put(pcmData,count) : !SDL_PutAudioStreamData(v.stream,pcmData,int(count)))
        return kEInvalidArg;
    v.submitted += count;
    v.ends.push_back({v.submitted, rd32(buf + 32)});
    if (v.stream && (rd32(buf) & 0x40)) SDL_FlushAudioStream(v.stream);
    if (v.completions) {
        // A successful refill beyond the initial pair proves the ring moved.
        static bool refilled = false;
        if (!refilled) {
            refilled = true;
            rt::log("XAudio2: stream refilled after OnBufferEnd, %u bytes queued", unsigned(pending + count));
        }
    }
    static bool logged = false;
    if (!logged) {
        rt::log("XAudio2: first PCM buffer %u bytes, %d channels at %d Hz", count, v.spec.channels, v.spec.freq);
        logged = true;
    }
    return kSOk;
}

uint32_t get_state(X86* c, const Args& a) {
    if (!a[1]) return kEInvalidArg;
    std::memset(rt::host_ptr(a[1]), 0, 16);
    VoiceLock lock;
    auto it = sources.find(a[0]);
    if (it != sources.end() && (it->second.stream || it->second.channel)) {
        auto& v = it->second;
        const uint64_t samples = v.consumed(c, a[0]) / v.stride;
        if (!v.ends.empty()) wr32(a[1], v.ends.front().context);
        wr32(a[1] + 4, uint32_t(v.ends.size()));
        wr32(a[1] + 8, uint32_t(samples));
        wr32(a[1] + 12, uint32_t(samples >> 32));
    }
    return kSOk;
}

uint32_t set_volume(X86*, const Args& a) {
    float requested;
    const uint32_t bits = a[1];
    std::memcpy(&requested, &bits, sizeof(requested));
    if (!std::isfinite(requested)) return kEInvalidArg;
    VoiceLock lock;
    wr32(a[0] + 16, bits);
    auto it = sources.find(a[0]);
    if (it != sources.end()) {
        auto& v = it->second;
        v.gain = std::clamp(requested, 0.0f, 1.0f);
        if (v.channel) v.channel->gain=v.gain;
        if (v.stream) SDL_SetAudioStreamGain(v.stream, v.gain);
    }
    return kSOk;
}

uint32_t set_frequency_ratio(X86*, const Args& a) {
    float ratio;
    const uint32_t bits=a[1];
    std::memcpy(&ratio,&bits,sizeof ratio);
    if (!std::isfinite(ratio) || ratio<=0) return kEInvalidArg;
    VoiceLock lock;
    const auto it=sources.find(a[0]);
    if (it==sources.end()) return kSOk;
    auto& v=it->second;
    v.ratio=std::clamp(ratio,1.f/64.f,64.f);
    if (v.channel) v.channel->ratio=v.ratio;
    return kSOk;
}

// IXAudio2Voice 2.3 starts at GetVoiceDetails, without IUnknown.
// The guest uses +0x18 for SetEffectParameters and +0x40 for DestroyVoice.
// Source voices extend the 17 common slots. Master and submix use the prefix.
uint32_t allocate_voice(const Args& a, uint32_t channels, uint32_t rate) {
    if (!a[1]) return kEInvalidArg;
    static const uint32_t vt = make_vtable({
        &COM_FN<1, get_voice_details>, &COM_FN<1, ok>, &COM_FN<1, ok>,
        &COM_FN<2, ok>, &COM_FN<2, ok>, &COM_FN<2, get_effect_state>,
        &COM_FN<4, ok>, &COM_FN<3, ok>, &COM_FN<2, ok>, &COM_FN<1, ok>,
        &COM_FN<2, set_volume>, &COM_FN<1, get_volume>,
        &COM_FN<3, ok>, &COM_FN<2, get_channel_volumes>,
        &COM_FN<5, ok>, &COM_FN<4, ok>, &COM_FN<0, destroy_voice>,
        &COM_FN<2, run_voice<true>>, &COM_FN<2, run_voice<false>>, &COM_FN<2, submit_buffer>,
        &COM_FN<0, flush_voice>, &COM_FN<0, ok>, &COM_FN<1, ok>,
        &COM_FN<1, get_state>, &COM_FN<2, set_frequency_ratio>, &COM_FN<1, get_frequency_ratio>
    });
    const uint32_t voice = new_object(vt, 12);
    wr32(voice + 16, 0x3F800000u);
    wr32(voice + 8, channels ? channels : 2);
    wr32(voice + 12, rate ? rate : 48000);
    wr32(a[1], voice);
    return kSOk;
}

uint32_t create_voice(X86*, const Args& a) {
    if (!a[2]) return kEInvalidArg;
    const uint32_t fmt = a[2], ch = rd16(fmt + 2), rate = rd32(fmt + 4);
    const uint32_t tag = rd16(fmt), bits = rd16(fmt + 14);
    const uint32_t result = allocate_voice(a, ch, rate);
    if (result != kSOk) return result;
    SDL_AudioFormat format = SDL_AUDIO_UNKNOWN;
    if (tag == 1 && bits == 8) format = SDL_AUDIO_U8;
    if (tag == 1 && bits == 16) format = SDL_AUDIO_S16LE;
    if (tag == 3 && bits == 32) format = SDL_AUDIO_F32LE;
    VoiceLock lock;
    if (format && ch && ch <= 8 && rate >= 8000 && rate <= 192000 && rd16(fmt + 12) == ch * bits / 8) {
        auto& v = sources[rd32(a[1])];
        v.spec = {format, int(ch), int(rate)};
        v.stride = ch * bits / 8;
        // CreateSourceVoice(..., pCallback, ...) at 607A0A. The callback
        // interface is stdcall with OnBufferEnd at vtable slot 4.
        static const bool legacy = std::getenv("FEAR2_DISABLE_STREAM_REFILL") != nullptr;
        if (!legacy && a[5] == 0x0072DB24u && rd32(a[5]) == 0x0068F918u &&
            rd32(0x0068F918u + 16) == 0x00605496u && rt::lookup(0x00605496u)) {
            v.callback = a[5];
            static bool registered = false;
            if (!registered) rt::log("XAudio2: streaming voice callback active");
            registered = true;
        }
    } else {
        static bool warned = false;
        if (!warned) rt::log("XAudio2: unsupported source tag=%X bits=%u channels=%u rate=%u", tag, bits, ch, rate);
        warned = true;
    }
    return kSOk;
}

uint32_t create_mix_voice(X86*, const Args& a) {
    return allocate_voice(a, a[2], a[3]);
}

uint32_t get_voice_details(X86*, const Args& a) {
    if (!a[1]) return kEInvalidArg;
    wr32(a[1] + 0, 0);
    wr32(a[1] + 4, rd32(a[0] + 8));
    wr32(a[1] + 8, rd32(a[0] + 12));
    return kSOk;
}

uint32_t get_volume(X86*, const Args& a) {
    VoiceLock lock;
    if (a[1]) wr32(a[1], rd32(a[0] + 16));
    return kSOk;
}

uint32_t get_channel_volumes(X86*, const Args& a) {
    if (a[2])
        for (uint32_t i = 0; i < std::min(a[1], 8u); ++i) wr32(a[2] + i * 4, 0x3F800000u);
    return kSOk;
}

uint32_t get_frequency_ratio(X86*, const Args& a) {
    VoiceLock lock;
    auto i=sources.find(a[0]);
    if (a[1]) wrf32(a[1],i==sources.end() ? 1.f : i->second.ratio);
    return kSOk;
}

uint32_t get_effect_state(X86*, const Args& a) {
    if (a[2]) wr32(a[2], 0);
    return kSOk;
}

uint32_t get_performance_data(X86*, const Args& a) {
    if (a[1]) std::memset(rt::host_ptr(a[1]), 0, 64);
    return kSOk;
}

uint32_t ds_create_sound_buffer(X86*, const Args& a) {
    if (a[2]) wr32(a[2], 0);
    return kDsErrUnsupported;
}

uint32_t ds_get_caps(X86*, const Args& a) {
    if (!a[1]) return kEInvalidArg;
    const uint32_t size = rd32(a[1]);
    if (size > 4) std::memset(rt::host_ptr(a[1] + 4), 0, std::min(size - 4, 0x100u));
    return kSOk;
}

uint32_t ds_duplicate_buffer(X86*, const Args& a) {
    if (a[2]) wr32(a[2], 0);
    return kDsErrUnsupported;
}

uint32_t ds_get_speaker_config(X86*, const Args& a) {
    if (!a[1]) return kEInvalidArg;
    wr32(a[1], 4);  // DSSPEAKER_STEREO
    return kSOk;
}

uint32_t ds_verify_certification(X86*, const Args& a) {
    if (a[1]) wr32(a[1], 0);
    return kSOk;
}

uint32_t make_directsound() {
    static uint32_t vt;
    if (!vt) {
        vt = make_vtable({
            &COM_FN<2, com_qi_self>, &COM_FN<0, com_addref>, &COM_FN<0, com_release>,
            &COM_FN<3, ds_create_sound_buffer>, &COM_FN<1, ds_get_caps>,
            &COM_FN<2, ds_duplicate_buffer>, &COM_FN<2, ok>, &COM_FN<0, ok>,
            &COM_FN<1, ds_get_speaker_config>, &COM_FN<1, ok>, &COM_FN<1, ds_verify_certification>
        });
    }
    return new_object(vt, 0);
}

uint32_t make_xaudio2() {
    static uint32_t vt;
    if (!vt) {
        vt = make_vtable({
            &COM_FN<2, com_qi_self>, &COM_FN<0, com_addref>, &COM_FN<0, com_release>,
            &COM_FN<1, get_device_count>, &COM_FN<2, get_device_details>, &COM_FN<2, ok>,
            &COM_FN<1, ok>, &COM_FN<1, ok>, &COM_FN<7, create_voice>, &COM_FN<7, create_mix_voice>,
            &COM_FN<6, create_mix_voice>, &COM_FN<0, ok>, &COM_FN<0, ok>, &COM_FN<1, ok>,
            &COM_FN<1, get_performance_data>, &COM_FN<2, ok>
        });
    }
    return new_object(vt, 0);
}

bool equals_guid(uint32_t guest, const uint8_t (&guid)[16]) {
    return guest && std::memcmp(rt::host_ptr(guest), guid, sizeof(guid)) == 0;
}

}  // namespace

#if defined(__SWITCH2__)
namespace shim {
void report_audio() {
    auto* mixer=mix_bus.load(std::memory_order_acquire);
    if (!mixer) return;
    auto& s=mixer->stats;
    rt::log("audio: starts=%u peak-playing=%u max-start-ms=%.2f max-gap-ms=%.2f late=%u errors=%u",
            s.starts.exchange(0),s.peak.exchange(0),s.delayUs.exchange(0)*.001,
            s.gapUs.exchange(0)*.001,s.late.exchange(0),s.errors.exchange(0));
}
}
#endif

// Returns 0xFFFFFFFF for classes handled by the generic ole32 fallback.
uint32_t audio_create_com_instance(uint32_t clsid, uint32_t iid, uint32_t output) {
    static constexpr uint8_t kXAudio23[16] = {0x7A,0x63,0x5E,0x4C,0xC7,0x16,0xE3,0x4D,0x9C,0x46,0x5E,0xD2,0x21,0x81,0x96,0x2D};
    static constexpr uint8_t kXAudio23Debug[16] = {0x5D,0xA0,0x0A,0xEF,0x75,0x80,0x5D,0x4E,0xBE,0xAD,0x45,0xBE,0x0C,0x3C,0xCB,0xB3};
    static constexpr uint8_t kIXAudio2[16] = {0x58,0x1F,0xCF,0x8B,0xE7,0x9F,0x83,0x45,0x8A,0xC6,0xE2,0xAD,0xC4,0x65,0xC8,0xBB};
    static constexpr uint8_t kDirectSound8[16] = {0x3F,0xCC,0x01,0x39,0xB5,0x84,0xA4,0x4F,0xBA,0x35,0xAA,0x81,0x72,0xB8,0xA0,0x9B};
    static constexpr uint8_t kIDirectSound8[16] = {0x93,0x7E,0x0A,0xC5,0x95,0xF3,0x34,0x48,0x9E,0xF6,0x7F,0xA9,0x9D,0xE5,0x09,0x66};

    const bool xaudio = equals_guid(clsid, kXAudio23) || equals_guid(clsid, kXAudio23Debug);
    const bool dsound = equals_guid(clsid, kDirectSound8);
    if (!xaudio && !dsound) return 0xFFFFFFFFu;
    if (!output) return 0x80004003u;
    wr32(output, 0);

    if (xaudio && !equals_guid(iid, kIXAudio2)) return kENoInterface;
    if (dsound && !equals_guid(iid, kIDirectSound8)) return kENoInterface;
    wr32(output, xaudio ? make_xaudio2() : make_directsound());
    return kSOk;
}

#include "acm.inc"
#include "mmio.inc"
