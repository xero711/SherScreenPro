#pragma once
#include "app/api.h"
#include <atomic>

namespace sher {
// A single dedicated dispatch thread owns all calls and destruction. Never grant
// in response to peer messages. Epochs must change when identity/scope changes.
// The engine's revocation gate must outlive this guard.
class InputGuard final {
public:
    InputGuard() noexcept;
    ~InputGuard();
    InputGuard(const InputGuard&) = delete;
    InputGuard& operator=(const InputGuard&) = delete;
    bool grant(RECT monitor, Permissions permissions, HWND hud, bool hotkeyRegistered,
               uint64_t session, uint64_t generation, const std::atomic<uint64_t>& gate,
               uint64_t expectedGate) noexcept;
    bool deliver(const InputEvent& event) noexcept;
    void tick() noexcept;      // also while the peer is idle
    void release() noexcept;   // all remote-owned presses up; keep the grant
    void revoke() noexcept;    // no future events until a fresh explicit grant
    [[nodiscard]] bool active() const noexcept;
private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace sher
