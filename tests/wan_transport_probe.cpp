#include "signaling/quick_http.h"
#include "signaling/broker.h"
#include "signaling/rendezvous.h"
#include "signaling/wan_code.h"
#include "signaling/wan_sdp.h"
#include "security/jwe.h"
#include <iostream>
#include <future>
#include <thread>
namespace q=sher::quick_http;
using namespace sher;
bool full_pair(bool internet,bool quick_tunnel){
    using namespace std::chrono_literals;
    std::promise<std::wstring> published;
    auto code=published.get_future();
    std::exception_ptr failure;
    net::Connection a;
    std::mutex compareLock;std::wstring hostCompare,guestCompare;
    auto same=[&](bool host,const auto& value){
        std::lock_guard g(compareLock);
        if(!value.empty())(host?hostCompare:guestCompare)=value;
        return !hostCompare.empty()&&hostCompare==guestCompare;
    };
    std::jthread server([&](std::stop_token stop){
        try{a=net::introduce_unified(true,{},stop,[&](const net::ReadyInfo& info){
            demand(info.remaining_ms>0&&info.remaining_ms<=120000,"invite countdown");
            published.set_value(info.code);
        },[&](const auto& v,const auto&){return same(true,v);},{},false,internet,quick_tunnel);}
        catch(...){failure=std::current_exception();try{published.set_exception(failure);}catch(...){}}
    });
    demand(code.wait_for(35s)==std::future_status::ready,"full path invite timeout");
    const auto invite=code.get();
    std::cout<<"Published invite len="<<invite.size()<<"\n";
    auto b=net::introduce_unified(false,invite,{},{},[&](const auto& v,const auto&){return same(false,v);},{},false,internet);
    server.join();
    if(failure)std::rethrow_exception(failure);
    if(a.peer&&b.peer){
        std::wcout<<L"Connected routes: host="<<a.peer->route()<<L" guest="<<b.peer->route()<<L"\n";
    }
    return a.peer&&b.peer&&a.peer->ready()&&b.peer->ready()&&a.peer->valid_active_route()&&b.peer->valid_active_route();
}
int main(int argc,char** argv){
    if(argc!=2)return 2;
    net::NetworkRuntime sockets;
    try{
        if(std::string_view(argv[1])=="--probe-pair"){
            demand(full_pair(false,false),"two LAN endpoints did not establish authenticated P2P");
            std::cout<<"PASS: LAN 4-digit rendezvous + ICE + DTLS between two endpoints.\n";
            net::cleanup();return 0;
        }
        if(std::string_view(argv[1])=="--probe-broker"){
            demand(net::broker::status()==net::broker::Status::Active,"v5 broker inactive");
            net::Peer local("",true,false);
            const auto offer=net::wan::broker_sanitize(local.local(true,{}),true,false);
            demand(!offer.empty()&&net::wan::description(offer,true),"broker_sanitize failed");
            auto answer=offer;
            const auto role=answer.find("a=setup:actpass\r\n");
            demand(role!=answer.npos,"role");
            answer.replace(role,15,"a=setup:active");
            demand(net::wan::description(answer,false),"synthetic answer");
            net::broker::Room host,guest;
            const auto pin=host.create(offer,{});
            demand(net::broker::digits(pin)&&host.remaining_ms()>0,"4-digit pin");
            demand(guest.claim(pin,{})==offer,"offer echo");
            guest.submit(answer,{});
            demand(host.wait({})==answer,"answer poll");
            demand(host.close(),"close");
            std::cout<<"PASS: live v5 4-digit broker ("<<net::broker::origin()<<") create/claim/answer/poll/delete OK\n";
            net::cleanup();return 0;
        }
        if(std::string_view(argv[1])=="--probe-internet"){
            demand(full_pair(true,true),"two internet endpoints did not establish authenticated P2P");
            std::cout<<"PASS: zero-setup IPv6/TURN Internet invite (Cloudflare quick tunnel + E2E JWE + ICE + DTLS)!\n";
            net::cleanup();return 0;
        }
        if(std::string_view(argv[1])!="--probe-live")return 2;
        net::Peer peer("",true);
        const auto sdp=net::wan::internet_sanitize(peer.local(true,{}),true,false,peer.has_relay());
        demand(!sdp.empty()&&net::wan::internet_description(sdp,true,false,true),"cloud STUN provided no admissible public route");
        std::cout<<"PASS: public IPv4/IPv6 ICE routes gathered through STUN with no private address in wire SDP.\n";
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<"\n";net::cleanup();return 1;}
    net::cleanup();
}
