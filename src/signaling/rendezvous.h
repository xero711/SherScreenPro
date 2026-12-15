#pragma once
#include "network/peer.h"
#include <functional>
namespace sher::net {
using Ready=std::function<void(std::wstring)>;
using TimedReady=std::function<void(std::wstring,unsigned)>;
// Called with a live channel binding and peer IP. True only after the user
// explicitly matched this comparison. Empty comparison signals completion.
// The application always requires local comparison before the host-approval gate.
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
                     const Ready& ready,const Match& match,bool loopbackOnly=false,bool tail=false);
// Internal LAN helper used by introduce_unified to listen on a specific 4-digit
// code shared with WAN rendezvous and atomically claim the first connecting peer.
Connection introduce_lan_claimed(const std::wstring& preferredPin,unsigned ttlMs,
                                 std::stop_token stop,const Ready& ready,
                                 const Claim& claim,const Match& match,bool loopbackOnly=false);
Connection dial_tailscale(uint32_t targetIp,const std::wstring& pin,std::stop_token stop,const Match& match);
Connection introduce_unified(bool host,const std::wstring& code,std::stop_token stop,
                             const UnifiedReady& ready,const Match& match,const Progress& progress={},
                             bool loopbackOnly=false,bool internet=false,
                             bool quickTunnel=false);
bool valid_invitation(std::wstring_view code);
bool valid_connect_code(std::wstring_view code);
}
