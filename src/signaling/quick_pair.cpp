#include "signaling/quick_pair.h"
#include "signaling/quick_http.h"
#include "signaling/wan_invite.h"
#include "signaling/wan_sdp.h"
#include "signaling/lan.h"
#include "signaling/pairing.h"
#include "security/jwe.h"
#include "network/relay.h"
#include <future>
#include <thread>
#include <optional>
#ifdef SHER_RELAY_PROBE
#include <array>
#endif

namespace sher::net {
namespace {
using namespace std::chrono_literals;
using quick_http::Result;
using Mode=pairing::Route;
constexpr std::string_view direct_label="SherScreenPro/0.6.3/QuickDirect\r\n";
constexpr std::string_view relay_label="SherScreenPro/0.6.3/QuickRelay\r\n";
constexpr std::string_view hello_label="SherScreenPro/0.6.3/QuickHello\r\n";
constexpr uint64_t direct_grace=8000, fallback_grace=15000, unanswered_grace=4000;
#ifdef SHER_RELAY_PROBE
bool probe_mode(std::string_view mode){
    std::array<char,32> value{};
    const auto n=GetEnvironmentVariableA("SHER_PROBE_MODE",value.data(),static_cast<DWORD>(value.size()));
    return n>0&&n<value.size()&&std::string_view(value.data(),n)==mode;
}
#endif

struct Local {
#ifdef SHER_QUICK_HTTP_TESTING
    std::uint16_t* port{};
    LocalQuick mode{LocalQuick::DirectAllowed};
    bool active()const{return port!=nullptr;}
#else
    bool active()const{return false;}
#endif
};
std::wstring wide(std::string_view s){return {s.begin(),s.end()};}
void phase(const Progress& progress,Phase value){if(progress)progress(value);}
void check(Result r,bool join) {
    switch(r){
    case Result::ok:return;
    case Result::cancelled:throw std::runtime_error("cancelled");
    case Result::expired:throw std::runtime_error(join?"code not found":"invitation expired");
    case Result::denied:throw std::runtime_error(join?"code not found":"invitation denied");
    case Result::unavailable:throw std::runtime_error("quick tunnel unavailable");
    case Result::busy:throw std::runtime_error("quick tunnel busy");
    case Result::invalid:throw std::runtime_error("invalid invitation");
    default:throw std::runtime_error("Rendezvous unavailable");
    }
}
struct Erase {
    std::string& s;
    ~Erase(){if(!s.empty())SecureZeroMemory(s.data(),s.size());}
};
std::string seal_message(const security::Secret& key,bool offer,std::string_view domain,std::string_view value){
    std::string plain(domain);Erase erase{plain};plain.append(value);
    auto sealed=security::seal(key,offer,plain);
    demand(!sealed.empty(),"invitation encryption failed");
    return sealed;
}
bool read_message(const security::Secret& key,bool offer,std::string_view domain,std::string_view sealed,std::string& out){
    out.clear();std::string plain;Erase erase{plain};
    if(!security::unseal(key,offer,sealed,plain)||!plain.starts_with(domain))return false;
    out.assign(plain.begin()+static_cast<std::ptrdiff_t>(domain.size()),plain.end());
    return true;
}
std::unique_ptr<Peer> direct_peer(Local local){
    // Loopback exists only in the separately compiled test harness. WAN
    // invitations never exchange RFC1918/loopback host candidates.
    return local.active()?std::make_unique<Peer>(relay::loopback,false):
                          std::make_unique<Peer>("",true,false);
}
std::string candidate(Peer& peer,bool host,Local local,std::stop_token stop){
    auto text=peer.local(host,stop,peer.has_relay()?6000u:3000u);
    if(local.active())return lan::description(text,relay::loopback)?std::move(text):std::string{};
    return wan::internet_sanitize(text,host,false,peer.has_relay());
}
bool valid_candidate(std::string_view text,bool host,Local local){
    return local.active()?lan::description(text,relay::loopback):wan::internet_description(text,host,false,true);
}
void apply(Peer& peer,bool host,const std::string& text,Local local){
    if(local.active())peer.remote(host,text,relay::loopback);
    else peer.remote_wan(host,text);
}
bool ready(const Peer& peer,Local local){
    return peer.ready()&&(local.active()?peer.direct(relay::loopback,relay::loopback):peer.direct_wan());
}
Result start(quick_http::Host& host,std::string_view sealed,quick_http::Endpoint& ep,std::stop_token stop,Local local){
#ifdef SHER_QUICK_HTTP_TESTING
    if(local.active())return host.start_loopback(sealed,ep,*local.port,stop,20000);
#else
    (void)local;
#endif
    return host.start(sealed,ep,stop);
}
Result transfer(const quick_http::Endpoint& ep,bool post,std::string_view data,std::string& out,
                std::stop_token stop,Local local){
#ifdef SHER_QUICK_HTTP_TESTING
    if(local.active())return quick_http::test_exchange(ep,*local.port,post,data,out,stop);
#else
    (void)local;
#endif
    return post?quick_http::post_answer(ep,data,stop):quick_http::get_offer(ep,out,stop);
}
std::unique_ptr<relay::Channel> open_link(const quick_http::Endpoint& ep,std::stop_token stop,Local local){
#ifdef SHER_QUICK_HTTP_TESTING
    if(local.active())return relay::dial_loopback(ep,*local.port,stop);
#else
    (void)local;
#endif
    return relay::dial(ep,stop);
}
struct Route {
    std::unique_ptr<Peer> peer;
    pairing::Proof proof;
};
Connection confirm(Route route,bool host,std::stop_token stop,const Match& match,const Progress& progress,
                   bool selectionReceived=false){
    phase(progress,Phase::Authenticating);
    pairing::confirm(*route.peer,host,route.proof,stop,match,selectionReceived);
    auto label=route.peer->route();
    return {std::move(route.peer),std::move(label)};
}
struct Hello {
    std::unique_ptr<relay::Channel> link;
    bool posted{};
};
Hello read_hello(std::unique_ptr<relay::Channel> link,const security::Secret& key,std::stop_token stop){
    std::uint8_t type{};std::string envelope,hello;Erase erase{hello};
    demand(relay::receive_control(*link,type,envelope,stop,5000)&&type==relay::hello&&
           read_message(key,false,hello_label,envelope,hello)&&(hello=="0"||hello=="1"),
           "relay hello rejected");
    return {std::move(link),hello=="1"};
}
Route setup_relay(bool host,std::unique_ptr<relay::Channel> link,std::shared_ptr<quick_http::Host> connector,
                  std::string offered,const security::Secret& key,std::string_view scope,std::stop_token stop){
    std::string offer,answer;
    auto peer=std::make_unique<Peer>(relay::loopback,false);
    auto bridge=std::make_shared<relay::Bridge>(std::move(link));
    if(connector)bridge->retain(std::move(connector));
    auto receive=[&](std::string_view sealed,bool sendingHost){
        auto& remote=sendingHost?offer:answer;
        demand(read_message(key,sendingHost,relay_label,sealed,remote),"relay description rejected");
        // The other bridge's port is signed observation metadata only. Nothing
        // from peer SDP determines the destination to which this client sends.
        bridge->expect_peer_observation(relay::loopback_port(remote));
        peer->remote(sendingHost,relay::repoint(remote,bridge->port()),relay::loopback);
    };
    auto send=[&](bool sendingHost){
        const auto local=peer->local(sendingHost,stop);
        bridge->pin(relay::loopback_port(local));
        auto& ours=sendingHost?offer:answer;
        ours=relay::repoint(local,bridge->port());
        demand(relay::send_control(bridge->channel(),sendingHost?relay::choose_relay:relay::relay_answer,
                    seal_message(key,sendingHost,relay_label,ours),stop),"relay link lost");
    };
    if(host){
        send(true);
        std::uint8_t type{};
        demand(relay::receive_control(bridge->channel(),type,offered,stop,16000)&&type==relay::relay_answer,
               "relay answer missing");
        receive(offered,false);
    }else{
        receive(offered,true);
        send(false);
    }
    peer->attach_relay(bridge);bridge->start();
    demand(peer->wait_ready(stop,18000)&&peer->relayed(),"relay connection failed");
    return {std::move(peer),pairing::Proof(Mode::QuickRelay,scope,offer,answer)};
}
Connection host_impl(std::stop_token stop,const UnifiedReady& publish,const Match& match,const Progress& progress,Local local){
    std::unique_ptr<Peer> direct;
    std::string offer,answer;
#ifdef SHER_QUICK_HTTP_TESTING
    const bool relayOnly=local.active()&&local.mode==LocalQuick::RelayOnly;
#elif defined(SHER_RELAY_PROBE)
    const bool relayOnly=probe_mode("relay-only");
#else
    constexpr bool relayOnly=false;
#endif
    if(!relayOnly){
        try{direct=direct_peer(local);offer=candidate(*direct,true,local,stop);}
        catch(...){if(stop.stop_requested())throw;}
    }
    if(offer.empty())direct.reset();
    security::Secret key;key.generate();
    const auto sealed=seal_message(key,true,direct_label,offer);
    auto connector=std::make_shared<quick_http::Host>();
    quick_http::Endpoint ep;Erase erase{ep.path};
    check(start(*connector,sealed,ep,stop,local),false);
    auto code=L"SSP4 "+wide(ep.host)+L" "+wide(ep.path)+L" "+wide(key.export_code());
    const auto ttl=connector->remaining_ms();
    demand(ttl>0&&ttl<=120000&&!stop.stop_requested(),"invitation expired");
    publish({std::move(code),ttl,true});

    uint64_t answerAt{},helloAt{};
    unsigned rejected{};
    bool signaling=true,waitingHello=false;
    Hello welcomed;
    std::future<Hello> future;
    std::jthread helloReader;
    while(!stop.stop_requested()){
        if(direct&&answerAt&&ready(*direct,local)){
            if(local.active())direct->pin_lan(relay::loopback,relay::loopback);
            // Only the host chooses. The chosen ICE/DTLS peer sends the
            // transcript-bound Choose proof; the guest never infers selection
            // from a closed tunnel or from its own UDP connection state.
            if(helloReader.joinable()){helloReader.request_stop();helloReader.join();}
            welcomed.link.reset();
            connector.reset();
            return confirm({std::move(direct),pairing::Proof(Mode::QuickDirect,ep.path,offer,answer)},
                           true,stop,match,progress);
        }
        if(waitingHello&&future.wait_for(0ms)==std::future_status::ready){
            waitingHello=false;
            try{welcomed=future.get();helloAt=millis();}catch(...){signaling=false;}
        }
        const auto t=millis();
        if(welcomed.link&&(!direct||!welcomed.posted||
           (!answerAt&&t-helloAt>=unanswered_grace)||(answerAt&&(t-answerAt>=direct_grace||direct->failed())))){
            phase(progress,Phase::Relay);
            direct.reset(); // direct is retired before sending a relay offer
            return confirm(setup_relay(true,std::move(welcomed.link),std::move(connector),{},key,ep.path,stop),
                           true,stop,match,progress);
        }
        if(!welcomed.link&&!waitingHello&&answerAt&&t-answerAt>=direct_grace+fallback_grace)
            throw std::runtime_error("relay unavailable");
        if(!welcomed.link&&!waitingHello&&!answerAt&&!signaling)
            throw std::runtime_error("relay unavailable");
        if(!signaling){
            std::this_thread::sleep_for(20ms);
            continue;
        }
        std::string incoming;bool upgraded=false;
        auto result=connector->next(incoming,upgraded,stop,35);
        if(result==Result::pending)continue;
        if(result!=Result::ok){
            if(welcomed.link||waitingHello||answerAt){signaling=false;continue;}
            check(result,false);
        }
        if(upgraded){
            std::unique_ptr<relay::Channel> link;
            try{link=relay::serve(connector->take_link());}catch(...){signaling=false;continue;}
            std::promise<Hello> promise;
            future=promise.get_future();waitingHello=true;
            helloReader=std::jthread([&,socket=std::move(link),p=std::move(promise)](std::stop_token own) mutable {
                std::stop_source combined;
                std::stop_callback canceled(stop,[&]{combined.request_stop();});
                std::stop_callback retired(own,[&]{combined.request_stop();});
                try{p.set_value(read_hello(std::move(socket),key,combined.get_token()));}
                catch(...){p.set_exception(std::current_exception());}
            });
            continue;
        }
        if(answerAt||!direct)continue;
        if(!read_message(key,false,direct_label,incoming,answer)||!valid_candidate(answer,false,local)){
            if(++rejected>=quick_http::max_submissions&&!waitingHello&&!welcomed.link)
                throw std::runtime_error("invitation denied");
            continue;
        }
        phase(progress,Phase::Direct);
#ifdef SHER_QUICK_HTTP_TESTING
        if(!(local.active()&&local.mode==LocalQuick::GraceFallback))
#elif defined(SHER_RELAY_PROBE)
        if(!probe_mode("grace"))
#endif
        apply(*direct,false,answer,local);
        answerAt=millis();
    }
    throw std::runtime_error("cancelled");
}
Connection guest_impl(const std::wstring& code,std::stop_token stop,const Match& match,const Progress& progress,Local local){
    auto inv=wan::invitation(code);
    demand(inv.has_value(),"invalid invitation");
    Erase eraseKey{inv->key},eraseBearer{inv->bearer};
    security::Secret key;
    demand(key.from_code(inv->key),"invalid invitation");
    quick_http::Endpoint ep{inv->host,inv->bearer};Erase erasePath{ep.path};
    std::string sealed,offer,answer;
    check(transfer(ep,false,{},sealed,stop,local),true);
    demand(read_message(key,true,direct_label,sealed,offer),"comparison protocol mismatch");
    demand(offer.empty()||valid_candidate(offer,true,local),"invalid Internet ICE route");

    std::unique_ptr<Peer> direct;
    std::optional<pairing::Proof> proof;
    if(!offer.empty()){
        try{
            direct=direct_peer(local);
            apply(*direct,true,offer,local);
            answer=candidate(*direct,false,local,stop);
        }catch(...){if(stop.stop_requested())throw;}
        if(!answer.empty()){
            phase(progress,Phase::Direct);
            std::string unused;
            const auto result=transfer(ep,true,seal_message(key,false,direct_label,answer),unused,stop,local);
            // A TCP response may be lost after posting. Keep the authenticated
            // alternate path available only for transport uncertainty.
            if(result!=Result::network)check(result,true);
            proof.emplace(Mode::QuickDirect,ep.path,offer,answer);
        }else direct.reset();
    }
    std::promise<Route> promise;
    auto relayResult=promise.get_future();
    std::jthread alternate([&,p=std::move(promise)](std::stop_token own) mutable {
        try{
            auto link=open_link(ep,own,local);
            demand(link!=nullptr,"relay unavailable");
            demand(relay::send_control(*link,relay::hello,seal_message(key,false,hello_label,proof?"1":"0"),own),
                   "relay unavailable");
            std::uint8_t type{};std::string offered;
            demand(relay::receive_control(*link,type,offered,own,22000)&&type==relay::choose_relay,"relay unavailable");
            // Authenticate the new route before changing UI state or placing
            // any remote-loopback data in libdatachannel.
            std::string authenticated;
            demand(read_message(key,true,relay_label,offered,authenticated),"relay description rejected");
            (void)relay::loopback_port(authenticated);
            phase(progress,Phase::Relay);
            p.set_value(setup_relay(false,std::move(link),{},std::move(offered),key,ep.path,own));
        }catch(...){p.set_exception(std::current_exception());}
    });
    std::stop_callback cancelAlternate(stop,[&]{alternate.request_stop();});
    bool alternateDone=false;
    std::exception_ptr failure;
    const auto end=now()+48s;
    bool localPinned=false;
    while(!stop.stop_requested()&&now()<end){
        if(direct&&local.active()&&!localPinned&&ready(*direct,local)){
            direct->pin_lan(relay::loopback,relay::loopback);localPinned=true;
        }
        if(direct&&proof&&ready(*direct,local)&&pairing::host_selected(*direct,*proof)){
            alternate.request_stop();alternate.join();
            return confirm({std::move(direct),std::move(*proof)},false,stop,match,progress,true);
        }
        if(!alternateDone&&relayResult.wait_for(0ms)==std::future_status::ready){
            alternateDone=true;
            std::optional<Route> chosen;
            try{chosen.emplace(relayResult.get());}catch(...){failure=std::current_exception();}
            if(chosen){direct.reset();return confirm(std::move(*chosen),false,stop,match,progress);}
        }
        if((!direct||direct->failed())&&alternateDone){
            if(failure)std::rethrow_exception(failure);
            break;
        }
        if(direct&&!direct->failed())direct->wait(20);else std::this_thread::sleep_for(20ms);
    }
    if(stop.stop_requested())throw std::runtime_error("cancelled");
    throw std::runtime_error("relay unavailable");
}
}
Connection host_quick_internet(std::stop_token stop,const UnifiedReady& publish,const Match& match,const Progress& progress){
    return host_impl(stop,publish,match,progress,{});
}
Connection guest_quick_internet(const std::wstring& code,std::stop_token stop,const Match& match,const Progress& progress){
    return guest_impl(code,stop,match,progress,{});
}
#ifdef SHER_QUICK_HTTP_TESTING
Connection introduce_quick_local(bool host,const std::wstring& code,std::stop_token stop,const UnifiedReady& publish,
                                 const Match& match,const Progress& progress,std::uint16_t& port,LocalQuick mode){
    demand(match&&(host?(code.empty()&&publish):port>=1024),"invalid loopback fixture");
    const Local local{&port,mode};
    return host?host_impl(stop,publish,match,progress,local):guest_impl(code,stop,match,progress,local);
}
#endif
}
