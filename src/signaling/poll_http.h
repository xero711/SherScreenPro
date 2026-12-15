#pragma once
#include "signaling/poll_retry.h"
#include <windows.h>
#include <winhttp.h>

namespace sher::net {
// Accept either standard Retry-After form. A malformed or excessively long
// server delay cannot trigger an early retry or extend our original deadline.
inline unsigned poll_retry_after(HINTERNET req) noexcept {
    constexpr unsigned cap=PollRetry::maximum_ms;
    wchar_t field[96]{};
    DWORD length=sizeof(field);
    if(!WinHttpQueryHeaders(req,WINHTTP_QUERY_RETRY_AFTER,WINHTTP_HEADER_NAME_BY_INDEX,
                            field,&length,WINHTTP_NO_HEADER_INDEX))
        return GetLastError()==ERROR_WINHTTP_HEADER_NOT_FOUND?0u:cap;
    unsigned seconds{};
    if(!length || length>=sizeof(field) || length%sizeof(wchar_t))return cap;
    for(unsigned i=0;i<length/sizeof(wchar_t);++i) {
        if(field[i] < L'0' || field[i] > L'9') {
            SYSTEMTIME when{};
            FILETIME due{},now{};
            if(!WinHttpTimeToSystemTime(field,&when) || !SystemTimeToFileTime(&when,&due))return cap;
            GetSystemTimeAsFileTime(&now);
            const auto ticks=[](FILETIME f){ return (uint64_t(f.dwHighDateTime)<<32)|f.dwLowDateTime; };
            const uint64_t start=ticks(now),end=ticks(due);
            return end<=start?0u:unsigned(std::min<uint64_t>(cap,1+(end-start-1)/10000));
        }
        seconds=seconds*10+unsigned(field[i]-L'0');
        if(seconds>=cap/1000)return cap;
    }
    return seconds*1000;
}
} // namespace sher::net
