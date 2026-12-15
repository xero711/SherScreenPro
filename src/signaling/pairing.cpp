#include "signaling/pairing.h"
#include <bcrypt.h>
#include <algorithm>

namespace sher::net::pairing {
namespace {
using namespace std::chrono_literals;
enum class Stage : uint8_t { Choose=1, Received, Matched };
constexpr auto display_lifetime=90s;
constexpr auto protocol_lifetime=12s;
constexpr size_t hash_offset=10;
using Packet=std::array<uint8_t,hash_offset+32>;

Packet packet(bool host,Stage stage,const Proof& proof) {
    Packet out{'S','H','E','R','P','A','I','R',static_cast<uint8_t>(stage),static_cast<uint8_t>(host?'H':'G')};
    std::copy(proof.hash.begin(),proof.hash.end(),out.begin()+hash_offset);
    return out;
}
bool read(Peer& peer,bool remoteHost,Stage stage,const Proof& proof,bool mayHaveHeartbeat=false) {
    const auto expected=packet(remoteHost,stage,proof);
    const auto batch=peer.drain(1);
    if(batch.empty())return false;
    const auto& m=batch.front();
    // The other end can begin Heartbeats immediately after confirmed.
    // Never process them here and never accept a grant/data before Match.
    if(mayHaveHeartbeat&&m.lane==Lane::Health)return false;
    demand(m.lane==Lane::Session&&std::equal(m.data.begin(),m.data.end(),expected.begin(),expected.end()),
           "comparison protocol mismatch");
    return true;
}
void send(Peer& peer,bool host,Stage stage,const Proof& proof) {
    demand(peer.send(Lane::Session,packet(host,stage,proof)),"comparison link lost");
}
void expect(Peer& peer,bool host,Stage stage,const Proof& proof,std::stop_token stop) {
    const auto end=now()+protocol_lifetime;
    while(!stop.stop_requested()&&!peer.failed()&&now()<end){
        if(read(peer,host,stage,proof))return;
        peer.wait(20);
    }
    throw std::runtime_error("comparison protocol mismatch");
}
}
Proof::Proof(Route mode,std::string_view locator,std::string_view offer,std::string_view answer) {
    demand(!locator.empty()&&locator.size()<=144&&!offer.empty()&&offer.size()<=35000&&
           !answer.empty()&&answer.size()<=35000,"comparison transcript invalid");
    std::string transcript="SherScreenPro/0.6.3/Rendezvous/";
    transcript.push_back(static_cast<char>(mode));
    auto field=[&](std::string_view data){
        transcript+=std::to_string(data.size());transcript.push_back(':');transcript.append(data);
    };
    field(locator);field(offer);field(answer);
    const auto res=BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(transcript.data()),
                             static_cast<ULONG>(transcript.size()),hash.data(),static_cast<ULONG>(hash.size()));
    SecureZeroMemory(transcript.data(),transcript.size());
    demand(res>=0,"comparison hash failed");
    constexpr wchar_t hex[]=L"0123456789ABCDEF";
    for(size_t i=0;i<16;++i){
        if(i&&i%2==0)shown+=L'-';
        const auto b=hash[i];shown+=hex[b>>4];shown+=hex[b&15];
    }
}
bool host_selected(Peer& peer,const Proof& proof) {
    return peer.ready()&&peer.valid_active_route()&&read(peer,true,Stage::Choose,proof);
}
void confirm(Peer& peer,bool host,const Proof& proof,std::stop_token stop,const Match& match,
             bool selectionReceived) {
    demand(match&&peer.ready()&&peer.valid_active_route()&&!stop.stop_requested(),"comparison invalid route");
    if(host){
        demand(!selectionReceived,"comparison role invalid");
        send(peer,true,Stage::Choose,proof);
        expect(peer,false,Stage::Received,proof,stop);
    }else{
        if(!selectionReceived)expect(peer,true,Stage::Choose,proof,stop);
        send(peer,false,Stage::Received,proof);
    }
    const auto route=peer.route();
    const auto end=now()+display_lifetime;
    bool sent{},received{};
    while(!stop.stop_requested()&&!peer.failed()&&now()<end){
        if(!sent&&match(proof.shown,route)){
            send(peer,host,Stage::Matched,proof);
            sent=true;
        }
        if(!received)received=read(peer,!host,Stage::Matched,proof,sent);
        if(sent&&received){
            demand(peer.valid_active_route()&&match({},route),"comparison canceled");
            return;
        }
        peer.wait(35);
    }
    throw std::runtime_error("comparison expired");
}
}
