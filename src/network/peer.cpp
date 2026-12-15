#include "network/peer.h"
#include "network/peer_batch.h"
#include "signaling/lan.h"
#include "signaling/wan_code.h"
#include "signaling/wan_sdp.h"
#include <rtc/rtc.h>
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <unordered_map>
#include <thread>
#include <deque>
#include <cstring>
namespace sher::net {
using namespace std::chrono_literals;
namespace {
constexpr size_t inbox_lane_limit=1024, inbox_bytes_limit=6*1024*1024;
}
struct PeerState {
    std::mutex lock;
    std::condition_variable wake;
    detail::Inbox inbox;
    std::atomic<bool> gathered{},broken{},poke{};
    size_t queued{};
    // State changes and wake-ups under the lock, so Peer::wait never misses one.
    void signal(std::atomic<bool>& flag){{std::lock_guard g(lock);flag=true;}wake.notify_all();}
    void nudge(){{std::lock_guard g(lock);poke=true;}wake.notify_all();}
    void fail(){signal(broken);}
    void accept(Lane lane,const char* raw,int n) {
        if(n<1||n>int(message_limit)||(lane==Lane::Position&&n>256)||(lane==Lane::Audio&&n>1024)){fail();return;}
        auto i=static_cast<size_t>(lane);
        auto t=micros();
        std::unique_lock guard(lock);
        auto& q=inbox[i];
        // The channel is unordered. Keep a tiny burst so an older arrival
        // cannot replace the newest one before Link checks scoped sequences.
        if(lane==Lane::Position&&q.size()>=4u) {queued-=q.front().data.size();q.pop_front();}
        // Limit real-time audio to 30 ms. Under memory pressure drop it
        // instead of evicting a video slice or blocking control traffic.
        if(lane==Lane::Audio){
            if(q.size()>=6u){queued-=q.front().data.size();q.pop_front();}
            if(queued+size_t(n)>inbox_bytes_limit)return;
        }
        // A busy session thread costs old video, not the session: make room by
        // dropping the oldest video slices (the viewer then asks for a keyframe),
        // whichever lane the new message is for.
        auto& video=inbox[static_cast<size_t>(Lane::Video)];
        while(!video.empty()&&(queued+size_t(n)>inbox_bytes_limit||(lane==Lane::Video&&video.size()>=inbox_lane_limit))){
            queued-=video.front().data.size();video.pop_front();
        }
        if(q.size()>=inbox_lane_limit||queued+size_t(n)>inbox_bytes_limit){guard.unlock();fail();return;}
        const auto* p=reinterpret_cast<const uint8_t*>(raw);
        q.emplace_back(lane,t,std::vector<uint8_t>(p,p+n));queued+=size_t(n);wake.notify_one();
    }
};
namespace {
struct Entry {std::weak_ptr<PeerState> state;Lane lane;};
std::atomic<bool> started{};
std::mutex registry_lock;
std::unordered_map<int,Entry> registry;
void put(int id,const std::shared_ptr<PeerState>& s,Lane lane) {
    std::lock_guard l(registry_lock);registry.emplace(id,Entry{s,lane});
}
void forget(int id){
    std::lock_guard l(registry_lock); registry.erase(id);
}
std::shared_ptr<PeerState> lookup(int id,Lane* lane=nullptr){
    std::lock_guard l(registry_lock);const auto it=registry.find(id);
    if(it==registry.end())return {};
    if(lane)*lane=it->second.lane;
    return it->second.state.lock();
}
void RTC_API state_change(int id,rtcState status,void*) noexcept {
    if(auto s=lookup(id)){
        // Treat RTC_DISCONNECTED as transient on WAN (Wi-Fi/5G hiccups can recover);
        // our session liveness watchdog terminates cleanly if the peer truly stops responding.
        if(status==RTC_FAILED||status==RTC_CLOSED)s->fail();
        else s->nudge();
    }
}
void RTC_API gathering(int id,rtcGatheringState status,void*) noexcept{
    if(auto s=lookup(id)){if(status==RTC_GATHERING_COMPLETE)s->signal(s->gathered);else s->nudge();}
}
void RTC_API receive(int id,const char* ptr,int n,void*) noexcept{
    Lane lane{};if(auto s=lookup(id,&lane)){try{s->accept(lane,ptr,n);}catch(...){s->fail();}}
}
void RTC_API closed(int id,void*) noexcept {if(auto s=lookup(id))s->fail();}
// The video send queue drained below the threshold: wake the session at once
// (the encoder gate opens) instead of at its next timed check.
void RTC_API drained(int id,void*) noexcept {if(auto s=lookup(id))s->nudge();}
void RTC_API uncaught_channel(int id,int channel,void*) noexcept {
    if(auto s=lookup(id))s->fail();
    rtcDeleteDataChannel(channel);
}
void RTC_API unsupported_track(int id,int track,void*) noexcept {
    if(auto s=lookup(id))s->fail();
    rtcDeleteTrack(track);
}
void checked(int rc,const char* what){demand(rc>=0,what);}
constexpr std::array names{"session","cursor","input","ink","h264","health","pcm48"};
static_assert(names.size()==lanes);
std::atomic<bool> sctp_tuned{};
}
void tune_sctp(int profile){
    rtcSctpSettings s{};
    if(profile>=1){
        // A smaller SCTP send buffer keeps queued video in libdatachannel's own
        // queue, where rtcGetBufferedAmount (and so the encoder gate) can see it,
        // instead of hidden inside usrsctp. 256 KiB still allows ~40 Mbit/s at 50 ms.
        s.sendBufferSize=256*1024;
        // A lost click or key with nothing behind it is only recovered by the
        // retransmission timer: keep it short.
        s.minRetransmitTimeoutMs=100;
        s.delayedSackTimeMs=10;
    }
    if(profile>=3)s.congestionControlModule=2; // H-TCP (experiment; worse under loss)
    (void)rtcSetSctpSettings(&s);
    sctp_tuned=true;
}
Peer::Peer(const std::string& bind,Route path)
    :state_(std::make_shared<PeerState>()),wan_(path!=Route::Lan),custom_broker_(path==Route::CustomBroker){
#ifdef SHER_LOOPBACK_BRIDGE_TEST
    demand(!wan_&&bind=="127.0.0.1","fixture must use loopback");
#endif
    static std::once_flag once;
    std::call_once(once,[]{rtcInitLogger(RTC_LOG_NONE,nullptr);if(!sctp_tuned)tune_sctp();started=true;});
    demand(wan_||!bind.empty(),"explicit LAN interface required");
    rtcConfiguration config{};
    config.disableAutoNegotiation=true;
    config.certificateType=RTC_CERTIFICATE_ECDSA;
    config.maxMessageSize=int(message_limit);config.mtu=1200;
#ifdef SHER_BROKER_LOOPBACK_TEST
    demand(!custom_broker_&&(wan_?bind.empty():bind=="127.0.0.1"),"fixture must use loopback");
    config.bindAddress="127.0.0.1"; // No production STUN, relay or local adapter.
#else
    std::vector<std::string> owned_servers;
    std::vector<const char*> server_ptrs;
    if(wan_){
        owned_servers.emplace_back("stun:stun.cloudflare.com:3478");
        owned_servers.emplace_back("stun:stun.l.google.com:19302");
        owned_servers.emplace_back("stun:stun1.l.google.com:19302");
        if(custom_broker_){
            for(auto& turn:wan_code::configured_turn_servers()){
                owned_servers.push_back(std::move(turn));
                has_relay_=true;
            }
        }
        server_ptrs.reserve(owned_servers.size());
        for(const auto& s:owned_servers)server_ptrs.push_back(s.c_str());
        config.iceServers=server_ptrs.data();
        config.iceServersCount=static_cast<int>(server_ptrs.size());
    }
    else config.bindAddress=bind.c_str(); // LAN never uses STUN.
#endif
    config.disableFingerprintVerification=false;
    try{
        pc_=rtcCreatePeerConnection(&config);checked(pc_,"WebRTC creation");
        put(pc_,state_,Lane::Count);
        checked(rtcSetStateChangeCallback(pc_,state_change),"WebRTC status");
        checked(rtcSetGatheringStateChangeCallback(pc_,gathering),"ICE status");
        checked(rtcSetDataChannelCallback(pc_,uncaught_channel),"data channel callback");
        checked(rtcSetTrackCallback(pc_,unsupported_track),"track callback");
        for(uint16_t i=0;i<lanes;++i){
            const Lane lane=static_cast<Lane>(i);
            rtcDataChannelInit init{};
            init.protocol="sher/2";init.negotiated=true;init.manualStream=true;init.stream=i;
            if(lane==Lane::Position||lane==Lane::Health||lane==Lane::Audio) {
                // Health pings are never retransmitted: a late resend would look
                // like a queue to the rate control (10 per second, one may be lost).
                init.reliability.unordered=true;init.reliability.unreliable=true;
                init.reliability.maxRetransmits=0u;
            } else if(lane==Lane::Video) {
                // Keep video ordered so tiny P-frames never overtake and evict multi-slice IDRs.
                // Bounded PR-SCTP retransmits recover normal Wi-Fi/WAN drops without head-of-line stalls.
                init.reliability.unordered=false;init.reliability.unreliable=true;
                init.reliability.maxRetransmits=3u;
            }
            const int dc=channels_[i]=rtcCreateDataChannelEx(pc_,names[i],&init);
            checked(dc,"WebRTC channel creation");put(dc,state_,lane);
            checked(rtcSetMessageCallback(dc,receive),"data channel receive");
            checked(rtcSetClosedCallback(dc,closed),"data channel close");
            if(lane==Lane::Video){
                (void)rtcSetBufferedAmountLowThreshold(dc,24*1024);
                (void)rtcSetBufferedAmountLowCallback(dc,drained);
            }
        }
    }catch(...){clear();throw;}
}
Peer::~Peer(){clear();}
void Peer::clear()noexcept{
#ifdef SHER_LOOPBACK_BRIDGE_TEST
    if(relay_)relay_->shutdown(); // never forward into a closed/reused local RTC port
    relay_.reset();
#endif
    if(pc_>=0)forget(pc_);
    for(int& c:channels_)if(c>=0){forget(c);rtcDeleteDataChannel(c);c=-1;}
    if(pc_>=0){rtcDeletePeerConnection(pc_);pc_=-1;}
}
#ifdef SHER_LOOPBACK_BRIDGE_TEST
void Peer::attach_relay(std::shared_ptr<Attachment> link){
    demand(link&&!relay_&&!wan_&&link->port()>=1024&&link->rtc_port()>=1024&&link->owns_local_pair(),
           "invalid relay attachment");
    std::weak_ptr<PeerState> weak=state_;
    link->broken=[weak]{if(auto s=weak.lock())s->fail();};
    relay_=std::move(link);
}
bool Peer::relayed()const{
    if(!relay_||!relay_->alive()||failed())return false;
    char a[1024]{},b[1024]{};
    if(rtcGetSelectedCandidatePair(pc_,a,sizeof(a),b,sizeof(b))<0)return false;
    // The peer-facing UDP socket must be our exact bridge. libjuice may also
    // report a local prflx observation: authenticate that metadata against the
    // other bridge's signed SDP, but never turn it into a socket destination.
    if(!lan::candidate(b,"127.0.0.1",std::to_string(relay_->port())))return false;
    const std::string_view local(a);
    if(lan::candidate(local,"127.0.0.1",std::to_string(relay_->rtc_port())))return true;
    const auto observed=relay_->peer_observation();
    // Pinned libjuice serializes prflx without an extension suffix (the
    // documented dummy raddr/rport suffix is reserved for srflx and relay).
    return observed>=1024 && local.ends_with(" typ prflx") &&
           lan::candidate(local,"127.0.0.1",std::to_string(observed),true);
}
#endif
void Peer::pin_lan(std::string here,std::string there){
    demand(!is_wan()&&lan_here_.empty()&&lan_there_.empty()&&!here.empty()&&!there.empty()&&
           ready()&&direct(here,there),"invalid initial LAN route");
    lan_here_=std::move(here);lan_there_=std::move(there);
}
bool Peer::valid_active_route() const{
#ifdef SHER_LOOPBACK_BRIDGE_TEST
    if(relay_)return relayed();
#endif
    if(wan_)return direct_wan();
    // Production LAN rendezvous supplies both established endpoints.
    // An unpinned test/early peer is never sufficient for a session grant.
    return !lan_here_.empty()&&!failed()&&direct(lan_here_,lan_there_);
}
std::string Peer::local(bool offer,std::stop_token stop,unsigned budget_ms){
    checked(rtcSetLocalDescription(pc_,offer?"offer":"answer"),"WebRTC local description");
    const auto until=now()+(budget_ms?std::chrono::milliseconds(budget_ms):
                                      std::chrono::milliseconds(has_relay_?15000:12000));
    while(!stop.stop_requested()&&!state_->gathered&&!failed()&&now()<until)wait(30);
    demand(!stop.stop_requested()&&!failed(),"ICE gathering interrupted or timed out");
    std::string s(35001,'\0');
    checked(rtcGetLocalDescription(pc_,s.data(),int(s.size())),"SDP too large");
    s.resize(std::strlen(s.c_str()));
    demand(s.find("a=candidate:")!=s.npos,"ICE gathering interrupted or timed out");
    if(s.find("a=end-of-candidates")==s.npos) s+="a=end-of-candidates\r\n";
    return s;
}
void Peer::remote(bool offer,const std::string& sdp,const std::string& expectedIp){
    demand(lan::description(sdp,expectedIp),"invalid remote ICE route");
    checked(rtcSetRemoteDescription(pc_,sdp.c_str(),offer?"offer":"answer"),"WebRTC remote description");
}
namespace {
#ifdef SHER_BROKER_LOOPBACK_TEST
constexpr bool fixtureBroker=true;
#else
constexpr bool fixtureBroker=false;
#endif

// The RTC library can canonicalize SDP and learn additional ICE candidates.
// Compare the role, DTLS identity and both ICE credentials, not its formatting.
std::string_view single_attribute(std::string_view description,std::string_view attribute)noexcept{
    auto start=description.find(attribute);
    if(start==description.npos)return {};
    start+=attribute.size();
    const auto end=description.find("\r\n",start);
    if(end==description.npos||description.find(attribute,start)!=description.npos)return {};
    return description.substr(start,end-start);
}
struct RtcDescription final {
    std::string value;
    RtcDescription(int pc,bool local):value(35001,'\0'){
        const auto n=local?rtcGetLocalDescription(pc,value.data(),int(value.size())):
                           rtcGetRemoteDescription(pc,value.data(),int(value.size()));
        if(n<=0||size_t(n)>value.size()){
            SecureZeroMemory(value.data(),value.size());value.clear();
        }else value.resize(std::strlen(value.c_str()));
    }
    ~RtcDescription(){if(!value.empty())SecureZeroMemory(value.data(),value.size());}
    RtcDescription(const RtcDescription&)=delete;
    RtcDescription& operator=(const RtcDescription&)=delete;
    bool matches(std::string_view wire)const noexcept{
        for(auto key:{"\r\na=fingerprint:sha-256 ","\r\na=ice-ufrag:","\r\na=ice-pwd:"}){
            const auto actual=single_attribute(value,key);
            if(actual.empty()||actual!=single_attribute(wire,key))return false;
        }
        return true;
    }
    bool has_host(std::string_view ip,std::string_view port)const{
        std::string_view text=value;
        while(!text.empty()){
            const auto cut=text.find("\r\n");
            if(cut==text.npos)break;
            if(lan::candidate(text.substr(0,cut),ip,port))return true;
            text.remove_prefix(cut+2);
        }
        return false;
    }
};
}
void Peer::remote_wan(bool offer,const std::string& sdp){
    // Exactly one peer SDP. Neither a later route hint nor a prior TURN
    // configuration is allowed to replace the expected DTLS identity.
    demand(wan_&&!broker_remote_set_&&(custom_broker_?wan::internet_description(sdp,offer,false,true):
                                 wan::description(sdp,offer,fixtureBroker)),"invalid Internet ICE route");
#ifdef SHER_BROKER_LOOPBACK_TEST
    // Only the loopback-only test binary contains this negative-path control.
    // Simulate a router that cannot loop traffic back via the advertised IP.
    // A data channel can then open only by adding the scoped local ICE hint.
    if(GetEnvironmentVariableW(L"SHER_FIXTURE_NO_HAIRPIN",nullptr,0)){
        auto noRoute=sdp.substr(0,sdp.find("a=candidate:"));
        checked(rtcSetRemoteDescription(pc_,noRoute.c_str(),offer?"offer":"answer"),"fixture remote description");
        SecureZeroMemory(noRoute.data(),noRoute.size());
    }else
#endif
    checked(rtcSetRemoteDescription(pc_,sdp.c_str(),offer?"offer":"answer"),"WebRTC remote description");
    broker_remote_set_=true;
}
bool Peer::add_broker_lan(std::string here,unsigned prefix,uint16_t herePort,
                          std::string there,uint16_t therePort){
    uint32_t self{},other{};
    if(!wan_||custom_broker_||has_relay_||!broker_remote_set_||broker_binding_started_||
       !lan_here_.empty()||failed()||herePort<1024||therePort<1024||
       !wan::detail::ipv4(here,self)||!wan::detail::ipv4(there,other))return false;
    if constexpr(fixtureBroker){
        if(self!=0x7f000001u||other!=self||herePort==therePort)return false;
    }else{
        if(!wan::detail::private_ipv4_addr(self)||!wan::detail::private_ipv4_addr(other)||
           !lan::subnet(self,other,prefix))return false;
    }
    const auto localPort=std::to_string(herePort),remotePort=std::to_string(therePort);
    if(!RtcDescription(pc_,true).has_host(here,localPort))return false;
    // Wire v5 foundations are 1..4. Do not accept an arbitrary candidate
    // string, a hostname, or a peer-supplied third-party destination.
    const auto candidate="a=candidate:5 1 UDP 2114977791 "+there+" "+remotePort+" typ host";
    if(!lan::candidate(candidate,there,remotePort)||rtcAddRemoteCandidate(pc_,candidate.c_str(),"0")<0)return false;
    lan_here_=std::move(here);lan_there_=std::move(there);
    broker_here_port_=localPort;broker_there_port_=remotePort;
    return true;
}
bool Peer::selected_broker_lan(std::string_view local,std::string_view remote)const{
    return !lan_here_.empty()&&!broker_here_port_.empty()&&!broker_there_port_.empty()&&
           lan::candidate(local,lan_here_,broker_here_port_,true)&&
           lan::candidate(remote,lan_there_,broker_there_port_,true);
}
bool Peer::begin_broker_binding(bool host,std::string_view offer,std::string_view answer){
    if(!wan_||custom_broker_||has_relay_||!broker_remote_set_||broker_binding_started_)return false;
    broker_binding_started_=true;
    if(!ready()||!direct_wan()||!wan::description(offer,true,fixtureBroker)||
       !wan::description(answer,false,fixtureBroker))return false;
    char local[16]{},remote[16]{};
    if(rtcGetLocalDescriptionType(pc_,local,sizeof(local))<0||rtcGetRemoteDescriptionType(pc_,remote,sizeof(remote))<0||
       std::string_view(local)!=(host?"offer":"answer")||std::string_view(remote)!=(host?"answer":"offer"))return false;
    // rtcIsOpen on the negotiated channels is only reached after the stack
    // has verified the remote DTLS certificate against this exact SDP pin.
    return RtcDescription(pc_,true).matches(host?offer:answer)&&
           RtcDescription(pc_,false).matches(host?answer:offer);
}
bool Peer::direct_wan()const{
    char a[1024]{},b[1024]{};
    if(!wan_||failed()||rtcGetSelectedCandidatePair(pc_,a,sizeof(a),b,sizeof(b))<0)return false;
    if(custom_broker_)return wan::internet_selected_candidate(b,false,true);
    if(std::string_view(a).find(" typ relay")!=std::string_view::npos)return false;
    if(selected_broker_lan(a,b))return true;
#ifdef SHER_BROKER_LOOPBACK_TEST
    return !GetEnvironmentVariableW(L"SHER_FIXTURE_NO_HAIRPIN",nullptr,0)&&wan::direct_candidate(b,true);
#else
    // The public service never supplies private candidates or enables TURN.
    return wan::internet_selected_candidate(b,false,false);
#endif
}
bool Peer::ready()const{return !failed()&&std::all_of(channels_.begin(),channels_.end(),[](int c){return rtcIsOpen(c);});}
bool Peer::wait_ready(std::stop_token stop,unsigned ms)const{
    auto until=now()+std::chrono::milliseconds(ms);
    while(now()<until&&!stop.stop_requested()&&!failed()){if(ready())return true;wait(10);}return false;
}
bool Peer::failed()const{return state_->broken.load();}
bool Peer::send(Lane lane,std::span<const uint8_t> data){
    if(failed()||data.size()>message_limit||data.empty()||lane>=Lane::Count)return false;
    auto dc=channels_[static_cast<size_t>(lane)];
    if(!rtcIsOpen(dc))return false;
    // Pointer positions and pings are worthless once stale: never queue more
    // than a little of them (they would also read as a false RTT spike).
    const bool lossy=lane==Lane::Position||lane==Lane::Health||lane==Lane::Audio;
    const size_t limit=lane==Lane::Video?3*1024*1024:lossy?16*1024:512*1024;
    const size_t waiting=buffered(lane);
    if(waiting>limit)return false;
    if(lane==Lane::Position&&!detail::position_writable(waiting,data.size()))return false;
    // No retransmission of old samples. At most four 5 ms chunks unsent.
    if(lane==Lane::Audio&&(data.size()>1024||waiting>4096-data.size()))return false;
    int r=rtcSendMessage(dc,reinterpret_cast<const char*>(data.data()),int(data.size()));
    if(r<0){if(!lossy)state_->fail();return false;}
    return true;
}
void Peer::set_low_threshold(Lane lane,size_t bytes){
    if(lane<Lane::Count)(void)rtcSetBufferedAmountLowThreshold(channels_[static_cast<size_t>(lane)],int(std::min<size_t>(bytes,1u<<30)));
}
size_t Peer::buffered(Lane lane)const{
    const int n=rtcGetBufferedAmount(channels_[static_cast<size_t>(lane)]);
    return n<0?SIZE_MAX:size_t(n);
}
std::vector<Message> Peer::drain(size_t limit){
    std::vector<Message> result;
    drain(result,limit);
    return result;
}
void Peer::drain(std::vector<Message>& out,size_t limit,DrainPolicy policy){
    out.clear(); // Free previous payloads before taking the callback's lock.
    limit=std::min(limit,lanes*inbox_lane_limit);
    if(!limit)return;
    // The live session reuses a small vector. Neither allocating storage nor
    // freeing payloads should block incoming SCTP messages under this mutex.
    if(out.capacity()<limit){
        {std::lock_guard guard(state_->lock);if(!state_->queued)return;}
        out.reserve(limit);
    }
    std::lock_guard guard(state_->lock);
    detail::take_batch(state_->inbox,state_->queued,out,limit,policy);
}
bool Peer::direct(const std::string& localIp,const std::string& peerIp)const{
    char a[1024]{},b[1024]{};
    if(rtcGetSelectedCandidatePair(pc_,a,sizeof(a),b,sizeof(b))<0)return false;
    return lan::candidate(a,localIp,{},true)&&lan::candidate(b,peerIp,{},true);
}
bool Peer::video_relay()const{
#ifdef SHER_LOOPBACK_BRIDGE_TEST
    if(relay_)return true;
#endif
    if(!wan_)return false;
    char a[1024]{},b[1024]{};
    return rtcGetSelectedCandidatePair(pc_,a,sizeof(a),b,sizeof(b))>=0&&
        (std::string_view(a).find(" typ relay")!=std::string_view::npos||
         std::string_view(b).find(" typ relay")!=std::string_view::npos);
}
std::wstring Peer::route()const{
#ifdef SHER_LOOPBACK_BRIDGE_TEST
    if(relay_)return L"Internet / TCP relay / DTLS";
#endif
    if(wan_&&!lan_here_.empty()){
        char a[1024]{},b[1024]{};
        if(rtcGetSelectedCandidatePair(pc_,a,sizeof(a),b,sizeof(b))>=0&&selected_broker_lan(a,b))
            return L"LAN / P2P / DTLS";
    }
    if(wan_)return video_relay()?L"Internet / Relay / DTLS":L"Internet / P2P / DTLS";
    return L"LAN / P2P / DTLS";
}
void Peer::wait(unsigned ms)const{
    std::unique_lock l(state_->lock);
    if(!state_->queued&&!state_->broken&&!state_->poke.exchange(false))state_->wake.wait_for(l,std::chrono::milliseconds(ms));
}
void Peer::notify()const{
    // Under the lock: wait() checks poke and starts waiting atomically, so a
    // wake-up between the two can no longer be lost (it cost up to a full wait).
    state_->nudge();
}
void cleanup(){if(started)rtcCleanup();}
}
