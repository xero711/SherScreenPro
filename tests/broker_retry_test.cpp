#ifndef SHER_BROKER_LOOPBACK_TEST
#error Broker retry tests require the isolated loopback transport.
#endif
#include "signaling/broker.h"
#include "signaling/poll_retry.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace {
using sher::net::broker::Room;
using sher::net::PollRetry;
using namespace std::chrono_literals;
unsigned checks{};
void check(bool value,int line) {
    ++checks;
    if(!value)throw std::runtime_error("fixture line "+std::to_string(line));
}
#define VERIFY(x) check((x),__LINE__)

void policy() {
    VERIFY(sher::net::broker::fixture());
    VERIFY(sher::net::broker::origin().empty());
    for(unsigned seed=0;seed<=201;++seed) {
        VERIFY(PollRetry::normal(0,seed)==0 && PollRetry::normal(30,seed)==30);
        VERIFY(PollRetry::normal(105001,seed)==800+seed%151);
        VERIFY(PollRetry::normal(105000,seed)==1500+seed%151);
        VERIFY(PollRetry::normal(80001,seed)==1500+seed%151);
        VERIFY(PollRetry::normal(80000,seed)==2500+seed%151);
        unsigned spent=PollRetry::first_ms,polls=0;
        while(spent<PollRetry::maximum_ms) {
            ++polls;
            spent+=PollRetry::normal(PollRetry::maximum_ms-spent,seed);
        }
        VERIFY(polls>=60 && polls<=75);
        PollRetry retry;
        VERIFY(retry.throttle(0,0,seed)==0);
        for(unsigned i=0;i<PollRetry::retry_limit;++i) {
            const auto delay=retry.throttle(120000,0,seed);
            const auto floor=1000u<<std::min(i,3u);
            VERIFY(delay>=floor && delay<=floor+200);
        }
        VERIFY(!retry.throttle(120000,0,seed));
        retry.delivered();
        VERIFY(!retry.throttle(120000,0,seed)); // a successful poll cannot reset the total budget
        PollRetry once;
        VERIFY(once.throttle(120000,60000,seed)==60000);
        VERIFY(once.throttle(34,120000,seed)==34);
        once.delivered();
        VERIFY(once.throttle(120000,0,seed)==1000+seed%201);
    }
}

std::string sdp(bool offer) {
    std::string s="v=0\r\no=rtc 123456 0 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\n"
      "a=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\na=ice-options:ice2\r\n"
      "a=fingerprint:sha-256 ";
    for(unsigned i=0;i<31;++i)s+=offer?"A2:":"4E:";
    s+="BC\r\nm=application 49123 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        "c=IN IP4 127.0.0.1\r\na=mid:0\r\na=sendrecv\r\na=sctp-port:5000\r\na=max-message-size:32768\r\na=setup:";
    s+=offer?"actpass":"active";
    s+="\r\na=ice-ufrag:Ab+/\r\na=ice-pwd:12345678901234567890/+\r\n"
       "a=candidate:1 1 UDP 1694498815 127.0.0.1 49123 typ srflx raddr 0.0.0.0 rport 0\r\n"
       "a=end-of-candidates\r\n";
    return s;
}
void loopback() {
    const auto offer=sdp(true),answer=sdp(false);
    {
        Room host;
        const auto pin=host.create(offer,{});
        {Room abandoned;VERIFY(abandoned.claim(pin,{})==offer);}
        Room next;
        VERIFY(next.claim(pin,{})==offer);
        next.submit(answer,{});
        VERIFY(next.close());
        VERIFY(host.wait({})==answer); // fixture returns 429 with Retry-After once
        VERIFY(host.close());
    }
    {
        // Old server returns a generic 404 for lease cancellation; no
        // automatic re-claim or misleading success. Host can still cancel.
        Room host,guest,other;
        const auto pin=host.create(offer,{});
        VERIFY(guest.claim(pin,{})==offer);
        VERIFY(!guest.close());
        bool unavailable=false;
        try{(void)other.claim(pin,{});}catch(const std::runtime_error& e){
            unavailable=std::string_view(e.what())=="broker missing";
        }
        VERIFY(unavailable);
        VERIFY(host.close());
    }
    {
        // The server committed the answer, but the reply was lost. A late
        // cleanup request must not revoke the host's already accepted answer.
        Room host,guest;
        const auto pin=host.create(offer,{});
        VERIFY(guest.claim(pin,{})==offer);
        bool offline=false;
        try{guest.submit(answer,{});}catch(const std::runtime_error& e){
            offline=std::string_view(e.what())=="broker offline";
        }
        VERIFY(offline);
        VERIFY(!guest.close());
        VERIFY(host.wait({})==answer);
        VERIFY(host.close());
    }
    {
        Room host;
        VERIFY(host.create(offer,{}).size()==4);
        std::stop_source stop;
        std::jthread cancel([&]{std::this_thread::sleep_for(1200ms);stop.request_stop();});
        const auto begin=std::chrono::steady_clock::now();
        bool stopped=false;
        try{(void)host.wait(stop.get_token());}catch(const std::runtime_error& e){
            stopped=stop.stop_requested() && std::string_view(e.what())=="broker canceled";
        }
        VERIFY(stopped && std::chrono::steady_clock::now()-begin<4s);
        VERIFY(host.close());
    }
}
}
int main(int argc,char** argv){
    try {
        policy();
        if(argc==2 && std::string_view(argv[1])=="--loopback")loopback();
        else if(argc!=1)return 2;
        std::printf("PASS: %u broker checks\n",checks);
        return 0;
    }catch(const std::exception& e){
        std::fprintf(stderr,"FAIL: %s\n",e.what());
        return 1;
    }
}
