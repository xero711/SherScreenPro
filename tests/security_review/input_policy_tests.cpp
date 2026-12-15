// This target intentionally does not link guard.cpp. No windows are opened,
// no desktop is read, and no keys, clicks or clipboard events reach Windows.
#include "input/targets.h"
#include "input/activity.h"
#include "input/hud_avoidance.h"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace sher;
using namespace sher::input_detail;

uint64_t checks{};
void check(bool ok, const char* expression, int line) {
    ++checks;
    if (!ok) {
        std::cerr << "check failed at line " << line << ": " << expression << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check(!!(x), #x, __LINE__)

HWND fake_handle(uintptr_t id) { return reinterpret_cast<HWND>(id); }
const HWND fixture_hud = fake_handle(1), app = fake_handle(2), other = fake_handle(3);
constexpr RECT display{-2560, -544, 0, 896};
constexpr Permissions both{true, false, true, true, false};
constexpr uint64_t session_id = 43, fixture_generation = 88;

struct Action {
    WORD key{};
    bool extended{}, down{};
};
struct Fixture {
    uint64_t time{500};
    std::atomic<uint64_t> gate{1};
    Epoch epoch{&gate, 1};
    bool close_after_move{}, close_after_text{};
    bool can_start{true}, ok{true}, local{}, held_local{}, drag_ok{true};
    bool move_ok{true}, cursor_ok{true}, send_ok{true}, up_ok{true};
    bool local_on_move{}, change_on_move{}, focus_change_on_text{};
    bool horizontal{}, local_escape{}, local_on_probe{}, resize_on_probe{}, revoke_on_probe{};
    int cursor_lag{}, probes{}, hud_requests{};
    bool hud_hit{}, hud_stays{}, hud_timeout{}, local_on_hud{}, revoke_on_hud{};
    int starts{}, stops{}, last_delta{}, moves{}, wheel_count{}, busy_count{};
    HWND foreground{app}, at{app}, capture{};
    TargetKind kind{TargetKind::Application};
    RECT frame{display};
    PressOwner press{};
    POINT pixel{};
    std::vector<Action> keys, buttons;
    std::vector<std::wstring> scalars;

    bool start(RECT, HWND) { ++starts; return can_start; }
    void stop() { ++stops; }
    uint64_t now() const { return time; }
    bool healthy() const { return ok && epoch.current(); }
    bool local_activity() { return std::exchange(local, false); }
    bool busy(WORD, bool, bool, WORD to_press) {
        ++busy_count;
        return held_local || (local_escape && escape_modifier(to_press));
    }
    HWND focus() const { return target_bounds(kind, display, frame, true) ? foreground : nullptr; }
    bool drag_valid(HWND target) {
        return drag_ok && target_bounds(kind, display, frame, false) &&
               (press.valid(kind, target, foreground, capture) ||
                press.pending(kind, target, foreground, capture, at, pixel, nullptr, time));
    }
    bool avoid_hud(POINT, HWND, uint64_t generation) {
        ++hud_requests;
        if (!hud_hit || generation != fixture_generation || hud_timeout) return false;
        if (local_on_hud) local = true;
        if (revoke_on_hud) ++gate;
        hud_hit = hud_stays;
        return true;
    }
    HWND pointer_target(POINT p, HWND dragging, bool require_focus, bool* hit_hud = nullptr) const {
        if (hud_hit) {
            if (hit_hud) *hit_hud = true;
            return nullptr;
        }
        if (p.x < display.left || p.y < display.top || p.x >= display.right || p.y >= display.bottom ||
            (capture && capture != dragging) || !target_bounds(kind, display, frame, require_focus))
            return nullptr;
        if (dragging && foreground != dragging && kind == TargetKind::Application &&
            !press.pending(kind, dragging, foreground, capture, at, pixel, &p, time)) return nullptr;
        return require_focus && foreground != at ? nullptr : at;
    }
    bool move(POINT p) {
        ++moves;
        pixel = p;
        if (local_on_move) local = true;
        if (close_after_move) ++gate;
        if (change_on_move) at = other;
        return move_ok;
    }
    bool cursor_matches(POINT p) {
        ++probes;
        if (cursor_lag > 0) {
            --cursor_lag;
            if (local_on_probe) local = true;
            if (resize_on_probe) frame.right += 1;
            if (revoke_on_probe) ++gate;
            return false;
        }
        return cursor_ok && pixel.x == p.x && pixel.y == p.y;
    }
    bool key(WORD k, bool ext, bool down) {
        keys.push_back({k, ext, down});
        return down ? send_ok : up_ok;
    }
    bool button(WORD k, bool down) {
        press = {down ? foreground : nullptr, pixel, time};
        buttons.push_back({k, false, down});
        return down ? send_ok : up_ok;
    }
    bool text(std::wstring_view scalar) {
        scalars.emplace_back(scalar);
        if (focus_change_on_text) foreground = other;
        if (close_after_text) ++gate;
        return send_ok;
    }
    bool wheel(bool h, int32_t amount) {
        ++wheel_count;
        horizontal = h;
        last_delta = amount;
        return send_ok;
    }
};
using Guard = Policy<Fixture>;

InputEvent event(InputOp op, WORD key = 0) {
    InputEvent e{};
    e.op = op;
    e.key = key;
    e.session = session_id;
    e.monitor = fixture_generation;
    e.x = 0.5f;
    e.y = 0.5f;
    return e;
}
void enable(Guard& g, Fixture& h, Permissions permissions = both) {
    CHECK(g.grant(display, permissions, fixture_hud, true, session_id, fixture_generation));
    CHECK(g.active());
    h.time += 900;
}
void geometry() {
    CHECK(inside(display, display));
    CHECK(inside(display, {-2560, -544, -2559, -543}));
    CHECK(!inside(display, {-2560, -544, 1, 896}));
    CHECK(!inside(display, {-2560, -544, -2560, -543}));
    CHECK(!inside(display, {-2560, -545, -2559, -543}));
    POINT p{}, absolute{};
    CHECK(to_pixel(display, 0, 0, p) && p.x == -2560 && p.y == -544);
    CHECK(to_pixel(display, 1, 1, p) && p.x == -1 && p.y == 895);
    CHECK(to_pixel(display, 0.5f, 0.5f, p) && p.x == -1280 && p.y == 176);
    CHECK(to_pixel({-20, -30, -19, -29}, 1, 1, p) && p.x == -20 && p.y == -30);
    CHECK(to_pixel({0, 0, 1080, 1920}, 1, 1, p) && p.x == 1079 && p.y == 1919);
    CHECK(!to_pixel({0, 0, 0, 10}, 0, 0, p));
    CHECK(!to_pixel({LONG_MIN, LONG_MIN, LONG_MAX, LONG_MAX}, 0, 0, p));
    CHECK(!to_absolute({0, 0, 65537, 1}, {1, 0}, absolute));
    CHECK(!to_absolute(display, {0, 0}, absolute));
    for (const auto bad : { -0.001f, 1.0001f, std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
        CHECK(!to_pixel(display, bad, 0, p));
        CHECK(!to_pixel(display, 0, bad, p));
    }
    for (const int w : {1, 2, 17, 719, 1280, 1440, 1920, 2560, 3840, 4480, 7680, 15360, 32768, 32769, 40000, 49153, 65000, 65535, 65536}) {
        const RECT v{-3751, -289, -3751 + w, -289 + w};
        bool exact = true;
        for (int i = 0; i < w; ++i) {
            const POINT point{v.left + i, v.top + (w - 1) - i};
            if (!to_absolute(v, point, absolute) || absolute.x < 0 || absolute.x > 65535 ||
                absolute.y < 0 || absolute.y > 65535 ||
                (int64_t{absolute.x} * w / 65536) != i ||
                (int64_t{absolute.y} * w / 65536) != (w - 1) - i) exact = false;
        }
        CHECK(exact);
    }
}
void sharing_bar() {
    constexpr RECT work{-2560, -544, 0, 848};
    constexpr POINT cursor{-2500, 50};
    RECT destination{};
    for (const int dpi : {96, 120, 144, 192}) {
        for (const int width : {294, 760}) {
            const LONG w = (width * dpi + 48) / 96;
            const LONG h = (56 * dpi + 48) / 96;
            const LONG x = display.left + (display.right - display.left - w) / 2;
            const LONG y = display.top + (10 * dpi + 48) / 96;
            const RECT bar{x, y, x + w, y + h};
            const POINT first{x, y}, last{x + w - 1, y + h - 1};
            CHECK(hud_destination(display, work, bar, first, cursor, destination));
            CHECK(inside(work, destination) && destination.top >= bar.bottom &&
                  destination.left == bar.left && destination.right == bar.right &&
                  destination.bottom - destination.top == h);
            CHECK(hud_destination(display, work, bar, last, cursor, destination));
            const RECT bottom = destination;
            const POINT lower{bottom.left, bottom.top};
            CHECK(hud_destination(display, work, bottom, lower, cursor, destination));
            CHECK(destination.bottom <= bottom.top && inside(work, destination));
            CHECK(hud_destination(display, work, bar, first, lower, destination));
            CHECK(!hud_contains(destination, lower) && !hud_contains(destination, first));
            CHECK(!hud_destination(display, work, bar, first, last, destination));
            CHECK(!hud_destination(display, work, bar, {bar.right,y}, cursor, destination));
            CHECK(!hud_destination(display, work, bar, {x,bar.bottom}, cursor, destination));
        }
    }
    CHECK(!hud_destination(display, display, display, {-2,0}, cursor, destination));
    CHECK(!hud_destination(display, {-2561,-544,0,847}, display, {-2,0}, cursor, destination));
    CHECK(!hud_destination(display, work, {-2561,-540,0,-500}, {-2,-520}, cursor, destination));
    CHECK(!hud_destination(display, work, {}, {-2,-520}, cursor, destination));
    CHECK(!hud_monitor({LONG_MIN, 0, LONG_MAX, 1}));
    CHECK(!hud_monitor({0, 0, 65537, 1}));
    POINT decoded{};
    LPARAM data{};
    constexpr RECT extreme{LONG_MIN, LONG_MAX-65536, LONG_MIN+65536, LONG_MAX};
    for (const POINT point : {POINT{extreme.left,extreme.top}, {extreme.right-1,extreme.bottom-1}}) {
        CHECK(pack_hud_point(extreme, point, 0xfffffffdU, data));
        CHECK(unpack_hud_point(extreme, data, 0, decoded));
        CHECK(decoded.x == point.x && decoded.y == point.y);
        CHECK(!unpack_hud_point(extreme, data, hud_wait_ms, decoded));
        CHECK(!unpack_hud_point(extreme, data, 0xfffffffcU, decoded));
    }
    CHECK(!pack_hud_point(display, {display.right,display.top}, 1, data));
    CHECK(!pack_hud_point({}, cursor, 1, data));
    CHECK(!unpack_hud_point(display, data, 0, decoded));

    Fixture h;
    Guard g(h);
    enable(g, h);
    const auto move = event(InputOp::Move);
    h.hud_hit = true;
    for (const auto op : {InputOp::LeftDown, InputOp::MiddleDown, InputOp::RightDown,
                          InputOp::Wheel, InputOp::HWheel}) {
        auto e = event(op);
        e.delta = 120;
        CHECK(!g.deliver(e));
    }
    auto stale = move;
    ++stale.monitor;
    CHECK(!g.deliver(stale));
    CHECK(g.deliver(event(InputOp::KeyDown, VK_SHIFT)));
    CHECK(!g.deliver(move) && !h.keys.back().down);
    h.local = true;
    CHECK(!g.deliver(move));
    h.time += 899;
    CHECK(!g.deliver(move));
    ++h.time;
    CHECK(!h.hud_requests && !h.moves && !h.wheel_count && h.buttons.empty());
    CHECK(g.deliver(move) && h.hud_requests == 1 && h.moves == 1);
    CHECK(g.deliver(event(InputOp::LeftDown)));
    h.hud_hit = true;
    CHECK(g.deliver(move) && h.hud_requests == 2 && h.moves == 3);
    CHECK(g.deliver(event(InputOp::LeftUp)));
    CHECK(h.buttons.size() == 2 && !h.buttons.back().down);
    const int moves = h.moves;
    h.hud_hit = h.hud_timeout = true;
    CHECK(!g.deliver(move) && h.hud_requests == 3);
    h.hud_timeout = false;
    h.hud_stays = true; // The reply itself is never an authorization.
    CHECK(!g.deliver(move) && h.hud_requests == 4);
    h.hud_stays = false;
    h.frame.right += 1; // Application newly exposed across another monitor.
    CHECK(!g.deliver(move) && h.hud_requests == 5);
    CHECK(!g.deliver(move) && h.hud_requests == 5);
    h.frame = display;
    h.hud_hit = h.local_on_hud = true;
    CHECK(!g.deliver(move) && h.hud_requests == 6);
    h.local_on_hud = false;
    h.time += 900;
    h.hud_hit = h.revoke_on_hud = true;
    CHECK(!g.deliver(move) && h.hud_requests == 7);
    CHECK(!g.active() && h.moves == moves && h.buttons.size() == 2);

    // Losing ownership while crossing a bar cannot replay the drag or leave
    // a held button behind. A foreign capture and denied target stay blocked.
    for (const int reason : {0, 1, 2, 3}) {
        Fixture drag;
        Guard policy(drag);
        enable(policy, drag);
        CHECK(policy.deliver(event(InputOp::LeftDown)));
        drag.hud_hit = true;
        if (reason == 0) drag.revoke_on_hud = true;
        if (reason == 1) drag.local_on_hud = true;
        if (reason == 2) drag.capture = other;
        if (reason == 3) drag.hud_timeout = true;
        CHECK(!policy.deliver(move));
        CHECK(drag.moves == 1 && drag.buttons.size() == 2 && !drag.buttons.back().down);
        CHECK(drag.hud_requests == (reason == 2 ? 0 : 1));
        CHECK(!policy.deliver(event(InputOp::LeftUp)) && drag.buttons.size() == 2);
    }
    Fixture invalid;
    Guard blocked(invalid);
    enable(blocked, invalid);
    invalid.kind = TargetKind::Deny;
    invalid.hud_hit = true;
    CHECK(!blocked.deliver(move) && invalid.hud_requests == 1 && !invalid.moves);
    CHECK(!blocked.deliver(event(InputOp::LeftDown)) && invalid.buttons.empty());
}

void desktop_targets() {
    constexpr DWORD shell = 42, me = 11, untrusted = 37;
    constexpr auto deny = TargetKind::Deny, desktop = TargetKind::Desktop;
    constexpr auto application = TargetKind::Application, taskbar = TargetKind::Taskbar;
    CHECK(target_kind(L"Progman", shell, me, shell, true, false) == desktop);
    CHECK(target_kind(L"WorkerW", shell, me, shell, false, false) == desktop);
    CHECK(target_kind(L"CabinetWClass", shell, me, shell, false, false) == application);
    CHECK(target_kind(L"Explorer", untrusted, me, shell, false, false) == application);
    CHECK(target_kind(L"Shell_TrayWnd", shell, me, shell, false, false) == taskbar);
    CHECK(target_kind(L"Shell_SecondaryTrayWnd", shell, me, shell, false, false) == taskbar);
    CHECK(target_kind(L"Progman", shell, me, shell, false, false) == deny);
    CHECK(target_kind(L"Unknown", shell, me, shell, true, false) == deny);
    CHECK(target_kind(L"#32769", shell, me, shell, false, false) == deny);
    CHECK(target_kind(L"WorkerW", shell, me, shell, false, true) == deny);
    CHECK(target_kind(L"WorkerW", 0, me, 0, false, false) == deny);
    CHECK(target_kind(L"SherScreenPro.SharingBar", me, me, shell, false, false) == deny);
    CHECK(target_kind(L"", shell, me, shell, false, false) == deny);
    CHECK(target_kind(std::wstring(256, L'X'), shell, me, shell, false, false) == deny);
    for (const auto* name : {L"Progman", L"wOrKeRw", L"Shell_TrayWnd", L"Shell_secondaryTrayWnd"}) {
        CHECK(target_kind(name, untrusted, me, shell, false, false) == deny);
        CHECK(target_kind(name, shell, me, 0, false, false) == deny);
        CHECK(target_kind(name, me, me, me, false, false) == deny);
    }

    constexpr RECT combined{-2560, -544, 1920, 1080}, secondary_bar{-2560, 848, 0, 896};
    constexpr RECT straddles{-2559, -540, 1, 896}, next_display{0, 0, 1920, 1080};
    for (const bool focus : {false, true}) {
        CHECK(!target_bounds(deny, display, display, focus));
        CHECK(target_bounds(application, display, display, focus));
        CHECK(target_bounds(desktop, display, display, focus));
        CHECK(target_bounds(taskbar, display, secondary_bar, focus));
        CHECK(!target_bounds(taskbar, display, combined, focus));
        CHECK(!target_bounds(application, display, combined, focus));
        CHECK(!target_bounds(desktop, display, straddles, focus));
        CHECK(!target_bounds(desktop, display, next_display, focus));
        CHECK(!target_bounds(desktop, {}, combined, focus));
        CHECK(!target_bounds(application, display, {}, focus));
    }
    CHECK(target_bounds(desktop, display, combined, false));
    CHECK(!target_bounds(desktop, display, combined, true));

    // Existing foreground may remain active for an Explorer surface but
    // never allow capture by another window or an unrelated focus switch.
    PressOwner press{other};
    CHECK(!press.valid(application, app, other, nullptr));
    CHECK(!press.valid(desktop, app, nullptr, nullptr));
    CHECK(!press.valid(desktop, app, other, other));
    CHECK(!press.valid(taskbar, app, fixture_hud, nullptr));
    CHECK(press.valid(desktop, app, other, app));
    CHECK(press.valid(taskbar, app, app, nullptr));
    CHECK(!press.valid(taskbar, app, other, nullptr));

    for (const auto kind : {desktop, taskbar}) {
        Fixture h;
        Guard g(h);
        enable(g,h);
        h.foreground = other;
        h.frame = kind == desktop ? combined : secondary_bar;
        h.kind = kind;
        auto down = event(InputOp::LeftDown);
        down.y = 1.f;
        auto move = down; move.op = InputOp::Move;
        auto up = down; up.op = InputOp::LeftUp;
        for (int attempt = 0; attempt < 2; ++attempt) {
            CHECK(g.deliver(down));
            h.capture = app;
            g.tick();
            CHECK(g.deliver(move));
            CHECK(g.deliver(up));
            h.capture = nullptr;
        }
        CHECK(h.buttons.size() == 4 && !h.buttons.back().down);
        auto wheel = down; wheel.op = InputOp::Wheel; wheel.delta = -120;
        CHECK(!g.deliver(wheel)); // still requires matching foreground and approved bounds
        h.foreground = app;
        if (kind == desktop) {
            CHECK(!g.deliver(wheel));
            CHECK(!g.deliver(event(InputOp::KeyDown, 'A')));
            CHECK(h.keys.empty() && h.wheel_count == 0);
        }
        CHECK(g.deliver(down));
        h.capture = other;
        g.tick();
        CHECK(!h.buttons.back().down && g.active());
        CHECK(!g.deliver(move));
        h.time += 900;
        h.capture = nullptr;
        h.frame = next_display;
        CHECK(!g.deliver(down));
        h.frame = display;
        CHECK(g.deliver(down));
        h.local = true;
        g.tick();
        CHECK(!h.buttons.back().down && !g.deliver(move));
        h.time += 900;
        CHECK(g.deliver(move));
    }

    Fixture h;
    Guard g(h);
    enable(g,h);
    h.kind = desktop;
    h.frame = combined;
    CHECK(g.deliver(event(InputOp::Move)));
    h.kind = application;
    CHECK(!g.deliver(event(InputOp::Move)));
    h.frame = display;
    CHECK(g.deliver(event(InputOp::KeyDown, VK_SHIFT)));
    h.frame = combined;
    h.kind = desktop;
    CHECK(!g.deliver(event(InputOp::LeftDown)));
    CHECK(h.buttons.empty() && !h.keys.back().down);
}
void routing() {
    constexpr DWORD shell = 42, me = 11, foreign = 37;
    for (const auto kind : {TargetKind::Desktop, TargetKind::Taskbar, TargetKind::Popup}) {
        CHECK(child_process(kind, shell, shell, me));
        CHECK(!child_process(kind, shell, foreign, me));
        CHECK(!child_process(kind, shell, me, me));
        CHECK(!child_process(kind, shell, 0, me));
    }
    CHECK(!child_process(TargetKind::Deny, shell, shell, me));
    CHECK(child_process(TargetKind::Application, shell, foreign, me));
    CHECK(!child_process(TargetKind::Application, shell, me, me));
    CHECK(target_kind(L"#32768", foreign, me, shell, false, false) == TargetKind::Popup);
    CHECK(target_bounds(TargetKind::Popup, display, display, false));
    CHECK(!target_bounds(TargetKind::Popup, display, display, true));
    CHECK(!target_bounds(TargetKind::Popup, display, {-50, -30, 10, 200}, false));

    constexpr auto popup = TargetKind::Popup;
    CHECK(dismissal(InputOp::LeftDown, app, app, other, popup, false, nullptr));
    CHECK(!dismissal(InputOp::LeftDown, app, fixture_hud, other, popup, false, nullptr));
    CHECK(!dismissal(InputOp::LeftDown, app, app, nullptr, popup, false, nullptr));
    CHECK(!dismissal(InputOp::LeftDown, app, app, app, popup, false, nullptr));
    CHECK(!dismissal(InputOp::LeftDown, app, app, other, TargetKind::Deny, false, nullptr));
    CHECK(!dismissal(InputOp::LeftDown, app, app, other, popup, true, nullptr));
    CHECK(!dismissal(InputOp::LeftDown, app, app, other, popup, false, app));
    for (const auto op : {InputOp::RightDown, InputOp::Move, InputOp::Wheel, InputOp::KeyDown})
        CHECK(!dismissal(op, app, app, other, popup, false, nullptr));

    const auto kind = TargetKind::Application;
    for (const auto capture : {HWND{}, app, other}) {
        CHECK(popup_route(GUI_POPUPMENUMODE, other, app, kind, app, app, capture, 84, 84));
        CHECK(popup_route(GUI_INMENUMODE, other, app, TargetKind::Desktop, app, app, capture, 84, 84));
    }
    CHECK(!popup_route(0, other, app, kind, app, app, app, 84, 84));
    CHECK(!popup_route(GUI_SYSTEMMENUMODE, other, app, kind, app, app, app, 84, 84));
    CHECK(!popup_route(GUI_INMENUMODE | GUI_INMOVESIZE, other, app, kind, app, app, app, 84, 84));
    CHECK(!popup_route(GUI_INMENUMODE, other, app, TargetKind::Deny, app, app, app, 84, 84));
    CHECK(!popup_route(GUI_INMENUMODE, other, app, TargetKind::Popup, app, app, app, 84, 84));
    CHECK(!popup_route(GUI_INMENUMODE, other, app, kind, other, app, app, 84, 84));
    CHECK(!popup_route(GUI_INMENUMODE, other, app, kind, app, other, app, 84, 84));
    CHECK(!popup_route(GUI_INMENUMODE, other, app, kind, app, app, fixture_hud, 84, 84));
    CHECK(!popup_route(GUI_INMENUMODE, other, app, kind, app, app, app, 84, 87));
    CHECK(!popup_route(GUI_INMENUMODE, other, app, kind, app, app, app, 0, 0));
}

void local_metadata() {
    const INPUT_MESSAGE_SOURCE unmarked{};
    const INPUT_MESSAGE_SOURCE mouse_source{IMDT_MOUSE, IMO_INJECTED};
    const INPUT_MESSAGE_SOURCE key_source{IMDT_KEYBOARD, IMO_INJECTED};
    Activity a{};
    a.credit(RIM_TYPEMOUSE, 1, 70);
    a.credit(RIM_TYPEKEYBOARD, 2, 70);
    a.observe(RIM_TYPEKEYBOARD, false, key_source, 72);
    a.observe(RIM_TYPEMOUSE, false, mouse_source, 74);
    a.observe(RIM_TYPEKEYBOARD, false, unmarked, 75);
    CHECK(!a.pending);
    a.observe(RIM_TYPEKEYBOARD, false, unmarked, 76);
    CHECK(a.pending);
    for (const auto type : {RIM_TYPEMOUSE, RIM_TYPEKEYBOARD}) {
        a = {};
        a.credit(type, 1, 100);
        a.observe(type, false, unmarked, 100 + Activity::echo_ms);
        CHECK(a.pending);
        a = {};
        a.credit(type, 1, 100);
        a.observe(type, true, unmarked, 101);
        CHECK(a.pending);
        a = {};
        a.credit(type, 1, 100);
        a.observe(type == RIM_TYPEMOUSE ? RIM_TYPEKEYBOARD : RIM_TYPEMOUSE, false, unmarked, 101);
        CHECK(a.pending);
    }
    for (const INPUT_MESSAGE_SOURCE source : {
        INPUT_MESSAGE_SOURCE{IMDT_TOUCHPAD, IMO_UNAVAILABLE}, {IMDT_MOUSE, IMO_HARDWARE},
        {IMDT_TOUCH, IMO_UNAVAILABLE}, {IMDT_PEN, IMO_UNAVAILABLE},
        {IMDT_UNAVAILABLE, IMO_SYSTEM}, {IMDT_KEYBOARD, IMO_INJECTED}}) {
        a = {};
        a.credit(RIM_TYPEMOUSE, 10, 100);
        a.observe(RIM_TYPEMOUSE, false, source, 101);
        CHECK(a.pending && !a.mouse.count && !a.keyboard.count);
    }
    a = {};
    a.credit(RIM_TYPEMOUSE, 70, 100);
    CHECK(a.mouse.count == 64);
    a.observe(RIM_TYPEHID, false, unmarked, 101);
    CHECK(a.pending);
    for (const WORD k : std::array<WORD, 2>{VK_SHIFT, VK_CONTROL}) {
        Fixture h;
        Guard g(h);
        enable(g, h);
        h.local_escape = true;
        CHECK(!g.deliver(event(InputOp::KeyDown, k)));
        CHECK(h.keys.empty());
        h.local_escape = false;
        h.time += 900;
        CHECK(g.deliver(event(InputOp::KeyDown, k)));
        g.release();
        CHECK(!h.keys.back().down);
    }
}

void cursor_retry() {
    Fixture h;
    Guard g(h);
    enable(g,h);
    h.cursor_lag = 1;
    CHECK(g.deliver(event(InputOp::LeftDown)));
    CHECK(h.probes == 2 && h.buttons.size() == 1 && h.buttons.back().down);
    CHECK(g.deliver(event(InputOp::LeftUp)));
    CHECK(h.probes == 3 && h.buttons.size() == 2);
    h.cursor_lag = 3;
    CHECK(!g.deliver(event(InputOp::LeftDown)));
    CHECK(h.probes == 5 && h.buttons.size() == 2);
    h.cursor_lag = 1;
    h.resize_on_probe = true;
    CHECK(!g.deliver(event(InputOp::LeftDown)));
    CHECK(h.probes == 7 && h.buttons.size() == 2);
    h.resize_on_probe = false;
    h.frame = display;
    h.cursor_lag = 1;
    h.local_on_probe = true;
    CHECK(!g.deliver(event(InputOp::RightDown)));
    CHECK(h.probes == 8 && h.buttons.size() == 2 && g.active());
    h.local_on_probe = false;
    h.time += 900;
    h.cursor_lag = 1;
    h.revoke_on_probe = true;
    CHECK(!g.deliver(event(InputOp::MiddleDown)));
    CHECK(!g.active() && h.buttons.size() == 2);
}

void activation() {
    Fixture h;
    Guard g(h);
    enable(g,h);
    h.foreground = other;
    CHECK(g.deliver(event(InputOp::LeftDown)));
    h.time += 31;
    g.tick();
    CHECK(h.buttons.size() == 1 && h.buttons.back().down);
    h.foreground = app;
    CHECK(g.deliver(event(InputOp::LeftUp)));
    CHECK(g.deliver(event(InputOp::LeftDown)));
    CHECK(g.deliver(event(InputOp::LeftUp)));
    h.foreground = other;
    CHECK(g.deliver(event(InputOp::LeftDown)));
    h.time += 32;
    g.tick();
    CHECK(!h.buttons.back().down);
    h.time += 900;
    CHECK(g.deliver(event(InputOp::LeftDown)));
    auto move = event(InputOp::Move);
    move.x = 0.8f;
    CHECK(!g.deliver(move) && !h.buttons.back().down);
    CHECK(g.deliver(event(InputOp::LeftDown)));
    CHECK(!g.deliver(event(InputOp::KeyDown, 'Z')) && h.keys.empty());
    CHECK(g.deliver(event(InputOp::LeftDown)));
    auto wheel = event(InputOp::Wheel); wheel.delta = 120;
    CHECK(!g.deliver(wheel) && h.wheel_count == 0);
    CHECK(g.deliver(event(InputOp::LeftDown)));
    h.foreground = fixture_hud;
    g.tick();
    CHECK(!h.buttons.back().down);
    h.time += 900;
    h.foreground = other;
    CHECK(g.deliver(event(InputOp::LeftDown)));
    h.capture = other;
    g.tick();
    CHECK(!h.buttons.back().down);
    h.time += 900;
    h.capture = nullptr;
    CHECK(g.deliver(event(InputOp::LeftDown)));
    h.at = other;
    g.tick();
    CHECK(!h.buttons.back().down);
}
void approvals() {
    Fixture h;
    Guard g(h);
    CHECK(!g.active());
    CHECK(!g.deliver(event(InputOp::LeftDown)));
    CHECK(!g.grant(display, both, fixture_hud, false, session_id, fixture_generation));
    CHECK(!g.grant(display, both, nullptr, true, session_id, fixture_generation));
    CHECK(!g.grant(display, both, fixture_hud, true, 0, fixture_generation));
    CHECK(!g.grant(display, both, fixture_hud, true, session_id, 0));
    CHECK(!g.grant({}, both, fixture_hud, true, session_id, fixture_generation));
    CHECK(h.starts == 0);
    for (unsigned mask = 0; mask < 32; ++mask) {
        const Permissions p{(mask&1)!=0, (mask&2)!=0, (mask&4)!=0, (mask&8)!=0, (mask&16)!=0};
        const bool expected = p.view && (p.mouse || p.keyboard);
        CHECK(g.grant(display, p, fixture_hud, true, session_id, fixture_generation) == expected);
        h.time += 900;
        CHECK(g.deliver(event(InputOp::Move)) == (expected && p.mouse));
        CHECK(g.deliver(event(InputOp::KeyDown, 'A')) == (expected && p.keyboard));
        g.revoke();
        CHECK(!g.active());
    }
    CHECK(h.starts == h.stops);
    h.can_start = false;
    CHECK(!g.grant(display, both, fixture_hud, true, session_id, fixture_generation));
    CHECK(h.starts == h.stops);
    h.can_start = true;
    h.ok = false;
    CHECK(!g.grant(display, both, fixture_hud, true, session_id, fixture_generation));
    CHECK(h.starts == h.stops);
    h.ok = true;
    CHECK(g.grant(display, both, fixture_hud, true, session_id, fixture_generation));
    h.time += 899;
    CHECK(!g.deliver(event(InputOp::Move)));
    ++h.time;
    CHECK(g.deliver(event(InputOp::Move)));
    auto stale = event(InputOp::LeftDown);
    stale.session = session_id + 1;
    CHECK(!g.deliver(stale));
    stale.session = session_id;
    stale.monitor = fixture_generation + 1;
    CHECK(!g.deliver(stale));
    CHECK(h.buttons.empty());
    CHECK(!g.deliver(event(static_cast<InputOp>(255))));
    CHECK(g.deliver(event(InputOp::KeyDown, 'Z')));
    stale.op = InputOp::Release;
    CHECK(!g.deliver(stale) && h.keys.back().down);
    CHECK(g.grant(display, both, fixture_hud, true, session_id, fixture_generation + 1));
    CHECK(!h.keys.back().down);
    h.time += 900;
    CHECK(!g.deliver(event(InputOp::KeyDown, 'Z')));
    g.revoke();
    CHECK(!g.deliver(event(InputOp::Release)));
}
void keyboard() {
    Fixture h;
    Guard g(h);
    enable(g, h);
    for (const WORD k : std::array<WORD, 15>{0, VK_PACKET, VK_MENU, VK_RMENU, VK_LWIN, VK_RWIN,
        VK_APPS, VK_SLEEP, VK_LBUTTON, VK_NUMLOCK, VK_SNAPSHOT, VK_VOLUME_UP, 255, 256, 65535}) {
        CHECK(!g.deliver(event(InputOp::KeyDown, k)));
    }
    CHECK(h.keys.empty());
    h.foreground = nullptr;
    CHECK(!g.deliver(event(InputOp::KeyDown, 'A')));
    h.foreground = app;
    CHECK(g.deliver(event(InputOp::KeyDown, VK_RCONTROL)));
    CHECK(g.deliver(event(InputOp::KeyDown, VK_LSHIFT)));
    CHECK(g.deliver(event(InputOp::KeyDown, 'Z')));
    CHECK(g.deliver(event(InputOp::KeyDown, 'Z')));
    CHECK(h.keys.size() == 3);
    CHECK(g.deliver(event(InputOp::KeyUp, VK_SHIFT)));
    g.release();
    CHECK(h.keys.size() == 6);
    CHECK(h.keys[3].key == VK_SHIFT && !h.keys[3].down);
    CHECK(h.keys[4].key == 'Z' && !h.keys[4].down);
    CHECK(h.keys[5].key == VK_CONTROL && !h.keys[5].down);
    CHECK(!g.deliver(event(InputOp::KeyUp, 'Z')) && h.keys.size() == 6);
    CHECK(g.deliver(event(InputOp::KeyDown, VK_CONTROL)));
    CHECK(!g.deliver(event(InputOp::KeyDown, VK_ESCAPE)));
    CHECK(!h.keys.back().down && h.keys.back().key == VK_CONTROL);
    CHECK(g.deliver(event(InputOp::KeyDown, VK_ESCAPE)));
    CHECK(!g.deliver(event(InputOp::KeyDown, VK_CONTROL)));
    CHECK(!h.keys.back().down && h.keys.back().key == VK_ESCAPE);
    auto keypad = event(InputOp::KeyDown, VK_RETURN);
    keypad.extended = true;
    CHECK(g.deliver(keypad));
    CHECK(g.deliver(event(InputOp::KeyUp, VK_RETURN)));
    CHECK(h.keys.back().extended && !h.keys.back().down);
    CHECK(g.deliver(event(InputOp::KeyDown, VK_LEFT)));
    CHECK(h.keys.back().extended);
    CHECK(g.deliver(event(InputOp::Release)));
    CHECK(h.keys.back().extended && !h.keys.back().down);
    for (WORD k = 'A'; k <= 'P'; ++k) CHECK(g.deliver(event(InputOp::KeyDown, k)));
    CHECK(!g.deliver(event(InputOp::KeyDown, 'Q')));
    CHECK(!h.keys.back().down && h.keys.back().key == 'A');
    CHECK(g.deliver(event(InputOp::KeyDown, 'X')));
    h.foreground = other;
    g.tick();
    CHECK(!h.keys.back().down && h.keys.back().key == 'X');
    CHECK(!g.deliver(event(InputOp::KeyDown, 'D')));
}
void ime() {
    Fixture h;
    Guard g(h);
    enable(g, h);
    auto e = event(InputOp::Text);
    for (const auto& s : std::vector<std::wstring>{L"", L"line\n", L"\t", L"\x7f",
        std::wstring(1, 0xd800), std::wstring(1, 0xdc00), std::wstring(65, L'Z'),
        std::wstring(L"a\0b", 3), L"before\u2028after", std::wstring(1, 0xd800) + L"A"}) {
        e.text = s;
        CHECK(!g.deliver(e));
    }
    CHECK(h.scalars.empty());
    CHECK(valid_text(std::wstring(64, L'A')));
    e.text = L"日本語\U0001f34e";
    CHECK(g.deliver(e));
    CHECK(h.scalars.size() == 4 && h.scalars.back().size() == 2);
    CHECK(g.deliver(event(InputOp::KeyDown, VK_CONTROL)));
    CHECK(!g.deliver(e) && !h.keys.back().down && h.scalars.size() == 4);
    h.focus_change_on_text = true;
    CHECK(!g.deliver(e) && h.scalars.size() == 5);
}
void mouse() {
    Fixture h;
    Guard g(h);
    enable(g, h);
    auto down = event(InputOp::LeftDown);
    down.x = std::numeric_limits<float>::quiet_NaN();
    CHECK(!g.deliver(down));
    down.x = 1.1f;
    CHECK(!g.deliver(down));
    down.x = 1.0f;
    CHECK(!g.deliver(event(InputOp::RightUp)));
    CHECK(h.moves == 0 && h.buttons.empty());
    h.at = nullptr;
    CHECK(!g.deliver(down));
    h.at = app;
    h.cursor_ok = false;
    CHECK(!g.deliver(down) && h.buttons.empty());
    h.cursor_ok = true;
    h.change_on_move = true;
    CHECK(!g.deliver(down) && h.buttons.empty());
    h.change_on_move = false;
    h.at = app;
    h.local_on_move = true;
    CHECK(!g.deliver(down) && h.buttons.empty());
    h.local_on_move = false;
    h.time += 900;
    CHECK(g.deliver(down));
    CHECK(h.pixel.x == -1 && h.buttons.back().down);
    CHECK(g.deliver(event(InputOp::Move)));
    CHECK(g.deliver(event(InputOp::LeftUp)));
    CHECK(!h.buttons.back().down && h.buttons.back().key == VK_LBUTTON);
    CHECK(g.deliver(event(InputOp::RightDown)));
    CHECK(!g.deliver(event(InputOp::MiddleDown)));
    CHECK(!h.buttons.back().down && h.buttons.back().key == VK_RBUTTON);
    CHECK(g.deliver(event(InputOp::MiddleDown)));
    auto up = event(InputOp::MiddleUp);
    up.y = -0.01f;
    CHECK(!g.deliver(up) && !h.buttons.back().down);
    auto wheel = event(InputOp::Wheel);
    for (const int d : {0, 1201, -1201, INT_MAX, INT_MIN}) {
        wheel.delta = d;
        CHECK(!g.deliver(wheel));
    }
    wheel.delta = -120;
    h.foreground = other;
    CHECK(!g.deliver(wheel));
    h.foreground = app;
    CHECK(g.deliver(wheel) && h.last_delta == -120 && !h.horizontal);
    wheel.op = InputOp::HWheel;
    CHECK(g.deliver(wheel) && h.wheel_count == 2 && h.horizontal);
    CHECK(g.deliver(down));
    h.drag_ok = false;
    g.tick();
    CHECK(!h.buttons.back().down);
}
void invalidate() {
    Fixture h;
    Guard g(h);
    CHECK(!Epoch{}.current());
    enable(g, h);
    h.close_after_move = true;
    CHECK(!g.deliver(event(InputOp::LeftDown)));
    CHECK(!g.active() && h.buttons.empty());
    CHECK(!g.grant(display, both, fixture_hud, true, session_id, fixture_generation));
    h.close_after_move = false;
    h.epoch.expected = h.gate.load();
    enable(g, h);
    h.close_after_text = true;
    auto text = event(InputOp::Text);
    text.text = L"abc";
    CHECK(!g.deliver(text));
    CHECK(!g.active() && h.scalars.size() == 1);
    h.close_after_text = false;
    h.epoch.expected = h.gate.load();
    enable(g, h);
    CHECK(g.deliver(event(InputOp::KeyDown, VK_SHIFT)));
    CHECK(g.deliver(event(InputOp::RightDown)));
    ++h.gate;
    g.tick();
    CHECK(!g.active() && !h.keys.back().down && !h.buttons.back().down);
}
void interruption() {
    Fixture h;
    Guard g(h);
    enable(g,h);
    CHECK(g.deliver(event(InputOp::KeyDown, 'A')));
    CHECK(g.deliver(event(InputOp::LeftDown)));
    h.local = true;
    g.tick();
    CHECK(!h.keys.back().down && !h.buttons.back().down && g.active());
    h.time += 899;
    CHECK(!g.deliver(event(InputOp::Move)));
    h.time += 1;
    h.held_local = true;
    CHECK(!g.deliver(event(InputOp::Move)));
    h.held_local = false;
    h.time += 900;
    CHECK(g.deliver(event(InputOp::LeftDown)));
    for (int i = 0; i < 3; ++i) { h.time += 1000; g.tick(); }
    CHECK(!h.buttons.back().down);
    h.time += 900;
    CHECK(g.deliver(event(InputOp::KeyDown, VK_SHIFT)));
    for (int i = 0; i < 29; ++i) { h.time += 1000; CHECK(g.deliver(event(InputOp::Move))); }
    h.time += 1000;
    g.tick();
    CHECK(!h.keys.back().down && g.active());
    h.time += 900;
    CHECK(g.deliver(event(InputOp::KeyDown, 'U')));
    h.time += 1501;
    g.tick();
    CHECK(!g.active() && !h.keys.back().down);
    enable(g,h);
    CHECK(g.deliver(event(InputOp::RightDown)));
    h.ok = false;
    g.tick();
    CHECK(!g.active() && !h.buttons.back().down);
    h.ok = true;
    enable(g,h);
    h.send_ok = false;
    CHECK(!g.deliver(event(InputOp::KeyDown, VK_LEFT)) && !g.active());
    h.send_ok = true;
    enable(g,h);
    CHECK(g.deliver(event(InputOp::KeyDown, 'A')));
    h.up_ok = false;
    g.release();
    CHECK(!g.active());
    h.up_ok = true;
    enable(g,h);
    h.move_ok = false;
    CHECK(!g.deliver(event(InputOp::Move)) && !g.active());
    h.move_ok = true;
    {
        Guard in_scope(h);
        enable(in_scope,h);
        CHECK(in_scope.deliver(event(InputOp::KeyDown, VK_SHIFT)));
        CHECK(in_scope.deliver(event(InputOp::RightDown)));
    }
    CHECK(!h.keys.back().down && !h.buttons.back().down && h.starts == h.stops);
}
} // namespace

int main() {
    geometry();
    sharing_bar();
    desktop_targets();
    routing();
    local_metadata();
    cursor_retry();
    activation();
    approvals();
    keyboard();
    ime();
    mouse();
    invalidate();
    interruption();
    std::cout << "input policy: " << checks << " checks passed (fixture only, no OS input)\n";
    return 0;
}

