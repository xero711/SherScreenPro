#pragma once
#include "signaling/rendezvous.h"

namespace sher::net::pairing {
// Raw SDP supplied by the broker is not the peer's identity. Bind the chosen
// route and the exact role-ordered, validated DTLS descriptions to a peer
// comparison. The displayed 128 bits are not a credential or encryption key.
enum class Route : uint8_t { Broker, CustomBroker, QuickDirect, QuickRelay };
struct Proof final {
    std::array<uint8_t,32> hash{};
    std::wstring shown;
    Proof(Route mode, std::string_view locator, std::string_view offer, std::string_view answer);
};
// Returns true only after this guest actually received the host's expected
// route choice on the encrypted DTLS connection. Mere ICE readiness is not a
// route decision. Call from a single owner of the selected Peer, before Session.
bool host_selected(Peer&, const Proof&);
void confirm(Peer&, bool host, const Proof&, std::stop_token, const Match&, bool selectionReceived=false);
}
