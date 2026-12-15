// Offline checks for the encrypted TCP relay: WebSocket framing on the host
// side, datagram shape filtering, loopback SDP rewriting and a full WebRTC
// session (6 lanes + bulk video lane) over two bridges joined by an in-memory
// message pipe. No network access; everything stays on 127.0.0.1.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "network/relay.h"
#include "signaling/lan.h"
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>

using namespace sher;
using namespace sher::net;
using namespace std::chrono_literals;

namespace {
unsigned checks{};
void require(bool ok,int line){++checks;if(!ok)throw std::runtime_error("relay check failed at line "+std::to_string(line));}
#define CHECK(x) require((x),__LINE__)

// Two connected in-memory channels standing in for the WebSocket.
struct Pipe {
    std::mutex lock;
    std::condition_variable wake;
    std::deque<std::vector<std::uint8_t>> queue[2];
    bool closed{};
    std::atomic<std::uint64_t> bytes{};
};
class PipeEnd final : public relay::Channel {
    std::shared_ptr<Pipe> pipe_;
    int side_;
public:
    PipeEnd(std::shared_ptr<Pipe> p,int side):pipe_(std::move(p)),side_(side){}
    ~PipeEnd() override {abort();}
    bool send(std::span<const std::uint8_t> m) override {
        std::lock_guard g(pipe_->lock);
        if(pipe_->closed||m.empty()||m.size()>relay::max_message)return false;
        pipe_->queue[1-side_].emplace_back(m.begin(),m.end());
        pipe_->bytes+=m.size();
        pipe_->wake.notify_all();
        return true;
    }
    bool receive(std::vector<std::uint8_t>& out) override {
        std::unique_lock g(pipe_->lock);
        pipe_->wake.wait(g,[&]{return pipe_->closed||!pipe_->queue[side_].empty();});
        if(pipe_->closed)return false;
        out=std::move(pipe_->queue[side_].front());
        pipe_->queue[side_].pop_front();
        return true;
    }
    void abort() noexcept override {
        std::lock_guard g(pipe_->lock);
        pipe_->closed=true;
        pipe_->wake.notify_all();
    }
};

void shapes(){
    std::vector<std::uint8_t> stun(20,0);
    stun[1]=1;stun[4]=0x21;stun[5]=0x12;stun[6]=0xA4;stun[7]=0x42;
    CHECK(relay::plausible(stun));
    stun[5]=0x13;CHECK(!relay::plausible(stun));
    std::vector<std::uint8_t> dtls{22,0xfe,0xfd,0,0,0,0,0,0,0,0,0,2,9,9};
    CHECK(relay::plausible(dtls));
    dtls[12]=3;CHECK(!relay::plausible(dtls)); // truncated record
    CHECK(!relay::plausible(std::vector<std::uint8_t>{'G','E','T',' ','/'}));
    CHECK(!relay::plausible(std::vector<std::uint8_t>(relay::max_datagram+1,23)));
    CHECK(!relay::plausible(std::vector<std::uint8_t>{0x80,0,0,0,0,0,0,0})); // RTP: never relayed
}

// Host-side framing against a raw TCP client speaking RFC 6455.
void framing(){
    // Same creation flags as the quick tunnel server whose sockets the relay adopts.
    SOCKET listener=WSASocketW(AF_INET,SOCK_STREAM,IPPROTO_TCP,nullptr,0,WSA_FLAG_OVERLAPPED|WSA_FLAG_NO_HANDLE_INHERIT);
    sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);int n=sizeof(a);
    CHECK(bind(listener,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0&&listen(listener,1)==0&&
          getsockname(listener,reinterpret_cast<sockaddr*>(&a),&n)==0);
    SOCKET client=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    CHECK(connect(client,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0);
    SOCKET server=accept(listener,nullptr,nullptr);
    closesocket(listener);
    CHECK(server!=INVALID_SOCKET);
    auto ch=relay::serve(static_cast<std::uintptr_t>(server));
    const auto masked=[&](std::uint8_t first,std::string_view body){
        std::string f;f.push_back(char(first));f.push_back(static_cast<char>(0x80u|static_cast<unsigned>(body.size())));
        const char mask[4]{0x11,0x22,0x33,0x44};f.append(mask,4);
        for(std::size_t i=0;i<body.size();++i)f.push_back(char(body[i]^mask[i&3]));
        CHECK(send(client,f.data(),int(f.size()),0)==int(f.size()));
    };
    masked(0x02,"\x01he");      // binary, not final
    masked(0x89,"pi");          // ping in the middle
    masked(0x80,"llo");         // continuation, final
    std::vector<std::uint8_t> got;
    CHECK(ch->receive(got)&&std::string(got.begin(),got.end())=="\x01hello");
    char pong[4]{};int have=0;
    while(have<4){const int k=recv(client,pong+have,4-have,0);CHECK(k>0);have+=k;}
    CHECK(static_cast<unsigned char>(pong[0])==0x8A&&pong[1]==2&&pong[2]=='p'&&pong[3]=='i');
    const std::uint8_t out[]{0x11,1,2,3};
    CHECK(ch->send(out));
    char reply[6]{};have=0;
    while(have<6){const int k=recv(client,reply+have,6-have,0);CHECK(k>0);have+=k;}
    CHECK(static_cast<unsigned char>(reply[0])==0x82&&reply[1]==4&&reply[2]==0x11&&reply[5]==3);
    std::string unmasked="\x82\x02\x01z";       // tolerated: intermediaries may re-frame
    CHECK(send(client,unmasked.data(),int(unmasked.size()),0)==4);
    CHECK(ch->receive(got)&&got.size()==2&&got[1]=='z');
    // A receive pending on another thread must not delay send() on this channel.
    {
        std::vector<std::uint8_t> pending;
        std::atomic<bool> back{};
        std::thread reader([&]{back=ch->receive(pending);});
        std::this_thread::sleep_for(300ms);
        const auto t=now();
        CHECK(ch->send(out));
        char quick[6]{};have=0;
        while(have<6){const int k=recv(client,quick+have,6-have,0);CHECK(k>0);have+=k;}
        const auto ms=elapsed(t);
        CHECK(ms<50);
        masked(0x82,"\x01x");
        reader.join();
        CHECK(back&&pending.size()==2);
    }
    masked(0x81,"text");                          // text frames are refused
    CHECK(!ch->receive(got)&&got.empty());
    CHECK(!ch->send(out));
    closesocket(client);
}

SOCKET udp_local(std::uint16_t& port){
    SOCKET u=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);int n=sizeof(a);
    CHECK(u!=INVALID_SOCKET&&bind(u,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0&&getsockname(u,reinterpret_cast<sockaddr*>(&a),&n)==0);
    DWORD t=2000;setsockopt(u,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&t),sizeof(t));
    port=ntohs(a.sin_port);return u;
}
void latency(){
    auto pipe=std::make_shared<Pipe>();
    relay::Bridge hb(std::make_unique<PipeEnd>(pipe,0)),gb(std::make_unique<PipeEnd>(pipe,1));
    std::uint16_t hp{},gp{};
    SOCKET hs=udp_local(hp),gs=udp_local(gp);
    hb.pin(hp);gb.pin(gp);hb.start();gb.start();
    std::vector<std::uint8_t> stun(20,0);stun[1]=1;stun[4]=0x21;stun[5]=0x12;stun[6]=0xA4;stun[7]=0x42;
    sockaddr_in to{};to.sin_family=AF_INET;to.sin_addr.s_addr=htonl(INADDR_LOOPBACK);to.sin_port=htons(hb.port());
    for(int i=0;i<5;++i){
        stun[19]=std::uint8_t(i);
        const auto t=now();
        CHECK(sendto(hs,reinterpret_cast<const char*>(stun.data()),20,0,reinterpret_cast<sockaddr*>(&to),sizeof(to))==20);
        char buf[64];sockaddr_in from{};int fl=sizeof(from);
        const int n=recvfrom(gs,buf,sizeof(buf),0,reinterpret_cast<sockaddr*>(&from),&fl);
        // Regression: a thread waiting inside a socket call once stalled send() on the
        // same UDP socket for the whole wait. Delivery must be immediate.
        CHECK(n==20&&ntohs(from.sin_port)==gb.port()&&elapsed(t)<50);
    }
    closesocket(hs);closesocket(gs);
}
void session(){
    const std::string ip=relay::loopback;
    auto pipe=std::make_shared<Pipe>();
    Peer host(ip),guest(ip);
    auto hostBridge=std::make_shared<relay::Bridge>(std::make_unique<PipeEnd>(pipe,0));
    auto guestBridge=std::make_shared<relay::Bridge>(std::make_unique<PipeEnd>(pipe,1));
    const auto offer=host.local(true,{});
    const auto hostPort=relay::loopback_port(offer);
    hostBridge->pin(hostPort);
    hostBridge->expect_peer_observation(guestBridge->port());
    // The guest sees the host as its own bridge socket, never the host's real port.
    const auto rewritten=relay::repoint(offer,guestBridge->port());
    CHECK(relay::loopback_port(rewritten)==guestBridge->port()&&rewritten.find(" "+std::to_string(hostPort)+" ")==rewritten.npos);
    CHECK(lan::description(rewritten,ip));
    bool threw=false;
    try{(void)relay::repoint(offer+offer,1234);}catch(...){threw=true;}
    CHECK(threw);
    guest.remote(true,rewritten,ip);
    const auto answer=guest.local(false,{});
    guestBridge->pin(relay::loopback_port(answer));
    guestBridge->expect_peer_observation(hostBridge->port());
    host.remote(false,relay::repoint(answer,hostBridge->port()),ip);
    host.attach_relay(hostBridge);guest.attach_relay(guestBridge);
    hostBridge->start();guestBridge->start();
    CHECK(host.wait_ready({},8000)&&guest.wait_ready({},8000));
    CHECK(host.relayed()&&guest.relayed()&&host.valid_active_route()&&guest.valid_active_route());
    CHECK(host.is_wan()&&host.route()==L"Internet / TCP relay / DTLS");
    std::array<bool,lanes> seen{};
    for(std::size_t i=0;i<lanes;++i){const std::uint8_t m[]{0x41,std::uint8_t(i),0x43};CHECK(host.send(Lane(i),m));}
    auto start=now();
    while(elapsed(start)<3000&&!std::all_of(seen.begin(),seen.end(),[](bool v){return v;})){
        for(auto& m:guest.drain()){CHECK(m.data.size()==3&&m.data[1]==std::uint8_t(m.lane));seen[std::size_t(m.lane)]=true;}
        guest.wait(5);
    }
    CHECK(std::all_of(seen.begin(),seen.end(),[](bool v){return v;}));
    // Bulk on a reliable lane: exactly 4 MiB in 16 KiB messages, guest -> host.
    const std::vector<std::uint8_t> chunk(16384,0x5a);
    std::size_t sent=0,received=0;
    start=now();
    while(received<4u*1024*1024&&elapsed(start)<15000){
        while(sent<4u*1024*1024&&guest.buffered(Lane::Ink)<256*1024&&guest.send(Lane::Ink,chunk))sent+=chunk.size();
        for(auto& m:host.drain())if(m.lane==Lane::Ink)received+=m.data.size();
        host.wait(1);
    }
    const auto ms=elapsed(start);
    CHECK(received==4u*1024*1024);
    std::cout<<"bulk 4 MiB over in-memory relay: "<<ms<<" ms, bridge datagrams out="<<guestBridge->stats().sent
             <<" dropped="<<guestBridge->stats().dropped+hostBridge->stats().dropped<<"\n";
    // Tearing down one side fails the other promptly (no silent half-open session).
    {std::lock_guard g(pipe->lock);pipe->closed=true;}
    pipe->wake.notify_all();
    start=now();
    while(!host.failed()&&elapsed(start)<3000)host.wait(10);
    CHECK(host.failed()&&!host.relayed()&&!host.valid_active_route());
}

class Stalled final : public relay::Channel {
    std::mutex lock_;
    std::condition_variable cv_;
    bool aborted_{};
    bool wait_close(){
        std::unique_lock lock(lock_);
        cv_.wait(lock,[&]{return aborted_;});
        return false;
    }
public:
    bool send(std::span<const std::uint8_t>) override{return wait_close();}
    bool receive(std::vector<std::uint8_t>&) override{return wait_close();}
    void abort() noexcept override{
        {std::lock_guard lock(lock_);aborted_=true;}
        cv_.notify_all();
    }
};
void deadlines_and_quiescence(){
    {
        Stalled c;
        const auto start=now();
        CHECK(!relay::send_control(c,relay::hello,"bounded",{},80));
        CHECK(elapsed(start)<700);
    }
    {
        Stalled c;
        std::stop_source stop;
        std::jthread cancel([&]{std::this_thread::sleep_for(30ms);stop.request_stop();});
        const auto start=now();
        std::uint8_t type=42;std::string body="stale";
        CHECK(!relay::receive_control(c,type,body,stop.get_token(),5000)&&!type&&body.empty());
        CHECK(elapsed(start)<700);
    }
    {
        using Bridge=sher::net::relay::Bridge;
        const auto bridge=std::make_shared<Bridge>(std::make_unique<Stalled>());
        auto helper_owner=std::make_shared<int>(1);
        const std::weak_ptr<int> helper_alive=helper_owner;
        bridge->retain(std::move(helper_owner));
        auto peer=std::make_unique<Peer>(relay::loopback);
        const auto sdp=peer->local(true,{});
        bridge->pin(relay::loopback_port(sdp));
        peer->attach_relay(bridge);
        bridge->start();
        const auto start=now();
        peer.reset(); // an external observer still retains Bridge (with a blocked receive)
        CHECK(!bridge->alive()&&helper_alive.expired()&&elapsed(start)<700);
        bridge->shutdown();
    }
}
}

int main(){
    WSADATA d{};
    if(WSAStartup(MAKEWORD(2,2),&d))return 4;
    int rc=0;
    try{
        shapes();framing();latency();session();deadlines_and_quiescence();
        std::cout<<"PASS: "<<checks<<" relay checks (framing, shapes, loopback SDP, 6 lanes + bulk over bridges)"<<std::endl;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;rc=1;}
    cleanup();
    WSACleanup();
    return rc;
}
