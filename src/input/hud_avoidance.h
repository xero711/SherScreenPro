#pragma once

#include "input/policy.h"
#include <algorithm>
#include <chrono>

namespace sher::input_detail {

// UI-only hint. A fresh host-side sample can request that the sharing bar
// change anchors, never pass through it. No pointers sent across threads.
inline constexpr UINT hud_avoid_message = WM_APP + 2;
inline constexpr UINT hud_wait_ms = 8;
inline constexpr uint64_t hud_cooldown_ms = 120;

inline DWORD hud_tick() noexcept {
    using namespace std::chrono;
    return static_cast<DWORD>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

inline bool hud_monitor(RECT r) noexcept {
    return inside(r, r) && int64_t{r.right} - r.left <= 65536 &&
           int64_t{r.bottom} - r.top <= 65536;
}

inline bool hud_contains(RECT r, POINT p) noexcept {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

// Both signed desktop origins and the full 0..65535 per-axis range fit
// as monitor-relative offsets. Tick arithmetic intentionally wraps at 32 bits.
inline bool pack_hud_point(RECT monitor, POINT point, DWORD tick, LPARAM& out) noexcept {
    static_assert(sizeof(LPARAM) == 8);
    if (!hud_monitor(monitor) || !hud_contains(monitor, point)) return false;
    out = static_cast<LPARAM>((uint64_t{tick} << 32) |
          (static_cast<uint64_t>(point.y - monitor.top) << 16) |
          static_cast<uint64_t>(point.x - monitor.left));
    return true;
}

inline bool unpack_hud_point(RECT monitor, LPARAM data, DWORD tick, POINT& point) noexcept {
    const auto bits = static_cast<uint64_t>(data);
    if (!hud_monitor(monitor) || tick - static_cast<DWORD>(bits >> 32) > hud_wait_ms) return false;
    const auto x = static_cast<LONG>(bits & 65535u);
    const auto y = static_cast<LONG>((bits >> 16) & 65535u);
    if (x >= monitor.right - monitor.left || y >= monitor.bottom - monitor.top) return false;
    point = {monitor.left + x, monitor.top + y};
    return true;
}

// Preserve the actual pixel dimensions (including mixed DPI / collapsed bar).
// Never cover the taskbar or the host cursor, and never move a bar that the
// host is pointing at. The midpoint is a fallback for a single large jump
// from the opposite edge; no auto-return that could fight the next mouse move.
inline bool hud_destination(RECT monitor, RECT work, RECT bar, POINT next,
                            POINT cursor, RECT& destination) noexcept {
    if (!hud_monitor(monitor) || !inside(monitor, work) || !inside(monitor, bar) ||
        !hud_contains(bar, next) || hud_contains(bar, cursor)) return false;
    const LONG w = bar.right - bar.left, h = bar.bottom - bar.top;
    const LONG spare = work.bottom - work.top - h;
    if (spare < h || w > work.right - work.left) return false;
    const LONG x = std::clamp(bar.left, work.left, work.right - w);
    const LONG pad = std::min((h * 10 + 28) / 56, (spare - h) / 2);
    const LONG top = work.top + pad, bottom = work.bottom - h - pad;
    const LONG middle = work.top + spare / 2;
    const bool upper = bar.top <= middle;
    for (const LONG y : {upper ? bottom : top, middle, upper ? top : bottom}) {
        const RECT candidate{x, y, x + w, y + h};
        if ((candidate.bottom <= bar.top || candidate.top >= bar.bottom) &&
            !hud_contains(candidate, cursor)) {
            destination = candidate;
            return true;
        }
    }
    return false;
}

} // namespace sher::input_detail
