#pragma once
#include "audio/audio.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

namespace sher::audio::detail {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
inline constexpr std::size_t frameBytes = kChannels * sizeof(std::int16_t);
inline constexpr auto maxAge = std::chrono::milliseconds{40};

// No allocation or waiting on either hot path. Under contention drop the
// current packet; under sustained congestion retain only the newest 40 ms.
class Queue final {
    struct Entry {
        Chunk samples{};
        Time at{};
    };
    std::array<Entry, 8> data_{};
    std::size_t first_{}, used_{};
    std::mutex mutex_;
    std::atomic_bool closed_{};

    void discard() noexcept {
        first_ = (first_ + 1) % data_.size();
        --used_;
    }

public:
    bool closed() const noexcept { return closed_.load(); }
    void close() noexcept {
        closed_.store(true);
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (lock) {
            data_ = {};
            first_ = used_ = 0;
        }
    }
    bool push(const Chunk& samples, Time at) noexcept {
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock || closed()) return false;
        if (used_ == data_.size()) discard();
        auto& entry = data_[(first_ + used_) % data_.size()];
        entry.samples = samples;
        entry.at = at;
        ++used_;
        return true;
    }
    bool pop(Chunk& out, Time now, bool prime = false, Time* when = nullptr) noexcept {
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock || closed()) return false;
        while (used_ && now - data_[first_].at >= maxAge) discard();
        if (!used_) return false;
        const auto& entry = data_[first_];
        // Allow one short packet burst to settle after a playout underrun.
        // A lone short sound must still play without a subsequent packet.
        if (prime && used_ < 3 && now - entry.at < std::chrono::milliseconds{10}) return false;
        out = entry.samples;
        if (when) *when = entry.at;
        discard();
        return true;
    }
};

class Packetizer final {
    Chunk chunk_{};
    std::size_t used_{};
    Time first_{};

    void finish(Queue& out) noexcept {
        // Do not continuously send an idle device's zero samples or PCM dither.
        if (std::any_of(chunk_.begin(), chunk_.end(),
                        [](std::int16_t s) { return s < -1 || s > 1; })) {
            out.push(chunk_, first_);
        }
        used_ = 0;
    }
public:
    void reset() noexcept { used_ = 0; }
    bool partial() const noexcept { return used_ != 0; }
    void append(const void* data, std::size_t frames, bool silent, Time now, Queue& out) noexcept {
        if (!silent && !data) { reset(); return; }
        if (used_ && now - first_ >= maxAge) reset();
        auto* src = static_cast<const std::uint8_t*>(data);
        while (frames && !out.closed()) {
            if (!used_) {
                if (silent) return;
                first_ = now;
            }
            const auto n = (std::min)(frames, kFrames - used_);
            auto* to = chunk_.data() + used_ * kChannels;
            if (silent) {
                std::memset(to, 0, n * frameBytes);
            } else {
                std::memcpy(to, src, n * frameBytes);
                src += n * frameBytes;
            }
            used_ += n;
            frames -= n;
            if (used_ == kFrames) finish(out);
        }
    }
    void flush(Time now, Queue& out) noexcept {
        // Some loopback devices stop signaling entirely when the last app
        // goes idle. Pad that final partial packet, never replay it later.
        if (used_) append(nullptr, kFrames - used_, true, now, out);
    }
};

class Playout final {
    Chunk chunk_{};
    std::size_t offset_{kFrames};
    Time received_{};
    bool prime_{true};
public:
    // WASAPI periods are not necessarily multiples of our 5 ms network packet.
    // Splice across buffers without replaying the last sample during underruns.
    bool fill(void* output, std::size_t frames, Time now, Queue& in) noexcept {
        if (!output || !frames) return false;
        if (now - received_ >= maxAge || in.closed()) {
            offset_ = kFrames;
            prime_ = true;
        }
        auto* dst = static_cast<std::uint8_t*>(output);
        bool copied = false;
        while (frames) {
            if (offset_ == kFrames) {
                if (!in.pop(chunk_, now, prime_, &received_)) {
                    prime_ = true;
                    std::memset(dst, 0, frames * frameBytes);
                    break;
                }
                prime_ = false;
                offset_ = 0;
            }
            const auto n = (std::min)(frames, kFrames - offset_);
            std::memcpy(dst, chunk_.data() + offset_ * kChannels, n * frameBytes);
            dst += n * frameBytes;
            frames -= n;
            offset_ += n;
            copied = true;
        }
        return copied;
    }
};
}
