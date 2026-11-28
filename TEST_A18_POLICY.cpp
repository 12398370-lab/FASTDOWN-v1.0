#include "transfer_policy.h"
#include <cassert>
#include <cstdint>
int main(){
 using namespace fd::policy;
 assert(RangeProbeFallback(416)&&RangeProbeFallback(400)&&!RangeProbeFallback(403));
 assert(StreamResponseAllowed(200)&&!StreamResponseAllowed(206));
 assert(StreamWriteAllowed(5,5,10)&&!StreamWriteAllowed(5,6,10));
 assert(!StreamWriteAllowed(INT64_MAX,1,-1)&&!StreamWriteAllowed(-1,0,-1));
 assert(HexDigit(L'F')==15&&HexDigit(L'z')==-1);
 assert(DecodeName(L"hello%20world.iso")==L"hello world.iso");
 assert(DecodeName(L"%E4%B8%AD.txt")==L"\u4e2d.txt");
 assert(DecodeName(L"%C0%AF")==L"%C0%AF");
 assert(DecodeName(L"%00.exe")==L"%00.exe");
 assert(HeaderFilename(L"attachment; filename=\"hello; world.zip\"")==L"hello; world.zip");
 assert(HeaderFilename(L"attachment; filename=plain; filename*=UTF-8''%E4%B8%AD.iso")==L"\u4e2d.iso");
 assert(HeaderFilename(L"attachment; filename=../../bad.exe")==L"bad.exe");
 assert(HeaderFilename(L"attachment; filename=\"bad\r\n.txt\"").empty());
 assert(HeaderFilename(L"attachment; filename=ok; filename*=UTF-8''%ZZ")==L"ok");
 assert(OpaqueGuidName(L"ad4905c9-ea95-46c7-8840-0d65244267fc"));
 assert(!OpaqueGuidName(L"file.iso"));
 assert(TransferDelta(10,20)==10&&TransferDelta(20,10)==0&&TransferDelta(-1,20)==0);
}
