#include "ui/shell.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <windowsx.h>
#include <cwchar>
#include <limits>
#include <utility>

namespace sher::ui {
namespace {
constexpr int escape_id=0x5348;
constexpr UINT_PTR timer_id=0x5349;
constexpr wchar_t config_key[]=L"Software\\SherScreenPro\\UI";
constexpr wchar_t main_class[]=L"SherScreenPro.Window";
constexpr wchar_t hud_class[]=L"SherScreenPro.SharingBar";
constexpr wchar_t layer_class[]=L"SherScreenPro.Ink";
constexpr wchar_t menu_class[]=L"SherScreenPro.Menu";
constexpr DWORD affinity_exclude=0x11;
DWORD read_dword(const wchar_t* path,const wchar_t* name,DWORD fallback) {
    DWORD value{},bytes=sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER,path,name,RRF_RT_REG_DWORD,nullptr,&value,&bytes)==ERROR_SUCCESS
        ? value : fallback;
}
bool changed_grants(Permissions a, Permissions b) {
    return a.view!=b.view || a.ink!=b.ink || a.mouse!=b.mouse ||
           a.keyboard!=b.keyboard || a.clipboard!=b.clipboard;
}
bool equal_quality(Quality a,Quality b) {
    return a.fps==b.fps && a.height==b.height && a.mode==b.mode;
}
bool in_rect(const RECT& r,const RECT& b) noexcept {
    return r.left>=b.left && r.top>=b.top && r.right<=b.right && r.bottom<=b.bottom;
}
}  // namespace

void Config::load() {
    if(!persistent)return;
    theme=static_cast<int>(std::min(2ul,read_dword(config_key,L"Theme",0)));
    en=read_dword(config_key,L"English",0)!=0;
    const auto h=read_dword(config_key,L"Height",0);
    quality.height=(h==480 || h==720 || h==1080 || h==1440)?static_cast<int>(h):0;
    quality.fps=checked_fps(read_dword(config_key,L"FPS",Quality{}.fps));
    quality.mode=static_cast<VideoMode>(std::min(3ul,read_dword(config_key,L"Mode",0)));
    wchar_t buf[1024]{};
    DWORD bytes=sizeof(buf);
    if(RegGetValueW(HKEY_CURRENT_USER,config_key,L"TurnUrl",RRF_RT_REG_SZ,nullptr,buf,&bytes)==ERROR_SUCCESS &&
       bytes>=sizeof(wchar_t)) {
        buf[std::size(buf)-1]=L'\0';
        turn_url=buf;
    }else turn_url.clear();
}
bool Config::save_turn(std::wstring_view raw) {
    if(!persistent)return false;
    while(!raw.empty() && (raw.front()==L' ' || raw.front()==L'\t' || raw.front()==L'\r' || raw.front()==L'\n'))
        raw.remove_prefix(1);
    while(!raw.empty() && (raw.back()==L' ' || raw.back()==L'\t' || raw.back()==L'\r' || raw.back()==L'\n'))
        raw.remove_suffix(1);
    if(raw.size()>960)return false;
    std::wstring cleaned;
    if(!raw.empty()) {
        std::wstring_view rest=raw;
        unsigned count=0;
        while(!rest.empty()) {
            const auto sep=rest.find_first_of(L";\r\n");
            auto item=rest.substr(0,sep);
            while(!item.empty() && (item.front()==L' ' || item.front()==L'\t')) item.remove_prefix(1);
            while(!item.empty() && (item.back()==L' ' || item.back()==L'\t')) item.remove_suffix(1);
            if(!item.empty()) {
                if(++count>4 || item.size()<9 || item.size()>512)return false;
                for(wchar_t ch:item) if(ch<=32 || ch>=127 || ch==L'\\' || ch==L'#')return false;
                const bool ok_turn=item.size()>=5 && _wcsnicmp(item.data(),L"turn:",5)==0;
                const bool ok_turns=item.size()>=6 && _wcsnicmp(item.data(),L"turns:",6)==0;
                if(!ok_turn && !ok_turns)return false;
                if(!cleaned.empty()) cleaned+=L';';
                cleaned.append(item);
            }
            if(sep==rest.npos)break;
            rest.remove_prefix(sep+1);
        }
        if(cleaned.empty())return false;
    }
    HKEY k{};
    if(RegCreateKeyExW(HKEY_CURRENT_USER,config_key,0,nullptr,0,KEY_SET_VALUE,nullptr,&k,nullptr)!=ERROR_SUCCESS)
        return false;
    bool ok=false;
    if(cleaned.empty()) {
        const auto rc=RegDeleteValueW(k,L"TurnUrl");
        ok=(rc==ERROR_SUCCESS || rc==ERROR_FILE_NOT_FOUND);
    }else {
        const DWORD bytes=static_cast<DWORD>((cleaned.size()+1)*sizeof(wchar_t));
        ok=RegSetValueExW(k,L"TurnUrl",0,REG_SZ,reinterpret_cast<const BYTE*>(cleaned.c_str()),bytes)==ERROR_SUCCESS;
    }
    RegCloseKey(k);
    if(ok) turn_url=std::move(cleaned);
    return ok;
}
void Config::save() const {
    if(!persistent)return;
    HKEY k{};
    if(RegCreateKeyExW(HKEY_CURRENT_USER,config_key,0,nullptr,0,KEY_SET_VALUE,nullptr,&k,nullptr)
        !=ERROR_SUCCESS) return;
    auto write=[&](const wchar_t* name,DWORD v) {
        RegSetValueExW(k,name,0,REG_DWORD,reinterpret_cast<const BYTE*>(&v),sizeof(v));
    };
    write(L"Theme",static_cast<DWORD>(theme)); write(L"English",en?1u:0u);
    write(L"Height",static_cast<DWORD>(quality.height));
    const auto rate=checked_fps(static_cast<DWORD>(quality.fps));
    write(L"FPS",static_cast<DWORD>(rate));
    write(L"Mode",static_cast<DWORD>(quality.mode));
    RegCloseKey(k);
}
bool Config::dark() const noexcept {
    return theme==2 || (persistent && !theme && read_dword(
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",1)==0);
}
std::wstring input_text(HWND h) {
    const int n=GetWindowTextLengthW(h);
    if(n<1 || n>8192) return {};
    std::wstring s(static_cast<size_t>(n)+1,L'\0');
    const int out=GetWindowTextW(h,s.data(),n+1);
    s.resize(static_cast<size_t>(std::max(0,out)));return s;
}
std::wstring short_peer(std::wstring_view s) {
    std::wstring out;
    for(const auto ch:s) {
        if(ch==L'#' || ch==L'?' || out.size()>=96)break;
        if(ch>=32 && ch!=127 && !(ch>=0x202A && ch<=0x202E) &&
           !(ch>=0x2066 && ch<=0x2069) && ch!=0x200E && ch!=0x200F) out+=ch;
    }
    return out;
}
bool copy_text(HWND h,std::wstring_view text) {
    if(text.empty() || text.size()>8192 || text.find(L'\0')!=text.npos) return false;
    auto mem=GlobalAlloc(GMEM_MOVEABLE,(text.size()+1)*sizeof(wchar_t));
    if(!mem)return false;
    auto* p=static_cast<wchar_t*>(GlobalLock(mem));
    if(!p) {GlobalFree(mem);return false;}
    std::copy(text.begin(),text.end(),p);p[text.size()]=0;GlobalUnlock(mem);
    // An invitation is a bearer secret. Fail closed rather than adding it to
    // Windows clipboard history or uploading it to the user's other devices.
    const UINT privacy=RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    HGLOBAL marker=privacy?GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT,sizeof(DWORD)):nullptr;
    bool copied=false;
    if(marker && OpenClipboard(h)) {
        if(EmptyClipboard() && SetClipboardData(privacy,marker)) {
            marker=nullptr;
            copied=SetClipboardData(CF_UNICODETEXT,mem)!=nullptr;
        }
        CloseClipboard();
    }
    if(marker) GlobalFree(marker);
    if(!copied) GlobalFree(mem);
    return copied;
}
std::wstring paste_text(HWND h) {
    std::wstring s;
    if(!OpenClipboard(h)) return s;
    if(auto data=GetClipboardData(CF_UNICODETEXT)) {
        const size_t maxlen=std::min<size_t>(GlobalSize(data)/sizeof(wchar_t),8193);
        if(auto p=static_cast<const wchar_t*>(GlobalLock(data))) {
            const auto n=wcsnlen_s(p,maxlen);
            if(n>0 && n<maxlen) s.assign(p,n);
            GlobalUnlock(data);
        }
    }
    CloseClipboard();return s;
}

void Surface::measure(float minw,float minh) {
    RECT r{};GetClientRect(hwnd,&r);
    const float dpi=static_cast<float>(GetDpiForWindow(hwnd))/96.f;
    const float width=px(r.right),height=px(r.bottom);
    scale=std::max(.35f,std::min({dpi,width/minw,height/minh}));
    w=width/scale;h=height/scale;
}
const Action* Surface::find(Point p) const {
    for(auto a=actions.rbegin();a!=actions.rend();++a) if(a->rect.contains(p))return &*a;
    return nullptr;
}
const Action* Surface::find(Command cmd) const {
    for(const auto& a:actions)if(a.cmd==cmd)return &a;
    return nullptr;
}
Point Surface::pos(LPARAM l) const noexcept {
    return {static_cast<float>(GET_X_LPARAM(l))/scale,static_cast<float>(GET_Y_LPARAM(l))/scale};
}
void Surface::invalidate() const {if(hwnd && IsWindowVisible(hwnd)) InvalidateRect(hwnd,nullptr,FALSE);}

bool Shell::init(int show) {
    config_.load();
    internet_code_available_=engine_.internet_code_available();
    if(!graphics_.init()) return false;
    INITCOMMONCONTROLSEX cc{sizeof(cc),ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&cc);
    const auto icon=LoadIconW(instance_,MAKEINTRESOURCEW(101));
    for(const auto name:{main_class,hud_class,layer_class,menu_class}) {
        WNDCLASSEXW wc{};
        wc.cbSize=sizeof(wc);wc.hInstance=instance_;wc.lpfnWndProc=window;
        wc.lpszClassName=name;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        wc.hIcon=icon?icon:LoadIconW(nullptr,IDI_APPLICATION);
        wc.hIconSm=wc.hIcon;
        if(name==menu_class)wc.style=CS_DROPSHADOW;
        if(!RegisterClassExW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
    }
    const auto dpi=GetDpiForSystem();
    RECT work{};SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    const int ww=std::min<int>(work.right-work.left,MulDiv(970,static_cast<int>(dpi),96));
    const int wh=std::min<int>(work.bottom-work.top,MulDiv(680,static_cast<int>(dpi),96));
    main_.hwnd=CreateWindowExW(0,main_class,L"SherScreen Pro",WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
        (work.left+work.right-ww)/2,(work.top+work.bottom-wh)/2,ww,wh,nullptr,nullptr,instance_,this);
    if(!main_.hwnd) return false;
    const DWORD top_style=WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE;
    hud_.hwnd=CreateWindowExW(top_style,hud_class,L"SherScreen Pro • Sharing",WS_POPUP,
        0,0,600,54,nullptr,nullptr,instance_,this);
    overlay_=CreateWindowExW(top_style|WS_EX_LAYERED|WS_EX_TRANSPARENT,layer_class,
        L"SherScreen Pro • Ink",WS_POPUP,0,0,1,1,nullptr,nullptr,instance_,this);
    menu_.hwnd=CreateWindowExW(top_style,menu_class,L"SherScreen Pro • Menu",WS_POPUP,
        0,0,1,1,nullptr,nullptr,instance_,this);
    if(!hud_.hwnd || !overlay_ || !menu_.hwnd)return false;
    {
        const DWORD round_pref=2u; // DWMWCP_ROUND (Windows 11)
        menu_.dwm_round=SUCCEEDED(DwmSetWindowAttribute(menu_.hwnd,33,&round_pref,sizeof(round_pref)));
        if(menu_.dwm_round) {
            const COLORREF no_border=0xFFFFFFFEu; // DWMWA_COLOR_NONE
            DwmSetWindowAttribute(menu_.hwnd,34,&no_border,sizeof(no_border));
        }
        menu_.excluded=SetWindowDisplayAffinity(menu_.hwnd,affinity_exclude)!=FALSE;
    }
    auto add_edit=[&](int id,int limit,bool readonly,const wchar_t* name) {
        HWND h=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_TABSTOP|ES_AUTOHSCROLL|ES_NOHIDESEL|
            (readonly?ES_READONLY:0)|(id<=102?ES_CENTER:0),0,0,100,28,main_.hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),instance_,nullptr);
        if(h) {
            SendMessageW(h,EM_SETLIMITTEXT,static_cast<WPARAM>(limit),0);
            SendMessageW(h,EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(name));
            SetWindowSubclass(h,edit,1,reinterpret_cast<DWORD_PTR>(this));
        }
        return h;
    };
    code_=add_edit(101,200,false,L"0000"); // never silently truncate a long paste to four digits
    out_code_=add_edit(102,144,true,L"");
    entry_=add_edit(104,512,false,L"");
    if(!code_ || !out_code_ || !entry_)return false;
    if(!hide_from_capture(true))return false;
    engine_.set_frame_sink(main_.hwnd,WM_APP+1);
    appearance();refresh_monitors();
    main_.measure(830,570);
    snap_=engine_.snapshot();
    tick();
    ShowWindow(main_.hwnd,show); UpdateWindow(main_.hwnd);
    return true;
}
int Shell::run(int show) {
    const auto protection_error=[&] {
        dispose();
        MessageBoxW(nullptr,tr(L"画面共有の保護を確認できないため、ウィンドウを閉じました。外部アプリでの共有を停止してください。",
                                L"Window closed: capture protection could not be verified. Stop sharing in the other app.").data(),
                    L"SherScreen Pro",MB_OK|MB_ICONERROR);
        return 4;
    };
    if(!init(show))return capture_blocked_?protection_error():2;
    MSG msg{};
    unsigned input_budget=0;
    for(;;) {
        // Posted decode notifications normally outrank queued hardware input.
        // Give a bounded turn to mouse/key messages after each video wake.
        // The next general GetMessage still handles close, paint and timers.
        const bool interactive=input_budget && viewer() && mode_==Mode::Control &&
            dialog_==Dialog::None && !menu_.open;
        const bool priority=interactive && PeekMessageW(&msg,nullptr,0,0,PM_REMOVE|PM_QS_INPUT);
        const int result=priority?(msg.message==WM_QUIT?0:1):GetMessageW(&msg,nullptr,0,0);
        if(result<0) return 3;
        if(!result) return static_cast<int>(msg.wParam);
        if(priority)--input_budget;
        else input_budget=(msg.hwnd==main_.hwnd && msg.message==WM_APP+1)?8u:0u;
        TranslateMessage(&msg);DispatchMessageW(&msg);
        if(capture_blocked_)return protection_error();
    }
}
void Shell::dispose() {
    if(destroying_)return;
    destroying_=true;
    close_menu();
    if(main_.hwnd) {
        KillTimer(main_.hwnd,timer_id);
        release_input();
        engine_.disconnect();
        engine_.set_frame_sink(nullptr,0);
        engine_.set_overlay(nullptr);
        engine_.set_hud(nullptr,false);
        if(hot_) UnregisterHotKey(main_.hwnd,escape_id);
    }
    for(auto w:{menu_.hwnd,overlay_,hud_.hwnd,main_.hwnd}) if(w && IsWindow(w)) DestroyWindow(w);
    menu_.paint.release();
    if(font_) DeleteObject(font_);
    if(digits_font_)DeleteObject(digits_font_);
    if(edit_brush_)DeleteObject(edit_brush_);
    layer_.release();
}
void Shell::appearance() {
    const BOOL dark=config_.dark()?TRUE:FALSE;
    theme_=Theme::make(dark!=FALSE);
    DwmSetWindowAttribute(main_.hwnd,20,&dark,sizeof(dark));
    if(edit_brush_) DeleteObject(edit_brush_);
    edit_brush_=CreateSolidBrush(colorref(theme_.surface));
    for(auto w:{code_,out_code_,entry_}) InvalidateRect(w,nullptr,TRUE);
    if(menu_.open && menu_.hwnd) InvalidateRect(menu_.hwnd,nullptr,FALSE);
    repaint();
}
void Shell::sync_edit_font(HWND h) {
    if(!h || !font_) return;
    if(h!=code_ && h!=out_code_) return;
    const bool compact=GetWindowTextLengthW(h)>8;
    bool& flag=(h==code_)?code_compact_:out_compact_;
    if(flag!=compact) {
        flag=compact;
        SendMessageW(h,WM_SETFONT,reinterpret_cast<WPARAM>(compact?font_:(digits_font_?digits_font_:font_)),TRUE);
    }
}
void Shell::edit_rect(HWND h,Rect r,bool show) {
    if(!h) return;
    if(!show) {
        if(IsWindowVisible(h)) {
            if(GetFocus()==h)SetFocus(main_.hwnd);
            ShowWindow(h,SW_HIDE);
        }
        return;
    }
    const float s=main_.scale;
    const int font_size=std::max(10,ipx(16*s));
    if(font_px_!=font_size || !font_) {
        const auto next=CreateFontW(-font_size,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
           OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        if(next) {
            HFONT digit=CreateFontW(-ipx(27*s),0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,FIXED_PITCH,L"Consolas");
            SendMessageW(entry_,WM_SETFONT,reinterpret_cast<WPARAM>(next),TRUE);
            code_compact_=GetWindowTextLengthW(code_)>8;
            out_compact_=GetWindowTextLengthW(out_code_)>8;
            SendMessageW(code_,WM_SETFONT,reinterpret_cast<WPARAM>(code_compact_?next:(digit?digit:next)),TRUE);
            SendMessageW(out_code_,WM_SETFONT,reinterpret_cast<WPARAM>(out_compact_?next:(digit?digit:next)),TRUE);
            if(digits_font_)DeleteObject(digits_font_);
            digits_font_=digit;
            if(font_) DeleteObject(font_);
            font_=next;font_px_=font_size;
        }
    }
    sync_edit_font(h);
    const bool compact=(h==entry_) || (h==code_ && code_compact_) || (h==out_code_ && out_compact_);
    const auto line_h=compact?22.f:33.f;
    const int x=ipx((r.l+11)*s),y=ipx((r.t+(r.h()-line_h)*.5f)*s);
    const int width=ipx((r.w()-22)*s),height=ipx((line_h+1)*s);
    RECT old{};GetWindowRect(h,&old);MapWindowPoints(nullptr,main_.hwnd,reinterpret_cast<POINT*>(&old),2);
    if(old.left!=x || old.top!=y || old.right-old.left!=width || old.bottom-old.top!=height ||
       !(GetWindowLongPtrW(h,GWL_STYLE)&WS_VISIBLE))
        SetWindowPos(h,HWND_TOP,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
}
void Shell::update_edits() {
    if(capture_visible_ || capture_blocked_ || capture_changing_) {
        edit_rect(code_,{},false);edit_rect(out_code_,{},false);edit_rect(entry_,{},false);
        return;
    }
    const bool home=page_==Page::Home && !live() && !pending() && dialog_==Dialog::None;
    if(!home || (snap_.state!=State::Idle && snap_.state!=State::Error))edit_rect(code_,{},false);
    if(!home || snap_.state!=State::Listening || snap_.code.empty() || snap_.remaining_seconds<=0)
        edit_rect(out_code_,{},false);

    if(dialog_!=Dialog::Text && dialog_!=Dialog::Type && dialog_!=Dialog::Turn)edit_rect(entry_,{},false);
}
void Shell::repaint() {main_.invalidate(); hud_.invalidate();}
void Shell::notify(std::wstring_view s) {
    notice_=s;last_notice_=GetTickCount64();repaint();
}
void Shell::disconnect_hotkey(bool on) {
    if(on==hot_)return;
    if(on) hot_=RegisterHotKey(main_.hwnd,escape_id,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,VK_ESCAPE)!=FALSE;
    else {UnregisterHotKey(main_.hwnd,escape_id);hot_=false;}
    engine_.set_hud(hud_.hwnd,hot_);
}
void Shell::reset_grants() {grants_={true,false,false,false,false};}
void Shell::revoke() {
    reset_grants();
    if(host()) engine_.set_permissions(grants_);
    incoming_clip_.clear();dialog(Dialog::None);
    notify(tr(L"権限を閲覧のみに戻しました",L"Returned to view-only access"));
}
bool Shell::hide_from_capture(bool verify) {
    if(capture_blocked_ || capture_changing_)return false;
    if(!capture_visible_ && !verify)return true;
    // Revoke before any Windows call which could re-enter painting. A failed
    // readback must never leave an unprotected HWND drawing the next scope.
    capture_changing_=true;
    capture_visible_=false;
    capture_session_=capture_monitor_=0;
    DWORD actual{};
    restricted_=main_.hwnd && SetWindowDisplayAffinity(main_.hwnd,affinity_exclude) &&
                GetWindowDisplayAffinity(main_.hwnd,&actual) && actual==affinity_exclude;
    capture_blocked_=!restricted_;
    capture_changing_=false;
    if(!capture_blocked_)return true;

    // Keep the old image and all child editors inaccessible even if rendering
    // is stalled: do not depend on a new black frame being presented.
    if(main_.hwnd)ShowWindow(main_.hwnd,SW_HIDE);
    close_menu();
    main_.actions.clear();main_.focus=main_.press=Command::None;
    cancel_stroke();release_input();mode_=Mode::View;
    clear_viewport();main_.paint.release();
    if(live() || pending() || verifying())engine_.disconnect();
    return false; // run() disposes the window before reporting the failure.
}
void Shell::toggle_capture_visibility() {
    if(!viewer() || capture_blocked_ || capture_changing_ || stopping_ || destroying_)return;
    if(capture_visible_) {
        if(hide_from_capture())
            notify(tr(L"外部の画面共有に映さない設定に戻しました",L"Hidden from compatible screen sharing apps."));
        else
            notify(tr(L"非表示に戻せませんでした。外部アプリの共有を停止してください。",
                      L"Could not hide the window. Stop sharing in the other app."));
        return;
    }
    // Do not let a click on the previous image authorize the next display.
    if(!snap_.session || !snap_.monitor || snap_.host || !snap_.permissions.view ||
       draining_ || switching_ || dialog_!=Dialog::None || !viewer_frame() ||
       !presented_ || presented_->session!=snap_.session || presented_->monitor!=snap_.monitor ||
       video_pixels_.w()<=1 || video_pixels_.h()<=1 || retry_since_ || IsIconic(main_.hwnd))return;
    const auto current=engine_.snapshot();
    if(current.state!=State::Viewing || current.host || !current.permissions.view ||
       current.session!=snap_.session || current.monitor!=snap_.monitor)return;
    DWORD actual{};
    if(!GetWindowDisplayAffinity(main_.hwnd,&actual) || actual!=affinity_exclude) {
        if(hide_from_capture(true))
            notify(tr(L"保護を復元しました。外部共有はオフです。",L"Protection restored. External capture is off."));
        return;
    }
    // Only the current viewer window opts in. Never change the host bar, overlay, or menus.
    close_menu();
    capture_changing_=true;
    capture_session_=snap_.session;
    capture_monitor_=snap_.monitor;
    restricted_=false;
    const bool applied=SetWindowDisplayAffinity(main_.hwnd,WDA_NONE) &&
                       GetWindowDisplayAffinity(main_.hwnd,&actual) && actual==WDA_NONE;
    capture_changing_=false;
    capture_visible_=applied;
    if(!applied || !capture_scope_ok()) {
        const bool hidden=hide_from_capture(true);
        notify(hidden?tr(L"画面共有に映せませんでした",L"Could not make the window available for capture."):
                      tr(L"保護を確認できません。外部アプリの共有を停止してください。",
                         L"Capture state could not be verified. Stop sharing in the other app."));
        return;
    }
    notify(tr(L"外部アプリの画面共有に映る設定にしました",L"Window available to other screen sharing apps."));
}
void Shell::stop() {
    if(stopping_ || destroying_)return;
    stopping_=true;draining_=true;
    if(!hide_from_capture()){stopping_=false;return;}
    close_menu();
    cancel_stroke();release_input();
    engine_.disconnect();
    drafts_.clear();board_.clear();graphics_.discard_ink();presented_.reset();main_.paint.clear_video();preview_=false;
    mode_=Mode::View;overlay_dirty_=false;dialog_=Dialog::None;
    layer_.release();ShowWindow(overlay_,SW_HIDE);
    if(!host())ShowWindow(hud_.hwnd,SW_HIDE);
    if(fullscreen_)toggle_full();
    if(IsIconic(main_.hwnd))ShowWindow(main_.hwnd,SW_RESTORE);
    stopping_=false;tick();repaint();
}
void Shell::refresh_monitors() {
    monitors_=engine_.monitors();
    if(!monitor(selected_)) {
        const auto p=std::find_if(monitors_.begin(),monitors_.end(),
            [](const auto& m){return m.primary;});
        selected_=p!=monitors_.end()?p->id:monitors_.empty()?0:monitors_.front().id;
    }
}
const Monitor* Shell::monitor(uint64_t id) const {
    const auto it=std::find_if(monitors_.begin(),monitors_.end(),
        [&](const Monitor& m){return m.id==id;});
    return it==monitors_.end()?nullptr:&*it;
}
Rect Shell::overlay_rect() const noexcept {
    return box(0,0,px(host_rect_.right-host_rect_.left),px(host_rect_.bottom-host_rect_.top));
}
bool Shell::position_host(uint64_t id,bool approving) {
    const auto m=monitor(id); if(!m)return false;
    const auto r=m->bounds;
    if(r.right-r.left<320 || r.bottom-r.top<180)return false;
    host_rect_=r;
    if(approving) {
        if(!hide_from_capture(true))return false;
        hud_ok_=SetWindowDisplayAffinity(hud_.hwnd,affinity_exclude)!=FALSE;
        overlay_ok_=Layer::exclude(overlay_);
        if(!menu_.excluded) menu_.excluded=SetWindowDisplayAffinity(menu_.hwnd,affinity_exclude)!=FALSE;
        engine_.set_overlay(overlay_ok_?overlay_:nullptr);
        if(!hud_ok_)return false;
    }
    // Move once to obtain the new monitor's DPI before sizing the pinned stop strip.
    SetWindowPos(hud_.hwnd,HWND_TOPMOST,r.left,r.top,0,0,SWP_NOACTIVATE|SWP_NOSIZE);
    const auto dpi=static_cast<int>(GetDpiForWindow(hud_.hwnd));
    const int w=std::min<int>(r.right-r.left,MulDiv(collapsed_?294:760,dpi,96));
    const int h=std::min<int>(r.bottom-r.top,MulDiv(56,dpi,96));
    const int y=r.top+std::min<int>(MulDiv(10,dpi,96),r.bottom-r.top-h);
    if(!SetWindowPos(hud_.hwnd,HWND_TOPMOST,r.left+(r.right-r.left-w)/2,y,w,h,
                     SWP_NOACTIVATE|SWP_SHOWWINDOW))return false;
    RECT actual{};
    if(!IsWindowVisible(hud_.hwnd) || !GetWindowRect(hud_.hwnd,&actual) || !in_rect(actual,r)) return false;
    hud_.invalidate();UpdateWindow(hud_.hwnd);
    if(hud_errors_)return false;
    engine_.set_hud(hud_.hwnd,hot_);
    return true;
}
bool Shell::publish_layer() {
    overlay_dirty_=false;
    if(!host() || !overlay_ok_ || !snap_.permissions.ink || switching_ || draining_) {
        ShowWindow(overlay_,SW_HIDE);layer_.release();return true;
    }
    if(!layer_.show(overlay_,hud_.hwnd,host_rect_,graphics_,board_,mode_==Mode::Draw)) {
        ShowWindow(overlay_,SW_HIDE);layer_.release();return false;
    }
    return true;
}

void Shell::minimize_for_control(const Snapshot& old) {
    // The excluded settings window otherwise leaves an invisible rectangle
    // covering the shared desktop. Never make the guard click through it.
    const auto& p=snap_.permissions;
    if(!host() || !p.view || !(p.mouse || p.keyboard) || !snap_.session || !snap_.monitor ||
       !main_.hwnd || !IsWindowVisible(main_.hwnd) || IsIconic(main_.hwnd) ||
       draining_ || switching_ || stopping_ || destroying_ || dialog_!=Dialog::None || menu_.open)return;
    if(old.state==State::Sharing && old.session==snap_.session &&
       (!p.mouse || old.permissions.mouse) && (!p.keyboard || old.permissions.keyboard))return;
    RECT main_rect{},overlap{};
    if(!GetWindowRect(main_.hwnd,&main_rect) || !IntersectRect(&overlap,&main_rect,&host_rect_))return;

    // Only minimize our own main window after the separate, protected,
    // nonactivating Stop bar is known to be visible on the shared monitor.
    const auto hud_ready=[&] {
        RECT bar{};
        const auto h=hud_.hwnd;
        constexpr LONG_PTR required=WS_EX_TOPMOST|WS_EX_NOACTIVATE;
        DWORD protected_bar{},protected_main{},cloaked{};
        const auto* m=monitor(snap_.selected_id);
        return hot_ && session_watch_ && hud_ok_ && restricted_ && !hud_errors_ &&
            m && EqualRect(&m->bounds,&host_rect_) && h && IsWindowVisible(h) && !IsIconic(h) &&
            !GetWindow(h,GW_OWNER) && (GetWindowLongPtrW(h,GWL_EXSTYLE)&required)==required &&
            GetWindowRect(h,&bar) && bar.right-bar.left>=100 && bar.bottom>bar.top && in_rect(bar,host_rect_) &&
            SUCCEEDED(DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))) && !cloaked &&
            GetWindowDisplayAffinity(h,&protected_bar) && protected_bar==affinity_exclude &&
            GetWindowDisplayAffinity(main_.hwnd,&protected_main) && protected_main==affinity_exclude;
    };
    if(hud_ready()) {
        ShowWindow(main_.hwnd,GetForegroundWindow()==main_.hwnd?SW_MINIMIZE:SW_SHOWMINNOACTIVE);
        if(IsIconic(main_.hwnd))return;
    }
    notify(tr(L"共有バーを確認し、この画面を最小化してください。停止は Ctrl + Alt + Esc。",
              L"Check the sharing bar and minimize this window. Stop: Ctrl + Alt + Esc."));
}
void Shell::transition(const Snapshot& old) {
    drafts_.clear(); // Never carry temporary ink across a scope change.
    const bool new_scope=old.state!=snap_.state || old.session!=snap_.session || old.monitor!=snap_.monitor;
    const bool revoke_external=capture_visible_ && (new_scope || !capture_scope_ok());
    if((revoke_external || (viewer() && new_scope)) && !hide_from_capture(true))return;
    if(new_scope) {
        // A press/focus from the old image is not consent for the new one.
        main_.press=main_.focus=Command::None;main_.keyboard=false;main_.actions.clear();
        if(main_.hwnd && GetCapture()==main_.hwnd)ReleaseCapture();
    }
    auto clear_ui=[&] {
        cancel_stroke(); release_input();
        page_=Page::Home;mode_=Mode::View;dialog_=Dialog::None;
        incoming_clip_.clear();code_echo_.clear();SetWindowTextW(out_code_,L"");
        SetWindowTextW(entry_,L"");SetWindowTextW(code_,L"");
        preview_=false;stats_=false;collapsed_=false;approval_sent_=false;
        switching_=false;notice_.clear();
        main_.actions.clear();hud_.actions.clear();main_.focus=Command::None;
        hud_.focus=Command::None;main_.press=Command::None;hud_.press=Command::None;
        reset_grants();
    };
    if(snap_.state!=old.state) {
        close_menu(); // stale choices are not valid after a peer or role transition.
        clear_ui();
        if(verifying()){
            comparison_since_=GetTickCount64();
            if(IsIconic(main_.hwnd))ShowWindow(main_.hwnd,SW_RESTORE);
            FLASHWINFO fw{sizeof(fw),main_.hwnd,FLASHW_TRAY,3,0};FlashWindowEx(&fw);
        }
        if(pending()) {
            req_session_=snap_.session;pending_since_=GetTickCount64();
            disconnect_hotkey(true);
            if(IsIconic(main_.hwnd))ShowWindow(main_.hwnd,SW_RESTORE);
            FLASHWINFO fw{sizeof(fw),main_.hwnd,FLASHW_TRAY|FLASHW_TIMERNOFG,3,0};FlashWindowEx(&fw);
        }
        if(!host() && !pending()) {
            ShowWindow(overlay_,SW_HIDE);ShowWindow(hud_.hwnd,SW_HIDE);layer_.release();
            engine_.set_overlay(nullptr);overlay_ok_=false;
        }
        if(!live()) {
            if(fullscreen_)toggle_full();
            if((old.state==State::Sharing || old.state==State::Viewing) && IsIconic(main_.hwnd))
                ShowWindow(main_.hwnd,SW_RESTORE);
            if(!pending() && snap_.state!=State::Listening && !((snap_.state==State::Connecting || verifying()) && snap_.host))disconnect_hotkey(false);
        } else {
            grants_=snap_.permissions;
            if(host()) {
                // An older receiver or relay may negotiate 60 FPS. Keep the user's
                // preferred limit intact for the next direct session.
                if(snap_.selected_id) selected_=snap_.selected_id;
            }
            if(!tool_.colored)tool_.color=host()?0xFF7254:0x1884FF;
            const auto peer=short_peer(snap_.peer);
            if(!peer.empty()) {
                std::erase(history_,peer);history_.insert(history_.begin(),peer);
                if(history_.size()>5)history_.resize(5);
            }
            if(viewer() && IsIconic(main_.hwnd))ShowWindow(main_.hwnd,SW_RESTORE);
        }
    }
    if(old.session!=snap_.session || old.monitor!=snap_.monitor || old.state!=snap_.state) {
        // Discard pending deltas and cached images between monitor generations.
        close_menu();
        cancel_stroke();release_input();
        board_.scope(live()?snap_.session:0,live()?snap_.monitor:0);graphics_.discard_ink();
        mode_=Mode::View;overlay_dirty_=true;
        clear_viewport();retry_since_=0;display_paused_=false;main_.paint.clear_video();
        incoming_clip_.clear();dialog_=Dialog::None;SetWindowTextW(entry_,L"");
        if(host() && snap_.selected_id) {
            selected_=snap_.selected_id;switching_=false;
            if(const auto* m=monitor(selected_); !m || !EqualRect(&m->bounds,&host_rect_)) {
                if(!position_host(selected_,false)) {
                    engine_.disconnect(); return;
                }
            }
        }
    }
    if(live() && changed_grants(old.permissions,snap_.permissions)) {
        close_menu();
        release_input();cancel_stroke();mode_=Mode::View;overlay_dirty_=true;
        grants_=snap_.permissions;
        incoming_clip_.clear();dialog_=Dialog::None;SetWindowTextW(entry_,L"");
        if(old.state==snap_.state && old.session==snap_.session) {
            if((old.permissions.mouse || old.permissions.keyboard) &&
               !(grants_.mouse || grants_.keyboard))
                notify(host()?tr(L"遠隔操作を解除しました。再開するには操作を選び「適用」してください。",
                                 L"Control stopped. Choose permissions and click Apply to resume."):
                              tr(L"遠隔操作が解除されました。再開には共有側の許可が必要です。",
                                 L"Control stopped. Ask the host to enable it again."));
            else if(viewer() && (grants_.mouse || grants_.keyboard) &&
                    (old.permissions.mouse!=grants_.mouse || old.permissions.keyboard!=grants_.keyboard))
                notify(tr(L"操作権限が変わりました。「遠隔操作」から内容を確認できます。",
                          L"Permissions changed. Select Control to review access."));
        }
    }
    if(live() && snap_.decoder_fallback && old.monitor!=snap_.monitor) {
        notify(snap_.quality.fps==120?
            tr(L"受信側に合わせて1080p・120 FPS以下に変更しました。閲覧のみです。",
               L"Decoder limit: reduced to 1080p / 120 FPS or below. View only."):
            tr(L"受信側に合わせて60 FPSに変更しました。閲覧のみです。",
               L"Decoder limit: reduced to 60 FPS. View only."));
    }
    else if(revoke_external && viewer() && !changed_grants(old.permissions,snap_.permissions))
        notify(tr(L"共有範囲の変更により外部共有をオフにしました。",L"Display changed. External capture turned off."));
    if(host())minimize_for_control(old);
    update_edits();repaint();
}
void Shell::tick() {
    if(in_tick_ || destroying_ || stopping_ || capture_blocked_ || capture_changing_)return;
    in_tick_=true;
    const auto now=GetTickCount64();
    Snapshot old=std::move(snap_);
    snap_=engine_.snapshot();
    const bool changed=old.state!=snap_.state || old.session!=snap_.session ||
        old.monitor!=snap_.monitor || changed_grants(old.permissions,snap_.permissions);
    if(!live() && !pending())draining_=false;
    if(changed)transition(old);
    if(capture_blocked_) {in_tick_=false;return;}
    if(old.supports_120!=snap_.supports_120 && (pending() || host())) {
        // A peer can announce its capability while the approval menu is open.
        if(menu_.open && (menu_.cmd==Command::Quality || menu_.cmd==Command::Rate)) {
            menu_.press=-1;
            refresh_menu();
        }
        if(dialog_==Dialog::Quality)dialog(Dialog::None);
        main_.invalidate();
    }
    if(verifying() && old.state==State::Verifying &&
       (old.comparison!=snap_.comparison || old.peer!=snap_.peer || old.host!=snap_.host ||
        old.session!=snap_.session || old.monitor!=snap_.monitor)) {
        // A changed candidate cannot inherit a press, focus or dwell time from the last one.
        comparison_since_=now;
        main_.actions.clear();main_.focus=Command::None;main_.press=Command::None;
        main_.invalidate();
    }
    if(verifying() && can_match()) {
        if(const auto* a=main_.find(Command::Match);a && !a->enabled)main_.invalidate();
    }
    const auto visible_code=snap_.state==State::Listening && snap_.remaining_seconds>0
        ? std::wstring_view(snap_.code) : std::wstring_view{};
    if(visible_code!=code_echo_) {
        code_echo_.assign(visible_code);SetWindowTextW(out_code_,code_echo_.c_str());
        sync_edit_font(out_code_);update_edits();
        main_.invalidate();
    }
    if(old.remaining_seconds!=snap_.remaining_seconds || old.comparison!=snap_.comparison || old.matched!=snap_.matched ||
       old.phase!=snap_.phase || old.host!=snap_.host || old.wan_ready!=snap_.wan_ready ||
       old.direct_unavailable!=snap_.direct_unavailable ||
       old.message!=snap_.message || old.peer!=snap_.peer || !equal_quality(old.quality,snap_.quality))
        main_.invalidate();
    if(viewer() && mode_==Mode::Control) {
        const bool paused=!current_display();
        if(paused && holding_input())release_input();
        if(paused!=display_paused_) {
            display_paused_=paused;
            notify(paused?tr(L"映像の更新待ちです。遠隔操作を一時停止しました",L"Waiting for fresh video. Control paused."):
                          tr(L"映像が更新され、遠隔操作を再開しました",L"Fresh video received. Control resumed."));
        }
    }else display_paused_=false;
    if(live() || preview_) {
        if(viewer() && retry_since_ && !IsIconic(main_.hwnd))main_.invalidate();
        if(snap_.frame!=old.frame && (viewer() || preview_)) {
            // Paint the new frame now instead of waiting for a low-priority WM_PAINT
            // behind queued mouse input: this is the result of the remote operation.
            main_.invalidate();
            if(viewer() && main_.hwnd)UpdateWindow(main_.hwnd);
        }
        if(now-last_stats_>=500 && (stats_ || host())) {
            last_stats_=now;repaint();
        }
    }
    if(live()) {
        bool dirty=board_.expire(now);
        if(drafts_.expire(now))dirty=true;
        for(const auto& e:engine_.drain_ink()) {
            if(drafts_.observe(e))dirty=true;
            if(board_.apply(e,now))dirty=true;
        }
        if(dirty) {
            if(board_.empty())graphics_.discard_ink();
            if(host())overlay_dirty_=true;
            else main_.invalidate();
        }
        for(auto& text:engine_.drain_clipboard()) {
            if(snap_.permissions.clipboard && !text.empty() && text.size()<=8192 &&
               text.find(L'\0')==std::wstring::npos && incoming_clip_.empty()) {
                incoming_clip_=std::move(text);
                notify(tr(L"テキストを受信。クリップボードから確認してください",
                          L"Text received. Open Clipboard to review."));
            }
        }
    }
    bool hard_stop=false;
    if(host()) {
        if(overlay_dirty_ && !publish_layer()) hard_stop=true;
        if(now-last_hud_>=500) {
            last_hud_=now;
            RECT r{};
            if(!IsWindowVisible(hud_.hwnd) || IsIconic(hud_.hwnd) ||
               !GetWindowRect(hud_.hwnd,&r) || !in_rect(r,host_rect_) || hud_errors_>=2) hard_stop=true;
            if(switching_ && now-monitor_generation_>3000)hard_stop=true;
        }
    }
    if(!notice_.empty() && now>=last_notice_ && now-last_notice_>3800) {notice_.clear();repaint();}
    if(last_hover_ && now-last_hover_>=450) {last_hover_=0;repaint();}
    if(pending() && now-pending_since_>90000 && !approval_sent_)engine_.deny();
    const unsigned delay=viewer() || (host() && (snap_.permissions.ink || mode_==Mode::Draw))
        ? 10u : (host() || pending() || verifying() || preview_ || snap_.state==State::Connecting)?35u:180u;
    if(interval_!=delay) {
        if(SetTimer(main_.hwnd,timer_id,delay,nullptr))interval_=delay;
        else if(live() || pending())hard_stop=true;
    }
    in_tick_=false;
    if(hard_stop && !draining_) {
        if(switching_) switching_=false;
        stop();
        notify(tr(L"共有状態の表示を維持できないため停止しました",
                   L"Stopped: unable to keep the sharing indicator visible."));
    }
}
void Shell::toggle_full() {
    if(!fullscreen_) {
        MONITORINFO m{sizeof(m)};
        if(!GetMonitorInfoW(MonitorFromWindow(main_.hwnd,MONITOR_DEFAULTTONEAREST),&m))return;
        GetWindowPlacement(main_.hwnd,&placement_);
        old_style_=static_cast<DWORD>(GetWindowLongPtrW(main_.hwnd,GWL_STYLE));
        const auto& r=m.rcMonitor;
        fullscreen_=true;
        SetWindowLongPtrW(main_.hwnd,GWL_STYLE,static_cast<LONG_PTR>(old_style_&~WS_OVERLAPPEDWINDOW));
        SetWindowPos(main_.hwnd,HWND_TOP,r.left,r.top,r.right-r.left,r.bottom-r.top,
                     SWP_FRAMECHANGED|SWP_NOOWNERZORDER);
    }else{
        fullscreen_=false;
        SetWindowLongPtrW(main_.hwnd,GWL_STYLE,old_style_);
        SetWindowPlacement(main_.hwnd,&placement_);
        SetWindowPos(main_.hwnd,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|
            SWP_NOACTIVATE|SWP_FRAMECHANGED);
    }
    main_.invalidate();
}
} // namespace sher::ui

namespace sher {
int run_ui(HINSTANCE instance,int show,Engine& engine) {
    ui::Shell shell(instance,engine);return shell.run(show);
}
} // namespace sher
