#include "app/internal.h"
#include "annotation/flow.h"
#include "signaling/broker.h"
#include "signaling/wan_code.h"
#include <dwmapi.h>
#include <mmsystem.h>
#include <winrt/base.h>
#pragma comment(lib, "winmm.lib")
namespace sher {
using namespace std::chrono_literals;
Engine::Impl::Impl(bool test):fixture(test),previewWake(CreateEventW(nullptr,FALSE,FALSE,nullptr)) {
    manager=std::jthread([this](std::stop_token s){main(s);});
    if(!fixture){
        preview=std::jthread([this](std::stop_token s){previews(s);});
    }
}
Engine::Impl::~Impl(){
    manager.request_stop();preview.request_stop();
    cancel();wake_preview();wake.notify_all();
    if(manager.joinable())manager.join();
    if(preview.joinable())preview.join();
    if(previewWake){CloseHandle(previewWake);previewWake=nullptr;}
}
void Engine::Impl::clear_session(State next,std::wstring message){
    previewId=0;++previewGen;wake_preview();wake.notify_all();
    if(!state.code.empty())SecureZeroMemory(state.code.data(),state.code.size()*sizeof(wchar_t));
    state={};state.state=next;state.message=std::move(message);
    commands.clear();ink.clear();clips.clear();metrics.reset();expires=0;
}
void Engine::Impl::start(Begin b) {
    std::lock_guard g(lock);
    if(launch||!(state.state==State::Idle||state.state==State::Error))return;
    if(!b.host){
        while(!b.code.empty()&&(b.code.front()==L' '||b.code.front()==L'\t'||b.code.front()==L'\r'||b.code.front()==L'\n'))
            b.code.erase(b.code.begin());
        while(!b.code.empty()&&(b.code.back()==L' '||b.code.back()==L'\t'||b.code.back()==L'\r'||b.code.back()==L'\n'))
            b.code.pop_back();
        for(wchar_t& ch:b.code){if(ch>=L'０'&&ch<=L'９')ch=static_cast<wchar_t>(L'0'+(ch-L'０'));}
        if(!net::valid_connect_code(b.code)){
            clear_session(State::Error,L"4桁のコードを入力するか、招待テキストを貼り付けてください。 / Enter a 4-digit code or paste the invite text.");return;
        }
        auto t=millis();
        while(!searches.empty()&&t-searches.front()>=30000)searches.pop_front();
        if(searches.size()>=5){clear_session(State::Error,L"試行回数の上限です。30秒後にもう一度お試しください。 / Too many attempts. Try again in 30 seconds.");return;}
        searches.push_back(t);
    }
    previewId=0;++previewGen;++gate;
    clear_session(State::Connecting);
    state.host=b.host;state.phase=ConnectPhase::Signaling;
    connection=std::stop_source{};
    launch=std::move(b);
    wake.notify_all();
}
void Engine::Impl::cancel(){
    ++gate;previewId=0;++previewGen;wake_preview();
    std::lock_guard g(lock);
    connection.request_stop();
    if(launch){launch.reset();clear_session(State::Idle);}
    commands.clear();ink.clear();clips.clear();state.frame.reset();
    if(!state.code.empty()){SecureZeroMemory(state.code.data(),state.code.size()*2);state.code.clear();}
    state.permissions={};state.comparison.clear();state.matched=false;
    if(state.state==State::Error)clear_session(State::Idle);
    if(peer)peer->notify();wake.notify_all();
}
void Engine::Impl::post(CommandData data,bool invalidate){
    std::lock_guard g(lock);
    if(connection.stop_requested()||(!peer))return;
    if(state.state!=State::Pending&&state.state!=State::Sharing&&state.state!=State::Viewing)return;
    // Before the queue limit, replace only an adjacent, unsent sample of
    // this very stroke. Never cross a grant, action, End, Cancel or clear.
    if(!invalidate && !commands.empty() && commands.back().gate==gate.load()) {
        auto* next=std::get_if<InkEvent>(&data);
        auto* prior=std::get_if<InkEvent>(&commands.back().data);
        if(next && prior && ink::coalescible(*prior,*next)) {
            *prior=std::move(*next);
            commands.back().arrival=micros();
            peer->notify();return;
        }
    }
    if(commands.size()>=512){++gate;connection.request_stop();peer->notify();return;}
    if(invalidate)++gate;
    Command cmd{state.session,state.monitor,gate.load(),micros(),std::move(data)};
    auto movement=[](const Command& c){auto p=std::get_if<InputEvent>(&c.data);return p&&p->op==InputOp::Move;};
    if(movement(cmd)&&!commands.empty()&&movement(commands.back()))commands.back()=std::move(cmd);
    else commands.push_back(std::move(cmd));peer->notify();
}
void Engine::Impl::publish_ink(InkEvent e){
    std::lock_guard g(lock);demand(ink.size()<1024,"ink backpressure");ink.emplace_back(std::move(e));
}
std::vector<Monitor> Engine::Impl::monitors()const{
    if(fixture)return {{fixtureId,L"Generated 2560×1440",{0,0,2560,1440},true},
                       {fixtureId+1,L"Generated portrait",{-1080,0,0,1920},false}};
    return media::monitors();
}
Monitor Engine::Impl::find(uint64_t id)const{
    for(auto& m:monitors())if(m.id==id)return m;
    throw std::runtime_error("display not found");
}
bool Engine::Impl::hud_alive()const {
    if(fixture)return true;
    const auto h=hud.load();DWORD pid{};
    if(!h||!IsWindow(h)||!GetWindowThreadProcessId(h,&pid)||pid!=GetCurrentProcessId()||!IsWindowVisible(h)||IsIconic(h))return false;
    RECT r{};if(!GetWindowRect(h,&r)||r.right-r.left<100||r.bottom-r.top<20)return false;
    DWORD cloaked{};
    return (GetWindowLongPtrW(h,GWL_EXSTYLE)&WS_EX_TOPMOST)&&
        SUCCEEDED(DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloaked,sizeof(cloaked)))&&!cloaked;
}
bool Engine::Impl::overlay_safe()const {
    if(fixture)return true;
    DWORD value{},pid{};auto w=overlay.load();
    return w&&GetWindowThreadProcessId(w,&pid)&&pid==GetCurrentProcessId()&&GetWindowDisplayAffinity(w,&value)&&value==0x11;
}
void Engine::Impl::main(std::stop_token stop){
    while(!stop.stop_requested()){
        Begin b;std::stop_token token;
        {
            std::unique_lock g(lock);wake.wait(g,[&]{return stop.stop_requested()||launch;});
            if(stop.stop_requested())break;
            b=std::move(*launch);launch.reset();token=connection.get_token();
        }
        std::wstring failure;
        bool directUnavailable=false;
        const bool directOnlyRequest=b.internet&&!b.quick_tunnel&&(b.host||net::valid_invitation(b.code));
        try{Apartment a;serve(b,token);}
        catch(const std::exception& e){
            if(!token.stop_requested()) {
                std::string_view text=e.what();
                directUnavailable=directOnlyRequest&&(text=="ICE direct connection failed"||text=="ICE public route unavailable");
                if(text.find("duplicate")!=text.npos)failure=L"コードが重複しました。新しいコードを発行してください。 / This code is already in use. Create a new code.";
                else if(text=="broker missing")failure=L"コードが無効か接続準備中です。共有側に再発行を依頼してください。 / Code unavailable or in use. Ask the host for a new code.";
                else if(text=="broker expired")failure=L"コードの有効期限が切れました。新しいコードで接続してください。 / This code has expired. Connect with a new code.";
                else if(text=="broker throttled"||text.find("rate limited")!=text.npos)failure=L"試行回数の上限です。少し待ってからもう一度お試しください。 / Too many attempts. Wait a moment and try again.";
                else if(text=="broker disabled")failure=L"インターネット用の4桁サーバーは未設定です。招待テキストを使ってください。 / Internet codes are not configured. Use invite text.";
                else if(text=="broker offline"||text.find("Rendezvous unavailable")!=text.npos)failure=L"サーバーに接続できません。インターネット接続を確認してください。 / Cannot reach the server. Check your internet connection.";
                else if(text.starts_with("broker "))failure=L"接続情報を確認できません。両方のPCを最新版に更新してください。 / Cannot verify connection details. Update the app on both PCs.";
                else if(text.find("quick tunnel busy")!=text.npos)failure=L"Cloudflareの利用回数の上限です。数分後に招待テキストを作り直してください。 / Cloudflare rate limit reached. Create new invite text in a few minutes.";
                else if(text.find("quick tunnel")!=text.npos)failure=L"招待用の一時トンネルを開けません。インターネット接続を確認してください。 / Cannot open a temporary tunnel. Check your internet connection.";
                else if(text.find("code not found")!=text.npos)failure=L"コードが見つからないか期限切れです。新しいコードで接続してください。 / Code not found or expired. Connect with a new code.";
                else if(text.find("locator")!=text.npos)failure=L"同じネットワークに相手が見つかりません。別の場所なら「インターネット」を選んでください。 / No local peer found. For other networks, select Internet on both PCs.";
                else if(text.find("port unavailable")!=text.npos)failure=L"別の共有が待機中の場合は、そちらを停止してからお試しください。 / Local port in use. Stop any other pending shares and try again.";
                else if(text=="comparison protocol mismatch")failure=L"相手を確認できません。両方のPCで同じバージョン（0.6.3以降）をお使いください。 / Cannot verify the peer. Use the same version on both PCs (0.6.3 or later).";
                else if(text.find("comparison")!=text.npos)failure=L"確認が完了しませんでした。通話などで全組を照合し、違う場合や不明な場合は中止してください。 / Verification failed. Compare every group by voice. Cancel if different or unsure.";
                else if(text=="approval expired")failure=L"共有側の承認が時間内に完了しませんでした。 / The host did not approve sharing in time.";
                else if(text=="session time limit")failure=L"共有時間の上限に達しました。 / Sharing time limit reached.";
                else if(text=="connection interrupted")failure=L"通信が途切れました。新しいコードか招待テキストで接続してください。 / Connection interrupted. Reconnect with a new code or new invite text.";
                else if(text.find("expired")!=text.npos)failure=L"有効期限が切れました。新しいコードか招待テキストで接続してください。 / Invitation expired. Use a new code or new invite text.";
                else if(text=="120 fps video processing failed")failure=L"120 FPSで映像を処理できません。1080pで120 FPS、または60 FPSをお試しください。 / 120 FPS video failed. Try 1080p at 120 FPS, or reduce the frame rate to 60 FPS.";
                else if(text.find("video")!=text.npos||text.find("capture")!=text.npos)failure=L"映像処理が停止しました。画質設定を確認してから再接続してください。 / Video processing stopped. Check your video settings and reconnect.";
                else if(text.find("HUD")!=text.npos)failure=L"共有バーを表示できません。 / The sharing bar is unavailable.";
                else if(text.find("relay")!=text.npos)failure=L"中継に接続できません。両方のPCを最新版に更新し、招待テキストを作り直してください。 / Relay failed. Update both PCs and create new invite text.";
                else if(text=="ICE direct route lost")failure=L"直接接続が切れました。新しいコードか招待テキストで接続してください。 / Direct connection lost. Reconnect with a new code or new invite text.";
                else if(directUnavailable)failure=L"直接接続できません。共有側で「コードでつながらないとき」を開いてください。 / Direct connection failed. Ask the host to open “Code not working?”";
                else if(text.find("ICE")!=text.npos)failure=L"接続を確立できません。両方のPCのネットワーク接続を確認してください。 / Connection failed. Check the network connection on both PCs.";
                else if(text.find("private")!=text.npos)failure=L"両方のPCが同じプライベートネットワークに接続されているか確認してください。 / Check that both PCs are on the same private network.";
                else failure=L"接続できないか、接続が終了しました。 / Connection unavailable or closed.";
                if(fixture)failure.assign(text.begin(),text.end());
            }
        }catch(...){if(!token.stop_requested())failure=L"セッションが終了しました。 / Session ended.";}
        std::shared_ptr<net::Peer> old;
        {
            std::lock_guard g(lock);++gate;old=std::move(peer);
            if(token.stop_requested())failure.clear();
            const auto next=failure.empty()?State::Idle:State::Error;clear_session(next,std::move(failure));
            state.direct_unavailable=next==State::Error&&directUnavailable;
        }
        old.reset();
    }
}
void Engine::Impl::set_preview(uint64_t id){
    std::lock_guard g(lock);
    if(fixture||state.state==State::Sharing||state.state==State::Viewing)return;
    if(id&&state.state!=State::Idle&&state.state!=State::Pending&&state.state!=State::Error)return;
    previewId=id;++previewGen;wake_preview();
    state.selected_id=id;state.frame.reset();if(id)state.message.clear();wake.notify_all();
}
void Engine::Impl::previews(std::stop_token stop){
    try{
        Apartment a;
        while(!stop.stop_requested()){
            uint64_t id{},generation{};
            {
                std::unique_lock l(lock);wake.wait(l,[&]{return stop.stop_requested()||previewId!=0;});
                if(stop.stop_requested())break;
                id=previewId;generation=previewGen;previewRunning=true;
            }
            struct Finished{Impl& app;~Finished(){std::lock_guard g(app.lock);app.previewRunning=false;app.wake.notify_all();}} finish{*this};
            struct TimerRes{
                bool on{};
                TimerRes() noexcept {on=(timeBeginPeriod(1)==TIMERR_NOERROR);}
                ~TimerRes(){if(on)timeEndPeriod(1);}
            } timerRes;
            auto valid=[&](){return !stop.stop_requested()&&previewId==id&&previewGen==generation;};
            try{
                media::Runtime mf;
                const auto m=find(id);
                media::Device dev(reinterpret_cast<HMONITOR>(id));
                if(!valid()) continue;
                media::Capture source(dev,m);
                media::Dims original{UINT(m.bounds.right-m.bounds.left),UINT(m.bounds.bottom-m.bounds.top)};
                auto size=media::scale_to(original,540);
                media::Converter cv(dev);
                auto target=dev.surface(size,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_RENDER_TARGET);
                media::Device::Readback readback;
                std::array<std::shared_ptr<Frame>,4> pool;
                uint64_t serial{};
                constexpr uint64_t interval=1000000ull/60ull;
                uint64_t next=micros();
                while(valid()){
                    const auto t=micros();
                    if(t>=next){
                        if(auto* src=source.next()){
                            if(!valid()){source.release();break;}
                            cv.convert(src,0,target.Get(),{},source.rotation());
                            source.release();
                            std::shared_ptr<Frame> f;
                            for(auto& entry:pool){
                                if(!entry)entry=std::make_shared<Frame>();
                                if(entry.use_count()==1){f=entry;break;}
                            }
                            if(!f)f=std::make_shared<Frame>();
                            f->width=size.w;f->height=size.h;f->monitor=id;f->serial=++serial;
                            f->bgra.resize(size_t(size.w)*size.h*4);
                            readback.copy(dev,target.Get(),0,f->bgra,size);
                            bool updated=false;
                            {std::lock_guard g(lock);if(valid()){state.frame=std::move(f);updated=true;}}
                            if(updated)notify_frame();
                            next=(t>next+interval*2)?(t+interval):(next+interval);
                            continue;
                        }
                    }
                    HANDLE handles[2]{};DWORD count=0;
                    if(previewWake)handles[count++]=previewWake;
                    const auto nowUs=micros();
                    const bool waitPace=nowUs<next;
                    if(!waitPace){
                        if(HANDLE capEv=source.event())handles[count++]=capEv;
                    }
                    const DWORD waitMs=waitPace
                        ? std::max<DWORD>(1u,static_cast<DWORD>((next-nowUs+500)/1000))
                        : 16u;
                    if(count)WaitForMultipleObjects(count,handles,FALSE,waitMs);
                    else Sleep(waitMs);
                }
            }catch(...){
                std::lock_guard g(lock);if(valid()){state.message=L"プレビューを表示できません。 / Preview unavailable.";previewId=0;state.frame.reset();}
            }
        }
    }catch(...){}
}
void Engine::Impl::connection_phase(ConnectPhase phase,std::stop_token stop){
    std::lock_guard g(lock);
    if(stop.stop_requested()||connection.stop_requested())return;
    if(state.state==State::Listening&&(phase==ConnectPhase::Direct||phase==ConnectPhase::Relay)){
        if(!state.code.empty())SecureZeroMemory(state.code.data(),state.code.size()*sizeof(wchar_t));
        state.code.clear();state.state=State::Connecting;expires=0;
    }
    if(state.state==State::Connecting||state.state==State::Listening)state.phase=phase;
}
bool Engine::Impl::match(const std::wstring& shown,const std::wstring& remote,std::stop_token stop){
    std::lock_guard g(lock);
    if(stop.stop_requested()||connection.stop_requested())return false;
    if(shown.empty()){
        if(state.state!=State::Verifying||!state.matched||state.comparison.empty()||
           state.peer!=remote||millis()>=expires)return false;
        state.comparison.clear();state.matched=false;state.state=State::Connecting;expires=0;
        return true;
    }
    if(state.state==State::Listening||state.state==State::Connecting){
        if(!state.code.empty())SecureZeroMemory(state.code.data(),state.code.size()*sizeof(wchar_t));
        state.code.clear();state.state=State::Verifying;state.matched=false;
        state.comparison=shown;state.peer=remote;state.phase=ConnectPhase::Authenticating;expires=millis()+90000;
    }
    return state.state==State::Verifying&&state.comparison==shown&&
           state.peer==remote&&state.matched&&millis()<expires;
}
void Engine::Impl::notify_frame() noexcept {
    const auto h=frame_sink.load(std::memory_order_acquire);
    const auto m=frame_msg.load(std::memory_order_relaxed);
    if(h&&m&&!frame_pending.exchange(true,std::memory_order_acq_rel))(void)PostMessageW(h,m,0,0);
}
Engine::Engine():p_(std::make_unique<Impl>(false)){}
Engine::Engine(FixtureTag):p_(std::make_unique<Impl>(true)){}
Engine::~Engine()=default;
void Engine::set_hud(HWND h,bool registered){p_->hud=h;p_->hotkey=registered;}
void Engine::set_overlay(HWND h){p_->overlay=h;}
void Engine::set_frame_sink(HWND h,UINT msg){p_->frame_msg.store(msg,std::memory_order_relaxed);p_->frame_sink.store(h,std::memory_order_release);p_->frame_pending.store(false,std::memory_order_relaxed);}
std::vector<Monitor> Engine::monitors()const{return p_->monitors();}
bool Engine::internet_code_available() const {
    if(p_->fixture)return false;
    wan_code::Origin origin;
    return net::broker::status()==net::broker::Status::Active || wan_code::configured_origin(origin);
}
Snapshot Engine::snapshot()const{
    Snapshot out;std::shared_ptr<RuntimeMetrics> metrics;
    p_->frame_pending.store(false,std::memory_order_relaxed);
    {
        std::lock_guard l(p_->lock);out=p_->state;out.hotkey=p_->hotkey;metrics=p_->metrics;
        if(p_->expires){const auto t=millis();out.remaining_seconds=p_->expires>t?int((p_->expires-t+999)/1000):0;}
    }
    if(metrics){std::lock_guard g(metrics->lock);out.stats=metrics->values;}
    return out;
}
void Engine::preview(uint64_t selected){p_->set_preview(selected);}
void Engine::listen(bool internet,bool quick_tunnel){p_->start({true,{},internet,quick_tunnel});}
void Engine::connect(std::wstring code,bool internet){p_->start({false,std::move(code),internet,false});}
void Engine::confirm_match(const std::wstring& shown){
    std::lock_guard g(p_->lock);
    auto& s=p_->state;
    if(!p_->connection.stop_requested()&&s.state==State::Verifying&&(shown.size()==19||shown.size()==39)&&
       s.comparison==shown&&millis()<p_->expires)s.matched=true;
}
void Engine::approve(uint64_t id,Permissions rights,Quality quality){if(!rights.view){disconnect();return;}p_->post(Grant{id,rights,quality},true);}
void Engine::deny(){disconnect();}
void Engine::switch_monitor(uint64_t id){p_->post(Switch{id},true);}
void Engine::set_permissions(Permissions rights){if(!rights.view){disconnect();return;}p_->post(rights,true);}
void Engine::set_quality(Quality q){p_->post(q);}
void Engine::disconnect(){p_->cancel();}
void Engine::send_ink(InkEvent e){if(wire::valid(e))p_->post(std::move(e));}
std::vector<InkEvent> Engine::drain_ink(){std::lock_guard g(p_->lock);return std::exchange(p_->ink,{});}
void Engine::send_input(InputEvent e){if(wire::valid(e))p_->post(std::move(e));}
void Engine::send_clipboard(std::wstring s){if(!s.empty()&&wire::valid_text(s,8192))p_->post(Clipboard{std::move(s)});}
std::vector<std::wstring> Engine::drain_clipboard(){std::lock_guard g(p_->lock);return std::exchange(p_->clips,{});}
void Engine::rendered(double ms){
    std::shared_ptr<RuntimeMetrics> metrics;{std::lock_guard g(p_->lock);metrics=p_->metrics;}
    if(metrics&&std::isfinite(ms))metrics->rendered(ms);
}
}
