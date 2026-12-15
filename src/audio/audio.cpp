#include "audio/audio.h"
#include "audio/device_io.h"
#include <process.h>
#include <wrl/client.h>
#include <new>
#include <utility>

namespace sher::audio::detail {
using Microsoft::WRL::ComPtr;

struct Event final {
    HANDLE value;
    explicit Event(BOOL manual) noexcept : value(CreateEventW(nullptr, manual, FALSE, nullptr)) {}
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
    ~Event() { if (value) CloseHandle(value); }
};

enum class Phase { Opening, Running, Failed };

struct Stream final {
    explicit Stream(bool capture) noexcept : loopback(capture) {}
    ~Stream() { if (thread) CloseHandle(thread); }
    const bool loopback;
    Event cancel{TRUE};
    HANDLE thread{};
    std::atomic<Phase> phase{Phase::Opening};
    Queue queue;
};

namespace {
// Endpoint activation or teardown can stall inside an audio driver. Never
// wait indefinitely on the transport thread, nor create unlimited workers
// on repeated grants if the driver is not returning.
constexpr DWORD stopWaitMs = 50;
constexpr unsigned maxWorkers = 4;
std::atomic_uint workers{};

bool pump(Stream& scope) noexcept {
    Event ready{FALSE}; // must outlive IAudioClient
    if (!ready.value || scope.queue.closed()) return false;
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> source;
    ComPtr<IAudioRenderClient> sink;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(devices.GetAddressOf()))) ||
        FAILED(devices->GetDefaultAudioEndpoint(endpointType, endpointRole, device.GetAddressOf())) ||
        scope.queue.closed() ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                reinterpret_cast<void**>(client.GetAddressOf()))) ||
        scope.queue.closed() ||
        FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags(scope.loopback),
                                  0, 0, &format, nullptr)) ||
        FAILED(client->SetEventHandle(ready.value)) || scope.queue.closed()) return false;

    Packetizer packets;
    Playout playout;
    UINT32 target{};
    if (scope.loopback) {
        if (FAILED(client->GetService(IID_PPV_ARGS(source.GetAddressOf())))) return false;
    } else {
        if (FAILED(client->GetService(IID_PPV_ARGS(sink.GetAddressOf()))) ||
            FAILED(client->GetBufferSize(&target)) || !target || target > maxDeviceFrames) return false;
        // Do not prefill a long hardware queue. Keep at most two engine periods
        // queued to the output device, including the initial silence.
        REFERENCE_TIME period{};
        if (SUCCEEDED(client->GetDevicePeriod(&period, nullptr)) && period > 0 && period < 1000000) {
            const auto two = static_cast<UINT32>((period * (2LL * kSampleRate) + 9999999) / 10000000);
            target = (std::min)(target, two);
        }
        if (!renderAvailable(*client.Get(), *sink.Get(), target, playout, scope.queue)) return false;
    }
    if (scope.queue.closed() || FAILED(client->Start())) return false;
    scope.phase.store(Phase::Running);
    const HANDLE events[]{scope.cancel.value, ready.value};
    bool ok = true;
    while (!scope.queue.closed()) {
        // Idle loopback streams can stop producing events. Periodically check
        // for endpoint invalidation; a stop event always wakes this wait.
        const DWORD timeout = packets.partial() ? 20U : 1000U;
        const DWORD wait = WaitForMultipleObjects(2, events, FALSE, timeout);
        if (wait == WAIT_OBJECT_0 || scope.queue.closed()) break;
        if (wait != WAIT_OBJECT_0 + 1 && wait != WAIT_TIMEOUT) { ok = false; break; }
        if (scope.loopback) {
            ok = drainCapture(*source.Get(), packets, scope.queue);
            if (wait == WAIT_TIMEOUT) packets.flush(Clock::now(), scope.queue);
        } else {
            ok = renderAvailable(*client.Get(), *sink.Get(), target, playout, scope.queue);
        }
        if (!ok) break;
    }
    scope.queue.close();
    client->Stop();
    client->Reset();
    return ok;
}

unsigned __stdcall execute(void* raw) noexcept {
    auto* ref = static_cast<std::shared_ptr<Stream>*>(raw);
    auto scope = std::move(*ref);
    delete ref;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ok = SUCCEEDED(com) && pump(*scope);
    scope->queue.close();
    if (!ok) scope->phase.store(Phase::Failed);
    if (SUCCEEDED(com)) CoUninitialize();
    --workers;
    return 0;
}

bool begin(std::shared_ptr<Stream>& stream, bool loopback) noexcept {
    if (stream) return !stream->queue.closed();
    std::shared_ptr<Stream> scope;
    try { scope = std::make_shared<Stream>(loopback); }
    catch (...) { return false; }
    if (!scope->cancel.value) return false;
    if (workers.fetch_add(1) >= maxWorkers) { --workers; return false; }
    // The worker retains only this grant's private state. No callback, owner
    // pointer or device buffer can outlive that scope into the next grant.
    auto* ref = new (std::nothrow) std::shared_ptr<Stream>(scope);
    if (ref) {
        scope->thread = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, execute, ref, 0, nullptr));
        if (scope->thread) {
            stream = std::move(scope);
            return true;
        }
        delete ref;
    }
    --workers;
    return false;
}

void end(std::shared_ptr<Stream>& stream) noexcept {
    auto scope = std::move(stream);
    if (!scope) return;
    scope->queue.close();
    SetEvent(scope->cancel.value);
    WaitForSingleObject(scope->thread, stopWaitMs);
}
} // namespace
} // namespace sher::audio::detail

namespace sher::audio {
Capture::~Capture() noexcept { stop(); }
bool Capture::start() noexcept { return detail::begin(stream_, true); }
void Capture::stop() noexcept { detail::end(stream_); }
bool Capture::running() const noexcept {
    return stream_ && stream_->phase.load() == detail::Phase::Running && !stream_->queue.closed();
}
bool Capture::failed() const noexcept {
    return stream_ && stream_->phase.load() == detail::Phase::Failed;
}
bool Capture::pop(Chunk& out) noexcept {
    return stream_ && stream_->queue.pop(out, detail::Clock::now());
}

Playback::~Playback() noexcept { stop(); }
bool Playback::start() noexcept { return detail::begin(stream_, false); }
void Playback::stop() noexcept { detail::end(stream_); }
bool Playback::running() const noexcept {
    return stream_ && stream_->phase.load() == detail::Phase::Running && !stream_->queue.closed();
}
bool Playback::failed() const noexcept {
    return stream_ && stream_->phase.load() == detail::Phase::Failed;
}
bool Playback::push(const Chunk& in) noexcept {
    return stream_ && stream_->queue.push(in, detail::Clock::now());
}
}
