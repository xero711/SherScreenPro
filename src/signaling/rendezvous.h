#pragma once
#include "network/peer.h"
#include <functional>
namespace sher::net {
using Ready=std::function<void(std::wstring)>;
// Internal generated legacy-loopback checks only. Real connections never
// invoke this callback and always wait for explicit host permission.
using Match=std::function<bool(const std::wstring&,const std::wstring&)>;
struct ReadyInfo {
    std::wstring code;
    unsigned remaining_ms{120000};
    bool wan_ready{};
};
using UnifiedReady=std::function<void(const ReadyInfo&)>;
using Claim=std::function<bool()>;
enum class Phase:uint8_t { None, Signaling, Direct, Relay, Authenticating };
using Progress=std::function<void(Phase)>;
struct Connection {
    std::unique_ptr<Peer> peer;
    std::wstring remote;
};
struct NetworkRuntime {
    NetworkRuntime();
    ~NetworkRuntime();
    NetworkRuntime(const NetworkRuntime&)=delete;
    NetworkRuntime& operator=(const NetworkRuntime&)=delete;
};
Connection introduce(bool host,const std::wstring& code,std::stop_token stop,
                     const Ready& ready,const Match& match,bool loopbackOnly=false);
// Legacy local fixture. This is never a fallback for production v5 requests.
Connection introduce_lan_claimed(const std::wstring& preferredPin,unsigned ttlMs,
                                 std::stop_token stop,const Ready& ready,
                                 const Claim& claim,const Match& match,bool loopbackOnly=false);
Connection introduce_unified(bool host,const std::wstring& code,std::stop_token stop,
                             const UnifiedReady& ready,const Match& match,const Progress& progress={},
                             bool loopbackOnly=false,bool internet=false);
// Request codes are four ASCII digits, never an address or a bearer token.
[[nodiscard]] bool valid_connect_code(std::wstring_view code) noexcept;
}
