#include "recomp/host.h"
#include <cassert>
#include <cstdio>
namespace rt { void log(const char*,...){} }
int main(){
    using namespace rt;
    assert(mem_init());
    assert(!heap_alloc(UINT32_MAX));
    assert(!vm_alloc(0,UINT32_MAX,true));
    assert(!vm_alloc(0xffff0000u,0x10001,true));
    assert(!vm_alloc(0x100,4,true));
    auto a=vm_alloc(0,65536,true), b=vm_alloc(0,65536,true);
    assert(a&&b==a+65536);
    wr32(b,0x12345678);
    assert(!vm_free(a+4096,0,true));
    assert(!vm_free(a+4096,0,false));
    assert(!vm_free(a+4096,65536,false));
    assert(vm_free(a+4096,4096,false));
    assert(rd32(b)==0x12345678);
    assert(vm_free(a,0,true));
    assert(vm_free(b,0,true));
    for(unsigned n=1;n<200000;n=n*2+1){
        auto p=heap_alloc(n,true);
        assert(p&&heap_size(p)==n&&rd8(p)==0);
        wr8(p,91);
        auto q=heap_realloc(p,n+5);
        assert(q&&rd8(q)==91&&heap_size(q)==n+5);
        heap_free(q);
        assert(!heap_size(q));
    }
    auto bad=heap_alloc(64);
    wr32(bad-12,0xffffff00);
    assert(!heap_size(bad)&&!heap_realloc(bad,20));
    heap_free(bad); heap_free(16);
    auto good=heap_alloc(64);
    assert(good!=bad&&heap_size(good)==64);
    puts("VM bounds, adjacent reservations, heap resize, free and corrupt header tests passed");
}

