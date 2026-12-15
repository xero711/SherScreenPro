#pragma once
#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace sher::wire {
constexpr std::size_t max_payload = 65536;
constexpr unsigned lifetime_seconds = 180;
constexpr bool alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
constexpr bool key_char(char c) { return alnum(c) || c == '-' || c == '_'; }
constexpr bool key(std::string_view s, std::size_t n) {
    return s.size() == n && std::all_of(s.begin(), s.end(), key_char);
}
constexpr bool admin_key(std::string_view s) {
    return s.size() >= 43 && s.size() <= 128 && key(s, s.size());
}
// Hostnames and IPv4 literals. No URI delimiters, escapes, underscores or credentials.
constexpr bool hostname(std::string_view s) {
    if (s.empty() || s.size() > 253 || s.back() == '.') return false;
    while (!s.empty()) {
        const auto dot = s.find('.');
        const auto part = s.substr(0, dot);
        if (part.empty() || part.size() > 63 || part.front() == '-' || part.back() == '-') return false;
        if (!std::all_of(part.begin(), part.end(), [](char c) { return alnum(c) || c == '-'; })) return false;
        if (dot == s.npos) break;
        s.remove_prefix(dot + 1);
    }
    return true;
}
enum class Envelope { invalid, offer, answer };
constexpr int digit(char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    return c == '_' ? 63 : -1;
}
constexpr bool canonical64(std::string_view text) {
    if (text.empty() || text.size() % 4 == 1 || !std::all_of(text.begin(),text.end(),key_char)) return false;
    const auto last = digit(text.back());
    if (text.size() % 4 == 2) return (last & 15) == 0;
    if (text.size() % 4 == 3) return (last & 3) == 0;
    return true;
}
// This validates *framing only*. The service has no JWE key. Only peers can
// authenticate the AEAD tag, offer/answer role and session binding.
inline Envelope inspect(std::string_view s) {
    if (s.size() > max_payload || !s.starts_with("sher1:")) return Envelope::invalid;
    s.remove_prefix(6);
    if (!canonical64(s)) return Envelope::invalid;
    std::string compact;
    compact.reserve(s.size() * 3 / 4);
    unsigned bits = 0, pending = 0;
    for (const char c : s) {
        pending = (pending << 6) | static_cast<unsigned>(digit(c));
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            compact.push_back(static_cast<char>((pending >> bits) & 255u));
        }
    }
    // base64url of {"alg":"dir","enc":"A128GCM","typ":"sher-offer"} or sher-answer.
    constexpr std::string_view offer = "eyJhbGciOiJkaXIiLCJlbmMiOiJBMTI4R0NNIiwidHlwIjoic2hlci1vZmZlciJ9..";
    constexpr std::string_view answer = "eyJhbGciOiJkaXIiLCJlbmMiOiJBMTI4R0NNIiwidHlwIjoic2hlci1hbnN3ZXIifQ..";
    std::string_view data(compact);
    const bool is_offer = data.starts_with(offer);
    if (!is_offer && !data.starts_with(answer)) return Envelope::invalid;
    data.remove_prefix(is_offer ? offer.size() : answer.size());
    if (data.size() < 42 || data[16] != '.' || !canonical64(data.substr(0,16))) return Envelope::invalid;
    data.remove_prefix(17);
    const auto dot = data.find('.');
    if (dot == data.npos || dot > 46667 || data.size() - dot != 23 || !canonical64(data.substr(0,dot)) ||
        !canonical64(data.substr(dot+1))) return Envelope::invalid;
    return is_offer ? Envelope::offer : Envelope::answer;
}
inline bool payload(std::string_view s) { return inspect(s) != Envelope::invalid; }
} // namespace sher::wire
