#pragma once
#include <string>
#include <cstdint>
#include <limits>
#include <algorithm>
#include <cwctype>
#include <climits>
#include <cmath>
#include <string_view>
namespace fd::policy {
inline bool RangeProbeFallback(unsigned status) noexcept {
    return status == 400 || status == 405 || status == 416 || status == 501;
}
inline bool StreamResponseAllowed(unsigned status) noexcept { return status == 200; }
inline bool StreamWriteAllowed(std::int64_t offset, unsigned count, std::int64_t expected) noexcept {
    return offset >= 0 && offset <= (std::numeric_limits<std::int64_t>::max)() - count &&
        (expected < 0 || (offset <= expected && count <= expected - offset));
}
inline int HexDigit(wchar_t c) noexcept {
    if (c >= L'0' && c <= L'9') return c-L'0';
    if (c >= L'a' && c <= L'f') return c-L'a'+10;
    if (c >= L'A' && c <= L'F') return c-L'A'+10;
    return -1;
}
// Decode percent-encoded UTF-8; reject malformed sequences instead of silently altering names.
inline std::wstring DecodeName(const std::wstring& input) {
    std::wstring out;
    for (std::size_t i=0; i<input.size();) {
        if (input[i]!=L'%') { out+=input[i++]; continue; }
        unsigned char bytes[4]{};
        auto read=[&](unsigned char& b) {
            if (i+2>=input.size() || input[i]!=L'%') return false;
            int a=HexDigit(input[i+1]), c=HexDigit(input[i+2]);
            if (a<0 || c<0) return false;
            b=static_cast<unsigned char>(a*16+c); i+=3; return true;
        };
        if (!read(bytes[0])) return input;
        unsigned n=1, cp=bytes[0];
        if (cp>=0x80) {
            if (cp>=0xC2 && cp<=0xDF) { n=2; cp&=0x1F; }
            else if (cp>=0xE0 && cp<=0xEF) { n=3; cp&=0x0F; }
            else if (cp>=0xF0 && cp<=0xF4) { n=4; cp&=0x07; }
            else return input;
            for (unsigned j=1;j<n;++j) {
                if (!read(bytes[j]) || (bytes[j]&0xC0)!=0x80) return input;
                cp=(cp<<6)|(bytes[j]&0x3F);
            }
            if ((n==2 && cp<0x80)||(n==3 && cp<0x800)||(n==4 && cp<0x10000)||
                cp>0x10FFFF||(cp>=0xD800 && cp<=0xDFFF)) return input;
        }
        if (cp==0) return input;
#if WCHAR_MAX <= 0xFFFF
        if (cp>0xFFFF) { cp-=0x10000; out+=static_cast<wchar_t>(0xD800+(cp>>10)); out+=static_cast<wchar_t>(0xDC00+(cp&0x3FF)); }
        else
#endif
            out+=static_cast<wchar_t>(cp);
    }
    return out;
}
inline std::wstring HeaderFilename(const std::wstring& header) {
    std::wstring ordinary, extended;
    std::size_t i=header.find(L';');
    while (i!=std::wstring::npos && i<header.size()) {
        ++i; while(i<header.size() && (header[i]==L' ' || header[i]==L'\t')) ++i;
        auto eq=header.find(L'=',i); auto sep=header.find(L';',i);
        if(eq==std::wstring::npos) break;
        if(sep!=std::wstring::npos && sep<eq) { i=sep; continue; }
        auto key=header.substr(i,eq-i);
        while(!key.empty() && (key.back()==L' '||key.back()==L'\t')) key.pop_back();
        for(auto& c:key) c=static_cast<wchar_t>(std::towlower(c));
        i=eq+1; while(i<header.size() && (header[i]==L' '||header[i]==L'\t')) ++i;
        std::wstring val;
        if(i<header.size() && header[i]==L'"') {
            ++i; bool closed=false;
            while(i<header.size()) { wchar_t c=header[i++]; if(c==L'"') {closed=true;break;} if(c==L'\\' && i<header.size()) c=header[i++]; val+=c; }
            if(!closed) break;
            i=header.find(L';',i);
        } else {
            auto end=header.find(L';',i); val=header.substr(i,end==std::wstring::npos?end:end-i); i=end;
            while(!val.empty() && (val.back()==L' '||val.back()==L'\t')) val.pop_back();
        }
        if(key==L"filename" && ordinary.empty()) ordinary=val;
        if(key==L"filename*" && extended.empty()) {
            auto a=val.find(L'\''), b=a==std::wstring::npos?a:val.find(L'\'',a+1);
            if(b!=std::wstring::npos) {
                auto charset=val.substr(0,a); for(auto& c:charset)c=static_cast<wchar_t>(std::towlower(c));
                if(charset==L"utf-8") {auto raw=val.substr(b+1); auto decoded=DecodeName(raw); if(raw.find(L'%')==std::wstring::npos || decoded!=raw) extended=decoded;}
            }
        }
    }
    auto result=extended.empty()?ordinary:extended;
    if(result.find_first_of(L"\r\n")!=std::wstring::npos || result.find(L'\0')!=std::wstring::npos) return {};
    auto slash=result.find_last_of(L"/\\");
    if(slash!=std::wstring::npos) result=result.substr(slash+1);
    if(result==L"." || result==L"..") return {};
    return result;
}
inline bool OpaqueGuidName(const std::wstring& name) noexcept {
    if(name.size()!=36) return false;
    for(std::size_t i=0;i<name.size();++i) {
        if(i==8||i==13||i==18||i==23) {if(name[i]!=L'-')return false;}
        else if(HexDigit(name[i])<0)return false;
    }
    return true;
}
inline std::uint64_t TransferDelta(std::int64_t previous, std::int64_t current) noexcept {
    if(previous<0 || current<previous) return 0;
    return static_cast<std::uint64_t>(current-previous);
}
// A19: strict, allocation-free numeric parsing and response validation.
inline std::int64_t Decimal64(std::wstring_view text) noexcept {
    if (text.empty()) return -1;
    std::int64_t result=0;
    for (wchar_t c:text) {
        if(c<L'0'||c>L'9') return -1;
        const auto digit=static_cast<std::int64_t>(c-L'0');
        if(result>((std::numeric_limits<std::int64_t>::max)()-digit)/10) return -1;
        result=result*10+digit;
    }
    return result;
}
inline bool ParseByteRange(std::wstring_view text, std::int64_t& first,
                           std::int64_t& last, std::int64_t& total) noexcept {
    if(text.substr(0,6)!=L"bytes ") return false;
    const auto dash=text.find(L'-',6), slash=text.find(L'/',6);
    if(dash==text.npos||slash==text.npos||dash>=slash) return false;
    const auto a=Decimal64(text.substr(6,dash-6));
    const auto b=Decimal64(text.substr(dash+1,slash-dash-1));
    const auto c=Decimal64(text.substr(slash+1));
    if(a<0||b<a||c<=b) return false;
    first=a;last=b;total=c;return true;
}
inline bool StrongEntityTag(std::wstring_view text) noexcept {
    if(text.size()<2||text.size()>=500||text.front()!=L'"'||text.back()!=L'"') return false;
    for(std::size_t i=1;i+1<text.size();++i) {
        const auto c=static_cast<unsigned>(text[i]);
        if(c==34||c<33||c==127||c>255) return false;
    }
    return true;
}
inline bool UseVerifiedRanges(unsigned status, std::int64_t first, std::int64_t last,
                              std::int64_t total, std::wstring_view validator) noexcept {
    return status==206&&first==0&&last==0&&total>=4*1024*1024&&StrongEntityTag(validator);
}
inline bool ReservedDeviceName(std::wstring_view name) noexcept {
    name=name.substr(0,name.find(L'.'));
    while(!name.empty()&&(name.back()==L' '||name.back()==L'.')) name.remove_suffix(1);
    auto eq=[&](std::wstring_view token) {if(name.size()!=token.size())return false;
        for(std::size_t i=0;i<name.size();++i){auto c=name[i];if(c>=L'A'&&c<=L'Z')c+=L'a'-L'A';if(c!=token[i])return false;}return true;};
    if(eq(L"con")||eq(L"prn")||eq(L"aux")||eq(L"nul")||eq(L"conin$")||eq(L"conout$"))return true;
    if(name.size()!=4)return false;
    auto last=name.back();name.remove_suffix(1);
    return (eq(L"com")||eq(L"lpt"))&&((last>=L'1'&&last<=L'9')||last==0xB9||last==0xB2||last==0xB3);
}
inline double SmoothedRate(double previous, std::uint64_t delta, double seconds) noexcept {
    if(!std::isfinite(seconds)||seconds<=0) return 0;
    const double instantaneous=static_cast<double>(delta)/seconds;
    if(!std::isfinite(instantaneous))return 0;
    if(!std::isfinite(previous)||previous<=0)return instantaneous;
    const double alpha=std::clamp(seconds/2.0,0.15,1.0);
    return previous*(1-alpha)+instantaneous*alpha;
}
inline std::int64_t EtaSeconds(std::int64_t done, std::int64_t total, double rate) noexcept {
    if(done<0||total<=0||done>=total||!std::isfinite(rate)||rate<1)return -1;
    const double seconds=static_cast<double>(total-done)/rate;
    if(!std::isfinite(seconds)||seconds>2592000)return -1;
    return static_cast<std::int64_t>(std::ceil(seconds));
}
inline unsigned DashboardRefreshMs(bool active, bool minimized) noexcept {
    return minimized?2000u:active?450u:1400u;
}
}
