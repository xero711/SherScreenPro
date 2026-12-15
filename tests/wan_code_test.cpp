#ifndef SHER_WAN_CODE_TESTING
#error Build this standalone test target with SHER_WAN_CODE_TESTING on both translation units.
#endif
#include "signaling/wan_code.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "ws2_32.lib")

namespace {
using namespace std::chrono_literals;
using namespace sher::wan_code;

unsigned checks{};
void require(bool ok, int line) {
    ++checks;
    if (!ok) throw std::runtime_error("wan_code check failed at line " + std::to_string(line));
}
#define CHECK(x) require((x), __LINE__)

const std::string SAMPLE_OFFER =
    "v=0\r\n"
    "o=rtc 1 0 IN IP4 203.0.113.10\r\n"
    "s=-\r\nt=0 0\r\n"
    "a=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\na=ice-options:ice2\r\n"
    "a=fingerprint:sha-256 00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:"
    "00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF\r\n"
    "m=application 50000 UDP/DTLS/SCTP webrtc-datachannel\r\n"
    "c=IN IP4 203.0.113.10\r\n"
    "a=mid:0\r\na=sendrecv\r\na=sctp-port:5000\r\na=max-message-size:32768\r\n"
    "a=setup:actpass\r\na=ice-ufrag:ABCD\r\na=ice-pwd:ABCDEFGHIJKLMNOPQRSTUV\r\n"
    "a=candidate:1 1 UDP 2130706431 203.0.113.10 50000 typ srflx raddr 0.0.0.0 rport 0\r\n"
    "a=end-of-candidates\r\n";

const std::string SAMPLE_ANSWER =
    "v=0\r\n"
    "o=rtc 2 0 IN IP4 198.51.100.20\r\n"
    "s=-\r\nt=0 0\r\n"
    "a=group:BUNDLE 0\r\na=msid-semantic:WMS *\r\na=ice-options:ice2\r\n"
    "a=fingerprint:sha-256 AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99:"
    "AA:BB:CC:DD:EE:FF:00:11:22:33:44:55:66:77:88:99\r\n"
    "m=application 50001 UDP/DTLS/SCTP webrtc-datachannel\r\n"
    "c=IN IP4 198.51.100.20\r\n"
    "a=mid:0\r\na=sendrecv\r\na=sctp-port:5000\r\na=max-message-size:32768\r\n"
    "a=setup:active\r\na=ice-ufrag:WXYZ\r\na=ice-pwd:WXYZABCDEFGHIJKLMNOPQR\r\n"
    "a=candidate:1 1 UDP 2130706431 198.51.100.20 50001 typ srflx raddr 0.0.0.0 rport 0\r\n"
    "a=end-of-candidates\r\n";

void origin_checks() {
    Origin o;
    CHECK(parse_origin("https://sherscreen-rendezvous.example.workers.dev", o));
    CHECK(o.https && o.host == "sherscreen-rendezvous.example.workers.dev" && o.port == 443);
    CHECK(format_origin(o) == "https://sherscreen-rendezvous.example.workers.dev");
    CHECK(parse_origin("https://Signal.Example.ORG:8443/", o));
    CHECK(o.host == "signal.example.org" && o.port == 8443);
    CHECK(format_origin(o) == "https://signal.example.org:8443");

    for (auto bad : std::array<std::string_view, 14>{
             "", "http://example.com", "https://localhost", "https://127.0.0.1",
             "https://192.168.1.1:8443", "https://example.com/path", "https://example.com?a=1",
             "https://example.com#frag", "https://user@example.com", "https://-bad.example.com",
             "https://example.com:0", "https://example.com:70000", "https://example.com:0443",
             "ftp://example.com"}) {
        CHECK(!parse_origin(bad, o, false));
    }
    CHECK(!parse_origin("http://127.0.0.1:8080", o, false));
    CHECK(parse_origin("http://127.0.0.1:8080", o, true));
    CHECK(!o.https && o.host == "127.0.0.1" && o.port == 8080);
    CHECK(!parse_origin("http://example.com:8080", o, true));

    // TURN / TURNS URL validation
    std::string tn;
    CHECK(parse_turn_url("turn:alice:secret@turn.example.com:3478", tn));
    CHECK(tn == "turn:alice:secret@turn.example.com:3478");
    CHECK(parse_turn_url("TURNS:u:p@Relay.Example.NET:443?transport=tcp", tn));
    CHECK(tn == "turns:u:p@relay.example.net:443?transport=tcp");
    for (auto bad_turn : std::array<std::string_view, 7>{
             "", "stun:stun.example.com:3478", "http://turn.example.com",
             "turn:u:p@127.0.0.1:3478", "turn:u:p@turn.example.com:0",
             "turn:u:p@turn.example.com:3478?transport=http", "turn:u:p@localhost:3478"}) {
        CHECK(!parse_turn_url(bad_turn, tn));
    }
}

struct MiniWorker {
    SOCKET listener{INVALID_SOCKET};
    std::uint16_t port{};
    std::mutex mu;
    std::condition_variable cv;
    std::string code = "4821";
    std::string host_token = "HHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHHH";
    std::string guest_token = "GGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGGG";
    std::string offer, answer;
    bool active{}, joined{}, closed{}, force_429{};
    unsigned poll_count{};
    unsigned throttle_polls{};
    std::jthread thread;
    std::vector<std::jthread> workers;

    MiniWorker() {
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        CHECK(listener != INVALID_SOCKET);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        int len = sizeof(addr);
        CHECK(getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port = ntohs(addr.sin_port);
        CHECK(listen(listener, 8) == 0);
        thread = std::jthread([this](std::stop_token st) { run(st); });
    }
    ~MiniWorker() {
        {
            std::lock_guard lk(mu);
            closed = true;
        }
        cv.notify_all();
        thread.request_stop();
        if (listener != INVALID_SOCKET) {
            closesocket(listener);
            listener = INVALID_SOCKET;
        }
        if (thread.joinable()) thread.join();
        workers.clear();
    }

    static bool send_all(SOCKET s, std::string_view data) {
        while (!data.empty()) {
            const int n = send(s, data.data(), static_cast<int>(data.size()), 0);
            if (n <= 0) return false;
            data.remove_prefix(static_cast<std::size_t>(n));
        }
        return true;
    }

    void handle_client(SOCKET client) {
        DWORD to = 4000;
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&to), sizeof(to));
        std::string req;
        std::array<char, 4096> buf{};
        std::size_t hdr_end = req.npos;
        std::size_t content_len = 0;
        for (;;) {
            const int n = recv(client, buf.data(), static_cast<int>(buf.size()), 0);
            if (n <= 0) { closesocket(client); return; }
            req.append(buf.data(), static_cast<std::size_t>(n));
            if (hdr_end == req.npos) {
                const auto pos = req.find("\r\n\r\n");
                if (pos != req.npos) {
                    hdr_end = pos + 4;
                    const auto cl = req.find("Content-Length:");
                    if (cl != req.npos && cl < hdr_end) {
                        content_len = std::stoull(req.substr(cl + 15));
                    }
                }
            }
            if (hdr_end != req.npos && req.size() >= hdr_end + content_len) break;
        }
        const auto line_end = req.find("\r\n");
        const std::string_view first(req.data(), line_end);
        const std::string_view headers(req.data(), hdr_end);
        const std::string body = req.substr(hdr_end, content_len);

        auto respond = [&](int status, std::string_view payload = {}) {
            std::string wire = "HTTP/1.1 " + std::to_string(status) +
                               (status == 200 ? " OK\r\n" : (status == 204 ? " No Content\r\n" : " Err\r\n"));
            wire += "Connection: close\r\n";
            if (status != 204) {
                wire += "Content-Type: application/octet-stream\r\nContent-Length: " +
                        std::to_string(payload.size()) + "\r\n";
            }
            wire += "\r\n";
            wire.append(payload);
            (void)send_all(client, wire);
            shutdown(client, SD_SEND);
            closesocket(client);
        };

        std::unique_lock lk(mu);
        if (force_429) { respond(429); return; }
        if (first == "POST /v1/code/create HTTP/1.1") {
            offer = body;
            answer.clear();
            active = true;
            joined = false;
            closed = false;
            respond(200, code + "\n" + host_token + "\n120000\n");
            return;
        }
        if (first == "POST /v1/code/join HTTP/1.1") {
            if (!active || joined || body != code) { respond(404); return; }
            joined = true;
            respond(200, guest_token + "\n" + offer);
            return;
        }
        if (first == "POST /v1/code/answer HTTP/1.1") {
            if (headers.find("Authorization: Bearer " + guest_token + "\r\n") == headers.npos) {
                respond(403); return;
            }
            if (!active || !joined) { respond(410); return; }
            answer = body;
            cv.notify_all();
            respond(204);
            return;
        }
        if (first == "POST /v1/code/poll HTTP/1.1") {
            if (headers.find("Authorization: Bearer " + host_token + "\r\n") == headers.npos) {
                respond(403); return;
            }
            if (!active || closed) { respond(410); return; }
            ++poll_count;
            if (throttle_polls) { --throttle_polls; respond(429); return; }
            if (answer.empty()) {
                cv.wait_for(lk, 120ms, [&] { return !answer.empty() || closed || !active; });
            }
            if (!active || closed) { respond(410); return; }
            if (answer.empty()) { respond(204); return; }
            const std::string delivered = answer;
            active = false;
            respond(200, delivered);
            return;
        }
        if (first == "POST /v1/code/close HTTP/1.1") {
            if (headers.find("Authorization: Bearer " + host_token + "\r\n") == headers.npos) {
                respond(403); return;
            }
            active = false;
            closed = true;
            cv.notify_all();
            respond(204);
            return;
        }
        respond(404);
    }

    void run(std::stop_token st) {
        while (!st.stop_requested()) {
            WSAPOLLFD f{listener, POLLRDNORM, 0};
            if (WSAPoll(&f, 1, 30) <= 0) continue;
            SOCKET c = accept(listener, nullptr, nullptr);
            if (c == INVALID_SOCKET) continue;
            workers.emplace_back([this, c] { handle_client(c); });
        }
    }
};

void loopback_roundtrip() {
    MiniWorker srv;
    const Origin origin{"127.0.0.1", srv.port, false};

    // 1. Happy path with long-poll 204 -> 200 delivery
    Created created;
    CHECK(create_room(origin, SAMPLE_OFFER, created) == Result::ok);
    CHECK(created.code == L"4821" && created.host_token.size() == 43 && created.ttl_ms == 120000);

    std::string received_answer;
    Result poll_res = Result::pending;
    std::jthread poller([&] {
        poll_res = poll_answer(origin, created.host_token, received_answer, 5000);
    });

    std::this_thread::sleep_for(180ms); // ensure at least one 204 long-poll cycle occurs

    // Wrong code -> not_found
    Joined bad_join;
    CHECK(join_room(origin, L"9999", bad_join) == Result::not_found);

    // Valid code -> returns offer + guest_token
    Joined joined;
    CHECK(join_room(origin, created.code, joined) == Result::ok);
    CHECK(joined.offer == SAMPLE_OFFER && joined.guest_token.size() == 43);

    // Single-use enforced
    CHECK(join_room(origin, created.code, bad_join) == Result::not_found);

    // Submit answer wakes poller
    CHECK(submit_answer(origin, joined.guest_token, SAMPLE_ANSWER) == Result::ok);
    poller.join();
    CHECK(poll_res == Result::ok && received_answer == SAMPLE_ANSWER);
    CHECK(srv.poll_count >= 2);

    // 2. Cancel mid-poll stops promptly
    Created c2;
    CHECK(create_room(origin, SAMPLE_OFFER, c2) == Result::ok);
    std::stop_source stop;
    std::jthread canceler([&] {
        std::this_thread::sleep_for(90ms);
        stop.request_stop();
    });
    const auto t0 = GetTickCount64();
    std::string unused;
    CHECK(poll_answer(origin, c2.host_token, unused, 10000, stop.get_token()) == Result::cancelled);
    CHECK(GetTickCount64() - t0 < 1200);
    close_room(origin, c2.host_token);
    CHECK(join_room(origin, c2.code, bad_join) == Result::not_found);

    // 3. Custom v1 poll retries a throttle, not create/join/submit, and
    // never stretches a caller-supplied deadline waiting for the next attempt.
    Created c3;
    CHECK(create_room(origin, SAMPLE_OFFER, c3) == Result::ok);
    CHECK(join_room(origin, c3.code, joined) == Result::ok);
    CHECK(submit_answer(origin, joined.guest_token, SAMPLE_ANSWER) == Result::ok);
    {
        std::lock_guard lk(srv.mu);
        srv.throttle_polls = 2;
    }
    CHECK(poll_answer(origin, c3.host_token, unused, 350) == Result::expired);
    CHECK(unused.empty());
    CHECK(poll_answer(origin, c3.host_token, unused, 5000) == Result::ok);
    CHECK(unused == SAMPLE_ANSWER);
    // 4. Rate limit mapping
    {
        std::lock_guard lk(srv.mu);
        srv.force_429 = true;
    }
    CHECK(join_room(origin, L"4821", bad_join) == Result::rate_limited);
}

} // namespace

int main() {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 2;
    try {
        origin_checks();
        loopback_roundtrip();
        std::cout << "PASS: " << checks << " WAN 4-digit rendezvous client checks passed.\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        WSACleanup();
        return 1;
    }
    WSACleanup();
    return 0;
}
