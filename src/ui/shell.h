#pragma once
#include "overlay/layer.h"
#include "app/display_lease.h"
#include "app/update.h"
#include <future>
#include "ui/menu.h"
#include <array>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace sher::ui {

enum class Command {
    None, Home, Settings, Theme, Language,
    Listen, Join, CopyCode, Stop, Monitor, Preview, Quality, Size, Rate, Mode,
    Help, History, Device0, Device1, Device2, Device3, Device4,
    Approve, Deny, PermitInk, PermitMouse, PermitKeys, PermitClip, PermitAudio, MuteAudio, Apply, Revoke,
    View, Tool, Draw, Style, Undo, Redo, Clear, Control, Clip, Stats, Full, Collapse,
    Confirm, Cancel, Type, Dismiss, AcceptClip, CaptureVisibility, UpdateCheck, UpdateSetup, UpdateZip
};
enum class Page { Home, Settings, Help, History };
enum class Mode { View, Draw, Control };
enum class Dialog { None, Text, Type, Switch, Quality, Clear, SendClip, ReceiveClip, Control, ControlHelp };
enum class Variant { Normal, Primary, Danger, Soft, Ghost, Outline, Selected, Active };

struct Action {
    Command cmd{};
    Rect rect{};
    bool enabled{};
    std::wstring hint;
};
struct Surface {
    HWND hwnd{};
    WindowPaint paint;
    float scale{1}, w{}, h{};
    Point pointer{-1,-1};
    bool tracking{};
    std::vector<Action> actions;
    Command hover{}, press{}, focus{};
    bool keyboard{};
    void measure(float minw,float minh);
    const Action* find(Point p) const;
    const Action* find(Command cmd) const;
    Point pos(LPARAM l) const noexcept;
    void invalidate() const;
};
struct Config {
    // Keep the dropdown, quick chips and persisted DWORD on the same allow-list.
    static constexpr std::array<int,4> frame_rates{15,30,60,120};
    static constexpr int checked_fps(DWORD value) noexcept {
        for(const int rate:frame_rates) if(value==static_cast<DWORD>(rate))return rate;
        return Quality{}.fps;
    }
    int theme{};
    bool en{};
    Quality quality{};
    bool persistent{true}; // The offline fixture must not touch real UI settings.
    void load();
    void save() const;
    bool dark() const noexcept;
};
struct Tool {
    InkTool type{InkTool::Pen};
    Color color{0x1474FF};
    float width{4},opacity{1},text_size{28};
    uint32_t ttl{};
    bool colored{};
    InkEvent style() const;
};

bool copy_text(HWND h,std::wstring_view text);
std::wstring paste_text(HWND h);

class Shell {
    friend struct NativeUiTests;
    using Clock=std::chrono::steady_clock;
    Engine& engine_;
    HINSTANCE instance_{};
    Surface main_,hud_;
    MenuPopup menu_;
    HWND overlay_{},code_{},entry_{},out_code_{};
    HFONT font_{},digits_font_{};
    int font_px_{};
    // The private-desktop fixture substitutes memory for the system clipboard.
    struct CodeClipboard {
        decltype(&paste_text) read{paste_text};
        decltype(&copy_text) write{copy_text};
    } code_clipboard_;
    HBRUSH edit_brush_{};
    Graphics graphics_;
    Layer layer_;
    Config config_;
    Quality staged_{};
    Theme theme_{Theme::make(false)};
    Snapshot snap_;
    std::vector<Monitor> monitors_;
    std::vector<std::wstring> history_;
    uint64_t selected_{}, switch_id_{}, last_stats_{}, last_hud_{}, last_notice_{}, last_hover_{},
             monitor_generation_{}, req_session_{}, stroke_serial_{}, pending_since_{};
    unsigned interval_{};
    bool hot_{}, session_watch_{}, preview_{}, restricted_{}, overlay_ok_{}, hud_ok_{}, destroying_{}, stopping_{},
         fullscreen_{}, draining_{}, collapsed_{}, stats_{}, switching_{}, in_tick_{},
         ime_{}, composing_{}, approval_sent_{};
    bool internet_code_available_{};
    bool last_host_{}; // Keep intent only, never a used code.
    int hud_errors_{};
    WINDOWPLACEMENT placement_{sizeof(WINDOWPLACEMENT)};
    DWORD old_style_{};
    Page page_{Page::Home};
    Dialog dialog_{Dialog::None};
    Mode mode_{Mode::View};
    std::wstring notice_,incoming_clip_,code_echo_;
    Permissions grants_{true,false,false,false,false,false};
    std::shared_ptr<const Frame> presented_;
    ink::Board board_;
    ink::Drafts drafts_;
    Tool tool_;
    Rect video_area_{},video_pixels_{},stats_area_{},indicator_{},tip_{},notice_box_{};
    RECT host_rect_{};
    std::optional<InkEvent> pending_stroke_;
    Point text_point_{};
    unsigned remote_buttons_{};
    std::array<uint8_t,256> remote_keys_{};
    uint64_t retry_since_{};
    bool shown_control_{},display_paused_{};
    bool current_display() const noexcept {
        return presented_ && presented_->display && presented_->session==snap_.session &&
               presented_->monitor==snap_.monitor && presented_->display->interval(DisplayLease::clock_us());
    }
    HWND pointer_hwnd_{};
    bool overlay_dirty_{};
    std::wstring_view tr(const wchar_t* jp,const wchar_t* en) const noexcept {return config_.en?en:jp;}
    static LRESULT CALLBACK window(HWND,UINT,WPARAM,LPARAM);
    static LRESULT CALLBACK edit(HWND,UINT,WPARAM,LPARAM,UINT_PTR,DWORD_PTR);
    LRESULT message(HWND,UINT,WPARAM,LPARAM);
    bool init(int show);
    void dispose();
    void appearance();
    void update_edits();
    void edit_rect(HWND,Rect,bool show);
    void tick();
    void poll_update();
    void start_update(bool download, bool portable=false);
    bool update_idle() const noexcept {
        return !destroying_ && !stopping_ && !draining_ &&
            dialog_==Dialog::None && (snap_.state==State::Idle || snap_.state==State::Error);
    }
    std::future<update::Result> update_job_;
    update::Result update_result_{update::Status::None};
    bool update_fetch_{}, update_auto_{};
    void transition(const Snapshot& old);
    bool hide_from_capture(bool verify=false);
    void toggle_capture_visibility();
    // The opt-in is per displayed generation, never a persistent preference.
    bool capture_visible_{},capture_blocked_{},capture_changing_{};
    uint64_t capture_session_{},capture_monitor_{};
    bool capture_scope_ok() const noexcept {
        return !capture_blocked_ && !capture_changing_ && (!capture_visible_ ||
            (viewer() && !snap_.host && snap_.permissions.view && !draining_ && !switching_ &&
             dialog_==Dialog::None && snap_.session && snap_.monitor &&
             snap_.session==capture_session_ && snap_.monitor==capture_monitor_));
    }
    void repaint();
    bool request_code_ready() const noexcept;
    bool current_request_code() const;
    bool accepting_code() const noexcept {
        return (snap_.state==State::Idle || snap_.state==State::Error) && page_==Page::Home &&
               dialog_==Dialog::None && !draining_ && capture_scope_ok() && internet_code_available_;
    }
    void paste_request_code();
    void invalid_request_code();
    static bool valid_request_code(std::wstring_view code) noexcept;
    bool can_approve() const noexcept;
    bool show_connection_error() const noexcept {
        return snap_.state==State::Error && !snap_.message.empty() && !preview_;
    }
    std::wstring route_label(std::wstring_view route) const;
    std::wstring connection_error() const;
    void notify(std::wstring_view s);
    void command(Command,Surface&);
    void stop();
    void disconnect_hotkey(bool on);
    void toggle_full();
    void dialog(Dialog);
    void confirm();
    void invoke_clip(bool receive);
    void reset_grants();
    void revoke();
    void set_mode(Mode mode);
    void refresh_monitors();
    bool position_host(uint64_t id,bool approving);
    void minimize_for_control(const Snapshot& old);
    bool publish_layer();
    const Monitor* monitor(uint64_t id) const;
    std::wstring monitor_label(uint64_t id) const;
    std::wstring state_name() const;
    void refresh_menu();
    bool limited_rate() const noexcept;
    bool relayed() const noexcept;
    Quality effective_quality(Quality requested) const noexcept;
    std::wstring quality() const;
    std::wstring quality(const Quality& q) const;
    std::wstring video_mode(VideoMode mode) const;
    std::wstring tool_name(InkTool type) const;
    bool verifying() const noexcept {return snap_.state==State::Verifying;}
    bool live() const noexcept {return snap_.state==State::Sharing || snap_.state==State::Viewing;}
    bool viewer() const noexcept {return snap_.state==State::Viewing;}
    bool host() const noexcept {return snap_.state==State::Sharing;}
    const Frame* viewer_frame() const noexcept {
        const auto* f=snap_.frame.get();
        return capture_scope_ok() && viewer() && !draining_ && f && f->width && f->height &&
               f->session==snap_.session && f->monitor==snap_.monitor ? f : nullptr;
    }
    bool pending() const noexcept {return snap_.state==State::Pending;}
    bool can_draw() const noexcept {return snap_.permissions.ink && ((host()&&overlay_ok_) || viewer());}
    bool remote_allowed() const noexcept;
    bool over_video_controls(Point) const noexcept;
    Rect overlay_rect() const noexcept;
    void gesture(HWND,UINT,Point);
    void emit_ink(InkOp);
    void cancel_stroke();
    void control_mouse(UINT,WPARAM,Point);
    bool control_key(UINT,WPARAM,LPARAM);
    bool control_text(std::wstring_view);
    bool holding_input() const noexcept;
    void release_input();
    void clear_viewport();
    void focus_step(int direction);
    bool key(WPARAM,LPARAM,bool from_edit);
    void popup(Command,Surface&);
    void populate_menu(Command);
    void close_menu();
    void apply_menu(UINT id);
    bool menu_key(WPARAM,LPARAM);
    LRESULT menu_message(UINT,WPARAM,LPARAM);
    void paint_menu();
    bool menu_open(Command cmd,HWND owner) const noexcept {return menu_.open && menu_.cmd==cmd && menu_.owner==owner;}
    void paint(HWND);
    void dashboard(Canvas&,Surface&);
    void home(Canvas&,Surface&,Rect);
    void settings(Canvas&,Surface&,Rect);
    void devices(Canvas&,Surface&,Rect);
    void consent(Canvas&,Surface&,Rect);
    void dialog_view(Canvas&,Surface&);
    void toolbar(Canvas&,Surface&);
    void watch(Canvas&,Surface&);
    void statistics(Canvas&,Surface&);
    void tooltip(Canvas&,Surface&);
    void action(Canvas&,Surface&,Command,Rect,std::wstring_view,Icon,Variant=Variant::Normal,
                bool enabled=true,std::wstring_view hint={},bool dropdown=false);
    void toggle(Canvas&,Surface&,Command,Rect,std::wstring_view,std::wstring_view,bool,bool);
    void heading(Canvas&,Rect,Icon,std::wstring_view);
public:
    Shell(HINSTANCE instance,Engine& e):engine_(e),instance_(instance){}
    ~Shell(){dispose();}
    int run(int show);
};

inline float px(LONG n) noexcept {return static_cast<float>(n);}
inline int ipx(float f) noexcept {return static_cast<int>(std::lround(f));}
inline std::wstring str(std::wstring_view v) {return std::wstring(v);}
std::wstring input_text(HWND h);
std::wstring short_peer(std::wstring_view s);
}  // namespace sher::ui
