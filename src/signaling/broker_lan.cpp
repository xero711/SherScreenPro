#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <openssl/crypto.h>
#include "signaling/broker_lan.h"
#include "signaling/wan_sdp.h"
#include "signaling/lan.h"
#include "network/peer.h"

namespace sher::net {
namespace broker_lan {
namespace {
#ifdef SHER_BROKER_LOOPBACK_TEST
constexpr bool fixture = true;
#else
constexpr bool fixture = false;
#endif
constexpr uint32_t loopback = 0x7f000001u;
constexpr uint8_t query = 'Q', response = 'R', ack = 'A';
constexpr size_t header_size = 40;

bool local_scope(uint32_t ip, unsigned prefix) noexcept {
    if (fixture) return ip == loopback && prefix == 8;
    if (prefix < 8 || prefix > 30 || !lan::private_ip(ip) || (ip >> 16) == 0xa9fe) return false;
    const auto mask = ~uint32_t{} << (32 - prefix);
    const auto first = ip & mask, last = first | ~mask;
    return ip != first && ip != last && lan::private_ip(first) && lan::private_ip(last);
}

uint32_t stable_ip(std::string_view sdp) {
    wan::detail::Lines lines(sdp);
    uint32_t ip{};
    while (!lines.empty()) {
        const auto line = lines.next();
        if (line.empty()) return 0;
        if (!line.starts_with("a=candidate:")) continue;
        wan::detail::Candidate c{};
        if (!wan::detail::parse_candidate(line, c, false, false) || (ip && ip != c.address)) return 0;
        ip = c.address;
    }
    return ip;
}

std::string_view password(std::string_view sdp) {
    constexpr std::string_view marker = "\r\na=ice-pwd:";
    const auto pos = sdp.find(marker);
    if (pos == sdp.npos) return {};
    return sdp.substr(pos + marker.size(), 22);
}

void hmac(std::span<const uint8_t> secret, std::span<uint8_t> content, uint8_t* out) {
    // BCrypt's PUCHAR key parameter is input-only.
    demand(BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, const_cast<PUCHAR>(secret.data()),
        static_cast<ULONG>(secret.size()), content.data(), static_cast<ULONG>(content.size()),
        out, 32) >= 0, "LAN hint authentication unavailable");
}

void derive(std::string_view offer, std::string_view answer, uint8_t* out) {
    // Distinct domain from the application confirmation protocol. The two
    // independent ICE passwords are generated afresh by the pinned RTC stack.
    // NUL cannot occur in either canonical description.
    struct Secrets {
        std::array<uint8_t, 44> passwords{};
        std::array<uint8_t, 4200> context{};
        ~Secrets() { SecureZeroMemory(this, sizeof(*this)); }
    } data;
    const auto first = password(offer), second = password(answer);
    demand(first.size() == 22 && second.size() == 22 && first != second, "invalid LAN hint keys");
    std::copy(first.begin(), first.end(), data.passwords.begin());
    std::copy(second.begin(), second.end(), data.passwords.begin() + 22);
    size_t used{};
    for (auto part : {std::string_view("SherScreenPro/v5/lan-hint/key/1"), offer, answer}) {
        demand(used + part.size() + 1 <= data.context.size(), "invalid LAN transcript");
        std::copy(part.begin(), part.end(), data.context.begin() + used);
        used += part.size() + 1;
    }
    hmac(data.passwords, std::span(data.context).first(used), out);
}
} // namespace

uint32_t common_gateway(std::string_view offer, std::string_view answer) {
    if (offer.size() > 2048 || answer.size() > 2048 ||
        !wan::description(offer, true, fixture) || !wan::description(answer, false, fixture)) return 0;
    const auto ip = stable_ip(offer);
    return ip && ip == stable_ip(answer) && password(offer) != password(answer) ? ip : 0;
}

uint16_t local_port(std::string_view localSdp, uint32_t address) noexcept {
    if (!address || localSdp.empty() || localSdp.size() > 35000) return 0;
    wan::detail::Lines lines(localSdp);
    uint32_t port{};
    while (!lines.empty()) {
        const auto line = lines.next();
        if (line.empty()) return 0;
        wan::detail::Candidate c{};
        if (!wan::detail::parse_candidate(line, c, false, true) ||
            c.type != "host" || c.address != address) continue;
        uint32_t value{};
        if (!wan::detail::number(c.port, 1024, 65535, value) || (port && value != port)) return 0;
        port = value;
    }
    return static_cast<uint16_t>(port);
}

Exchange::Exchange(bool host, Endpoint here, unsigned prefix, std::string_view offer, std::string_view answer)
    : host_(host), here_(here), prefix_(prefix), own_(lan::ticket()) {
    demand(common_gateway(offer, answer) && local_scope(here.ip, prefix) && here.ice >= 1024 &&
           here.udp >= 1024 && (host == (here.udp == hint_port)) && here.udp != here.ice,
           "invalid LAN hint scope");
    derive(offer, answer, key_.data());
}
Exchange::~Exchange() { SecureZeroMemory(key_.data(), key_.size()); }

Packet Exchange::make(uint8_t stage, Endpoint remote, const Nonce& otherNonce) const {
    // Only ports, random challenges and a tag travel on the LAN. Both
    // *observed* IP/UDP tuples are implicit MAC inputs, not packet fields.
    const auto guest = host_ ? remote : here_;
    const auto host = stage == query ? Endpoint{} : (host_ ? here_ : remote);
    const auto ice = stage == response ? host.ice : guest.ice;
    Packet result{'S','H','L','H',1,stage,static_cast<uint8_t>(ice >> 8),static_cast<uint8_t>(ice)};
    const auto& guestNonce = host_ ? otherNonce : own_;
    const auto& hostNonce = host_ ? own_ : otherNonce;
    std::copy(guestNonce.begin(), guestNonce.end(), result.begin() + 8);
    if (stage != query) std::copy(hostNonce.begin(), hostNonce.end(), result.begin() + 24);
    std::array<uint8_t, header_size + 16> bytes{};
    std::copy_n(result.begin(), header_size, bytes.begin());
    size_t i = header_size;
    for (const auto& endpoint : {guest, host}) {
        for (const auto shift : {24, 16, 8, 0}) bytes[i++] = static_cast<uint8_t>(endpoint.ip >> shift);
        for (const auto value : {endpoint.udp, endpoint.ice}) {
            bytes[i++] = static_cast<uint8_t>(value >> 8);
            bytes[i++] = static_cast<uint8_t>(value);
        }
    }
    hmac(key_, bytes, result.data() + header_size);
    return result;
}

Packet Exchange::outgoing() const {
    demand(!host_ || (other_.ip && !done_), "LAN response out of order");
    return make(host_ ? response : (done_ ? ack : query), other_, remote_);
}

Action Exchange::observe(std::span<const uint8_t> bytes, uint32_t sourceIp, uint16_t sourceUdp) {
    if (done_ || bytes.size() != Packet{}.size() ||
        !local_scope(sourceIp, prefix_) || !lan::subnet(here_.ip, sourceIp, prefix_) ||
        sourceUdp < 1024 || (host_ == (sourceUdp == hint_port))) return Action::Ignore;
    const auto stage = bytes[5];
    if (host_ ? !(stage == query || (stage == ack && other_.ip)) : stage != response) return Action::Ignore;
    const auto ice = static_cast<uint16_t>((unsigned(bytes[6]) << 8) | bytes[7]);
    const Endpoint endpoint{sourceIp, sourceUdp, ice};
    if (ice < 1024 || ice == sourceUdp || (other_.ip && endpoint != other_)) return Action::Ignore;
    Nonce nonce{};
    std::copy_n(bytes.begin() + (host_ ? 8 : 24), nonce.size(), nonce.begin());
    if (!lan::nonzero(nonce) || (other_.ip && remote_ != nonce)) return Action::Ignore;
    const auto expected = make(stage, endpoint, nonce);
    if (CRYPTO_memcmp(bytes.data(), expected.data(), expected.size()) != 0) return Action::Ignore;
    other_ = endpoint;
    remote_ = nonce;
    if (stage == query) return Action::Reply;
    done_ = true;
    return host_ ? Action::Accept : Action::Ack;
}
} // namespace broker_lan

namespace broker_lan {
namespace {
using namespace std::chrono_literals;

struct Adapter {
    uint32_t ip{};
    unsigned prefix{};
    DWORD index{};
    uint32_t destination() const noexcept { return fixture ? loopback : (ip | (~uint32_t{} >> prefix)); }
};

sockaddr_in address(uint32_t ip, uint16_t port) noexcept {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons(port);
    return a;
}

#ifndef SHER_BROKER_LOOPBACK_TEST
bool route(uint32_t target, MIB_IPFORWARD_ROW2& row, SOCKADDR_INET& source) {
    SOCKADDR_INET dest{};
    dest.Ipv4 = address(target, 0);
    return GetBestRoute2(nullptr, 0, nullptr, &dest, 0, &row, &source) == NO_ERROR &&
           row.InterfaceIndex && source.si_family == AF_INET;
}
#endif

Adapter choose(uint32_t gateway) {
#ifdef SHER_BROKER_LOOPBACK_TEST
    return gateway == loopback ? Adapter{loopback, 8, 0} : Adapter{};
#else
    // Consult the local routing table, never discover across every NIC.
    MIB_IPFORWARD_ROW2 path{};
    SOCKADDR_INET source{};
    if (!route(gateway, path, source)) return {};
    MIB_IF_ROW2 nic{};
    nic.InterfaceIndex = path.InterfaceIndex;
    if (GetIfEntry2(&nic) != NO_ERROR || nic.OperStatus != IfOperStatusUp ||
        !nic.InterfaceAndOperStatusFlags.HardwareInterface ||
        (nic.Type != IF_TYPE_ETHERNET_CSMACD && nic.Type != IF_TYPE_IEEE80211)) return {};
    MIB_UNICASTIPADDRESS_ROW entry{};
    entry.InterfaceIndex = path.InterfaceIndex;
    entry.Address = source;
    if (GetUnicastIpAddressEntry(&entry) != NO_ERROR || entry.DadState != IpDadStatePreferred ||
        entry.SkipAsSource) return {};
    const auto ip = ntohl(source.Ipv4.sin_addr.s_addr);
    if (!local_scope(ip, entry.OnLinkPrefixLength)) return {};
    return {ip, entry.OnLinkPrefixLength, path.InterfaceIndex};
#endif
}

bool on_link(const Adapter& device, uint32_t ip) {
#ifdef SHER_BROKER_LOOPBACK_TEST
    return device.ip == loopback && ip == loopback && !device.index;
#else
    MIB_IPFORWARD_ROW2 path{};
    SOCKADDR_INET source{};
    return route(ip, path, source) && path.InterfaceIndex == device.index &&
           ntohl(source.Ipv4.sin_addr.s_addr) == device.ip &&
           path.NextHop.si_family == AF_INET && path.NextHop.Ipv4.sin_addr.s_addr == INADDR_ANY;
#endif
}

std::string ipv4(uint32_t ip) {
    auto addr = address(ip, 0);
    char text[INET_ADDRSTRLEN]{};
    demand(InetNtopA(AF_INET, &addr.sin_addr, text, sizeof(text)) != nullptr, "LAN hint address");
    return text;
}

struct HintSocket {
    SOCKET handle{socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)};
    ~HintSocket() { if (handle != INVALID_SOCKET) closesocket(handle); }
    HintSocket() = default;
    HintSocket(const HintSocket&) = delete;
    HintSocket& operator=(const HintSocket&) = delete;

    void option(int level, int name, DWORD value) const {
        demand(setsockopt(handle, level, name, reinterpret_cast<const char*>(&value), sizeof(value)) == 0,
               "LAN hint socket policy");
    }
    uint16_t open(const Adapter& device, bool host) const {
        u_long mode = 1;
        demand(handle != INVALID_SOCKET && ioctlsocket(handle, FIONBIO, &mode) == 0, "LAN hint socket");
        option(SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
        option(IPPROTO_IP, IP_TTL, 1);
        if (!fixture) {
            // A directed broadcast receiver on Windows requires INADDR_ANY.
            // Constrain ingress and egress to one interface before binding.
            demand(device.index != 0, "LAN hint interface");
            option(IPPROTO_IP, IP_UNICAST_IF, htonl(device.index));
            option(IPPROTO_IP, IP_IFLIST, 1);
            option(IPPROTO_IP, IP_ADD_IFLIST, device.index);
            if (!host) option(SOL_SOCKET, SO_BROADCAST, 1);
        }
        auto here = address(host && !fixture ? INADDR_ANY : device.ip, host ? hint_port : 0);
        int len = sizeof(here);
        demand(::bind(handle, reinterpret_cast<sockaddr*>(&here), len) == 0 &&
               getsockname(handle, reinterpret_cast<sockaddr*>(&here), &len) == 0 &&
               len == sizeof(here) && here.sin_family == AF_INET, "LAN hint binding");
        return ntohs(here.sin_port);
    }
    bool send(const Packet& packet, uint32_t ip, uint16_t udp) const {
        const auto dest = address(ip, udp);
        const int len = static_cast<int>(packet.size());
        return sendto(handle, reinterpret_cast<const char*>(packet.data()), len, 0,
                      reinterpret_cast<const sockaddr*>(&dest), sizeof(dest)) == len;
    }
};

void run(Peer& peer, bool host, std::string_view localSdp,
         std::string_view offer, std::string_view answer, std::stop_token stop) {
    const auto deadline = now() + (host ? 1100ms : 4200ms);
    const auto finished = [&] {
        return stop.stop_requested() || peer.failed() || now() >= deadline ||
               (peer.ready() && peer.valid_active_route());
    };
    if (finished()) return;
    const auto gateway = common_gateway(offer, answer);
    if (!gateway || wan::broker_sanitize(localSdp, host, fixture) != (host ? offer : answer)) return;
    const auto device = choose(gateway);
    if (!device.ip) return;
    const auto ice = local_port(localSdp, device.ip);
    if (!ice || finished()) return;
    HintSocket socket;
    const Endpoint here{device.ip, socket.open(device, host), ice};
    Exchange exchange(host, here, device.prefix, offer, answer);
    auto next = now();
    unsigned sent{}, receives{};
    while (!finished() && receives < 128) {
        if (!host && sent < 30 && now() >= next) {
            if (!socket.send(exchange.outgoing(), device.destination(), hint_port)) return;
            next = now() + 140ms;
            ++sent;
        }
        WSAPOLLFD poll{socket.handle, POLLRDNORM, 0};
        const auto result = WSAPoll(&poll, 1, 20);
        if (!result) continue;
        if (result < 0 || !(poll.revents & POLLRDNORM) || finished()) return;
        ++receives;
        Packet packet{};
        sockaddr_in source{};
        int len = sizeof(source);
        const int got = recvfrom(socket.handle, reinterpret_cast<char*>(packet.data()), int(packet.size()), 0,
                                 reinterpret_cast<sockaddr*>(&source), &len);
        if (got != int(packet.size()) || len != sizeof(source) || source.sin_family != AF_INET) continue;
        const auto ip = ntohl(source.sin_addr.s_addr);
        const auto udp = ntohs(source.sin_port);
        const auto action = exchange.observe(packet, ip, udp);
        if (action == Action::Ignore || !on_link(device, ip)) continue;
        if (action == Action::Reply) {
            if (sent < 9 && now() >= next) {
                (void)socket.send(exchange.outgoing(), ip, udp);
                ++sent;
                next = now() + 100ms;
            }
            continue;
        }
        if (action == Action::Ack) {
            const auto receipt = exchange.outgoing();
            bool sentAck{};
            for (int i = 0; i < 3 && !finished(); ++i)
                if (socket.send(receipt, ip, udp)) sentAck = true;
            if (!sentAck) return;
        }
        const auto peerEndpoint = exchange.accepted();
        if (peerEndpoint.ip == ip && peerEndpoint.udp == udp && !finished()) {
            // No media is carried here: the original RTC peer must still
            // authenticate the broker fingerprint and pass route checks.
            (void)peer.add_broker_lan(ipv4(device.ip), device.prefix, ice, ipv4(ip), peerEndpoint.ice);
        }
        return;
    }
}
} // namespace
} // namespace broker_lan

void try_broker_lan(Peer& peer, bool host, std::string_view localSdp,
                    std::string_view offer, std::string_view answer, std::stop_token stop) {
    try {
        broker_lan::run(peer, host, localSdp, offer, answer, stop);
    } catch (const std::runtime_error&) {
        // Optional hint unavailable: only the authenticated RTC path remains.
        // Never start unauthenticated discovery or authorize the connection.
    }
}
} // namespace sher::net
