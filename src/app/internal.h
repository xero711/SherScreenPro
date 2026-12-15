#pragma once
#include "app/api.h"
#include "app/pipeline.h"
#include "signaling/rendezvous.h"
#include "security/random.h"
#include "input/guard.h"
#include <variant>
#include <optional>
#include <future>
#include <condition_variable>
namespace sher {
struct Begin {bool host{};std::wstring code;bool internet{};bool quick_tunnel{};};
struct Grant {uint64_t id{};Permissions p{};Quality q{};};
struct Switch {uint64_t id{};};
struct Clipboard {std::wstring text;};
using CommandData=std::variant<Grant,Switch,Permissions,Quality,InkEvent,InputEvent,Clipboard>;
struct Command {uint64_t session{},monitor{},gate{},arrival{};CommandData data;};
struct Engine::Impl {
    struct Link;
    static constexpr uint64_t fixtureId=0x53485231;
    const bool fixture;
    mutable std::mutex lock;
    std::condition_variable wake;
    Snapshot state{};
    std::optional<Begin> launch;
    std::stop_source connection;
    std::atomic<uint64_t> gate{1};
    std::atomic<HWND> hud{},overlay{},frame_sink{};
    std::atomic<UINT> frame_msg{};
    std::atomic<bool> hotkey{},frame_pending{};
    std::atomic<uint64_t> previewId{},previewGen{};
    HANDLE previewWake{};
    std::deque<uint64_t> searches;
    bool previewRunning{};
    uint64_t expires{};
    std::deque<Command> commands;
    std::vector<InkEvent> ink;
    std::vector<std::wstring> clips;
    std::shared_ptr<RuntimeMetrics> metrics;
    std::shared_ptr<net::Peer> peer;
    std::jthread manager,preview;
    explicit Impl(bool test);
    ~Impl();
    void post(CommandData data,bool invalidate=false);
    void start(Begin b);
    void cancel();
    void main(std::stop_token stop);
    void serve(Begin&,std::stop_token);
    void previews(std::stop_token);
    bool match(const std::wstring& shown,const std::wstring& remote,std::stop_token);
    void connection_phase(ConnectPhase, std::stop_token);
    std::vector<Monitor> monitors() const;
    Monitor find(uint64_t id)const;
    void publish_ink(InkEvent e);
    void clear_session(State next,std::wstring message={});
    bool hud_alive() const;
    bool overlay_safe()const;
    void set_preview(uint64_t id);
    void wake_preview() noexcept { if(previewWake) SetEvent(previewWake); }
    void notify_frame() noexcept;
};
}

