#include "signaling/rendezvous.h"
#include "signaling/lan.h"
#include "signaling/pairing.h"
#include "signaling/broker.h"
#include <iostream>
using namespace sher;
using namespace sher::net;
using namespace sher::net::lan;
namespace {unsigned checks{};}
#define CHECK(expr) do{++checks;if(!(expr)){std::cerr<<"LAN contract check failed: "<<__LINE__<<'\n';return 1;}}while(0)
int main(){
    // No sockets, scans, passwords, external hosts or real network.
    for(unsigned n=0;n<10000;++n){
        auto d=std::to_wstring(n);d.insert(0,4-d.size(),L'0');
        CHECK(valid_connect_code(d));
        auto pin=std::to_string(n);pin.insert(0,4-pin.size(),'0');
        CHECK(broker::digits(pin));
    }
    for(auto bad:{L"",L"1",L"000",L"00000",L"123 ",L" 234",L"9876\n",L"１２３４",L"000a",
                  L"10.0.0.1:49152#AbCdEf",L"@room#secret",L"0000#",L"0000.0",L"+123"})
        CHECK(!valid_connect_code(bad));
    CHECK(!valid_connect_code(std::wstring_view(L"012\0",4)));
    // No obsolete route or non-code locator may participate in the peer proof.
    for(auto mode:{pairing::Route::Broker,pairing::Route::CustomBroker}){
        CHECK(pairing::Proof(mode,"0012","offer","answer").shown.size()==39);
        for(auto value:{"","012","00000","00x0","1234 ","100.100.10.1 0142","SSP4 old-text"}){
            bool rejected=false;
            try{(void)pairing::Proof(mode,value,"offer","answer");}catch(const std::exception&){rejected=true;}
            CHECK(rejected);
        }
    }
    bool invalid_route=false;
    try{(void)pairing::Proof(static_cast<pairing::Route>(2),"0012","offer","answer");}
    catch(const std::exception&){invalid_route=true;}
    CHECK(invalid_route);
    auto previous=locator();
    for(unsigned i=0;i<512;++i){
        auto d=locator();CHECK(digits(d)&&d!=previous);previous=std::move(d);
    }
    constexpr uint32_t me=0xc0a80302u,other=0xc0a80303u;
    CHECK(subnet(me,other,24));CHECK(!subnet(me,me,24));
    CHECK(!subnet(me,0xc0a80403u,24));CHECK(!subnet(me,0xc0a803ffu,24));
    CHECK(!subnet(me,0xc0a80300u,24));CHECK(!subnet(me,0x7f000001u,24));
    CHECK(!subnet(me,0xcb007109u,8));CHECK(!subnet(me,other,0));CHECK(!subnet(me,other,31));
    CHECK(!subnet(me,other,33));CHECK(!subnet(0xc0000201u,0xc0000202u,24));
    CHECK(subnet(0x7f000001u,0x7f000001u,8));CHECK(!subnet(0x7f000001u,0x7f000002u,8));
    CHECK(subnet(0x0a000002u,0x0a000003u,8));CHECK(subnet(0xac100002u,0xac100003u,12));
    Query q{L"0062",ticket()},different{L"0062",ticket()},wrong{L"0063",q.nonce},parsed{};
    auto p=probe(q);CHECK(parse(p,parsed)&&parsed.pin==q.pin&&parsed.nonce==q.nonce);
    p.back()=1;CHECK(!parse(p,parsed));CHECK(!parse(Datagram{},parsed));
    auto c=ticket();auto good=reply(q,c,53125);
    CHECK(!parse(good,parsed));
    Result r;
    r.observe(good,different,other);r.observe(good,wrong,other);CHECK(!r.unique());
    r.observe(good,q,other);r.observe(good,q,other);CHECK(r.unique()&&r.address==other&&r.port==53125);
    auto same=r;
    r.observe(good,q,other+1);CHECK(r.duplicate&&!r.unique());
    r.observe(good,q,other);CHECK(r.duplicate&&!r.unique());
    r=same;r.observe(reply(q,c,53126),q,other);CHECK(r.duplicate&&!r.unique());
    r=same;r.observe(reply(q,ticket(),53125),q,other);CHECK(r.duplicate&&!r.unique());
    for(size_t i=0;i<good.size();++i){
        if(i>=26&&i<44)continue;
        auto b=good;b[i]^=1;
        Result reject;reject.observe(b,q,other);CHECK(!reject.unique());
    }
    Admission a;
    CHECK(a.allow(other,q,1000));CHECK(!a.allow(other,q,1001));CHECK(!a.allow(other,wrong,1150));
    CHECK(a.allow(other,q,1200));CHECK(a.eligible(other,q,1210));CHECK(!a.eligible(other+1,q,1210));
    CHECK(!a.eligible(other,wrong,1210));CHECK(!a.eligible(other,q,11200));CHECK(!a.allow(other,q,15000));
    for(unsigned i=0;i<4;++i)CHECK(a.allow(other,Query{L"1234",ticket()},2000+i));
    CHECK(!a.allow(other,different,3000));CHECK(a.allow(other,different,33000));
    for(unsigned i=0;i<34;++i)CHECK(a.allow(other+1+i,Query{L"4321",ticket()},34000+i));
    CHECK(!a.allow(other+64,Query{L"9876",ticket()},35000));
    std::cout<<"PASS: "<<checks<<" locator, stale challenge, duplicate, subnet and budget checks\n";
}
