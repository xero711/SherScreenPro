#ifndef SHER_QUICK_HTTP_TESTING
#error Build this standalone test target with SHER_QUICK_HTTP_TESTING on both translation units.
#endif
#include "signaling/quick_http.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace std::chrono_literals;
using namespace sher::quick_http;
unsigned checks{};
void require(bool ok, int line) {
    ++checks;
    if(!ok)throw std::runtime_error("quick_http check failed at line "+std::to_string(line));
}
#define CHECK(x) require((x),__LINE__)
constexpr auto offer="sher1:Qk9VTkRFRE9GRkVSLVRFU1Q";
constexpr auto answer="sher1:Qk9VTkRFREFOTFdFUi1URVNU";
struct Sock {
    SOCKET s{INVALID_SOCKET};
    Sock()=default;
    explicit Sock(std::uint16_t port){
        s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
        if(s==INVALID_SOCKET)return;
        DWORD timeout=4000;
        setsockopt(s,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
        setsockopt(s,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<char*>(&timeout),sizeof(timeout));
        sockaddr_in dst{};dst.sin_family=AF_INET;dst.sin_port=htons(port);dst.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        if(connect(s,reinterpret_cast<const sockaddr*>(&dst),sizeof(dst))!=0){closesocket(s);s=INVALID_SOCKET;}
    }
    ~Sock(){if(s!=INVALID_SOCKET)closesocket(s);}
    Sock(const Sock&)=delete;
    Sock& operator=(const Sock&)=delete;
    bool send_bytes(std::string_view text)const{
        while(!text.empty()){
            const auto n=send(s,text.data(),static_cast<int>(text.size()),0);
            if(n<=0)return false;
            text.remove_prefix(static_cast<std::size_t>(n));
        }
        return true;
    }
};
std::string req(const Endpoint& ep,bool post=false,std::string_view data={},std::string_view extra={}){
    std::string s=post?"POST":"GET";
    s+=" /v1/exchange HTTP/1.1\r\nHost: sher-quick.invalid\r\nAuthorization: Bearer "+ep.path+"\r\n";
    if(post)s+="Content-Type: application/octet-stream\r\nContent-Length: "+std::to_string(data.size())+"\r\n";
    s.append(extra);s+="\r\n";s.append(data);
    return s;
}
std::string raw(std::uint16_t port, const std::string& query, int status, const Endpoint& ep){
    Sock socket(port);CHECK(socket.s!=INVALID_SOCKET);
    CHECK(socket.send_bytes(query));
    std::string received;
    std::array<char,4096> data{};
    for(;;){
        const auto n=recv(socket.s,data.data(),static_cast<int>(data.size()),0);
        if(n<=0)break;
        received.append(data.data(),static_cast<std::size_t>(n));
        CHECK(received.size()<=max_payload+1024);
    }
    CHECK(received.starts_with("HTTP/1.1 "+std::to_string(status)+" "));
    CHECK(received.find("no-store")!=received.npos && received.find(ep.path)==received.npos);
    CHECK(received.find("Access-Control-Allow-Origin")==received.npos);
    const auto split=received.find("\r\n\r\n");CHECK(split!=received.npos);
    if(status!=200)CHECK(split+4==received.size());
    return received.substr(split+4);
}
void origins(){
    const std::string capability(32,'Z');
    Endpoint ep{"mint-glass-14.trycloudflare.com",capability};
    CHECK(valid(ep));
    std::string found;
    CHECK(test_parse_hostname("2026 INF | https://mint-glass-14.trycloudflare.com    |",found)&&found==ep.host);
    CHECK(test_parse_hostname("https://mint-glass-14.trycloudflare.com/",found));
    CHECK(!test_parse_hostname("untrustedhttps://mint-glass-14.trycloudflare.com",found));
    for(auto bad : std::vector<std::string>{"",".trycloudflare.com","trycloudflare.com","a.b.trycloudflare.com",
            "-x.trycloudflare.com","x-.trycloudflare.com","x.trycloudflare.com:8080","a.trycloudflare.com/foo",
            "x.trycloudflare.com@elsewhere.invalid","x.trycloudflare.com.test","127.0.0.1","[::1]",
            "https://x.trycloudflare.com","x.trycloudflare.com#fragment","a.trycloudflare.com?token",
            std::string(64,'n')+".trycloudflare.com", "x.trycloudflare.com\r\n"}){
        CHECK(!valid({bad,capability}));
    }
    CHECK(!test_parse_hostname(" | https://x.trycloudflare.com.evil.invalid |",found));
    CHECK(!test_parse_hostname(" | https://x.trycloudflare.com/bad |",found));
    CHECK(!test_parse_hostname(" | https://x.trycloudflare.com https://y.trycloudflare.com",found));
    CHECK(!valid({ep.host,std::string(31,'c')}));
    CHECK(!valid({ep.host,std::string(33,'c')}));
    CHECK(!valid({ep.host,std::string(31,'c')+"\n"}));
    std::string stale="old";
    CHECK(get_offer({"127.0.0.1",capability},stale)==Result::invalid&&stale.empty());
    CHECK(post_answer(ep,"v=0\r\nraw") == Result::invalid);
    CHECK(post_answer(ep,std::string(max_payload+1,'P'))==Result::invalid);
    Host h;
    std::stop_source stop;stop.request_stop();
    CHECK(h.start(offer,ep,stop.get_token())==Result::cancelled&&ep.host.empty()&&ep.path.empty());
    CHECK(h.start("not a sealed envelope",ep)==Result::invalid);
    CHECK(h.poll(stale)==Result::cancelled&&stale.empty());
}
void ingress(){
    Host h;Endpoint ep;std::uint16_t port{};
    CHECK(h.start_loopback(offer,ep,port,{},15000)==Result::ok&&valid(ep)&&port!=0);
    std::string got="stale";CHECK(h.poll(got)==Result::pending&&got.empty());
    raw(port,req(ep,true,answer),409,ep);
    raw(port,"GET /v1/exchange HTTP/1.1\r\nHost: sher-quick.invalid\r\n\r\n",403,ep);
    Endpoint bad{ep.host,ep.path};bad.path[3]=bad.path[3]=='x'?'y':'x';
    raw(port,req(bad),403,ep);
    raw(port,"GET / HTTP/1.1\r\nHost: sher-quick.invalid\r\n\r\n",404,ep);
    raw(port,"GET /v1/exchange?junk HTTP/1.1\r\nHost: sher-quick.invalid\r\n\r\n",404,ep);
    raw(port,req(ep,false,{},"Host: another.example\r\n"),400,ep);
    raw(port,req(ep,false,{},"Origin: https://other.invalid\r\n"),400,ep);
    raw(port,req(ep,false,{},"tRaNsFeR-EnCoDiNg: chunked\r\n"),400,ep);
    raw(port,req(ep,false,{},"Authorization: Bearer "+ep.path+"\r\n"),403,ep);
    raw(port,req(ep,false,{},"Content-Length: 1\r\n"),400,ep);
    raw(port,req(ep,true,answer,"Content-Length: 0\r\n"),400,ep);
    raw(port,req(ep,false,{},"X: "+std::string(8100,'A')+"\r\n"),431,ep);
    raw(port,req(ep,false,{},"Content-Length: 65537\r\n"),413,ep);
    raw(port,req(ep,true,"plaintext"),400,ep);
    CHECK(raw(port,req(ep),200,ep)==offer);
    raw(port,req(ep,true,answer),204,ep);
    CHECK(h.wait(got)==Result::ok&&got==answer);
    CHECK(h.poll(got)==Result::pending&&got.empty());
    for(unsigned i=1;i<max_submissions;++i){
        const std::string s=std::string(answer)+std::to_string(i);
        raw(port,req(ep,true,s),204,ep);
        CHECK(h.wait(got)==Result::ok&&got==s);
    }
    raw(port,req(ep,true,answer),429,ep);
    CHECK(h.poll(got)==Result::denied&&got.empty());
    h.close();h.close();
    CHECK(h.poll(got)==Result::cancelled);
}
void winhttp(){
    Host h;Endpoint ep;std::uint16_t port{};
    const auto full=std::string("sher1:")+std::string(max_payload-6,'A');
    CHECK(h.start_loopback(full,ep,port,{},12000)==Result::ok);
    std::string got;
    CHECK(test_exchange(ep,port,false,{},got)==Result::ok&&got==full);
    CHECK(test_exchange(ep,port,true,full,got)==Result::ok);
    CHECK(h.wait(got)==Result::ok&&got==full);
    auto wrong=ep;wrong.path.back()=wrong.path.back()=='A'?'B':'A';
    CHECK(test_exchange(wrong,port,false,{},got)==Result::denied&&got.empty());
    for(unsigned i=0;i<7;++i)CHECK(test_exchange(ep,port,false,{},got)==Result::ok&&got==full);
    CHECK(test_exchange(ep,port,false,{},got)==Result::denied);
    std::stop_source stop;stop.request_stop();
    CHECK(test_exchange(ep,port,false,{},got,stop.get_token())==Result::cancelled);
}
void lifetime(){
    Host h;Endpoint ep;std::uint16_t port{};
    CHECK(h.remaining_ms()==0);
    CHECK(h.start_loopback(offer,ep,port,{},100)==Result::ok);
    std::string result="stale";
    CHECK(h.wait(result)==Result::expired&&result.empty());
    CHECK(h.remaining_ms()==0);
    std::stop_source lifetime_stop;
    CHECK(h.start_loopback(offer,ep,port,lifetime_stop.get_token())==Result::ok);
    CHECK(h.remaining_ms()>0&&h.remaining_ms()<=5000);
    Sock stalled(port);CHECK(stalled.send_bytes("GET /v1/exchange HTTP/1.1\r\n"));
    const auto t=GetTickCount64();
    lifetime_stop.request_stop();
    CHECK(h.remaining_ms()==0);
    CHECK(h.wait(result)==Result::cancelled);
    CHECK(GetTickCount64()-t<1200);
    CHECK(h.start_loopback(offer,ep,port)==Result::ok);
    std::stop_source waiting;
    std::jthread cancel([&](){std::this_thread::sleep_for(50ms);waiting.request_stop();});
    CHECK(h.wait(result,waiting.get_token())==Result::cancelled);
    CHECK(h.start_loopback(offer,ep,port)==Result::ok);
    Sock blocker(port),second(port),third(port),fourth(port);
    CHECK(blocker.send_bytes("GET ")&&second.send_bytes("GET ")&&third.send_bytes("GET ")&&fourth.send_bytes("GET "));
    std::stop_source on_wire;
    std::jthread cancel_io([&](){std::this_thread::sleep_for(85ms);on_wire.request_stop();});
    const auto before=GetTickCount64();
    CHECK(test_exchange(ep,port,false,{},result,on_wire.get_token())==Result::cancelled);
    CHECK(GetTickCount64()-before<1200);
    h.close();
}
// Test client-side rejections against one synthetic loopback responder.
// No external URL is even used for a Location: header.
void response(std::string_view headers,std::string_view data,Result expected){
    Sock listener;
    listener.s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    CHECK(listener.s!=INVALID_SOCKET);
    sockaddr_in addr{};
    addr.sin_family=AF_INET;
    addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    CHECK(bind(listener.s,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0);
    int len=sizeof(addr);
    CHECK(getsockname(listener.s,reinterpret_cast<sockaddr*>(&addr),&len)==0&&addr.sin_port);
    CHECK(listen(listener.s,1)==0);
    auto port=ntohs(addr.sin_port);
    const Endpoint fixture{"fixture.trycloudflare.com",std::string(32,'z')};
    std::jthread serve([&]{
        WSAPOLLFD f{listener.s,POLLRDNORM,0};
        if(WSAPoll(&f,1,3000)<=0)return;
        Sock client;client.s=accept(listener.s,nullptr,nullptr);
        if(client.s==INVALID_SOCKET)return;
        DWORD t=3000;
        setsockopt(client.s,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&t),sizeof(t));
        setsockopt(client.s,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<char*>(&t),sizeof(t));
        std::string request;
        std::array<char,1024> buf{};
        while(request.size()<8192&&request.find("\r\n\r\n")==request.npos){
            const int got=recv(client.s,buf.data(),static_cast<int>(buf.size()),0);
            if(got<=0)return;
            request.append(buf.data(),static_cast<std::size_t>(got));
        }
        if(!request.starts_with("GET /v1/exchange HTTP/1.1\r\n")||
           request.find("Authorization: Bearer "+fixture.path+"\r\n")==request.npos)return;
        const auto wire="HTTP/1.1 "+std::string(headers)+"\r\nConnection: close\r\nContent-Length: "+
                        std::to_string(data.size())+"\r\n\r\n"+std::string(data);
        (void)client.send_bytes(wire);
        shutdown(client.s,SD_SEND);
    });
    std::string out="stale";
    CHECK(test_exchange(fixture,port,false,{},out)==expected);
    CHECK(expected==Result::ok?out==data:out.empty());
    serve.join();
    WSAPOLLFD pending{listener.s,POLLRDNORM,0};
    CHECK(WSAPoll(&pending,1,0)==0); // never follow a redirect
}
void response_policy(){
    const auto ok="200 OK\r\nContent-Type: application/octet-stream";
    response(ok,offer,Result::ok);
    response(ok,"v=0\r\n",Result::invalid);
    response(ok,"sher1:",Result::invalid);
    response(ok,std::string("sher1:")+std::string(max_payload-5,'x'),Result::invalid);
    response("200 OK\r\nContent-Type: text/html",offer,Result::invalid);
    response("302 Found\r\nLocation: /v1/exchange",{},Result::invalid);
    response("307 Temporary Redirect\r\nLocation: /v1/exchange",{},Result::invalid);
    response("403 Forbidden",{},Result::denied);
    response("410 Gone",{},Result::expired);
    response("503 Service Unavailable",{},Result::network);
}
} // namespace
std::string link_req(const Endpoint& ep,std::string_view extra={},std::string_view key="dGhlIHNhbXBsZSBub25jZQ=="){
    std::string s="GET /v1/link HTTP/1.1\r\nHost: sher-quick.invalid\r\nAuthorization: Bearer "+ep.path+
        "\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Version: 13\r\n"
        "Sec-WebSocket-Key: "+std::string(key)+"\r\n";
    s.append(extra);s+="\r\n";
    return s;
}
void relay_link(){
    Host h;Endpoint ep;std::uint16_t port{};
    CHECK(h.start_loopback(offer,ep,port,{},15000)==Result::ok&&port!=0);
    raw(port,link_req(ep),409,ep); // the sealed offer must be read first
    std::string ready;
    CHECK(test_ready_probe(ep,port,ready)==Result::ok&&ready==offer);
    raw(port,link_req(ep),409,ep); // the host self-probe cannot admit a guest
    CHECK(h.take_link()==~std::uintptr_t{});
    CHECK(raw(port,req(ep),200,ep)==offer);
    raw(port,link_req(ep,"Origin: https://other.invalid\r\n"),400,ep);
    raw(port,link_req(ep,"Sec-WebSocket-Protocol: chat\r\n"),400,ep);
    raw(port,link_req(ep,{},"short=="),400,ep);
    raw(port,link_req(ep,{},"dGhlIHNhbXBsZSBub25jZR=="),400,ep); // non-canonical 16-byte key
    raw(port,"GET /v1/link HTTP/1.1\r\nHost: sher-quick.invalid\r\nAuthorization: Bearer "+ep.path+"\r\n\r\n",400,ep);
    for(const auto field:{"Connection: keep-alive, Upgrade\r\n","Sec-WebSocket-Version: 13\r\n"}){
        auto missing=link_req(ep);
        const auto at=missing.find(field);
        CHECK(at!=missing.npos);
        missing.erase(at,std::string_view(field).size());
        raw(port,missing,400,ep);
        raw(port,link_req(ep,field),400,ep);
    }
    Endpoint bad{ep.host,ep.path};bad.path[0]=bad.path[0]=='x'?'y':'x';
    raw(port,link_req(bad),403,ep);
    std::string got;bool linked=true;
    CHECK(h.next(got,linked,{},50)==Result::pending&&!linked&&got.empty());
    Sock client(port);CHECK(client.s!=INVALID_SOCKET);
    CHECK(client.send_bytes(link_req(ep)));
    std::string head;std::array<char,1024> buf{};
    while(head.find("\r\n\r\n")==head.npos){
        const auto n=recv(client.s,buf.data(),static_cast<int>(buf.size()),0);
        CHECK(n>0);head.append(buf.data(),static_cast<std::size_t>(n));CHECK(head.size()<4096);
    }
    CHECK(head.starts_with("HTTP/1.1 101 "));
    CHECK(head.find("\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n")!=head.npos); // RFC 6455 example
    CHECK(head.find(ep.path)==head.npos&&head.find("Sec-WebSocket-Extensions")==head.npos);
    CHECK(h.next(got,linked,{},2000)==Result::ok&&linked&&got.empty());
    const auto taken=h.take_link();
    CHECK(taken!=~std::uintptr_t{}&&h.take_link()==~std::uintptr_t{});
    const auto server=static_cast<SOCKET>(taken);
    u_long blocking=0;CHECK(ioctlsocket(server,FIONBIO,&blocking)==0);
    CHECK(send(server,"\x82\x01\x07",3,0)==3);
    std::array<char,3> frame{};int have=0;
    while(have<3){const auto n=recv(client.s,frame.data()+have,3-have,0);CHECK(n>0);have+=n;}
    CHECK(static_cast<unsigned char>(frame[0])==0x82&&frame[1]==1&&frame[2]==7);
    // Regression: the relay reads this socket on one thread and writes it on
    // another. A pending recv() must not hold back send() (non-overlapped
    // sockets serialize I/O on Windows).
    {
        std::atomic<int> pending{-2};
        std::thread reader([&]{char c{};pending=recv(server,&c,1,0);});
        std::this_thread::sleep_for(200ms);
        const auto t=std::chrono::steady_clock::now();
        CHECK(send(server,"\x82\x01\x09",3,0)==3);
        have=0;
        while(have<3){const auto n=recv(client.s,frame.data()+have,3-have,0);CHECK(n>0);have+=n;}
        const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();
        CHECK(ms<100&&frame[2]==9);
        CHECK(client.send_bytes("x"));
        reader.join();
        CHECK(pending==1);
    }
    // Relay mode accepts no further HTTP: a second link or exchange cannot be served.
    std::this_thread::sleep_for(150ms);
    {
        Sock again(port);
        if(again.s!=INVALID_SOCKET){
            (void)again.send_bytes(link_req(ep));
            char c{};CHECK(recv(again.s,&c,1,0)<=0);
        }
    }
    // The connector (fixture) outlives the invitation deadline while linked.
    CHECK(h.next(got,linked,{},50)==Result::pending&&!linked);
    closesocket(server);
    h.close();
    CHECK(h.next(got,linked,{},10)==Result::cancelled);
}
void parallel_local(){
    Host h;Endpoint ep;std::uint16_t port{};
    std::stop_source stop;
    CHECK(h.start_loopback(offer,ep,port,stop.get_token(),9000)==Result::ok);
    Sock stalled1(port),stalled2(port);
    CHECK(stalled1.send_bytes("GET /v1/exchange HTTP/1.1\r\n"));
    CHECK(stalled2.send_bytes("GET /v1/exchange HTTP/1.1\r\nHost:"));
    std::this_thread::sleep_for(40ms);
    const auto before=GetTickCount64();
    std::string got;
    CHECK(test_exchange(ep,port,false,{},got)==Result::ok&&got==offer);
    CHECK(GetTickCount64()-before<900);
    CHECK(test_exchange(ep,port,true,answer,got)==Result::ok);
    CHECK(h.wait(got)==Result::ok&&got==answer);
    // Cancel with open partial requests; worker joins all bounded readers.
    const auto cancelled=GetTickCount64();
    stop.request_stop();
    h.close();
    CHECK(GetTickCount64()-cancelled<700);
    CHECK(h.poll(got)==Result::cancelled&&got.empty());
}
int main(){
    WSADATA data{};
    if(WSAStartup(MAKEWORD(2,2),&data)!=0)return 2;
    try{
        origins();ingress();relay_link();winhttp();lifetime();response_policy();parallel_local();
        std::cout<<"Quick HTTP: "<<checks<<" local checks passed, no public tunnel.\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';WSACleanup();return 1;}
    WSACleanup();return 0;
}
