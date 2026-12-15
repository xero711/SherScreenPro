// Pure fixtures; never initialize Winsock, enumerate adapters or open a socket.
#include "signaling/broker_lan.h"
#include "signaling/wan_sdp.h"
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace sher::net::broker_lan;
namespace wan = sher::net::wan;
using View = std::string_view;
constexpr Endpoint server{0xc0a80102u, hint_port, 53000};
constexpr Endpoint client{0xc0a80103u, 58000, 53001};
unsigned checks{};
void check(bool ok, int line) {
    ++checks;
    if (!ok) {
        std::cerr << "LAN hint fixture failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check(static_cast<bool>(x), __LINE__)

std::string raw(bool host) {
    std::string s = "v=0\r\no=rtc 321 0 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\n"
                    "a=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\na=ice-options:ice2 trickle\r\n"
                    "a=fingerprint:sha-256 ";
    s += host ? "01" : "02";
    for (int i=1; i<32; ++i) s += ":A5";
    s += "\r\nm=application 53000 UDP/DTLS/SCTP webrtc-datachannel\r\n"
         "c=IN IP4 192.168.1.2\r\na=mid:0\r\na=sendrecv\r\n"
         "a=sctp-port:5000\r\na=max-message-size:32768\r\na=setup:";
    s += host ? "actpass" : "active";
    s += "\r\na=ice-ufrag:z12/\r\na=ice-pwd:";
    s += host ? "ABCDEFGHIJKLMNOPQRSTUV" : "abcdefghijklmnopqrstuv";
    s += "\r\na=candidate:1 1 UDP 2114977791 ";
    s += host ? "192.168.1.2 53000" : "192.168.1.3 53001";
    s += " typ host\r\na=candidate:2 1 UDP 1678769663 44.55.66.77 ";
    s += host ? "55000" : "55001";
    s += " typ srflx raddr 0.0.0.0 rport 0\r\na=end-of-candidates\r\n";
    return s;
}
std::string change(std::string s, View from, View to) {
    const auto pos = s.find(from);
    CHECK(pos != View::npos);
    s.replace(pos, from.size(), to);
    return s;
}
const std::string offer = wan::broker_sanitize(raw(true), true);
const std::string answer = wan::broker_sanitize(raw(false), false);

void scope() {
    CHECK(!offer.empty() && !answer.empty());
    CHECK(common_gateway(offer, answer) == 0x2c37424du);
    CHECK(!common_gateway(answer, offer));
    CHECK(!common_gateway(offer, {}));
    CHECK(!common_gateway(raw(true), raw(false)));
    CHECK(!common_gateway(offer, answer + "x"));
    CHECK(!common_gateway(offer, change(answer, "abcdefghijklmnopqrstuv", "ABCDEFGHIJKLMNOPQRSTUV")));
    const auto different = wan::broker_sanitize(change(raw(false), "44.55.66.77", "44.55.66.78"), false);
    CHECK(!different.empty() && !common_gateway(offer, different));
    const auto extra = change(answer, "a=end", "a=candidate:2 1 UDP 1678769662 44.55.66.78 55111 typ host\r\na=end");
    CHECK(wan::description(extra, false) && !common_gateway(offer, extra));
    const auto consistent = change(extra, "44.55.66.78", "44.55.66.77");
    CHECK(wan::description(consistent, false) && common_gateway(offer, consistent) == 0x2c37424du);
    CHECK(local_port(raw(true), server.ip) == server.ice);
    CHECK(local_port(raw(false), client.ip) == client.ice);
    CHECK(!local_port(offer, server.ip));
    CHECK(!local_port(raw(false), 0x2c37424du)); // srflx is not a local endpoint
    CHECK(!local_port(raw(true), client.ip));
    CHECK(!local_port(change(raw(false), "53001 typ host", "443 typ host"), client.ip));
    CHECK(!local_port(change(raw(false), "53001 typ host", "65536 typ host"), client.ip));
    CHECK(!local_port(change(raw(false), "a=end", "a=candidate:3 1 UDP 2114977791 192.168.1.3 53111 typ host\r\na=end"), client.ip));
    for (const auto ip : {0u, 0x7f000001u, 0xa9fe0101u, 0x64400001u, 0xc0a80100u, 0xc0a801ffu, 0x2c37424du}) {
        bool rejected{};
        try { Exchange invalid(true, {ip, hint_port, 53000}, 24, offer, answer); }
        catch (const std::runtime_error&) { rejected = true; }
        CHECK(rejected);
    }
    for (const auto prefix : {0u, 7u, 8u, 31u, 32u, 33u}) {
        bool rejected{};
        try { Exchange invalid(true, server, prefix, offer, answer); }
        catch (const std::runtime_error&) { rejected = true; }
        CHECK(rejected);
    }
}

void reject_mutations(Exchange& recipient, const Packet& packet, Endpoint sender) {
    for (size_t i = 0; i < packet.size(); ++i) {
        auto modified = packet;
        modified[i] ^= 1;
        CHECK(recipient.observe(modified, sender.ip, sender.udp) == Action::Ignore);
        CHECK(recipient.observe(std::span(packet).first(i), sender.ip, sender.udp) == Action::Ignore);
    }
    auto extended = std::vector<uint8_t>(packet.begin(), packet.end());
    extended.push_back(0);
    CHECK(recipient.observe(extended, sender.ip, sender.udp) == Action::Ignore);
    CHECK(recipient.observe(packet, sender.ip + 8, sender.udp) == Action::Ignore);
    CHECK(recipient.observe(packet, sender.ip, sender.udp + 1) == Action::Ignore);
    CHECK(recipient.observe(packet, sender.ip, 80) == Action::Ignore);
    CHECK(recipient.observe(packet, 0xc0a80205u, sender.udp) == Action::Ignore);
    CHECK(recipient.observe(packet, 0x7f000001u, sender.udp) == Action::Ignore);
    CHECK(recipient.observe(packet, 0x2c37424du, sender.udp) == Action::Ignore);
    CHECK(recipient.accepted() == Endpoint{});
}

void handshake() {
    Exchange h(true, server, 24, offer, answer), g(false, client, 24, offer, answer);
    const auto q = g.outgoing();
    CHECK(q == g.outgoing());
    const View payload(reinterpret_cast<const char*>(q.data()), q.size());
    for (const auto secret : {"a=ice-", "ABCDEFGHIJKLMNOPQRSTUV", "abcdefghijklmnopqrstuv", "192.168.1."})
        CHECK(payload.find(secret) == View::npos);
    reject_mutations(h, q, client);
    CHECK(g.observe(q, server.ip, server.udp) == Action::Ignore);
    Exchange newTranscript(true, server, 24, offer, change(answer, "02:A5", "03:A5"));
    CHECK(newTranscript.observe(q, client.ip, client.udp) == Action::Ignore);
    CHECK(h.observe(q, client.ip, client.udp) == Action::Reply);
    CHECK(h.accepted() == Endpoint{});
    const auto r = h.outgoing();
    CHECK(h.observe(q, client.ip, client.udp) == Action::Reply);
    CHECK(h.outgoing() == r);
    // Even a second correctly signed endpoint on this subnet cannot replace the first.
    Exchange alternate(false, {0xc0a80109u, 58002, 53002}, 24, offer, answer);
    CHECK(h.observe(alternate.outgoing(), 0xc0a80109u, 58002) == Action::Ignore);
    CHECK(h.observe(r, client.ip, client.udp) == Action::Ignore);
    reject_mutations(g, r, server);
    Exchange otherGuest(false, client, 24, offer, answer);
    CHECK(otherGuest.observe(r, server.ip, server.udp) == Action::Ignore);
    CHECK(g.observe(r, server.ip, server.udp) == Action::Ack);
    const auto a = g.outgoing();
    reject_mutations(h, a, client);
    Exchange otherHost(true, server, 24, offer, answer);
    CHECK(otherHost.observe(a, client.ip, client.udp) == Action::Ignore);
    CHECK(otherHost.observe(q, client.ip, client.udp) == Action::Reply);
    CHECK(otherHost.observe(a, client.ip, client.udp) == Action::Ignore);
    CHECK(h.observe(a, client.ip, client.udp) == Action::Accept);
    CHECK(h.accepted() == client && g.accepted() == server);
    CHECK(h.observe(a, client.ip, client.udp) == Action::Ignore);
    CHECK(h.observe(q, client.ip, client.udp) == Action::Ignore);
    CHECK(g.observe(r, server.ip, server.udp) == Action::Ignore);
}
} // namespace

int main() {
    scope();
    handshake();
    std::cout << checks << " offline broker LAN hint checks passed\n";
}
