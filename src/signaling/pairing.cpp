#include "signaling/pairing.h"
#include "signaling/broker.h"
#include "signaling/wan_sdp.h"
#include "security/random.h"
#include <bcrypt.h>
#include <algorithm>

namespace sher::net::pairing {
namespace {
using namespace std::chrono_literals;
using Nonce=std::array<uint8_t,16>;
constexpr auto mismatch="broker protocol mismatch";
constexpr size_t hashOffset=10,hostOffset=42,guestOffset=58;
static_assert(guestOffset+sizeof(Nonce)==sizeof(Binding::Packet));
Nonce fresh_nonce(){
    for(;;){
        auto value=security::fresh<Nonce>();
        if(value!=Nonce{})return value;
    }
}
}

Binding::Binding(bool host,std::string_view locator,std::string_view offer,std::string_view answer):host_(host) {
    demand(broker::digits(locator)&&wan::description(offer,true,broker::fixture())&&
           wan::description(answer,false,broker::fixture()),"broker transcript invalid");
    // Keep the canonical role-ordered SHA-256 transcript (route 0 = v5).
    // Only the new, versioned binding statements are accepted over DTLS.
    std::string transcript="SherScreenPro/0.6.3/Rendezvous/";
    transcript.reserve(96+offer.size()+answer.size());
    transcript.push_back('\0');
    const auto field=[&](std::string_view data){
        transcript+=std::to_string(data.size());transcript.push_back(':');transcript.append(data);
    };
    field(locator);field(offer);field(answer);
    const auto res=BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,reinterpret_cast<PUCHAR>(transcript.data()),
                             static_cast<ULONG>(transcript.size()),hash_.data(),static_cast<ULONG>(hash_.size()));
    SecureZeroMemory(transcript.data(),transcript.size());
    demand(res>=0,"broker hash failed");
    (host_?hostNonce_:guestNonce_)=fresh_nonce();
}
bool Binding::complete()const noexcept{return step_==Step::Done;}
bool Binding::sender_host()const noexcept{return step_==Step::Challenge||step_==Step::Bound;}
bool Binding::sending()const noexcept{return !complete()&&host_==sender_host();}
bool Binding::awaiting_ack()const noexcept{return host_&&step_==Step::Ack;}
void Binding::advance()noexcept{step_=static_cast<Step>(static_cast<uint8_t>(step_)+1);}
Binding::Packet Binding::packet()const {
    Packet out{'S','H','E','R','B','R','K','3',static_cast<uint8_t>(step_),
               static_cast<uint8_t>(sender_host()?'H':'G')};
    std::copy(hash_.begin(),hash_.end(),out.begin()+hashOffset);
    std::copy(hostNonce_.begin(),hostNonce_.end(),out.begin()+hostOffset);
    if(step_!=Step::Challenge)std::copy(guestNonce_.begin(),guestNonce_.end(),out.begin()+guestOffset);
    return out;
}
Binding::Packet Binding::emit(){
    demand(sending(),mismatch);
    auto data=packet();
    advance();return data;
}
void Binding::receive(std::span<const uint8_t> bytes){
    demand(!complete()&&!sending()&&bytes.size()==sizeof(Packet),mismatch);
    auto expected=packet();
    const bool learning=step_==Step::Challenge||step_==Step::Response;
    Nonce other{};
    if(learning){
        const auto start=step_==Step::Challenge?hostOffset:guestOffset;
        std::copy_n(bytes.data()+start,other.size(),other.begin());
        demand(other!=Nonce{}&&other!=(host_?hostNonce_:guestNonce_),mismatch);
        std::copy(other.begin(),other.end(),expected.data()+start);
    }
    demand(std::equal(bytes.begin(),bytes.end(),expected.begin(),expected.end()),mismatch);
    if(learning)(host_?guestNonce_:hostNonce_)=other;
    advance();
}
void confirm_broker(Peer& peer,bool host,std::string_view locator,std::string_view offer,
                    std::string_view answer,std::stop_token stop){
    demand(!stop.stop_requested()&&broker::status()==broker::Status::Active&&
           (broker::fixture()||broker::legal_origin(broker::origin()))&&
           peer.begin_broker_binding(host,offer,answer),mismatch);
    Binding binding(host,locator,offer,answer);
    const auto end=now()+12s;
    while(!binding.complete()){
        demand(!stop.stop_requested()&&peer.ready()&&peer.valid_active_route()&&now()<end,mismatch);
        if(binding.sending()){
            demand(peer.send(Lane::Session,binding.emit()),"broker link lost");
            continue;
        }
        const auto batch=peer.drain(1);
        if(batch.empty()){peer.wait(20);continue;}
        const auto& message=batch.front();
        // The unordered health lane can overtake the final reliable ACK.
        // It can never advance a state, create a session or grant permission.
        if(binding.awaiting_ack()&&message.lane==Lane::Health)continue;
        demand(message.lane==Lane::Session,mismatch);
        binding.receive(message.data);
    }
    demand(!stop.stop_requested()&&peer.ready()&&peer.valid_active_route()&&now()<end,mismatch);
}
}
