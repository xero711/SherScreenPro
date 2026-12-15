#pragma once
#include "app/api.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

namespace sher::ink {

struct Point { float x{}, y{}; };
struct Rect {
    float l{}, t{}, r{}, b{};
    float w() const noexcept { return r - l; }
    float h() const noexcept { return b - t; }
    bool contains(Point p) const noexcept {
        return p.x >= l && p.y >= t && p.x < r && p.y < b;
    }
    Point place(Point normalized) const noexcept {
        return {l + normalized.x * std::max(w() - 1.f, 0.f),
                t + normalized.y * std::max(h() - 1.f, 0.f)};
    }
    // Fit in *physical* pixel space. Never let letterbox pixels generate input.
    std::optional<Point> normalize(Point p, bool clamp_drag = false) const noexcept {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || w() < 2 || h() < 2 ||
            (!clamp_drag && !contains(p))) return std::nullopt;
        return Point{std::clamp((p.x - l) / (w()-1.f), 0.f, 1.f),
                     std::clamp((p.y - t) / (h()-1.f), 0.f, 1.f)};
    }
};
inline Rect fit(Rect box, float w, float h) noexcept {
    if (box.w() <= 0 || box.h() <= 0 || !std::isfinite(w) || !std::isfinite(h)
        || w < 1 || h < 1) return {};
    const float scale = std::min(box.w()/w, box.h()/h);
    const float x = std::round((box.w()-w*scale) * .5f);
    const float y = std::round((box.h()-h*scale) * .5f);
    const float left = box.l+x, top=box.t+y;
    return {left, top, std::min(box.r,left+std::round(w*scale)),
                      std::min(box.b,top+std::round(h*scale))};
}

struct Mark {
    InkEvent style;
    std::vector<Point> points;
    uint64_t created{}, expires{}, undo_serial{};
    bool finished{}, discarded{};
    uint32_t hidden{};
    // Whole-stroke erasure: references point to previous immutable IDs, never vector positions.
    std::vector<uint64_t> erased;
    uint64_t id{};
    bool visible() const noexcept {
        return !discarded && !undo_serial && !hidden && style.tool != InkTool::Eraser;
    }
};

// Apply host-ordered events to both clients, never direct network-thread painting.
// Rebinding the session/monitor clears both the undo stack and all unfinished input.
class Board {
public:
    static constexpr size_t max_marks = 1024, max_points = 65536, max_path = 8192;
    void scope(uint64_t session, uint64_t monitor) noexcept;
    void clear() noexcept;
    bool apply(const InkEvent& e, uint64_t now);
    bool expire(uint64_t now);
    const std::vector<Mark>& marks() const noexcept { return marks_; }
    bool empty() const noexcept;
    size_t point_count() const noexcept { return points_; }
private:
    uint64_t session_{}, monitor_{}, last_order_{}, serial_{}, undo_{}, deadline_{};
    size_t points_{};
    std::vector<Mark> marks_;
    void erase_at(Mark& eraser, Point p);
    void adjust_erasure(const Mark&, bool restore);
    void compact();
    void trim();
};
}  // namespace sher::ink
