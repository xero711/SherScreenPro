#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
namespace sher {
enum class InkTool:uint8_t { Pen, Marker, Highlighter, Line, Arrow, Ellipse, Rectangle, Text, Laser, Eraser };
enum class InkOp:uint8_t { Begin, Point, End, Undo, Redo, ClearMine, ClearAll, Cancel };
struct InkEvent {
    InkOp op{}; InkTool tool{};
    uint64_t stroke{}, author{}, session{}, monitor{}, order{};
    float x{},y{},width{4},opacity{1},text_size{24};
    uint32_t rgb{0x2E74FF}, ttl_ms{};
    std::wstring text;
};
enum class InputOp:uint8_t { Move, LeftDown, LeftUp, RightDown, RightUp, MiddleDown, MiddleUp, Wheel, HWheel, KeyDown, KeyUp, Text, Release };
struct InputEvent {
    InputOp op{}; uint64_t session{}, monitor{};
    float x{}, y{}; // [0,1] on local upright frame, incl. button and wheel
    int32_t delta{}; uint16_t key{}; // WHEEL_DELTA units; Win32 virtual key
    bool extended{}; std::wstring text; // IME committed text, bounded
};
struct Permissions {
    bool view{}, ink{}, mouse{}, keyboard{}, clipboard{};
    bool audio{}; // Host system output only; off on every new request.
};
enum class VideoMode:uint8_t { LowLatency, Balanced, Quality, LowBandwidth };
struct Quality { int height{0}, fps{60}; VideoMode mode{VideoMode::LowLatency}; }; // 0=auto, 480/720/1080/1440
struct Monitor {
    uint64_t id{}; std::wstring name; RECT bounds{}; bool primary{};
};
namespace media { struct DisplaySurface; }
class DisplayLease;
struct Frame {
    uint32_t width{},height{};
    uint64_t serial{}, session{}, monitor{};
    // Exactly one payload: top-down packed BGRA (preview, tests, fallback),
    // or a locally-owned GPU texture. Neither handle nor pixels go on the wire.
    std::vector<uint8_t> bgra;
    std::shared_ptr<const media::DisplaySurface> surface;
    // Viewer-only local clock stamp and per-pipeline input interlock.
    uint64_t source_us{}, received_us{};
    std::shared_ptr<DisplayLease> display;
};
enum class State:uint8_t { Idle, Listening, Connecting, Verifying, Pending, Waiting, Sharing, Viewing, Error };
// Pending = local host can approve, Waiting = viewer awaiting host
enum class ConnectPhase:uint8_t { None, Signaling, Direct, Relay, Authenticating };
struct Stats {
    double capture_fps{-1}, encode_fps{-1}, receive_fps{-1}, render_fps{-1};
    double rtt_ms{-1}, estimated_ms{-1}, capture_ms{-1}, encode_ms{-1}, decode_ms{-1}, render_ms{-1};
    double mbps{-1}, loss_percent{-1}, jitter_ms{-1}, cpu_percent{-1}, gpu_percent{-1}, ram_mb{-1};
    uint64_t dropped{}; std::wstring codec, route; bool hardware{};
    std::wstring video_adapter,video_path,video_warning; // local evidence only; never transmitted
};
struct Snapshot {
    State state{State::Idle};
    ConnectPhase phase{ConnectPhase::None};
    std::wstring code, peer, message; // code valid only while listening; message on info/error
    std::wstring comparison; // TLS or transcript comparison, only during explicit verification
    bool matched{}; // local visual comparison only; never a sharing grant
    uint64_t session{}, monitor{}, author{}; // monitor = random generation opaque id
    uint64_t selected_id{}; // local selected monitor id, match to monitors()
    int remaining_seconds{};
    Permissions permissions{};
    Quality quality{};
    Stats stats{};
    uint32_t video_width{}, video_height{};
    std::shared_ptr<const Frame> frame;
    bool hotkey{}, host{}, wan_ready{}, direct_unavailable{};
    bool decoder_fallback{}; // New view-only generation after a lower decoder profile was requested.
    bool audio_muted{}, audio_failed{}; // Local viewer mute / local output-device error, not peer permissions.
    bool supports_120{}; // Current direct route and peer capability; false until confirmed.
};
class Engine {
public:
    Engine();
    ~Engine();
    Engine(const Engine&)=delete; Engine& operator=(const Engine&)=delete;
    // UI thread calls. Store HWND of always-visible sharing status window.
    void set_hud(HWND hud,bool hotkeyRegistered);
    void set_overlay(HWND overlay); // required before approving ink on host; exclude it first; null on shutdown
    void set_frame_sink(HWND window,UINT message); // optional coalesced wakeup when a new decoded/preview frame arrives
    std::vector<Monitor> monitors() const;
    bool internet_code_available() const;
    Snapshot snapshot() const;
    // Host explicitly requests selected-monitor preview only. Async, available via snapshot.frame while not sharing.
    void preview(uint64_t selected_id); // 0 stops preview
    void listen(bool internet=false);
    void connect(std::wstring code,bool internet=false); // Exactly four ASCII digits, including leading zeros, on LAN and Internet.
    void confirm_match(const std::wstring& shown); // must match this live comparison
    void approve(uint64_t selected_id, Permissions, Quality);
    void deny();
    void switch_monitor(uint64_t selected_id); // revokes remote control
    void set_permissions(Permissions);
    void set_quality(Quality);
    void set_audio_muted(bool); // Viewer only, local playback, never grants audio.
    void disconnect();
    void send_ink(InkEvent);
    std::vector<InkEvent> drain_ink();
    void send_input(InputEvent);
    void send_clipboard(std::wstring text); // explicit sender action only
    std::vector<std::wstring> drain_clipboard(); // explicit user confirmation before copying
    void rendered(double milliseconds); // per new frame presented
private:
    struct Impl; std::unique_ptr<Impl> p_;
    struct FixtureTag {};
    explicit Engine(FixtureTag);
    friend struct ControlledTest;
    friend struct EngineLoopbackFixture; // Inert test-only constructor, no runtime selector.
};
int run_ui(HINSTANCE,int,Engine&);
}
