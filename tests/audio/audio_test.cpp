// Generated samples and in-memory device doubles only. No endpoint activation.
#include "audio/audio.h"
#include "audio/device_io.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <thread>

namespace {
using namespace sher::audio;
using namespace sher::audio::detail;
using namespace std::chrono_literals;
constexpr Time t{1000ms};
static_assert(kFrames == 240 && kChunkBytes == 960 && kChannels == 2 && kSampleRate == 48000);
static_assert(format.nSamplesPerSec == 48000 && format.nChannels == 2 && format.wBitsPerSample == 16);
static_assert(format.wFormatTag == WAVE_FORMAT_PCM && format.nBlockAlign == 4 && format.nAvgBytesPerSec == 192000);
static_assert(endpointType == eRender && endpointRole == eMultimedia);
static_assert((streamFlags(true) & AUDCLNT_STREAMFLAGS_LOOPBACK) != 0);
static_assert((streamFlags(false) & AUDCLNT_STREAMFLAGS_LOOPBACK) == 0);
static_assert((streamFlags(true) & AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM) != 0);
static_assert((streamFlags(false) & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) != 0);

void require(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr, "audio check failed at line %d\n", line);
        std::exit(1);
    }
}
#define CHECK(x) require((x), __LINE__)

Chunk block(std::int16_t level) {
    Chunk c;
    c.fill(level);
    return c;
}

void inactive() {
    Capture host;
    Playback peer;
    Chunk c{};
    CHECK(!host.running() && !host.failed() && !host.pop(c));
    CHECK(!peer.running() && !peer.failed() && !peer.push(c));
    host.stop();
    peer.stop();
    CHECK(!host.pop(c) && !peer.push(c));
}

void queue_bounds() {
    Queue q;
    Chunk out{};
    for (std::int16_t i = 0; i < 15; ++i) CHECK(q.push(block(i), t));
    for (std::int16_t i = 7; i < 15; ++i) {
        CHECK(q.pop(out, t + 39ms));
        CHECK(out == block(i));
    }
    CHECK(!q.pop(out, t + 39ms));
    CHECK(q.push(block(1), t));
    CHECK(q.push(block(2), t + 5ms));
    CHECK(q.pop(out, t + 40ms) && out == block(2));
    CHECK(!q.pop(out, t + 40ms));
    CHECK(q.push(block(3), t + 42ms));
    CHECK(!q.pop(out, t + 51ms, true));
    CHECK(q.pop(out, t + 52ms, true));
    CHECK(q.push(block(4), t + 60ms));
    q.close();
    CHECK(q.closed() && !q.pop(out, t + 60ms) && !q.push(out, t + 60ms));
}

void packetization() {
    Queue q;
    Packetizer p;
    Chunk c{}, out{};
    std::iota(c.begin(), c.end(), std::int16_t{-240});
    c.front() = -32768;
    c.back() = 32767;
    for (std::size_t split = 1; split < kFrames; ++split) {
        p.append(c.data(), split, false, t, q);
        CHECK(p.partial() && !q.pop(out, t));
        p.append(c.data() + split * kChannels, kFrames - split, false, t + 1ms, q);
        CHECK(q.pop(out, t + 2ms) && out == c && !p.partial());
    }
    p.append(nullptr, kFrames, true, t, q);
    p.append(Chunk{}.data(), kFrames, false, t, q);
    p.append(block(1).data(), kFrames, false, t, q);
    p.append(block(-1).data(), kFrames, false, t, q);
    CHECK(!q.pop(out, t));
    p.append(c.data(), 3, false, t, q);
    p.append(nullptr, kFrames, true, t + 1ms, q);
    CHECK(q.pop(out, t + 1ms) && !p.partial());
    CHECK(std::equal(c.begin(), c.begin() + 6, out.begin()));
    CHECK(std::all_of(out.begin() + 6, out.end(), [](auto x) { return x == 0; }));
    p.append(c.data(), 1, false, t, q);
    p.flush(t + 20ms, q);
    CHECK(q.pop(out, t + 20ms) && out[0] == c[0] && out[1] == c[1] && out[2] == 0);
    p.append(c.data(), 1, false, t, q);
    p.flush(t + 41ms, q);
    CHECK(!p.partial() && !q.pop(out, t + 41ms));
    p.append(c.data(), 1, false, t, q);
    p.append(block(92).data(), kFrames, false, t + 50ms, q);
    CHECK(q.pop(out, t + 50ms) && out == block(92));
    p.append(c.data(), 16, false, t, q);
    p.append(nullptr, 1, false, t, q);
    CHECK(!p.partial());
}

void playout_periods() {
    Queue q;
    Playout player;
    std::array<std::int16_t, 3 * kFrames * kChannels> expected{}, actual{};
    std::iota(expected.begin(), expected.end(), std::int16_t{-400});
    Packetizer p;
    p.append(expected.data(), 3 * kFrames, false, t, q);
    CHECK(player.fill(actual.data(), 101, t, q));
    CHECK(player.fill(actual.data() + 202, 200, t + 2ms, q));
    CHECK(player.fill(actual.data() + 602, 419, t + 6ms, q));
    CHECK(expected == actual);
    Chunk out = block(50);
    CHECK(!player.fill(out.data(), kFrames, t + 11ms, q) && out == Chunk{});
    CHECK(q.push(block(-5234), t + 20ms));
    CHECK(!player.fill(out.data(), kFrames, t + 21ms, q) && out == Chunk{});
    CHECK(player.fill(out.data(), 1, t + 30ms, q) && out[1] == -5234);
    CHECK(!player.fill(out.data(), kFrames, t + 60ms, q) && out == Chunk{});
    CHECK(q.push(block(256), t + 61ms));
    CHECK(player.fill(out.data(), 1, t + 71ms, q));
    q.close();
    CHECK(!player.fill(out.data(), kFrames, t + 72ms, q) && out == Chunk{});
}

// Exercise the actual acquire/release loops, including the WASAPI contract
// allowing a null data pointer for a SILENT packet.
struct Source {
    Chunk bytes = block(-512);
    UINT32 frames = static_cast<UINT32>(kFrames);
    DWORD flags{};
    HRESULT result{S_OK};
    bool nullData{};
    bool done{};
    unsigned released{};
    Queue* cancel{};
    HRESULT GetNextPacketSize(UINT32* n) {
        *n = done ? 0U : frames;
        return S_OK;
    }
    HRESULT GetBuffer(BYTE** ptr, UINT32* n, DWORD* status, UINT64*, UINT64*) {
        if (cancel) cancel->close();
        *ptr = nullData ? nullptr : reinterpret_cast<BYTE*>(bytes.data());
        *n = frames;
        *status = flags;
        done = true;
        return result;
    }
    HRESULT ReleaseBuffer(UINT32 n) {
        CHECK(n == frames && done);
        ++released;
        return S_OK;
    }
};

struct Sink {
    Chunk bytes = block(121);
    UINT32 pad{};
    DWORD status{};
    UINT32 written{};
    unsigned acquired{}, released{};
    Queue* cancel{};
    HRESULT GetCurrentPadding(UINT32* n) const { *n = pad; return S_OK; }
    HRESULT GetBuffer(UINT32 n, BYTE** ptr) {
        CHECK(n && n <= kFrames);
        if (cancel) cancel->close();
        *ptr = reinterpret_cast<BYTE*>(bytes.data());
        ++acquired;
        return S_OK;
    }
    HRESULT ReleaseBuffer(UINT32 n, DWORD flags) {
        status = flags;
        written = n;
        ++released;
        CHECK(released == acquired);
        return S_OK;
    }
};

void io_contracts() {
    Queue q;
    Packetizer p;
    Chunk out{};
    Source a;
    p.append(block(730).data(), 70, false, Clock::now(), q);
    a.flags = AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY;
    CHECK(drainCapture(a, p, q) && a.released == 1 && !p.partial());
    CHECK(q.pop(out, Clock::now()) && out == a.bytes);

    Source silence;
    silence.flags = AUDCLNT_BUFFERFLAGS_SILENT;
    silence.nullData = true;
    CHECK(drainCapture(silence, p, q) && silence.released == 1 && !q.pop(out, Clock::now()));
    Source missing;
    missing.nullData = true;
    CHECK(!drainCapture(missing, p, q) && missing.released == 1);
    Source oversize;
    oversize.frames = maxDeviceFrames + 1;
    CHECK(!drainCapture(oversize, p, q) && oversize.released == 1);
    Source empty;
    empty.result = AUDCLNT_S_BUFFER_EMPTY;
    CHECK(drainCapture(empty, p, q) && !empty.released);
    Source failed;
    failed.result = E_FAIL;
    CHECK(!drainCapture(failed, p, q) && !failed.released);
    Source cancelled;
    cancelled.cancel = &q;
    CHECK(drainCapture(cancelled, p, q) && cancelled.released == 1 && !q.pop(out, Clock::now()));

    Queue receiver;
    Playout player;
    Sink sink;
    CHECK(renderAvailable(sink, sink, 240, player, receiver) && sink.written == 240);
    CHECK(sink.status == AUDCLNT_BUFFERFLAGS_SILENT && sink.bytes == Chunk{});
    sink.pad = 240;
    CHECK(renderAvailable(sink, sink, 240, player, receiver) && sink.released == 1);
    sink.pad = 241;
    CHECK(!renderAvailable(sink, sink, 240, player, receiver) && sink.released == 1);
    sink.pad = 0;
    CHECK(!renderAvailable(sink, sink, maxDeviceFrames + 1, player, receiver));
    CHECK(receiver.push(a.bytes, Clock::now() - 12ms));
    sink.pad = 80;
    CHECK(renderAvailable(sink, sink, 240, player, receiver) && sink.written == 160 && sink.status == 0);
    CHECK(sink.bytes[0] == -512 && sink.bytes[319] == -512 && sink.bytes[320] == 0);
    sink.cancel = &receiver;
    sink.pad = 0;
    CHECK(renderAvailable(sink, sink, 240, player, receiver));
    CHECK(sink.status == AUDCLNT_BUFFERFLAGS_SILENT && sink.bytes == Chunk{});
    CHECK(sink.acquired == 3 && sink.released == 3);
}

void concurrent_close() {
    // Fixed synthetic time: test only ownership and torn reads, not wall clock.
    Queue q;
    std::atomic_bool done{};
    std::thread producer([&] {
        for (std::int16_t n = 1; n < 10000; ++n) q.push(block(n), t);
        done.store(true);
    });
    std::int16_t last{};
    Chunk c{};
    while (!done.load()) {
        if (q.pop(c, t)) {
            CHECK(c.front() > last && c == block(c.front()));
            last = c.front();
        } else {
            std::this_thread::yield();
        }
        if (last > 5000) q.close();
    }
    producer.join();
    q.close();
    CHECK(!q.pop(c, t) && !q.push(c, t));
}
} // namespace

int main() {
    inactive();
    queue_bounds();
    packetization();
    playout_periods();
    io_contracts();
    concurrent_close();
    std::puts("Audio: synthetic PCM, queue, WASAPI contract doubles and revoke checks passed");
}
