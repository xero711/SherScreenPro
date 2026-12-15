#pragma once
// Direct, data-only WebRTC profile for SherScreenPro / libdatachannel 0.25.0
// with libjuice. No socket calls, address resolution, key exchange or defaults
// enabling WAN. Validate authenticated bytes unchanged BEFORE passing to RTC.
#include <array>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>

namespace sher::net::wan {
namespace detail {
using View = std::string_view;

inline bool number(View text, uint32_t low, uint32_t high, uint32_t& out) noexcept {
    if (text.empty() || text.size() > 10 || (text.size() > 1 && text[0] == '0')) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, out);
    return result.ec == std::errc{} && result.ptr == end && out >= low && out <= high;
}

inline bool ipv4(View text, uint32_t& ip) noexcept {
    if (text.size() > 15) return false;
    ip = 0;
    for (unsigned part = 0; part != 4; ++part) {
        const auto dot = text.find('.');
        uint32_t octet{};
        if ((dot == text.npos) != (part == 3) || !number(text.substr(0, dot), 0, 255, octet))
            return false;
        ip = (ip << 8) | octet;
        if (part < 3) text.remove_prefix(dot + 1);
    }
    return true;
}

// Some local adapters also gather IPv6, including scoped link-local literals.
// Parse numeric syntax only so a mixed local description need not fail. These
// addresses are discarded unconditionally; no DNS or system resolver is used.
inline bool local_ipv6(View text) noexcept {
    if (text.empty() || text.size() > 56) return false;
    const auto zone = text.find('%');
    uint32_t number_value{};
    if (zone != View::npos) {
        if (!number(text.substr(zone + 1), 1, UINT32_MAX, number_value)) return false;
        text = text.substr(0, zone);
    }
    unsigned words{};
    const auto count = [&](View part, bool last) noexcept {
        if (part.empty()) return true;
        if (part.front() == ':' || part.back() == ':') return false;
        for (;;) {
            const auto split = part.find(':');
            const auto word = part.substr(0, split);
            if (last && split == View::npos && word.find('.') != View::npos) {
                if (!ipv4(word, number_value)) return false;
                words += 2;
            } else {
                if (word.empty() || word.size() > 4 ||
                    word.find_first_not_of("0123456789ABCDEFabcdef") != View::npos) return false;
                ++words;
            }
            if (words > 8) return false;
            if (split == View::npos) return true;
            part.remove_prefix(split + 1);
        }
    };
    const auto compressed = text.find("::");
    if (compressed == View::npos) return count(text, true) && words == 8;
    return count(text.substr(0, compressed), false) &&
           count(text.substr(compressed + 2), true) && words < 8;
}

inline bool eligible(uint32_t ip, bool fixture) noexcept {
    // The explicit test profile excludes real destinations, not just vice versa.
    if (fixture) return ip == 0x7f000001u;
    // Exclude whole IANA special-use blocks (even anycast exceptions),
    // multicast, reserved space and limited broadcast. This is a scope
    // check, not a claim that a public-looking address is currently routed.
    // https://www.iana.org/assignments/iana-ipv4-special-registry/
    const uint32_t first = ip >> 24;
    if (!first || first == 10 || first == 127 || first >= 224 ||
        (ip & 0xffc00000u) == 0x64400000u || // 100.64/10, including tailnets
        (ip & 0xffff0000u) == 0xa9fe0000u || // 169.254/16
        (ip & 0xfff00000u) == 0xac100000u || // 172.16/12
        (ip & 0xffff0000u) == 0xc0a80000u || // 192.168/16
        (ip & 0xfffe0000u) == 0xc6120000u)   // 198.18/15
        return false;
    switch (ip >> 8) {
    case 0xc00000u: case 0xc00002u: case 0xc01fc4u: case 0xc034c1u:
    case 0xc05863u: case 0xc0af30u: case 0xc63364u: case 0xcb0071u:
        return false;
    default:
        return true;
    }
}

inline bool fingerprint(View value) noexcept {
    if (value.size() != 95) return false;
    for (size_t i = 0; i < value.size(); ++i) {
        if (i % 3 == 2) {
            if (value[i] != ':') return false;
        } else if (View("0123456789ABCDEFabcdef").find(value[i]) == View::npos) return false;
    }
    return true;
}

inline bool credential(View value, size_t length) noexcept {
    // libjuice ice_create_local_description() uses 4 and 22 base64 symbols.
    return value.size() == length &&
           value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") == View::npos;
}

struct Candidate {
    View base, ip, port, type, foundation;
    uint32_t address{};
};

inline bool parse_candidate(View line, Candidate& c, bool selected, bool local) noexcept {
    constexpr View prefix = "a=candidate:";
    if (line.size() > 256 || !line.starts_with(prefix)) return false;
    const auto original = line;
    line.remove_prefix(prefix.size());
    std::array<View, 8> fields{};
    for (size_t i = 0; i != fields.size(); ++i) {
        const auto stop = line.find(' ');
        if (!stop || (i < 7 && stop == View::npos)) return false;
        fields[i] = line.substr(0, stop);
        line.remove_prefix(fields[i].size());
        if (i < 7) line.remove_prefix(1);
    }
    uint32_t n{};
    if (!number(fields[0], 1, UINT32_MAX, n) || fields[1] != "1" || fields[2] != "UDP" ||
        !number(fields[3], 1, 0x7fffffffu, n) ||
        !number(fields[5], 1024, 65535, n) || fields[6] != "typ") return false;
    if (!ipv4(fields[4], c.address)) {
        if (!local || !local_ipv6(fields[4])) return false;
        c.address = 0; // ineligible in both production and fixture profiles
    }
    c.foundation = fields[0];
    c.ip = fields[4];
    c.port = fields[5];
    c.type = fields[7];
    c.base = original.substr(0, original.size() - line.size());
    if (c.type == "host" || (selected && c.type == "prflx")) return line.empty();
    if (c.type != "srflx") return false;
    // Only the redacted RFC 8839 related endpoint may cross the wire.
    // Never let a purported "related" field introduce DNS or another route.
    if (line == " raddr 0.0.0.0 rport 0") return true;
    if (!local || !line.starts_with(" raddr ")) return false;
    line.remove_prefix(7);
    const auto split = line.find(" rport ");
    return split != View::npos &&
           (ipv4(line.substr(0, split), n) || local_ipv6(line.substr(0, split))) &&
           number(line.substr(split + 7), 1, 65535, n);
}

class Lines {
    View left_;
public:
    explicit Lines(View input) noexcept : left_(input) {}
    View next() noexcept {
        const auto pos = left_.find("\r\n");
        if (pos == View::npos || pos < 3 || pos > 512) return {};
        const auto value = left_.substr(0, pos);
        for (const unsigned char c : value) if (c < 32 || c > 126) return {};
        left_.remove_prefix(pos + 2);
        return value;
    }
    View after(View prefix) noexcept {
        const auto value = next();
        return value.starts_with(prefix) ? value.substr(prefix.size()) : View{};
    }
    bool empty() const noexcept { return left_.empty(); }
};

// Parse a single, ordered application section. The strict incoming path never
// rewrites, drops or repairs a peer field. For locally generated SDP only, strip
// private candidates and rebuild all metadata which could name a local address.
inline std::string normalize(View text, bool offer, bool fixture, bool local, View expected) {
    if (text.empty() || text.size() > 35000) return {};
    Lines lines(text);
    if (lines.next() != "v=0") return {};
    const auto origin = lines.after("o=rtc ");
    constexpr View origin_tail = " 0 IN IP4 ";
    const auto at = origin.find(origin_tail);
    uint32_t n{};
    if (at == View::npos || !number(origin.substr(0, at), 0, UINT32_MAX, n)) return {};
    const auto id = origin.substr(0, at);
    const auto origin_ip = origin.substr(at + origin_tail.size());
    if (!ipv4(origin_ip, n) || lines.next() != "s=-" || lines.next() != "t=0 0" ||
        lines.next() != "a=group:BUNDLE 0" || lines.next() != "a=msid-semantic:WMS *") return {};
    const auto options = lines.next();
    if (options != "a=ice-options:ice2" && !(local && options == "a=ice-options:ice2 trickle"))
        return {};
    const auto fp = lines.after("a=fingerprint:sha-256 ");
    if (!fingerprint(fp) || (!expected.empty() && fp != expected)) return {};
    constexpr View media_tail = " UDP/DTLS/SCTP webrtc-datachannel";
    auto port = lines.after("m=application ");
    if (!port.ends_with(media_tail)) return {};
    port.remove_suffix(media_tail.size());
    if (!number(port, 1024, 65535, n) && !(local && port == "9")) return {};
    const auto conn = lines.after("c=IN ");
    if (!((conn.starts_with("IP4 ") && ipv4(conn.substr(4), n)) ||
          (local && conn.starts_with("IP6 ") && local_ipv6(conn.substr(4))))) return {};
    const auto connection = conn.substr(4);
    if (lines.next() != "a=mid:0" || lines.next() != "a=sendrecv" ||
        lines.next() != "a=sctp-port:5000" || lines.next() != "a=max-message-size:32768") return {};
    const auto role = lines.after("a=setup:");
    if (role != (offer ? "actpass" : "active")) return {};
    const auto user = lines.after("a=ice-ufrag:");
    const auto password = lines.after("a=ice-pwd:");
    if (!credential(user, 4) || !credential(password, 22)) return {};

    std::array<Candidate, 4> routes{};
    size_t count = 0, inspected = 0;
    for (;;) {
        const auto line = lines.next();
        if (line == "a=end-of-candidates") break;
        Candidate c{};
        if (++inspected > 32 || !parse_candidate(line, c, false, local)) return {};
        if (!eligible(c.address, fixture)) {
            if (!local) return {};
            continue;
        }
        if (count == routes.size()) return {};
        for (size_t i = 0; i < count; ++i) {
            const auto& prior = routes[i];
            if (prior.foundation == c.foundation || (prior.ip == c.ip && prior.port == c.port)) return {};
        }
        routes[count++] = c;
    }
    if (!lines.empty() || !count) return {};
    const auto& primary = routes.front();
    if (local) {
        // The pinned stack uses a fixed non-routing origin placeholder. Allow
        // our own canonical form, too, so sanitizing twice is idempotent.
        if (origin_ip != "127.0.0.1" && origin_ip != primary.ip) return {};
    } else if (origin_ip != primary.ip || connection != primary.ip || port != primary.port) return {};

    std::string out;
    out.reserve(text.size() + 64);
    out += "v=0\r\no=rtc "; out += id; out += origin_tail; out += primary.ip;
    out += "\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\n";
    out += "a=ice-options:ice2\r\na=fingerprint:sha-256 "; out += fp;
    out += "\r\nm=application "; out += primary.port; out += media_tail;
    out += "\r\nc=IN IP4 "; out += primary.ip;
    out += "\r\na=mid:0\r\na=sendrecv\r\na=sctp-port:5000\r\na=max-message-size:32768\r\na=setup:";
    out += role;
    out += "\r\na=ice-ufrag:"; out += user;
    out += "\r\na=ice-pwd:"; out += password; out += "\r\n";
    for (size_t i = 0; i < count; ++i) {
        out += routes[i].base;
        if (routes[i].type == "srflx") out += " raddr 0.0.0.0 rport 0";
        out += "\r\n";
    }
    out += "a=end-of-candidates\r\n";
    return out;
}
} // namespace detail

[[nodiscard]] inline bool public_ip(std::string_view ip, bool fixture = false) noexcept {
    uint32_t value{};
    return detail::ipv4(ip, value) && detail::eligible(value, fixture);
}

[[nodiscard]] inline bool direct_candidate(std::string_view line, bool fixture = false) noexcept {
    detail::Candidate c{};
    return detail::parse_candidate(line, c, true, false) && detail::eligible(c.address, fixture);
}

// Only call on the output of the local pinned library; protect this returned
// string in the existing invitation protocol. An empty result means abort.
[[nodiscard]] inline std::string sanitize(std::string_view localSdp, bool offer, bool fixture = false) {
    return detail::normalize(localSdp, offer, fixture, true, {});
}

// The authenticated invitation must name this exact SDP and the expected role.
// A syntactically valid SDP is NOT peer authentication. Keep the RTC stack's
// DTLS certificate verification enabled; an optional separate pin is exact.
[[nodiscard]] inline bool description(std::string_view wireSdp, bool offer, bool fixture = false,
                                      std::string_view expectedFingerprint = {}) {
    return !wireSdp.empty() &&
           detail::normalize(wireSdp, offer, fixture, false, expectedFingerprint) == wireSdp;
}

namespace detail {
inline bool parse_ipv6_words(View text, std::array<uint16_t, 8>& out) noexcept {
    out.fill(0);
    if (text.empty() || text.size() > 45 || text.find('%') != View::npos) return false;
    const auto dbl = text.find("::");
    if (dbl != View::npos && text.find("::", dbl + 2) != View::npos) return false;

    auto parse_part = [](View part, std::array<uint16_t, 8>& dst, size_t& count, bool allow_v4) noexcept {
        if (part.empty()) return true;
        if (part.front() == ':' || part.back() == ':') return false;
        for (;;) {
            const auto colon = part.find(':');
            const auto tok = part.substr(0, colon);
            if (allow_v4 && colon == View::npos && tok.find('.') != View::npos) {
                uint32_t v4{};
                if (!ipv4(tok, v4) || count + 2 > 8) return false;
                dst[count++] = static_cast<uint16_t>(v4 >> 16);
                dst[count++] = static_cast<uint16_t>(v4 & 0xffffu);
            } else {
                if (tok.empty() || tok.size() > 4 || count >= 8) return false;
                uint16_t val = 0;
                for (char ch : tok) {
                    val <<= 4;
                    if (ch >= '0' && ch <= '9') val |= static_cast<uint16_t>(ch - '0');
                    else if (ch >= 'a' && ch <= 'f') val |= static_cast<uint16_t>(10 + ch - 'a');
                    else if (ch >= 'A' && ch <= 'F') val |= static_cast<uint16_t>(10 + ch - 'A');
                    else return false;
                }
                dst[count++] = val;
            }
            if (colon == View::npos) return true;
            part.remove_prefix(colon + 1);
        }
    };

    if (dbl == View::npos) {
        size_t count = 0;
        return parse_part(text, out, count, true) && count == 8;
    }
    std::array<uint16_t, 8> head{}, tail{};
    size_t hc = 0, tc = 0;
    if (!parse_part(text.substr(0, dbl), head, hc, false) ||
        !parse_part(text.substr(dbl + 2), tail, tc, true) ||
        hc + tc >= 8) {
        return false;
    }
    for (size_t i = 0; i < hc; ++i) out[i] = head[i];
    for (size_t i = 0; i < tc; ++i) out[8 - tc + i] = tail[i];
    return true;
}

inline bool global_ipv6_addr(View text) noexcept {
    std::array<uint16_t, 8> w{};
    if (!parse_ipv6_words(text, w)) return false;
    // Allow IANA Global Unicast (2000::/3) only, excluding documentation/Teredo/6to4/orchestration.
    if ((w[0] & 0xe000u) != 0x2000u) return false;
    if (w[0] == 0x2002u) return false; // 6to4
    if (w[0] == 0x2001u && (w[1] == 0x0db8u || w[1] == 0x0000u || w[1] == 0x0002u || w[1] == 0x0010u))
        return false;
    if (w[0] == 0x3fffu && w[1] <= 0x0fffu) return false; // RFC 9637 documentation
    return true;
}

inline bool private_ipv4_addr(uint32_t ip) noexcept {
    const uint32_t first = ip >> 24;
    return first == 10u ||
           (ip & 0xfff00000u) == 0xac100000u || // 172.16/12
           (ip & 0xffff0000u) == 0xc0a80000u;   // 192.168/16
}

inline bool internet_credential(View value, size_t min_len, size_t max_len) noexcept {
    return value.size() >= min_len && value.size() <= max_len &&
           value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") == View::npos;
}

struct InternetCandidate {
    View base, ip, port, type, foundation;
    uint32_t ipv4_addr{};
    bool is_ipv6{};
    bool is_private{};
    bool is_relay{};
};

inline bool parse_internet_candidate(View line, InternetCandidate& c, bool selected, bool local,
                                     bool allow_private_host, bool allow_relay) noexcept {
    constexpr View prefix = "a=candidate:";
    if (line.size() > 320 || !line.starts_with(prefix)) return false;
    const auto original = line;
    line.remove_prefix(prefix.size());
    std::array<View, 8> fields{};
    for (size_t i = 0; i != fields.size(); ++i) {
        const auto stop = line.find(' ');
        if (!stop || (i < 7 && stop == View::npos)) return false;
        fields[i] = line.substr(0, stop);
        line.remove_prefix(fields[i].size());
        if (i < 7) line.remove_prefix(1);
    }
    uint32_t n{};
    const bool found_ok = selected
        ? internet_credential(fields[0], 1, 32)
        : number(fields[0], 1, UINT32_MAX, n);
    const bool prio_ok = number(fields[3], 1, selected ? UINT32_MAX : 0x7fffffffu, n);
    const bool port_ok = number(fields[5], selected ? 1u : 1024u, 65535, n);
    if (!found_ok || fields[1] != "1" ||
        (fields[2] != "UDP" && fields[2] != "udp") ||
        !prio_ok || !port_ok || fields[6] != "typ") {
        return false;
    }

    c = {};
    c.foundation = fields[0];
    c.ip = fields[4];
    c.port = fields[5];
    c.type = fields[7];
    c.base = original.substr(0, original.size() - line.size());

    bool addr_ok = false;
    if (ipv4(fields[4], c.ipv4_addr)) {
        if (eligible(c.ipv4_addr, false)) {
            addr_ok = true;
        } else if (private_ipv4_addr(c.ipv4_addr)) {
            c.is_private = true;
            addr_ok = local || (allow_private_host && (c.type == "host" || (selected && c.type == "prflx")));
        } else {
            addr_ok = local; // local SDP may contain loopback/link-local/CGNAT to be filtered out
        }
    } else if (global_ipv6_addr(fields[4])) {
        c.is_ipv6 = true;
        addr_ok = true;
    } else if (local && local_ipv6(fields[4])) {
        c.is_ipv6 = true;
        c.is_private = true; // non-global IPv6 (ULA / link-local), filtered out during sanitize
        addr_ok = true;
    }
    if (!addr_ok) return false;

    auto valid_raddr_tail = [&](View tail, bool require_redacted) noexcept {
        if (!tail.starts_with(" raddr ")) return false;
        tail.remove_prefix(7);
        const auto split = tail.find(" rport ");
        if (split == View::npos) return false;
        const auto ra = tail.substr(0, split);
        const auto rp = tail.substr(split + 7);
        if (require_redacted) {
            return (ra == "0.0.0.0" || ra == "::") && rp == "0";
        }
        uint32_t tmp{};
        return (ipv4(ra, tmp) || local_ipv6(ra)) && number(rp, 0, 65535, tmp);
    };

    auto valid_selected_tail = [](View tail) noexcept {
        if (tail.empty()) return true;
        if (tail.front() != ' ') return false;
        for (const unsigned char ch : tail) {
            if (ch < 32 || ch > 126) return false;
        }
        return true;
    };

    if (c.type == "host") return selected ? valid_selected_tail(line) : line.empty();
    if (selected && c.type == "prflx") {
        return valid_selected_tail(line);
    }
    if (c.type == "srflx") {
        if (selected) return valid_selected_tail(line);
        return valid_raddr_tail(line, !local);
    }
    if (c.type == "relay") {
        c.is_relay = true;
        if (!local && !allow_relay) return false;
        if (selected) return valid_selected_tail(line);
        return valid_raddr_tail(line, !local);
    }
    return false;
}

inline std::string internet_normalize(View text, bool offer, bool local,
                                      bool allow_private_host, bool allow_relay,
                                      View expected_fp) {
    if (text.empty() || text.size() > 35000) return {};
    Lines lines(text);
    if (lines.next() != "v=0") return {};
    const auto origin = lines.after("o=rtc ");
    const auto sp1 = origin.find(" 0 IN ");
    uint32_t n{};
    if (sp1 == View::npos || !number(origin.substr(0, sp1), 0, UINT32_MAX, n)) return {};
    const auto id = origin.substr(0, sp1);
    const auto origin_rest = origin.substr(sp1 + 6);
    if (!((origin_rest.starts_with("IP4 ") && ipv4(origin_rest.substr(4), n)) ||
          (origin_rest.starts_with("IP6 ") && local_ipv6(origin_rest.substr(4))))) {
        return {};
    }
    if (lines.next() != "s=-" || lines.next() != "t=0 0" ||
        lines.next() != "a=group:BUNDLE 0" || lines.next() != "a=msid-semantic:WMS *") return {};
    const auto options = lines.next();
    if (options != "a=ice-options:ice2" && !(local && options == "a=ice-options:ice2 trickle"))
        return {};
    const auto fp = lines.after("a=fingerprint:sha-256 ");
    if (!fingerprint(fp) || (!expected_fp.empty() && fp != expected_fp)) return {};
    constexpr View media_tail = " UDP/DTLS/SCTP webrtc-datachannel";
    auto port = lines.after("m=application ");
    if (!port.ends_with(media_tail)) return {};
    port.remove_suffix(media_tail.size());
    if (!number(port, 1024, 65535, n) && !(local && port == "9")) return {};
    const auto conn = lines.after("c=IN ");
    if (!((conn.starts_with("IP4 ") && ipv4(conn.substr(4), n)) ||
          (conn.starts_with("IP6 ") && local_ipv6(conn.substr(4))))) return {};
    if (lines.next() != "a=mid:0" || lines.next() != "a=sendrecv" ||
        lines.next() != "a=sctp-port:5000" || lines.next() != "a=max-message-size:32768") return {};
    const auto role = lines.after("a=setup:");
    if (role != (offer ? "actpass" : "active")) return {};
    const auto user = lines.after("a=ice-ufrag:");
    const auto password = lines.after("a=ice-pwd:");
    if (!internet_credential(user, 4, 64) || !internet_credential(password, 22, 256)) return {};

    constexpr size_t kMaxRoutes = 12;
    std::array<InternetCandidate, kMaxRoutes> public_routes{};
    std::array<InternetCandidate, 2> private_routes{};
    size_t pub_count = 0, priv_count = 0, inspected = 0;
    const size_t inspect_limit = local ? 128u : 32u;

    for (;;) {
        const auto line = lines.next();
        if (line == "a=end-of-candidates") break;
        if (line.empty()) return {};
        InternetCandidate c{};
        if (++inspected > inspect_limit ||
            !parse_internet_candidate(line, c, false, local, allow_private_host, allow_relay)) {
            if (local) continue; // Ignore exotic/unsupported local candidate extensions safely
            return {};
        }
        const bool is_public_v4 = !c.is_ipv6 && eligible(c.ipv4_addr, false);
        const bool is_public_v6 = c.is_ipv6 && !c.is_private && global_ipv6_addr(c.ip);
        const bool is_allowed_relay = !c.is_relay || allow_relay;

        if ((is_public_v4 || is_public_v6) && is_allowed_relay) {
            bool dup = false;
            for (size_t i = 0; i < pub_count; ++i) {
                if (public_routes[i].ip == c.ip && public_routes[i].port == c.port &&
                    public_routes[i].type == c.type) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                if (local) continue;
                return {};
            }
            if (pub_count < kMaxRoutes) {
                public_routes[pub_count++] = c;
            } else if (!local) {
                return {};
            }
        } else if (allow_private_host && !c.is_ipv6 && c.is_private && c.type == "host") {
            bool dup = false;
            for (size_t i = 0; i < priv_count; ++i) {
                if (private_routes[i].ip == c.ip && private_routes[i].port == c.port) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                if (local) continue;
                return {};
            }
            if (priv_count < private_routes.size()) {
                private_routes[priv_count++] = c;
            } else if (!local) {
                return {};
            }
        } else {
            if (!local) return {};
        }
    }

    if (!lines.empty() || (!pub_count && !priv_count)) return {};
    // Build final ordered candidate list: public IPv4 -> global IPv6 -> relay -> optional private host.
    std::array<InternetCandidate, kMaxRoutes + 2> ordered{};
    size_t total = 0;
    auto push_if = [&](auto pred) {
        for (size_t i = 0; i < pub_count; ++i) {
            if (pred(public_routes[i]) && total < kMaxRoutes) ordered[total++] = public_routes[i];
        }
    };
    push_if([](const InternetCandidate& x) { return !x.is_ipv6 && !x.is_relay; });
    push_if([](const InternetCandidate& x) { return x.is_ipv6 && !x.is_relay; });
    push_if([](const InternetCandidate& x) { return x.is_relay; });
    for (size_t i = 0; i < priv_count && total < ordered.size(); ++i) ordered[total++] = private_routes[i];
    if (!total) return {};

    const auto& primary = ordered.front();
    const View fam = primary.is_ipv6 ? "IP6 " : "IP4 ";
    if (!local) {
        if (port != primary.port) return {};
        if (conn != std::string(fam) + std::string(primary.ip)) return {};
        if (origin_rest != std::string(fam) + std::string(primary.ip)) return {};
    }

    std::string out;
    out.reserve(text.size() + 128);
    out += "v=0\r\no=rtc "; out += id; out += " 0 IN "; out += fam; out += primary.ip;
    out += "\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\n";
    out += "a=ice-options:ice2\r\na=fingerprint:sha-256 "; out += fp;
    out += "\r\nm=application "; out += primary.port; out += media_tail;
    out += "\r\nc=IN "; out += fam; out += primary.ip;
    out += "\r\na=mid:0\r\na=sendrecv\r\na=sctp-port:5000\r\na=max-message-size:32768\r\na=setup:";
    out += role;
    out += "\r\na=ice-ufrag:"; out += user;
    out += "\r\na=ice-pwd:"; out += password; out += "\r\n";
    for (size_t i = 0; i < total; ++i) {
        out += ordered[i].base;
        if (ordered[i].type == "srflx" || ordered[i].type == "relay") {
            out += ordered[i].is_ipv6 ? " raddr :: rport 0" : " raddr 0.0.0.0 rport 0";
        }
        out += "\r\n";
    }
    out += "a=end-of-candidates\r\n";
    return out;
}
} // namespace detail

[[nodiscard]] inline bool global_ipv6(std::string_view ip) noexcept {
    return detail::global_ipv6_addr(ip);
}

[[nodiscard]] inline std::string internet_sanitize(std::string_view localSdp, bool offer,
                                                   bool allow_private_host = false,
                                                   bool allow_relay = false) {
    return detail::internet_normalize(localSdp, offer, true, allow_private_host, allow_relay, {});
}

[[nodiscard]] inline bool internet_description(std::string_view wireSdp, bool offer,
                                               bool allow_private_host = false,
                                               bool allow_relay = false,
                                               std::string_view expectedFingerprint = {}) {
    return !wireSdp.empty() &&
           detail::internet_normalize(wireSdp, offer, false, allow_private_host, allow_relay, expectedFingerprint) == wireSdp;
}

[[nodiscard]] inline bool internet_selected_candidate(std::string_view line,
                                                      bool allow_private_host = false,
                                                      bool allow_relay = false) noexcept {
    detail::InternetCandidate c{};
    if (!detail::parse_internet_candidate(line, c, true, false, allow_private_host, allow_relay))
        return false;
    if (c.is_relay) return allow_relay && ((!c.is_ipv6 && detail::eligible(c.ipv4_addr, false)) ||
                                           (c.is_ipv6 && detail::global_ipv6_addr(c.ip)));
    if (c.is_ipv6) return detail::global_ipv6_addr(c.ip);
    if (detail::eligible(c.ipv4_addr, false)) return true;
    return allow_private_host && c.is_private && (c.type == "host" || c.type == "prflx");
}

// Deduplicating IPv4-only canonical sanitizer for the v5 broker (/v5/create, /v5/answer).
// Inspects up to 128 local candidates (multi-NIC / Docker / WSL / IPv6 / multi-STUN safe),
// deduplicates identical IPv4 endpoints, assigns unique foundations 1..4, and emits the exact
// wire format accepted by broker/src/sdp.mjs (verified by wan::description()).
[[nodiscard]] inline std::string broker_sanitize(std::string_view text, bool offer, bool fixture = false) {
    using detail::View;
    if (text.empty() || text.size() > 35000) return {};
    detail::Lines lines(text);
    if (lines.next() != "v=0") return {};
    const auto origin = lines.after("o=rtc ");
    const auto sp1 = origin.find(" 0 IN ");
    uint32_t n{};
    if (sp1 == View::npos || !detail::number(origin.substr(0, sp1), 0, UINT32_MAX, n)) return {};
    const auto id = origin.substr(0, sp1);
    if (lines.next() != "s=-" || lines.next() != "t=0 0" ||
        lines.next() != "a=group:BUNDLE 0" || lines.next() != "a=msid-semantic:WMS *") return {};
    const auto options = lines.next();
    if (options != "a=ice-options:ice2" && options != "a=ice-options:ice2 trickle") return {};
    const auto fp = lines.after("a=fingerprint:sha-256 ");
    if (!detail::fingerprint(fp)) return {};
    constexpr View media_tail = " UDP/DTLS/SCTP webrtc-datachannel";
    auto port = lines.after("m=application ");
    if (!port.ends_with(media_tail)) return {};
    port.remove_suffix(media_tail.size());
    if (!detail::number(port, 1024, 65535, n) && port != "9") return {};
    const auto conn = lines.after("c=IN ");
    if (!(conn.starts_with("IP4 ") || conn.starts_with("IP6 "))) return {};
    if (lines.next() != "a=mid:0" || lines.next() != "a=sendrecv" ||
        lines.next() != "a=sctp-port:5000" || lines.next() != "a=max-message-size:32768") return {};
    const auto role = lines.after("a=setup:");
    if (role != (offer ? "actpass" : "active")) return {};
    const auto user = lines.after("a=ice-ufrag:");
    const auto password = lines.after("a=ice-pwd:");
    if (!detail::credential(user, 4) || !detail::credential(password, 22)) return {};

    struct Route {
        std::string prio, ip, port, type;
    };
    std::array<Route, 4> routes{};
    size_t count = 0, inspected = 0;
    for (;;) {
        const auto line = lines.next();
        if (line == "a=end-of-candidates") break;
        if (line.empty() || ++inspected > 128) return {};
        constexpr View prefix = "a=candidate:";
        if (!line.starts_with(prefix) || line.size() > 320) continue;
        View rest = line.substr(prefix.size());
        std::array<View, 8> f{};
        bool ok = true;
        for (size_t i = 0; i < 8; ++i) {
            const auto sp = rest.find(' ');
            if (!sp || (i < 7 && sp == View::npos)) { ok = false; break; }
            f[i] = rest.substr(0, sp);
            rest.remove_prefix(f[i].size());
            if (i < 7) rest.remove_prefix(1);
        }
        uint32_t addr{};
        if (!ok || f[1] != "1" || (f[2] != "UDP" && f[2] != "udp") ||
            !detail::number(f[3], 1, 0x7fffffffu, n) ||
            !detail::ipv4(f[4], addr) || !detail::eligible(addr, fixture) ||
            !detail::number(f[5], 1024, 65535, n) || f[6] != "typ" ||
            (f[7] != "host" && f[7] != "srflx")) {
            continue;
        }
        bool dup = false;
        for (size_t i = 0; i < count; ++i) {
            if (routes[i].ip == f[4] && routes[i].port == f[5]) { dup = true; break; }
        }
        if (dup || count >= routes.size()) continue;
        routes[count++] = {std::string(f[3]), std::string(f[4]), std::string(f[5]), std::string(f[7])};
    }
    if (!lines.empty() || !count) return {};

    const auto& primary = routes.front();
    std::string out;
    out.reserve(text.size() + 64);
    out += "v=0\r\no=rtc "; out += id; out += " 0 IN IP4 "; out += primary.ip;
    out += "\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\n";
    out += "a=ice-options:ice2\r\na=fingerprint:sha-256 "; out += fp;
    out += "\r\nm=application "; out += primary.port; out += media_tail;
    out += "\r\nc=IN IP4 "; out += primary.ip;
    out += "\r\na=mid:0\r\na=sendrecv\r\na=sctp-port:5000\r\na=max-message-size:32768\r\na=setup:";
    out += role;
    out += "\r\na=ice-ufrag:"; out += user;
    out += "\r\na=ice-pwd:"; out += password; out += "\r\n";
    for (size_t i = 0; i < count; ++i) {
        out += "a=candidate:";
        out += std::to_string(i + 1);
        out += " 1 UDP ";
        out += routes[i].prio;
        out += ' ';
        out += routes[i].ip;
        out += ' ';
        out += routes[i].port;
        out += " typ ";
        out += routes[i].type;
        if (routes[i].type == "srflx") out += " raddr 0.0.0.0 rport 0";
        out += "\r\n";
    }
    out += "a=end-of-candidates\r\n";
    return description(out, offer, fixture) ? out : std::string{};
}
} // namespace sher::net::wan
