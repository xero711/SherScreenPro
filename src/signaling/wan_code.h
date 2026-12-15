#pragma once
#include <cstdint>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// Blocking HTTPS client for the SherScreenPro Cloudflare Workers 4-digit
// rendezvous service. Exchanges sanitized WebRTC SDP offers/answers only.
// No video, audio, input, clipboard, or browser cookies/redirects.
namespace sher::wan_code {

inline constexpr std::size_t max_sdp = 35000;
inline constexpr unsigned default_ttl_ms = 120000;

struct Origin {
    std::string host;
    std::uint16_t port{443};
    bool https{true};
};

enum class Result {
    ok,
    pending,
    cancelled,
    expired,
    not_found,
    rate_limited,
    denied,
    invalid,
    network
};

struct Created {
    std::wstring code;      // 4 ASCII digits allocated by the Worker
    std::string host_token; // 43-char base64url Bearer token
    unsigned ttl_ms{};
};

struct Joined {
    std::string guest_token; // 43-char base64url Bearer token
    std::string offer;       // raw SDP offer to validate with wan::description()
};

[[nodiscard]] bool parse_origin(std::string_view raw, Origin& out,
                                bool allow_loopback_http = false) noexcept;
[[nodiscard]] std::string format_origin(const Origin& origin);

// Resolves configured rendezvous URL in priority order:
// 1. SHER_RENDEZVOUS_URL environment variable
// 2. HKCU\Software\SherScreenPro\UI\RendezvousUrl
// 3. rendezvous.txt next to SherScreenPro.exe
// 4. Compile-time SHER_DEFAULT_RENDEZVOUS_URL
[[nodiscard]] bool configured_origin(Origin& out);
[[nodiscard]] std::wstring effective_url();
[[nodiscard]] std::wstring load_saved_url();
[[nodiscard]] bool save_url(std::wstring_view url);

// Optional TURN/TURNS relay servers (SHER_TURN_URL / Registry TurnUrl / adjacent turn.txt).
// Format: turn:user:pass@host:3478 or turns:user:pass@host:443?transport=tcp (semicolon/newline separated).
[[nodiscard]] bool parse_turn_url(std::string_view raw, std::string& normalized) noexcept;
[[nodiscard]] std::vector<std::string> configured_turn_servers();
[[nodiscard]] std::wstring load_saved_turn();
[[nodiscard]] bool save_turn(std::wstring_view urls);
[[nodiscard]] std::wstring effective_turn();

[[nodiscard]] Result create_room(const Origin& origin, std::string_view offer_sdp,
                                 Created& out, std::stop_token stop = {});
[[nodiscard]] Result poll_answer(const Origin& origin, std::string_view host_token,
                                 std::string& answer_sdp, unsigned remaining_ms,
                                 std::stop_token stop = {});
void close_room(const Origin& origin, std::string_view host_token) noexcept;

[[nodiscard]] Result join_room(const Origin& origin, std::wstring_view code,
                               Joined& out, std::stop_token stop = {});
[[nodiscard]] Result submit_answer(const Origin& origin, std::string_view guest_token,
                                   std::string_view answer_sdp, std::stop_token stop = {});

} // namespace sher::wan_code
