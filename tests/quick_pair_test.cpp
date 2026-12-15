#include "signaling/quick_pair.h"
#include "signaling/pairing.h"
#include "signaling/wan_invite.h"
#include <atomic>
#include <future>
#include <iostream>
#include <mutex>

using namespace sher;
using namespace sher::net;
using namespace std::chrono_literals;

namespace {
struct Invitation{std::wstring code;uint16_t port;};
std::atomic_uint64_t checks{};
void check(bool ok,const char* message){++checks;demand(ok,message);}
void transcript() {
    using pairing::Proof;using pairing::Route;
    const Proof p(Route::Broker,"0732","hostSDP","guestSDP");
    check(p.shown.size()==39,"eight fixed fingerprint groups");
    for(size_t i=0;i<p.shown.size();++i)check(i%5==4?p.shown[i]==L'-':
        std::wstring_view(L"0123456789ABCDEF").find(p.shown[i])!=std::wstring_view::npos,"fingerprint format");
    check(p.hash==Proof(Route::Broker,"0732","hostSDP","guestSDP").hash,"unequal identical transcript");
    check(p.hash!=Proof(Route::CustomBroker,"0732","hostSDP","guestSDP").hash,"mode not bound");
    check(p.hash!=Proof(Route::Broker,"7320","hostSDP","guestSDP").hash,"locator not bound");
    check(p.hash!=Proof(Route::Broker,"0732","guestSDP","hostSDP").hash,"roles not bound");
    check(Proof(Route::Broker,"0732","ab","c").hash!=Proof(Route::Broker,"0732","a","bc").hash,"no length binding");
}
void run(LocalQuick mode,const char* description){
    auto begin=now();
    std::mutex lock;
    std::wstring first,second;
    bool localOk[2]{},bothOk[2]{};
    const Match hostMatch=[&](const auto& value,const auto& name){
        std::lock_guard guard(lock);
        if(value.empty()){bothOk[0]=localOk[0]&&localOk[1];return bothOk[0];}
        demand(value.size()==39&&!name.empty(),"host did not verify elected path");
        if(first.empty())first=value;
        demand(first==value,"changed host comparison");
        localOk[0]=true;return true;
    };
    const Match guestMatch=[&](const auto& value,const auto& name){
        std::lock_guard guard(lock);
        if(value.empty()){bothOk[1]=localOk[0]&&localOk[1];return bothOk[1];}
        demand(value.size()==39&&!name.empty(),"guest did not verify elected path");
        if(second.empty())second=value;
        demand(second==value,"changed guest comparison");
        if(!localOk[0]||first!=second)return false;
        localOk[1]=true;return true;
    };

    uint16_t hostPort{};
    std::promise<Invitation> published;
    auto announcement=published.get_future();
    Connection host;
    std::exception_ptr fault;
    std::jthread listen([&](std::stop_token stop){
        try{
            host=introduce_quick_local(true,{},stop,[&](const ReadyInfo& data){
                check(hostPort>=1024&&data.remaining_ms<=20000&&data.remaining_ms>0&&data.wan_ready&&
                      wan::invitation(data.code).has_value(),"not a ready bounded fixture invitation");
                published.set_value({data.code,hostPort});
            },hostMatch,{},hostPort,mode);
        }catch(...){
            fault=std::current_exception();
            try{published.set_exception(fault);}catch(...){}
        }
    });
    check(announcement.wait_for(4s)==std::future_status::ready,"loopback invite timeout");
    auto data=announcement.get();
    auto guest=introduce_quick_local(false,data.code,{},{},guestMatch,{},data.port,mode);
    listen.join();if(fault)std::rethrow_exception(fault);
    check(bothOk[0]&&bothOk[1]&&first==second,"both comparison confirmations are required");
    const bool expectedRelay=mode!=LocalQuick::DirectAllowed;
    check(host.peer&&guest.peer&&host.peer->valid_active_route()&&guest.peer->valid_active_route(),"missing elected route");
    check(host.peer->is_relayed()==expectedRelay&&guest.peer->is_relayed()==expectedRelay,"peers elected different routes");
    check(host.peer->send(Lane::Session,std::array<uint8_t,4>{1,4,4,0}),"missing post-match transport");
    bool got=false;
    const auto end=now()+3s;
    while(!got&&now()<end){
        for(const auto& m:guest.peer->drain())
            if(m.lane==Lane::Session&&m.data==std::vector<uint8_t>{1,4,4,0})got=true;
        guest.peer->wait(5);
    }
    check(got,"post-match data missed");
    std::cout<<"PASS "<<description<<" elapsed_ms="<<elapsed(begin)<<"\n";
}
}
int main(){
    try{
        NetworkRuntime runtime;
        transcript();
        run(LocalQuick::DirectAllowed,"host selects direct after HTTP/DTLS proof");
        run(LocalQuick::RelayOnly,"UDP unavailable: authenticate WebSocket relay");
        run(LocalQuick::GraceFallback,"UDP candidate appears but fails: automatic relay");
        cleanup();
        std::cout<<"PASS "<<checks.load()<<" bounded checks, localhost-only native rendezvous\n";
        return 0;
    }catch(const std::exception& e){
        std::cerr<<"quick local: "<<e.what()<<"\n";cleanup();return 1;
    }
}
