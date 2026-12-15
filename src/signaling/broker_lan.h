#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <stop_token>
#include <string_view>

namespace sher::net {
class Peer;

// Only after both descriptions have passed the built-in HTTPS broker. Optional
// local ICE candidate; never supplies a certificate, identity or permission.
void try_broker_lan(Peer& peer, bool host, std::string_view localSdp,
                    std::string_view offer, std::string_view answer, std::stop_token stop);

namespace broker_lan {
constexpr uint16_t hint_port = 49648;

// Pure scope helpers and datagram state machine, also exercised without sockets.
uint32_t common_gateway(std::string_view offer, std::string_view answer);
uint16_t local_port(std::string_view localSdp, uint32_t address) noexcept;

struct Endpoint {
    uint32_t ip{}; // host order; observed, never supplied by the datagram
    uint16_t udp{}, ice{};
    bool operator==(const Endpoint&) const = default;
};
using Nonce = std::array<uint8_t, 16>;
using Packet = std::array<uint8_t, 40 + 32>;
enum class Action { Ignore, Reply, Ack, Accept };

class Exchange final {
    const bool host_;
    const Endpoint here_;
    const unsigned prefix_;
    Endpoint other_{};
    Nonce own_{}, remote_{};
    std::array<uint8_t, 32> key_{};
    bool done_{};
    Packet make(uint8_t stage, Endpoint remote, const Nonce& otherNonce) const;
public:
    Exchange(bool host, Endpoint here, unsigned prefix, std::string_view offer, std::string_view answer);
    ~Exchange();
    Exchange(const Exchange&) = delete;
    Exchange& operator=(const Exchange&) = delete;
    Packet outgoing() const;
    Action observe(std::span<const uint8_t> bytes, uint32_t sourceIp, uint16_t sourceUdp);
    Endpoint accepted() const noexcept { return done_ ? other_ : Endpoint{}; }
};
} // namespace broker_lan
} // namespace sher::net
