#pragma once
#include "core/common.h"
#include <bcrypt.h>
#include <array>
namespace sher::security {
template<class T> T fresh(){
    static_assert(std::is_trivially_copyable_v<T> && sizeof(T)<=64);
    T result{};
    demand(BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(&result),ULONG(sizeof(result)),BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0,"system randomness");
    return result;
}
inline uint64_t session_id(){
    for(;;)if(const auto n=fresh<uint64_t>())return n;
}
}
