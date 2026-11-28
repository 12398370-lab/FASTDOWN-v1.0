#include "checkpoint.h"
#include <cassert>
#include <filesystem>
#include <iostream>

int main(int argc,char** argv) {
    assert(argc==2);
    const std::filesystem::path root(argv[1]);
    const auto part=(root/"a21.part").wstring(), path=(root/"a21.idx").wstring();
    const auto file=CreateFileW(part.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ,
        nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(file!=INVALID_HANDLE_VALUE);
    constexpr std::int64_t chunk=4*1024*1024;
    std::wstring e;
    fd::ResumeJournal j;
    auto open=[&](bool existing) {return j.Open(path,L"http://loopback/data",L"\"21\"",8*chunk+17,chunk,existing,e);};
    assert(open(false));
    for(unsigned i=0;i<7;++i) assert(j.Stage(i,file,8,e));
    assert(j.CompletedBytes()==0);
    j.Close();
    assert(open(true) && j.MissingSegments().size()==9);
    for(unsigned i=0;i<8;++i) assert(j.Stage(i,file,8,e));
    assert(j.CompletedBytes()==8*chunk && j.MissingSegments()==std::vector<std::uint32_t>{8});
    assert(j.Stage(8,file,8,e) && j.FlushPending(file,e));
    j.Close();
    assert(open(true) && j.CompletedBytes()==8*chunk+17 && j.MissingSegments().empty());
    j.Close();
    assert(CloseHandle(file) && DeleteFileW(part.c_str()) && DeleteFileW(path.c_str()));
    std::cout<<"PASS staged records, commit threshold, final batch and reopen\n";
}
