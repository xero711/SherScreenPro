#include "input/guard.h"
#include "input/activity.h"
#include "input/hud_avoidance.h"
#include "input/targets.h"

#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <new>

namespace sher {
namespace {
constexpr wchar_t raw_class[] = L"SherScreenPro.HostPriority.v1";

using input_detail::Activity;

LRESULT CALLBACK priority_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    } else if (message == WM_INPUT) {
        // Read only device/source metadata. Never read, retain or transmit key
        // values, pointer positions or device identifiers from the local user.
        if (auto* activity = reinterpret_cast<Activity*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
            RAWINPUTHEADER header{};
            UINT size = sizeof(header);
            const bool valid = GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_HEADER,
                &header, &size, sizeof(RAWINPUTHEADER)) == sizeof(RAWINPUTHEADER);
            INPUT_MESSAGE_SOURCE source{};
            if (valid && !header.hDevice && !GetCurrentInputMessageSource(&source)) source = {};
            activity->observe(header.dwType, !valid || header.hDevice != nullptr, source, GetTickCount64());
        }
    } else if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

bool default_desktop(HDESK desktop) noexcept {
    wchar_t name[64]{};
    DWORD bytes{};
    return desktop && GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &bytes) &&
           CompareStringOrdinal(name, -1, L"Default", -1, TRUE) == CSTR_EQUAL;
}

bool interactive() noexcept {
    if (!default_desktop(GetThreadDesktop(GetCurrentThreadId()))) return false;
    const HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!input) return false;
    const bool ok = default_desktop(input);
    CloseDesktop(input);
    return ok;
}

bool standard_user() noexcept {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD length{}, ui_access{};
    const bool ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &length)
                    && !elevation.TokenIsElevated
                    && GetTokenInformation(token, TokenUIAccess, &ui_access, sizeof(ui_access), &length)
                    && !ui_access;
    CloseHandle(token);
    return ok;
}

bool visible(HWND window) noexcept {
    DWORD cloaked{};
    return window && IsWindowVisible(window) && !IsIconic(window) &&
           SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
           !cloaked;
}

HWND root_of(HWND window) noexcept { return window ? GetAncestor(window, GA_ROOT) : nullptr; }

using input_detail::TargetKind;

bool get_virtual(RECT& result) noexcept {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (w < 1 || h < 1 || w > 65536 || h > 65536 ||
        int64_t{x} + w > (std::numeric_limits<LONG>::max)() ||
        int64_t{y} + h > (std::numeric_limits<LONG>::max)()) return false;
    result = {x, y, x + w, y + h};
    return true;
}

bool registered(HWND mine, bool& mouse, bool& keyboard) noexcept {
    mouse = keyboard = false;
    RAWINPUTDEVICE registrations[32]{};
    UINT count = static_cast<UINT>(std::size(registrations));
    const UINT n = GetRegisteredRawInputDevices(registrations, &count, sizeof(RAWINPUTDEVICE));
    if (n > std::size(registrations)) return false;
    for (UINT i = 0; i < n; ++i) {
        const auto& d = registrations[i];
        if (d.usUsagePage != 1 || (d.usUsage != 2 && d.usUsage != 6)) continue;
        if (!mine || d.hwndTarget != mine) return false;
        if (d.usUsage == 2) mouse = true;
        else keyboard = true;
    }
    return true;
}

bool raw_inputs(HWND window, DWORD flags) noexcept {
    RAWINPUTDEVICE devices[]{{1, 2, flags, window}, {1, 6, flags, window}};
    return RegisterRawInputDevices(devices, static_cast<UINT>(std::size(devices)), sizeof(devices[0])) != FALSE;
}

bool send_mouse(DWORD flags, DWORD data = 0, POINT absolute = {}) noexcept {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flags;
    in.mi.mouseData = data;
    in.mi.dx = absolute.x;
    in.mi.dy = absolute.y;
    return SendInput(1, &in, sizeof(in)) == 1;
}

class NativeEndpoint final {
public:
    input_detail::Epoch ticket{};

    bool start(RECT monitor, HWND hud) noexcept {
        bool mouse{}, keyboard{};
        if (!ticket.current() || !standard_user() || !interactive() ||
            !registered(nullptr, mouse, keyboard)) return false;
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.hInstance = instance;
        wc.lpfnWndProc = priority_proc;
        wc.lpszClassName = raw_class;
        if (!RegisterClassW(&wc)) {
            if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS ||
                !GetClassInfoW(instance, raw_class, &wc) || wc.lpfnWndProc != priority_proc) return false;
        }
        monitor_ = monitor;
        display_ = MonitorFromRect(&monitor_, MONITOR_DEFAULTTONULL);
        hud_ = hud;
        hud_retry_at_ = 0;
        activity_ = {};
        healthy_until_ = 0;
        cache_ = {};
        press_ = {};
        window_ = CreateWindowExW(0, raw_class, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                  nullptr, instance, &activity_);
        if (!window_ || GetWindowLongPtrW(window_, GWLP_USERDATA) !=
                        reinterpret_cast<LONG_PTR>(&activity_)) return false;
        return raw_inputs(window_, RIDEV_INPUTSINK);
    }

    void stop() noexcept {
        if (window_) {
            bool mouse{}, keyboard{};
            if (registered(window_, mouse, keyboard) && mouse && keyboard)
                raw_inputs(nullptr, RIDEV_REMOVE);
            DestroyWindow(window_);
        }
        window_ = hud_ = nullptr;
        display_ = nullptr;
        activity_ = {};
        healthy_until_ = 0;
        cache_ = {};
        press_ = {};
    }

    [[nodiscard]] uint64_t now() const noexcept { return GetTickCount64(); }

    // A positive result is reused for 50 ms: these checks cost several calls
    // into DWM and the window manager, and run several times per input event on
    // the thread that also sends video. A failure is never cached.
    [[nodiscard]] bool healthy() const noexcept {
        const uint64_t t = GetTickCount64();
        if (healthy_until_ && t < healthy_until_ && ticket.current()) return true;   // epoch: never cached
        healthy_until_ = check_healthy() ? t + 50 : 0;
        return healthy_until_ != 0;
    }

    [[nodiscard]] bool check_healthy() const noexcept {
        bool mouse{}, keyboard{};
        DWORD pid{};
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        RECT desktop{}, hud_rect{};
        return ticket.current() && window_ && IsWindow(window_) && IsWindow(hud_) &&
               GetWindowThreadProcessId(hud_, &pid) && pid == GetCurrentProcessId() &&
               visible(hud_) && !IsHungAppWindow(hud_) && IsWindowEnabled(hud_) &&
               (GetWindowLongPtrW(hud_, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
               GetWindowRect(hud_, &hud_rect) && input_detail::inside(monitor_, hud_rect) &&
               MonitorFromRect(&hud_rect, MONITOR_DEFAULTTONULL) == display_ &&
               display_ && GetMonitorInfoW(display_, &info) && EqualRect(&monitor_, &info.rcMonitor) &&
               get_virtual(desktop) && input_detail::inside(desktop, monitor_) && interactive() &&
               registered(window_, mouse, keyboard) && mouse && keyboard;
    }

    bool local_activity() noexcept {
        MSG msg{};
        for (unsigned i = 0; i < 128 && PeekMessageW(&msg, window_, WM_INPUT, WM_INPUT, PM_REMOVE); ++i) {
            if (msg.message == WM_QUIT) {
                PostQuitMessage(static_cast<int>(msg.wParam));
                activity_.pending = true;
                break;
            }
            DispatchMessageW(&msg);
        }
        const bool result = activity_.pending;
        activity_.pending = false;
        return result;
    }

    bool busy(WORD held_button, bool ctrl, bool shift, WORD to_press) const noexcept {
        const auto down = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };
        if (down(VK_LWIN) || down(VK_RWIN) || down(VK_MENU) ||
            (!ctrl && down(VK_CONTROL)) || (!shift && down(VK_SHIFT)) ||
            (input_detail::escape_modifier(to_press) && down(VK_ESCAPE)) ||
            (to_press != 0 && down(to_press))) return true;
        for (const int b : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2})
            if (b != held_button && down(b)) return true;
        return false;
    }

    void begin_dispatch(InputOp op) noexcept {
        // Never import a motion sample's DWM result into a later action.
        op_ = op;
        if (op != InputOp::Move) cache_ = {};
    }

    HWND focus() const noexcept {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        return GetGUIThreadInfo(0, &info) ? focus_for(info) : nullptr;
    }

    bool drag_valid(HWND target) const noexcept {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        return GetGUIThreadInfo(0, &info) && drag_for(target, info);
    }

    // Only the user's visible, capture-excluded Stop bar may change anchors.
    // No cross-thread pointers, no unbounded wait, no retry of the input itself.
    bool avoid_hud(POINT pos, HWND dragging, uint64_t generation) noexcept {
        if (op_ != InputOp::Move || !generation || now() < hud_retry_at_ ||
            !check_healthy() || WindowFromPoint(pos) != hud_) return false;
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (!GetGUIThreadInfo(0, &info) || input_detail::menu_mode(info.flags) ||
            (dragging ? !drag_for(dragging, info, &pos)
                      : (info.hwndCapture || (info.flags & GUI_INMOVESIZE)))) return false;
        LPARAM data{};
        if (!input_detail::pack_hud_point(monitor_, pos, input_detail::hud_tick(), data) ||
            !ticket.current()) return false;
        hud_retry_at_ = now() + input_detail::hud_cooldown_ms;
        DWORD_PTR moved{};
        const auto sent = SendMessageTimeoutW(hud_, input_detail::hud_avoid_message,
            static_cast<WPARAM>(generation), data, SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
            input_detail::hud_wait_ms, &moved);
        // Never carry cached health or target metadata over an anchor change.
        healthy_until_ = 0;
        cache_ = {};
        return sent && moved == 1 && ticket.current();
    }

    HWND pointer_target(POINT pos, HWND dragging, bool require_focus,
                        bool* hit_hud = nullptr) const noexcept {
        RECT clip{};
        if (!PtInRect(&monitor_, pos) || MonitorFromPoint(pos, MONITOR_DEFAULTTONULL) != display_ ||
            !GetClipCursor(&clip) || !PtInRect(&clip, pos)) return nullptr;
        const HWND leaf = WindowFromPoint(pos);
        if (leaf && leaf == hud_) {
            if (hit_hud) *hit_hud = true;
            return nullptr;
        }
        const HWND target = root_of(leaf);
        const auto kind = allowed(target, require_focus);
        if (!related(leaf, target, kind)) return nullptr;
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (!GetGUIThreadInfo(0, &info)) return nullptr;
        if (kind == TargetKind::Popup) {
            if (require_focus || (dragging && dragging != target) || !popup_for(target, info)) return nullptr;
        } else if (input_detail::menu_mode(info.flags)) {
            const HWND popup = root_of(info.hwndCapture);
            if (!input_detail::dismissal(op_, target, root_of(info.hwndMenuOwner), popup,
                                         allowed(popup, false), require_focus, dragging) ||
                !popup_for(popup, info)) return nullptr;
        } else if ((!dragging && (info.hwndCapture || (info.flags & GUI_INMOVESIZE))) ||
                   (dragging && !drag_for(dragging, info, &pos)) ||
                   (require_focus && focus_for(info) != target)) return nullptr;
        verified_point_ = pos;
        return target;
    }

    bool cursor_matches(POINT pos) const noexcept {
        POINT actual{};
        return GetCursorPos(&actual) && actual.x == pos.x && actual.y == pos.y;
    }

    bool move(POINT pos) const noexcept {
        RECT desktop{};
        POINT absolute{};
        if (!get_virtual(desktop) || !input_detail::to_absolute(desktop, pos, absolute)) return false;
        if (cursor_matches(pos)) return true;
        return interactive() && ticket.current() &&
               injected(send_mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, 0, absolute));
    }

    bool button(WORD k, bool down) const noexcept {
        if (!interactive()) return false;
        press_ = {};
        if (down) {
            press_.previous = GetForegroundWindow();
            if (!cursor_matches(verified_point_)) return false;
            press_.point = verified_point_;
            press_.started = now();
            if (!ticket.current()) return false;
        }
        switch (k) {
        case VK_LBUTTON: return injected(send_mouse(down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP));
        case VK_RBUTTON: return injected(send_mouse(down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP));
        case VK_MBUTTON: return injected(send_mouse(down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP));
        default: return false;
        }
    }

    bool wheel(bool horizontal, int32_t amount) const noexcept {
        return interactive() && ticket.current() &&
               injected(send_mouse(horizontal ? MOUSEEVENTF_HWHEEL : MOUSEEVENTF_WHEEL, static_cast<DWORD>(amount)));
    }

    bool key(WORD k, bool extended, bool down) const noexcept {
        if (!interactive() || (down && !ticket.current())) return false;
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = k;
        in.ki.dwFlags = (extended ? KEYEVENTF_EXTENDEDKEY : 0u) | (down ? 0u : KEYEVENTF_KEYUP);
        return injected(SendInput(1, &in, sizeof(in)) == 1, RIM_TYPEKEYBOARD);
    }

    bool text(std::wstring_view scalar) const noexcept {
        if (scalar.empty() || scalar.size() > 2) return false;
        INPUT in[4]{};
        const auto count = static_cast<UINT>(scalar.size() * 2);
        for (UINT i = 0; i < count; ++i) {
            in[i].type = INPUT_KEYBOARD;
            in[i].ki.wScan = scalar[i/2];
            in[i].ki.dwFlags = KEYEVENTF_UNICODE | ((i & 1) ? KEYEVENTF_KEYUP : 0u);
        }
        if (!interactive() || !ticket.current()) return false;
        const auto sent = SendInput(count, in, sizeof(INPUT));
        activity_.credit(RIM_TYPEKEYBOARD, sent, now());
        if (sent < count && (sent & 1) && interactive())
            activity_.credit(RIM_TYPEKEYBOARD, SendInput(1, &in[sent], sizeof(INPUT)), now());
        return sent == count;
    }

private:
    bool injected(bool sent, DWORD type = RIM_TYPEMOUSE) const noexcept {
        if (sent) activity_.credit(type, 1, now());
        return sent;
    }

    static bool related(HWND leaf, HWND target, TargetKind kind) noexcept {
        if (!leaf || !target || kind == TargetKind::Deny) return false;
        if (leaf == target) return true;
        DWORD pid{}, child_pid{};
        return root_of(leaf) == target && GetWindowThreadProcessId(target, &pid) &&
               GetWindowThreadProcessId(leaf, &child_pid) &&
               input_detail::child_process(kind, pid, child_pid, GetCurrentProcessId());
    }

    bool popup_for(HWND popup, const GUITHREADINFO& info) const noexcept {
        const auto owner = root_of(info.hwndMenuOwner);
        const auto kind = allowed(owner, false);
        if (!related(info.hwndMenuOwner, owner, kind)) return false;
        const auto capture = root_of(info.hwndCapture);
        if (info.hwndCapture && !related(info.hwndCapture, capture, TargetKind::Popup)) return false;
        return input_detail::popup_route(info.flags, popup, owner, kind, info.hwndActive,
            GetForegroundWindow(), capture, GetWindowThreadProcessId(popup, nullptr),
            GetWindowThreadProcessId(owner, nullptr));
    }

    HWND focus_for(const GUITHREADINFO& info) const noexcept {
        const HWND front = info.hwndActive;
        if (!front || GetForegroundWindow() != front || input_detail::menu_mode(info.flags) ||
            (info.flags & GUI_INMOVESIZE)) return nullptr;
        const auto kind = allowed(front, true);
        if (!related(info.hwndFocus, front, kind) ||
            (info.hwndCapture && !related(info.hwndCapture, front, kind))) return nullptr;
        RECT focus_rect{};
        if (info.hwndFocus != front && (!GetWindowRect(info.hwndFocus, &focus_rect) ||
            !input_detail::inside(monitor_, focus_rect))) return nullptr;
        return GetForegroundWindow() == front ? front : nullptr;
    }

    bool drag_for(HWND target, const GUITHREADINFO& info, const POINT* next = nullptr) const noexcept {
        const auto kind = allowed(target, false);
        if (kind == TargetKind::Popup) return popup_for(target, info);
        const HWND front = GetForegroundWindow();
        if (input_detail::menu_mode(info.flags) || info.hwndActive != front ||
            ((info.flags & GUI_INMOVESIZE) && !related(info.hwndMoveSize, target, kind)) ||
            (info.hwndCapture && !related(info.hwndCapture, target, kind))) return false;
        const HWND capture = info.hwndCapture ? target : nullptr;
        if (press_.valid(kind, target, front, capture)) return true;
        POINT cursor{};
        return kind == TargetKind::Application && GetCursorPos(&cursor) &&
               PtInRect(&monitor_, cursor) && MonitorFromPoint(cursor, MONITOR_DEFAULTTONULL) == display_ &&
               press_.pending(kind, target, front, capture, root_of(WindowFromPoint(cursor)), cursor, next, now());
    }

    // Cache only costly DWM/class metadata. Geometry, PID/TID, visibility,
    // access type and input desktop are NOT a cached authorization decision.
    struct FrameCache {
        HWND window{};
        DWORD pid{}, tid{};
        RECT outer{}, frame{};
        TargetKind kind{};
        uint64_t until{};
    };

    TargetKind allowed(HWND target, bool require_focus) const noexcept {
        DWORD pid{};
        RECT outer{};
        if (!target || !IsWindowVisible(target) || IsIconic(target)) return TargetKind::Deny;
        const DWORD tid = GetWindowThreadProcessId(target, &pid);
        if (!tid || !pid || pid == GetCurrentProcessId() || !GetWindowRect(target, &outer))
            return TargetKind::Deny;
        const auto t = now();
        if (target != cache_.window || pid != cache_.pid || tid != cache_.tid ||
            t >= cache_.until || !EqualRect(&outer, &cache_.outer)) {
            wchar_t name[256]{};
            const int length = GetClassNameW(target, name, static_cast<int>(std::size(name)));
            if (length <= 0 || !visible(target)) return TargetKind::Deny;
            const HWND shell = GetShellWindow();
            DWORD shell_pid{};
            if (shell) GetWindowThreadProcessId(shell, &shell_pid);
            const auto kind = input_detail::target_kind({name, static_cast<size_t>(length)},
                pid, GetCurrentProcessId(), shell_pid, target == shell, target == GetDesktopWindow());
            if (kind == TargetKind::Deny) return kind;
            RECT frame{};
            if (FAILED(DwmGetWindowAttribute(target, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) ||
                IsRectEmpty(&frame)) frame = outer;
            cache_ = {target, pid, tid, outer, frame, kind, t + 30};
        }
        return input_detail::target_bounds(cache_.kind, monitor_, cache_.frame, require_focus)
                   ? cache_.kind : TargetKind::Deny;
    }

    mutable Activity activity_{};
    mutable uint64_t healthy_until_{};
    uint64_t hud_retry_at_{};
    mutable FrameCache cache_{};
    mutable input_detail::PressOwner press_{};
    mutable POINT verified_point_{};
    InputOp op_{};
    RECT monitor_{};
    HMONITOR display_{};
    HWND window_{}, hud_{};
};
} // namespace

struct InputGuard::State final {
    NativeEndpoint endpoint{};
    input_detail::Policy<NativeEndpoint> policy{endpoint};
};
InputGuard::InputGuard() noexcept = default;
InputGuard::~InputGuard() = default;

bool InputGuard::grant(RECT monitor, Permissions p, HWND hud, bool hotkey,
                       uint64_t session, uint64_t generation, const std::atomic<uint64_t>& gate,
                       uint64_t expectedGate) noexcept {
    if (!state_) state_.reset(new (std::nothrow) State);
    if (!state_) return false;
    state_->endpoint.ticket = {&gate, expectedGate};
    return state_->policy.grant(monitor, p, hud, hotkey, session, generation);
}
bool InputGuard::active() const noexcept { return state_ && state_->policy.active(); }
bool InputGuard::deliver(const InputEvent& e) noexcept {
    if (!state_) return false;
    state_->endpoint.begin_dispatch(e.op);
    return state_->policy.deliver(e);
}
void InputGuard::tick() noexcept { if (state_) state_->policy.tick(); }
void InputGuard::release() noexcept { if (state_) state_->policy.release(); }
void InputGuard::revoke() noexcept { if (state_) state_->policy.revoke(); }
} // namespace sher
