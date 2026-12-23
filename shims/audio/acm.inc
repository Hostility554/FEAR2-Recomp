/// Read-only ACM support for the 32-bit sound manager.
#include "../shim.h"
#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>
#define MINIMP3_ONLY_MP3
#define MINIMP3_IMPLEMENTATION
#include "../../third_party/minimp3.h"

namespace {
constexpr uint32_t driver = 0xAC000001, invalid = 11, unsupported = 512;
void wave_format(uint32_t p, uint32_t tag, uint32_t channels, uint32_t rate) {
    const unsigned align = tag == 1 ? channels * 2 : tag == 17 ? channels * 256 : 1;
    wr16(p, tag); wr16(p+2, channels); wr32(p+4, rate);
    wr32(p+8, tag == 85 ? 16000 : tag == 17 ? rate * align / 505 : rate * align);
    wr16(p+12, align); wr16(p+14, tag == 1 ? 16 : tag == 17 ? 4 : 0);
    wr16(p+16, tag == 1 ? 0 : tag == 17 ? 2 : 12);
    if (tag == 17) wr16(p+18, 505);
    if (tag == 85) {
        wr16(p+18, 1); wr32(p+20, 2); wr16(p+24, 417); wr16(p+26, 1); wr16(p+28, 0);
    }
}
struct Decoder {
    uint32_t tag, channels, block;
    mp3dec_t mp3{};
    std::vector<uint8_t> pending;
    std::vector<uint8_t> pcm;   // decoded MP3 audio that did not fit the caller's buffer yet
};
std::mutex codec_mu;
std::unordered_map<uint32_t,Decoder> streams;
uint32_t next_stream = driver;

int ima_sample(int code, int& sample, int& index) {
    static constexpr int steps[] = {
      7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,
      97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,
      658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,
      3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,9493,10442,11487,12635,
      13899,15289,16818,18500,20350,22385,24623,27086,29794,32767};
    static constexpr int delta[] = {-1,-1,-1,-1,2,4,6,8};
    int step = steps[index];
    int diff = (step>>3) + ((code&1)?step>>2:0) + ((code&2)?step>>1:0) + ((code&4)?step:0);
    index = std::clamp(index + delta[code&7],0,88);
    sample = std::clamp(sample + ((code&8)?-diff:diff),-32768,32767);
    return sample;
}
} // namespace

STDCALL(msacm32, acmDriverEnum, 3) {
    if (!a[0]) return invalid;
    rt::log("ACM: enumerating built-in PCM, IMA ADPCM and MP3");
    shim::callback(c,a[0],{driver,a[1],1});
    return 0;
}
STDCALL(msacm32, acmDriverOpen, 3) {
    if (!a[0] || a[1]!=driver) return invalid;
    wr32(a[0],driver);
    return 0;
}
STDCALL(msacm32, acmDriverClose, 2) { return 0; }
STDCALL(msacm32, acmDriverAddA, 5) { return 8; }
STDCALL(msacm32, acmDriverDetailsA, 3) {
    if (!a[1] || rd32(a[1]) < 40) return invalid;
    std::memset(rt::host_ptr(a[1]+4),0,std::min(rd32(a[1]),920u)-4);
    wr32(a[1]+4,0x63647561); wr32(a[1]+24,1); wr32(a[1]+28,3);
    return 0;
}
STDCALL(msacm32, acmMetrics, 3) {
    if (!a[2] || a[1]!=50) return invalid;
    wr32(a[2],30);
    return 0;
}
STDCALL(msacm32, acmFormatEnumA, 5) {
    const uint32_t d=a[1];
    if (!d || !a[2] || rd32(d)<24 || !rd32(d+16)) return invalid;
    const uint32_t tag=rd32(d+8);
    if (tag!=1 && tag!=17 && tag!=85) return 0;
    if (rd32(d+20)<(tag==1?18u:tag==17?20u:30u)) return invalid;
    wave_format(rd32(d+16),tag,2,22050);
    wr32(d+12,1);
    shim::callback(c,a[2],{a[0],d,a[3],1});
    return 0;
}
STDCALL(msacm32, acmFormatSuggest, 5) {
    if (!a[1] || !a[2] || a[3]<18) return invalid;
    wave_format(a[2],1,rd16(a[1]+2),rd32(a[1]+4));
    return 0;
}
STDCALL(msacm32, acmStreamOpen, 8) {
    if (!a[2] || !a[3]) return invalid;
    const uint32_t tag=rd16(a[2]), ch=rd16(a[2]+2), block=rd16(a[2]+12);
    if ((tag!=1 && tag!=17 && tag!=85) || rd16(a[3])!=1 || !ch || ch>2 || !block) return unsupported;
    if (a[7]&1) return 0;
    if (!a[0] || (tag==17 && (block<4*ch || block%(4*ch)))) return invalid;
    std::lock_guard lock(codec_mu);
    auto& s=streams[++next_stream];
    s.tag=tag; s.channels=ch; s.block=block;
    {
        static unsigned logged = 0;
        if (logged++ < 40)
            rt::log("ACM: stream %08X open tag %u ch %u rate %u block %u avg-bytes %u", next_stream, tag, ch,
                    rd32(a[2]+4), block, rd32(a[2]+8));
    }
    mp3dec_init(&s.mp3);
    wr32(a[0],next_stream);
    return 0;
}
STDCALL(msacm32, acmStreamClose, 2) {
    std::lock_guard lock(codec_mu);
    {
        auto it = streams.find(a[0]);
        static unsigned logged = 0;
        if (it != streams.end() && (!it->second.pending.empty() || !it->second.pcm.empty()) && logged++ < 200)
            rt::log("ACM: stream %08X closed with %u undecoded MP3 bytes, %u decoded bytes not delivered", a[0],
                    unsigned(it->second.pending.size()), unsigned(it->second.pcm.size()));
    }
    streams.erase(a[0]);
    return 0;
}
STDCALL(msacm32, acmStreamSize, 4) {
    std::lock_guard lock(codec_mu);
    auto it=streams.find(a[0]);
    if (it==streams.end() || !a[2] || a[3]!=1) return invalid;
    auto& s=it->second;
    uint32_t n=a[1];
    if (s.tag==17) n=n/(4*s.block-14*s.channels)*s.block;
    if (s.tag==85) n=std::min(n,512u);
    wr32(a[2],n);
    return n?0:unsupported;
}
STDCALL(msacm32, acmStreamPrepareHeader, 3) {
    if (!a[1]) return invalid;
    wr32(a[1]+4,0x20000);
    return 0;
}
STDCALL(msacm32, acmStreamUnprepareHeader, 3) {
    if (!a[1]) return invalid;
    wr32(a[1]+4,0);
    return 0;
}
STDCALL(msacm32, acmStreamConvert, 3) {
    std::lock_guard lock(codec_mu);
    auto it=streams.find(a[0]);
    const uint32_t h=a[1];
    if (it==streams.end() || !h || rd32(h)<40) return invalid;
    auto& s=it->second;
    const uint32_t src=rd32(h+12), n=rd32(h+16), dst=rd32(h+28), cap=rd32(h+32);
    if (!src || !dst || n>8192 || cap>8192) return invalid;
    uint32_t used=0,out=0;
    if (s.tag==1) {
        out=used=std::min(n,cap);
        std::memmove(rt::host_ptr(dst),rt::host_ptr(src),out);
    } else if (s.tag==85) {
        // 2026-12-24: the engine feeds 512 source bytes per call into an 8 KB buffer. Decoding only whole frames
        // that fit (1 stereo frame = 4608 bytes) fell behind on 112 kbps stereo dialogue: ~10-16 KB of MP3 (0.7-1.1 s,
        // the last words) was still undecoded when the stream closed. Carry decoded audio over and always fill the
        // caller's buffer.
        auto& bytes=s.pending;
        auto& carry=s.pcm;
        if (a[2]&0x10) { bytes.clear(); carry.clear(); mp3dec_init(&s.mp3); }
        bytes.insert(bytes.end(),rt::host_ptr(src),rt::host_ptr(src)+n);
        used=n;
        const uint32_t align=2*s.channels;
        auto drain=[&] {
            uint32_t k=uint32_t(std::min<size_t>(carry.size(),cap-out));
            k-=k%align;
            if (!k) return;
            std::memcpy(rt::host_ptr(dst+out),carry.data(),k);
            carry.erase(carry.begin(),carry.begin()+k);
            out+=k;
        };
        drain();
        int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
        while (carry.empty() && cap-out>=align && bytes.size()>=4) {
            mp3dec_frame_info_t info{};
            auto previous=s.mp3;
            int frames=mp3dec_decode_frame(&s.mp3,bytes.data(),int(bytes.size()),pcm,&info);
            if (!frames && bytes.size()<2048) { s.mp3=previous; break; }
            if (!info.frame_bytes) break;
            bytes.erase(bytes.begin(),bytes.begin()+info.frame_bytes);
            if (frames && info.channels==int(s.channels)) {
                const auto* p8=reinterpret_cast<const uint8_t*>(pcm);
                carry.insert(carry.end(),p8,p8+frames*align);
                drain();
            }
        }
        if (bytes.size()>65536) { bytes.clear(); carry.clear(); return unsupported; }
    } else {
        const uint32_t ch=s.channels;
        while (n-used>=s.block && cap-out>=4*s.block-14*ch) {
            int predictor[2], index[2];
            for (uint32_t k=0;k<ch;k++) {
                uint32_t start=src+used+4*k;
                predictor[k]=int16_t(rd16(start));
                index[k]=std::min<int>(88,rd8(start+2));
                wr16(dst+out+2*k,predictor[k]);
            }
            out+=2*ch;
            for (uint32_t i=4*ch;i<s.block;i+=4*ch) {
                for (uint32_t k=0;k<ch;k++) for (unsigned j=0;j<8;j++) {
                    int code=rd8(src+used+i+4*k+j/2) >> (4*(j%2));
                    wr16(dst+out+2*(j*ch+k),ima_sample(code&15,predictor[k],index[k]));
                }
                out+=16*ch;
            }
            used+=s.block;
        }
    }
    wr32(h+20,used); wr32(h+36,out); wr32(h+4,0x30000);
    return 0;
}
