#pragma once
#include "audio/pcm.h"
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

namespace sher::audio::detail {
// Both roles use a playback endpoint. Windows' shared-mode converter handles
// channel mapping and sample-rate conversion (including 44.1 kHz devices).
inline constexpr auto endpointType = eRender;
inline constexpr auto endpointRole = eMultimedia;
inline constexpr WAVEFORMATEX format{
    WAVE_FORMAT_PCM, static_cast<WORD>(kChannels), kSampleRate,
    static_cast<DWORD>(kSampleRate * frameBytes), static_cast<WORD>(frameBytes), 16, 0
};
constexpr DWORD streamFlags(bool loopback) noexcept {
    return AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
           AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY |
           (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0U);
}

// Bound work even if a device reports a bad buffer size. The client requests
// the shared default period, typically 10 ms on Windows 10/11.
inline constexpr UINT32 maxDeviceFrames = kSampleRate / 4;

template<class Source>
bool drainCapture(Source& source, Packetizer& packets, Queue& output) noexcept {
    while (!output.closed()) {
        UINT32 frames{};
        if (FAILED(source.GetNextPacketSize(&frames))) return false;
        if (!frames) break;
        BYTE* data{};
        DWORD flags{};
        const auto hr = source.GetBuffer(&data, &frames, &flags, nullptr, nullptr);
        if (hr == AUDCLNT_S_BUFFER_EMPTY) break;
        if (FAILED(hr)) return false;
        if (!frames) break;
        const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
        const bool valid = frames <= maxDeviceFrames && (silent || data);
        if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) packets.reset();
        if (valid && !output.closed()) packets.append(data, frames, silent, Clock::now(), output);
        if (FAILED(source.ReleaseBuffer(frames)) || !valid) return false;
    }
    return true;
}

template<class Device, class Sink>
bool renderAvailable(Device& device, Sink& sink, UINT32 target,
                     Playout& playout, Queue& input) noexcept {
    UINT32 padding{};
    if (FAILED(device.GetCurrentPadding(&padding)) || padding > target || target > maxDeviceFrames)
        return false;
    const auto available = target - padding;
    if (!available || input.closed()) return true;
    BYTE* data{};
    if (FAILED(sink.GetBuffer(available, &data))) return false;
    const bool active = playout.fill(data, available, Clock::now(), input);
    const DWORD flags = active && !input.closed() ? 0U : AUDCLNT_BUFFERFLAGS_SILENT;
    return SUCCEEDED(sink.ReleaseBuffer(available, flags)) && data;
}
}
