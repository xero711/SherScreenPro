// Offline conformance fixtures for the pinned native stack. Numeric examples are
// string literals only. No networking libraries, live endpoints or real SDP.
#include "signaling/wan_sdp.h"
#include <cstdlib>
#include <iostream>

namespace {
using namespace sher::net::wan;
using View = std::string_view;
unsigned checks{};
void check(bool ok, int line) {
    ++checks;
    if (!ok) {
        std::cerr << "WAN description fixture mismatch at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check(static_cast<bool>(x), __LINE__)

constexpr View fingerprint =
    "01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF:"
    "01:23:45:67:89:AB:CD:EF:01:23:45:67:89:AB:CD:EF";
constexpr View host = "a=candidate:1 1 UDP 2114977791 10.2.3.4 51000 typ host";
constexpr View global = "a=candidate:2 1 UDP 2114977535 23.45.67.89 51111 typ host";
constexpr View mapped = "a=candidate:3 1 UDP 1678769663 44.55.66.77 52222 typ srflx raddr 0.0.0.0 rport 0";
constexpr View learned = "a=candidate:4 1 UDP 1846542079 44.55.66.88 53333 typ prflx";
constexpr View loop = "a=candidate:1 1 UDP 2114977791 127.0.0.1 51000 typ host";
constexpr View end = "a=end-of-candidates\r\n";

std::string sample(bool offer, std::initializer_list<View> candidates) {
    std::string s = "v=0\r\no=rtc 321 0 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\n"
                    "a=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\na=ice-options:ice2 trickle\r\n"
                    "a=fingerprint:sha-256 ";
    s += fingerprint;
    s += "\r\nm=application 51000 UDP/DTLS/SCTP webrtc-datachannel\r\n"
         "c=IN IP4 10.2.3.4\r\na=mid:0\r\na=sendrecv\r\n"
         "a=sctp-port:5000\r\na=max-message-size:32768\r\na=setup:";
    s += offer ? "actpass" : "active";
    s += "\r\na=ice-ufrag:a/+3\r\na=ice-pwd:abcdefghijklmnopqrstuv\r\n";
    for (const auto c : candidates) {
        s += c;
        s += "\r\n";
    }
    s += end;
    return s;
}
std::string change(std::string source, View field, View replacement) {
    const auto where = source.find(field);
    if (where == View::npos) {
        std::cerr << "fixture setup failed\n";
        std::exit(2);
    }
    source.replace(where, field.size(), replacement);
    return source;
}

void scopes() {
    for (const auto bad : {"", "none", "localhost", "127.0.0.2", "127.1", "::1", "::ffff:127.0.0.1",
            "01.2.3.4", "23.045.67.89", "23.45.67.089", "23.45.67.89.", "23..67.89", " 23.45.67.89",
            "23.45.67.89 ", "23.45.67.89/24", "23.45.67.89:443", "23.45.67.256", "23.45.67.-1",
            "0.0.0.0", "0.255.255.255", "10.2.3.4", "100.64.0.0", "100.127.255.255", "127.255.255.255",
            "169.254.2.3", "172.16.0.0", "172.31.255.255", "192.0.0.9", "192.0.2.9", "192.31.196.10",
            "192.52.193.1", "192.88.99.2", "192.168.0.1", "192.175.48.1", "198.18.0.0", "198.19.255.255",
            "198.51.100.10", "203.0.113.20", "224.0.0.1", "239.255.255.255", "240.1.2.3", "255.255.255.255"}) {
        CHECK(!public_ip(bad));
        CHECK(!public_ip(bad, true));
        CHECK(!direct_candidate(change(std::string(global), "23.45.67.89", bad)));
    }
    for (const auto ok : {"23.45.67.89", "100.63.255.254", "100.128.0.1", "172.15.255.254",
                          "172.32.0.1", "198.17.255.254", "198.20.0.1", "223.255.255.254"}) {
        CHECK(public_ip(ok));
        CHECK(!public_ip(ok, true));
    }
    CHECK(!public_ip("127.0.0.1"));
    CHECK(public_ip("127.0.0.1", true));
    CHECK(!public_ip(View("23.45.67.89\0", 12)));
}

void selected_routes() {
    CHECK(direct_candidate(global));
    CHECK(direct_candidate(mapped));
    CHECK(direct_candidate(learned));
    CHECK(!direct_candidate(host));
    CHECK(!direct_candidate(loop));
    CHECK(direct_candidate(loop, true));
    CHECK(!direct_candidate(global, true));
    CHECK(!direct_candidate(mapped, true));
    CHECK(!direct_candidate(learned, true));
    const auto c = std::string(global);
    for (const auto port : {"", "0", "80", "1023", "051111", "65536", "99999999999", "51000x"})
        CHECK(!direct_candidate(change(c, "51111", port)));
    CHECK(direct_candidate(change(c, "51111", "1024")));
    CHECK(direct_candidate(change(c, "51111", "65535")));
    CHECK(!direct_candidate(change(c, " UDP ", " TCP ")));
    CHECK(!direct_candidate(change(c, " 1 UDP ", " 2 UDP ")));
    CHECK(!direct_candidate(change(c, "2114977535", "4294967295")));
    CHECK(!direct_candidate(change(c, "typ host", "typ relay")));
    CHECK(!direct_candidate(c + "\r\n"));
    CHECK(!direct_candidate(c + " generation 0"));
    CHECK(!direct_candidate(change(std::string(mapped), "rport 0", "rport 1234")));
    CHECK(!direct_candidate(change(std::string(mapped), "raddr 0.0.0.0", "raddr 10.2.3.4")));
}

void sanitize_and_validate() {
    for (const bool offer : {true, false}) {
        const auto original = sample(offer, {host, mapped});
        const auto wire = sanitize(original, offer);
        CHECK(!wire.empty());
        CHECK(wire.find("10.2.3.4") == View::npos && wire.find("127.0.0.1") == View::npos);
        CHECK(wire.find("51000") == View::npos && wire.find("trickle") == View::npos);
        CHECK(wire.find("m=application 52222 ") != View::npos);
        CHECK(wire.find("c=IN IP4 44.55.66.77\r\n") != View::npos);
        CHECK(wire.find("o=rtc 321 0 IN IP4 44.55.66.77\r\n") != View::npos);
        CHECK(wire.find(mapped) != View::npos);
        CHECK(sanitize(wire, offer) == wire);
        CHECK(description(wire, offer));
        CHECK(description(wire, offer, false, fingerprint));
        CHECK(!description(wire, offer, false, change(std::string(fingerprint), "01:", "11:")));
        CHECK(!description(wire, !offer));
        CHECK(!description(wire, offer, true));
        CHECK(!description(original, offer));
        CHECK(sanitize(original, !offer).empty());
        CHECK(sanitize(original, offer, true).empty());
        CHECK(sanitize(sample(offer, {host}), offer).empty());
        CHECK(sanitize(sample(offer, {}), offer).empty());
        CHECK(sanitize(sample(offer, {learned}), offer).empty()); // selected pair only
        CHECK(sanitize(sample(offer, {mapped, mapped}), offer).empty());
        CHECK(sanitize(sample(offer, {host, global, mapped}), offer).find(global) != View::npos);
        CHECK(description(sanitize(sample(offer, {global, mapped}), offer), offer));
        const auto redaction = change(original, "raddr 0.0.0.0 rport 0", "raddr 10.2.3.4 rport 51000");
        CHECK(sanitize(redaction, offer) == wire);
        CHECK(!description(change(wire, "raddr 0.0.0.0 rport 0", "raddr 10.2.3.4 rport 51000"), offer));
        const auto fixture = change(sample(offer, {loop}), "10.2.3.4", "127.0.0.1");
        CHECK(sanitize(fixture, offer).empty());
        const auto local = sanitize(fixture, offer, true);
        CHECK(description(local, offer, true));
        CHECK(!description(local, offer));
    }
}
void mixed_adapters() {
    const auto expected = sanitize(sample(true, {mapped}), true);
    CHECK(!expected.empty());
    for (const auto ipv6 : {"fe80::25%17", "2001:db8:0:1:2345:abcd:0:ab", "::", "::1",
                            "2001:db8::42", "::ffff:10.2.3.4", "2001:db8:1:2:3:4:5::"}) {
        const auto six = change(std::string(host), "10.2.3.4", ipv6);
        CHECK(!direct_candidate(six));
        CHECK(!direct_candidate(six, true));
        CHECK(sanitize(sample(true, {six}), true).empty());
        CHECK(sanitize(sample(true, {host, six, mapped}), true) == expected);
        const auto only_v6_host = change(sample(true, {six, mapped}), "c=IN IP4 10.2.3.4",
                                         std::string("c=IN IP6 ") + ipv6);
        CHECK(sanitize(only_v6_host, true) == expected);
        CHECK(!description(change(expected, mapped, six + "\r\n" + std::string(mapped)), true));
        CHECK(!description(change(expected, "c=IN IP4 44.55.66.77",
                                  std::string("c=IN IP6 ") + ipv6), true));
        CHECK(sanitize(sample(true, {change(std::string(mapped), "44.55.66.77", ipv6), mapped}), true) == expected);
    }
    for (const auto bad : {"example.invalid", "fe80::25%ethernet", "fe80::1%0", "fe80::1%9%2",
                           "2001:db8:s:", "1:::2", "1:2:3:4:5:6:7:8:9", "1::2::3", "::12345:6",
                           "::ffff:10.0.0.099", "1:2:3:4:5:6:7:8::", "[::1]", "1:2:3:4"}) {
        const auto six = change(std::string(host), "10.2.3.4", bad);
        CHECK(sanitize(sample(true, {six, mapped}), true).empty());
        CHECK(sanitize(change(sample(true, {mapped}), "c=IN IP4 10.2.3.4",
                              std::string("c=IN IP6 ") + bad), true).empty());
    }
}
void strict_profile() {
    const auto valid = sanitize(sample(true, {host, mapped}), true);
    auto reject = [&](View field, View replacement) {
        CHECK(!description(change(valid, field, replacement), true));
    };
    reject("v=0\r\n", "v=0\n");
    reject("o=rtc 321 ", "o=other 321 ");
    reject("o=rtc 321 ", "o=rtc 4294967296 ");
    reject("o=rtc 321 ", "o=rtc 0321 ");
    reject("o=rtc 321 0 IN IP4 44.55.66.77", "o=rtc 321 0 IN IP4 127.0.0.1");
    reject("a=group:BUNDLE 0", "a=group:BUNDLE 0 1");
    reject("a=ice-options:ice2", "a=ice-options:ice2 trickle");
    reject("a=fingerprint:sha-256 ", "a=fingerprint:sha-1 ");
    reject(fingerprint, "00:01:02");
    reject("01:23:45", "01:23:4Z");
    reject("01:23:45", "01 23 45");
    reject("a=fingerprint:", "a=fingerprint:sha-256 " + std::string(fingerprint) + "\r\na=fingerprint:");
    reject("m=application 52222", "m=application 9");
    reject("m=application 52222", "m=application 52221");
    reject("c=IN IP4 44.55.66.77", "c=IN IP4 44.55.66.78");
    reject("c=IN IP4 44.55.66.77", "c=IN IP4 10.2.3.4");
    reject("a=mid:0", "a=mid:1");
    reject("a=sendrecv", "a=recvonly");
    reject("a=sctp-port:5000", "a=sctp-port:5001");
    reject("a=max-message-size:32768", "a=max-message-size:65536");
    reject("a=setup:actpass", "a=setup:passive");
    reject("a=ice-ufrag:a/+3", "a=ice-ufrag:a/+");
    reject("a=ice-pwd:abcdefghijklmnopqrstuv", "a=ice-pwd:abc");
    reject("a=ice-pwd:a", "a=ice-pwd:-");
    reject("a=ice-pwd:a", "a=ice-pwd: a");
    reject(mapped, host);
    reject(mapped, learned);
    reject(mapped, std::string(mapped) + "\r\n" + std::string(host));
    reject("typ srflx", "typ relay");
    reject("rport 0", "rport 0 generation 0");
    reject(end, "");
    reject(end, "a=end-of-candidates\r\nm=video 9\r\n");
    CHECK(!description({}, true));
    CHECK(!description(valid + valid, true));
    CHECK(!description(valid + std::string(1, '\0'), true));
    CHECK(sanitize(std::string(35001, 'a'), true).empty());
    for (size_t length = 0; length < valid.size(); ++length)
        CHECK(!description(View(valid).substr(0, length), true));
}
void internet_profile() {
    // Global unicast IPv6 (Japanese IPoE / 5G mobile) allowed; ULA/link-local/doc/loopback rejected.
    for (const auto ok : {"2400:2410:df71:6200:8123:25b3:81d2:b077", "2001:4860:4860::8888", "2606:4700:4700::1111"})
        CHECK(global_ipv6(ok));
    for (const auto bad : {"::", "::1", "fe80::1", "fe80::1%18", "fd7a:115c:a1e0::8d38:b20",
                           "fc00::1", "ff02::1", "2001:db8::1", "2001:0::1", "2002:cb00:7101::1",
                           "::ffff:192.168.1.1", "3fff::1"})
        CHECK(!global_ipv6(bad));

    // prflx with libjuice trailing raddr/rport MUST pass selected candidate validation!
    CHECK(internet_selected_candidate("a=candidate:4 1 UDP 1846542079 44.55.66.88 53333 typ prflx"));
    CHECK(internet_selected_candidate("a=candidate:4 1 UDP 1846542079 44.55.66.88 53333 typ prflx raddr 192.168.3.24 rport 53333"));
    CHECK(internet_selected_candidate("a=candidate:5 1 UDP 2116025599 2400:2410:df71:6200::42 52222 typ host"));
    CHECK(internet_selected_candidate("a=candidate:6 1 UDP 16777215 44.55.66.77 49152 typ relay raddr 192.168.1.1 rport 50000", false, true));
    CHECK(!internet_selected_candidate("a=candidate:6 1 UDP 16777215 44.55.66.77 49152 typ relay raddr 192.168.1.1 rport 50000", false, false));
    CHECK(!internet_selected_candidate("a=candidate:1 1 UDP 2114977791 192.168.3.24 51000 typ host", false, false));
    CHECK(internet_selected_candidate("a=candidate:1 1 UDP 2114977791 192.168.3.24 51000 typ host", true, false));

    // Dual-stack IPv4 + IPv6 + TURN relay + private host (for E2E JWE) + duplicate deduplication.
    constexpr View v6_host = "a=candidate:4 1 UDP 2116025599 2400:2410:df71:6200::42 52222 typ host";
    constexpr View ula = "a=candidate:2 1 UDP 2116026111 fd7a:115c:a1e0::8d38:b20 52222 typ host";
    constexpr View relay = "a=candidate:7 1 UDP 16777215 44.55.66.99 54444 typ relay raddr 10.2.3.4 rport 51000";
    const auto raw = sample(true, {ula, host, v6_host, mapped, mapped, relay});
    const auto pub_only = internet_sanitize(raw, true, false, true);
    CHECK(!pub_only.empty());
    CHECK(pub_only.find("10.2.3.4") == View::npos && pub_only.find("fd7a:") == View::npos);
    CHECK(pub_only.find("2400:2410:df71:6200::42") != View::npos);
    CHECK(pub_only.find("44.55.66.77") != View::npos);
    CHECK(pub_only.find("typ relay raddr 0.0.0.0 rport 0") != View::npos);
    CHECK(internet_description(pub_only, true, false, true));
    CHECK(!internet_description(pub_only, true, false, false));

    const auto with_priv = internet_sanitize(raw, true, true, true);
    CHECK(!with_priv.empty() && with_priv.find("10.2.3.4") != View::npos);
    CHECK(internet_description(with_priv, true, true, true));
    CHECK(!internet_description(with_priv, true, false, true));

    // IPv6-only endpoint (no IPv4 STUN at all) must still produce valid canonical IP6 SDP.
    const auto v6_only = internet_sanitize(sample(true, {ula, host, v6_host}), true, false, false);
    CHECK(!v6_only.empty() && v6_only.find("c=IN IP6 2400:2410:df71:6200::42\r\n") != View::npos);
    CHECK(internet_description(v6_only, true, false, false));
}
} // namespace

int main() {
    scopes();
    selected_routes();
    sanitize_and_validate();
    mixed_adapters();
    strict_profile();
    internet_profile();
    std::cout << "WAN SDP: " << checks << " checks passed (synthetic strings only, no network)\n";
}

