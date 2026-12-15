#pragma once
#include "network/peer.h"
#include "signaling/quick_http.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Encrypted fallback route for networks where UDP cannot reach the peer
// (UDP-blocking Wi-Fi, strict firewalls, symmetric NAT on both sides).
//
// The host's bundled quick tunnel (outbound Cloudflare connector on 7844;
// the guest uses HTTPS/WSS 443) carries exactly one
// WebSocket between the two endpoints of one invitation. Each side's WebRTC
// stack talks only to its own 127.0.0.1 bridge socket; the bridge moves whole
// STUN / DTLS datagrams through the WebSocket. ICE credentials and the DTLS
// fingerprints are sealed with the invitation key, so DTLS stays end-to-end and
// the tunnel only ever sees encrypted records. No arbitrary destination, port or
// address is ever taken from the network: the bridge only talks to sockets this
// process owns on 127.0.0.1.
namespace sher::net::relay {
// First byte of every WebSocket message.
inline constexpr std::uint8_t flush=0x00;          // 1 byte, ignored (reserved keepalive/flush)
inline constexpr std::uint8_t datagram=0x01;
inline constexpr std::uint8_t hello=0x0f;          // guest -> host: 1 byte, 1 if a direct answer was posted
inline constexpr std::uint8_t choose_direct=0x10;  // host -> guest: use the direct UDP route
inline constexpr std::uint8_t choose_relay=0x11;   // host -> guest: sealed loopback offer follows
inline constexpr std::uint8_t relay_answer=0x12;   // guest -> host: sealed loopback answer

// Sealed in place of a direct offer when the host has no usable UDP candidate.
inline constexpr std::string_view relay_only="sher-relay-only";
// Domain separation for sealed loopback descriptions (never a valid direct SDP).
inline constexpr std::string_view sealed_label="sher-relay-1\r\n";
inline constexpr std::size_t max_message=16384;
inline constexpr std::size_t max_datagram=2048;
inline constexpr char loopback[]="127.0.0.1";

// One connected WebSocket carrying binary messages. send() is thread-safe;
// receive() has a single reader; abort() is thread-safe and wakes receive().
class Channel {
public:
    virtual ~Channel()=default;
    virtual bool send(std::span<const std::uint8_t> message)=0;
    virtual bool receive(std::vector<std::uint8_t>& message)=0;
    virtual void abort() noexcept=0;
    // Sends a WebSocket ping control frame where supported (host side).
    virtual bool ping() {return false;}
    // Diagnostics: last Winsock/WinHTTP error and where it happened (0 = none).
    std::atomic<std::uint32_t> error{},where{};
};
// Host side: the upgraded loopback socket from quick_http::Host::take_link().
[[nodiscard]] std::unique_ptr<Channel> serve(std::uintptr_t upgraded_socket);
// Guest side: wss://<invite host>/v1/link with the invitation Bearer. nullptr if refused.
// One aggregate deadline across DNS/connect/upgrade and any safe retry.
[[nodiscard]] std::unique_ptr<Channel> dial(const quick_http::Endpoint& ep,std::stop_token stop,
                                            unsigned budget_ms=10000);
#ifdef SHER_QUICK_HTTP_TESTING
// The fixture build supports only plain WS on its private 127.0.0.1 port.
[[nodiscard]] std::unique_ptr<Channel> dial_loopback(const quick_http::Endpoint& ep,
    std::uint16_t port,std::stop_token stop={},unsigned budget_ms=5000);
#endif
#ifdef SHER_RELAY_PROBE
// Probe build only: the same WinHTTP client over plain ws://127.0.0.1:port.
[[nodiscard]] std::unique_ptr<Channel> dial_plain(std::uint16_t port,const std::string& bearer);
#endif

[[nodiscard]] bool send_control(Channel&,std::uint8_t type,std::string_view body={},
                                std::stop_token stop={},unsigned timeout_ms=5000);
// Waits for one message. Aborts the channel on stop or after timeout_ms.
[[nodiscard]] bool receive_control(Channel&,std::uint8_t& type,std::string& body,
                                   std::stop_token stop,unsigned timeout_ms);

// Loopback descriptions from Peer("127.0.0.1"), validated by lan::description.
[[nodiscard]] std::uint16_t loopback_port(std::string_view sdp);      // throws if invalid
[[nodiscard]] std::string repoint(std::string_view sdp,std::uint16_t port); // throws if ambiguous
// RFC 7983 demultiplexing: only STUN or DTLS-shaped datagrams are forwarded.
[[nodiscard]] bool plausible(std::span<const std::uint8_t> packet) noexcept;

class Bridge final : public Peer::Attachment {
public:
    explicit Bridge(std::unique_ptr<Channel> link); // binds an exclusive 127.0.0.1 UDP socket
    ~Bridge() override;
    Bridge(const Bridge&)=delete;
    Bridge& operator=(const Bridge&)=delete;
    std::uint16_t port() const noexcept override {return port_;}
    bool alive() const noexcept override {return !dead_.load();}
    void shutdown() noexcept override;
    Channel& channel() noexcept {return *link_;}
    const Channel* link_state() const noexcept {return link_.get();} // diagnostics
    // Keeps e.g. the quick tunnel alive for as long as this bridge exists.
    void retain(std::shared_ptr<void> owner) {keep_=std::move(owner);}
    // Restricts the bridge to this process's own WebRTC socket on 127.0.0.1.
    void pin(std::uint16_t rtc_port);
    // An optional, authenticated SDP observation; never used as a destination.
    void expect_peer_observation(std::uint16_t remote_bridge_port);
    bool owns_local_pair() const override;
    std::uint16_t rtc_port() const noexcept override {return rtc_;}
    std::uint16_t peer_observation() const noexcept override {return peer_observation_;}
    // Starts forwarding. Call after the control exchange and attach_relay().
    void start();
    struct Stats {std::atomic<std::uint64_t> sent{},received{},dropped{},bytes_out{},bytes_in{};std::atomic<int> failure{};};
    const Stats& stats() const noexcept {return stats_;}
#ifdef SHER_RELAY_PROBE
    std::string trace() const; // probe build only: per-datagram log
#endif
private:
    void setup();
    void outbound(std::stop_token stop);
    void inbound();
    void fail(int reason) noexcept;
    std::unique_ptr<Channel> link_;
    std::shared_ptr<void> keep_;
    std::uintptr_t udp_;
    std::uintptr_t readable_{}; // WSAEVENT for FD_READ
    std::uint16_t port_{},rtc_{},peer_observation_{};
    bool winsock_{};
    std::atomic<bool> dead_{},started_{};
    std::mutex lifecycle_;
    Stats stats_;
#ifdef SHER_RELAY_PROBE
    void note(char dir,std::span<const std::uint8_t> d);
    mutable std::mutex trace_lock_;
    std::vector<std::string> trace_;
    std::uint64_t born_{};
#endif
    std::jthread out_,in_;
};
}
