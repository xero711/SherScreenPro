#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace sher::audio {
inline constexpr std::uint32_t kSampleRate = 48000;
inline constexpr std::size_t kChannels = 2;
inline constexpr std::size_t kFrames = 240;
inline constexpr std::size_t kChunkBytes = kFrames * kChannels * sizeof(std::int16_t);
using Chunk = std::array<std::int16_t, kFrames * kChannels>;
static_assert(sizeof(Chunk) == 960); // 5 ms, stereo signed PCM16LE, 1.536 Mbit/s active

namespace detail {
struct Stream;
}

// The session owner serializes calls. Construction does not activate any devices.
// start() launches a worker. Check failed() for asynchronous endpoint errors.
// stop() invalidates all queued samples before waiting on the audio driver.
// Start only inside an approved scope; always stop on scope loss or revocation.
class Capture final {
    std::shared_ptr<detail::Stream> stream_;
public:
    Capture() noexcept = default;
    Capture(const Capture&) = delete;
    Capture& operator=(const Capture&) = delete;
    ~Capture() noexcept;
    bool start() noexcept;
    void stop() noexcept;
    bool running() const noexcept;
    bool failed() const noexcept;
    // Drain a small batch: Windows commonly supplies 10 ms at a time.
    // Empty/silent input returns false. The caller owns wire sequence numbers.
    bool pop(Chunk& out) noexcept;
};

class Playback final {
    std::shared_ptr<detail::Stream> stream_;
public:
    Playback() noexcept = default;
    Playback(const Playback&) = delete;
    Playback& operator=(const Playback&) = delete;
    ~Playback() noexcept;
    bool start() noexcept;
    void stop() noexcept;
    bool running() const noexcept;
    bool failed() const noexcept;
    // Samples may be submitted during device startup. Late chunks are dropped.
    bool push(const Chunk& in) noexcept;
};
}
