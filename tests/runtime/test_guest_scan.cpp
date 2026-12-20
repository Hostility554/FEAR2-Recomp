#include <cassert>
#include <cstdio>
#include <cstring>
#include "../../shims/msvcrt/string.cpp"

static uint8_t ram[0x40000];
uint8_t* recomp_mem = ram;
namespace rt {
bool guest_span_backed(uint32_t start, uint32_t bytes) {
    return start>=0x10000 && uint64_t(start)+bytes<=sizeof ram;
}
}
namespace shim {
// Unrelated printf dependencies in the same translation unit.
uint32_t copy_out(uint32_t,uint32_t,const std::string&){std::abort();}
uint32_t copy_out_w(uint32_t,uint32_t,const std::string&){std::abort();}
std::string from_utf16(uint32_t,int){std::abort();}
std::u16string to_utf16(const std::string&){std::abort();}
void register_shim(const char*,const char*,uint16_t,ShimFn){}
bool trace_enabled(){return false;}
void trace_call(const char*,uint32_t,const Args&,uint32_t){}
}
uint32_t guest_crt_errno(){return 0x10000;}
constexpr uint32_t dest=0x18000;
uint32_t run(const char* str,const char* fmt,shim::ShimFn fn=imp_msvcr80_sscanf){
    X86 c{};
    c.esp=0x24000;
    wr32(c.esp,0x103fb9c2);
    wr32(c.esp+4,0x11000);
    wr32(c.esp+8,0x12000);
    for(unsigned i=0;i<8;++i)wr32(c.esp+12+4*i,dest+i*4);
    std::memset(ram+dest,0xCC,32);
    if(fn==imp_msvcr80_swscanf_s){
        for(unsigned i=0;i<=strlen(str);++i)wr16(0x11000+2*i,str[i]);
        for(unsigned i=0;i<=strlen(fmt);++i)wr16(0x12000+2*i,fmt[i]);
    }else{
        std::strcpy((char*)ram+0x11000,str);
        std::strcpy((char*)ram+0x12000,fmt);
    }
    fn(&c);
    assert(c.esp==0x24004);
    return c.eax;
}
int main(){
    assert(run("-70 70","%f %f")==2);
    assert(rdf32(dest)==-70 && rdf32(dest+4)==70 && rd32(dest+8)==0xcccccccc);
    assert(run("1, 2.5,-3,4e2","%f,%f,%f,%f")==4 && rdf32(dest+12)==400);
    assert(run("1 2 3","%f %f %f")==3 && rdf32(dest+8)==3);
    assert(run("-1.25","%f",imp_msvcr80_swscanf_s)==1 && rdf32(dest)==-1.25f);
    assert(run("DEADBEEF1122334480000000FFFFFFFF","%8x%8x%8x%8x",imp_msvcr80_sscanf_s)==4);
    assert(rd32(dest)==0xdeadbeef && rd32(dest+4)==0x11223344 && rd32(dest+12)==0xffffffff);
    assert(run("HTTP/1.1 200 OK","HTTP/%d.%d %d%n")==3 && rd32(dest+12)==12);
    assert(run("10.0.0.33","%d.%d.%d.%d")==4 && rd32(dest+12)==33);
    assert(run("2026-12-18T12:45:10","%i-%02d-%02dT%02d:%02d:%02d")==6 && rd32(dest+20)==10);
    assert(run("ab cd ef","%s %s %s")==3 && !strcmp(rt::host_str(dest+8),"ef"));
    assert(run("12 x","%f %f")==1 && rd32(dest+4)==0xcccccccc);
    assert(run("","%d")==UINT32_MAX && rd32(dest)==0xcccccccc);
    assert(run("bad","%f")==0 && rd32(dest)==0xcccccccc);
    FILE* f=std::tmpfile();assert(f);
    std::fputs("42]\n -7\n!",f);std::rewind(f);
    assert(shim::scan_file(f,"%d]\n",dest)==1 && rd32(dest)==42);
    assert(shim::scan_file(f,"%d\n",dest)==1 && rd32(dest)==uint32_t(-7));
    assert(std::fgetc(f)=='!');std::fclose(f);
    puts("PASS: mission ranges, vectors, GUIDs, UTF-16, strings, partial input, streams and stack");
}
