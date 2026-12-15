// Isolated offline UI test executable. This file replaces Engine at link time.
// No network/media/SendInput or user-desktop API is linked to the test backend.
// The test never switches the interactive desktop or reads its display surface.
#include "ui/shell.h"
#include "ui/viewer_input.h"
#include <windows.h>
#include <commctrl.h>
#include <wincodec.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <utility>
#include <vector>
#pragma comment(lib,"windowscodecs.lib")

namespace {
int checks{};
void require(bool ok,int line) {
    ++checks;
    if(!ok) {
        std::fprintf(stderr,"FAIL: UI check line %d (Win32=%lu)\n",line,GetLastError());
        std::exit(1);
    }
}
#define CHECK(...) require((__VA_ARGS__),__LINE__)
sher::Snapshot snapshot_data;
std::vector<sher::InkEvent> sent;
std::vector<sher::InputEvent> controls;
unsigned releases{},approved{},rendered_count{},disconnects{},attempts{},denied{},mute_calls{},issued{};
sher::Permissions approved_permissions{};
bool seen_internet{};
std::wstring test_clipboard;
unsigned code_reads{},code_writes{};
std::wstring seen_code;
}
namespace sher {
struct Engine::Impl {};
Engine::Engine()=default;
Engine::~Engine()=default;
void Engine::set_hud(HWND,bool){}
void Engine::set_overlay(HWND){}
void Engine::set_frame_sink(HWND,UINT){}
bool Engine::internet_code_available() const {return true;}
std::vector<Monitor> Engine::monitors() const {
    return {{101,L"Test A",{0,0,2560,1440},true},{102,L"Test B",{-1080,0,0,1920},false}};
}
Snapshot Engine::snapshot() const {return snapshot_data;}
void Engine::listen(bool internet){seen_internet=internet;++issued;}
void Engine::connect(std::wstring code,bool internet){seen_code=std::move(code);seen_internet=internet;++attempts;}
// Intentionally no confirm_match implementation: a UI call to it must fail at link time.
void Engine::preview(uint64_t){}
void Engine::approve(uint64_t,Permissions p,Quality){++approved;approved_permissions=p;}
void Engine::deny(){++denied;snapshot_data={};}
void Engine::set_audio_muted(bool muted){++mute_calls;snapshot_data.audio_muted=muted;}
void Engine::switch_monitor(uint64_t id){
    snapshot_data.selected_id=id;
    snapshot_data.permissions.mouse=false;snapshot_data.permissions.keyboard=false;
    snapshot_data.permissions.clipboard=false;snapshot_data.permissions.audio=false;
    ++snapshot_data.monitor;
}
void Engine::set_permissions(Permissions p){snapshot_data.permissions=p;++snapshot_data.monitor;}
void Engine::set_quality(Quality q){snapshot_data.quality=q;snapshot_data.permissions.mouse=false;snapshot_data.permissions.keyboard=false;++snapshot_data.monitor;}
void Engine::disconnect(){++disconnects;snapshot_data={};}
void Engine::send_ink(InkEvent e){sent.push_back(std::move(e));}
std::vector<InkEvent> Engine::drain_ink(){return {};}
void Engine::send_input(InputEvent e){if(e.op==InputOp::Release)++releases;controls.push_back(std::move(e));}
void Engine::send_clipboard(std::wstring){}
std::vector<std::wstring> Engine::drain_clipboard(){return {};}
void Engine::rendered(double){++rendered_count;}
}
namespace sher::ui {
namespace {
void png(IWICBitmap* bitmap,IWICImagingFactory* wic,const std::filesystem::path& path) {
    ComPtr<IWICStream> stream;ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    CHECK(SUCCEEDED(wic->CreateStream(stream.GetAddressOf())));
    CHECK(SUCCEEDED(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE)));
    CHECK(SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng,nullptr,encoder.GetAddressOf())));
    CHECK(SUCCEEDED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache)));
    CHECK(SUCCEEDED(encoder->CreateNewFrame(frame.GetAddressOf(),nullptr)));
    CHECK(SUCCEEDED(frame->Initialize(nullptr)));
    CHECK(SUCCEEDED(frame->WriteSource(bitmap,nullptr)));
    CHECK(SUCCEEDED(frame->Commit()));CHECK(SUCCEEDED(encoder->Commit()));
}
}
struct NativeUiTests {
    static void layout(Shell& app,Surface& s,UINT width,UINT height,const wchar_t* name,bool save) {
        ComPtr<IWICImagingFactory> wic;
        CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(wic.GetAddressOf()))));
        ComPtr<IWICBitmap> bmp;ComPtr<ID2D1RenderTarget> target;
        CHECK(SUCCEEDED(wic->CreateBitmap(width,height,GUID_WICPixelFormat32bppPBGRA,
            WICBitmapCacheOnLoad,bmp.GetAddressOf())));
        const auto p=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
        CHECK(SUCCEEDED(app.graphics_.d2d->CreateWicBitmapRenderTarget(bmp.Get(),p,target.GetAddressOf())));
        s.scale=1;s.w=static_cast<float>(width);s.h=static_cast<float>(height);
        s.actions.clear();target->BeginDraw();
        target->Clear(D2D1::ColorF(app.theme_.bg));
        Canvas c(app.graphics_,target.Get());
        if(s.hwnd==app.hud_.hwnd || app.viewer())app.toolbar(c,s);else app.dashboard(c,s);
        if(app.dialog_!=Dialog::None && s.hwnd!=app.hud_.hwnd)app.dialog_view(c,s);
        CHECK(SUCCEEDED(target->EndDraw()));
        if(save)png(bmp.Get(),wic.Get(),std::filesystem::path(name).concat(L".png"));
        for(size_t i=0;i<s.actions.size();++i) {
            const auto& a=s.actions[i];const auto r=a.rect;
            CHECK(r.l>=0 && r.t>=0 && r.r<=s.w && r.b<=s.h && r.w()>12 && r.h()>=20);
            for(size_t j=i+1;j<s.actions.size();++j) {
                const auto& b=s.actions[j];
                const bool overlap=std::min(r.r,b.rect.r)-std::max(r.l,b.rect.l)>.5f &&
                                   std::min(r.b,b.rect.b)-std::max(r.t,b.rect.t)>.5f;
                if(overlap)std::fprintf(stderr,"Overlapping buttons: %d %d\n",
                    static_cast<int>(a.cmd),static_cast<int>(b.cmd));
                CHECK(!overlap);
            }
        }
    }
    static void menu_layout(Shell& app,const wchar_t* name,bool save) {
        CHECK(app.menu_.open && app.menu_.w>100.f && app.menu_.h>30.f);
        const UINT width=static_cast<UINT>(std::ceil(app.menu_.w));
        const UINT height=static_cast<UINT>(std::ceil(app.menu_.h));
        ComPtr<IWICImagingFactory> wic;
        CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(wic.GetAddressOf()))));
        ComPtr<IWICBitmap> bmp;ComPtr<ID2D1RenderTarget> target;
        CHECK(SUCCEEDED(wic->CreateBitmap(width,height,GUID_WICPixelFormat32bppPBGRA,
            WICBitmapCacheOnLoad,bmp.GetAddressOf())));
        const auto p=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
        CHECK(SUCCEEDED(app.graphics_.d2d->CreateWicBitmapRenderTarget(bmp.Get(),p,target.GetAddressOf())));
        target->BeginDraw();
        target->Clear(D2D1::ColorF(app.theme_.card));
        Canvas c(app.graphics_,target.Get());
        app.menu_.render(c,app.theme_,app.config_.dark());
        CHECK(SUCCEEDED(target->EndDraw()));
        if(save)png(bmp.Get(),wic.Get(),std::filesystem::path(name).concat(L".png"));
        for(size_t i=0;i<app.menu_.entries.size();++i) {
            const auto& a=app.menu_.entries[i];
            const auto r=a.rect;
            CHECK(r.l>=0 && r.t>=0 && r.r<=app.menu_.w+.5f && r.b<=app.menu_.content_h+.5f &&
                  r.w()>10.f && r.h()>=8.f);
            for(size_t j=i+1;j<app.menu_.entries.size();++j) {
                const auto& b=app.menu_.entries[j];
                const bool overlap=std::min(r.r,b.rect.r)-std::max(r.l,b.rect.l)>.5f &&
                                   std::min(r.b,b.rect.b)-std::max(r.t,b.rect.t)>.5f;
                if(overlap)std::fprintf(stderr,"Overlapping menu entries: %zu %zu\n",i,j);
                CHECK(!overlap);
            }
        }
    }
    static void press(Surface& surface,Command cmd) {
        // Exercise the real window procedure and its hit-testing, never SendInput.
        const auto* action=surface.find(cmd);
        CHECK(action && action->enabled);
        const auto r=action->rect;
        const auto at=MAKELPARAM(ipx((r.l+r.r)*.5f*surface.scale),ipx((r.t+r.b)*.5f*surface.scale));
        SendMessageW(surface.hwnd,WM_LBUTTONDOWN,MK_LBUTTON,at);
        CHECK(surface.press==cmd);
        SendMessageW(surface.hwnd,WM_LBUTTONUP,0,at);
        CHECK(surface.press==Command::None);
    }
    static void request_codes(Shell& app,bool save) {
        auto& m=app.main_;
        CHECK(!app.config_.persistent && app.internet_code_available_ && !attempts && !issued && !approved);
        // A desktop does not isolate the system clipboard. Only substitute in-memory
        // data, and verify the subclass is installed before dispatching edit messages.
        app.code_clipboard_.read=[](HWND){++code_reads;return test_clipboard;};
        app.code_clipboard_.write=[](HWND,std::wstring_view text){++code_writes;test_clipboard=text;return true;};
        for(auto field:{app.code_,app.out_code_}) {
            DWORD_PTR data{};
            CHECK(GetWindowSubclass(field,Shell::edit,1,&data) && data==reinterpret_cast<DWORD_PTR>(&app));
        }
        CHECK(SendMessageW(app.code_,EM_GETLIMITTEXT,0,0)>4);
        const auto enter=[&] {
            SetFocus(app.code_);CHECK(GetFocus()==app.code_);
            SendMessageW(app.code_,WM_KEYDOWN,VK_RETURN,0);
        };
        for(bool dark:{false,true}) {
            const auto before=attempts;
            app.theme_=Theme::make(dark);
            CHECK(app.accepting_code());
            layout(app,m,830,570,dark?L"ja-home-dark":L"ja-home-light",save);
            CHECK(m.find(Command::Listen)->hint==L"リクエストコードを生成" &&
                  m.find(Command::Join)->hint==L"リクエストを送信");
            for(auto invalid:{L"",L"123",L"12345",L"0000#old",L"127.0.0.1:2048#legacy",L"@room#secret",
                              L" 0042",L"0042 ",L"１２３４",L"00２1",L"0x34",L"+123",L"12 3",L"0000\t",
                              L"100.100.10.1 0142",L"SSP4 test-demo.trycloudflare.com AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA AAAAAAAAAAAAAAAAAAAAAA"}) {
                SetWindowTextW(app.code_,invalid);press(m,Command::Join);
                CHECK(attempts==before && !app.notice_.empty() && app.accepting_code());
                test_clipboard=invalid;
                SetWindowTextW(app.code_,L"9876"); // A failed paste must not leave a stale valid code.
                const auto reads=code_reads;
                SendMessageW(app.code_,WM_PASTE,0,0);
                CHECK(code_reads==reads+1 && input_text(app.code_).empty() && !app.notice_.empty());
                enter();CHECK(attempts==before && !issued && !approved);
            }
            for(const auto& invalid:{std::wstring(L"0042\r\n1234"),std::wstring(L"0042\n"),std::wstring(L"0042\r"),
                                     std::wstring(L"0042\0x",6),std::wstring(8193,L'7')}) {
                test_clipboard=invalid;
                SendMessageW(app.code_,WM_PASTE,0,0);
                CHECK(input_text(app.code_).empty());enter();CHECK(attempts==before);
            }
            SetWindowTextW(app.code_,L"");
            for(auto key:std::wstring_view(L"123456"))SendMessageW(app.code_,WM_CHAR,key,0);
            CHECK(input_text(app.code_).size()>4);enter();CHECK(attempts==before);
            SetWindowTextW(app.code_,L"");
            for(auto key:std::wstring_view(L"0000"))SendMessageW(app.code_,WM_CHAR,key,0);
            CHECK(input_text(app.code_)==L"0000" && attempts==before);
            app.composing_=true;enter();CHECK(attempts==before);
            app.composing_=false;enter();
            CHECK(seen_code==L"0000" && seen_internet && attempts==before+1 && input_text(app.code_).empty());
            test_clipboard=L"0042";
            SetWindowTextW(app.code_,L"99");SendMessageW(app.code_,WM_PASTE,0,0);
            CHECK(input_text(app.code_)==L"0042" && attempts==before+1);
            layout(app,m,830,570,dark?L"ja-entered-dark":L"ja-entered-light",save);
            press(m,Command::Join);
            CHECK(seen_code==L"0042" && seen_internet && attempts==before+2 && input_text(app.code_).empty());
        }
        app.theme_=Theme::make(false);
        CHECK(attempts==4 && !issued && !approved && !code_writes);
        app.notice_.clear();
        std::printf("Request codes: unified Worker, WM_PASTE (%u memory reads), Enter, click, overflow and leading zeroes verified.\n",code_reads);
    }
    static void internet(Shell& app,bool save) {
        app.snap_={};snapshot_data={};
        auto& m=app.main_;
        CHECK(!app.config_.persistent && app.internet_code_available_ && input_text(app.code_).empty());
        for(bool english:{false,true}) {
            app.config_.en=english;app.theme_=Theme::make(english);
            layout(app,m,830,570,english?L"en-home-min":L"ja-home-min",save);
            const auto* code=m.find(Command::Listen);
            CHECK(code && code->enabled && code->hint==(english?L"Generate request code":L"リクエストコードを生成"));
            CHECK(code->rect.w()==m.find(Command::Quality)->rect.w() && code->rect.t>m.find(Command::Quality)->rect.b);
            CHECK(m.find(Command::Join)->hint==(english?L"Send request":L"リクエストを送信"));
            press(m,Command::Help);
            CHECK(app.page_==Page::Help && !issued);
            layout(app,m,830,570,english?L"en-help":L"ja-help",save);
            CHECK(!m.find(Command::Listen) && !m.find(Command::Join) && m.find(Command::Home));
            const auto reads=code_reads;
            app.command(Command::Listen,m);app.command(Command::Join,m);
            SendMessageW(app.code_,WM_PASTE,0,0);
            CHECK(code_reads==reads && !issued && attempts==4);
            press(m,Command::Home);
            CHECK(!issued && app.accepting_code() && app.page_==Page::Home);
        }
        app.page_=Page::Settings;layout(app,m,830,570,L"en-settings-min",save);
        app.page_=Page::Home;
        if(app.restricted_) {
            // Don't register a system hotkey in a fixture. The engine only records the requested path.
            app.hot_=true;
            layout(app,m,830,570,L"en-home-min",save);
            const auto before=issued;
            press(m,Command::Listen);
            CHECK(issued==before+1 && seen_internet && !approved);
            app.hot_=false;
        }
        snapshot_data={};
        snapshot_data.host=true;snapshot_data.state=State::Connecting;
        snapshot_data.phase=ConnectPhase::Signaling;app.tick();
        layout(app,m,830,570,L"en-code-start",save);
        CHECK(app.state_name()==L"Preparing" && m.find(Command::Stop) && !m.find(Command::Join));
        snapshot_data.host=false;app.tick();CHECK(app.state_name()==L"Finding peer");
        snapshot_data.host=true;snapshot_data.state=State::Listening;
        snapshot_data.remaining_seconds=65;snapshot_data.code=L"0042";app.tick();
        // A code that did not originate from the Worker never reaches the edit or clipboard.
        layout(app,m,830,570,L"en-no-legacy-code",false);
        CHECK(!app.current_request_code() && input_text(app.out_code_).empty() && !m.find(Command::CopyCode)->enabled);
        app.command(Command::CopyCode,m);CHECK(!code_writes);
        snapshot_data.wan_ready=true;app.tick();app.notice_.clear();
        layout(app,m,830,570,L"en-code-ready",save);
        CHECK(input_text(app.out_code_)==L"0042" && app.current_request_code() && m.find(Command::CopyCode)->enabled);
        test_clipboard.clear();
        press(m,Command::CopyCode);
        CHECK(test_clipboard==L"0042" && code_writes==1);
        SendMessageW(app.out_code_,EM_SETSEL,1,2);
        SendMessageW(app.out_code_,WM_COPY,0,0);
        CHECK(test_clipboard==L"0042" && code_writes==2);
        snapshot_data.code=L"00423";CHECK(!app.current_request_code());
        SendMessageW(app.out_code_,WM_COPY,0,0);
        app.tick();layout(app,m,830,570,L"en-code-invalid",false);
        CHECK(input_text(app.out_code_).empty() && !app.current_request_code() && !m.find(Command::CopyCode)->enabled && code_writes==2);
        snapshot_data.code=L"0120";app.tick();CHECK(app.current_request_code());
        snapshot_data.remaining_seconds=0;
        CHECK(!app.current_request_code());
        app.command(Command::CopyCode,m);CHECK(code_writes==2);
        app.tick();layout(app,m,830,570,L"en-expired",save);
        CHECK(app.state_name()==L"Expired");
        CHECK(!m.find(Command::CopyCode)->enabled && m.find(Command::Stop)->enabled);
        CHECK(input_text(app.out_code_).empty() && app.code_echo_.empty());
        snapshot_data.code.clear();
        app.tick();layout(app,m,830,570,L"en-code-expired",save);
        CHECK(app.state_name()==L"Expired" && m.find(Command::CopyCode)->hint==L"Copy request code");
        CHECK(!m.find(Command::CopyCode)->enabled && !app.current_request_code());
        snapshot_data.state=State::Connecting;snapshot_data.phase=ConnectPhase::Direct;
        app.tick();layout(app,m,830,570,L"en-p2p",save);
        CHECK(app.state_name()==L"Trying P2P" && m.find(Command::Stop)->enabled && !m.find(Command::CopyCode));
        snapshot_data.phase=ConnectPhase::Relay;app.tick();layout(app,m,830,570,L"en-relay",save);
        CHECK(app.state_name()==L"Trying relay" && !m.find(Command::Approve));
        snapshot_data.phase=ConnectPhase::Authenticating;app.tick();layout(app,m,830,570,L"en-securing",save);
        CHECK(app.state_name()==L"Securing link" && !m.find(Command::Approve));
        snapshot_data={};snapshot_data.state=State::Error;
        const auto issued_before_error=issued;
        snapshot_data.direct_unavailable=true;app.last_host_=true;
        snapshot_data.message=L"直接接続できません。別のネットワークでお試しください。 / Direct connection failed. Try another network.";
        app.tick();layout(app,m,830,570,L"en-retry",save);
        CHECK(app.connection_error()==L"Direct connection failed. Try another network.");
        CHECK(m.find(Command::Join)->enabled && m.find(Command::Listen)->enabled && m.find(Command::Help));
        app.config_.en=false;app.theme_=Theme::make(false);
        layout(app,m,830,570,L"ja-retry",save);
        app.last_host_=false;layout(app,m,830,570,L"ja-retry-guest",save);
        CHECK(issued==issued_before_error); // A failed request must not automatically create a new code.
        snapshot_data.direct_unavailable=false;app.tick();layout(app,m,830,570,L"ja-retry-other",save);
        CHECK(app.connection_error()==L"直接接続できません。別のネットワークでお試しください。");
        CHECK(input_text(app.code_).empty() && attempts==4);
        CHECK(app.show_connection_error());
        CHECK(app.route_label(L"Internet / TCP relay / DTLS")==L"インターネット · 暗号化TCP中継");
        for(bool en:{false,true}) {
            app.config_.en=en;app.theme_=Theme::make(en);
            // No comparison control or silent consent, even in a stale legacy test state.
            snapshot_data={};snapshot_data.state=State::Verifying;snapshot_data.remaining_seconds=60;
            snapshot_data.peer=en?L"Internet / P2P / DTLS":L"LAN / P2P / DTLS";
            app.tick();layout(app,m,830,570,en?L"en-incompatible":L"ja-incompatible",save);
            CHECK(m.find(Command::Stop) && !m.find(Command::Approve) && !m.find(Command::Join));
            for(const auto& action:m.actions)CHECK(!action.enabled || action.cmd==Command::Stop);
            app.command(Command::Approve,m);CHECK(!approved);
        }
        snapshot_data={};snapshot_data.state=State::Waiting;snapshot_data.remaining_seconds=85;
        app.tick();layout(app,m,830,570,L"en-approval",save);
        CHECK(m.find(Command::Stop)->enabled && !m.find(Command::Approve) && !m.find(Command::PermitAudio));
        snapshot_data={};app.tick();
        CHECK(approved==0 && attempts==4);
    }
    static void high_rate(Shell& app,bool save) {
        // Exercise the same conversions as the DWORD load/save path; do not touch
        // the user's registry, capture a desktop, or connect a real peer.
        CHECK(!app.config_.persistent && app.config_.quality.fps==60);
        for(const auto rate:{15,30,60,120})CHECK(Config::checked_fps(static_cast<DWORD>(rate))==rate);
        for(const DWORD invalid:{0ul,1ul,59ul,90ul,119ul,121ul,240ul,0xFFFFFFFFul})
            CHECK(Config::checked_fps(invalid)==60);
        auto& m=app.main_;
        auto& menu=app.menu_;
        auto rate_item=[&](UINT id)->const MenuEntry& {
            const auto it=std::find_if(menu.entries.begin(),menu.entries.end(),[id](const MenuEntry& e){return e.id==id;});
            CHECK(it!=menu.entries.end());
            return *it;
        };
        for(const bool en:{false,true}) {
            app.config_.en=en;app.theme_=Theme::make(en);
            app.config_.quality=Quality{};
            app.page_=Page::Settings;
            layout(app,m,830,570,en?L"en-settings-rate":L"ja-settings-rate",save);
            app.command(Command::Rate,m);
            CHECK(menu.open && !menu.stay_open && menu.entries.size()==4);
            CHECK(rate_item(212).checked && !rate_item(213).checked);
            CHECK(rate_item(213).label==L"120 FPS" && !rate_item(213).detail.empty());
            CHECK(app.menu_key(VK_END,0) && menu.focus==3);
            menu_layout(app,en?L"en-menu-rate":L"ja-menu-rate",save);
            CHECK(app.menu_key(VK_RETURN,0) && !menu.open);
            CHECK(app.config_.quality.fps==120 && app.quality().find(L"120 FPS")!=std::wstring::npos);
            layout(app,m,830,570,en?L"en-settings-120":L"ja-settings-120",save);
            app.command(Command::Rate,m);
            CHECK(rate_item(213).checked && !rate_item(212).checked);
            app.apply_menu(210);CHECK(app.config_.quality.fps==15 && !menu.open);
            app.page_=Page::Home;
            layout(app,m,830,570,en?L"en-home-15":L"ja-home-15",false);
            app.command(Command::Quality,m);
            CHECK(menu.open && menu.stay_open);
            app.apply_menu(203);app.apply_menu(222);app.apply_menu(213);
            CHECK(menu.open && rate_item(213).checked && !rate_item(212).checked);
            CHECK(app.config_.quality.fps==120 && app.config_.quality.height==1080 &&
                  app.config_.quality.mode==VideoMode::Quality);
            CHECK(rate_item(210).rect.t==rate_item(213).rect.t && rate_item(213).columns==4);
            const auto box120=rate_item(213).rect;
            CHECK(box120.w()>=65.f && box120.r<menu.w && box120.t>=0);
            const int hit=menu.hit({(box120.l+box120.r)*.5f,(box120.t+box120.b)*.5f});
            CHECK(hit>=0 && menu.entries[static_cast<size_t>(hit)].id==213);
            menu_layout(app,en?L"en-quality-120":L"ja-quality-120",save);
            app.apply_menu(214); // Not an offered rate.
            CHECK(app.config_.quality.fps==120 && menu.open);
            app.close_menu();
            // This session has to fall back without changing the next one's preference.
            app.snap_.state=State::Pending;app.snap_.host=true;app.snap_.remaining_seconds=70;
            app.snap_.stats.route=L"Internet / TCP relay / DTLS";
            app.snap_.supports_120=false;
            CHECK(app.limited_rate() && app.relayed());
            CHECK(app.quality().find(L"60 FPS")!=std::wstring::npos && app.config_.quality.fps==120);
            layout(app,m,830,570,en?L"en-limited-pending":L"ja-limited-pending",save);
            app.command(Command::Quality,m);
            CHECK(!rate_item(213).enabled && rate_item(212).checked);
            app.apply_menu(213);
            CHECK(app.config_.quality.fps==120 && app.dialog_==Dialog::None);
            app.snap_.stats.route=L"Internet / P2P / DTLS";
            app.pending_since_=GetTickCount64();snapshot_data=app.snap_;
            snapshot_data.supports_120=true;
            app.tick();
            CHECK(menu.open && rate_item(213).enabled && rate_item(213).checked);
            CHECK(app.quality().find(L"120 FPS")!=std::wstring::npos);
            snapshot_data.supports_120=false;
            snapshot_data.stats.route=L"Internet / TCP relay / DTLS";app.tick();
            CHECK(menu.open && !rate_item(213).enabled && rate_item(212).checked);
            app.close_menu();
            const auto before=app.snap_;
            app.snap_.state=State::Sharing;app.snap_.session=56;app.snap_.monitor=23;
            app.snap_.quality={1080,60,VideoMode::Quality};
            app.transition(before);
            CHECK(app.config_.quality.fps==120 && app.quality().find(L"60 FPS")!=std::wstring::npos);
            layout(app,m,830,570,en?L"en-limited-active":L"ja-limited-active",save);
            app.command(Command::Quality,m);
            CHECK(menu.open && !menu.stay_open && !rate_item(213).enabled && rate_item(212).checked);
            menu_layout(app,en?L"en-quality-relay":L"ja-quality-relay",save);
            app.apply_menu(212);
            CHECK(!menu.open && app.dialog_==Dialog::None && app.config_.quality.fps==120);
            // Change another setting on a capped route: preserve the preferred
            // rate, but never ask a live legacy/relay connection to send 120.
            snapshot_data=app.snap_;
            app.command(Command::Quality,m);app.apply_menu(220);
            CHECK(app.dialog_==Dialog::Quality && app.staged_.fps==120);
            app.confirm();
            CHECK(snapshot_data.quality.fps==60 && app.config_.quality.fps==120);
            CHECK(snapshot_data.quality.mode!=VideoMode::Quality &&
                  app.config_.quality.mode==snapshot_data.quality.mode);
            app.snap_=snapshot_data;
            app.snap_.stats.route=L"Internet / P2P / DTLS";
            CHECK(!app.relayed() && app.limited_rate()); // Legacy receiver on a direct route.
            layout(app,m,830,570,en?L"en-legacy-peer":L"ja-legacy-peer",save);
            app.snap_.supports_120=true;
            app.config_.quality.fps=60;
            snapshot_data=app.snap_;
            app.command(Command::Quality,m);
            CHECK(rate_item(213).enabled && !rate_item(213).checked);
            app.apply_menu(213);
            CHECK(!menu.open && app.dialog_==Dialog::Quality && app.staged_.fps==120);
            CHECK(snapshot_data.quality.fps==60 && app.config_.quality.fps==60);
            app.command(Command::Cancel,m);
            CHECK(app.dialog_==Dialog::None && snapshot_data.quality.fps==60 && app.config_.quality.fps==60);
            app.command(Command::Quality,m);app.apply_menu(213);app.confirm();
            CHECK(snapshot_data.quality.fps==120 && app.config_.quality.fps==120);
            app.snap_=snapshot_data;
            CHECK(app.quality().find(L"120 FPS")!=std::wstring::npos);
            app.snap_.video_width=1920;app.snap_.video_height=1080;
            app.snap_.stats.capture_fps=119.9;app.snap_.stats.encode_fps=119.7;
            app.snap_.stats.receive_fps=119.5;app.snap_.stats.render_fps=119.4;
            app.stats_=true;
            layout(app,m,830,570,en?L"en-stats-120":L"ja-stats-120",save);
            app.stats_=false;
            app.snap_={};snapshot_data={};app.page_=Page::Home;
            app.history_.clear();app.notice_.clear();app.board_.clear();
            CHECK(!app.limited_rate() && app.quality().find(L"120 FPS")!=std::wstring::npos);
        }
        app.config_.en=false;app.theme_=Theme::make(false);app.config_.quality=Quality{};
    }
    static void mapping() {
        using viewer_input::Result;
        CHECK(present_result(S_OK)==Presentation::Ready);
        CHECK(present_result(DXGI_ERROR_WAS_STILL_DRAWING)==Presentation::Busy);
        CHECK(present_result(DXGI_STATUS_OCCLUDED)==Presentation::Occluded);
        CHECK(present_result(DXGI_ERROR_DEVICE_REMOVED)==Presentation::Lost);
        CHECK(present_result(DXGI_ERROR_DEVICE_RESET)==Presentation::Lost);
        // At every scale, the first and last physical pixels remain distinct,
        // endpoint-exact and never extend into the surrounding letterbox.
        for(float scale:{.65f,.9f,1.f,1.25f,1.5f,1.75f,2.f,2.5f}) {
            const float width=std::round(1279*scale)/scale,height=std::round(851*scale)/scale;
            const auto top=viewer_input::notice_rect(width,height,true,{},Point{-1,-1});
            const auto approach=Point{std::round(width*.5f*scale)/scale,std::round((top.b+14)*scale)/scale};
            CHECK(!top.contains(approach) && viewer_input::near_notice(top,approach));
            CHECK(!viewer_input::near_notice({},Point{0,0}));
            const auto low=viewer_input::notice_rect(width,height,true,top,approach);
            CHECK(low.t>top.b && low.b<height && !viewer_input::near_notice(low,approach));
            CHECK(viewer_input::same(low,viewer_input::notice_rect(width,height,true,low,approach)));
            CHECK(viewer_input::same(top,viewer_input::notice_rect(width,height,false,low,approach)));
            // A jump from the bottom notice to the top and back cannot land
            // on an overlay under fractional DPI; the previous slot stays
            // sticky as long as it is clear of the local pointer.
            for(auto location:{Point{low.l,low.t},Point{low.r-1,low.b-1}}) {
                CHECK(viewer_input::same(top,viewer_input::notice_rect(width,height,true,low,location)));
                CHECK(viewer_input::same(top,viewer_input::notice_rect(width,height,true,top,location)));
            }
            for(auto size:{Point{2560,1440},Point{1080,1920},Point{1366,768},Point{1024,768}}) {
                const auto v=viewer_input::viewport(1279,851,scale,size.x,size.y);
                const auto dips=viewer_input::in_dips(v,scale);
                CHECK(v.l>=0 && v.t>=56.f*scale && v.r<=std::round(1279*scale) && v.b<=std::round(851*scale));
                CHECK(ipx(dips.l*scale)==v.l && ipx(dips.t*scale)==v.t &&
                      ipx(dips.r*scale)==v.r && ipx(dips.b*scale)==v.b);
                const auto a=v.normalize({v.l,v.t}),b=v.normalize({v.r-1,v.b-1});
                const auto inner=v.normalize({v.r-2,v.b-2});
                CHECK(a && a->x==0 && a->y==0 && b && b->x==1 && b->y==1);
                CHECK(inner && inner->x<1 && inner->y<1 &&
                      std::abs(v.place(*inner).x-(v.r-2))<.001f &&
                      std::abs(v.place(*inner).y-(v.b-2))<.001f);
                CHECK(!v.normalize({v.l-1,v.t}) && !v.normalize({v.l,v.t-1}) &&
                      !v.normalize({v.r,v.t}) && !v.normalize({v.l,v.b}));
                POINT first{},last{};
                const RECT negative{-2560,-200,0,1240};
                CHECK(input_detail::to_pixel(negative,a->x,a->y,first) && first.x==-2560 && first.y==-200);
                CHECK(input_detail::to_pixel(negative,b->x,b->y,last) && last.x==-1 && last.y==1239);
            }
        }
        CHECK(!viewer_input::viewport(640,50,1.25f,1920,1080).normalize({1,1}));
        CHECK(!viewer_input::viewport(640,480,0,1920,1080).normalize({1,1}));

        InputEvent e;
        unsigned held=0;
        const auto pointer=[&](UINT msg,WPARAM flags=0) {
            unsigned next=0;
            e={};const auto result=viewer_input::pointer(msg,flags,held,next,e);
            held=next;return result;
        };
        CHECK(pointer(WM_LBUTTONUP)==Result::Ignore);
        for(UINT down:{WM_LBUTTONDOWN,WM_LBUTTONDBLCLK}) {
            CHECK(pointer(down)==Result::Send && e.op==InputOp::LeftDown && held==1);
            CHECK(pointer(WM_MOUSEMOVE,MK_LBUTTON|MK_SHIFT)==Result::Send && e.op==InputOp::Move);
            CHECK(pointer(WM_RBUTTONDOWN)==Result::Ignore && held==1);
            CHECK(pointer(WM_RBUTTONUP)==Result::Ignore && held==1);
            CHECK(pointer(WM_LBUTTONUP)==Result::Send && e.op==InputOp::LeftUp && !held);
        }
        CHECK(pointer(WM_RBUTTONDOWN)==Result::Send && e.op==InputOp::RightDown && held==2);
        CHECK(pointer(WM_MOUSEMOVE,MK_RBUTTON)==Result::Send);
        CHECK(pointer(WM_RBUTTONUP)==Result::Send && e.op==InputOp::RightUp && !held);
        CHECK(pointer(WM_MBUTTONDOWN)==Result::Send && e.op==InputOp::MiddleDown && held==4);
        CHECK(pointer(WM_MOUSEMOVE,MK_MBUTTON)==Result::Send);
        CHECK(pointer(WM_MBUTTONUP)==Result::Send && e.op==InputOp::MiddleUp && !held);
        CHECK(pointer(WM_MOUSEWHEEL,MAKEWPARAM(0,15))==Result::Send && e.op==InputOp::Wheel && e.delta==15);
        CHECK(pointer(WM_MOUSEHWHEEL,MAKEWPARAM(0,static_cast<WORD>(-60)))==Result::Send &&
              e.op==InputOp::HWheel && e.delta==-60);
        CHECK(pointer(WM_MOUSEWHEEL,MAKEWPARAM(0,3600))==Result::Send && e.delta==1200);
        CHECK(pointer(WM_MOUSEWHEEL,0)==Result::Ignore);
        CHECK(pointer(WM_LBUTTONDOWN)==Result::Send && pointer(WM_MOUSEMOVE)==Result::Release);

        viewer_input::Keys keys{};
        const auto key=[&](UINT msg,WPARAM value,LPARAM bits=0) {
            e={};return viewer_input::key(msg,value,bits,keys,e);
        };
        constexpr LPARAM repeated=1ll<<30;
        for(auto local:{VK_ESCAPE,VK_F6,VK_F11,VK_LWIN,VK_RWIN,VK_MENU,VK_PACKET,VK_PROCESSKEY,0,300})
            CHECK(key(WM_KEYDOWN,static_cast<WPARAM>(local))==Result::Ignore);
        CHECK(key(WM_SYSKEYDOWN,'A')==Result::Ignore && key(WM_KEYUP,'A')==Result::Ignore);
        CHECK(key(WM_KEYDOWN,'A',repeated)==Result::Ignore && !keys['A']);
        CHECK(key(WM_KEYDOWN,VK_CONTROL)==Result::Send && e.op==InputOp::KeyDown);
        CHECK(key(WM_KEYDOWN,VK_CONTROL,1ll<<24)==Result::Ignore && keys[VK_CONTROL]==3);
        CHECK(key(WM_KEYUP,VK_CONTROL)==Result::Ignore && keys[VK_CONTROL]==2);
        CHECK(key(WM_KEYDOWN,VK_SHIFT,0x2a0000)==Result::Send);
        CHECK(key(WM_KEYDOWN,VK_SHIFT,0x360000|repeated)==Result::Ignore && keys[VK_SHIFT]==3);
        CHECK(key(WM_KEYUP,VK_SHIFT,0x360000)==Result::Ignore && keys[VK_SHIFT]==1);
        CHECK(key(WM_KEYDOWN,'S')==Result::Send && e.key=='S');
        CHECK(key(WM_KEYDOWN,'S',repeated)==Result::Ignore && keys['S']);
        CHECK(key(WM_KEYUP,'S')==Result::Send && e.op==InputOp::KeyUp);
        CHECK(key(WM_KEYUP,VK_SHIFT,0x2a0000)==Result::Send && e.key==VK_SHIFT);
        CHECK(key(WM_KEYUP,VK_CONTROL,1ll<<24)==Result::Send && e.key==VK_CONTROL);
        CHECK(key(WM_KEYDOWN,VK_RETURN,1ll<<24)==Result::Send && e.extended);
        CHECK(key(WM_KEYUP,VK_RETURN,1ll<<24)==Result::Send && e.extended);
        CHECK(std::all_of(keys.begin(),keys.end(),[](auto k){return !k;}));
        CHECK(input_detail::valid_text(L"日本語の確定文字列 🙂"));
        CHECK(!input_detail::valid_text(L"abc\n") && !input_detail::valid_text(std::wstring(1,wchar_t(0xd800))));
    }
    static void control_surface(Shell& app,bool save) {
        auto& m=app.main_;
        const auto snapshot=app.snap_;
        const auto engine_snapshot=snapshot_data;
        controls.clear();
        app.mode_=Mode::View;
        for(bool en:{false,true}) {
            app.config_.en=en;
            app.snap_.permissions={true,false,false,false,false};
            snapshot_data=app.snap_;
            layout(app,m,830,570,en?L"en-no-grant":L"ja-no-grant",save);
            CHECK(m.find(Command::Control)->enabled && !m.find(Command::Type)->enabled);
            app.command(Command::Control,m);
            CHECK(app.dialog_==Dialog::ControlHelp && app.mode_==Mode::View);
            layout(app,m,830,570,en?L"en-control-help":L"ja-control-help",save);
            CHECK(m.find(Command::Cancel) && !m.find(Command::Confirm));
            app.command(Command::Cancel,m);
            CHECK(app.mode_==Mode::View && app.dialog_==Dialog::None && controls.empty());
            app.snap_.permissions={true,false,true,false,false};
            snapshot_data=app.snap_;
            app.command(Command::Control,m);CHECK(app.dialog_==Dialog::Control);
            snapshot_data.permissions.keyboard=true; // different grant than the user reviewed
            app.confirm();
            CHECK(app.mode_==Mode::View && app.dialog_==Dialog::None);
            app.notice_.clear();
            app.command(Command::Stats,m);app.paint(m.hwnd);
            CHECK(app.stats_ && m.find(Command::Dismiss));
            const auto panel=app.stats_area_;
            const Point obscured{panel.l+48,panel.t+120};
            CHECK(app.video_area_.contains(obscured) && app.over_video_controls(obscured));
            app.command(Command::Control,m);app.confirm();
            CHECK(app.mode_==Mode::Control && !app.shown_control_);
            layout(app,m,830,570,en?L"en-controlling":L"ja-controlling",save);
            CHECK(m.find(Command::Type)->enabled && m.find(Command::View)->enabled);
            app.paint(m.hwnd);
            CHECK(app.shown_control_ && app.indicator_.w()==0 && app.video_pixels_.h()>1);
            CHECK(!app.over_video_controls({m.w*.5f,m.h-28}));
            CHECK(!app.stats_ && !m.find(Command::Dismiss) && !app.over_video_controls(obscured));
            // A network-resume banner used to block a top-center strip for 3.8 s.
            // Verify its real hit target moves with the painting, not through it.
            m.pointer={-1,-1};
            app.notify(L"Fresh video received. Control resumed.");app.paint(m.hwnd);
            for(int pass=0;pass<4;++pass) {
                const auto box=app.notice_box_;
                CHECK(std::abs(box.w()-545)<.01f && std::abs(box.h()-40)<.01f && box.t>=56 && box.b<m.h);
                m.pointer={m.w*.5f,box.t+20};
                CHECK(app.over_video_controls(m.pointer));
                app.paint(m.hwnd);
                CHECK(!app.over_video_controls(m.pointer));
                CHECK(app.over_video_controls({m.w*.5f,app.notice_box_.t+20}));
            }
            m.pointer={-1,-1};app.notice_.clear();app.paint(m.hwnd);
            CHECK(!app.notice_box_.w() && controls.empty() && !app.remote_allowed());
            // No activation without a foreground and a fresh video lease.
            for(UINT msg:{WM_MOUSEMOVE,WM_LBUTTONDOWN,WM_RBUTTONDOWN,WM_MOUSEWHEEL})
                app.control_mouse(msg,0,{app.video_pixels_.l+1,app.video_pixels_.t+1});
            CHECK(controls.empty() && !app.holding_input());
            // Simulate owned controls, never inject them into the operating system.
            app.remote_buttons_=1;app.remote_keys_[VK_CONTROL]=3;app.ime_=true;
            const auto before=releases;
            app.message(m.hwnd,WM_KILLFOCUS,0,0);
            CHECK(app.mode_==Mode::View && !app.holding_input() && !app.ime_ &&
                  releases==before+1 && controls.back().op==InputOp::Release);
            CHECK(controls.back().session==app.snap_.session && controls.back().monitor==app.snap_.monitor);
            app.message(m.hwnd,WM_ACTIVATEAPP,FALSE,0);CHECK(releases==before+1);
            controls.clear();
        }
        app.mode_=Mode::Control;app.remote_keys_['A']=1;app.remote_buttons_=1;
        app.message(m.hwnd,WM_CANCELMODE,0,0);
        CHECK(!app.holding_input() && controls.size()==1 && controls.back().op==InputOp::Release);
        app.remote_buttons_=1;app.message(m.hwnd,WM_CAPTURECHANGED,0,0);
        CHECK(!app.holding_input() && controls.size()==2);
        app.remote_buttons_=1;
        app.clear_viewport(); // also the explicit DPI/resize barrier
        CHECK(!app.holding_input() && !app.presented_ && !app.shown_control_ &&
              !app.video_pixels_.w() && !app.video_area_.w() && controls.size()==3);
        app.mode_=Mode::View;app.snap_=snapshot;snapshot_data=engine_snapshot;
        app.notice_.clear();app.paint(m.hwnd);
    }
    static void approval_and_audio(Shell& app,bool save) {
        auto& m=app.main_;auto& h=app.hud_;
        auto only_audio=[](const Permissions& p) {
            return p.view && p.audio && !p.ink && !p.mouse && !p.keyboard && !p.clipboard;
        };
        // All devices, code handling and media are replaced by the memory backend.
        // Never register a global hotkey from this test or open an audio endpoint.
        app.hot_=false;snapshot_data={};app.tick();app.selected_=101;
        app.command(Command::PermitAudio,m);CHECK(!app.grants_.audio);
        const auto initial_controls=controls.size();
        for(bool en:{false,true}) {
            app.config_.en=en;app.theme_=Theme::make(en);
            app.hot_=true;app.session_watch_=false;
            snapshot_data={};snapshot_data.state=State::Pending;
            snapshot_data.session=201;snapshot_data.host=true;snapshot_data.remaining_seconds=84;
            snapshot_data.peer=en?L"Internet / P2P / DTLS":L"LAN / P2P / DTLS";
            app.tick();
            const auto before=approved,declines=denied,mutes=mute_calls;
            CHECK(app.pending() && !app.grants_.audio && app.grants_.view && app.req_session_==201);
            app.pending_since_=GetTickCount64();
            app.command(Command::Approve,m);
            CHECK(approved==before && !app.approval_sent_);
            app.pending_since_=GetTickCount64()-1500;
            layout(app,m,830,570,en?L"en-audio-consent":L"ja-audio-consent",save);
            CHECK(m.find(Command::Approve)->enabled && m.find(Command::Deny)->enabled);
            CHECK(!m.find(Command::PermitMouse)->enabled && !m.find(Command::PermitKeys)->enabled);
            CHECK(m.find(Command::PermitAudio)->enabled &&
                  m.find(Command::PermitAudio)->hint==(en?L"Share PC audio":L"PCの音声を共有"));
            press(m,Command::PermitAudio);
            CHECK(only_audio(app.grants_) && !snapshot_data.permissions.audio && approved==before);
            layout(app,m,830,570,en?L"en-audio-opt-in":L"ja-audio-opt-in",save);
            // An incoming replacement cannot reuse the toggle, dwell, or click.
            ++snapshot_data.session;
            app.command(Command::Approve,m);
            CHECK(approved==before && !app.approval_sent_ && !app.grants_.audio &&
                  app.req_session_==202 && !app.can_approve());
            app.pending_since_=GetTickCount64()-1500;
            app.command(Command::PermitAudio,m);CHECK(only_audio(app.grants_));
            snapshot_data.remaining_seconds=0;app.tick();
            layout(app,m,830,570,L"audio-expired",false);
            CHECK(!m.find(Command::Approve)->enabled && !m.find(Command::PermitAudio)->enabled);
            app.command(Command::Approve,m);CHECK(approved==before);
            app.hot_=false;press(m,Command::Deny);
            CHECK(denied==declines+1 && !app.grants_.audio && !app.pending() && !app.draining_);

            app.hot_=app.session_watch_=true;
            snapshot_data.state=State::Pending;snapshot_data.session=301;
            snapshot_data.host=true;snapshot_data.remaining_seconds=80;
            snapshot_data.peer=en?L"Internet / P2P / DTLS":L"LAN / P2P / DTLS";
            app.tick();CHECK(!app.grants_.audio);
            app.pending_since_=GetTickCount64()-1500;
            layout(app,m,830,570,L"audio-new-request",false);
            if(en)press(m,Command::PermitAudio); // Test both default and explicit opt-in.
            CHECK(approved==before);
            press(m,Command::Approve);
            if(app.approval_sent_) {
                CHECK(approved==before+1 && approved_permissions.view && approved_permissions.audio==en);
                CHECK(!approved_permissions.keyboard && !approved_permissions.mouse &&
                      !approved_permissions.ink && !approved_permissions.clipboard);
                app.command(Command::Approve,m);app.command(Command::PermitAudio,m);
                CHECK(approved==before+1 && app.grants_.audio==en);
            } else {
                // Unsupported display affinity must fail closed rather than grant.
                CHECK(approved==before && !app.notice_.empty());
                std::puts("Private desktop: protected host approval unavailable.");
            }
            app.approval_sent_=false;
            app.snap_.state=State::Sharing;app.snap_.monitor=77;app.snap_.selected_id=101;
            app.snap_.permissions={true,false,false,false,false,true};app.grants_=app.snap_.permissions;
            snapshot_data=app.snap_;
            layout(app,m,830,570,en?L"en-audio-active":L"ja-audio-active",save);
            CHECK(!m.find(Command::Apply)->enabled && !m.find(Command::MuteAudio));
            app.command(Command::MuteAudio,m);CHECK(mute_calls==mutes);
            app.snap_.audio_failed=true;app.snap_.permissions.mouse=true;app.grants_=app.snap_.permissions;
            layout(app,m,830,570,en?L"en-audio-error":L"ja-audio-error",save);
            CHECK(!m.find(Command::Apply)->enabled && m.find(Command::Revoke)->enabled);
            app.snap_=snapshot_data;app.grants_=snapshot_data.permissions;
            layout(app,m,830,570,L"active-audio-reset",false);
            for(bool folded:{false,true}) {
                app.collapsed_=folded;
                layout(app,h,folded?294:760,56,folded?L"audio-bar-collapsed":L"audio-bar",save);
                CHECK(h.find(Command::Stop)->enabled && !h.find(Command::MuteAudio));
                if(!folded)CHECK(h.find(Command::Revoke)->enabled);
            }
            app.collapsed_=false;
            press(m,Command::PermitAudio);CHECK(!app.grants_.audio && snapshot_data.permissions.audio);
            layout(app,m,830,570,L"audio-disable",false);CHECK(m.find(Command::Apply)->enabled);
            press(m,Command::Apply);CHECK(!snapshot_data.permissions.audio && snapshot_data.permissions.view);
            app.snap_=snapshot_data;app.grants_=app.snap_.permissions;
            app.command(Command::PermitAudio,m);app.command(Command::Apply,m);
            CHECK(only_audio(snapshot_data.permissions));
            app.snap_=snapshot_data;app.grants_=app.snap_.permissions;
            app.command(Command::Revoke,h);
            CHECK(!snapshot_data.permissions.audio && !app.grants_.audio && snapshot_data.permissions.view);
            app.snap_=snapshot_data;app.grants_=app.snap_.permissions;
            app.command(Command::PermitAudio,m);app.command(Command::Apply,m);
            app.snap_=snapshot_data;app.grants_=app.snap_.permissions;
            app.staged_={720,30,VideoMode::Balanced};app.dialog_=Dialog::Quality;app.confirm();
            CHECK(only_audio(snapshot_data.permissions));
            app.snap_=snapshot_data;app.switch_id_=102;app.dialog_=Dialog::Switch;app.confirm();
            CHECK(!snapshot_data.permissions.audio && !app.grants_.audio);
            app.switching_=false;app.hot_=false;
            snapshot_data={};snapshot_data.state=State::Viewing;
            snapshot_data.session=401;snapshot_data.monitor=20;snapshot_data.permissions.view=true;
            app.tick();const auto muted_before=mute_calls;
            layout(app,m,830,570,L"audio-not-granted",false);
            CHECK(!m.find(Command::PermitAudio) && !m.find(Command::MuteAudio));
            app.command(Command::PermitAudio,m);app.command(Command::MuteAudio,m);
            CHECK(!app.grants_.audio && mute_calls==muted_before);
            snapshot_data.permissions.audio=true;app.tick();
            for(bool folded:{false,true}) {
                app.collapsed_=folded;
                for(UINT w:{760u,829u,830u,873u,874u,954u,1040u}) {
                    layout(app,m,w,570,en?L"en-audio-viewer":L"ja-audio-viewer",save && !folded && w==830);
                    CHECK(m.find(Command::MuteAudio)->enabled && m.find(Command::Stop)->enabled);
                    CHECK(!m.find(Command::PermitAudio) && m.find(Command::CaptureVisibility));
                }
            }
            app.collapsed_=false;
            layout(app,m,830,570,L"audio-mute",false);
            ++snapshot_data.session;press(m,Command::MuteAudio);--snapshot_data.session;
            ++snapshot_data.monitor;press(m,Command::MuteAudio);--snapshot_data.monitor;
            snapshot_data.permissions.audio=false;press(m,Command::MuteAudio);snapshot_data.permissions.audio=true;
            CHECK(mute_calls==muted_before);
            press(m,Command::MuteAudio);
            CHECK(mute_calls==muted_before+1 && snapshot_data.audio_muted && only_audio(snapshot_data.permissions));
            app.tick();layout(app,m,830,570,en?L"en-audio-muted":L"ja-audio-muted",save);
            CHECK(m.find(Command::MuteAudio)->hint==(en?L"Unmute shared audio":L"共有音声のミュートを解除"));
            press(m,Command::MuteAudio);app.tick();
            CHECK(!app.snap_.audio_muted && mute_calls==muted_before+2 && only_audio(snapshot_data.permissions));
            app.notice_.clear();snapshot_data.audio_failed=true;app.tick();
            CHECK(!app.notice_.empty() && app.viewer());
            layout(app,m,830,570,L"audio-viewer-error",false);
            CHECK(m.find(Command::MuteAudio)->hint.starts_with(en?L"Audio error":L"音声エラー"));
            snapshot_data={};app.tick();CHECK(!app.grants_.audio && !app.snap_.audio_muted);
            app.selected_=101;app.config_.quality={};
        }
        for(auto i=initial_controls;i<controls.size();++i)CHECK(controls[i].op==InputOp::Release);
        std::printf("Worker UI: %u grants, %u declines, %u viewer mute changes (memory backend only).\n",
                    approved,denied,mute_calls);
    }
    static void host_clearance(Shell& app) {
        // Private test desktop only. Use real unowned HWNDs and fake grants;
        // never register a hotkey, inject input, switch desktops or capture.
        const auto main=app.main_.hwnd,bar=app.hud_.hwnd;
        app.snap_={};app.snap_.state=State::Sharing;app.snap_.host=true;
        app.snap_.session=71;app.snap_.monitor=82;app.snap_.selected_id=101;
        app.snap_.permissions.view=true;app.grants_=app.snap_.permissions;
        app.selected_=101;app.mode_=Mode::View;app.dialog_=Dialog::None;
        app.collapsed_=false;app.hot_=app.session_watch_=true;
        const auto previous=app.snap_;
        CHECK(SetWindowPos(main,nullptr,60,75,940,670,SWP_NOZORDER|SWP_NOACTIVATE|SWP_SHOWWINDOW));
        CHECK(!IsIconic(main) && !GetWindow(bar,GW_OWNER));
        if(app.position_host(101,true)) {
            CHECK(IsWindowVisible(bar) && !IsIconic(bar));
            app.minimize_for_control(previous);CHECK(!IsIconic(main)); // view-only
            app.snap_.permissions.mouse=true;
            app.minimize_for_control(app.snap_);CHECK(!IsIconic(main)); // not newly granted
            app.session_watch_=false;app.minimize_for_control(previous);CHECK(!IsIconic(main));
            app.session_watch_=true;ShowWindow(bar,SW_HIDE);
            app.minimize_for_control(previous);CHECK(!IsIconic(main));
            ShowWindow(bar,SW_SHOWNOACTIVATE);
            const auto screen=app.host_rect_;
            app.host_rect_={-2560,0,0,1440};
            app.minimize_for_control(previous);CHECK(!IsIconic(main)); // not on this display
            app.host_rect_=screen;
            app.minimize_for_control(previous);
            const bool minimized=IsIconic(main)!=FALSE;
            CHECK(minimized || !app.notice_.empty()); // cloaked private desktop: manual fallback
            CHECK(IsWindowVisible(bar) && !IsIconic(bar) && GetFocus()!=bar);
            CHECK(app.hot_ && app.session_watch_ && app.snap_.permissions.mouse);
            if(minimized) {
                ShowWindow(main,SW_SHOWNOACTIVATE);
                CHECK(!IsIconic(main));
                app.minimize_for_control(app.snap_);CHECK(!IsIconic(main));
            }
            std::printf("Private desktop: grant=%s, HUD visible and unfocused\n",
                        minimized?"minimized once":"manual guidance");
        } else std::printf("Private desktop: WDA not available for minimization fixture\n");
        app.hot_=false;ShowWindow(bar,SW_HIDE);ShowWindow(main,SW_HIDE);
    }
    static void external_capture(Shell& app,bool save,bool widgets=true) {
        auto& m=app.main_;
        auto& h=app.hud_;
        const auto previous=app.snap_;
        DWORD shield{},before_hud{},before_menu{},actual{};
        const bool hud_checked=GetWindowDisplayAffinity(h.hwnd,&before_hud)!=FALSE;
        const bool menu_checked=GetWindowDisplayAffinity(app.menu_.hwnd,&before_menu)!=FALSE;
        CHECK(!app.capture_visible_ && !app.capture_blocked_);
        app.snap_={};app.snap_.state=State::Viewing;app.snap_.session=101;app.snap_.monitor=11;
        app.snap_.permissions.view=true;
        app.draining_=false;
        snapshot_data=app.snap_;
        // Exercise the real entry barrier, especially after the broad fixture
        // minimizes and re-shows the same HWND in the preceding host case.
        app.transition(previous);
        CHECK(!app.capture_visible_ && !app.capture_blocked_ && app.restricted_);
        CHECK(GetWindowDisplayAffinity(m.hwnd,&shield) && shield==0x11);
        const auto shown=[&] {
            auto f=std::make_shared<Frame>();
            f->width=32;f->height=18;f->session=app.snap_.session;f->monitor=app.snap_.monitor;
            f->serial=1;f->bgra.assign(f->width*f->height*4,static_cast<uint8_t>(f->monitor));
            app.snap_.frame=f;app.presented_=f;app.video_pixels_={0,56,320,236};app.retry_since_=0;
            snapshot_data=app.snap_;
        };
        const auto hidden=[&] {
            CHECK(!app.capture_visible_ && !app.capture_session_ && !app.capture_monitor_ &&
                  app.capture_scope_ok() && GetWindowDisplayAffinity(m.hwnd,&actual) && actual==0x11);
        };
        const auto opt_in=[&] {
            app.command(Command::CaptureVisibility,m);
            CHECK(app.capture_visible_ && app.capture_session_==app.snap_.session &&
                  app.capture_monitor_==app.snap_.monitor && app.capture_scope_ok() &&
                  GetWindowDisplayAffinity(m.hwnd,&actual) && actual==WDA_NONE);
        };
        // A blank viewer, an unpresented image, a queued click from an old
        // grant, or a stale session cannot silently authorize a new display.
        app.clear_viewport();
        app.command(Command::CaptureVisibility,m);hidden();
        shown();
        if(widgets)for(bool en:{false,true}) {
            app.config_.en=en;
            for(bool collapsed:{false,true}) {
                app.collapsed_=collapsed;
                layout(app,m,760,570,L"capture-compact",false);
                CHECK(m.find(Command::CaptureVisibility) && m.find(Command::CaptureVisibility)->enabled);
                layout(app,m,830,570,L"capture-default",false);
                CHECK(m.find(Command::CaptureVisibility)->rect.r<m.find(Command::Stop)->rect.l);
                layout(app,m,954,640,en?L"en-external-off":L"ja-external-off",save);
                CHECK(m.find(Command::CaptureVisibility)->rect.w()==140.f);
                layout(app,h,collapsed?294:760,56,L"capture-host",false);
                CHECK(!h.find(Command::CaptureVisibility));
            }
        }
        app.collapsed_=false;
        app.command(Command::CaptureVisibility,h);hidden();
        app.dialog_=Dialog::Type;app.command(Command::CaptureVisibility,m);hidden();
        app.dialog_=Dialog::None;
        ++snapshot_data.monitor;app.command(Command::CaptureVisibility,m);hidden();
        shown();++snapshot_data.session;app.command(Command::CaptureVisibility,m);hidden();
        shown();snapshot_data.permissions.view=false;app.command(Command::CaptureVisibility,m);hidden();
        shown();snapshot_data.state=State::Idle;app.command(Command::CaptureVisibility,m);hidden();
        shown();app.snap_.host=true;app.command(Command::CaptureVisibility,m);hidden();app.snap_.host=false;
        shown();app.switching_=true;app.command(Command::CaptureVisibility,m);hidden();app.switching_=false;
        shown();app.draining_=true;app.command(Command::CaptureVisibility,m);hidden();app.draining_=false;
        shown();app.presented_.reset();app.command(Command::CaptureVisibility,m);hidden();
        shown();app.retry_since_=1;app.command(Command::CaptureVisibility,m);hidden();
        shown();opt_in();
        // A normal frame update in the same grant must not revoke consent.
        auto newer=std::make_shared<Frame>(*app.snap_.frame);++newer->serial;app.snap_.frame=newer;
        CHECK(app.capture_scope_ok() && app.viewer_frame()==newer.get());
        if(widgets) {
            app.config_.en=false;layout(app,m,954,640,L"ja-external-capture-on",save);
            CHECK(m.find(Command::CaptureVisibility)->hint.find(L"オン")!=std::wstring::npos);
            app.config_.en=true;layout(app,m,830,570,L"en-external-capture-on-min",save);
            CHECK(m.find(Command::CaptureVisibility)->hint.find(L": on.")!=std::wstring::npos);
        }
        app.command(Command::CaptureVisibility,m);hidden();
        for(const auto dialog:{Dialog::Type,Dialog::Text,Dialog::ReceiveClip,Dialog::SendClip,Dialog::Control}) {
            shown();opt_in();app.dialog(dialog);CHECK(app.dialog_==dialog);hidden();
            app.dialog(Dialog::None);
        }
        shown();opt_in();
        auto old=app.snap_;
        m.press=m.focus=Command::CaptureVisibility;m.keyboard=true;
        ++app.snap_.monitor;
        // Model a queued new frame arriving before the explicit transition.
        shown();CHECK(!app.capture_scope_ok() && !app.viewer_frame());
        app.transition(old);hidden();
        CHECK(!app.presented_ && m.press==Command::None && m.focus==Command::None && !m.keyboard);
        app.command(Command::CaptureVisibility,m);hidden();
        shown();opt_in();
        old=app.snap_;app.snap_.state=State::Idle;app.transition(old);hidden();
        app.command(Command::CaptureVisibility,m);hidden();
        app.snap_=old;shown();opt_in();++app.snap_.session;app.transition(old);hidden();
        shown();opt_in();old=app.snap_;app.snap_.permissions.view=false;app.transition(old);hidden();
        if(hud_checked)CHECK(GetWindowDisplayAffinity(h.hwnd,&actual) && actual==before_hud);
        if(menu_checked)CHECK(GetWindowDisplayAffinity(app.menu_.hwnd,&actual) && actual==before_menu);
        std::puts("Capture scope: on/off, dialog, display, stale press, disconnect, session and revoke verified.");
    }
    static int capture_only(bool widgets=false) {
        // Dedicated private desktop fixture: no D3D/D2D, no live capture and no OS input.
        Engine e;Shell app(GetModuleHandleW(nullptr),e);
        app.config_.persistent=false;
        auto window=[&](HWND owner=nullptr) {
            const auto hwnd=CreateWindowExW(0,L"STATIC",L"",owner?WS_CHILD:WS_OVERLAPPEDWINDOW,
                0,0,320,240,owner,nullptr,GetModuleHandleW(nullptr),nullptr);
            CHECK(hwnd && !IsWindowVisible(hwnd));
            return hwnd;
        };
        app.main_.hwnd=window();
        app.hud_.hwnd=window();
        app.menu_.hwnd=window();
        app.overlay_=window();
        app.entry_=window(app.main_.hwnd);app.code_=window(app.main_.hwnd);app.out_code_=window(app.main_.hwnd);
        if(!app.hide_from_capture(true)) {
            CHECK(app.capture_blocked_ && !app.capture_scope_ok());
            std::fprintf(stderr,"SKIP: private desktop does not support display affinity\n");
            return 77;
        }
        for(auto hwnd:{app.hud_.hwnd,app.menu_.hwnd,app.overlay_})CHECK(SetWindowDisplayAffinity(hwnd,0x11));
        if(widgets) CHECK(app.graphics_.init()); // only software WIC targets in layout()
        external_capture(app,false,widgets);
        DWORD actual{};
        for(auto hwnd:{app.hud_.hwnd,app.menu_.hwnd,app.overlay_})
            CHECK(GetWindowDisplayAffinity(hwnd,&actual) && actual==0x11);

        // Simulate the display disappearing just as Windows must re-apply
        // exclusion. Even a queued next-generation frame may not be selected.
        app.snap_.permissions.view=true;
        app.presented_=app.snap_.frame;app.video_pixels_={0,56,320,236};snapshot_data=app.snap_;
        app.command(Command::CaptureVisibility,app.main_);CHECK(app.capture_visible_);
        const auto old=app.snap_;++app.snap_.monitor;
        auto next=std::make_shared<Frame>(*app.snap_.frame);
        next->monitor=app.snap_.monitor;app.snap_.frame=next;
        CHECK(DestroyWindow(app.main_.hwnd));
        const auto before=disconnects;
        app.transition(old);
        CHECK(app.capture_blocked_ && !app.capture_scope_ok() && !app.viewer_frame() && !app.presented_);
        CHECK(!app.capture_visible_ && !app.capture_session_ && !app.capture_monitor_ && disconnects==before+1);
        app.command(Command::CaptureVisibility,app.main_);
        CHECK(!app.capture_visible_ && !app.capture_scope_ok());
        std::printf("PASS: %u capture checks (private HWND affinity only, no screen capture).\n",unsigned(checks));
        return 0;
    }
    static void updates(Shell& app,bool save) {
        using U=update::Status;
        auto& m=app.main_;
        const auto was_en=app.config_.en;
        const auto old_theme=app.theme_;
        app.page_=Page::Settings;
        app.snap_.state=State::Idle;
        for(bool english:{false,true}) {
            app.config_.en=english;app.theme_=Theme::make(english);
            app.update_result_.status=U::None;
            layout(app,m,830,570,english?L"en-update-check":L"ja-update-check",save);
            CHECK(m.find(Command::UpdateCheck) && m.find(Command::UpdateCheck)->enabled);
            app.command(Command::UpdateCheck,m);
            CHECK(!app.update_job_.valid()); // Native test cannot reach GitHub.
            app.update_result_.status=U::Available;app.update_result_.release.label=L"1.0.7";
            layout(app,m,830,570,english?L"en-update-ready":L"ja-update-ready",save);
            const auto* setup=m.find(Command::UpdateSetup);const auto* zip=m.find(Command::UpdateZip);
            CHECK(setup && zip && setup->enabled && zip->enabled && setup->rect.r<zip->rect.l);
            CHECK(setup->rect.b<m.find(Command::Help)->rect.t);
            std::promise<update::Result> simulated;
            app.update_job_=simulated.get_future();
            app.update_fetch_=true;
            layout(app,m,830,570,L"updating",false);
            CHECK(!m.find(Command::UpdateSetup) && m.find(Command::UpdateCheck) && !m.find(Command::UpdateCheck)->enabled);
            update::Result result{};
            result.status=U::Downloaded; result.portable=true;
            simulated.set_value(result);app.poll_update();
            layout(app,m,830,570,L"downloaded",false);
            CHECK(!app.update_job_.valid() && m.find(Command::UpdateZip) && !m.find(Command::UpdateSetup));
            app.snap_.state=State::Viewing;CHECK(!app.update_idle());app.snap_.state=State::Idle;
        }
        app.update_result_={};app.update_result_.status=U::None;
        app.page_=Page::Home;app.config_.en=was_en;app.theme_=old_theme;
    }
    static void sharing_bar_shape(HWND bar) {
        for(int dpi:{96,144,192}) {
            const int width=MulDiv(294,dpi,96), height=MulDiv(56,dpi,96);
            CHECK(SetWindowPos(bar,nullptr,0,0,width,height,SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOZORDER));
            DWORD affinity{};
            const bool check_affinity=GetWindowDisplayAffinity(bar,&affinity)!=FALSE;
            CHECK(round_sharing_bar(bar,dpi));
            HRGN region=CreateRectRgn(0,0,0,0);
            CHECK(region && GetWindowRgn(bar,region)!=ERROR);
            CHECK(!PtInRegion(region,0,0) && !PtInRegion(region,width-1,0));
            CHECK(!PtInRegion(region,0,height-1) && !PtInRegion(region,width-1,height-1));
            CHECK(PtInRegion(region,width/2,0) && PtInRegion(region,width/2,height-1));
            CHECK(PtInRegion(region,width-MulDiv(61,dpi,96),height/2)); // Stop.
            CHECK(PtInRegion(region,MulDiv(25,dpi,96),height/2));       // Fold/unfold.
            CHECK(DeleteObject(region));
            if(check_affinity) {
                DWORD after{};
                CHECK(GetWindowDisplayAffinity(bar,&after) && after==affinity);
            }
        }
        CHECK(SetWindowRgn(bar,nullptr,FALSE));
    }
    static void run(bool save) {
        mapping();
        Engine e;Shell app(GetModuleHandleW(nullptr),e);
        app.config_.persistent=false; // In particular, apply_menu() otherwise writes to the user's HKCU.
        CHECK(app.init(SW_HIDE));
        CHECK(app.main_.hwnd && app.overlay_ && app.hud_.hwnd && app.menu_.hwnd);
        CHECK(!IsWindowVisible(app.overlay_) && !IsWindowVisible(app.hud_.hwnd) && !IsWindowVisible(app.menu_.hwnd));
        CHECK(!app.grants_.keyboard && !app.grants_.mouse && !app.grants_.ink && !app.grants_.clipboard);
        CHECK(app.grants_.view && !app.grants_.audio);
        app.config_.en=false;app.theme_=Theme::make(false);
        app.config_.quality=Quality{};
        auto& m=app.main_;auto& h=app.hud_;
        sharing_bar_shape(h.hwnd);
        updates(app,save);
        high_rate(app,save);
        layout(app,m,954,640,L"ja-home",save);
        // Custom Direct2D dropdowns: Monitor, Quality, Settings Theme/Size.
        app.command(Command::Monitor,m);
        CHECK(app.menu_.open && app.menu_.cmd==Command::Monitor && !app.menu_.activatable);
        layout(app,m,954,640,L"ja-home-open",save);
        app.menu_.hover=1;
        menu_layout(app,L"ja-menu-monitor",save);
        CHECK(app.menu_key(VK_DOWN,0) && app.menu_.keyboard);
        app.menu_.focus=1;
        CHECK(app.menu_key(VK_RETURN,0));
        CHECK(!app.menu_.open && app.selected_==102);
        app.selected_=101;
        app.command(Command::Quality,m);
        CHECK(app.menu_.open && app.menu_.stay_open);
        menu_layout(app,L"ja-menu-quality",save);
        app.apply_menu(203); // 1080p
        CHECK(app.config_.quality.height==1080 && app.menu_.open);
        app.apply_menu(211); // 30 FPS
        CHECK(app.config_.quality.fps==30 && app.menu_.open);
        CHECK(app.menu_key(VK_ESCAPE,0) && !app.menu_.open);
        app.config_.quality=Quality{};
        layout(app,m,830,570,L"ja-home-min",save);
        app.page_=Page::Settings;layout(app,m,830,570,L"ja-settings-min",save);
        app.command(Command::Size,m);
        CHECK(app.menu_.open && !app.menu_.stay_open);
        app.menu_.hover=3;
        menu_layout(app,L"ja-menu-size",save);
        app.close_menu();
        app.command(Command::Theme,m);
        app.menu_.hover=2;
        menu_layout(app,L"ja-menu-theme",save);
        app.close_menu();
        app.page_=Page::Help;
        layout(app,m,830,570,L"ja-help",save);
        app.page_=Page::History;app.history_={L"192.0.2.20",L"192.0.2.21"};
        layout(app,m,830,570,L"ja-history",save);
        app.page_=Page::Home;
        request_codes(app,save);
        app.preview_=true;
        app.message(m.hwnd,WM_SIZE,SIZE_MINIMIZED,0);
        CHECK(!app.preview_);
        app.page_=Page::Home;app.snap_.state=State::Listening;app.snap_.remaining_seconds=65;
        app.snap_.code=L"0042";app.snap_.wan_ready=true;app.snap_.host=true;
        layout(app,m,830,570,L"ja-listen",save);
        CHECK(m.find(Command::CopyCode)->enabled);
        internet(app,save);
        app.config_.en=false;app.theme_=Theme::make(false);
        app.snap_={};snapshot_data={};
        app.snap_.state=State::Pending;app.snap_.peer=L"LAN / P2P / DTLS";app.snap_.host=true;
        app.req_session_=app.snap_.session=72;
        app.snap_.remaining_seconds=85;app.pending_since_=GetTickCount64()-1500;
        app.hot_=true;app.session_watch_=true;
        layout(app,m,830,570,L"ja-consent",save);
        CHECK(m.find(Command::Approve) && m.find(Command::Approve)->enabled);
        snapshot_data=app.snap_;snapshot_data.remaining_seconds=0;
        app.command(Command::Approve,m);CHECK(approved==0 && !app.approval_sent_);
        layout(app,m,830,570,L"ja-approval-expired",save);
        CHECK(!m.find(Command::Approve)->enabled && m.find(Command::Deny)->enabled);
        snapshot_data.remaining_seconds=80;app.tick();
        app.hot_=false;app.command(Command::PermitKeys,m);CHECK(!app.grants_.keyboard);
        app.command(Command::PermitMouse,m);CHECK(!app.grants_.mouse);
        app.command(Command::PermitInk,m);CHECK(app.grants_.ink);
        app.session_watch_=false;app.hot_=true;
        app.command(Command::PermitKeys,m);CHECK(!app.grants_.keyboard);
        app.command(Command::PermitMouse,m);CHECK(!app.grants_.mouse);
        app.hot_=false;
        CHECK(approved==0);
        app.snap_.state=State::Sharing;app.snap_.session=73;app.snap_.monitor=88;
        app.snap_.permissions={true,true,true,true,true};app.grants_=app.snap_.permissions;
        app.overlay_ok_=true;
        layout(app,h,760,56,L"ja-bar",save);
        app.command(Command::Tool,h);
        CHECK(app.menu_.open && app.menu_.owner==h.hwnd && app.menu_.activatable);
        app.menu_.hover=2;
        menu_layout(app,L"ja-menu-tool",save);
        app.apply_menu(330); // transitions cleanly into Style popover
        CHECK(app.menu_.open && app.menu_.cmd==Command::Style && app.menu_.stay_open);
        app.menu_.hover=5;
        menu_layout(app,L"ja-menu-style",save);
        app.apply_menu(406); // Red
        CHECK(app.tool_.color==0xFF365C && app.menu_.open);
        app.menu_.focus=1; // first row swatch (col 0)
        CHECK(app.menu_key(VK_DOWN,0) && app.menu_.focus==6); // jumps down 1 row (5 cols)
        app.close_menu();
        app.command(Command::Clear,h);
        CHECK(app.menu_.open && app.menu_.entries.size()==2 && app.menu_.entries[1].enabled);
        app.close_menu();
        app.collapsed_=true;layout(app,h,294,56,L"ja-small-bar",save);app.collapsed_=false;
        app.hot_=app.session_watch_=true;
        app.config_.en=true;app.theme_=Theme::make(true);
        layout(app,m,830,570,L"en-share",save);
        app.snap_.stats.route=L"Internet / TCP relay / DTLS";
        CHECK(app.route_label(app.snap_.stats.route)==L"Internet · encrypted TCP relay");
        CHECK(app.route_label(L"Internet / P2P / DTLS")==L"Internet · direct P2P");
        CHECK(app.route_label(L"")==L"—");
        app.command(Command::Stats,m);
        layout(app,m,830,570,L"en-stats-relay",save);
        CHECK(m.find(Command::Dismiss) && m.find(Command::Stop) && m.find(Command::Stop)->enabled);
        CHECK(!m.find(Command::Approve) && !m.find(Command::PermitKeys));
        app.command(Command::Dismiss,m);CHECK(!app.stats_);
        snapshot_data=app.snap_;
        app.command(Command::PermitKeys,m);
        CHECK(!app.grants_.keyboard && app.snap_.permissions.keyboard);
        app.command(Command::Apply,m);
        CHECK(!snapshot_data.permissions.keyboard && snapshot_data.permissions.mouse);
        app.grants_=snapshot_data.permissions;app.snap_=snapshot_data;
        app.staged_={480,30,VideoMode::LowBandwidth};
        app.dialog_=Dialog::Quality;
        layout(app,m,830,570,L"en-quality-warning",save);
        app.command(Command::Cancel,m);
        CHECK(app.config_.quality.height==0 && app.dialog_==Dialog::None);
        app.switch_id_=102;app.dialog_=Dialog::Switch;
        layout(app,m,830,570,L"en-switch-display",save);
        app.confirm();
        CHECK(snapshot_data.selected_id==102 && !snapshot_data.permissions.mouse &&
             !snapshot_data.permissions.keyboard && !snapshot_data.permissions.clipboard);
        CHECK(app.switching_ && app.board_.empty());
        app.switching_=false;
        app.hot_=false;
        app.snap_.state=State::Viewing;app.snap_.monitor=88;app.snap_.host=false;
        app.snap_.permissions={true,true,true,true,true};
        auto f=std::make_shared<Frame>();
        f->session=73;f->monitor=88;f->serial=1;f->width=320;f->height=180;
        f->bgra.assign(320*180*4,0x44);app.snap_.frame=f;
        // The real window target receives a generated BGRA image, not the screen.
        CHECK(app.viewer_frame()==f.get());
        app.draining_=true;CHECK(!app.viewer_frame());app.draining_=false;
        ++app.snap_.session;CHECK(!app.viewer_frame());--app.snap_.session;
        app.paint(m.hwnd);
        CHECK(app.presented_==f && rendered_count==1);
        auto portrait=std::make_shared<Frame>();
        portrait->width=180;portrait->height=320;
        portrait->serial=2;portrait->session=73;portrait->monitor=89;
        portrait->bgra.assign(320*180*4,0x66);
        app.snap_.frame=portrait;app.paint(m.hwnd);
        CHECK(!app.presented_ && app.video_area_.w()==0);
        app.snap_.monitor=89;app.paint(m.hwnd);
        CHECK(app.presented_==portrait && app.video_area_.h()>app.video_area_.w());
        app.snap_.monitor=88;app.snap_.frame=f;app.paint(m.hwnd);
        CHECK(app.presented_==f && rendered_count==3);
        layout(app,m,830,570,L"en-viewer",save);
        app.dialog_=Dialog::Control;layout(app,m,830,570,L"en-control",save);app.dialog_=Dialog::None;
        app.video_area_={0,56,830,522};app.mode_=Mode::Draw;
        app.gesture(m.hwnd,WM_LBUTTONDOWN,{25,44});CHECK(sent.empty());
        app.gesture(m.hwnd,WM_LBUTTONDOWN,{25,64});app.gesture(m.hwnd,WM_MOUSEMOVE,{100,90});
        app.gesture(m.hwnd,WM_LBUTTONUP,{125,120});
        CHECK(sent.size()==3 && sent[0].op==InkOp::Begin && sent[1].op==InkOp::Point &&
              sent[2].op==InkOp::End && sent[0].session==73 && sent[0].monitor==88 &&
              sent[0].stroke==sent[2].stroke);
        app.gesture(m.hwnd,WM_LBUTTONDOWN,{35,64});app.cancel_stroke();
        CHECK(sent.back().op==InkOp::Cancel);
        app.mode_=Mode::Control;app.remote_keys_[65]=true;app.release_input();
        CHECK(!app.remote_keys_[65] && releases==1);
        CHECK(!app.remote_allowed()); // Noninteractive desktop, no foreground.
        control_surface(app,save);
        app.mode_=Mode::View;
        app.snap_.state=State::Sharing;app.snap_.permissions.ink=false;
        app.overlay_ok_=true;CHECK(!app.can_draw());
        app.set_mode(Mode::Draw);CHECK(app.mode_!=Mode::Draw);
        app.snap_.state=State::Idle;app.snap_.frame.reset();app.theme_=Theme::make(true);
        layout(app,m,954,640,L"en-home",save);
        app.page_=Page::Settings;layout(app,m,830,570,L"en-settings",save);
        app.command(Command::Mode,m);
        app.menu_.hover=2;
        menu_layout(app,L"en-menu-mode",save);
        app.close_menu();
        app.page_=Page::Home;layout(app,m,954,640,L"en-home-menu",save);
        app.command(Command::Monitor,m);
        app.menu_.hover=1;
        menu_layout(app,L"en-menu-monitor",save);
        app.close_menu();
        app.command(Command::Quality,m);
        menu_layout(app,L"en-menu-quality",save);
        app.close_menu();
        app.config_.theme=2;
        app.command(Command::Style,m);
        app.menu_.hover=2;
        menu_layout(app,L"en-menu-style",save);
        app.close_menu();
        app.config_.theme=0;
        app.page_=Page::Home;app.snap_.state=State::Viewing;app.snap_.permissions.ink=false;
        app.incoming_clip_=L"hello";
        app.command(Command::Clip,m);
        CHECK(app.menu_.open && app.menu_.entries.size()==4 && app.menu_.entries[2].enabled);
        menu_layout(app,L"en-menu-clip",save);
        app.incoming_clip_.clear();
        // Verify transition closes any open popup cleanly.
        sent.clear();app.emit_ink(InkOp::Undo);CHECK(sent.empty());
        const auto old=app.snap_;app.snap_.monitor++;app.transition(old);
        CHECK(!app.menu_.open);
        CHECK(!app.presented_ && app.video_area_.w()==0 && app.board_.empty());
        const bool affinity=Layer::exclude(app.overlay_);
        if(affinity) {
            // A real per-pixel alpha window with only generated annotation data.
            // This desktop is never made interactive or switched into view.
            ink::Board ink;
            ink.scope(1,2);
            const RECT area{0,0,320,180};
            InkEvent line;line.session=1;line.monitor=2;line.author=1;line.stroke=1;line.order=1;
            line.x=.1f;line.y=.1f;line.op=InkOp::Begin;
            CHECK(ink.apply(line,1));line.order=2;line.x=.8f;line.y=.75f;line.op=InkOp::End;
            CHECK(ink.apply(line,2));
            CHECK(app.layer_.show(app.overlay_,h.hwnd,area,app.graphics_,ink,false));
            CHECK((GetWindowLongPtrW(app.overlay_,GWL_EXSTYLE)&WS_EX_TRANSPARENT)!=0);
            CHECK(app.layer_.show(app.overlay_,h.hwnd,area,app.graphics_,ink,true));
            CHECK((GetWindowLongPtrW(app.overlay_,GWL_EXSTYLE)&WS_EX_TRANSPARENT)==0);
            DWORD actual{};CHECK(GetWindowDisplayAffinity(app.overlay_,&actual)!=FALSE && actual==0x11);
            ink.clear();
            CHECK(app.layer_.show(app.overlay_,h.hwnd,area,app.graphics_,ink,false));
            CHECK(!IsWindowVisible(app.overlay_));
        }
        std::printf("Private desktop: real D2D window rendered=%u, WDA readback=%s (not a capture test)\n",
           rendered_count,affinity?"yes":"not available");
        approval_and_audio(app,save);
        host_clearance(app);
        external_capture(app,save);
        // A build without a usable Internet endpoint must never silently switch
        // to legacy LAN matching. Both actions must stay blocked.
        app.snap_={};snapshot_data={};app.page_=Page::Home;app.dialog_=Dialog::None;
        app.draining_=app.switching_=false;app.notice_.clear();app.internet_code_available_=false;
        app.selected_=101;
        layout(app,m,830,570,L"en-code-unavailable",save);
        CHECK(!m.find(Command::Listen)->enabled && !m.find(Command::Join)->enabled && !app.accepting_code());
        const auto last_issued=issued,last_attempts=attempts,last_reads=code_reads;
        app.command(Command::Listen,m);
        SetWindowTextW(app.code_,L"1234");app.command(Command::Join,m);
        SendMessageW(app.code_,WM_PASTE,0,0);
        CHECK(issued==last_issued && attempts==last_attempts && code_reads==last_reads);
        CHECK(!(GetWindowLongPtrW(app.code_,GWL_STYLE)&WS_VISIBLE));
        app.dispose();CHECK(disconnects==1);
    }
};
}
int wmain(int argc,wchar_t** argv) {
    const auto name=std::wstring(L"SherScreenProUiFixture-")+std::to_wstring(GetCurrentProcessId());
    auto desk=CreateDesktopW(name.c_str(),nullptr,nullptr,0,DESKTOP_CREATEWINDOW|DESKTOP_CREATEMENU|
        DESKTOP_READOBJECTS|DESKTOP_WRITEOBJECTS|DESKTOP_ENUMERATE,nullptr);
    if(!desk || !SetThreadDesktop(desk)) {
        std::fprintf(stderr,"SKIP: No private desktop available\n");return 77;
    }
    if(argc==2 && std::wstring_view(argv[1])==L"--capture-only")return sher::ui::NativeUiTests::capture_only();
    CHECK(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)));
    if(argc==2 && std::wstring_view(argv[1])==L"--capture-layout") {
        const auto result=sher::ui::NativeUiTests::capture_only(true);
        CoUninitialize();return result;
    }
    sher::ui::NativeUiTests::run(argc==2 && std::wstring_view(argv[1])==L"--art");
    CoUninitialize();
    std::printf("PASS: %d native UI checks\n",checks);
    return 0;
}
