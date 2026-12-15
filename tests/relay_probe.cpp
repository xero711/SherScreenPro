// Probe for the encrypted TCP relay. Built only with SHER_RELAY_PROBE.
//
//   relay_probe [direct|relay-only|grace] [seconds]
//     One host and one guest in this process, paired through a REAL Cloudflare
//     quick tunnel (bundled cloudflared.exe) with the product's invitation flow
//     (net::introduce_unified).
//       direct     normal flow; on one PC the direct UDP route is expected
//       relay-only no direct UDP route on either side (UDP-blocked networks)
//       grace      the direct answer is ignored; relay after the grace period
//   relay_probe local [seconds]
//     No Cloudflare: the same WinHTTP client and host WebSocket endpoint over
//     plain ws://127.0.0.1, with real bridges and WebRTC peers.
// Then measures round trips on the session lane and throughput on the video
// lane, and checks that closing one side fails the other promptly.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include "signaling/rendezvous.h"
#include "network/relay.h"
#include "signaling/quick_http.h"
#include <cstdlib>
#include <future>
#include <iostream>
#pragma comment(lib, "crypt32.lib")

using namespace sher;
using namespace sher::net;
using namespace std::chrono_literals;

namespace {
std::string narrow(const std::wstring& w){std::string s;for(auto c:w)s.push_back(c<128?static_cast<char>(c):'?');return s;}

void stats(const char* when,const Peer* host,const Peer* guest){
    for(const Peer* p:{host,guest}){
        const auto* b=dynamic_cast<const relay::Bridge*>(p?p->relay_attachment():nullptr);
        if(!b)continue;
        std::cout<<"  ["<<when<<"] "<<(p==host?"host":"guest")<<" bridge: out "<<b->stats().sent
                 <<" ("<<b->stats().bytes_out/1024<<" KiB), in "<<b->stats().received<<" ("<<b->stats().bytes_in/1024
                 <<" KiB), dropped "<<b->stats().dropped<<", failure "<<b->stats().failure
                 <<", link error "<<(b->link_state()?b->link_state()->error.load():0u)<<" at "<<(b->link_state()?b->link_state()->where.load():0u)
                 <<(b->alive()?"":" (dead)")<<"\n";
    }
}

void measure(const char* label,Peer& host,Peer& guest){
    std::vector<double> rtts;
    for(int i=0;i<20;++i){
        const std::uint8_t ping[]{0x50,std::uint8_t(i)};
        const auto s=now();
        demand(host.send(Lane::Session,ping),"ping send");
        bool echoed=false,answered=false;
        const auto until=now()+3s;
        while(!answered&&now()<until){
            for(auto& m:guest.drain())if(m.lane==Lane::Session&&m.data.size()==2&&m.data[0]==0x50&&!echoed){
                m.data[0]=0x51;demand(guest.send(Lane::Session,m.data),"pong send");echoed=true;
            }
            for(auto& m:host.drain())if(m.lane==Lane::Session&&m.data.size()==2&&m.data[0]==0x51&&m.data[1]==std::uint8_t(i))answered=true;
            if(!answered)std::this_thread::yield(); // Peer::wait(1) would round up to the 15.6 ms timer tick
        }
        if(!answered){
            std::cout<<"ping "<<i<<" timed out (echoed by guest: "<<(echoed?"yes":"no")<<")\n";
            stats("ping timeout",&host,&guest);
            for(const Peer* p:{&host,&guest}){
                const auto* b=dynamic_cast<const relay::Bridge*>(p->relay_attachment());
                if(b)std::cout<<"---- "<<(p==&host?"host":"guest")<<" bridge trace ----\n"<<b->trace();
            }
        }
        demand(answered,"ping timeout");
        rtts.push_back(elapsed(s));
    }
    std::cout<<label<<" RTT samples ms:";
    for(auto r:rtts)std::cout<<" "<<int(r);
    std::cout<<"\n";
    std::sort(rtts.begin(),rtts.end());
    std::cout<<label<<" RTT ms: min "<<rtts.front()<<", median "<<rtts[rtts.size()/2]<<", max "<<rtts.back()<<"\n";
}

// Paced video (host -> guest) at a real screen-share bitrate, with session-lane
// pings every 250 ms measuring latency under that load.
void loaded(Peer& host,Peer& guest,double mbps,int seconds){
    const std::vector<std::uint8_t> chunk(16000,0x5a);
    std::uint64_t sent=0,received=0;
    std::vector<double> rtts;
    std::uint8_t seq=0;
    bool waiting=false;
    Clock::time_point pingAt{},lastPing=now();
    const auto s=now();
    while(elapsed(s)<seconds*1000.0){
        const double allowed=mbps*1e6/8.0*elapsed(s)/1000.0;
        while(double(sent)<allowed&&host.buffered(Lane::Video)<1024*1024&&host.send(Lane::Video,chunk))sent+=chunk.size();
        if(!waiting&&elapsed(lastPing)>=250){
            const std::uint8_t ping[]{0x50,++seq};
            demand(host.send(Lane::Session,ping),"ping send");
            waiting=true;pingAt=lastPing=now();
        }
        for(auto& m:guest.drain()){
            if(m.lane==Lane::Video)received+=m.data.size();
            else if(m.lane==Lane::Session&&m.data.size()==2&&m.data[0]==0x50){m.data[0]=0x51;demand(guest.send(Lane::Session,m.data),"pong send");}
        }
        for(auto& m:host.drain())
            if(waiting&&m.lane==Lane::Session&&m.data.size()==2&&m.data[0]==0x51&&m.data[1]==seq){rtts.push_back(elapsed(pingAt));waiting=false;}
        if(host.failed()||guest.failed())stats("failed under load",&host,&guest);
        demand(!host.failed()&&!guest.failed(),"route failed under load");
        std::this_thread::yield();
    }
    const auto until=now()+2s;
    while(now()<until&&received<sent){
        for(auto& m:guest.drain())if(m.lane==Lane::Video)received+=m.data.size();
        std::this_thread::yield();
    }
    std::sort(rtts.begin(),rtts.end());
    std::cout<<"video "<<mbps<<" Mbit/s target for "<<seconds<<" s: delivered "<<received*8.0/(seconds*1e6)
             <<" Mbit/s ("<<(sent?100.0*double(received)/double(sent):0.0)<<"% of sent)";
    if(!rtts.empty())std::cout<<"; RTT under load ms: median "<<rtts[rtts.size()/2]<<", p90 "<<rtts[rtts.size()*9/10]
                             <<", max "<<rtts.back()<<" ("<<rtts.size()<<" pings)";
    std::cout<<"\n";
    demand(received>0&&!rtts.empty(),"no traffic under load");
}

void exercise(std::unique_ptr<Peer>& host,std::unique_ptr<Peer>& guest,int seconds){
    const bool relayed=host->is_relayed()&&guest->is_relayed();
    demand(host->valid_active_route()&&guest->valid_active_route(),"route validation");
    stats("connected",host.get(),guest.get());
    measure("idle",*host,*guest);
    for(const double rate:{8.0,20.0,40.0})loaded(*host,*guest,rate,seconds);
    stats("after load",host.get(),guest.get());
    measure("after load",*host,*guest);
    // Closing the guest must fail the host promptly (no half-open session).
    guest.reset();
    const auto c=now();
    while(!host->failed()&&elapsed(c)<15000)host->wait(20);
    std::cout<<"host noticed guest exit after "<<int(elapsed(c))<<" ms: "<<(host->failed()?"yes":"NO")<<"\n";
    demand(host->failed()||!relayed,"half-open relay");
    host.reset();
}

std::string accept_key(std::string key){
    key+="258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::array<unsigned char,20> d{};
    demand(BCryptHash(BCRYPT_SHA1_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(key.data()),ULONG(key.size()),d.data(),20)>=0,"sha1");
    DWORD n{};
    CryptBinaryToStringA(d.data(),20,CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,nullptr,&n);
    std::string out(n,'\0');
    CryptBinaryToStringA(d.data(),20,CRYPT_STRING_BASE64|CRYPT_STRING_NOCRLF,out.data(),&n);
    out.resize(std::strlen(out.c_str()));
    return out;
}

// One quick tunnel, one WinHTTP link, several traffic patterns. Host and guest
// share this process's clock, so one-way delays are exact.
int push(){
    quick_http::Host host;
    quick_http::Endpoint ep;
    const auto sealed=std::string("sher1:")+std::string(40,'A');
    const auto started=host.start(sealed,ep,{});
    if(started!=quick_http::Result::ok)throw std::runtime_error("quick tunnel start failed: result "+std::to_string(int(started)));
    std::cout<<"tunnel "<<ep.host<<std::endl;
    std::string offer;
    demand(quick_http::get_offer(ep,offer,{})==quick_http::Result::ok,"offer");
    auto guest=relay::dial(ep,{});
    demand(guest!=nullptr,"dial");
    std::string a;bool linked=false;
    demand(host.next(a,linked,{},5000)==quick_http::Result::ok&&linked,"link");
    auto server=relay::serve(host.take_link());
    std::mutex lock;
    Clock::time_point hostSent[256]{},guestSent[256]{};
    std::vector<double> down[8],up[8];
    std::atomic<int> phase{0};
    std::atomic<bool> echo{},guestNudge{},done{};
    std::thread guestReader([&]{
        std::vector<std::uint8_t> m;
        while(!done&&guest->receive(m)){
            if(m.size()>=2&&m[0]==0x42){
                {std::lock_guard g(lock);down[phase].push_back(elapsed(hostSent[m[1]]));}
                if(echo){
                    std::vector<std::uint8_t> r(m.size(),0x43);r[1]=m[1];
                    {std::lock_guard g(lock);guestSent[m[1]]=now();}
                    (void)guest->send(r);
                    if(guestNudge){const std::uint8_t n[]{0x00};(void)guest->send(n);}
                }
            }
        }
    });
    std::thread hostReader([&]{
        std::vector<std::uint8_t> m;
        while(!done&&server->receive(m)){
            if(m.size()>=2&&m[0]==0x43){std::lock_guard g(lock);up[phase].push_back(elapsed(guestSent[m[1]]));}
        }
    });
    const auto run=[&](int ph,const char* name,bool doEcho,bool hostNudge,bool gNudge,bool chatter){
        phase=ph;echo=doEcho;guestNudge=gNudge;
        std::atomic<bool> stopChatter{};
        std::thread noise;
        if(chatter)noise=std::thread([&]{ // guest keeps sending 400-byte messages every 40 ms
            std::vector<std::uint8_t> m(400,0x44);
            while(!stopChatter){(void)guest->send(m);std::this_thread::sleep_for(40ms);}
        });
        struct Stopper{std::atomic<bool>& f;std::thread& t;~Stopper(){f=true;if(t.joinable())t.join();}} stopper{stopChatter,noise};
        for(int i=0;i<12;++i){
            const std::uint8_t id=std::uint8_t(ph*20+i);
            std::vector<std::uint8_t> msg(300,0x42);msg[1]=id;
            {std::lock_guard g(lock);hostSent[id]=now();}
            demand(server->send(msg),"send");
            if(hostNudge){const std::uint8_t n[]{0x00};demand(server->send(n),"nudge");}
            std::this_thread::sleep_for(300ms);
        }
        std::this_thread::sleep_for(2500ms);
        stopChatter=true;if(noise.joinable())noise.join();
        std::lock_guard g(lock);
        auto show=[](std::vector<double> v){
            if(v.empty())return std::string("none");
            std::sort(v.begin(),v.end());
            return std::to_string(int(v.front()))+"/"+std::to_string(int(v[v.size()/2]))+"/"+std::to_string(int(v.back()))+" ms (n="+std::to_string(v.size())+")";
        };
        std::cout<<name<<": host->guest min/med/max "<<show(down[ph]);
        if(doEcho)std::cout<<"; guest->host "<<show(up[ph]);
        std::cout<<std::endl;
    };
    int rc=0;
    try{
        run(1,"push only",false,false,false,false);
        run(2,"ping-pong",true,false,false,false);
        run(3,"ping-pong + host nudge",true,true,false,false);
        run(4,"ping-pong + both nudge",true,true,true,false);
        run(5,"push + guest chatter",false,false,false,true);
        run(6,"push + guest chatter + host nudge",false,true,false,true);
    }catch(const std::exception& e){std::cout<<"experiment stopped: "<<e.what()<<std::endl;rc=1;}
    std::cout<<"guest link error "<<guest->error<<" at "<<guest->where<<"; host link error "<<server->error<<" at "<<server->where<<std::endl;
    done=true;guest->abort();server->abort();guestReader.join();hostReader.join();
    return rc;
}

int local(int seconds){
    SOCKET l=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);int an=sizeof(a);
    demand(bind(l,reinterpret_cast<sockaddr*>(&a),sizeof(a))==0&&listen(l,1)==0&&
           getsockname(l,reinterpret_cast<sockaddr*>(&a),&an)==0,"listener");
    std::promise<std::unique_ptr<relay::Channel>> served;
    std::thread server([&]{
        try{
            SOCKET s=accept(l,nullptr,nullptr);
            std::string head;char buf[2048];
            while(head.find("\r\n\r\n")==head.npos){const int k=recv(s,buf,sizeof(buf),0);demand(k>0,"handshake");head.append(buf,size_t(k));}
            std::string lower=head;for(auto& c:lower)c=char(std::tolower(static_cast<unsigned char>(c)));
            const auto at=lower.find("sec-websocket-key:");demand(at!=lower.npos,"no key");
            auto v=head.substr(at+18,head.find("\r\n",at)-at-18);
            while(!v.empty()&&v.front()==' ')v.erase(0,1);
            const std::string reply="HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: "+accept_key(v)+"\r\n\r\n";
            demand(send(s,reply.data(),int(reply.size()),0)==int(reply.size()),"101");
            served.set_value(relay::serve(static_cast<std::uintptr_t>(s)));
        }catch(...){served.set_exception(std::current_exception());}
    });
    auto guestLink=relay::dial_plain(ntohs(a.sin_port),std::string(32,'A'));
    server.join();closesocket(l);
    demand(guestLink!=nullptr,"plain dial failed");
    auto hostLink=served.get_future().get();
    const std::string ip=relay::loopback;
    auto host=std::make_unique<Peer>(ip),guest=std::make_unique<Peer>(ip);
    auto hb=std::make_shared<relay::Bridge>(std::move(hostLink));
    auto gb=std::make_shared<relay::Bridge>(std::move(guestLink));
    const auto offer=host->local(true,{});
    hb->pin(relay::loopback_port(offer));
    guest->remote(true,relay::repoint(offer,gb->port()),ip);
    const auto answer=guest->local(false,{});
    gb->pin(relay::loopback_port(answer));
    host->remote(false,relay::repoint(answer,hb->port()),ip);
    hb->expect_peer_observation(gb->port());gb->expect_peer_observation(hb->port());
    host->attach_relay(hb);guest->attach_relay(gb);
    const auto t=now();
    hb->start();gb->start();
    hb.reset();gb.reset();
    demand(host->wait_ready({},10000)&&guest->wait_ready({},10000)&&host->relayed()&&guest->relayed(),"local relay not ready");
    std::cout<<"local relay ready after "<<int(elapsed(t))<<" ms; route "<<narrow(host->route())<<"\n";
    exercise(host,guest,seconds);
    std::cout<<"PASS: local WinHTTP/WebSocket relay\n";
    return 0;
}
}

int main(int argc,char** argv){
    const std::string mode=argc>1?argv[1]:"direct";
    const int seconds=argc>2?std::clamp(std::atoi(argv[2]),2,60):8;
    if(mode!="direct"&&mode!="relay-only"&&mode!="grace"&&mode!="local"&&mode!="push"){std::cerr<<"bad mode\n";return 2;}
    if(mode!="direct"&&mode!="local"&&mode!="push")SetEnvironmentVariableA("SHER_PROBE_MODE",mode.c_str());
    int rc=1;
    try{
        NetworkRuntime runtime;
        if(mode=="local"){rc=local(seconds);cleanup();return rc;}
        if(mode=="push"){rc=push();cleanup();return rc;}
        std::stop_source stop;
        std::promise<std::wstring> invite;
        auto invited=invite.get_future();
        const auto t0=now();
        std::mutex compareLock;
        std::wstring hostCompare,guestCompare;
        const auto same=[&](bool host,const auto& value){
            std::lock_guard g(compareLock);
            if(!value.empty())(host?hostCompare:guestCompare)=value;
            return !hostCompare.empty()&&hostCompare==guestCompare;
        };
        auto hostTask=std::async(std::launch::async,[&]{
            return introduce_unified(true,L"",stop.get_token(),[&](const ReadyInfo& info){
                try{invite.set_value(info.code);}catch(...){}
            },[&](const auto& v,const auto&){return same(true,v);},{},false,true,true);
        });
        if(invited.wait_for(75s)!=std::future_status::ready){
            if(hostTask.wait_for(0s)==std::future_status::ready){
                try{(void)hostTask.get();}catch(const std::exception& e){throw std::runtime_error(std::string("host failed before invite: ")+e.what());}
            }
            stop.request_stop();
            throw std::runtime_error("no invitation");
        }
        const auto code=invited.get();
        std::cout<<"invite issued after "<<int(elapsed(t0))<<" ms\n";
        const auto t1=now();
        auto guestTask=std::async(std::launch::async,[&]{
            return introduce_unified(false,code,stop.get_token(),{},
                [&](const auto& v,const auto&){return same(false,v);},{},false,true,false);
        });
        auto guest=guestTask.get();
        auto host=hostTask.get();
        std::cout<<"connected after "<<int(elapsed(t1))<<" ms; host route: "<<narrow(host.peer->route())
                 <<"; guest route: "<<narrow(guest.peer->route())<<"\n";
        const bool relayed=host.peer->is_relayed()&&guest.peer->is_relayed();
        demand(mode=="direct"||relayed,"expected the TCP relay in this mode");
        exercise(host.peer,guest.peer,seconds);
        std::cout<<"PASS: "<<mode<<(relayed?" via TCP relay":" via direct route")<<"\n";
        rc=0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<"\n";}
    cleanup();
    return rc;
}
