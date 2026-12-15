#pragma once
#include "signaling/rendezvous.h"
namespace sher::net {
Connection host_quick_internet(std::stop_token,const UnifiedReady&,const Match&,const Progress&);
Connection guest_quick_internet(const std::wstring&,std::stop_token,const Match&,const Progress&);
#ifdef SHER_QUICK_HTTP_TESTING
// Separate test binary only. The host publishes its listener port before
// publishing an invite; the guest supplies that exact port, never arbitrary IP.
enum class LocalQuick { DirectAllowed, RelayOnly, GraceFallback };
Connection introduce_quick_local(bool host,const std::wstring&,std::stop_token,const UnifiedReady&,
                                 const Match&,const Progress&,std::uint16_t& port,LocalQuick mode);
#endif
}
