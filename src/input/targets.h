#pragma once

#include "input/policy.h"

namespace sher::input_detail {

// Independent of HWND queries so the exact production rules can run against
// fabricated shell/monitor layouts without touching a real desktop.
enum class TargetKind : uint8_t { Deny, Application, Desktop, Taskbar, Popup };

inline TargetKind target_kind(std::wstring_view name, DWORD pid, DWORD own_pid,
                              DWORD shell_pid, bool is_shell_root, bool is_desktop_window) noexcept {
    if (!pid || !own_pid || pid == own_pid || is_desktop_window || name.empty() || name.size() > 255)
        return TargetKind::Deny;
    const auto is = [name](const wchar_t* type) noexcept {
        return CompareStringOrdinal(name.data(), static_cast<int>(name.size()), type, -1, TRUE) == CSTR_EQUAL;
    };
    if (is(L"#32769")) return TargetKind::Deny; // never the system desktop window
    if (is(L"#32768")) return is_shell_root ? TargetKind::Deny : TargetKind::Popup;
    if (is(L"Progman")) return is_shell_root && pid == shell_pid ? TargetKind::Desktop : TargetKind::Deny;
    if (is(L"WorkerW")) return pid == shell_pid ? TargetKind::Desktop : TargetKind::Deny;
    if (is(L"Shell_TrayWnd") || is(L"Shell_SecondaryTrayWnd"))
        return pid == shell_pid ? TargetKind::Taskbar : TargetKind::Deny;
    return is_shell_root ? TargetKind::Deny : TargetKind::Application;
}

// A single Explorer background often covers the entire virtual desktop.
// Its point-checked mouse path may address the selected monitor only. This
// exception never extends to keyboard, modifiers, wheel, taskbars or apps.
inline bool target_bounds(TargetKind kind, RECT monitor, RECT frame, bool require_focus) noexcept {
    if (kind == TargetKind::Deny || !inside(monitor, monitor) ||
        (kind == TargetKind::Popup && require_focus)) return false;
    return inside(monitor, frame) ||
           (!require_focus && kind == TargetKind::Desktop && inside(frame, monitor));
}

inline bool child_process(TargetKind kind, DWORD pid, DWORD leaf_pid, DWORD own_pid) noexcept {
    return kind != TargetKind::Deny && pid && leaf_pid && own_pid && pid != own_pid &&
           leaf_pid != own_pid && (kind == TargetKind::Application || pid == leaf_pid);
}

inline bool menu_mode(DWORD flags) noexcept {
    return (flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE | GUI_SYSTEMMENUMODE)) != 0;
}

// WindowFromPoint alone isn't the recipient while Windows tracks a menu.
// Require an in-scope, active owner and an in-scope popup on its UI thread.
// No keyboard or wheel delegation and no system menus.
inline bool popup_route(DWORD flags, HWND popup, HWND owner, TargetKind owner_kind, HWND active,
                        HWND front, HWND capture, DWORD popup_thread, DWORD owner_thread) noexcept {
    return menu_mode(flags) && !(flags & (GUI_SYSTEMMENUMODE | GUI_INMOVESIZE)) &&
           popup && owner && owner != popup && owner_kind != TargetKind::Deny &&
           owner_kind != TargetKind::Popup && active == owner && front == owner &&
           (!capture || capture == owner || capture == popup) && popup_thread &&
           popup_thread == owner_thread;
}

// A deliberate click on a menu's own window may dismiss it only when
// capture identifies the popup itself. The caller must ALSO validate
// popup_route() for this popup. Never turn a mouse gesture into Escape.
inline bool dismissal(InputOp op, HWND target, HWND owner, HWND capture,
                      TargetKind capture_kind, bool require_focus, HWND dragging) noexcept {
    return op == InputOp::LeftDown && !require_focus && !dragging && target && target == owner &&
           capture && capture != owner && capture_kind == TargetKind::Popup;
}

// Taskbar/desktop presses may legitimately leave the previous application
// in the foreground. Never follow a switch to an unrelated foreground window
// or capture. An ordinary application that has not yet activated may
// retain only its existing press, never move it or acquire keyboard focus.
struct PressOwner {
    static constexpr uint64_t activation_ms = 32;
    HWND previous{};
    POINT point{};
    uint64_t started{};

    bool pending(TargetKind kind, HWND target, HWND front, HWND capture_root, HWND hit,
                 POINT cursor, const POINT* next, uint64_t now) const noexcept {
        return kind == TargetKind::Application && target && front && previous == front &&
               target != front && started && now - started < activation_ms &&
               (!capture_root || capture_root == target) && hit == target &&
               cursor.x == point.x && cursor.y == point.y &&
               (!next || (next->x == point.x && next->y == point.y));
    }

    bool valid(TargetKind kind, HWND target, HWND front, HWND capture_root) noexcept {
        if (!target || !front || kind == TargetKind::Deny || (capture_root && capture_root != target))
            return false;
        if (front == target) {
            previous = nullptr; // don't resume the exception if focus later leaves
            return true;
        }
        return previous == front && (kind == TargetKind::Desktop || kind == TargetKind::Taskbar);
    }
};

} // namespace sher::input_detail
