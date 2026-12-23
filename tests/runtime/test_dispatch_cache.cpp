// Links the real dispatcher; no substitute cache implementation.
#include "recomp/host.h"
#include <atomic>
#include <barrier>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
extern "C" {
uint8_t* recomp_mem = nullptr;
const RecompFnEntry recomp_fn_table[] = {{0, nullptr}};
const uint32_t recomp_fn_count = 0;
void recomp_resume_at(uint32_t) {}
}
namespace rt {
void log(const char*, ...) {}
bool guest_span_backed(uint32_t,uint32_t) { return false; }
[[noreturn]] void fatal(const char*, ...) { std::abort(); }
}
void first(X86* c) { c->eax=1; }
void second(X86* c) { c->eax=2; }
int main() {
    const auto slot=rt::alloc_thunk(first);
    X86 probe{};
    recomp_call(&probe,slot);
    assert(probe.eax==1 && !rt::lookup(slot+1));
    const auto imports=rt::alloc_import_thunks(2049);
    for (unsigned i : {0u,1u,2047u,2048u}) {
        rt::register_thunk(imports+i*16,second);
        recomp_call(&probe,imports+i*16);
        assert(probe.eax==2 && !rt::lookup(imports+i*16+1));
    }
    assert(rt::lookup(slot)==first);
    rt::override_function(imports,first);
    rt::register_thunk(imports,second);
    recomp_call(&probe,imports);
    assert(probe.eax==1);
    std::thread replace([&]{ rt::register_thunk(slot,second); });
    replace.join();
    recomp_call(&probe,slot);
    assert(probe.eax==2);
    rt::override_function(slot,first);
    rt::register_thunk(slot,second);
    assert(rt::lookup(slot)==first);
    recomp_call(&probe,slot);
    assert(probe.eax==1);
    for (auto offset : {16u, 32752u, 32768u}) {
        rt::register_thunk(slot+offset,second);
        assert(rt::lookup(slot+offset)==second);
        probe.eax=0;
        recomp_call(&probe,slot+offset);
        assert(probe.eax==2);
    }
    // Collide in both the former shared65536-slot and new4096-slot hashes.
    const uint32_t a = 0x1000;
    const auto bucket = [](uint32_t k) { return (k * 0x9E3779B1u) >> 16; };
    uint32_t b = a + 1;
    while (bucket(b) != bucket(a)) ++b;
    rt::register_thunk(a, first); rt::register_thunk(b, second);
    std::atomic<unsigned> wrong{0};
    std::barrier ready(8);
    std::vector<std::thread> threads;
    for (unsigned t = 0; t < 8; ++t) threads.emplace_back([&, t] {
        ready.arrive_and_wait();
        for (unsigned i = 0; i < 500000; ++i) {
            const bool which = (i + t) & 1;
            if (rt::lookup(which ? a : b) != (which ? first : second)) ++wrong;
        }
    });
    for (auto& t : threads) t.join();
    if (wrong) std::fprintf(stderr,"Wrong function lookups: %u\n",wrong.load());
    assert(wrong == 0);
    // A different thread must retire an already hot mapping after registration.
    std::barrier sync(2);
    std::thread reader([&] {
        assert(rt::lookup(a) == first);
        X86 c{};
        recomp_call(&c,a);
        assert(c.eax==1);
        sync.arrive_and_wait(); sync.arrive_and_wait();
        recomp_call(&c,a);
        assert(c.eax==2);
        assert(rt::lookup(a) == second);
        assert(rt::lookup(b) == second);
        assert(rt::lookup(0x12345678) == nullptr);
    });
    sync.arrive_and_wait(); rt::register_thunk(a, second); sync.arrive_and_wait();
    reader.join();
    std::puts("PASS: 4 million colliding lookups and cross-thread invalidation");
}
