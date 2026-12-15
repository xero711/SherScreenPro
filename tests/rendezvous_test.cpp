#include "signaling/rendezvous.h"
#include "signaling/lan.h"
#include "signaling/wan_invite.h"
#include <future>
#include <iostream>
using namespace sher;
using namespace sher::net;
using namespace std::chrono_literals;
int main(){
    NetworkRuntime runtime;
    int status=1;
    try{
        for(auto invite:{L"0000",L"0142",L"4821",L"9999"})
            demand(valid_invitation(invite),"valid 4-digit invitation rejected");
        for(auto invite:{L"100.64.0.0 0000",L"100.127.255.255 9999",L"100.100.10.1 0142",
                         L"100.63.255.255 0000",L"100.128.0.0 1111",L"8.8.8.8 1234",L"192.168.1.3 1234",
                         L"100.99.03.1 1234",L"100.99.256.1 1234",L"100.99.1.1  1234",L"100.99.1.1:80 1234",
                         L"100.99.1.1 1234\n",L"100.99.1.1 12345",L"100.99.1 1234",L"100.99.1.1.1 1234"})
            demand(!valid_invitation(invite),"non-4-digit invitation accepted");
        const auto decoded=lan::tail_invite(L"100.100.10.1 0142");
        demand(decoded&&decoded->address==0x64640a01u&&decoded->pin==L"0142","Tailscale route not parsed faithfully");
        const auto wan=wan::invitation(L"SSP4 demo-test.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA");
        demand(wan&&wan->host=="demo-test.trycloudflare.com","Internet code rejected");
        for(auto bad:{L"SSP4 example.org AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA",
            L"SSP4 example.trycloudflare.com.invalid AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA",
            L"SSP4 user@a.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA",
            L"SSP4 a.trycloudflare.com:443 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA",
            L"SSP4 a.b.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA",
            L"SSP4 a.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA_A AAAAAAAAAAAAAAAAAAAAAA",
            L"SSP4 a.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA "})
            demand(!wan::invitation(bad),"Internet invitation rejected incorrectly");
        if(GetEnvironmentVariableW(L"SHER_TEST_TAIL_ADAPTER",nullptr,0)){
            std::stop_source stop;
            try{
                auto unused=introduce(true,{},stop.get_token(),[&](auto invite){
                    demand(lan::tail_invite(invite).has_value(),"VPN bind did not produce a valid invitation");
                    stop.request_stop();
                },[](const auto&,const auto&){return false;},false,true);
            }catch(...){if(!stop.stop_requested())throw;}
            demand(stop.stop_requested(),"Tailscale interface bind not exercised");
            std::cout<<"PASS: native TCP and UDP listeners bound to Tailscale only; canceled before data exchange\n";
        }
        std::promise<std::wstring> ready;
        auto result=ready.get_future();
        Connection a;std::exception_ptr error;
        std::mutex mutex;
        std::wstring first,second;
        auto confirm=[&](bool listener,const std::wstring& supplied,const std::wstring& remote){
            demand(remote==L"127.0.0.1","wrong scope");
            std::lock_guard l(mutex);
            if(supplied.empty())return !first.empty()&&first==second;
            auto& self=listener?first:second;
            if(self.empty())self=supplied;
            demand(self.size()==19&&self==supplied,"inconsistent comparison");
            return first==second;
        };
        std::jthread host([&](std::stop_token stop){
            try{
                a=introduce(true,{},stop,[&](auto code){ready.set_value(code);},
                    [&](const auto& shown,const auto& ip){return confirm(true,shown,ip);},true);
            }catch(...){error=std::current_exception();try{ready.set_exception(error);}catch(...){}}
        });
        demand(result.wait_for(6s)==std::future_status::ready,"no local invitation");
        auto code=result.get();
        demand(valid_invitation(code),"locator validation");
        auto wrong=code;wrong[0]=wrong[0]==L'9'?L'0':L'9';
        bool rejected=false,comparisonAttempted=false;
        try{auto bad=introduce(false,wrong,{},{},[&](const auto&,const auto&){comparisonAttempted=true;return false;},true);}
        catch(const std::exception& e){rejected=std::string_view(e.what())=="locator not found";}
        demand(rejected&&!comparisonAttempted,"invalid locator accepted");
        auto b=introduce(false,code,{},{},[&](const auto& text,const auto& ip){return confirm(false,text,ip);},true);
        host.join();if(error)std::rethrow_exception(error);
        demand(a.peer&&a.peer->ready()&&b.peer&&b.peer->ready(),"not connected");
        uint8_t value[]{1,2,3};demand(b.peer->send(Lane::Session,value),"control send");
        auto until=now()+1500ms;bool got=false;
        while(now()<until&&!got){
            a.peer->wait(25);
            auto incoming=a.peer->drain();got=incoming.size()==1&&incoming[0].data.size()==3;
        }
        demand(got,"message missing");
        rejected=false;
        try{auto stale=introduce(false,code,{},{},[](const auto&,const auto&){return false;},true);}
        catch(...){rejected=true;}
        demand(rejected,"consumed invitation still valid");
        std::cout<<"PASS: wrong and consumed locators rejected, matched TLS -> direct WebRTC, 127.0.0.1 only\n";
        status=0;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;}
    cleanup();return status;
}
