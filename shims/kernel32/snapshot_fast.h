#pragma once
#include "recomp/checkpoint_span.h"
// Snapshot-only fast paths. Data belongs to the active guest serializer.
namespace snapshot {
// 10713440 and 10713480 only forward to the object's message handler.
// Keep the exact arguments, virtual dispatch, guest return PC and cleanup.
template<class Call>
inline uint32_t forward_message(X86* c, uint32_t target, Call call) {
    const bool save=target==0x10713440u;
    if (!save && target!=0x10713480u) { call(c,target); return 0; }
    // Preserve the x87 conversion, including signaling NaN handling.
    fpush(c,(double)rdf32(c->esp+8));
    c->edx=rd32(c->esp+4);
    const uint32_t handler=rd32(rd32(c->ecx)+4);
    c->eax=handler;
    push32(c,c->ecx); wrf32(c->esp,(float)ST(0)); fpop(c);
    push32(c,c->edx); push32(c,save ? 8 : 17);
    push32(c,save ? 0x10713456u : 0x10713496u);
    call(c,handler);
    c->esp+=12;
    return handler;
}

struct Counts { unsigned direct=0, vectors=0, words=0, fields=0, writes=0, read_bytes=0, strings=0, references=0; };
inline bool disjoint(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
    return uint64_t(a)+n<=b || uint64_t(b)+m<=a;
}

// 4384CF -> 439093. A full block changes the stream's backing object.
// Leave the entire call to the guest when that transition is possible.
inline bool write_span(X86* c,uint32_t obj,uint32_t src,uint32_t n,bool vector) {
    if (!n || !src || !rt::checkpoint_span(obj,24) || rd32(obj)!=0x674430u) return false;
    const auto st=rd32(obj+4);
    if (!rt::checkpoint_span(st,16)) return false;
    const auto base=rd32(st), at=rd32(st+4);
    if (base!=rd32(st+12) || !rt::checkpoint_span(base,12) || at<base+12u) return false;
    const auto cap=rd32(base);
    if (uint64_t(at)+n>=uint64_t(base)+cap || !disjoint(at,n,src,n) ||
        !rt::checkpoint_span(src,n) || !rt::checkpoint_span(at,n)) return false;
    // 404D72 reloads the vtable between components. Refuse any alias
    // with the writer metadata or its temporary stack.
    if (vector && (!disjoint(src,n,obj,24) || !disjoint(src,n,st,16) ||
                   !disjoint(at,n,obj,24) || !disjoint(at,n,st,16) ||
                   !disjoint(at,n,base,12) || !disjoint(src,n,c->esp-20,32) ||
                   !disjoint(at,n,c->esp-20,32))) return false;
    switch (n) {
        case 1: std::memcpy(RECOMP_MEM(at),RECOMP_MEM(src),1); break;
        case 2: std::memcpy(RECOMP_MEM(at),RECOMP_MEM(src),2); break;
        case 4: std::memcpy(RECOMP_MEM(at),RECOMP_MEM(src),4); break;
        case 12: std::memcpy(RECOMP_MEM(at),RECOMP_MEM(src),12); break;
        default: std::memcpy(RECOMP_MEM(at),RECOMP_MEM(src),n); break;
    }
    wr32(st+4,at+n);
    const auto lo=rd32(obj+16);
    wr32(obj+16,lo+n);
    if (lo+n<lo) wr32(obj+20,rd32(obj+20)+1);
    c->eax=0;
    c->ecx=cap-12;
    c->edx=at+n-base-12;
    c->esp+=vector ? 4 : 12;
    return true;
}
inline bool write(X86* c) {
    return write_span(c,c->ecx,rd32(c->esp+4),rd32(c->esp+8),false);
}
inline bool write_vector(X86* c) {
    const auto obj=rd32(c->esp+4), src=rd32(c->esp+8);
    if (!rt::checkpoint_span(0x674434u,4) || rd32(0x674434u)!=0x4384CFu) return false;
    return write_span(c,obj,src,12,true);
}

// 41AEC6 only. The newly finalized reader stays alive through the next
// write. Copy a private single-node message without cloning its cursor
// and taking two additional pairs of reference-count locks. The caller
// overwrites EAX and ECX immediately and releases its own reader normally.
inline bool private_message(X86* c) {
    const uint32_t sp=c->esp,r=c->ecx,dst=rd32(sp+4),bits=rd32(sp+8);
    if (rd32(sp)!=0x41AEC6u || r!=c->ebp-84 || !bits || bits>61*32 ||
        !rt::checkpoint_span(r,28) || rd32(r+4) || rd32(r+8)!=bits ||
        rd32(r+12) || rd32(r+20)) return false;
    const auto owner=rd32(r),node=rd32(r+16),bytes=(bits+7)/8;
    if (!rt::checkpoint_span(owner,45) || rd32(owner)!=node ||
        rd32(owner+8)!=1 || rd32(owner+12)!=bits || rd8(owner+44) ||
        !rt::checkpoint_span(node,252) || rd32(node) ||
        rd32(node+4)!=(bits+31)/32 || rd32(node+8)!=rd32(r+24) ||
        !rt::checkpoint_span(dst,bytes) || !disjoint(dst,bytes,node,252) ||
        !disjoint(dst,bytes,owner,45) || c->ebp<sp || c->ebp-sp>256 ||
        !disjoint(dst,bytes,sp,c->ebp-sp+16)) return false;
    std::memcpy(RECOMP_MEM(dst),RECOMP_MEM(node+8),bytes);
    if (bits&7) wr8(dst+bytes-1,rd8(dst+bytes-1)&((1u<<(bits&7))-1));
    c->edx=(bits&31)?bits:0;
    c->esp+=12;
    return true;
}

// 438B3F. Copy whole words within a node and leave the last word and
// any tail bits to the guest. Advance only past validated full spans.
inline unsigned prefix(X86* c) {
    const auto reader=c->ecx, dst=rd32(c->esp+4), bits=rd32(c->esp+8);
    if (bits<64 || !rt::checkpoint_span(reader,28) || rd32(reader+4) ||
        rd32(reader+12) || bits>rd32(reader+8) || !rt::checkpoint_span(dst,bits/8) ||
        !disjoint(reader,28,dst,bits/8)) return 0;
    auto node=rd32(reader+16), index=rd32(reader+20);
    unsigned done=0;
    const unsigned words=bits/32-1;
    while (done<words && rt::checkpoint_span(node,252)) {
        const auto count=rd32(node+4);
        if (count>61 || index>=count || !disjoint(node,252,dst,bits/8)) break;
        const auto addr=node+8+index*4;
        if (!done && rd32(addr)!=rd32(reader+24)) break;
        const unsigned take=std::min(words-done,count-index);
        uint32_t next=node, pos=index+take;
        if (pos==count) {
            next=rd32(node);
            if (!rt::checkpoint_span(next,252) || !rd32(next+4) ||
                !disjoint(next,252,dst,bits/8)) break;
            pos=0;
        }
        std::memcpy(RECOMP_MEM(dst+done*4),RECOMP_MEM(addr),take*4);
        done+=take; node=next; index=pos;
    }
    if (done) {
        wr32(reader+12,done*32); wr32(reader+16,node); wr32(reader+20,index);
        wr32(reader+24,rd32(node+8+4*index));
        wr32(c->esp+4,dst+done*4); wr32(c->esp+8,bits-done*32);
    }
    return done*4;
}

// Finish the last aligned word and up to 31 trailing bits of 438B3F.
// Validate the next cursor before committing. On failure the original
// reader resumes from the position left by prefix().
inline bool finish(X86* c) {
    const uint32_t r=c->ecx, dst=rd32(c->esp+4), n=rd32(c->esp+8);
    if (!n || n>63 || !rt::checkpoint_span(r,28) || rd32(r+4)) return false;
    const uint32_t start=rd32(r+12), bytes=(n+7)/8;
    if ((start&31) || uint64_t(start)+n>rd32(r+8) ||
        !rt::checkpoint_span(dst,bytes) || !disjoint(r,28,dst,bytes) ||
        !disjoint(c->esp,12,dst,bytes)) return false;
    uint32_t node=rd32(r+16), pos=rd32(r+20), word=rd32(r+24);
    if (!rt::checkpoint_span(node,252) || !disjoint(node,252,dst,bytes)) return false;
    const uint32_t count=rd32(node+4);
    if (count>61 || pos>=count || rd32(node+8+pos*4)!=word) return false;
    if (n>=32) {
        if (++pos==count) { node=rd32(node); pos=0; }
        if (!node && n>32) return false;
        if (node && (!rt::checkpoint_span(node,252) || !disjoint(node,252,dst,bytes) ||
                     pos>=rd32(node+4) || rd32(node+4)>61)) return false;
        const uint32_t next=node ? rd32(node+8+4*pos) : 0;
        wr32(dst,word);
        c->eax=word; c->ecx=pos; c->edx=next;
        wr32(r+16,node); wr32(r+20,pos); wr32(r+24,next);
        word=next;
    }
    const unsigned tail=n&31;
    if (tail) {
        const uint32_t value=word & (0xffffffffu>>(32-tail));
        const uint32_t out=dst+(n>=32 ? 4 : 0);
        for (unsigned i=0;i<tail;i+=8) wr8(out+i/8,value>>i);
        c->ecx=(tail-1)&~7u; c->eax=value>>c->ecx; c->edx=start+n;
    }
    wr32(r+12,start+n);
    c->esp+=12;
    return true;
}

// 419311/41934F beneath the server's save messages. Stage a short C
// string (including its terminator) or a 4+16 bit object reference before
// touching the writer. The last field determines the guest return registers.
template<class Append> inline bool pack_fields(X86* c,bool reference,Append append) {
    const uint32_t w=c->ecx+8,src=rd32(c->esp+4);
    if (!rt::checkpoint_span(w,12) || rd32(w+8)>=32) return false;
    uint32_t used=rd32(w+8),word=rd32(w+4),words[32],count=0,ecx=0;
    auto field=[&](uint32_t value,unsigned bits) {
        ecx=used;
        word|=value<<used;
        used+=bits;
        if (used>=32) {
            words[count++]=word;
            used-=32;
            ecx=used?bits-used:word;
            word=used?value>>(bits-used):0;
        }
    };
    uint32_t length=0;
    if (reference) {
        if (src && !rt::checkpoint_span(src,194)) return false;
        const bool live=src && !(rd8(src+70)&1);
        field(live?(rd8(src+16)&15):7,4);
        field(live?rd16(src+192):65535,16);
        length=src?194:0;
    } else {
        for (;;) {
            if (length==128 || (src && !rt::checkpoint_span(src+length,1))) return false;
            const uint32_t byte=src?rd8(src+length):0;
            field(byte,8);
            ++length;
            if (!byte) break;
        }
    }
    if (src && (!disjoint(w,12,src,length) || !disjoint(c->esp-80,88,src,length))) return false;
    if (count && !append(rd32(w),words,count,src,length,w)) return false;
    wr32(w+4,word); wr32(w+8,used);
    c->eax=used; c->ecx=ecx; c->esp+=8;
    return true;
}

// Word 61 allocates a successor in the original code. Decline the entire
// group before writing if it reaches that boundary or overlaps the source.
inline bool append_group(uint32_t stream,const uint32_t* words,unsigned n,
                         uint32_t src,unsigned length,uint32_t writer) {
    if (!rt::checkpoint_span(stream,44) || !rd32(stream)) return false;
    const auto node=rd32(stream+4);
    if (!rt::checkpoint_span(node,252) || !disjoint(node,252,writer,12) ||
        !disjoint(stream,44,writer,12) || !disjoint(node,252,stream,44) ||
        (src && (!disjoint(node,252,src,length) || !disjoint(stream,44,src,length)))) return false;
    const auto used=rd32(node+4);
    if (used>=60 || n>60-used) return false;
    for(unsigned i=0;i<n;i++) wr32(node+8+4*(used+i),words[i]);
    wr32(node+4,used+n); wr32(stream+12,rd32(stream+12)+32*n);
    return true;
}

// 438CE5. Flush via the existing synchronized append. Failure leaves
// the writer untouched, allowing the original method to allocate a node.
template<class Append> inline bool pack(X86* c, Append append) {
    const auto w=c->ecx, bits=rd32(c->esp+8);
    if (!bits || bits>32 || !rt::checkpoint_span(w,12)) return false;
    const auto used=rd32(w+8);
    if (used>=32) return false;
    const uint32_t data=rd32(c->esp+4) & (0xffffffffu>>(32-bits));
    const auto word=rd32(w+4)|(data<<used);
    const auto total=used+bits;
    if (total<32) {
        wr32(w+4,word); wr32(w+8,total);
        c->eax=total; c->ecx=used;
    } else {
        const auto stream=rd32(w);
        if (!stream || !append(stream,word)) return false;
        const auto rem=total-32;
        wr32(w+8,rem); wr32(w+4,rem ? data>>(32-used) : 0);
        c->eax=rem; c->ecx=rem ? 32-used : word;
    }
    c->esp+=12;
    return true;
}
}
