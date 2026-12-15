#pragma once

#include <windows.h>
#include <array>
#include <cstddef>
#include <cstdint>

namespace sher::input_detail {

// WM_INPUT can echo SendInput without a device handle. Some physical input
// (notably precision touchpads) has a null handle too. Never exempt identified
// hardware, and limit ambiguous self-echo accounting to the same device class
// for a short interval. Missing metadata is NOT proof an event was injected.
struct Activity {
    static constexpr uint64_t echo_ms = 32;
    struct Credits {
        std::array<uint64_t, 64> due{};
        size_t head{}, count{};
        void push(uint64_t until) noexcept {
            if (count == due.size()) { head = (head + 1) % due.size(); --count; }
            due[(head + count++) % due.size()] = until;
        }
        bool consume(uint64_t now) noexcept {
            while (count && due[head] <= now) { head = (head + 1) % due.size(); --count; }
            if (!count) return false;
            head = (head + 1) % due.size();
            --count;
            return true;
        }
    };
    Credits mouse{}, keyboard{};
    bool pending{};

    void credit(DWORD type, UINT sent, uint64_t now) noexcept {
        if (type != RIM_TYPEMOUSE && type != RIM_TYPEKEYBOARD) return;
        auto& credits = type == RIM_TYPEMOUSE ? mouse : keyboard;
        for (UINT i = 0; i < sent; ++i) credits.push(now + echo_ms);
    }
    void observe(DWORD type, bool has_device, INPUT_MESSAGE_SOURCE source, uint64_t now) noexcept {
        const bool ambiguous = source.originId == IMO_UNAVAILABLE || source.originId == IMO_INJECTED;
        const bool mouse_echo = type == RIM_TYPEMOUSE &&
            (source.deviceType == IMDT_UNAVAILABLE || source.deviceType == IMDT_MOUSE);
        const bool key_echo = type == RIM_TYPEKEYBOARD &&
            (source.deviceType == IMDT_UNAVAILABLE || source.deviceType == IMDT_KEYBOARD);
        if (!has_device && ambiguous && ((mouse_echo && mouse.consume(now)) ||
                                          (key_echo && keyboard.consume(now)))) return;
        pending = true;
        mouse.count = keyboard.count = 0;
    }
};

} // namespace sher::input_detail
