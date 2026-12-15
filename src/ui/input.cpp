#include "ui/shell.h"
#include "ui/viewer_input.h"
#include "input/hud_avoidance.h"
#include <commctrl.h>
#include <imm.h>
#include <windowsx.h>
#include <wtsapi32.h>
#pragma comment(lib,"wtsapi32.lib")
#pragma comment(lib,"imm32.lib")

namespace sher::ui {
namespace {
constexpr int escape_id=0x5348;
constexpr UINT_PTR timer_id=0x5349;
bool key_down(int key) {return (GetKeyState(key)&0x8000)!=0;}
}
InkEvent Tool::style() const {
    InkEvent e;
    e.tool=type;e.rgb=color;e.width=width;e.opacity=opacity;e.text_size=text_size;
    e.ttl_ms=ttl;
    if(type==InkTool::Highlighter) {e.opacity=std::max(.03f,opacity*.34f);e.width=std::min(100.f,width*4.5f);}
    if(type==InkTool::Marker) {e.width=std::min(100.f,width*2.5f);e.opacity=std::max(.03f,opacity*.76f);}
    if(type==InkTool::Laser) {e.ttl_ms=900;e.width=std::clamp(width,3.f,12.f);}
    if(type==InkTool::Eraser) {e.width=std::max(width*2.f,24.f);e.ttl_ms=0;}
    return e;
}
void Shell::set_mode(Mode mode) {
    if(mode==Mode::Draw && !can_draw())return;
    if(mode==Mode::Control && (!viewer() || !(snap_.permissions.mouse || snap_.permissions.keyboard))) return;
    if(mode!=mode_) {cancel_stroke();release_input();shown_control_=false;display_paused_=false;}
    // Stats already exits Control. Make the reverse transition symmetric:
    // never start a remote drag with the previous stats panel covering it.
    if(mode==Mode::Control)stats_=false;
    mode_=mode; overlay_dirty_=true;
    if(host() && !publish_layer()) {stop();return;}
    if(viewer()&&mode!=Mode::View)SetFocus(main_.hwnd);
    main_.keyboard=false;repaint();
}
void Shell::emit_ink(InkOp op) {
    if(!can_draw() || switching_ || draining_)return;
    cancel_stroke();
    if(drafts_.clear())main_.invalidate();
    InkEvent e=tool_.style();e.op=op;
    e.session=snap_.session;e.monitor=snap_.monitor;e.stroke=++stroke_serial_;
    engine_.send_ink(std::move(e));
}
void Shell::cancel_stroke() {
    if(!pending_stroke_)return;
    auto e=std::move(*pending_stroke_);pending_stroke_.reset();
    e.op=InkOp::Cancel;e.author=snap_.author;
    if(drafts_.observe(e))main_.invalidate();
    engine_.send_ink(std::move(e));
    if(pointer_hwnd_ && GetCapture()==pointer_hwnd_) ReleaseCapture();
    pointer_hwnd_=nullptr;
}
void Shell::gesture(HWND h,UINT msg,Point p) {
    if(mode_!=Mode::Draw || !can_draw() || dialog_!=Dialog::None || draining_ || switching_)return;
    const auto area=h==overlay_?overlay_rect():video_area_;
    if(msg==WM_RBUTTONDOWN) {set_mode(Mode::View);return;}
    const bool start=msg==WM_LBUTTONDOWN;
    const auto normalized=area.normalize(p,!start);
    if(!normalized) {if(msg==WM_LBUTTONUP)cancel_stroke();return;}
    if(start) {
        cancel_stroke();
        if(tool_.type==InkTool::Text) {
            text_point_=*normalized;
            if(host())set_mode(Mode::View);
            dialog(Dialog::Text);return;
        }
        auto e=tool_.style();e.stroke=++stroke_serial_;
        e.op=InkOp::Begin;e.session=snap_.session;e.monitor=snap_.monitor;
        e.x=normalized->x;e.y=normalized->y;
        pending_stroke_=e;pointer_hwnd_=h;
        SetCapture(h);
        if(viewer() && drafts_.append(e,snap_.author,GetTickCount64()))main_.invalidate();
        engine_.send_ink(std::move(e));return;
    }
    if(!pending_stroke_ || pointer_hwnd_!=h || (msg!=WM_MOUSEMOVE && msg!=WM_LBUTTONUP))return;
    auto& e=*pending_stroke_;
    if(msg==WM_MOUSEMOVE && e.x==normalized->x && e.y==normalized->y)return;
    e.op=msg==WM_MOUSEMOVE?InkOp::Point:InkOp::End;
    e.x=normalized->x;e.y=normalized->y;
    if(viewer() && drafts_.append(e,snap_.author,GetTickCount64()))main_.invalidate();
    engine_.send_ink(e);
    if(msg==WM_LBUTTONUP) {
        pending_stroke_.reset();pointer_hwnd_=nullptr;
        if(GetCapture()==h)ReleaseCapture();
    }
}
bool Shell::over_video_controls(Point p) const noexcept {
    return (stats_ && stats_area_.contains(p)) || indicator_.contains(p) ||
           tip_.contains(p) || notice_box_.contains(p) || main_.find(p);
}
bool Shell::remote_allowed() const noexcept {
    return viewer() && mode_==Mode::Control && dialog_==Dialog::None && !menu_.open &&
        !draining_ && !switching_ && !destroying_ && !stopping_ && snap_.permissions.view &&
        snap_.session && snap_.monitor && presented_ && presented_->session==snap_.session &&
        presented_->monitor==snap_.monitor && video_pixels_.w()>1 && video_pixels_.h()>1 &&
        current_display() && (!retry_since_ || GetTickCount64()-retry_since_<50) &&
        main_.hwnd && !IsIconic(main_.hwnd) && GetForegroundWindow()==main_.hwnd &&
        GetFocus()==main_.hwnd;
}
bool Shell::holding_input() const noexcept {
    return remote_buttons_ || std::any_of(remote_keys_.begin(),remote_keys_.end(),
                                         [](uint8_t sides){return sides!=0;});
}
void Shell::release_input() {
    const bool any=mode_==Mode::Control || holding_input();
    remote_keys_.fill(0);remote_buttons_=0;ime_=false;
    if(!pending_stroke_ && main_.hwnd && GetCapture()==main_.hwnd)ReleaseCapture();
    if(any && snap_.session && snap_.monitor) {
        InputEvent e;e.op=InputOp::Release;e.session=snap_.session;e.monitor=snap_.monitor;
        engine_.send_input(std::move(e));
    }
}
void Shell::clear_viewport() {
    video_area_={};video_pixels_={};shown_control_=false;presented_.reset();
    if(holding_input())release_input();
}
void Shell::control_mouse(UINT msg,WPARAM w,Point pixels) {
    if(!remote_allowed() || !shown_control_ || !snap_.permissions.mouse) {
        if(remote_buttons_)release_input();
        return;
    }
    const auto q=video_pixels_.normalize(pixels);
    const Point p{pixels.x/main_.scale,pixels.y/main_.scale};
    if(q && msg==WM_MOUSEMOVE && (tip_.contains(p) || viewer_input::near_notice(notice_box_,p))) {
        // Usually the margin moves the banner before the next pointer sample.
        // A fast jump can land directly on the old tooltip or banner. Only a
        // successful paint may uncover that point; never replay a click or
        // wheel message against content that was hidden when it arrived.
        main_.invalidate();
        if(tip_.contains(p) || notice_box_.contains(p)) {
            const auto old=video_pixels_;
            const auto scale=main_.scale;
            const auto buttons=remote_buttons_;
            const auto display=presented_->display;
            if(!UpdateWindow(main_.hwnd) || !remote_allowed() || !shown_control_ ||
               !snap_.permissions.mouse || presented_->display!=display || remote_buttons_!=buttons ||
               main_.scale!=scale || !viewer_input::same(old,video_pixels_)) {
                if(remote_buttons_)release_input();
                return;
            }
        }
    }
    if(!q || over_video_controls(p)) {
        if(remote_buttons_)release_input();
        return;
    }
    InputEvent e;
    unsigned next=0;
    const auto result=viewer_input::pointer(msg,w,remote_buttons_,next,e);
    if(result==viewer_input::Result::Release){release_input();return;}
    if(result!=viewer_input::Result::Send)return;
    if(!remote_buttons_ && next) {
        SetCapture(main_.hwnd);
        // A blocked capture cannot guarantee delivery of the matching up.
        if(GetCapture()!=main_.hwnd || !remote_allowed()) {
            if(GetCapture()==main_.hwnd)ReleaseCapture();
            return;
        }
    }
    const bool end_drag=remote_buttons_ && !next;
    remote_buttons_=next;
    e.x=q->x;e.y=q->y;e.session=snap_.session;e.monitor=snap_.monitor;
    engine_.send_input(std::move(e));
    if(end_drag && GetCapture()==main_.hwnd)ReleaseCapture();
}
bool Shell::control_text(std::wstring_view text) {
    if(!remote_allowed() || !snap_.permissions.keyboard || !input_detail::valid_text(text))
        return false;
    if(holding_input())release_input();
    InputEvent e;e.op=InputOp::Text;e.session=snap_.session;e.monitor=snap_.monitor;
    e.text=text;engine_.send_input(std::move(e));return true;
}
bool Shell::control_key(UINT msg,WPARAM key,LPARAM l) {
    if(!remote_allowed() || !shown_control_ || !snap_.permissions.keyboard) {
        if(holding_input())release_input();
        return false;
    }
    if(key==VK_LWIN || key==VK_RWIN || key==VK_MENU ||
       key_down(VK_MENU) || key_down(VK_LWIN) || key_down(VK_RWIN)) {
        if(holding_input())release_input();
        return false;
    }
    if(ime_ || key==VK_PROCESSKEY || key==VK_PACKET)return false;
    // A modifier held before entering control (or through a dialog) is local.
    // Do not turn a chord such as Ctrl+C into an unmodified 'c' on the host.
    if(msg==WM_KEYDOWN && key!=VK_SHIFT && key!=VK_CONTROL &&
       ((!remote_keys_[VK_SHIFT] && key_down(VK_SHIFT)) ||
        (!remote_keys_[VK_CONTROL] && key_down(VK_CONTROL))))return true;
    InputEvent e;
    if(viewer_input::key(msg,key,l,remote_keys_,e)!=viewer_input::Result::Send)return false;
    e.session=snap_.session;e.monitor=snap_.monitor;
    engine_.send_input(std::move(e));return true;
}
void Shell::focus_step(int direction) {
    std::vector<std::pair<Command,HWND>> options;
    for(const auto& a:main_.actions) if(a.enabled && a.cmd!=Command::None) {
        if(a.cmd==Command::Join && IsWindowVisible(code_))options.emplace_back(Command::None,code_);
        if(a.cmd==Command::CopyCode && IsWindowVisible(out_code_))options.emplace_back(Command::None,out_code_);

        if(a.cmd==Command::Confirm && IsWindowVisible(entry_))options.emplace_back(Command::None,entry_);
        options.emplace_back(a.cmd,nullptr);
    }
    if(options.empty())return;
    auto cur=GetFocus();
    int i=direction>0?-1:0;
    for(size_t j=0;j<options.size();++j) {
        const auto& [id,hwnd]=options[j];
        if((hwnd && cur==hwnd) || (!hwnd && cur==main_.hwnd && id==main_.focus)) {
            i=static_cast<int>(j);break;
        }
    }
    const int count=static_cast<int>(options.size());
    i=(i+direction+count)%count;
    const auto [next,edit_hwnd]=options[static_cast<size_t>(i)];
    main_.keyboard=true;main_.focus=next;
    SetFocus(edit_hwnd?edit_hwnd:main_.hwnd);
    main_.invalidate();
}
bool Shell::menu_key(WPARAM k,LPARAM l) {
    if(!menu_.open)return false;
    const bool repeat=(l&(1ll<<30))!=0;
    if(k==VK_ESCAPE) {
        if(!repeat)close_menu();
        return true;
    }
    if(k==VK_UP || k==VK_DOWN || k==VK_LEFT || k==VK_RIGHT || k==VK_HOME || k==VK_END) {
        menu_.keyboard=true;
        menu_.move_focus(k);
        if(menu_.hwnd && IsWindowVisible(menu_.hwnd)) InvalidateRect(menu_.hwnd,nullptr,FALSE);
        return true;
    }
    if(k==VK_RETURN || k==VK_SPACE) {
        if(!repeat) {
            const int idx=menu_.interactive(menu_.focus)?menu_.focus:
                          menu_.interactive(menu_.hover)?menu_.hover:-1;
            if(idx>=0 && static_cast<size_t>(idx)<menu_.entries.size())
                apply_menu(menu_.entries[static_cast<size_t>(idx)].id);
            else close_menu();
        }
        return true;
    }
    return false;
}
void Shell::paint_menu() {
    if(!menu_.open || !menu_.hwnd || IsIconic(menu_.hwnd))return;
    auto* rt=menu_.paint.begin(menu_.hwnd,graphics_,menu_.scale,false);
    if(!rt)return;
    rt->Clear(D2D1::ColorF(theme_.card));
    Canvas c(graphics_,rt);
    menu_.render(c,theme_,config_.dark());
    if(!menu_.paint.end() || !c.brush) InvalidateRect(menu_.hwnd,nullptr,FALSE);
}
LRESULT Shell::menu_message(UINT msg,WPARAM w,LPARAM l) {
    if(destroying_)return DefWindowProcW(menu_.hwnd,msg,w,l);
    switch(msg) {
    case WM_ERASEBKGND:return 1;
    case WM_MOUSEACTIVATE:return menu_.activatable?MA_ACTIVATE:MA_NOACTIVATE;
    case WM_ACTIVATE:
        if(LOWORD(w)==WA_INACTIVE && menu_.open && !menu_.opening && menu_.activatable) close_menu();
        return 0;
    case WM_KILLFOCUS:
        if(menu_.open && !menu_.opening && menu_.activatable) close_menu();
        return 0;
    case WM_CANCELMODE:case WM_CAPTURECHANGED:
        menu_.press=-1;
        if(menu_.open && menu_.hwnd) InvalidateRect(menu_.hwnd,nullptr,FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};BeginPaint(menu_.hwnd,&ps);
        if(graphics_.d2d && menu_.open) paint_menu();
        EndPaint(menu_.hwnd,&ps);
        return 0;
    }
    case WM_SETCURSOR:
        if(LOWORD(l)==HTCLIENT) {
            const auto cur=menu_.hit(menu_.pointer)>=0?IDC_HAND:IDC_ARROW;
            SetCursor(LoadCursorW(nullptr,cur));return TRUE;
        }break;
    case WM_MOUSELEAVE:
        menu_.tracking=false;menu_.hover=-1;menu_.pointer={-1.f,-1.f};
        if(menu_.open && menu_.hwnd) InvalidateRect(menu_.hwnd,nullptr,FALSE);
        return 0;
    case WM_MOUSEWHEEL: {
        const float delta=-static_cast<float>(GET_WHEEL_DELTA_WPARAM(w))/120.f*42.f;
        if(menu_.scroll_by(delta)) {
            menu_.hover=menu_.hit(menu_.pointer);
            InvalidateRect(menu_.hwnd,nullptr,FALSE);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if(menu_.open) {
            if(w==VK_TAB) {close_menu();return 0;}
            if(menu_key(w,l))return 0;
        }break;
    case WM_MOUSEMOVE:case WM_LBUTTONDOWN:case WM_LBUTTONUP:case WM_RBUTTONUP: {
        const Point p{static_cast<float>(GET_X_LPARAM(l))/menu_.scale,
                      static_cast<float>(GET_Y_LPARAM(l))/menu_.scale};
        menu_.pointer=p;
        if(!menu_.tracking) {
            TRACKMOUSEEVENT t{sizeof(t),TME_LEAVE,menu_.hwnd,0};
            menu_.tracking=TrackMouseEvent(&t)!=FALSE;
        }
        const int idx=menu_.hit(p);
        if(idx!=menu_.hover) {
            menu_.hover=idx;menu_.keyboard=false;
            InvalidateRect(menu_.hwnd,nullptr,FALSE);
        }
        if(msg==WM_LBUTTONDOWN) {
            if(idx>=0) {
                menu_.press=idx;SetCapture(menu_.hwnd);
                InvalidateRect(menu_.hwnd,nullptr,FALSE);
            }
            return 0;
        }
        if(msg==WM_LBUTTONUP) {
            const int old=menu_.press;menu_.press=-1;
            if(GetCapture()==menu_.hwnd) ReleaseCapture();
            if(old>=0 && old==idx && static_cast<size_t>(idx)<menu_.entries.size()) {
                apply_menu(menu_.entries[static_cast<size_t>(idx)].id);
            }else if(menu_.open) {
                InvalidateRect(menu_.hwnd,nullptr,FALSE);
            }
            return 0;
        }
        if(msg==WM_RBUTTONUP && idx<0) close_menu();
        return 0;
    }
    default:break;
    }
    return DefWindowProcW(menu_.hwnd,msg,w,l);
}
bool Shell::key(WPARAM k,LPARAM l,bool from_edit) {
    if(menu_.open) {
        if(k==VK_TAB) {close_menu();}
        else if(menu_key(k,l)) return true;
    }
    const bool repeat=(l&(1ll<<30))!=0;
    if(k==VK_ESCAPE) {
        if(repeat)return true;
        if(dialog_!=Dialog::None) dialog(Dialog::None);
        else if(pending())command(Command::Deny,main_);
        else if(mode_!=Mode::View)set_mode(Mode::View);
        else if(fullscreen_)toggle_full();
        else if(page_!=Page::Home)command(Command::Home,main_);
        else if(preview_)command(Command::Preview,main_);
        else if(stats_){stats_=false;repaint();}
        else if(!live() && snap_.state!=State::Idle)stop();
        return true;
    }
    if(k==VK_F6 && live()) {if(!repeat){set_mode(Mode::View);focus_step(1);}return true;}
    if(k==VK_F11 && viewer() && dialog_==Dialog::None){if(!repeat)toggle_full();return true;}
    if(!from_edit && mode_==Mode::Control && dialog_==Dialog::None && viewer()) {
        return control_key(WM_KEYDOWN,k,l);
    }
    if(k==VK_TAB) {focus_step(key_down(VK_SHIFT)?-1:1);return true;}
    if(!from_edit && k==L'C' && key_down(VK_CONTROL) && request_code_ready()) {
        if(!repeat)command(Command::CopyCode,main_);
        return true;
    }
    if(from_edit) {
        if(k==L'A' && key_down(VK_CONTROL)) {SendMessageW(GetFocus(),EM_SETSEL,0,-1);return true;}
        if(k!=VK_RETURN || composing_)return false;
        if(!repeat) {
            if(GetFocus()==code_)command(Command::Join,main_);
            else if(GetFocus()==entry_)confirm();
            else SetFocus(main_.hwnd);
        }
        return true;
    }
    if(!repeat && mode_==Mode::Draw && key_down(VK_CONTROL) && (k==L'Z' || k==L'Y')) {
        emit_ink(k==L'Z'?InkOp::Undo:InkOp::Redo);return true;
    }
    if((k==VK_SPACE || k==VK_RETURN) && main_.focus!=Command::None && main_.keyboard) {
        const auto* a=main_.find(main_.focus);
        if(!repeat && a && a->enabled)command(a->cmd,main_);
        return true;
    }
    return false;
}
LRESULT CALLBACK Shell::edit(HWND h,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR data) {
    auto* self=reinterpret_cast<Shell*>(data);
    if(h==self->out_code_ || h==self->code_) {
        const bool ctrl=key_down(VK_CONTROL);
        if(h==self->code_) {
            // Validate before EDIT can reduce a multiline or overlong paste to four digits.
            if(msg==WM_PASTE || (msg==WM_KEYDOWN &&
               ((ctrl && w==L'V') || (w==VK_INSERT && key_down(VK_SHIFT))))) {
                if(msg==WM_PASTE || !(l&(1ll<<30)))self->paste_request_code();
                return 0;
            }
            if(msg==WM_CHAR && w==22)return 0; // Ctrl+V was handled in WM_KEYDOWN.
        }
        const bool cut=msg==WM_CUT || (msg==WM_KEYDOWN &&
            ((ctrl && w==L'X') || (w==VK_DELETE && key_down(VK_SHIFT))));
        const bool copy=msg==WM_COPY || (msg==WM_KEYDOWN && ctrl && (w==L'C' || w==VK_INSERT));
        if(cut || copy) {
            if(h==self->out_code_) {
                // The normal button and keyboard/context-menu copy must recheck expiry alike.
                if(copy)self->command(Command::CopyCode,self->main_);
                return 0;
            }
            DWORD a=0,b=0;
            SendMessageW(h,EM_GETSEL,reinterpret_cast<WPARAM>(&a),reinterpret_cast<LPARAM>(&b));
            const auto value=input_text(h);
            if(b>a && b<=value.size() &&
               self->code_clipboard_.write(self->main_.hwnd,std::wstring_view(value).substr(a,b-a)) &&
               cut && h==self->code_) SendMessageW(h,EM_REPLACESEL,TRUE,reinterpret_cast<LPARAM>(L""));
            return 0;
        }
        if(msg==WM_CHAR && (w==3 || w==24))return 0;
    }
    if(msg==WM_IME_STARTCOMPOSITION)self->composing_=true;
    if(msg==WM_IME_ENDCOMPOSITION || msg==WM_KILLFOCUS)self->composing_=false;
    if(msg==WM_KEYDOWN && self->key(w,l,true))return 0;
    if(msg==WM_CHAR && (w==L'\r' || w==L'\t' || w==27 || w==1))return 0;
    if(msg==WM_SETFOCUS || msg==WM_KILLFOCUS) {
        if(msg==WM_SETFOCUS && self->menu_.open) self->close_menu();
        self->main_.focus=Command::None;self->main_.invalidate();
    }
    if(msg==WM_NCDESTROY)RemoveWindowSubclass(h,edit,1);
    return DefSubclassProc(h,msg,w,l);
}
LRESULT CALLBACK Shell::window(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
    auto* self=reinterpret_cast<Shell*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if(msg==WM_NCCREATE) {
        self=static_cast<Shell*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        if(!self->main_.hwnd)self->main_.hwnd=hwnd;
        else if(!self->hud_.hwnd)self->hud_.hwnd=hwnd;
        else if(!self->overlay_)self->overlay_=hwnd;
        else if(!self->menu_.hwnd)self->menu_.hwnd=hwnd;
    }
    if(!self)return DefWindowProcW(hwnd,msg,w,l);
    if(msg==WM_NCDESTROY)SetWindowLongPtrW(hwnd,GWLP_USERDATA,0);
    try {return self->message(hwnd,msg,w,l);}
    catch(...) { // Never unwind through user32.
        if(self->main_.hwnd) PostMessageW(self->main_.hwnd,WM_CLOSE,0,0);
        return 0;
    }
}

LRESULT Shell::message(HWND hwnd,UINT msg,WPARAM w,LPARAM l) {
    if(hwnd==menu_.hwnd)return menu_message(msg,w,l);
    const bool main=hwnd==main_.hwnd;
    const bool layer=hwnd==overlay_;
    auto& s=main?main_:hud_;
    if(msg==WM_DESTROY && main){WTSUnRegisterSessionNotification(hwnd);PostQuitMessage(0);return 0;}
    if(destroying_)return DefWindowProcW(hwnd,msg,w,l);
    if(msg==WM_CLOSE) {
        if(main)dispose();
        else stop();
        return 0;
    }
    if(msg==WM_HOTKEY && w==escape_id) {stop();return 0;}
    if(msg==WM_CANCELMODE || msg==WM_CAPTURECHANGED) {
        if(pointer_hwnd_==hwnd)cancel_stroke();
        if(main && (remote_buttons_ || (msg==WM_CANCELMODE && holding_input())))release_input();
        if(!layer) {s.press=Command::None;s.invalidate();}
    }
    if(msg==WM_ERASEBKGND)return 1;
    if(msg==WM_MOUSEMOVE && pending_stroke_ && pointer_hwnd_==hwnd && !(w&MK_LBUTTON)) {
        cancel_stroke();return 0;
    }
    if(layer) {
        if(msg==WM_NCHITTEST)return mode_==Mode::Draw?HTCLIENT:HTTRANSPARENT;
        if(msg==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
        if(msg==WM_SETCURSOR){SetCursor(LoadCursorW(nullptr,IDC_CROSS));return TRUE;}
        if(msg==WM_MOUSEMOVE || msg==WM_LBUTTONDOWN || msg==WM_LBUTTONUP || msg==WM_RBUTTONDOWN) {
            if((msg==WM_LBUTTONDOWN || msg==WM_RBUTTONDOWN) && menu_.open) close_menu();
            gesture(hwnd,msg,{static_cast<float>(GET_X_LPARAM(l)),static_cast<float>(GET_Y_LPARAM(l))});
            return 0;
        }
        return DefWindowProcW(hwnd,msg,w,l);
    }
    switch(msg) {
    case WM_CREATE:
        if(main) session_watch_=WTSRegisterSessionNotification(hwnd,NOTIFY_FOR_THIS_SESSION)!=FALSE;
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};BeginPaint(hwnd,&ps);
        if(graphics_.d2d && code_)paint(hwnd);
        EndPaint(hwnd,&ps);return 0;
    }
    case WM_TIMER:if(main && w==timer_id){tick();return 0;}break;
    case WM_APP+1:if(main){tick();return 0;}break;
    case input_detail::hud_avoid_message: {
        // The guard waits briefly for this one layout change. Do not call the
        // engine, activate a window, change z-order, or hide the Stop control.
        if(hwnd!=hud_.hwnd || !host() || !snap_.session || !w || w!=snap_.monitor ||
           !snap_.permissions.view || !snap_.permissions.mouse || !hot_ || !session_watch_ ||
           !hud_ok_ || !restricted_ || hud_errors_ || switching_ || draining_ || stopping_ ||
           in_tick_ || menu_.open || dialog_!=Dialog::None || mode_==Mode::Draw ||
           pending_stroke_ || hud_.press!=Command::None || GetCapture())return 0;
        RECT bar{},next{};
        POINT request{},cursor{};
        MONITORINFO info{sizeof(info)};
        DWORD affinity{};
        constexpr LONG_PTR styles=WS_EX_TOPMOST|WS_EX_NOACTIVATE;
        if((InSendMessageEx(nullptr)&(ISMEX_SEND|ISMEX_REPLIED))!=ISMEX_SEND ||
           !IsWindowVisible(hwnd) || IsIconic(hwnd) || !IsWindowEnabled(hwnd) ||
           (GetWindowLongPtrW(hwnd,GWL_EXSTYLE)&styles)!=styles ||
           !GetWindowDisplayAffinity(hwnd,&affinity) || affinity!=0x11 ||
           !GetWindowRect(hwnd,&bar) ||
           !GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONULL),&info) ||
           !EqualRect(&info.rcMonitor,&host_rect_) ||
           !input_detail::unpack_hud_point(host_rect_,l,input_detail::hud_tick(),request) ||
           WindowFromPoint(request)!=hwnd || !GetCursorPos(&cursor) ||
           !input_detail::hud_destination(host_rect_,info.rcWork,bar,request,cursor,next) ||
           (InSendMessageEx(nullptr)&ISMEX_REPLIED))return 0;
        if(!SetWindowPos(hwnd,nullptr,next.left,next.top,0,0,
                         SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOOWNERZORDER))return 0;
        return GetWindowRect(hwnd,&bar) && EqualRect(&bar,&next);
    }
    case WM_MOUSEACTIVATE:if(!main)return MA_NOACTIVATE;break;
    case WM_GETMINMAXINFO:if(main && !fullscreen_) {
        auto* lim=reinterpret_cast<MINMAXINFO*>(l);
        const int d=static_cast<int>(GetDpiForWindow(hwnd));
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&mi);
        lim->ptMinTrackSize.x=std::min<int>(mi.rcWork.right-mi.rcWork.left,MulDiv(790,d,96));
        lim->ptMinTrackSize.y=std::min<int>(mi.rcWork.bottom-mi.rcWork.top,MulDiv(560,d,96));
        return 0;
    }break;
    case WM_NCLBUTTONDOWN:case WM_NCRBUTTONDOWN:case WM_ENTERSIZEMOVE:case WM_MOVE:
        if(main && menu_.open) close_menu();
        if(main && msg!=WM_MOVE && holding_input())release_input();
        break;
    case WM_SIZE:
        if(main && menu_.open) close_menu();
        if(main && w==SIZE_MINIMIZED && preview_) {
            preview_=false;engine_.preview(0);presented_.reset();
            snap_.frame.reset();main_.paint.clear_video();
        }
        if(main && (w==SIZE_MINIMIZED || live())) {cancel_stroke();clear_viewport();}
        s.invalidate();return 0;
    case WM_DPICHANGED:
        if(menu_.open) close_menu();
        if(main && viewer()){cancel_stroke();clear_viewport();}
        if(main && !fullscreen_) {
            const auto r=*reinterpret_cast<RECT*>(l);
            SetWindowPos(hwnd,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,
                         SWP_NOZORDER|SWP_NOACTIVATE);
        }
        s.invalidate();return 0;
    case WM_SETTINGCHANGE:case WM_THEMECHANGED:
        if(main && code_)appearance();
        break;
    case WM_DISPLAYCHANGE:case WM_POWERBROADCAST:case WM_WTSSESSION_CHANGE:
        if(menu_.open) close_menu();
        if(main && code_ && (msg==WM_DISPLAYCHANGE || (msg==WM_POWERBROADCAST &&
            (w==PBT_APMSUSPEND || w==PBT_APMRESUMEAUTOMATIC)) || (msg==WM_WTSSESSION_CHANGE &&
            (w==WTS_SESSION_LOCK || w==WTS_SESSION_LOGOFF || w==WTS_CONSOLE_DISCONNECT ||
             w==WTS_REMOTE_DISCONNECT)))) {
            if(live() || pending() || verifying() || preview_ || snap_.state==State::Listening ||
               snap_.state==State::Connecting || snap_.state==State::Waiting)stop();
            if(msg==WM_DISPLAYCHANGE || (msg==WM_POWERBROADCAST && w==PBT_APMRESUMEAUTOMATIC))
                refresh_monitors();
            s.invalidate();
        }
        if(msg==WM_POWERBROADCAST)return TRUE;
        break;
    case WM_QUERYENDSESSION:case WM_ENDSESSION:if(main)stop();return TRUE;
    case WM_ACTIVATE:
        if(main && LOWORD(w)==WA_INACTIVE && menu_.open && !menu_.opening && !menu_.activatable)
            close_menu();
        break;
    case WM_ACTIVATEAPP:
        if(main && !w) {
            close_menu();cancel_stroke();
            if(mode_==Mode::Control)set_mode(Mode::View);
            else if(holding_input())release_input();
        }
        break;
    case WM_KILLFOCUS:
        if(main) {
            if(mode_==Mode::Control && dialog_==Dialog::None)set_mode(Mode::View);
            else if(holding_input())release_input();
        }
        break;
    case WM_COMMAND:
        if(main && HIWORD(w)==EN_CHANGE && reinterpret_cast<HWND>(l)==code_) {
            if(accepting_code())notice_.clear();
            main_.invalidate();
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT:case WM_CTLCOLORSTATIC:
        if(edit_brush_) {
            auto dc=reinterpret_cast<HDC>(w);
            SetBkColor(dc,colorref(theme_.surface));SetTextColor(dc,colorref(theme_.fg));
            return reinterpret_cast<LRESULT>(edit_brush_);
        }break;
    case WM_SETCURSOR:
        if(LOWORD(l)==HTCLIENT) {
            const auto a=s.find(s.pointer);
            const auto cur=a && a->enabled?IDC_HAND:main && mode_==Mode::Draw &&
                video_area_.contains(s.pointer)?IDC_CROSS:IDC_ARROW;
            SetCursor(LoadCursorW(nullptr,cur));return TRUE;
        }break;
    case WM_MOUSELEAVE:s.tracking=false;s.hover=Command::None;s.pointer={-1,-1};s.invalidate();return 0;
    case WM_MOUSEMOVE:case WM_LBUTTONDOWN:case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:case WM_RBUTTONUP:case WM_MBUTTONDOWN:case WM_MBUTTONUP:
    case WM_LBUTTONDBLCLK:case WM_RBUTTONDBLCLK:case WM_MBUTTONDBLCLK:
    case WM_MOUSEWHEEL:case WM_MOUSEHWHEEL: {
        POINT client{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        if(msg==WM_MOUSEWHEEL || msg==WM_MOUSEHWHEEL) {
            if(msg==WM_MOUSEWHEEL && menu_.open) {
                const float delta=-static_cast<float>(GET_WHEEL_DELTA_WPARAM(w))/120.f*42.f;
                if(menu_.scroll_by(delta)) InvalidateRect(menu_.hwnd,nullptr,FALSE);
                return 0;
            }
            if(!ScreenToClient(hwnd,&client)) {
                if(main && remote_buttons_)release_input();
                return 0;
            }
        }
        const Point pixels{px(client.x),px(client.y)};
        const Point p{pixels.x/s.scale,pixels.y/s.scale};
        s.pointer=p;
        if(!s.tracking) {
            TRACKMOUSEEVENT t{sizeof(t),TME_LEAVE,hwnd,0};
            s.tracking=TrackMouseEvent(&t)!=FALSE;
        }
        const auto* a=s.find(p);
        const auto hit=a?a->cmd:Command::None;
        const bool enabled=a && a->enabled;
        if(hit!=s.hover) {s.hover=hit;last_hover_=GetTickCount64();s.invalidate();}
        if((msg==WM_LBUTTONDOWN || msg==WM_RBUTTONDOWN) && menu_.open) {
            const bool same_trigger=(msg==WM_LBUTTONDOWN && menu_.owner==hwnd &&
                                     hit==menu_.cmd && hit!=Command::None);
            close_menu();
            if(same_trigger || (main && mode_==Mode::Control && !a))return 0;
        }
        if(msg==WM_LBUTTONDOWN) {
            s.keyboard=false;s.focus=Command::None;
            if(main)SetFocus(hwnd);
        }
        if(main && pending_stroke_ && pointer_hwnd_==hwnd) {gesture(hwnd,msg,p);return 0;}
        if(main && remote_buttons_) {control_mouse(msg,w,pixels);return 0;}
        if(msg==WM_LBUTTONDOWN && enabled) {
            s.press=hit;SetCapture(hwnd);s.invalidate();return 0;
        }
        if(msg==WM_LBUTTONUP && s.press!=Command::None) {
            const auto old=s.press;s.press=Command::None;
            if(GetCapture()==hwnd)ReleaseCapture();
            s.invalidate();
            if(enabled && old==hit)command(hit,s);
            return 0;
        }
        if(a || !main || s.press!=Command::None || dialog_!=Dialog::None || menu_.open || !viewer())return 0;
        if(mode_==Mode::Control)control_mouse(msg,w,pixels);
        else if(mode_==Mode::Draw && video_area_.contains(p) && !over_video_controls(p))
            gesture(hwnd,msg,p);
        return 0;
    }
    case WM_KEYDOWN:if(main && key(w,l,false))return 0;break;
    case WM_KEYUP:if(main && control_key(msg,w,l))return 0;break;
    case WM_SYSKEYDOWN:case WM_SYSKEYUP:
        if(main && mode_==Mode::Control && holding_input())release_input();
        break;
    case WM_IME_STARTCOMPOSITION:
        if(main && shown_control_ && remote_allowed() && snap_.permissions.keyboard) {
            release_input();ime_=true;
        }break;
    case WM_IME_COMPOSITION:
        if(main && ime_ && shown_control_ && remote_allowed() && snap_.permissions.keyboard && (l&GCS_RESULTSTR)) {
            if(auto ctx=ImmGetContext(hwnd)) {
                const auto n=ImmGetCompositionStringW(ctx,GCS_RESULTSTR,nullptr,0);
                if(n>0 && n<=128 && n%2==0) {
                    std::wstring stext(static_cast<size_t>(n)/sizeof(wchar_t),L'\0');
                    if(ImmGetCompositionStringW(ctx,GCS_RESULTSTR,stext.data(),static_cast<DWORD>(n))==n)
                        control_text(stext);
                }
                ImmReleaseContext(hwnd,ctx);
            }
            return 0;
        } break;
    case WM_IME_ENDCOMPOSITION:ime_=false;break;
    default:break;
    }
    return DefWindowProcW(hwnd,msg,w,l);
}
} // namespace sher::ui
