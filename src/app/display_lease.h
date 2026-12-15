#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

namespace sher {
// A session heartbeat is not proof that the operator can see the desktop.
// One instance per viewer pipeline, no wire-format changes. The only writer
// is the UI thread, after a successful Present. The transport reads this
// independently, so even a hung UI cannot leave a held input active.
class DisplayLease final {
    uint64_t serial_{},source_{},last_arrival_{},base_source_{},base_arrival_{};
    std::atomic<uint64_t> opened_{},arrival_{};
public:
    // Both old and new hosts normally send a still image every second.
    // Allow another 500 ms for ordinary scheduling, decoding and jitter.
    static constexpr uint64_t max_age_us=1'500'000;
    static uint64_t clock_us() noexcept {
        using namespace std::chrono;
        return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
    }
    static constexpr bool recent(uint64_t stamp,uint64_t now) noexcept {
        return stamp && stamp<=now && now-stamp<max_age_us;
    }
    // A nonzero value identifies the current unbroken interval of
    // successful display progress. Never compare peer and local clocks.
    uint64_t interval(uint64_t now) const noexcept {
        const auto arrival=arrival_.load(std::memory_order_acquire);
        if(!recent(arrival,now))return 0;
        const auto opened=opened_.load(std::memory_order_relaxed);
        return opened<=now?opened:0;
    }
    void presented(uint64_t serial,uint64_t origin,uint64_t arrival,uint64_t now) noexcept {
        // Repaints, repeat serials and an unchanged source stamp are never
        // progress. An old image emerging from the decoder is not fresh.
        if(!serial || serial<=serial_)return;
        serial_=serial;
        if(!origin || origin<=source_){
            arrival_.store(0,std::memory_order_release);return;
        }
        source_=origin;
        if(!recent(arrival,now) || arrival<last_arrival_){
            arrival_.store(0,std::memory_order_release);return;
        }
        last_arrival_=arrival;
        // A backlog released after an outage may arrive "now" but still
        // contain old images. Track excess delay relative to the best
        // observed path using deltas (unknown clock offsets cancel). This
        // only tightens the local expiry; peer data can never extend it.
        const auto local=arrival-base_arrival_;
        const auto remote=origin-base_source_;
        if(!base_source_ || remote>=local){
            base_arrival_=arrival;base_source_=origin;
        } else {
            // Transport backlog and local decoder/presenter delay consume
            // the same budget, not a full grace period each.
            arrival-=local-remote;  // local<=arrival and remote<local
            if(!recent(arrival,now)){
                arrival_.store(0,std::memory_order_release);return;
            }
        }
        if(!interval(now))opened_.store(now,std::memory_order_relaxed);
        arrival_.store(arrival,std::memory_order_release);
    }
};

// A transition can occur entirely between two scheduler passes. An action
// queued before the new interval is never allowed to leak across the pause.
class DisplayInterlock final {
    uint64_t interval_{};
public:
    bool observe(uint64_t active) noexcept {
        const bool release=interval_ && interval_!=active;
        interval_=active;
        return release;
    }
    bool allows(uint64_t queued) const noexcept {return interval_ && queued>=interval_;}
};
}
