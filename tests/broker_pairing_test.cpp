#ifndef SHER_BROKER_LOOPBACK_TEST
#error This integration test must use the separate 127.0.0.1-only transport.
#endif
#include "app/api.h"
#include "capture/device.h"
#include "signaling/broker.h"
#include "signaling/rendezvous.h"
#include "signaling/wan_sdp.h"
#include <iostream>
#include <thread>
namespace sher {
// Only synthetic display content, no input, audio or clipboard access.
struct ControlledTest {
    static Engine endpoint(){return Engine(Engine::FixtureTag{});}
};
}
namespace {
using namespace sher;
using namespace std::chrono_literals;
std::string ascii(std::wstring_view value){
    std::string text;
    for(auto c:value){demand(c>=32&&c<127,"non-ASCII fixture data");text.push_back(static_cast<char>(c));}
    return text;
}
void observe(const Snapshot& s,bool pending){
    demand(s.state!=State::Verifying&&s.comparison.empty()&&!s.matched,"unexpected comparison screen");
    demand(s.state==State::Listening||s.code.empty(),"retained request code");
    if(pending){
        const auto& p=s.permissions;
        demand(!p.view&&!p.ink&&!p.mouse&&!p.keyboard&&!p.clipboard&&!s.frame&&!s.monitor&&
               s.state!=State::Sharing&&s.state!=State::Viewing,"unapproved data");
    }
}
bool closed(const Snapshot& s){
    return (s.state==State::Idle||s.state==State::Error)&&!s.session&&!s.monitor&&!s.frame&&s.peer.empty();
}
template<class F>void until(Engine& host,Engine& guest,bool pending,F check,bool ending=false){
    const auto deadline=now()+13s;
    while(now()<deadline){
        const auto a=host.snapshot(),b=guest.snapshot();
        observe(a,pending);observe(b,pending);
        if(check(a,b))return;
        if(!ending&&(a.state==State::Error||b.state==State::Error)){
            // Fixture reports fixed exception labels, never request data.
            const auto& error=a.state==State::Error?a.message:b.message;
            for(auto label:{L"broker protocol mismatch",L"broker protocol",L"broker offline",
                    L"ICE direct connection failed",L"ICE public route unavailable",L"fixture remote description",
                    L"broker link lost",L"broker disabled",L"broker missing",L"invalid grant",L"invalid request code"})
                if(error==label)throw std::runtime_error(ascii(error));
            throw std::runtime_error("fixture endpoint error");
        }
        std::this_thread::sleep_for(5ms);
    }
    throw std::runtime_error("fixture timed out");
}
void select_mode(bool local){
    if(local)demand(SetEnvironmentVariableW(L"SHER_FIXTURE_NO_HAIRPIN",L"1")!=FALSE,"fixture mode");
    else (void)SetEnvironmentVariableW(L"SHER_FIXTURE_NO_HAIRPIN",nullptr);
}
void session(bool local){
    select_mode(local);
    auto host=ControlledTest::endpoint(),guest=ControlledTest::endpoint();
    host.listen(!local);
    until(host,guest,true,[](const Snapshot& a,const Snapshot&){return a.state==State::Listening;});
    const auto invitation=host.snapshot();
    demand(invitation.wan_ready&&net::valid_connect_code(invitation.code)&&invitation.remaining_seconds>0,
           "not a fresh broker code");
    const auto target=host.monitors().at(0).id;
    host.approve(target,{true},{480,15}); // Premature approval may not carry over.
    guest.connect(invitation.code,!local);
    until(host,guest,true,[](const Snapshot& a,const Snapshot& b){
        return a.state==State::Pending&&b.state==State::Waiting;
    });
    const auto route=local?L"LAN / P2P / DTLS":L"Internet / P2P / DTLS";
    const auto started=now();
    until(host,guest,true,[&](const Snapshot& a,const Snapshot& b){
        demand(a.state==State::Pending&&b.state==State::Waiting&&a.host&&!b.host&&a.session&&
               a.peer==route&&b.peer==route,"wrong route or early grant");
        return now()>=started+450ms&&a.stats.rtt_ms>=0&&b.stats.rtt_ms>=0;
    });
    bool consumed=false;
    try{
        net::broker::Room extra;
        (void)extra.claim(ascii(invitation.code),{});
    }catch(const std::exception& e){consumed=std::string_view(e.what())=="broker missing";}
    demand(consumed,"used code not consumed");
    if(local){
        host.approve(target,{true},{480,15});
        until(host,guest,false,[](const Snapshot& a,const Snapshot& b){
            const auto& p=b.permissions;
            demand(!p.ink&&!p.mouse&&!p.keyboard&&!p.clipboard,"extra grant");
            return a.state==State::Sharing&&b.state==State::Viewing&&a.session==b.session&&
                   a.monitor==b.monitor&&b.frame&&b.frame->height==480&&p.view;
        });
        guest.disconnect();
    }else host.deny();
    until(host,guest,false,[](const Snapshot& a,const Snapshot& b){return closed(a)&&closed(b);},true);
    std::cout<<(local?"PASS: v5 without original ICE candidates; scoped LAN hint, view-only approval, synthetic frame\n":
                      "PASS: v5 loopback direct, no comparison, host denial with no media\n");
}
void cancel(){
    auto host=ControlledTest::endpoint(),unused=ControlledTest::endpoint();
    host.listen(true);
    until(host,unused,true,[](const Snapshot& a,const Snapshot&){return a.state==State::Listening;});
    host.disconnect();
    until(host,unused,true,[](const Snapshot& a,const Snapshot& b){return closed(a)&&closed(b);},true);
}
void pins(){
    select_mode(false);
    net::Peer host("",net::Peer::Route::Broker),guest("",net::Peer::Route::Broker);
    auto offer=net::wan::broker_sanitize(host.local(true,{}),true,true);
    demand(!offer.empty(),"fixture offer");
    guest.remote_wan(true,offer);
    auto answer=net::wan::broker_sanitize(guest.local(false,{}),false,true);
    demand(!answer.empty(),"fixture answer");
    host.remote_wan(false,answer);
    demand(host.wait_ready({},3500)&&guest.wait_ready({},3500),"fixture direct ICE");
    auto bad=answer;
    constexpr std::string_view marker="a=fingerprint:sha-256 ";
    const auto start=bad.find(marker);
    demand(start!=bad.npos,"missing fingerprint");
    auto& key=bad[start+marker.size()];
    key=key=='A'?'B':'A';
    demand(!host.begin_broker_binding(true,offer,bad),"wrong fingerprint accepted");
    demand(!host.begin_broker_binding(true,offer,answer),"peer reused after binding failed");
    demand(!guest.begin_broker_binding(true,offer,answer),"wrong peer role accepted");
}
}
int main(int argc,char** argv){
    try{
        if(argc!=2||std::string_view(argv[1])!="--loopback")return 2;
        demand(net::broker::fixture()&&net::broker::origin().empty(),"broker fixture required");
        Apartment apartment;
        net::NetworkRuntime network;
        media::Runtime media_runtime;
        struct Cleanup{~Cleanup(){net::cleanup();}} cleanup;
        pins();
        session(false);
        session(true);
        cancel();
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}
}
