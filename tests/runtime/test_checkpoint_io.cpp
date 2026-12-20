#include "../../shims/kernel32/checkpoint_io.h"
#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <string>

int main() {
    using shim::CheckpointWrites;
    assert(shim::checkpoint_path("C:/Users/Player/Documents/WBGames/Fear2/Save/Profile000/SinglePlayer/kpoint.sav"));
    assert(!shim::checkpoint_path("C:/FEAR2/Layer02.Arch01"));
    assert(!shim::checkpoint_path("C:/Users/Player/Documents/WBGames/Fear2/settings.cfg"));
    const char* profile = "C:/Users/Player/Documents/WBGames/FEAR2/Profiles/Player.ltprofile";
    assert(shim::checkpoint_path(profile) && !shim::checkpoint_path(profile,false));
    assert(!shim::checkpoint_path("C:/Users/Player/Documents/WBGames/FEAR2/profiles.bak/test"));
    CheckpointWrites q;
    q.enabled = true;
    std::vector<uint8_t> expected, actual;
    auto sink = [&](const uint8_t* p, size_t n) -> ssize_t {
        actual.insert(actual.end(), p, p+n);
        return ssize_t(n);
    };
    for (unsigned i = 0; i < 8192; ++i) {
        uint8_t src[60];
        for (unsigned j = 0; j < sizeof src; ++j) src[j] = uint8_t(i ^ j);
        expected.insert(expected.end(), src, src+sizeof src);
        assert(q.append(src,sizeof src,sink) == sizeof src);
    }
    assert(q.drain(sink) && actual==expected && q.writes==4);
    printf("PASS: %u small writes batched into %u, byte-identical\n",q.requests,q.writes);
    for (unsigned bytes : {327736u, 393264u, 655448u}) {
        CheckpointWrites save;
        save.enabled = true;
        save.capacity = CheckpointWrites::save_capacity;
        std::vector<uint8_t> data(bytes), disk;
        for (unsigned j=0; j<bytes; ++j) data[j] = uint8_t(j ^ (j >> 8));
        auto write = [&](const uint8_t* p, size_t n) -> ssize_t {
            disk.insert(disk.end(), p, p+n);
            return ssize_t(n);
        };
        for (unsigned j=0; j<bytes; j+=65528) {
            unsigned n = std::min(65528u, bytes-j);
            assert(save.append(data.data()+j,n,write)==n);
        }
        assert(save.drain(write) && disk==data);
        assert(save.writes==(bytes<=save.capacity ? 1u : 2u));
    }
    puts("PASS: checkpoint-sized streams and capacity rollover");
    assert(q.append(expected.data(), 10, sink)==10);
    int i=0;
    auto fault = [&](const uint8_t* p, size_t n) -> ssize_t {
        ++i;
        if (i==1) { errno=EINTR; return -1; }
        if (i==2) return sink(p,3);
        errno=ENOSPC;
        return -1;
    };
    assert(!q.drain(fault) && errno==ENOSPC && q.pending.size()==7);
    assert(q.drain(sink));
    assert(q.append(expected.data(),expected.size(),sink)==ssize_t(expected.size()));
    assert(q.pending.empty());
    auto out=expected;
    out.insert(out.end(),expected.begin(),expected.begin()+10);
    out.insert(out.end(),expected.begin(),expected.end());
    assert(actual==out);
    q.enabled=false;
    assert(q.append(expected.data(),1,sink)==1 && actual.size()==out.size()+1);
    q.enabled=true;
    FILE* file=std::tmpfile();
    assert(file);
    int fd=fileno(file);
    auto fdwrite=[&](const uint8_t* p,size_t n) { return ::write(fd,p,n); };
    assert(q.append(expected.data(),1024,fdwrite)==1024 && q.drain(fdwrite));
    assert(lseek(fd,5,SEEK_SET)==5);
    assert(q.append(expected.data()+20,4,fdwrite)==4 && q.drain(fdwrite));
    assert(lseek(fd,0,SEEK_SET)==0);
    std::vector<uint8_t> data(1024);
    assert(::read(fd,data.data(),data.size())==1024);
    expected.resize(1024);
    for(int k=0;k<4;++k) expected[5+k]=expected[20+k];
    assert(data==expected);
    assert(lseek(fd,0,SEEK_SET)==0);
    std::vector<uint8_t> big(256*1024);
    for (size_t j=0; j<big.size(); ++j) big[j]=uint8_t((j*13)^(j>>9));
    assert(::write(fd,big.data(),big.size())==ssize_t(big.size()));
    shim::CheckpointReads reader;
    auto source=[&](void* p,size_t n){ return ::read(fd,p,n); };
    assert(reader.seek(fd,0,SEEK_SET)==0);
    std::vector<uint8_t> dst(big.size());
    for (size_t j=0; j<big.size(); j+=16)
        assert(reader.read(dst.data()+j,16,source)==16);
    assert(reader.requests==16384 && reader.reads==4 && dst==big);
    assert(reader.read(dst.data(),1,source)==0);
    assert(reader.seek(fd,65,SEEK_SET)==65);
    assert(reader.read(dst.data(),15,source)==15);
    assert(reader.seek(fd,0,SEEK_CUR)==80);
    assert(reader.seek(fd,-200,SEEK_CUR)<0);
    assert(reader.seek(fd,-10,SEEK_CUR)==70);
    assert(reader.read(dst.data(),4,source)==4);
    assert(reader.read(dst.data()+4,150000,source)==150000);
    assert(!std::memcmp(dst.data(),big.data()+70,150004));
    assert(reader.seek(fd,-9,SEEK_END)==off_t(big.size()-9));
    assert(reader.read(dst.data(),30,source)==9);
    assert(!std::memcmp(dst.data(),big.data()+big.size()-9,9));
    assert(reader.read(dst.data(),0,source)==0);
    puts("PASS: 16384 small reads in 4 transfers, logical seek, EOF, large reads");
    fclose(file);
    puts("PASS: short/interrupted writes, disk-full retry, large/direct writes, seek and overwrite");
}
