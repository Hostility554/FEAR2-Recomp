#include <cassert>
#include <cstdio>
#include "../../shims/msvcp80/string.cpp"
uint8_t memory[0x800000]; uint8_t* recomp_mem=memory;
namespace rt {
uint32_t heap_alloc(uint32_t size,bool){static uint32_t pos=0x10000;pos+=1024;assert(size<1024);return pos;}
void heap_free(uint32_t p){memset(memory+p,0xdd,1024);}
void fatal(const char*,...){abort();}
}
namespace shim {
ShimFn funcs[4096]{};
void register_shim(const char*,const char*,uint16_t n,ShimFn fn){assert(n<4096);funcs[n]=fn;}
bool trace_enabled(){return false;}
void trace_call(const char*,uint32_t,const Args&,uint32_t){}
}
uint32_t call(uint32_t t,unsigned n,std::initializer_list<uint32_t> a){
 X86 c{};c.ecx=t;c.esp=0x9000;
 for(auto i=a.end();i!=a.begin();)push32(&c,*--i);
 push32(&c,0x4697E2);shim::funcs[n](&c);assert(c.esp==0x9000);return c.eax;
}
// Match GameClient 10454C49 (add esp,8) and GameDatabase 10003F24
// (two pops). A free operator must consume only its return address.
uint32_t caller_cleanup(unsigned ordinal,std::initializer_list<uint32_t> args){
 X86 c{};
 c.esp=0x9000;
 push32(&c,0x1234abcd);
 for(auto i=args.end();i!=args.begin();)push32(&c,*--i);
 const auto expected=c.esp;
 push32(&c,0x10454c49);
 assert(shim::funcs[ordinal]);
 shim::funcs[ordinal](&c);
 assert(c.esp==expected);
 for(auto arg:args){const auto v=pop32(&c);assert(v==arg);}
 assert(pop32(&c)==0x1234abcd&&c.esp==0x9000);
 return c.eax;
}
int main(){
 uint32_t t=0x1000,u=0x2000;
 strcpy((char*)memory+0x3000,"snd\\global.snd");
 // VC8 layout as GameClient's inlined code reads it (0x1047129C): allocator at
 // +0, _Bx at +4, _Mysize at +0x14, _Myres at +0x18 (28 bytes).
 strcpy((char*)memory+0x3100,"Flash");
 call(0x7000,377,{0x3100});
 assert(!strcmp(rt::host_str(0x7004),"Flash")&&rd32(0x7014)==5&&rd32(0x7018)==15);
 assert(call(0x7000,1581,{})==0x7004);  // c_str
 call(t,377,{0x3000});assert(call(t,1988,{0,4})==t);
 assert(str_mysize(t)==10&&!strcmp(rt::host_str(str_data(t,1)),"global.snd"));
 str_append_from_guest(t,1,str_data(t,1),10);
 uint32_t b=str_data(t,1);str_append_from_guest(t,1,b,20);
 assert(!strcmp(rt::host_str(str_data(t,1)),"global.sndglobal.sndglobal.sndglobal.snd"));
 assert(call(t,2964,{u,10,~0u})==u&&str_mysize(u)==30);
 b=str_data(t,1);call(t,1988,{6,~0u});assert(str_data(t,1)==b&&!strcmp(rt::host_str(b),"global"));
 assert(call(t,1575,{0x4000})==0x4000&&call(t,1945,{0x4010})==0x4010);
 assert(call(t,1986,{0x4020,rd32(0x4000),rd32(0x4004),rd32(0x4010),rd32(0x4014)})==0x4020);
 assert(str_mysize(t)==0&&!rd8(b)&&rd32(0x4024)==b);
 str_assign_from_guest(u,1,str_data(u,1)+7,3);
 assert(!strcmp(rt::host_str(str_data(u,1)),"snd"));
 strcpy((char*)memory+0x5000,"snd");
 strcpy((char*)memory+0x6000,"test");
 assert(caller_cleanup(45,{u,0x5000})==1);
 assert(caller_cleanup(45,{u,0x6000})==0);
 assert(caller_cleanup(62,{t,u})==1);
 assert(caller_cleanup(62,{u,u})==0);
 assert(caller_cleanup(64,{0x5000,u})==0);
 assert(caller_cleanup(64,{0x6000,u})==1);
 assert(caller_cleanup(137,{t,u})==1);
 assert(caller_cleanup(137,{u,t})==0);
 assert(caller_cleanup(2388,{0x6000})==4);
 assert(caller_cleanup(1957,{})==0xffffffffu);
 assert(caller_cleanup(1983,{0x5000,0x6000})==0);
 assert(caller_cleanup(1983,{0x5000,0x5000})==1);
 puts("PASS: sound path, substring, heap and inline aliasing, iterator erase, stack cleanup");
}
