#pragma once
#include "network/peer.h"
#ifndef SHER_LOOPBACK_BRIDGE_TEST
#error The synthetic bridge belongs only to the loopback test targets.
#endif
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

// Synthetic bridge used for shape/loss and framing tests only. No Internet
// client, endpoint, credentials or public signaling is part of this fixture.
namespace sher::net::relay {
// First byte of every WebSocket message.
inline constexpr std::uint8_t flush=0x00;          // 1 byte, ignored (reserved keepalive/flush)
inline constexpr std::uint8_t datagram=0x01;
inline constexpr std::uint8_t hello=0x0f; // bounded-control test message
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
    // Diagnostics: last Winsock error and where it happened (0 = none).
    std::atomic<std::uint32_t> error{},where{};
};
// The framing fixture supplies both ends of a loopback socket.
[[nodiscard]] std::unique_ptr<Channel> serve(std::uintptr_t socket);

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
    // Keeps a test-owned resource alive until shutdown.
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
    std::jthread out_,in_;
};
}
