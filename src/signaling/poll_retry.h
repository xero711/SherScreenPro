#pragma once
#include <algorithm>
#include <cstdint>

namespace sher::net {
// Polls alone can be retried. Neither clock is refreshed by a throttle,
// success, or temporary transport failure. No credentials are used as jitter.
struct PollRetry {
    static constexpr unsigned first_ms=450;
    static constexpr unsigned maximum_ms=120000;
    // Older invitations usually mean the host is still waiting for a person,
    // not a network packet. Back off ordinary empty polling without changing
    // the actual reservation/expiry or the faster first-contact window.
    static constexpr unsigned normal(unsigned remaining,uint64_t seed) noexcept {
        const unsigned age=maximum_ms-std::min(remaining,maximum_ms);
        const unsigned wait=age<15000u?800u:age<40000u?1500u:2500u;
        return std::min(remaining,wait+unsigned(seed%151u));
    }
    static constexpr unsigned retry_limit=12;
    unsigned exponent{}, total{};
    constexpr void delivered() noexcept {exponent=0;}
    // Zero means do not retry. Servers can impose a longer delay than the
    // local capped exponential schedule, but never extend the invitation.
    constexpr unsigned throttle(unsigned remaining,unsigned server_ms,uint64_t seed) noexcept {
        if(total>=retry_limit || !remaining)return 0;
        const unsigned local=(1000u<<exponent)+unsigned(seed%201u);
        ++total;
        if(exponent<3)++exponent;
        return std::min(remaining,std::max(local,server_ms));
    }
};
} // namespace sher::net
