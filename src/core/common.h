#pragma once
#include <windows.h>
#include <objbase.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace sher {
class WinError : public std::runtime_error {
public:
    HRESULT hr;
    explicit WinError(HRESULT h,const char* context)
        : std::runtime_error(format(h,context)),hr(h){}
private:
    static std::string format(HRESULT h,const char* what) {
        char hex[32]{}; sprintf_s(hex," (0x%08X)",static_cast<unsigned>(h));
        return std::string(what)+hex;
    }
};
inline void check(HRESULT hr,const char* context) { if (FAILED(hr)) throw WinError(hr,context); }
inline void demand(bool b,const char* msg) { if (!b) throw std::runtime_error(msg); }
using Clock=std::chrono::steady_clock;
inline auto now(){return Clock::now();}
inline double elapsed(Clock::time_point start){return std::chrono::duration<double,std::milli>(now()-start).count();}
inline uint64_t micros(){return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now().time_since_epoch()).count());}
inline uint64_t millis(){return GetTickCount64();}
struct Apartment {
    Apartment(){check(CoInitializeEx(nullptr,COINIT_MULTITHREADED),"COM apartment");}
    ~Apartment(){CoUninitialize();}
    Apartment(const Apartment&)=delete;
    Apartment& operator=(const Apartment&)=delete;
};
}

