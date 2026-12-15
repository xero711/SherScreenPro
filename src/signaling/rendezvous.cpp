#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "signaling/rendezvous.h"
#include "signaling/lan.h"
#include "signaling/wan_invite.h"
#include "security/channel.h"
#include <vector>
#include <thread>
namespace sher::net {
using namespace std::chrono_literals;
NetworkRuntime::NetworkRuntime(){WSADATA data{};demand(WSAStartup(MAKEWORD(2,2),&data)==0,"Windows networking");}
NetworkRuntime::~NetworkRuntime(){WSACleanup();}
namespace {
using namespace lan;
using security::PairingChannel;
constexpr uint32_t testIp=0x7f000001u;
std::wstring wide(std::string_view v){return {v.begin(),v.end()};}
std::string ip_text(uint32_t ip){
    IN_ADDR a{};a.s_addr=htonl(ip);char buf[INET_ADDRSTRLEN]{};
    demand(InetNtopA(AF_INET,&a,buf,sizeof(buf))!=nullptr,"invalid LAN address");
    return buf;
}
struct Interface {
    uint32_t ip{};unsigned prefix{};DWORD index{};bool tail{};
    bool accepts(uint32_t remote)const{
        if(!tail)return subnet(ip,remote,prefix);
        DWORD route{};
        return remote!=ip&&tail_ip(remote)&&GetBestInterface(htonl(remote),&route)==NO_ERROR&&index==route;
    }
    uint32_t broadcast()const{return ip==testIp?ip:ip|(~uint32_t{}>>(prefix));}
};
Interface choose(bool fixture,bool tail){
    if(fixture)return {testIp,8,0};
    wchar_t specified[64]{};
    const auto n=tail?0:GetEnvironmentVariableW(L"SHER_BIND_ADDRESS",specified,64);
    IN_ADDR requested{};
    if(n){
        demand(n<64&&InetPtonW(AF_INET,specified,&requested)==1,"invalid private adapter");
        if(ntohl(requested.s_addr)==testIp)return {testIp,8,0};
    }
    ULONG length=16384;
    std::vector<unsigned char> mem(length);
    constexpr ULONG flags=GAA_FLAG_SKIP_ANYCAST|GAA_FLAG_SKIP_MULTICAST|GAA_FLAG_SKIP_DNS_SERVER|GAA_FLAG_INCLUDE_GATEWAYS;
    auto head=[&](){return reinterpret_cast<IP_ADAPTER_ADDRESSES*>(mem.data());};
    ULONG rc=GetAdaptersAddresses(AF_INET,flags,nullptr,head(),&length);
    if(rc==ERROR_BUFFER_OVERFLOW&&length<=1024*1024){mem.resize(length);rc=GetAdaptersAddresses(AF_INET,flags,nullptr,head(),&length);}
    demand(rc==NO_ERROR,"no private adapter");
    Interface best;int score=-1;
    for(auto a=head();a;a=a->Next){
        if(a->OperStatus!=IfOperStatusUp||!a->IfIndex)continue;
        if(tail){
            if(!a->Description||_wcsicmp(a->Description,L"Tailscale Tunnel")!=0)continue;
        }else if(a->IfType!=IF_TYPE_ETHERNET_CSMACD&&a->IfType!=IF_TYPE_IEEE80211)continue;
        for(auto x=a->FirstUnicastAddress;x;x=x->Next){
            const auto* addr=reinterpret_cast<const sockaddr_in*>(x->Address.lpSockaddr);
            if(!addr||addr->sin_family!=AF_INET||x->Address.iSockaddrLength<int(sizeof(sockaddr_in))||
               x->DadState!=IpDadStatePreferred||(n&&addr->sin_addr.s_addr!=requested.s_addr))continue;
            Interface item{ntohl(addr->sin_addr.s_addr),x->OnLinkPrefixLength,a->IfIndex,tail};
            if(tail){if(tail_ip(item.ip)){best=item;score=1;}continue;}
            if(item.prefix<8||item.prefix>30||!private_ip(item.ip)||!private_ip(item.broadcast()))continue;
            const auto base=item.ip&(~uint32_t{}<<(32-item.prefix));
            if(item.ip==base||item.ip==item.broadcast()||!private_ip(base))continue;
            const int rank=(a->FirstGatewayAddress?8:0)+((item.ip>>16)==0xa9fe?0:4);
            if(rank>score){best=item;score=rank;}
        }
    }
    demand(score>=0,tail?"Tailscale adapter unavailable":"no private LAN adapter");return best;
}
struct Endpoint {
    sockaddr_in addr{};
    explicit Endpoint(uint32_t ip=0,uint16_t port=0){
        addr.sin_family=AF_INET;addr.sin_port=htons(port);addr.sin_addr.s_addr=htonl(ip);
    }
    sockaddr* raw(){return reinterpret_cast<sockaddr*>(&addr);}
    int size()const{return int(sizeof(addr));}
    uint16_t port()const{return ntohs(addr.sin_port);}
    uint32_t ip()const{return ntohl(addr.sin_addr.s_addr);}
};
struct Socket {
    SOCKET h{INVALID_SOCKET};
    explicit Socket(SOCKET value):h(value){}
    ~Socket(){close();}
    Socket(const Socket&)=delete;
    Socket& operator=(const Socket&)=delete;
    void close(){if(h!=INVALID_SOCKET)closesocket(std::exchange(h,INVALID_SOCKET));}
    void option(int level,int key,DWORD value){
        demand(!setsockopt(h,level,key,reinterpret_cast<const char*>(&value),sizeof(value)),"LAN socket policy");
    }
    bool nonblock()const{u_long mode=1;return ioctlsocket(h,FIONBIO,&mode)==0;}
    void bind_local(const Interface& adapter,bool receiver=false){
        demand(h!=INVALID_SOCKET&&nonblock(),"LAN socket initialization");
        option(SOL_SOCKET,SO_EXCLUSIVEADDRUSE,1);
        option(IPPROTO_IP,IP_TTL,adapter.tail?64:1);
        // A directed broadcast needs wildcard receive on Windows. Lock ingress
        // to this exact NIC before binding; never bind wildcard for loopback tests.
        if(adapter.index){
            option(IPPROTO_IP,IP_UNICAST_IF,htonl(adapter.index));
            if(receiver){
                option(IPPROTO_IP,IP_IFLIST,1);
                option(IPPROTO_IP,IP_ADD_IFLIST,adapter.index);
            }
        }
        Endpoint target(receiver&&adapter.index&&!adapter.tail?INADDR_ANY:adapter.ip,receiver?discoveryPort:0);
        demand(!::bind(h,target.raw(),target.size()),"private LAN port unavailable");
    }
    uint16_t local_port()const{
        Endpoint e;int len=e.size();
        demand(!getsockname(h,e.raw(),&len)&&e.port()>=1024,"LAN service port");return e.port();
    }
    bool receive(Datagram& d,Endpoint& src)const{
        int len=src.size();
        const int got=recvfrom(h,reinterpret_cast<char*>(d.data()),int(d.size()),0,src.raw(),&len);
        return got==int(d.size())&&len==src.size()&&src.addr.sin_family==AF_INET&&src.port()>=1024;
    }
    bool send(const Datagram& d,Endpoint dest)const{
        return sendto(h,reinterpret_cast<const char*>(d.data()),int(d.size()),0,dest.raw(),dest.size())==int(d.size());
    }
    void connect_to(Endpoint dest,std::stop_token stop)const{
        if(::connect(h,dest.raw(),dest.size())==0)return;
        demand(WSAGetLastError()==WSAEWOULDBLOCK,"private peer unavailable");
        const auto end=now()+3s;
        while(!stop.stop_requested()&&now()<end){
            WSAPOLLFD f{h,POLLWRNORM,0};
            int rc=WSAPoll(&f,1,35);
            if(rc==0)continue;
            int err{},len=sizeof(err);
            demand(rc>0&&(f.revents&POLLWRNORM)&&getsockopt(h,SOL_SOCKET,SO_ERROR,
                   reinterpret_cast<char*>(&err),&len)==0&&err==0,"private peer unavailable");
            return;
        }
        throw std::runtime_error("connection expired");
    }
};
Result lookup(const Interface& device,const Query& query,std::stop_token stop,uint32_t targetIp){
    Socket udp(socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP));
    udp.bind_local(device);
    if(!targetIp&&device.ip!=testIp)udp.option(SOL_SOCKET,SO_BROADCAST,1);
    Endpoint target(targetIp?targetIp:device.broadcast(),discoveryPort);
    const auto msg=probe(query);Result found;
    auto start=now(),next=start;
    const auto end=start+std::chrono::milliseconds(targetIp?2500:searchMillis);
    unsigned sent{},seen{};
    while(now()<end&&!stop.stop_requested()){
        if(now()>=next&&sent<(targetIp?12u:3u)){
            demand(udp.send(msg,target),"private LAN discovery failed");
            next=start+std::chrono::milliseconds(195*++sent);
        }
        WSAPOLLFD f{udp.h,POLLRDNORM,0};
        const auto rc=WSAPoll(&f,1,25);
        demand(rc>=0,"LAN discovery interrupted");
        if(!rc)continue;
        demand(++seen<=128,"LAN discovery overloaded");
        Endpoint from;Datagram replyMsg{};
        if(!udp.receive(replyMsg,from)||from.port()!=discoveryPort||!device.accepts(from.ip()))continue;
        if(!targetIp||from.ip()==targetIp)found.observe(replyMsg,query,from.ip());
        demand(!found.duplicate,"duplicate LAN locator");
    }
    demand(!stop.stop_requested()&&found.unique(),"locator not found");return found;
}
std::string describe(const Datagram& d){
    return {reinterpret_cast<const char*>(d.data()),d.size()};
}
Connection verify_and_open(PairingChannel& tls,bool host,const Interface& device,uint32_t remote,
                            std::stop_token stop,const Match& match){
    const auto here=ip_text(device.ip),there=ip_text(remote);
    const auto address=wide(there);
    {
        demand(static_cast<bool>(match),"comparison unavailable");
        const auto compare=tls.comparison();
        const auto deadline=now()+90s;
        bool sent{},other{};
        while(!stop.stop_requested()&&now()<deadline){
            if(!sent&&match(compare,address)){
                tls.send(host?"HOST MATCH":"GUEST MATCH",std::min(deadline,now()+2s));sent=true;
            }
            if(sent&&other)break;
            if(tls.readable(35)){
                demand(!other&&tls.read(11,std::min(deadline,now()+2s))==(host?"GUEST MATCH":"HOST MATCH"),"comparison denied");
                other=true;
            }
        }
        demand(sent&&other&&!stop.stop_requested()&&now()<deadline,"comparison expired");
        demand(match({},address),"comparison canceled");
    }
    // Only the authenticated TLS connection can supply the DTLS fingerprint and
    // exact LAN endpoint. Host approval is still required before any media/input.
    demand(device.accepts(remote),"Tailscale or LAN route changed");
    auto peer=std::make_unique<Peer>(here);
    auto send=[&](){
        auto sdp=peer->local(host,stop);
        demand(description(sdp,here),"invalid local ICE route");
        tls.send(sdp,now()+5s);
    };
    auto receive=[&](){
        auto sdp=tls.read(35000,now()+16s);
        peer->remote(!host,sdp,there);
    };
    if(host){send();receive();tls.send("BOUND",now()+3s);}
    else{receive();send();demand(tls.read(5,now()+4s)=="BOUND","unbound route");}
    demand(peer->wait_ready(stop)&&device.accepts(remote)&&peer->direct(here,there),"ICE direct connection failed");
    peer->pin_lan(here,there);
    if(device.tail)peer->mark_tailscale();
    return {std::move(peer),address};
}
Connection listen_lan(const Interface& device,const std::wstring& preferredPin,unsigned ttlMs,
                      std::stop_token stop,const Ready& ready,const Match& match,const Claim& claim){
    Socket server(socket(AF_INET,SOCK_STREAM,IPPROTO_TCP));
    server.bind_local(device);
    demand(!::listen(server.h,3),"private LAN unavailable");
    const auto service=server.local_port();
    Socket udp(socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP));
    udp.bind_local(device,true);
    const auto pin=digits(preferredPin)?preferredPin:locator();
    const auto cookie=ticket();
    const auto end=now()+std::chrono::milliseconds(ttlMs?ttlMs:120000u);
    if(ready)ready(device.tail?wide(ip_text(device.ip))+L" "+pin:pin);
    Admission budget;
    unsigned attempts{},received{};
    while(!stop.stop_requested()&&now()<end&&attempts<5){
        WSAPOLLFD f[]={{udp.h,POLLRDNORM,0},{server.h,POLLRDNORM,0}};
        const int rc=WSAPoll(f,2,40);demand(rc>=0,"LAN invitation stopped");
        if(!rc)continue;
        demand(++received<=512,"LAN invitation busy");
        if(f[0].revents&POLLRDNORM){
            Endpoint from;Datagram msg{};Query q;
            if(udp.receive(msg,from)&&device.accepts(from.ip())&&parse(msg,q)&&
               budget.allow(from.ip(),q,millis())&&q.pin==pin)
                (void)udp.send(reply(q,cookie,service),from);
        }
        if(!(f[1].revents&POLLRDNORM))continue;
        Endpoint remote;int n=remote.size();
        Socket incoming(accept(server.h,remote.raw(),&n));
        if(incoming.h==INVALID_SOCKET||!device.accepts(remote.ip())||!incoming.nonblock()||
           !budget.requested(remote.ip(),pin,millis()))continue;
        ++attempts;
        std::unique_ptr<PairingChannel> tls;
        try{
            const auto until=std::min(end,now()+5s);
            tls=std::make_unique<PairingChannel>(incoming.h,true,stop,until);
            auto echo=tls->read(packetSize,until);
            demand(echo.size()==packetSize,"invalid pairing ticket");
            Query q;q.pin=pin;memcpy(q.nonce.data(),echo.data()+10,q.nonce.size());
            demand(budget.eligible(remote.ip(),q,millis())&&
                   echo==describe(reply(q,cookie,service)),"invalid discovery ticket");
            if(claim&&!claim())throw std::runtime_error("cancelled");
            tls->send("SHER/2 HOST",until);
        }catch(const std::exception& e){
            if(std::string_view(e.what())=="cancelled")throw;
            continue;
        }
        // Consume the locator exactly once. No discovery socket remains open.
        udp.close();server.close();
        return verify_and_open(*tls,true,device,remote.ip(),stop,match);
    }
    if(stop.stop_requested())throw std::runtime_error("cancelled");
    throw std::runtime_error(attempts>=5?"pairing attempts exhausted":"invitation expired");
}
Connection dial_lan(const Interface& device,const std::wstring& pin,std::stop_token stop,const Match& match,uint32_t target){
    demand(!target||device.accepts(target),"invalid Tailscale destination");
    Query q{pin,ticket()};const auto result=lookup(device,q,stop,target);
    Socket client(socket(AF_INET,SOCK_STREAM,IPPROTO_TCP));client.bind_local(device);
    client.connect_to(Endpoint(result.address,result.port),stop);
    const auto until=now()+5s;
    PairingChannel tls(client.h,false,stop,until);
    tls.send(describe(reply(q,result.cookie,result.port)),until);
    demand(tls.read(11,until)=="SHER/2 HOST","unexpected pairing version");
    return verify_and_open(tls,false,device,result.address,stop,match);
}
}
bool valid_invitation(std::wstring_view code){return lan::digits(code);}
bool valid_connect_code(std::wstring_view code){
    return lan::digits(code)||lan::tail_invite(code).has_value()||wan::invitation(code).has_value();
}
Connection introduce(bool host,const std::wstring& code,std::stop_token stop,const Ready& ready,
                     const Match& match,bool loopback,bool tail){
    demand(match&&(host?(code.empty()&&ready):lan::digits(code)),"invalid invitation");
    const auto device=choose(loopback,tail);
    return host?listen_lan(device,{},120000u,stop,ready,match,{}):
        dial_lan(device,code,stop,match,0);
}
Connection introduce_lan_claimed(const std::wstring& preferredPin,unsigned ttlMs,
                                 std::stop_token stop,const Ready& ready,
                                 const Claim& claim,const Match& match,bool loopback){
    demand(lan::digits(preferredPin),"invalid invitation");
    const auto device=choose(loopback,false);
    return listen_lan(device,preferredPin,ttlMs,stop,ready,match,claim);
}
Connection dial_tailscale(uint32_t targetIp,const std::wstring& pin,std::stop_token stop,const Match& match){
    demand(lan::tail_ip(targetIp)&&lan::digits(pin),"invalid invitation");
    const auto device=choose(false,true);
    return dial_lan(device,pin,stop,match,targetIp);
}
}
