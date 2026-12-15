#pragma once
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>

// Blocking rendezvous only, to be called on a connection worker. The host
// creates a temporary public signaling address solely on explicit invitation.
// No screen capture, input, desktop data, peer authentication or key transport.
namespace sher::quick_http {
inline constexpr std::size_t max_payload = 65536;
inline constexpr unsigned lifetime_seconds = 120;
inline constexpr unsigned max_submissions = 5;
struct Endpoint {
    std::string host; // single DNS label + ".trycloudflare.com", not a URL
    std::string path; // 32 random base64url characters, transmitted in Bearer header only
};
enum class Result { ok, pending, cancelled, expired, denied, invalid, network, unavailable, busy };

[[nodiscard]] bool valid(const Endpoint&) noexcept;
class Host final {
public:
    Host();
    ~Host();
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    // Use one caller thread per Host. Cancellation via stop_token is thread-safe.
    // start() also verifies the public HTTPS round trip before releasing an invite.
    [[nodiscard]] Result start(std::string_view sealed_offer, Endpoint& out, std::stop_token stop = {});
    // Includes setup time; read on the owner thread when publishing an invite.
    [[nodiscard]] unsigned remaining_ms() const;
    // A successful poll/wait removes that message. The caller must authenticate
    // the answer; on a bad tag call again until the submission budget is spent.
    [[nodiscard]] Result poll(std::string& sealed_answer);
    [[nodiscard]] Result wait(std::string& sealed_answer, std::stop_token stop = {});
    // Waits up to timeout_ms for the next sealed answer or for the single relay
    // WebSocket (GET /v1/link, same Bearer, only after the offer was read).
    // ok: either sealed_answer is filled or linked is true. pending: timeout.
    [[nodiscard]] Result next(std::string& sealed_answer, bool& linked, std::stop_token stop, unsigned timeout_ms);
    // Hands over the upgraded loopback SOCKET (as an integer). The connector and
    // tunnel stay up, beyond the invitation lifetime, until this Host is closed
    // or the start() stop_token fires. Returns ~0 when no link is available.
    [[nodiscard]] std::uintptr_t take_link() noexcept;
    void close() noexcept;
#ifdef SHER_QUICK_HTTP_TESTING
    // Only compiled into an isolated test target. No subprocess, no public route.
    [[nodiscard]] Result start_loopback(std::string_view sealed_offer, Endpoint& out,
         std::uint16_t& port, std::stop_token stop = {}, unsigned ttl_ms = 5000);
#endif
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
[[nodiscard]] Result get_offer(const Endpoint&, std::string& sealed_offer, std::stop_token stop = {});
[[nodiscard]] Result post_answer(const Endpoint&, std::string_view sealed_answer, std::stop_token stop = {});
#ifdef SHER_QUICK_HTTP_TESTING
[[nodiscard]] Result test_exchange(const Endpoint&, std::uint16_t port, bool post, std::string_view payload,
                                     std::string& out, std::stop_token stop = {});
[[nodiscard]] Result test_ready_probe(const Endpoint&, std::uint16_t port, std::string& out,
                                     std::stop_token stop = {});
[[nodiscard]] bool test_parse_hostname(std::string_view line, std::string& value);
#endif
} // namespace sher::quick_http
