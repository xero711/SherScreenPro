// Integration test via the generated-only Engine fixture. Both peers are
// local to this process. There is no approval, preview, capture, non-loopback discovery,
// remote input, clip transfer, or third-party signaling in this test.
#include "tests/engine_fixture.h"
#include "capture/device.h"
#include "signaling/rendezvous.h"
#include <chrono>
#include <iostream>
#include <string_view>
#include <thread>

namespace {
using namespace sher;
using namespace std::chrono_literals;

struct CheckError { const char* reason; };
void require(bool ok, const char* why) {
    if (!ok) throw CheckError{why};
}

Snapshot safe_snapshot(Engine& e) {
    auto s = e.snapshot();
    const auto& p = s.permissions;
    require(!p.view && !p.ink && !p.mouse && !p.keyboard && !p.clipboard && !p.audio,
            "unexpected permission before approval");
    require(s.state != State::Sharing && s.state != State::Viewing && !s.frame && !s.monitor,
            "unexpected media before approval");
    require(e.drain_ink().empty() && e.drain_clipboard().empty(), "unexpected side-channel content");
    require(s.state == State::Listening || s.code.empty(), "code retained past listening");
    return s;
}

bool closed(State state) { return state == State::Idle || state == State::Error; }

template<class F>
void until(Engine& host, Engine& guest, F done, const char* why, unsigned timeout_ms = 12000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    do {
        auto a = safe_snapshot(host);
        auto b = safe_snapshot(guest);
        if (done(a,b)) return;
        std::this_thread::sleep_for(12ms);
    } while (std::chrono::steady_clock::now() < end);
    throw CheckError{why};
}

void match_both(Engine& host,Engine& guest){
    until(host,guest,[](const Snapshot& h,const Snapshot& g){
        return h.state==State::Verifying&&g.state==State::Verifying;
    },"LAN comparison unavailable");
    const auto challenge=safe_snapshot(host).comparison;
    require(challenge.size()==19&&safe_snapshot(guest).comparison==challenge,"different comparisons");
    host.confirm_match(challenge);guest.confirm_match(challenge);
}
void lifecycle() {
    auto host=EngineLoopbackFixture::make(), guest=EngineLoopbackFixture::make();
    require(safe_snapshot(host).state == State::Idle && safe_snapshot(guest).state == State::Idle,
            "new engine not idle");
    // The public Engine API must reject a complete malformed submission
    // synchronously. Repeated malformed input cannot exhaust valid requests.
    const std::wstring invalid[]{
        L"SSP4 demo-test.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA",
        L"100.100.10.1 0142",L"012",L"01234",L" 0123",L"0123 ",L"0123\n",
        L"0123-extra",L"123a",L"１２３４",std::wstring(L"0123\0more",9)
    };
    for(const auto& text:invalid){
        guest.connect(text);
        const auto rejected=safe_snapshot(guest);
        require(rejected.state==State::Error && rejected.phase==ConnectPhase::None &&
                rejected.message.find(L"4-digit request code")!=std::wstring::npos &&
                !rejected.session && rejected.peer.empty() && rejected.comparison.empty(),
                "non-code input reached a connection attempt");
        guest.disconnect();
        require(safe_snapshot(guest).state==State::Idle,"failed submission not reset");
    }
    std::wstring previous;
    for (int round = 0; round < 3; ++round) {
        host.listen();
        until(host, guest, [](const Snapshot& h, const Snapshot&) {
            return h.state == State::Listening;
        }, "loopback invitation unavailable");
        auto a = safe_snapshot(host);
        require(a.host && a.code.size()==4 &&
                net::valid_connect_code(a.code) && a.remaining_seconds > 0 &&
                a.remaining_seconds <= 120 && a.code != previous,
                "expected a fresh, expiring loopback invitation");
        previous = a.code;
        if (round == 2) {
            host.disconnect();
        } else {
            guest.connect(a.code);
            match_both(host,guest);
            until(host, guest, [](const Snapshot& h, const Snapshot& g) {
                return h.state == State::Pending && g.state == State::Waiting;
            }, "authenticated loopback did not await a human");
            const auto started = std::chrono::steady_clock::now();
            // Keep watching across three heartbeat intervals: a transport
            // handshake, or even valid telemetry, must never become approval.
            until(host, guest, [started](const Snapshot& h, const Snapshot& g) {
                require(h.state == State::Pending && g.state == State::Waiting,
                        "session changed without a decision");
                require(h.host && !g.host && h.session && h.peer == L"127.0.0.1" &&
                        g.peer == L"127.0.0.1", "unexpected peer scope");
                return std::chrono::steady_clock::now() - started > 650ms &&
                       h.stats.rtt_ms >= 0 && g.stats.rtt_ms >= 0;
            }, "pending telemetry missing", 4500);
            if (round == 0) host.deny();
            else guest.disconnect();
        }
        until(host, guest, [](const Snapshot& h, const Snapshot& g) {
            return closed(h.state) && closed(g.state) && !h.session && !g.session &&
                   h.peer.empty() && g.peer.empty();
        }, "declined session not cleared");
    }
    SecureZeroMemory(previous.data(), previous.size() * sizeof(wchar_t));
}

// An opt-in, real-clock acceptance check. Run outside the short CTest suite;
// no shortened deadlines, modified time source or substitute networking.
void expiry() {
    using Clock = std::chrono::steady_clock;
    auto host=EngineLoopbackFixture::make(), guest=EngineLoopbackFixture::make(), unused=EngineLoopbackFixture::make();
    host.listen();
    until(host,guest,[](const Snapshot& h,const Snapshot&){
        return h.state==State::Listening;
    },"invitation unavailable");
    auto invitation=safe_snapshot(host);
    require(net::valid_connect_code(invitation.code),"invalid locator");
    guest.connect(invitation.code);
    match_both(host,guest);
    until(host,guest,[](const Snapshot& h,const Snapshot& g){
        return h.state==State::Pending&&g.state==State::Waiting;
    },"expiry handshake failed");
    const auto pending=Clock::now();
    // The discovery port migrated to a single-use listener. After verification
    // it must already be released even though the pending session is still live.
    unused.listen();
    until(host,unused,[](const Snapshot&,const Snapshot& u){
        return u.state==State::Listening;
    },"second invitation unavailable");
    const auto issued=Clock::now();
    const auto spare=safe_snapshot(unused);
    require(net::valid_connect_code(spare.code)&&invitation.code!=spare.code,"locator not rotated");
    long long negotiation_ms = -1, invitation_ms = -1;
    while (Clock::now() - issued < 132s) {
        const auto h = safe_snapshot(host), g = safe_snapshot(guest), u = safe_snapshot(unused);
        const auto now = Clock::now();
        const auto negotiation = now - pending, lifetime = now - issued;
        if (negotiation < 89s) {
            require(h.state == State::Pending && g.state == State::Waiting &&
                    h.remaining_seconds <= 90 && g.remaining_seconds <= 90,
                    "approval deadline ended early or was extended");
        }
        if (lifetime < 119s) {
            require(u.state == State::Listening && u.code == spare.code && u.remaining_seconds <= 120,
                    "unused invitation ended early or was rotated");
        }
        if (negotiation_ms < 0 && closed(h.state) && closed(g.state)) {
            require(!h.session && !g.session && h.peer.empty() && g.peer.empty() &&
                    !h.remaining_seconds && !g.remaining_seconds, "approval state retained after expiry");
            negotiation_ms = std::chrono::duration_cast<std::chrono::milliseconds>(negotiation).count();
        }
        if (invitation_ms < 0 && closed(u.state)) {
            require(!u.session && !u.remaining_seconds && u.peer.empty(), "unused invitation retained after expiry");
            invitation_ms = std::chrono::duration_cast<std::chrono::milliseconds>(lifetime).count();
        }
        if (negotiation_ms >= 0 && invitation_ms >= 0) break;
        std::this_thread::sleep_for(100ms);
    }
    require(negotiation_ms >= 89000 && negotiation_ms <= 96000, "approval timeout outside tolerance");
    require(invitation_ms >= 119000 && invitation_ms <= 125000, "invitation timeout outside tolerance");
    std::cout << "PASS: observed approval cleanup at " << negotiation_ms
              << " ms, invitation cleanup at " << invitation_ms << " ms (100 ms polling)\n";
}
} // namespace

int main(int argc, char** argv) {
    using namespace sher;
    try {
        // Process-local only; no registry, persistent environment or firewall changes.
        require(SetEnvironmentVariableW(L"SHER_BIND_ADDRESS", L"127.0.0.1") != FALSE,
                "cannot constrain test to loopback");
        Apartment apartment;
        net::NetworkRuntime network;
        media::Runtime media_runtime;
        struct Cleanup { ~Cleanup() { net::cleanup(); } } cleanup;
        if (argc == 2 && std::string_view(argv[1]) == "--expiry") {
            expiry();
            return 0;
        }
        require(argc == 1, "unexpected test argument");
        lifecycle();
        std::cout << "PASS: synthetic Engine loopback, host denial, viewer withdrawal, "
                     "cancel before join, no permissions or media, fresh invitations\n";
    } catch (const CheckError& e) {
        // Only fixed fixture messages. Do not log invitations, SDP or peer data.
        std::cerr << "deny lifecycle: " << e.reason << '\n';
        return 1;
    } catch (...) {
        std::cerr << "deny lifecycle: unexpected exception\n";
        return 1;
    }
    return 0;
}
