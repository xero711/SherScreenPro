#pragma once

#include "app/api.h"
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <thread>

namespace sher::input_detail {

// The UI can invalidate this ticket without waiting on dispatch or a text batch.
// Releasing remote-owned downs remains permissible after revocation.
struct Epoch {
    const std::atomic<uint64_t>* gate{};
    uint64_t expected{};
    [[nodiscard]] bool current() const noexcept {
        return gate && expected && gate->load(std::memory_order_acquire) == expected;
    }
};

inline bool inside(RECT bounds, RECT r) noexcept {
    return r.right > r.left && r.bottom > r.top && r.left >= bounds.left &&
           r.right <= bounds.right && r.top >= bounds.top && r.bottom <= bounds.bottom;
}

inline bool to_pixel(RECT r, float x, float y, POINT& out) noexcept {
    const auto w = static_cast<int64_t>(r.right) - r.left;
    const auto h = static_cast<int64_t>(r.bottom) - r.top;
    if (w < 1 || h < 1 || w > 65536 || h > 65536 ||
        !std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0 || x > 1 || y > 1) return false;
    out.x = static_cast<LONG>(r.left + std::llround(x * static_cast<double>(w - 1)));
    out.y = static_cast<LONG>(r.top + std::llround(y * static_cast<double>(h - 1)));
    return true;
}

// Center of a virtual desktop pixel in the normalized Win32 absolute coordinate space.
// Reject desktops too wide for a one-to-one pixel mapping.
inline bool to_absolute(RECT v, POINT p, POINT& out) noexcept {
    const auto w = static_cast<int64_t>(v.right) - v.left;
    const auto h = static_cast<int64_t>(v.bottom) - v.top;
    if (w <= 0 || h <= 0 || w > 65536 || h > 65536 || p.x < v.left ||
        p.y < v.top || p.x >= v.right || p.y >= v.bottom) return false;
    const auto x = static_cast<int64_t>(p.x) - v.left;
    const auto y = static_cast<int64_t>(p.y) - v.top;
    // Pick an integer inside the complete inverse interval. Rounding a
    // floating center down can fall into the preceding pixel for widths >32K.
    const auto center = [](int64_t index, int64_t extent) noexcept {
        const auto first = (index * 65536 + extent - 1) / extent;
        const auto last = ((index + 1) * 65536 - 1) / extent;
        return static_cast<LONG>((first + last) / 2);
    };
    out.x = center(x, w);
    out.y = center(y, h);
    return true;
}

inline bool high_surrogate(wchar_t c) noexcept { return c >= 0xd800 && c <= 0xdbff; }

inline bool valid_text(std::wstring_view text) noexcept {
    if (text.empty() || text.size() > 64) return false;
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = text[i];
        if (c < 0x20 || (c >= 0x7f && c < 0xa0) || c == 0x2028 || c == 0x2029 ||
            c == 0xfffe || c == 0xffff) return false;
        if (high_surrogate(c)) {
            ++i;
            if (i == text.size() || text[i] < 0xdc00 || text[i] > 0xdfff) return false;
        } else if (c >= 0xdc00 && c <= 0xdfff) return false;
    }
    return true;
}

inline WORD canonical(WORD k) noexcept {
    if (k == VK_LCONTROL || k == VK_RCONTROL) return VK_CONTROL;
    if (k == VK_LSHIFT || k == VK_RSHIFT) return VK_SHIFT;
    return k;
}

inline bool escape_modifier(WORD k) noexcept {
    return k == VK_CONTROL || k == VK_SHIFT;
}

inline bool allowed_key(WORD k) noexcept {
    if ((k >= '0' && k <= '9') || (k >= 'A' && k <= 'Z') ||
        (k >= VK_NUMPAD0 && k <= VK_DIVIDE) || (k >= VK_F1 && k <= VK_F12) ||
        (k >= VK_PRIOR && k <= VK_DOWN) || (k >= VK_OEM_1 && k <= VK_OEM_3) ||
        (k >= VK_OEM_4 && k <= VK_OEM_8)) return true;
    switch (k) {
    case VK_BACK: case VK_TAB: case VK_RETURN: case VK_SHIFT: case VK_CONTROL:
    case VK_ESCAPE: case VK_SPACE: case VK_INSERT: case VK_DELETE: case VK_OEM_102:
        return true;
    default:
        return false;
    }
}

inline bool extended_key(WORD k, bool hint) noexcept {
    // Only the keypad Enter distinction depends on the peer. Do not let an
    // arbitrary extended-key flag change which local key is eventually released.
    return (k == VK_RETURN && hint) || (k >= VK_PRIOR && k <= VK_DOWN) ||
           k == VK_INSERT || k == VK_DELETE || k == VK_DIVIDE;
}

inline bool is_button_down(InputOp op) noexcept {
    return op == InputOp::LeftDown || op == InputOp::RightDown || op == InputOp::MiddleDown;
}
inline WORD button_for(InputOp op) noexcept {
    switch (op) {
    case InputOp::LeftDown: case InputOp::LeftUp: return VK_LBUTTON;
    case InputOp::RightDown: case InputOp::RightUp: return VK_RBUTTON;
    case InputOp::MiddleDown: case InputOp::MiddleUp: return VK_MBUTTON;
    default: return 0;
    }
}

// The production endpoint is private to guard.cpp. The test endpoint is a
// separate translation unit with no SendInput or capture paths.
template<class Host>
class Policy final {
public:
    explicit Policy(Host& host) noexcept : host_(host) {}
    ~Policy() { revoke(); }
    Policy(const Policy&) = delete;
    Policy& operator=(const Policy&) = delete;

    bool grant(RECT monitor, Permissions p, HWND hud, bool hotkey,
               uint64_t session, uint64_t generation) noexcept {
        const bool clean = clear_held();
        close();
        POINT ignore{};
        if (!clean || !hotkey || !hud || !p.view || (!p.mouse && !p.keyboard) ||
            !session || !generation || !to_pixel(monitor, 0, 0, ignore)) return false;
        if (!host_.start(monitor, hud)) { host_.stop(); return false; }
        open_ = true;
        if (!host_.healthy()) { revoke(); return false; }
        monitor_ = monitor;
        permissions_ = p;
        session_ = session;
        generation_ = generation;
        last_tick_ = host_.now();
        blocked_until_ = last_tick_ + local_pause_ms;
        return true;
    }
    [[nodiscard]] bool active() const noexcept { return open_; }

    void release() noexcept {
        if (!clear_held()) close(); // no further control after failed key-up
    }
    void revoke() noexcept {
        clear_held();
        close();
    }

    void tick() noexcept {
        if (!open_) return;
        const auto now = host_.now();
        if (now - last_tick_ > worker_deadline_ms || !host_.healthy()) { revoke(); return; }
        last_tick_ = now;
        if (host_.local_activity()) { host_priority(now); return; }
        if (any_held() && (now - held_since_ >= max_hold_ms || now - last_event_ >= idle_up_ms ||
            (keyboard_target_ && host_.focus() != keyboard_target_) ||
            (drag_target_ && !host_.drag_valid(drag_target_)))) {
            host_priority(now);
        }
    }

    bool deliver(const InputEvent& e) noexcept {
        if (!open_ || e.session != session_ || e.monitor != generation_) return false;
        tick();
        if (!open_) return false;
        if (e.op == InputOp::Release) { release(); return open_; }
        if (last_tick_ < blocked_until_) return false;
        const bool held_before = any_held();
        bool ok = false;
        switch (e.op) {
        case InputOp::KeyDown: case InputOp::KeyUp:
            if (permissions_.keyboard) ok = key(e);
            break;
        case InputOp::Text:
            if (permissions_.keyboard) ok = text(e.text);
            break;
        case InputOp::LeftDown: case InputOp::LeftUp: case InputOp::MiddleDown:
        case InputOp::MiddleUp: case InputOp::RightDown: case InputOp::RightUp:
        case InputOp::Move: case InputOp::Wheel: case InputOp::HWheel:
            if (permissions_.mouse) ok = mouse(e);
            break;
        default: break;
        }
        if (!ok) {
            // A rejected up must never strand the paired down.
            if (open_ && any_held()) release();
            return false;
        }
        last_event_ = last_tick_;
        if (!held_before && any_held()) held_since_ = last_tick_;
        return true;
    }

private:
    static constexpr uint64_t local_pause_ms = 900;
    static constexpr uint64_t worker_deadline_ms = 1500;
    static constexpr uint64_t idle_up_ms = 3000;
    static constexpr uint64_t max_hold_ms = 30000;

    [[nodiscard]] bool any_held() const noexcept { return button_ || key_count_; }
    void host_priority(uint64_t now) noexcept {
        blocked_until_ = now + local_pause_ms;
        release();
    }
    void close() noexcept {
        if (open_) host_.stop();
        open_ = false;
        permissions_ = {};
        session_ = generation_ = 0;
    }
    bool clear_held() noexcept {
        bool ok = true;
        if (button_) {
            if (!host_.button(button_, false)) ok = false;
            button_ = 0;
        }
        // Reverse press order, and only the addresses successfully pressed here.
        while (key_count_) {
            const WORD k = order_[--key_count_];
            if (!host_.key(k, keys_[k] == 2, false)) ok = false;
            keys_[k] = 0;
        }
        drag_target_ = keyboard_target_ = nullptr;
        return ok;
    }
    bool ready(WORD key_to_press = 0) noexcept {
        if (!host_.healthy()) { revoke(); return false; }
        if (host_.local_activity() ||
            host_.busy(button_, keys_[VK_CONTROL] != 0, keys_[VK_SHIFT] != 0, key_to_press)) {
            host_priority(host_.now());
            return false;
        }
        return true;
    }
    bool failed() noexcept { revoke(); return false; }
    bool key(const InputEvent& e) noexcept {
        const auto k = canonical(e.key);
        if (!allowed_key(k)) return false;
        const bool down = e.op == InputOp::KeyDown;
        const HWND target = host_.focus();
        if (!target || (keyboard_target_ && target != keyboard_target_) ||
            (drag_target_ && target != drag_target_)) return false;
        if (down) {
            if ((k == VK_ESCAPE && (keys_[VK_CONTROL] || keys_[VK_SHIFT])) ||
                (escape_modifier(k) && keys_[VK_ESCAPE])) return false;
            if (keys_[k]) return true; // repeated message; do not synthesize another press
            if (key_count_ == order_.size()) return false;
            const bool ext = extended_key(k, e.extended);
            if (!ready(k) || host_.focus() != target) return false;
            if (!host_.key(k, ext, true)) return failed();
            keys_[k] = ext ? 2 : 1;
            order_[key_count_++] = k;
            keyboard_target_ = target;
        } else {
            if (!keys_[k] || !ready() || host_.focus() != target) return false;
            if (!host_.key(k, keys_[k] == 2, false)) return failed();
            keys_[k] = 0;
            for (size_t i = 0; i < key_count_; ++i) {
                if (order_[i] != k) continue;
                for (size_t j = i + 1; j < key_count_; ++j) order_[j-1] = order_[j];
                --key_count_;
                break;
            }
            if (!key_count_) keyboard_target_ = nullptr;
        }
        return true;
    }
    bool text(std::wstring_view value) noexcept {
        if (!valid_text(value) || any_held()) return false;
        const HWND target = host_.focus();
        if (!target) return false;
        for (size_t i = 0; i < value.size();) {
            const size_t length = high_surrogate(value[i]) ? 2u : 1u;
            if (!ready() || host_.focus() != target) return false;
            if (!host_.text(value.substr(i, length))) return failed();
            i += length;
        }
        return true;
    }
    bool mouse(const InputEvent& e) noexcept {
        const bool wheel = e.op == InputOp::Wheel || e.op == InputOp::HWheel;
        if (wheel && (e.delta == 0 || e.delta < -1200 || e.delta > 1200)) return false;
        const WORD button = button_for(e.op);
        const bool down = is_button_down(e.op);
        if (button && (down ? button_ != 0 : button_ != button)) return false;
        POINT pos{};
        if (!to_pixel(monitor_, e.x, e.y, pos)) return false;
        bool hit_hud{};
        HWND target = host_.pointer_target(pos, drag_target_, wheel || key_count_ != 0, &hit_hud);
        // Only motion without held keys may ask the host to move its bar.
        // An existing drag must still pass its owner and capture checks. Never
        // click through, replay an action, or trust the newly exposed target.
        if (!target && hit_hud && e.op == InputOp::Move && !key_count_ && ready() &&
            host_.avoid_hud(pos, drag_target_, generation_))
            target = host_.pointer_target(pos, drag_target_, false);
        if (!target || (keyboard_target_ && keyboard_target_ != target) || !ready()) return false;
        if (!host_.move(pos)) return failed();
        if (e.op == InputOp::Move) return true;
        if (!ready()) return false;
        if (!host_.cursor_matches(pos)) {
            // SendInput queues a move. Give Windows one scheduling opportunity
            // only on mismatch; never spin, sleep, queue a late click or trust
            // movement alone. Recheck host priority, revocation and the hit.
            std::this_thread::yield();
            if (!ready() || !host_.cursor_matches(pos)) return false;
        }
        if (host_.pointer_target(pos, drag_target_, wheel || key_count_ != 0) != target)
            return false;
        if (wheel) {
            if (!host_.wheel(e.op == InputOp::HWheel, e.delta)) return failed();
            return true;
        }
        if (!host_.button(button, down)) return failed();
        button_ = down ? button : 0;
        drag_target_ = down ? target : nullptr;
        return true;
    }

    Host& host_;
    RECT monitor_{};
    Permissions permissions_{};
    uint64_t session_{}, generation_{}, last_tick_{}, blocked_until_{};
    uint64_t last_event_{}, held_since_{};
    HWND keyboard_target_{}, drag_target_{};
    std::array<uint8_t, 256> keys_{};
    std::array<WORD, 16> order_{};
    size_t key_count_{};
    WORD button_{};
    bool open_{};
};
} // namespace sher::input_detail
