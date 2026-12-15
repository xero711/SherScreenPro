#pragma once
#include "network/peer.h"
#include <string_view>

namespace sher::net::pairing {
// This is a channel binding, NOT an authorization or proof of the person's
// identity. The caller must have obtained the peer SDP from the fixed HTTPS
// v5 broker. Fresh nonces prevent reuse even on an otherwise identical link.
class Binding final {
public:
    using Packet=std::array<uint8_t,74>;
    Binding(bool host,std::string_view locator,std::string_view offer,std::string_view answer);
    Binding(const Binding&)=delete;
    Binding& operator=(const Binding&)=delete;
    [[nodiscard]] bool complete()const noexcept;
    [[nodiscard]] bool sending()const noexcept;
    [[nodiscard]] bool awaiting_ack()const noexcept;
    [[nodiscard]] Packet emit();
    void receive(std::span<const uint8_t> bytes);
private:
    enum class Step:uint8_t { Challenge=1, Response, Bound, Ack, Done };
    bool host_;
    Step step_{Step::Challenge};
    std::array<uint8_t,32> hash_{};
    std::array<uint8_t,16> hostNonce_{},guestNonce_{};
    [[nodiscard]] bool sender_host()const noexcept;
    [[nodiscard]] Packet packet()const;
    void advance()noexcept;
};

// Only a still-live, verified DTLS peer created on the approved v5 path is
// eligible. The caller must still wait for explicit local host permission.
void confirm_broker(Peer&,bool host,std::string_view locator,std::string_view offer,
                    std::string_view answer,std::stop_token stop);
}
