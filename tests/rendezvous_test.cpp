#include "signaling/rendezvous.h"
#include "signaling/lan.h"
#include <future>
#include <iostream>
using namespace sher;
using namespace sher::net;
using namespace std::chrono_literals;
int main(){
    NetworkRuntime runtime;
    int status=1;
    try{
        for(auto sample:{L"0000",L"0142",L"4821",L"9999"})
            demand(valid_connect_code(sample),"valid 4-digit request code rejected");
        for(auto sample:{L"100.64.0.0 0000",L"100.127.255.255 9999",L"100.100.10.1 0142",
                         L"100.63.255.255 0000",L"100.128.0.0 1111",L"8.8.8.8 1234",L"192.168.1.3 1234",
                         L"100.99.03.1 1234",L"100.99.256.1 1234",L"100.99.1.1  1234",L"100.99.1.1:80 1234",
                         L"100.99.1.1 1234\n",L"100.99.1.1 12345",L"100.99.1 1234",L"100.99.1.1.1 1234"})
            demand(!valid_connect_code(sample),"non-4-digit request code accepted");
        // Reject legacy text, an IP + PIN, extra characters, and embedded NULs
        // at the routing boundary itself, before any state changes or I/O.
        const std::wstring invalid[]{
            L"SSP4 demo-test.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA",
            L"100.100.10.1 0142",L"192.168.0.1 0142",L"1234abcd",L"01234",L"123",
            L" 0123",L"1234 ",L"12 34",L"1234\n",L"０１２３",L"+123",L"",
            std::wstring(L"1234\0more",9),std::wstring(4096,L'0')
        };
        for(const auto& supplied:invalid)for(const bool internet:{false,true}){
            demand(!valid_connect_code(supplied),"invalid code accepted");
            bool callback=false,refused=false;
            try{
                (void)introduce_unified(false,supplied,{},
                    [&](const auto&){callback=true;},
                    [&](const auto&,const auto&){callback=true;return false;},
                    [&](auto){callback=true;},true,internet);
            }catch(const std::exception& e){refused=std::string_view(e.what())=="invalid request code";}
            demand(refused&&!callback,"invalid request entered pairing");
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
        demand(result.wait_for(6s)==std::future_status::ready,"no local request code");
        auto code=result.get();
        demand(valid_connect_code(code),"locator validation");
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
        demand(rejected,"consumed request code still valid");
        std::cout<<"PASS: code-only validation, wrong and consumed locators rejected, matched TLS -> direct WebRTC, 127.0.0.1 only\n";
        status=0;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;}
    cleanup();return status;
}
