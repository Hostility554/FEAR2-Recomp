// Pass the two captured .vs and .ps files to exercise the real pair.
#include "../../shims/d3dx9/skinned_ambient.h"
#include <cassert>
#include <fstream>
#include <iterator>

static std::vector<uint8_t> load(const char* path) {
    std::ifstream f(path, std::ios::binary);
    assert(f);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
int main(int argc, char** argv) {
    assert(argc == 3);
    auto vs = load(argv[1]), ps = load(argv[2]);
    auto run = [&] { return d3d9::skinned_ambient(vs.data(), vs.size(), ps.data(), ps.size()); };
    const auto code = run();
    assert(code.size() == ps.size()/4 + 21);
    assert(code.front() == 0xffff0200 && code.back() == 0xffff);
    std::vector<unsigned> ops;
    for (size_t i = 1; i < code.size();) {
        unsigned op = code[i] & 65535;
        if (op == 65534) { i += 1 + (code[i] >> 16); continue; }
        ops.push_back(op);
        i += 1 + ((code[i] >> 24) & 15);
    }
    // Two constants, t0/s0/s1, two texture reads, original emissive/HDR
    // math, RGB-only diffuse floor, original output.
    assert((ops == std::vector<unsigned>{81,81,31,31,31,66,66,5,8,5,5,5,5,11,1,65535}));
    assert(code[code.size()-7] == 0x80070001);
    assert(!std::memcmp(code.data()+code.size()-4, ps.data()+ps.size()-16, 16));
    vs[7] ^= 1;
    assert(run().empty());
    vs[7] ^= 1;
    ps[7] ^= 1;
    assert(run().empty());
    puts("PASS: skinned shader pair, instructions, RGB write mask and mismatch fallback");
}
