#include "signaling/rendezvous.h"
#include "signaling/broker.h"
#include "signaling/broker_lan.h"
#include "signaling/pairing.h"
#include "signaling/wan_code.h"
#include "signaling/wan_sdp.h"
#include <thread>

namespace sher::net {
namespace {
struct Secret {
    std::string value;
    ~Secret(){if(!value.empty())SecureZeroMemory(value.data(),value.size());}
};
void phase(const Progress& progress,Phase value){if(progress)progress(value);}

Connection selected(std::unique_ptr<Peer> peer,bool host,std::string_view code,
                    std::string_view localSdp,std::string_view offer,std::string_view answer,
                    std::stop_token stop,const Progress& progress){
    // A private hint is an optional ICE candidate, never another invitation,
    // another SDP, a second WebRTC peer, or a substitute for the v5 broker.
#ifdef SHER_BROKER_LOOPBACK_TEST
    if(GetEnvironmentVariableW(L"SHER_FIXTURE_NO_HAIRPIN",nullptr,0))
#endif
    try_broker_lan(*peer,host,localSdp,offer,answer,stop);
    demand(peer->wait_ready(stop,25000)&&peer->direct_wan(),"ICE direct connection failed");
    phase(progress,Phase::Authenticating);
    pairing::confirm_broker(*peer,host,code,offer,answer,stop);
    auto label=peer->route();
    return {std::move(peer),std::move(label)};
}

Connection host_broker_v5(std::stop_token stop,const UnifiedReady& ready,const Progress& progress){
    auto peer=std::make_unique<Peer>("",Peer::Route::Broker);
    Secret local{peer->local(true,stop)};
    Secret offer{wan::broker_sanitize(local.value,true,broker::fixture())};
    demand(!offer.value.empty(),"ICE public route unavailable");

    broker::Room room;
    Secret pin{room.create(offer.value,stop)};
    if(stop.stop_requested())throw std::runtime_error("cancelled");
    const auto ttl=room.remaining_ms();
    demand(ttl&&broker::digits(pin.value),"broker expired");
    ready({std::wstring(pin.value.begin(),pin.value.end()),ttl,true});

    Secret answer{room.wait(stop)};
    if(stop.stop_requested())throw std::runtime_error("cancelled");
    phase(progress,Phase::Direct);
    // v5 consumes the code at answer time. Delete residual broker state
    // concurrently with ICE; the thread is always joined before Room dies.
    std::jthread cleanup([&room]{(void)room.close();});
    peer->remote_wan(false,answer.value);
    return selected(std::move(peer),true,pin.value,local.value,offer.value,answer.value,stop,progress);
}

Connection guest_broker_v5(const std::wstring& code,std::stop_token stop,const Progress& progress){
    Secret pin{};
    for(wchar_t ch:code)pin.value.push_back(static_cast<char>(ch));
    broker::Room room;
    Secret offer{room.claim(pin.value,stop)};
    if(stop.stop_requested())throw std::runtime_error("cancelled");
    auto peer=std::make_unique<Peer>("",Peer::Route::Broker);
    peer->remote_wan(true,offer.value);
    Secret local{peer->local(false,stop)};
    Secret answer{wan::broker_sanitize(local.value,false,broker::fixture())};
    demand(!answer.value.empty(),"ICE public route unavailable");
    room.submit(answer.value,stop);
    phase(progress,Phase::Direct);
    return selected(std::move(peer),false,pin.value,local.value,offer.value,answer.value,stop,progress);
}
} // namespace

Connection introduce_unified(bool host,const std::wstring& code,std::stop_token stop,
                             const UnifiedReady& ready,const Match& match,const Progress& progress,
                             bool loopbackOnly,bool /*internet*/){
    if(host)demand(code.empty()&&ready,"invalid host request");
    else demand(valid_connect_code(code),"invalid request code");
    if(stop.stop_requested())throw std::runtime_error("cancelled");
    if(loopbackOnly&&!broker::fixture()){
        // The packaged self-test only. This flag is internal FixtureTag, not
        // a UI mode, a configuration value or an environment option.
        demand(static_cast<bool>(match),"comparison unavailable");
        return introduce(host,code,stop,[&](std::wstring pin){ready({std::move(pin),120000u,false});},match,true);
    }
    demand(broker::status()==broker::Status::Active,"broker disabled");
    if(!broker::fixture()){
        wan_code::Origin origin;
        demand(!wan_code::configured_origin(origin),"broker custom origin disabled");
    }
    // Both former UI selections use exactly one pinned HTTPS v5 broker. No
    // local pin listener, no manual SAS fallback and no custom origin.
    return host?host_broker_v5(stop,ready,progress):guest_broker_v5(code,stop,progress);
}
} // namespace sher::net
