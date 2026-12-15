#include "network/peer.h"
#include "signaling/lan.h"
#include "protocol/wire.h"
#include <iostream>
using namespace sher;
using namespace sher::net;
int main(){
    try{
        const std::string ip="127.0.0.1";
        Peer a(ip),b(ip);
        auto offer=a.local(true,{});
        demand(lan::description(offer,ip),"unexpected local offer");
        demand(!lan::description(offer,"127.0.0.2"),"other address accepted");
        demand(!lan::description(offer+offer,ip),"duplicate description accepted");
        auto reject=[&](std::string before,std::string after){
            auto modified=offer;auto at=modified.find(before);
            demand(at!=std::string::npos,"test fixture expected field");
            modified.replace(at,before.size(),after);
            demand(!lan::description(modified,ip),"different route allowed");
        };
        reject("typ host","typ relay");
        reject(" UDP "," TCP ");
        reject("a=fingerprint:sha-256 ","a=fingerprint:sha-1 ");
        reject("a=end-of-candidates","a=unknown");
        reject("a=ice-ufrag:","a=ice-ufrag: ");
        reject("a=ice-pwd:","a=ice-pwd:-");
        reject("c=IN IP4 127.0.0.1","c=IN IP4 unresolvable.invalid");
        b.remote(true,offer,ip);
        auto answer=b.local(false,{});
        demand(lan::description(answer,ip),"unexpected answer");
        a.remote(false,answer,ip);
        demand(a.wait_ready({},6000)&&b.wait_ready({},6000),"DTLS not ready");
        demand(a.direct(ip,ip)&&b.direct(ip,ip),"non-host route");
        // Generated PCM only; no audio endpoint. Exercise the actual 5 ms
        // payload size on the negotiated, unordered, no-retry lane.
        wire::Writer sound({wire::Kind::Audio,10,20,1},wire::audio_packet_size);
        for(size_t i=0;i<audio::kFrames*audio::kChannels;++i)
            sound.put(static_cast<int16_t>((i%64)*64));
        demand(sound.data.size()==wire::audio_packet_size,"invalid PCM fixture");
        demand(!a.send(Lane::Audio,std::array<uint8_t,1025>{}),"oversized audio accepted");
        std::array<bool,lanes> received{};
        for(size_t i=0;i<lanes;++i) {
            const uint8_t msg[]{0x41,uint8_t(i),0x43};
            demand(Lane(i)==Lane::Audio?a.send(Lane::Audio,sound.data):a.send(Lane(i),msg),"send");
        }
        const auto start=now();
        while(elapsed(start)<1500&&!std::all_of(received.begin(),received.end(),[](bool v){return v;})){
            for(auto& m:b.drain()) {
                if(m.lane==Lane::Audio)demand(m.data==sound.data,"synthetic PCM altered in transit");
                else demand(m.data.size()==3&&m.data[1]==uint8_t(m.lane),"lane mixup");
                received[size_t(m.lane)]=true;
            }
            b.wait(5);
        }
        demand(std::all_of(received.begin(),received.end(),[](bool v){return v;}),"not all negotiated channels");
        std::cout<<"PASS: 7/7 channels incl. 992-byte synthetic audio, host-only route checks, WebRTC 127.0.0.1"<<std::endl;
    }catch(const std::exception& e){std::cerr<<e.what()<<std::endl;cleanup();return 1;}
    cleanup();return 0;
}
