#include "signaling/broker.h"
#include "signaling/rendezvous.h"
#include "signaling/wan_code.h"
#include "signaling/wan_sdp.h"
#include <iostream>
#include <future>
#include <thread>
using namespace sher;
bool full_pair(bool internet){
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
            demand(info.remaining_ms>0&&info.remaining_ms<=120000,"code countdown");
            published.set_value(info.code);
        },[&](const auto& v,const auto&){return same(true,v);},{},!internet,internet);}
        catch(...){failure=std::current_exception();try{published.set_exception(failure);}catch(...){}}
    });
    demand(code.wait_for(35s)==std::future_status::ready,"full path code timeout");
    const auto pin=code.get();
    demand(net::valid_connect_code(pin),"invalid request code");
    auto b=net::introduce_unified(false,pin,{},{},[&](const auto& v,const auto&){return same(false,v);},{},!internet,internet);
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
            demand(full_pair(false),"two LAN endpoints did not establish authenticated P2P");
            std::cout<<"PASS: 127.0.0.1 only: 4-digit fixture + ICE + DTLS.\n";
            net::cleanup();return 0;
        }
        if(std::string_view(argv[1])=="--probe-broker"){
            demand(net::broker::status()==net::broker::Status::Active,"v5 broker inactive");
            net::Peer local("",net::Peer::Route::Broker);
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
            demand(full_pair(true),"two internet endpoints did not establish authenticated P2P");
            std::cout<<"PASS: Broker request code and authenticated ICE + DTLS (no media).\n";
            net::cleanup();return 0;
        }
        if(std::string_view(argv[1])!="--probe-live")return 2;
        net::Peer peer("",net::Peer::Route::Broker);
        const auto sdp=net::wan::broker_sanitize(peer.local(true,{}),true,false);
        demand(!sdp.empty()&&net::wan::description(sdp,true),"cloud STUN provided no admissible public route");
        std::cout<<"PASS: public IPv4 ICE routes gathered through STUN with no private address in wire SDP.\n";
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<"\n";net::cleanup();return 1;}
    net::cleanup();
}
