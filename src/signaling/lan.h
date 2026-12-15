#pragma once
#include "security/random.h"
#include <atomic>
#include <array>
#include <charconv>
#include <string_view>
#include <optional>
namespace sher::net::lan {
using Ticket=std::array<uint8_t,16>;
constexpr uint16_t discoveryPort=49647;
constexpr size_t packetSize=48;
using Datagram=std::array<uint8_t,packetSize>;
constexpr unsigned searchMillis=660;
inline bool digits(std::wstring_view pin){
    return pin.size()==4&&std::all_of(pin.begin(),pin.end(),[](wchar_t c){return c>=L'0'&&c<=L'9';});
}
inline std::wstring locator(){
    // Reject the high tail so 0000 and 9999 are equally likely. A locator
    // selects a service, never authorizes it. Avoid immediate re-issue.
    static std::atomic<unsigned> last{10000};
    for(;;){
        const auto n=security::fresh<uint16_t>();
        if(n>=60000)continue;
        const unsigned num=n%10000u;
        auto previous=last.load();
        if(previous==num||!last.compare_exchange_strong(previous,num))continue;
        auto s=std::to_wstring(num);s.insert(0,4-s.size(),L'0');return s;
    }
}
inline bool tail_ip(uint32_t ip){return (ip&0xffc00000u)==0x64400000u;}
struct TailInvite {uint32_t address{};std::wstring pin;};
inline std::optional<TailInvite> tail_invite(std::wstring_view s){
    const auto space=s.find(L' ');
    if(space==s.npos||space>15||!digits(s.substr(space+1)))return {};
    auto address=s.substr(0,space);uint32_t ip{};
    for(unsigned i=0;i<4;++i){
        const auto dot=address.find(L'.');
        if((i<3)!=(dot!=address.npos))return {};
        const auto part=address.substr(0,dot);
        if(part.empty()||part.size()>3||(part.size()>1&&part.front()==L'0'))return {};
        uint32_t n{};for(auto c:part){if(c<L'0'||c>L'9')return {};n=n*10+uint32_t(c-L'0');}
        if(n>255)return {};ip=(ip<<8)|n;
        if(i<3)address.remove_prefix(dot+1);
    }
    if(!tail_ip(ip))return {};
    return TailInvite{ip,std::wstring(s.substr(space+1))};
}
inline bool private_ip(uint32_t ip){
    return (ip>>24)==10||(ip>>20)==0xac1||(ip>>16)==0xc0a8||(ip>>16)==0xa9fe;
}
inline bool subnet(uint32_t self,uint32_t other,unsigned prefix){
    if(self==0x7f000001u)return other==self;
    if(prefix<8||prefix>30||!private_ip(self)||!private_ip(other)||self==other)return false;
    const uint32_t mask=~uint32_t{0}<<(32-prefix);
    const auto subnetBase=self&mask;
    const auto last=subnetBase|~mask;
    return private_ip(subnetBase)&&private_ip(last)&&self!=subnetBase&&self!=last&&
           (other&mask)==subnetBase&&other!=subnetBase&&other!=last;
}
struct Query {
    std::wstring pin;
    Ticket nonce{};
};
inline bool nonzero(const Ticket& t){return std::any_of(t.begin(),t.end(),[](uint8_t b){return b!=0;});}
inline Ticket ticket(){for(;;){auto n=security::fresh<Ticket>();if(nonzero(n))return n;}}
inline Datagram probe(const Query& q){
    demand(digits(q.pin)&&nonzero(q.nonce),"invalid discovery");
    Datagram msg{'S','H','E','R',2,'Q'};
    for(unsigned i=0;i<4;++i)msg[6+i]=uint8_t(q.pin[i]);
    std::copy(q.nonce.begin(),q.nonce.end(),msg.begin()+10);
    return msg;
}
inline bool parse(const Datagram& msg, Query& q){
    if(memcmp(msg.data(),"SHER\2Q",6)||std::any_of(msg.begin()+26,msg.end(),[](uint8_t c){return c!=0;}))return false;
    Query temp;
    temp.pin.assign(msg.begin()+6,msg.begin()+10);
    std::copy_n(msg.begin()+10,16,temp.nonce.begin());
    if(!digits(temp.pin)||!nonzero(temp.nonce))return false;
    q=std::move(temp);return true;
}
inline Datagram reply(const Query& q,const Ticket& cookie,uint16_t port){
    demand(port>=1024&&nonzero(cookie),"invalid service binding");
    auto msg=probe(q);msg[5]='R';
    std::copy(cookie.begin(),cookie.end(),msg.begin()+26);
    msg[42]=uint8_t(port>>8);msg[43]=uint8_t(port&255);return msg;
}
struct Result {
    uint32_t address{};
    uint16_t port{};
    Ticket cookie{};
    bool duplicate{};
    void observe(const Datagram& msg,const Query& wanted,uint32_t source){
        if(!source||memcmp(msg.data(),"SHER\2R",6))return;
        const auto pl=probe(wanted);
        if(memcmp(msg.data()+6,pl.data()+6,20)||memcmp(msg.data()+44,pl.data()+44,4))return;
        Ticket bound{};std::copy_n(msg.begin()+26,16,bound.begin());
        const auto service=uint16_t((uint16_t(msg[42])<<8)|msg[43]);
        if(service<1024||!nonzero(bound))return;
        if(address&&(address!=source||port!=service||cookie!=bound)){duplicate=true;return;}
        address=source;port=service;cookie=bound;
    }
    bool unique()const{return address&&!duplicate;}
};
// Bounded, fail-closed request accounting, independent of the matching locator.
// Retransmissions of the same request count once; their replies are spaced.
struct Admission {
    struct Attempt {uint32_t ip{}; Ticket nonce{}; std::wstring pin; uint64_t last{};};
    std::array<Attempt,40> attempts{};
    size_t count{};
    bool allow(uint32_t ip,const Query& q,uint64_t t){
        if(!ip||!digits(q.pin)||!nonzero(q.nonce))return false;
        unsigned recent{};
        for(size_t i=0;i<count;++i){
            auto& a=attempts[i];if(a.ip!=ip)continue;
            if(a.nonce==q.nonce){
                if(q.pin!=a.pin||t<a.last||t-a.last<100||t-a.last>1000)return false;
                a.last=t;return true;
            }
            if(t<a.last||t-a.last<30000)++recent;
        }
        if(count>=attempts.size()||recent>=5)return false;
        attempts[count++]={ip,q.nonce,q.pin,t};return true;
    }
    bool eligible(uint32_t ip,const Query& q,uint64_t t)const{
        return std::any_of(attempts.begin(),attempts.begin()+count,[&](const Attempt& a){
            return ip&&ip==a.ip&&q.pin==a.pin&&q.nonce==a.nonce&&t>=a.last&&t-a.last<10000;
        });
    }
    bool requested(uint32_t ip,std::wstring_view pin,uint64_t t)const{
        return std::any_of(attempts.begin(),attempts.begin()+count,[&](const Attempt& a){
            return ip&&ip==a.ip&&pin==a.pin&&t>=a.last&&t-a.last<10000;
        });
    }
};
inline bool decimal(std::string_view s,uint32_t floor,uint32_t ceil){
    if(s.empty()||s.size()>10)return false;
    uint32_t value{};
    auto rc=std::from_chars(s.data(),s.data()+s.size(),value);
    return rc.ec==std::errc{}&&rc.ptr==s.data()+s.size()&&value>=floor&&value<=ceil;
}
inline bool candidate(std::string_view line,std::string_view ip,std::string_view expectedPort={},bool allowPrflx=false){
    constexpr std::string_view prefix="a=candidate:";
    if(!line.starts_with(prefix))return false;line.remove_prefix(prefix.size());
    std::array<std::string_view,8> f{};
    for(size_t i=0;i+1<f.size();++i){
        auto split=line.find(' ');if(split==line.npos||!split)return false;
        f[i]=line.substr(0,split);line.remove_prefix(split+1);
    }
    const auto tail=line.find(' ');
    f.back()=tail==line.npos?line:line.substr(0,tail);
    const bool typeOk=f[7]=="host"||(allowPrflx&&f[7]=="prflx");
    if(!typeOk||(f[7]=="host"&&tail!=line.npos))return false;
    return decimal(f[0],1,UINT32_MAX)&&f[1]=="1"&&f[2]=="UDP"&&decimal(f[3],1,UINT32_MAX)&&
           f[4]==ip&&decimal(f[5],1024,65535)&&(expectedPort.empty()||f[5]==expectedPort)&&
           f[6]=="typ";
}
// Accept a complete non-trickled description from this pinned native stack only.
// No DNS, alternative media, other NIC, arbitrary candidate, or relay target is
// ever passed to rtcSetRemoteDescription. DTLS fingerprint checking stays on.
inline bool description(std::string_view s,std::string_view expectedIp){
    if(s.empty()||s.size()>35000||!s.starts_with("v=0\r\n")||expectedIp.empty())return false;
    unsigned fingerprints{},media{},connection{},candidates{},end{},user{},pwd{},setup{};
    std::string_view port;
    const auto iceValue=[](std::string_view value,size_t least){
        return value.size()>=least&&value.size()<=256&&
            value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/")==value.npos;
    };
    while(!s.empty()){
        auto split=s.find("\r\n");if(split==s.npos||split<3||split>512||end)return false;
        const auto line=s.substr(0,split);s.remove_prefix(split+2);
        if(line[1]!='='||line[2]==' '||std::any_of(line.begin(),line.end(),[](char c){return c<32||c>126;}))return false;
        if(line.starts_with("a=candidate:")){
            if(++candidates!=1||!media||!candidate(line,expectedIp,port))return false;
        }else if(line.starts_with("m=application ")){
            constexpr std::string_view suffix=" UDP/DTLS/SCTP webrtc-datachannel";
            if(++media!=1||!line.ends_with(suffix)||line.size()<=14+suffix.size())return false;
            port=line.substr(14,line.size()-14-suffix.size());
            if(!decimal(port,1024,65535))return false;
        }else if(line.starts_with("c=IN IP4 ")){
            if(++connection!=1||line.substr(9)!=expectedIp)return false;
        }else if(line.starts_with("a=fingerprint:sha-256 ")){
            constexpr std::string_view fp="a=fingerprint:sha-256 ";
            const auto hex=line.substr(fp.size());
            if(++fingerprints!=1||hex.size()!=95)return false;
            for(size_t i=0;i<hex.size();++i)
                if(i%3==2?hex[i]!=':':std::string_view("0123456789ABCDEFabcdef").find(hex[i])==hex.npos)return false;
        }else if(line=="a=end-of-candidates"){++end;}
        else if(line.starts_with("a=ice-ufrag:")){if(++user!=1||!iceValue(line.substr(12),4))return false;}
        else if(line.starts_with("a=ice-pwd:")){if(++pwd!=1||!iceValue(line.substr(10),22))return false;}
        else if(line=="a=setup:actpass"||line=="a=setup:active"||line=="a=setup:passive"){if(++setup!=1)return false;}
        else if(line=="v=0"||line.starts_with("o=rtc ")||line=="s=-"||line=="t=0 0"||
                line=="a=group:BUNDLE 0"||line=="a=msid-semantic:WMS *"||
                line=="a=ice-options:ice2 trickle"||line=="a=ice-options:ice2"||
                line=="a=mid:0"||line=="a=sendrecv"||line=="a=sctp-port:5000"||
                line=="a=max-message-size:32768")continue;
        else return false;
    }
    return fingerprints&&media&&connection&&candidates&&end&&user&&pwd&&setup;
}
}
