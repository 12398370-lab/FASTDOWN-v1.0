#include "transfer_policy.h"
#include <cassert>
#include <limits>
int main(){using namespace fd::policy;
 assert(Decimal64(L"9223372036854775807")==INT64_MAX);
 for(auto s:{L"9223372036854775808",L"-1",L"+1",L" 1",L"",L"12x"})assert(Decimal64(s)==-1);
 std::int64_t a=-1,b=-1,c=-1;
 assert(ParseByteRange(L"bytes 0-0/4194304",a,b,c)&&a==0&&b==0&&c==4194304);
 assert(!ParseByteRange(L"bytes 0-1/1",a,b,c));assert(!ParseByteRange(L"bytes 0-0/*",a,b,c));
 assert(!ParseByteRange(L"bytes 0-0/9223372036854775808",a,b,c));
 assert(StrongEntityTag(L"\"abc\"")&&!StrongEntityTag(L"W/\"abc\"")&&!StrongEntityTag(L"\"a b\"")&&!StrongEntityTag(L"\"a\"b\""));
 assert(UseVerifiedRanges(206,0,0,4194304,L"\"abc\""));
 assert(!UseVerifiedRanges(206,0,0,4194303,L"\"abc\""));assert(!UseVerifiedRanges(206,0,0,4194304,L""));
 assert(ReservedDeviceName(L"CON .txt")&&ReservedDeviceName(L"lpt\u00B2.log")&&ReservedDeviceName(L"CONOUT$"));
 assert(!ReservedDeviceName(L"normal.iso")&&!ReservedDeviceName(L"COM10.txt"));
 assert(SmoothedRate(0,1000,0.5)==2000);assert(SmoothedRate(2000,0,1)==1000);assert(SmoothedRate(100,2,0)==0);
 assert(EtaSeconds(0,101,100)==2&&EtaSeconds(101,101,100)==-1&&EtaSeconds(0,100,0)==-1);
 assert(EtaSeconds(0,100,std::numeric_limits<double>::infinity())==-1);
 assert(DashboardRefreshMs(true,false)==450&&DashboardRefreshMs(false,false)==1400&&DashboardRefreshMs(true,true)==2000);
}
