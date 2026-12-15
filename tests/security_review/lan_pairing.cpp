// Loopback Engine integration test. Both peers are process-local, use
// 127.0.0.1 only, and never approve sharing, preview, or issue device input.
// Verifies 4-digit pairing goes directly to explicit host consent (Pending/Waiting)
// with zero permissions, media, ink, or clipboard before approval.
#include "tests/engine_fixture.h"
#include "capture/device.h"
#include "signaling/rendezvous.h"
#include <algorithm>
#include <chrono>
#include <iostream>
#include <string_view>
#include <thread>

namespace {
using namespace sher;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct Failure { const char* reason; };
void require(bool ok, const char* reason) {
    if (!ok) throw Failure{reason};
}

class DiscoveryLock final {
    HANDLE mutex_{};
public:
    DiscoveryLock() {
        mutex_ = CreateMutexW(nullptr, FALSE, L"Local\\SherScreenPro-LAN-CTest");
        require(mutex_ != nullptr, "test mutex unavailable");
        const DWORD status = WaitForSingleObject(mutex_, 20000);
        if (status != WAIT_OBJECT_0 && status != WAIT_ABANDONED) {
            CloseHandle(mutex_);
            throw Failure{"loopback discovery already in use"};
        }
    }
    DiscoveryLock(const DiscoveryLock&) = delete;
    DiscoveryLock& operator=(const DiscoveryLock&) = delete;
    ~DiscoveryLock() { ReleaseMutex(mutex_); CloseHandle(mutex_); }
};

bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool locator(std::wstring_view value) {
    return value.size() == 4 && std::all_of(value.begin(), value.end(), digit);
}
bool closed(State state) { return state == State::Idle || state == State::Error; }

Snapshot observe(Engine& endpoint) {
    auto s = endpoint.snapshot();
    const auto& p = s.permissions;
    require(!p.view && !p.ink && !p.mouse && !p.keyboard && !p.clipboard && !p.audio,
            "an unapproved peer received permissions");
    require(s.state != State::Sharing && s.state != State::Viewing &&
            !s.monitor && !s.selected_id && !s.frame && !s.video_width && !s.video_height,
            "an unapproved peer received media");
    require(endpoint.drain_ink().empty() && endpoint.drain_clipboard().empty(),
            "an unapproved peer received side-channel content");
    require(s.state == State::Listening || s.code.empty(), "locator retained after use");
    if (closed(s.state))
        require(!s.matched && !s.session && s.peer.empty() && !s.remaining_seconds,
                "canceled peer retained state");
    return s;
}

template<class Predicate>
void until(Engine& host, Engine& guest, Predicate ready, const char* reason) {
    const auto end = Clock::now() + 12s;
    while (Clock::now() < end) {
        const auto h = observe(host), g = observe(guest);
        if (ready(h, g)) return;
        std::this_thread::sleep_for(12ms);
    }
    throw Failure{reason};
}

std::wstring reach_pending(Engine& host, Engine& guest) {
    DiscoveryLock lock;
    host.listen();
    until(host, guest, [](const Snapshot& h, const Snapshot&) {
        return h.state == State::Listening;
    }, "loopback host did not listen");
    const auto invite = observe(host);
    require(invite.host && locator(invite.code) && invite.remaining_seconds > 0,
            "invalid four-digit temporary locator");
    guest.connect(invite.code);
    until(host,guest,[](const Snapshot& h,const Snapshot& g){return h.state==State::Verifying&&g.state==State::Verifying;},
          "mandatory comparison not reached");
    const auto value=observe(host).comparison;
    require(value.size()==19&&observe(guest).comparison==value,"invalid comparison");
    host.confirm_match(value); guest.confirm_match(value);
    until(host, guest, [](const Snapshot& h, const Snapshot& g) {
        return h.state == State::Pending && g.state == State::Waiting;
    }, "pair did not reach host approval gate");
    return invite.code;
}

void expiry() {
    auto host=EngineLoopbackFixture::make(), guest=EngineLoopbackFixture::make();
    (void)reach_pending(host, guest);
    const auto start = Clock::now();
    bool done = false;
    while (Clock::now() - start < 96s) {
        const auto h = observe(host), g = observe(guest);
        if (closed(h.state) && closed(g.state)) { done = true; break; }
        if (Clock::now() - start < 89s)
            require(h.state == State::Pending && g.state == State::Waiting,
                    "pending consent ended early");
        std::this_thread::sleep_for(100ms);
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    require(done && elapsed >= 89s && elapsed <= 96s, "approval timeout outside tolerance");
    std::cout << "PASS: unapproved pair cleaned up after " << elapsed.count() << " ms\n";
}

void exercise() {
    auto host=EngineLoopbackFixture::make(), guest=EngineLoopbackFixture::make();
    std::wstring previous;
    for (unsigned round = 0; round != 3; ++round) {
        const auto digits = reach_pending(host, guest);
        require(digits != previous, "locator reused");
        if (round == 0) {
            host.deny();
        } else if (round == 1) {
            guest.disconnect();
        } else {
            const auto start = Clock::now();
            until(host, guest, [start](const Snapshot& a, const Snapshot& b) {
                require(a.state == State::Pending && b.state == State::Waiting,
                        "session started without explicit host approval");
                return Clock::now() - start >= 650ms && a.stats.rtt_ms >= 0 && b.stats.rtt_ms >= 0;
            }, "loopback heartbeat unavailable");
            host.deny();
        }
        previous = digits;
        until(host, guest, [](const Snapshot& a, const Snapshot& b) {
            return closed(a.state) && closed(b.state);
        }, "canceling the pairing did not release both endpoints");
    }
}
} // namespace

int main(int argc, char** argv) {
    using namespace sher;
    try {
        require(SetEnvironmentVariableW(L"SHER_BIND_ADDRESS", L"127.0.0.1") != FALSE,
                "cannot constrain process to loopback");
        Apartment apartment;
        net::NetworkRuntime network;
        media::Runtime media_runtime;
        struct Cleanup { ~Cleanup() { net::cleanup(); } } cleanup;
        if (argc == 2 && std::string_view(argv[1]) == "--expiry") {
            expiry();
            return 0;
        }
        require(argc == 1, "unexpected test argument");
        exercise();
        std::cout << "PASS: 4-digit loopback pairing awaits explicit host consent; "
                     "host denial, guest cancel, heartbeat, zero media or input before approval\n";
    } catch (const Failure& e) {
        std::cerr << "LAN pairing test: " << e.reason << '\n';
        return 1;
    } catch (...) {
        std::cerr << "LAN pairing test: unexpected failure\n";
        return 1;
    }
    return 0;
}
