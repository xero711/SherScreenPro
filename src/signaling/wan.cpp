#include "signaling/rendezvous.h"
#include "signaling/quick_pair.h"
#include "signaling/broker.h"
#include "signaling/lan.h"
#include "signaling/pairing.h"
#include "signaling/wan_code.h"
#include "signaling/wan_invite.h"
#include "signaling/wan_sdp.h"
#include <atomic>
#include <future>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

namespace sher::net {
namespace {
using namespace std::chrono_literals;
using wan_code::Result;

std::wstring wide_ascii(std::string_view s) { return {s.begin(), s.end()}; }
std::string narrow_ascii(std::wstring_view s) {
    std::string out;out.reserve(s.size());
    for(auto c:s){demand(c>=L'0'&&c<=L'9',"invalid invitation");out.push_back(static_cast<char>(c));}
    return out;
}
void phase(const Progress& progress,Phase value) { if(progress)progress(value); }
Connection selected(std::unique_ptr<Peer> peer,bool host,const pairing::Proof& proof,std::stop_token stop,
                    const Match& match,const Progress& progress,bool alreadySelected=false) {
    phase(progress,Phase::Authenticating);
    pairing::confirm(*peer,host,proof,stop,match,alreadySelected);
    auto label=peer->route();
    return {std::move(peer),std::move(label)};
}

void check_wan_result(Result res, bool join_step) {
    if (res == Result::ok) return;
    if (res == Result::cancelled) throw std::runtime_error("cancelled");
    if (res == Result::rate_limited) throw std::runtime_error("rate limited");
    if (res == Result::not_found) throw std::runtime_error(join_step ? "code not found" : "invitation expired");
    if (res == Result::expired) throw std::runtime_error(join_step ? "code not found" : "invitation expired");
    throw std::runtime_error("Rendezvous unavailable");
}

struct RoomCloser {
    wan_code::Origin origin;
    std::string token;
    bool active{};
    ~RoomCloser() {
        if (active && !token.empty()) wan_code::close_room(origin, token);
        if (!token.empty()) SecureZeroMemory(token.data(), token.size());
    }
    void release() noexcept { active = false; }
};

std::string_view extract_sdp_ipv4(std::string_view sdp) noexcept {
    constexpr std::string_view prefix = "\r\nc=IN IP4 ";
    const auto pos = sdp.find(prefix);
    if (pos == sdp.npos) return {};
    const auto start = pos + prefix.size();
    const auto end = sdp.find("\r\n", start);
    if (end == sdp.npos || end <= start) return {};
    return sdp.substr(start, end - start);
}

Connection host_broker_v5(std::stop_token stop,const UnifiedReady& ready,const Match& match,const Progress& progress) {
    demand(broker::status() == broker::Status::Active, "broker disabled");
    auto peer = std::make_unique<Peer>("", true, false);
    const auto offer = wan::broker_sanitize(peer->local(true, stop), true, false);
    demand(!offer.empty(), "ICE public route unavailable");

    broker::Room room;
    const auto pin = room.create(offer, stop);
    if (stop.stop_requested()) throw std::runtime_error("cancelled");
    const std::wstring sharedCode = wide_ascii(pin);
    const unsigned ttl = room.remaining_ms();
    demand(ttl > 0, "broker expired");

    // Also listen locally on the same 4-digit code so two PCs behind the same
    // non-hairpinning router still connect seamlessly in Internet mode.
    std::atomic<int> winner{0};
    std::stop_source lanStop, wanStop;
    std::stop_callback linkStop(stop, [&] {
        lanStop.request_stop();
        wanStop.request_stop();
    });

    std::promise<void> lanInit;
    auto lanInitFuture = lanInit.get_future();
    std::atomic<bool> lanInitSignaled{false};
    auto signalLanInit = [&] {
        if (!lanInitSignaled.exchange(true)) {
            try { lanInit.set_value(); } catch (...) {}
        }
    };

    Connection lanConn;
    std::exception_ptr lanError;
    std::jthread lanThread([&](std::stop_token own) {
        std::stop_callback ended(own,[&]{lanStop.request_stop();});
        try {
            lanConn = introduce_lan_claimed(
                sharedCode, ttl, lanStop.get_token(),
                [&](std::wstring) { signalLanInit(); },
                [&]() -> bool {
                    int expected = 0;
                    if (!winner.compare_exchange_strong(expected, 1)) return false;
                    wanStop.request_stop();
                    return true;
                },
                match,false);
        } catch (...) {
            signalLanInit();
            lanError = std::current_exception();
        }
    });

    (void)lanInitFuture.wait_for(350ms);
    if (stop.stop_requested()) {
        lanStop.request_stop();
        lanThread.join();
        (void)room.close();
        throw std::runtime_error("cancelled");
    }
    const auto displayTtl = room.remaining_ms();
    demand(displayTtl > 0, "broker expired");
    ready({sharedCode, displayTtl, true});

    std::string answer;
    std::exception_ptr wanError;
    try {
        answer = room.wait(wanStop.get_token());
    } catch (...) {
        wanError = std::current_exception();
    }
    (void)room.close();

    if (!wanError && !answer.empty()) {
        int expected = 0;
        if (winner.compare_exchange_strong(expected, 2)) {
            lanStop.request_stop();
            lanThread.join();
            if (stop.stop_requested()) throw std::runtime_error("cancelled");
            phase(progress,Phase::Direct);
            peer->remote_wan(false,answer);
            demand(peer->wait_ready(stop,25000)&&peer->direct_wan(),"ICE direct connection failed");
            return selected(std::move(peer),true,pairing::Proof(pairing::Route::Broker,pin,offer,answer),stop,match,progress);
        }
    }

    if (winner.load() == 1) {
        lanThread.join();
        if (lanError) std::rethrow_exception(lanError);
        return lanConn;
    }

    lanStop.request_stop();
    lanThread.join();
    if (winner.load() == 1) {
        if (lanError) std::rethrow_exception(lanError);
        return lanConn;
    }
    if (stop.stop_requested()) throw std::runtime_error("cancelled");
    if (wanError) std::rethrow_exception(wanError);
    throw std::runtime_error("broker expired");
}

Connection guest_broker_v5(const std::wstring& code,std::stop_token stop,const Match& match,const Progress& progress) {
    demand(broker::status() == broker::Status::Active, "broker disabled");
    demand(lan::digits(code), "invalid invitation");
    std::string pin;
    pin.reserve(4);
    for (wchar_t ch : code) pin.push_back(static_cast<char>(ch));

    broker::Room room;
    const auto offer = room.claim(pin, stop);
    if (stop.stop_requested()) throw std::runtime_error("cancelled");

    auto peer = std::make_unique<Peer>("", true, false);
    peer->remote_wan(true, offer);
    const auto answer = wan::broker_sanitize(peer->local(false, stop), false, false);
    demand(!answer.empty(), "ICE public route unavailable");

    // If both peers share the exact same public IPv4 (e.g. behind the same home
    // router without NAT hairpinning), quickly try LAN first (~660ms). If they
    // are actually different households sharing a CGNAT IPv4, LAN misses quickly
    // and we fall right through to WAN ICE with zero regressions.
    const auto hostIp = extract_sdp_ipv4(offer);
    const auto localIp = extract_sdp_ipv4(answer);
    if (!hostIp.empty() && hostIp == localIp) {
        bool comparing=false;
        try {
            auto local = introduce(false,code,stop,{},[&](const auto& shown,const auto& label){
                comparing=true;return match(shown,label);
            },false,false);
            // The host selects one winner and closes the WAN room. Do not
            // release or delay a successful LAN connection on a guest DELETE.
            room.accepted_locally();
            return local;
        }catch(...){
            if(stop.stop_requested())throw std::runtime_error("cancelled");
            if(comparing)throw; // Never silently change peers after showing a comparison.
        }
    }

    room.submit(answer,stop);
    phase(progress,Phase::Direct);
    demand(peer->wait_ready(stop,25000)&&peer->direct_wan(),"ICE direct connection failed");
    return selected(std::move(peer),false,pairing::Proof(pairing::Route::Broker,pin,offer,answer),stop,match,progress);
}

Connection dial_wan_code(const wan_code::Origin& origin,const std::wstring& code,std::stop_token stop,
                         const Match& match,const Progress& progress) {
    wan_code::Joined joined;
    check_wan_result(wan_code::join_room(origin, code, joined, stop), true);
    struct Scrub {
        std::string& token;
        ~Scrub() { if (!token.empty()) SecureZeroMemory(token.data(), token.size()); }
    } scrub{joined.guest_token};

    demand(wan::internet_description(joined.offer, true, false, true), "invalid Internet ICE route");
    auto peer = std::make_unique<Peer>("", true, false);
    peer->remote_wan(true, joined.offer);
    const auto answer = wan::internet_sanitize(peer->local(false, stop), false, false, peer->has_relay());
    demand(!answer.empty(), "ICE public route unavailable");
    check_wan_result(wan_code::submit_answer(origin,joined.guest_token,answer,stop),true);
    phase(progress,Phase::Direct);
    demand(peer->wait_ready(stop,25000)&&peer->direct_wan(),"ICE direct connection failed");
    return selected(std::move(peer),false,pairing::Proof(pairing::Route::CustomBroker,narrow_ascii(code),joined.offer,answer),
                    stop,match,progress);
}

Connection host_custom_wan_code(const wan_code::Origin& origin,std::stop_token stop,const UnifiedReady& ready,
                                const Match& match,const Progress& progress) {
    auto wanPeer = std::make_unique<Peer>("", true, false);
    const auto offer = wan::internet_sanitize(wanPeer->local(true, stop), true, false, wanPeer->has_relay());
    demand(!offer.empty(), "ICE public route unavailable");
    wan_code::Created created;
    const auto started = millis();
    check_wan_result(wan_code::create_room(origin, offer, created, stop), false);

    RoomCloser closer{origin, std::move(created.host_token), true};
    const std::wstring sharedCode = created.code;
    // Count creation, listener setup and UI work against the same budget.
    const auto end = started + created.ttl_ms;
    const auto remaining = [end]() -> unsigned {
        const auto now = millis();
        return now < end ? static_cast<unsigned>(end - now) : 0u;
    };
    const auto ttlMs = remaining();
    demand(ttlMs > 0, "invitation expired");

    std::atomic<int> winner{0};
    std::stop_source lanStop, wanStop;
    std::stop_callback linkStop(stop, [&] {
        lanStop.request_stop();
        wanStop.request_stop();
    });

    std::promise<void> lanInit;
    auto lanInitFuture = lanInit.get_future();
    std::atomic<bool> lanInitSignaled{false};
    auto signalLanInit = [&] {
        if (!lanInitSignaled.exchange(true)) {
            try { lanInit.set_value(); } catch (...) {}
        }
    };

    Connection lanConn;
    std::exception_ptr lanError;
    std::jthread lanThread([&](std::stop_token own) {
        std::stop_callback ended(own,[&]{lanStop.request_stop();});
        try {
            lanConn = introduce_lan_claimed(
                sharedCode, ttlMs, lanStop.get_token(),
                [&](std::wstring) { signalLanInit(); },
                [&]() -> bool {
                    int expected = 0;
                    if (!winner.compare_exchange_strong(expected, 1)) return false;
                    wanStop.request_stop();
                    return true;
                },
                match,false);
        } catch (...) {
            signalLanInit();
            lanError = std::current_exception();
        }
    });

    (void)lanInitFuture.wait_for(500ms);
    if (stop.stop_requested()) {
        lanStop.request_stop();
        lanThread.join();
        throw std::runtime_error("cancelled");
    }
    const auto displayTtl = remaining();
    demand(displayTtl > 0, "invitation expired");
    ready({sharedCode, displayTtl, true});

    std::string answer;
    const auto budget = remaining();
    const auto pollRes = budget ? wan_code::poll_answer(origin, closer.token, answer, budget, wanStop.get_token())
                                : Result::expired;
    if (pollRes == Result::ok) {
        closer.release();
        int expected = 0;
        if (winner.compare_exchange_strong(expected, 2)) {
            lanStop.request_stop();
            lanThread.join();
            demand(wan::internet_description(answer, false, false, true), "invalid Internet ICE route");
            phase(progress,Phase::Direct);
            wanPeer->remote_wan(false,answer);
            demand(wanPeer->wait_ready(stop,25000)&&wanPeer->direct_wan(),"ICE direct connection failed");
            return selected(std::move(wanPeer),true,pairing::Proof(pairing::Route::CustomBroker,narrow_ascii(sharedCode),offer,answer),
                            stop,match,progress);
        }
    }

    if (winner.load() == 1) {
        wan_code::close_room(origin, closer.token);
        closer.release();
        lanThread.join();
        if (lanError) std::rethrow_exception(lanError);
        return lanConn;
    }

    lanStop.request_stop();
    lanThread.join();
    if (winner.load() == 1) {
        if (lanError) std::rethrow_exception(lanError);
        return lanConn;
    }
    if (stop.stop_requested()) throw std::runtime_error("cancelled");
    check_wan_result(pollRes, false);
    throw std::runtime_error("invitation expired");
}

Connection host_unified(std::stop_token stop,const UnifiedReady& ready,const Match& match,const Progress& progress,
                        bool loopbackOnly,bool internet,bool quickTunnel) {
    if (loopbackOnly || !internet) {
        // Explicit LAN mode (or self-test fixture): pure local LAN discovery, never hits WAN.
        return introduce(true, {}, stop,
            [&](std::wstring code) { ready({std::move(code), 120000u, false}); },
            match,loopbackOnly,false);
    }

    // Explicit invite via bundled cloudflared.exe + E2E JWE: direct UDP first, TCP relay fallback.
    if (quickTunnel) {
        return host_quick_internet(stop,ready,match,progress);
    }

    // Custom 4-digit Cloudflare Worker URL (supports IPv6 + TURN with 4-digit code if configured).
    wan_code::Origin origin;
    if (wan_code::configured_origin(origin)) {
        return host_custom_wan_code(origin,stop,ready,match,progress);
    }

    // v5 only exchanges temporary connection metadata. Direct four-digit sessions never send media through this service.
    if (broker::status() == broker::Status::Active) {
        return host_broker_v5(stop,ready,match,progress);
    }

    // Creating an external tunnel is a separate, explicit mode only.
    throw std::runtime_error("broker disabled");
}

Connection guest_unified(const std::wstring& code,std::stop_token stop,const Match& match,const Progress& progress,
                         bool loopbackOnly,bool internet) {
    if (!loopbackOnly && wan::invitation(code).has_value()) {
        return guest_quick_internet(code,stop,match,progress);
    }
    if (!loopbackOnly) {
        if (const auto tail = lan::tail_invite(code)) {
            return dial_tailscale(tail->address,tail->pin,stop,match);
        }
    }
    demand(lan::digits(code), "invalid invitation");

    if (!loopbackOnly && internet) {
        wan_code::Origin origin;
        if (wan_code::configured_origin(origin)) {
            return dial_wan_code(origin,code,stop,match,progress);
        }
        return guest_broker_v5(code,stop,match,progress);
    }

    // Explicit LAN mode (or loopback fixture).
    return introduce(false,code,stop,{},match,loopbackOnly,false);
}

} // namespace

Connection introduce_unified(bool host, const std::wstring& code, std::stop_token stop,
                             const UnifiedReady& ready,const Match& match,const Progress& progress,
                             bool loopbackOnly,bool internet,bool quickTunnel) {
    demand(static_cast<bool>(match),"comparison unavailable");
    if (host) {
        demand(code.empty() && ready, "invalid host invitation");
        return host_unified(stop,ready,match,progress,loopbackOnly,internet,quickTunnel);
    }
    return guest_unified(code,stop,match,progress,loopbackOnly,internet);
}

} // namespace sher::net
