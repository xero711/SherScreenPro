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
    // Two fixed SDP descriptions for parser and binding state tests only.
    // Nothing in this test opens a socket.
    const auto sdp=[](bool host){
        std::string s="v=0\r\no=rtc 123456 0 IN IP4 23.45.67.89\r\ns=-\r\nt=0 0\r\n"
            "a=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\na=ice-options:ice2\r\n"
            "a=fingerprint:sha-256 ";
        for(unsigned i=0;i<31;++i)s+=host?"A2:":"4E:";
        s+="BC\r\nm=application 49123 UDP/DTLS/SCTP webrtc-datachannel\r\n"
            "c=IN IP4 23.45.67.89\r\na=mid:0\r\na=sendrecv\r\na=sctp-port:5000\r\na=max-message-size:32768\r\na=setup:";
        s+=host?"actpass":"active";
        s+=host?"\r\na=ice-ufrag:Ab+/\r\na=ice-pwd:12345678901234567890/+\r\n":
                "\r\na=ice-ufrag:Cdef\r\na=ice-pwd:22345678901234567890/+\r\n";
        s+="a=candidate:1 1 UDP 1694498815 23.45.67.89 49123 typ srflx raddr 0.0.0.0 rport 0\r\n"
            "a=end-of-candidates\r\n";
        return s;
    };
    using pairing::Binding;
    const auto offer=sdp(true),answer=sdp(false);
    const auto refused=[](const auto& fn){
        try{fn();}catch(const std::exception&){return true;}
        return false;
    };
    for(auto value:{"","012","00000","00x0","1234 ","100.100.10.1 0142","SSP4 old-text"})
        CHECK(refused([&]{(void)Binding(true,value,offer,answer);}));
    CHECK(refused([&]{(void)Binding(false,"0012",answer,offer);}));
    CHECK(refused([&]{(void)Binding(true,"0012",offer,answer+"x");}));
    CHECK(refused([&]{(void)Binding(true,"0012","offer","answer");}));
    Binding source(true,"0012",offer,answer),sink(false,"0012",offer,answer);
    CHECK(source.sending()&&!sink.sending());
    CHECK(refused([&]{(void)sink.emit();}));
    const auto challenge=source.emit();
    CHECK(!source.sending()&&!source.complete()&&!source.awaiting_ack());
    CHECK(refused([&]{source.receive(challenge);})); // same role
    std::array<uint8_t,42> old{'S','H','E','R','P','A','I','R',1,'H'};
    CHECK(refused([&]{sink.receive(old);}));
    for(size_t i=0;i<challenge.size();++i){
        CHECK(refused([&]{sink.receive(std::span(challenge).first(i));}));
        if(i>=42&&i<58)continue; // peer nonce is learned here; checked on the reply
        auto altered=challenge;altered[i]^=1;
        CHECK(refused([&]{sink.receive(altered);}));
    }
    auto missing=challenge;std::fill_n(missing.begin()+42,16,0);
    CHECK(refused([&]{sink.receive(missing);}));
    Binding differentCode(false,"0013",offer,answer);
    CHECK(refused([&]{differentCode.receive(challenge);}));
    auto changed=answer;changed[changed.find("4E:")]='A';
    Binding wrongPeer(false,"0012",offer,changed);
    CHECK(refused([&]{wrongPeer.receive(challenge);}));
    sink.receive(challenge);
    CHECK(refused([&]{sink.receive(challenge);}));
    const auto response=sink.emit();
    Binding freshSource(true,"0012",offer,answer);
    CHECK(freshSource.emit()!=challenge);
    CHECK(refused([&]{freshSource.receive(response);}));
    source.receive(response);
    const auto bound=source.emit();
    CHECK(source.awaiting_ack()&&!source.complete()&&!sink.complete());
    for(size_t i=0;i<bound.size();++i){
        auto altered=bound;altered[i]^=1;
        CHECK(refused([&]{sink.receive(altered);}));
    }
    sink.receive(bound);
    const auto ack=sink.emit();
    CHECK(sink.complete()&&!source.complete());
    for(size_t i=0;i<ack.size();++i){
        auto altered=ack;altered[i]^=1;
        CHECK(refused([&]{source.receive(altered);}));
    }
    source.receive(ack);
    CHECK(source.complete()&&!source.sending()&&!sink.sending());
    CHECK(refused([&]{source.receive(ack);}));
    CHECK(refused([&]{(void)source.emit();}));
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
    std::cout<<"PASS: "<<checks<<" binding, locator, stale challenge, duplicate, subnet and budget checks\n";
}
