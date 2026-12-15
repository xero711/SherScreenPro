#pragma once
#include "core/common.h"
#include <array>
#include <functional>
#include <vector>
#include <memory>
#include <span>
#include <stop_token>
#include <string_view>
namespace sher::net {
enum class Lane:uint8_t { Session, Position, Input, Ink, Video, Health, Audio, Count };
enum class DrainPolicy:uint8_t { Priority, Fair };
// Process-wide SCTP settings; apply to PeerConnections created afterwards.
// The first Peer applies profile 1 unless this was called before.
//   0 libdatachannel defaults, 1 low latency (see peer.cpp), 3 experiment
void tune_sctp(int profile=1);
constexpr size_t lanes=static_cast<size_t>(Lane::Count);
constexpr size_t message_limit=32768;
struct Message { Lane lane; uint64_t arrived; std::vector<uint8_t> data; };
struct PeerState;
class Peer final {
public:
    // The default broker has no relay. TURN is limited to a configured custom
    // broker. LAN never gathers external candidates.
    enum class Route : uint8_t { Lan, Broker, CustomBroker };
#ifdef SHER_LOOPBACK_BRIDGE_TEST
    // Synthetic shaping fixtures only; never part of the shipping transport.
    struct Attachment {
        virtual ~Attachment()=default;
        virtual bool alive() const noexcept=0;
        virtual uint16_t port() const noexcept=0; // the only accepted remote candidate port
        virtual uint16_t rtc_port() const noexcept=0;
        virtual uint16_t peer_observation() const noexcept=0;
        virtual bool owns_local_pair() const=0;
        virtual void shutdown() noexcept=0;       // idempotent; wakes and joins transport threads
        std::function<void()> broken;              // set by attach_relay(), before start
    };
private:
    std::shared_ptr<Attachment> relay_;
#endif
private:
    std::shared_ptr<PeerState> state_;
    int pc_{-1};
    bool wan_{},custom_broker_{},has_relay_{};
    std::string lan_here_,lan_there_;
    // Set only during v5 setup, before this Peer is handed to the session.
    std::string broker_here_port_,broker_there_port_;
    bool broker_remote_set_{},broker_binding_started_{};
    bool selected_broker_lan(std::string_view local,std::string_view remote)const;
    std::array<int,lanes> channels_=[] { std::array<int,lanes> ids{}; ids.fill(-1); return ids; }();
    void clear() noexcept;
public:
    explicit Peer(const std::string& bind,Route path=Route::Lan);
    ~Peer();
    Peer(const Peer&)=delete;
    Peer& operator=(const Peer&)=delete;
    // budget_ms: stop gathering then and use the candidates found so far
    // (0 = the normal 12 s, 15 s with TURN).
    std::string local(bool offer,std::stop_token stop,unsigned budget_ms=0);
    void remote(bool offer,const std::string& sdp,const std::string& expectedIp);
    void remote_wan(bool offer,const std::string& sdp);
    bool direct_wan() const;
    // Only adds a route hint to the exact same ICE/DTLS connection; the
    // broker description (including its cert fingerprint) is never replaced.
    bool add_broker_lan(std::string here,unsigned prefix,uint16_t herePort,
                        std::string there,uint16_t therePort);
    bool begin_broker_binding(bool host,std::string_view offer,std::string_view answer);
#ifdef SHER_LOOPBACK_BRIDGE_TEST
    // Test peers must be created with the "127.0.0.1" binding.
    void attach_relay(std::shared_ptr<Attachment> link);
    bool relayed() const;
#endif
    void pin_lan(std::string here,std::string there);
    bool valid_active_route() const;
    bool is_wan() const noexcept {
#ifdef SHER_LOOPBACK_BRIDGE_TEST
        if(relay_)return true;
#endif
        return wan_;
    }
    bool video_wan() const noexcept {return is_wan();}
    bool video_relay() const;
    bool has_relay() const noexcept {return has_relay_;}
    bool ready() const;
    bool failed() const;
    bool wait_ready(std::stop_token stop,unsigned ms=25000) const;
    bool send(Lane lane,std::span<const uint8_t> data);
    size_t buffered(Lane lane) const;
    // Wake waiters when this lane's send queue drops below bytes.
    void set_low_threshold(Lane lane,size_t bytes);
    std::vector<Message> drain(size_t limit=384);
    // Reuse a caller-owned batch. Fair mode reserves one slot per pending
    // lane when the limit allows; messages remain FIFO within each lane.
    void drain(std::vector<Message>& out,size_t limit,DrainPolicy policy=DrainPolicy::Priority);
    bool direct(const std::string& localIp,const std::string& peerIp)const;
    std::wstring route() const;
    void wait(unsigned milliseconds) const;
    void notify() const;
};
void cleanup();
}
