#include "ui/shell.h"
#include "ui/viewer_input.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <utility>

namespace sher::ui {
namespace {
constexpr auto center=DWRITE_TEXT_ALIGNMENT_CENTER;
constexpr auto right=DWRITE_TEXT_ALIGNMENT_TRAILING;
constexpr auto left=DWRITE_TEXT_ALIGNMENT_LEADING;
float estimate(std::wstring_view text,float size) {
    float value=0;
    for(auto ch:text) value+=ch>=0x3000?1.f:ch==L' '?.31f:ch>=L'A' && ch<=L'Z'?.69f:.52f;
    return value*size;
}
void card(Canvas& c,Rect r,const Theme& t) {
    c.fill(box(r.l,r.t+2,r.w(),r.h()),0x051C23,17,.035f);
    c.fill(r,t.card,17);c.border(r,t.line,17);
}
Rect pad(Rect r,float x,float y) {return {r.l+x,r.t+y,r.r-x,r.b-y};}
std::wstring number(double value,std::wstring_view suffix,int places=1) {
    if(value<0 || !std::isfinite(value))return L"—";
    wchar_t buf[64]{};
    swprintf_s(buf,L"%.*f",places,value);
    return std::wstring(buf)+str(suffix);
}
std::wstring countdown(int n) {
    if(n<=0)return L"00:00";
    wchar_t s[32]{};swprintf_s(s,L"%02d:%02d",n/60,n%60);return s;
}
}
void Shell::action(Canvas& c,Surface& s,Command id,Rect r,std::wstring_view label,
                   Icon icon,Variant v,bool enabled,std::wstring_view hint,bool dropdown) {
    const auto& t=theme_;
    const bool open=menu_open(id,s.hwnd) && enabled;
    const bool hover=s.hover==id && enabled;
    const bool pressed=s.press==id && hover;
    const bool focus=s.focus==id && s.keyboard;
    const bool primary=v==Variant::Primary || v==Variant::Active;
    const bool selected=v==Variant::Selected;
    const bool danger=v==Variant::Danger;
    const bool ghost=v==Variant::Ghost;
    const bool outline=v==Variant::Outline;
    const bool nav_row=dropdown && (id==Command::Help || id==Command::History ||
        (static_cast<int>(id)>=static_cast<int>(Command::Device0) &&
         static_cast<int>(id)<=static_cast<int>(Command::Device4)));
    Color bg=primary?t.brand:danger?t.danger_soft:(selected || (open && !outline))?t.soft:outline?t.card:t.surface;
    Color fg=primary?0xFFFFFF:danger?t.danger:(selected || (open && !outline))?t.accent:t.fg;
    if(!enabled) {bg=t.surface;fg=t.light;}
    if(!ghost || hover || focus || open) c.fill(r,bg,9);
    if(hover && !open)c.fill(r,primary?0xFFFFFF:t.fg,9,pressed?.14f:.065f);
    if(open) c.border(r,t.accent,9,1.5f,.9f);
    else if(outline || selected) {
        const Color bc=selected?t.accent:hover?t.accent:t.line;
        const float bo=selected?.65f:hover?.45f:1.f;
        c.border(r,bc,9,1,bo);
    }
    if(focus) c.border(pad(r,-2.5f,-2.5f),t.accent,11,2);
    const bool just=label.empty();
    const float side=r.h()<=32?16.f:r.h()>45?21.f:19.f;
    const float top=(r.t+r.b-side)*.5f;
    const float text_size=r.h()>45?15.5f:r.h()>=36?14.f:13.f;
    const float add=icon==Icon::None?0:side+8;
    const float arrow=dropdown?20.f:0;
    const float width=std::max(1.f,r.w()-16-add-arrow);
    const float lw=std::min(width,estimate(label,text_size)+3);
    float x=dropdown?r.l+11:r.l+(r.w()-lw-add)*.5f;
    if(just)x=(r.l+r.r-side)*.5f;
    if(icon!=Icon::None) {
        const auto glyph=box(x,top,side,side);
        if(id==Command::Style && enabled) {
            c.circle({x+side*.5f,top+side*.5f},side*.41f,tool_.color);
            c.ring({x+side*.5f,top+side*.5f},side*.41f,t.line,1);
        }else c.icon(icon,glyph,fg);
        x+=add;
    }
    if(!just) {
        const bool centered=icon==Icon::None && !dropdown;
        const Rect text_rect=centered?pad(r,6,0):Rect{x,r.t,r.r-7-arrow,r.b};
        c.text(label,text_rect,text_size,fg,!dropdown,centered?center:left);
    }
    if(dropdown) {
        const Icon chev=nav_row?Icon::ChevronRight:open?Icon::Collapse:Icon::Down;
        const Color chev_col=open?t.accent:(primary || selected || danger)?fg:(hover?t.fg:t.light);
        c.icon(chev,box(r.r-24,(r.t+r.b-15)*.5f,15,15),chev_col);
    }
    if(!enabled)c.fill(r,t.card,9,.34f);
    s.actions.push_back({id,r,enabled,hint.empty()?str(label):str(hint)});
}
void Shell::heading(Canvas& c,Rect r,Icon glyph,std::wstring_view label) {
    c.fill(box(r.l,r.t,40,40),theme_.soft,12);c.icon(glyph,box(r.l+8,r.t+8,24,24),theme_.accent);
    c.text(label,{r.l+53,r.t,r.r,r.t+40},21,theme_.fg,true);
}
void Shell::toggle(Canvas& c,Surface& s,Command id,Rect r,std::wstring_view title,
                   std::wstring_view desc,bool checked,bool enabled) {
    const auto& t=theme_;
    if(s.hover==id && enabled)c.fill(r,t.surface,9);
    if(s.focus==id && s.keyboard)c.border(r,t.accent,9,1.5f);
    const float x=r.l+8,y=(r.t+r.b)*.5f;
    c.text(title,box(x,y-21,r.w()-72,23),15,enabled?t.fg:t.light,true);
    c.text(desc,box(x,y+1,r.w()-72,19),12.5f,t.light);
    auto sw=box(r.r-49,y-11,40,22);
    c.fill(sw,checked?t.brand:t.line,11);
    c.circle({sw.l+(checked?29.f:11.f),y},8.f,checked?0xFFFFFF:t.card);
    s.actions.push_back({id,r,enabled,str(title)});
}
void Shell::dashboard(Canvas& c,Surface& s) {
    const auto& t=theme_;
    const float width=std::min(1000.f,s.w-64.f),x=(s.w-width)*.5f;
    const float h=std::min(495.f,s.h-154.f);
    const float y=80+(s.h-80-48-h)*.5f;
    const Rect body=box(x,y,width,h);
    c.fill(box(0,0,s.w,72),t.card);
    c.line({0,71.5f},{s.w,71.5f},t.line);
    c.fill(box(x,17,38,38),t.brand,11);c.icon(Icon::Logo,box(x+5,22,28,28),0xFFFFFF);
    c.text(L"SherScreen",box(x+50,11,132,49),24,t.fg,true);
    c.fill(box(x+181,25,40,22),t.soft,6);
    c.text(L"PRO",box(x+181,24,40,23),11.5f,t.accent,true,center);
    const bool nav=page_!=Page::Home && !host() && !pending();
    const bool busy=snap_.state!=State::Idle && snap_.state!=State::Error;
    const float b=body.r;
    if(!busy && page_==Page::Home)
        c.text(tr(L"同じLANでもインターネットが必要です",L"Internet required, even on a LAN"),
               box(x+231,17,width-493,38),13.f,t.light,false,center);
    // The live audio indicator reflects the granted state, not unapplied edits.
    // Keep the control warning visible even if the audio endpoint fails.
    if(host() && !draining_ && (snap_.permissions.audio || snap_.audio_failed)) {
        const auto failed=snap_.audio_failed;
        c.text(failed?tr(L"音声エラー：出力先を確認",L"Audio error: check output"):
                      tr(L"PCの音声を共有中",L"Sharing PC audio"),
               box(x+231,17,width-493,38),13.5f,failed?t.danger:t.accent,true,center);
    }
    const float status_x=b-255;
    const bool warn=page_==Page::Home && show_connection_error();
    const auto status_color=host()||pending()||warn?t.danger:busy?t.accent:t.light;
    c.circle({status_x+13,36},4,status_color);
    c.text(state_name(),box(status_x+25,16,108,40),14,status_color,true);
    if(host())
        action(c,s,Command::Stop,box(b-121,17,121,38),tr(L"共有を停止",L"Stop"),
               Icon::Stop,Variant::Danger,true);
    else if(pending())
        c.text(countdown(snap_.remaining_seconds),
               box(b-118,17,118,38),16,snap_.remaining_seconds<=10?t.danger:t.accent,true,right,true);
    else action(c,s,nav?Command::Home:Command::Settings,box(b-118,17,118,38),
               nav?tr(L"戻る",L"Back"):tr(L"設定",L"Settings"),nav?Icon::Back:Icon::Settings,
               Variant::Outline,!busy);
    if(verifying()) {
        // A legacy manual-verification state must fail closed.
        // No matching action and no grant actions on this path, only cancel.
        card(c,body,t);
        c.text(tr(L"この接続方法には対応していません",L"This connection method is not supported"),
               box(x,body.t+93,width,40),20,t.fg,true,center);
        c.text(tr(L"両方のPCを最新版に更新し、新しいコードでやり直してください。",
                  L"Update both PCs and use a new request code."),
               box(x,body.t+151,width,32),14,t.light,false,center);
        action(c,s,Command::Stop,box(x+(width-230)*.5f,body.b-106,230,46),
               tr(L"接続を中止",L"Cancel connection"),Icon::Close,Variant::Danger);
    }
    else if(host() || pending())consent(c,s,body);
    else if(page_==Page::Settings)settings(c,s,body);
    else if(page_!=Page::Home)devices(c,s,body);
    else home(c,s,body);
    const auto message=!notice_.empty()?notice_:warn?connection_error():
        host()?(hot_?str(tr(L"緊急停止：Ctrl + Alt + Esc",L"Emergency stop: Ctrl + Alt + Esc")):
                     str(tr(L"緊急キーなし。共有バーから停止してください",L"No hotkey. Use Stop on the sharing bar."))):
        pending()?str(tr(L"4桁のコードだけでは相手の本人確認はできません。心当たりのないリクエストは拒否してください。",
                         L"A code cannot prove who the viewer is. Decline unexpected requests.")):
        str(tr(L"共有する人が許可するまで、画面も音声も送信されません",L"No screen or sound is sent until the host approves."));
    const float foot=std::min(body.b+12,s.h-40);
    c.icon(warn?Icon::Info:Icon::Shield,box(x+1,foot+5,18,18),warn?t.danger:t.accent);
    c.text(message,box(x+26,foot,width-26,28),13.5f,warn?t.danger:t.light);
    if(host() && stats_)statistics(c,s);
}
void Shell::home(Canvas& c,Surface& s,Rect r) {
    const auto& t=theme_;
    const bool listen=snap_.state==State::Listening;
    const bool wait=snap_.state==State::Connecting || snap_.state==State::Waiting;
    const bool retry=show_connection_error();
    const bool blocked=retry && snap_.direct_unavailable;
    const bool usable=request_code_ready();
    const float w=(r.w()-20)*.5f;
    const auto a=box(r.l,r.t,w,r.h()),b=box(a.r+20,r.t,w,r.h());
    card(c,a,t);card(c,b,t);
    const auto l=pad(a,24,22),z=pad(b,24,22);
    heading(c,l,Icon::Display,tr(L"画面を共有する",L"Share your screen"));
    action(c,s,Command::Monitor,box(l.l,l.t+59,l.w(),42),monitor_label(selected_),Icon::Display,
           Variant::Outline,!wait && !monitors_.empty(),{},true);
    const Rect preview{l.l,l.t+113,l.r,l.b-105};
    c.fill(preview,preview_?0x081218:t.surface,11);
    if(preview_) {
        const auto& f=snap_.frame;
        if(f && f->width && f->height && f->monitor==selected_) {
            const auto fit=ink::fit(pad(preview,2,2),static_cast<float>(f->width),static_cast<float>(f->height));
            if(!s.paint.video(f,fit))c.text(tr(L"取得できません",L"Preview unavailable"),preview,14,t.light,true,center);
        }else c.text(snap_.message.empty()?tr(L"プレビューを準備中…",L"Preparing preview…"):tr(L"プレビュー取得不可",L"Preview unavailable"),preview,14,0xCBD9E2,true,center);
        action(c,s,Command::Preview,box(preview.r-40,preview.t+8,32,32),L"",Icon::Close,
               Variant::Normal,true,tr(L"プレビューを停止",L"Stop preview"));
    }else{
        const auto mid=(preview.l+preview.r)*.5f;const auto ty=(preview.t+preview.b)*.5f;
        c.icon(Icon::Display,box(mid-21,ty-47,42,42),t.light);
        if(!listen && !wait)
            action(c,s,Command::Preview,box(mid-104,ty+4,208,36),tr(L"この画面をプレビュー",L"Preview this display"),
                   Icon::View,Variant::Outline,selected_!=0);
        else c.text(tr(L"まだ画面は送信されていません",L"No video is being sent."),box(preview.l,ty+3,preview.w(),34),
                    14,t.light,false,center);
    }
    action(c,s,Command::Quality,box(l.l,l.b-96,l.w(),36),quality(),Icon::Settings,Variant::Ghost,!wait,{},true);
    if(listen) {
        action(c,s,Command::Stop,box(l.l,l.b-48,l.w(),48),
               usable?tr(L"リクエストコードを取り消す",L"Cancel request code"):
                      tr(L"最初の画面に戻る",L"Back to start"),
               usable?Icon::Stop:Icon::Back,usable?Variant::Danger:Variant::Outline);
    }else if(wait) {
        // No duplicate, disabled "create" buttons while we are already connecting.
        c.icon(Icon::Shield,box(l.l,l.b-32,18,18),t.accent);
        c.text(tr(L"共有する人の承認が必要です",L"The host must approve your request."),
               box(l.l+25,l.b-48,l.w()-25,48),13.5f,t.light);
    }else {
        action(c,s,Command::Listen,box(l.l,l.b-48,l.w(),48),
               tr(L"リクエストコードを生成",L"Generate request code"),
               Icon::Shield,Variant::Primary,selected_!=0 && accepting_code());
    }

    if(listen) {
        heading(c,z,Icon::Shield,usable?tr(L"リクエスト待ち",L"Waiting for a request"):
                                         tr(L"有効期限が切れました",L"Time expired"));
        c.text(tr(L"リクエストコード",L"Request code"),box(z.l,z.t+58,z.w()-74,25),14,t.fg,true);
        c.text(usable?countdown(snap_.remaining_seconds):L"00:00",box(z.r-72,z.t+58,72,25),
               15,snap_.remaining_seconds<=10?t.danger:t.accent,true,right,true);
        const auto out=box(z.l,z.t+91,z.w(),48);
        c.fill(out,t.surface,9);c.border(out,GetFocus()==out_code_?t.accent:t.line,9);
        if(usable)edit_rect(out_code_,out,true);
        else c.text(tr(L"新しいコードを生成してください",L"Generate a new request code."),pad(out,12,0),14,t.light);
        action(c,s,Command::CopyCode,box(z.l,z.t+151,z.w(),46),
               tr(L"リクエストコードをコピー",L"Copy request code"),
               Icon::Copy,Variant::Primary,usable);
        c.line({z.l,z.t+216},{z.r,z.t+216},t.line);
        if(!usable) {
            c.text(tr(L"期限切れのコードは使えません",L"Expired codes cannot be reused."),
                   box(z.l,z.t+230,z.w(),26),15,t.fg,true);
            c.text(tr(L"「最初の画面に戻る」を選んでやり直してください",L"Select Back to start and try again."),
                   box(z.l,z.t+262,z.w(),24),13,t.light);
            return;
        }
        c.text(tr(L"信頼できる相手にだけ渡してください",L"Share privately. One use only."),
               box(z.l,z.t+230,z.w(),26),15,t.fg,true);
        c.text(tr(L"相手が4桁を入力してリクエストを送ります",L"The viewer enters all 4 digits and sends a request."),
               box(z.l,z.t+262,z.w(),24),13.f,t.light);
        c.text(tr(L"届いたら権限を選んで承認します。コードは1回限り",L"Choose permissions and approve when it arrives."),
               box(z.l,z.t+288,z.w(),24),13.f,t.light);
        if(!hot_ || !session_watch_)c.text(tr(L"保護機能が使えないため遠隔操作は無効です",
            L"Remote input disabled: safeguard unavailable."),box(z.l,z.b-31,z.w(),28),13,t.danger);
        return;
    }
    if(wait) {
        const bool approval=snap_.state==State::Waiting;
        heading(c,z,Icon::Network,snap_.host?tr(L"共有の準備",L"Preparing to share"):tr(L"接続の準備",L"Joining a session"));
        std::wstring_view title,detail;
        if(approval) {
            title=tr(L"共有側の承認待ち",L"Waiting for the host");
            detail=tr(L"共有側が画面と許可する操作を選んでいます",L"The host chooses a display and permissions.");
        }else switch(snap_.phase) {
        case ConnectPhase::Signaling:
            title=snap_.host?tr(L"リクエストコードを生成中",L"Generating request code"):
                             tr(L"相手を検索中",L"Finding the host");
            detail=tr(L"コードで接続先を確認中です。ログインは不要です",L"Checking the code. No sign-in required.");
            break;
        case ConnectPhase::Direct:
            title=tr(L"直接接続を試行中",L"Trying direct P2P");
            detail=tr(L"相手の端末と直接通信できるか確認しています",L"Checking the direct link between both PCs.");
            break;
        case ConnectPhase::Relay:
            title=tr(L"暗号化中継を試行中",L"Trying encrypted relay");
            detail=tr(L"中継経路を確認しています",L"Checking the relay route.");
            break;
        case ConnectPhase::Authenticating:
            title=tr(L"接続を検証中",L"Securing the connection");
            detail=tr(L"端末間の暗号化通信を確認しています",L"Checking the encrypted connection.");
            break;
        default:
            title=tr(L"接続を準備中",L"Preparing the connection");
            detail=tr(L"しばらくお待ちください",L"Please wait.");
            break;
        }
        const float mid=(z.l+z.r)*.5f;
        c.fill(box(mid-31,z.t+77,62,62),t.soft,20);
        c.icon(approval || snap_.phase==ConnectPhase::Authenticating?Icon::Shield:Icon::Network,
               box(mid-17,z.t+91,34,34),t.accent);
        c.text(title,box(z.l,z.t+152,z.w(),34),20,t.fg,true,center);
        c.text(detail,box(z.l,z.t+191,z.w(),26),13.5f,t.light,false,center);
        c.text(tr(L"まだ共有は始まっていません",L"No screen sharing yet."),
               box(z.l,z.t+219,z.w(),26),13.5f,t.light,false,center);
        if(approval)c.text(countdown(snap_.remaining_seconds),
                           box(z.l,z.t+255,z.w(),32),18,snap_.remaining_seconds<=10?t.danger:t.accent,true,center,true);
        action(c,s,Command::Stop,box(z.l,z.b-48,z.w(),48),tr(L"キャンセル",L"Cancel"),Icon::Close,Variant::Danger);
        return;
    }
    heading(c,z,Icon::Join,tr(L"相手の画面を見る",L"View a screen"));
    const bool available=internet_code_available_;
    const auto code=input_text(code_);
    const bool valid=valid_request_code(code);
    const bool invalid=!valid && (code.size()>=4 || code.find_first_not_of(L"0123456789")!=code.npos);
    c.text(tr(L"リクエストコードを入力",L"Enter request code"),
           box(z.l,z.t+58,z.w()-106,25),14,t.fg,true);
    c.text(tr(L"半角数字4桁",L"4 digits (0–9)"),box(z.r-102,z.t+58,102,25),13,
           invalid?t.danger:t.light,false,right);
    const auto field=box(z.l,z.t+91,z.w(),48);
    c.fill(field,t.surface,9);
    c.border(field,invalid?t.danger:GetFocus()==code_?t.accent:t.line,9,GetFocus()==code_?1.5f:1);
    if(available)edit_rect(code_,field,accepting_code());
    else {
        edit_rect(code_,{},false);
        c.text(tr(L"コードを利用できません",L"Request codes are unavailable."),
               pad(field,10,0),14,t.light,false,center);
    }
    action(c,s,Command::Join,box(z.l,z.t+151,z.w(),46),
           tr(L"リクエストを送信",L"Send request"),Icon::Join,valid?Variant::Primary:Variant::Outline,accepting_code());
    const float tip_y=z.t+207+(z.h()-372)*.35f;
    c.fill(box(z.l,tip_y,z.w(),82),t.soft,10);
    std::wstring_view title,description,note;
    if(!available) {
        title=tr(L"コードの発行先が利用できません",L"Code service unavailable");
        description=tr(L"同じLAN内でも接続にはコードが必要です",L"Even local connections require a code.");
        note=tr(L"両方のPCを最新版に更新してください",L"Update the app on both PCs.");
    }else if(blocked) {
        title=tr(L"直接接続できませんでした",L"Direct connection failed");
        description=tr(L"回線によってはUDP通信が制限されています",L"Your network may restrict UDP traffic.");
        note=tr(L"別の回線で新しいコードをお試しください",L"Try a new code on a different network.");
    }else {
        title=!retry?tr(L"コードは1回限りです",L"Each code works only once"):
            last_host_?tr(L"新しいコードを生成してください",L"Generate a new request code"):
                       tr(L"相手から新しいコードを受け取ります",L"Ask the host for a new request code");
        description=tr(L"共有する人から受け取った4桁を入力します",L"Enter the 4 digits you received from the host.");
        note=tr(L"リクエストを送信し、共有側の承認を待ちます",L"Send the request and wait for approval.");
    }
    c.text(title,box(z.l+12,tip_y+6,z.w()-24,23),14,t.accent,true);
    c.text(description,box(z.l+12,tip_y+29,z.w()-24,22),12.5f,t.fg);
    c.text(note,box(z.l+12,tip_y+51,z.w()-24,22),12.5f,t.fg);
    const float half=(z.w()-8)*.5f;
    action(c,s,Command::Help,box(z.l,z.b-75,half,42),tr(L"接続方法",L"Setup guide"),
           Icon::Network,Variant::Ghost,true,{},true);
    action(c,s,Command::History,box(z.l+half+8,z.b-75,half,42),tr(L"接続履歴",L"History"),
           Icon::History,Variant::Ghost,true,{},true);
    c.text(tr(L"接続履歴はアプリ終了時に消去されます",L"History clears when you exit."),
           box(z.l+11,z.b-25,z.w()-16,22),12.5f,t.light);
}

void Shell::settings(Canvas& c,Surface& s,Rect r) {
    const auto& t=theme_;
    const float w=(r.w()-20)*.5f;
    const auto a=box(r.l,r.t,w,r.h()),b=box(a.r+20,r.t,w,r.h());
    card(c,a,t);card(c,b,t);
    const auto l=pad(a,24,22),z=pad(b,24,22);
    heading(c,l,Icon::Display,tr(L"画質設定",L"Video settings"));
    const auto& q=config_.quality;
    auto row=[&](Rect area,Command id,float y,std::wstring_view label,std::wstring_view value) {
        c.text(label,box(area.l,area.t+y,area.w(),21),13.5f,t.light,true);
        action(c,s,id,box(area.l,area.t+y+27,area.w(),41),value,Icon::None,Variant::Outline,true,{},true);
    };
    row(l,Command::Size,58,tr(L"最大解像度",L"Resolution limit"),
        q.height?std::to_wstring(q.height)+L"p":str(tr(L"自動",L"Auto")));
    row(l,Command::Rate,141,tr(L"最大フレームレート",L"Frame rate limit"),std::to_wstring(q.fps)+L" FPS");
    row(l,Command::Mode,224,tr(L"映像モード",L"Video mode"),video_mode(q.mode));
    if(q.fps==120) {
        c.text(tr(L"両方のPCで120 Hz以上の画面と対応GPUを推奨",L"Both PCs: 120 Hz+ displays and capable GPUs."),
               box(l.l,l.b-69,l.w(),22),13,t.light);
        c.text(tr(L"1080p・有線LANでの直接接続を推奨します。",L"Try 1080p over a wired P2P connection."),
               box(l.l,l.b-46,l.w(),22),13,t.light);
        c.text(tr(L"中継時や相手が旧版のときは最大60 FPS。",L"Relays and older peers are limited to 60 FPS."),
               box(l.l,l.b-23,l.w(),22),13,t.light);
    }else{
        c.text(tr(L"上限を超える映像は比率を保って縮小します。",L"Videos are scaled to fit the limit."),
               box(l.l,l.b-48,l.w(),23),13,t.light);
        c.text(tr(L"通信状況によって実際の品質は変わります。",L"Actual quality depends on your connection."),
               box(l.l,l.b-25,l.w(),23),13,t.light);
    }
    heading(c,z,Icon::Settings,tr(L"表示と接続",L"Display & connection"));
    const float col=(z.w()-12)*.5f;
    const auto theme=config_.theme==0?tr(L"システム",L"System"):config_.theme==1?tr(L"ライト",L"Light"):tr(L"ダーク",L"Dark");
    row(box(z.l,z.t,col,z.h()),Command::Theme,58,tr(L"テーマ",L"Theme"),theme);
    row(box(z.l+col+12,z.t,col,z.h()),Command::Language,58,tr(L"言語",L"Language"),config_.en?L"English":L"日本語");
    c.line({z.l,z.t+151},{z.r,z.t+151},t.line);
    c.text(tr(L"アプリの更新",L"App updates"),box(z.l,z.t+163,z.w(),27),17,t.fg,true);
    const auto current=str(tr(L"現在のバージョン: ",L"Current version: "))+update::current_label;
    c.text(current,box(z.l,z.t+192,z.w(),20),13,t.light);
    const auto state=update_result_.status;
    using U=update::Status;
    std::wstring summary;
    if(update_job_.valid())summary=str(update_fetch_?tr(L"ダウンロードと署名を確認中…",L"Downloading and verifying…"):
                                                     tr(L"GitHubで最新版を確認中…",L"Checking GitHub…"));
    else if(state==U::Available)summary=str(tr(L"新しいバージョン: ",L"Update available: "))+update_result_.release.label;
    else if(state==U::Current)summary=str(tr(L"最新版です",L"You're up to date"));
    else if(state==U::NoManifest)summary=str(tr(L"署名済みの更新はまだありません",L"No signed update published yet"));
    else if(state==U::Failed)summary=str(tr(L"更新を確認できませんでした",L"Couldn't verify the update"));
    else if(state==U::Downloaded)summary=str(update_result_.portable?
        tr(L"ZIPを展開して最新版を起動してください",L"Extract the ZIP and open the new app"):
        tr(L"確認済み。インストーラーを起動できます",L"Verified. Ready to open the installer"));
    else summary=str(tr(L"GitHub Releasesから取得します",L"Updates come from GitHub Releases"));
    c.text(summary,box(z.l,z.t+215,z.w(),23),13,t.light);
    const auto y=z.t+244;
    const bool ready=update_idle() && !update_job_.valid();
    if(state==U::Available && !update_job_.valid()){
        action(c,s,Command::UpdateSetup,box(z.l,y,col,35),tr(L"更新を取得",L"Get update"),Icon::None,Variant::Primary,ready);
        action(c,s,Command::UpdateZip,box(z.l+col+12,y,col,35),tr(L"ZIP版を取得",L"Get ZIP"),Icon::None,Variant::Outline,ready);
    }else if(state==U::Downloaded && !update_job_.valid()){
        action(c,s,update_result_.portable?Command::UpdateZip:Command::UpdateSetup,box(z.l,y,z.w(),35),
            update_result_.portable?tr(L"保存先を開く",L"Open download folder"):
            tr(L"インストーラーを起動",L"Open installer"),Icon::None,Variant::Primary,ready);
    }else{
        action(c,s,Command::UpdateCheck,box(z.l,y,z.w(),35),tr(L"更新を確認",L"Check for updates"),Icon::None,Variant::Outline,ready);
    }
    action(c,s,Command::Help,box(z.l,z.b-44,z.w(),42),tr(L"接続方法",L"Setup guide"),Icon::Info,Variant::Outline);
}
void Shell::devices(Canvas& c,Surface& s,Rect r) {
    const auto& t=theme_;
    card(c,r,t);r=pad(r,28,24);
    if(page_==Page::Help) {
        heading(c,r,Icon::Network,tr(L"画面共有の手順",L"How to share a screen"));
        const auto row=[&](float y,int n,std::wstring_view title,std::wstring_view body){
            auto top=r.t+y;
            c.fill(box(r.l,top+5,32,32),t.soft,10);
            c.text(std::to_wstring(n),box(r.l,top+5,32,32),17,t.accent,true,center);
            c.text(title,box(r.l+47,top,r.w()-50,25),16,t.fg,true);
            c.text(body,box(r.l+47,top+25,r.w()-50,22),13.5f,t.light);
        };
        row(61,1,tr(L"両方のPCをインターネットに接続",L"Connect both PCs to the Internet"),
            tr(L"同じLANでも、離れた場所でも手順は同じです。コードの発行と照合にはインターネットが必要です。",
               L"Even on the same LAN, both PCs need Internet access to generate and look up the code."));
        row(128,2,tr(L"共有する人が「リクエストコードを生成」を選ぶ",L"The host selects Generate request code"),
            tr(L"共有する画面を選び、表示された4桁を信頼できる相手だけに伝えます。",
               L"Choose the display to share. Give the 4 digits privately to someone you trust."));
        row(195,3,tr(L"見る人が4桁を入力して「リクエストを送信」を選ぶ",L"The viewer enters all 4 digits and selects Send request"),
            tr(L"先頭の0も入力してください。リクエストを送ったら、共有する人の承認を待ちます。",
               L"Include any leading zeroes. Wait for the host to approve your request."));
        row(262,4,tr(L"共有する人が権限を選び「許可して共有を開始」を選ぶ",L"The host chooses permissions and selects Approve and share"),
            tr(L"必要な権限だけオンにします。PCの音声には他のアプリの音も含まれます。心当たりがなければ拒否します。",
               L"Only grant what is needed. PC audio includes other apps. Decline unexpected requests."));
        c.text(tr(L"使用済み・期限切れのコードは使えません。共有する人が新しいコードを生成してください。",
                  L"After a code is used or expires, the host needs to generate a new one."),
               box(r.l,r.b-29,r.w(),24),13.5f,t.accent,true);
        return;
    }
    heading(c,r,Icon::History,tr(L"接続履歴",L"History"));
    c.text(tr(L"アプリ終了時に消去されます。再接続には新しいリクエストコードが必要です。",
              L"History clears on exit. You need a new request code to reconnect."),box(r.l,r.t+51,r.w(),28),14,t.light);
    if(history_.empty()){
        const auto y=(r.t+r.b)*.5f;
        c.icon(Icon::History,box((r.l+r.r)*.5f-23,y-25,46,46),t.light);
        c.text(tr(L"まだ接続履歴はありません",L"No recent connections."),
               box(r.l,y+35,r.w(),32),17,t.fg,true,center);
    }
    for(size_t i=0;i<5&&i<history_.size();++i){
        const auto id=static_cast<Command>(static_cast<int>(Command::Device0)+static_cast<int>(i));
        action(c,s,id,box(r.l,r.t+95+static_cast<float>(i)*53,r.w(),44),short_peer(history_[i]),
               Icon::Display,Variant::Outline,true,tr(L"新しいリクエストコードを入力",L"Enter a new request code"),true);
    }
}
void Shell::consent(Canvas& c,Surface& s,Rect r) {
    const auto& t=theme_;
    const bool active=host();
    const auto w=(r.w()-20)*.5f;
    const auto a=box(r.l,r.t,w,r.h()),b=box(a.r+20,r.t,w,r.h());
    card(c,a,t);card(c,b,t);
    const auto l=pad(a,24,22),z=pad(b,24,22);
    heading(c,l,active?Icon::Display:Icon::Join,active?tr(L"共有中の画面",L"Sharing this display"):
                                              tr(L"接続リクエスト",L"Incoming request"));
    c.text(tr(L"接続経路",L"Connection route"),box(l.l,l.t+53,l.w(),20),13,t.light,true);
    c.text(route_label(snap_.peer),box(l.l,l.t+75,l.w(),29),17,t.fg,true);
    action(c,s,Command::Monitor,box(l.l,l.t+120,l.w(),42),monitor_label(selected_),Icon::Display,
           Variant::Outline,!monitors_.empty() && !switching_ && !approval_sent_,{},true);
    action(c,s,Command::Quality,box(l.l,l.t+171,l.w(),42),quality(),Icon::Settings,Variant::Outline,
           !switching_ && !approval_sent_,{},true);
    const bool capped=config_.quality.fps==120 && limited_rate();
    if(capped) {
        const auto hint=relayed()?tr(L"中継時は最大60 FPS。120 FPSの設定は保持。",L"Relay limit: 60 FPS. Saved target: 120 FPS."):
            active?tr(L"今回は最大60 FPS。120 FPSには双方の更新が必要。",L"60 FPS here. Update both PCs for 120."):
                   tr(L"相手の対応を確認できるまでは最大60 FPS。",L"Up to 60 FPS until peer support is confirmed.");
        c.text(hint,box(l.l,l.t+(active?282.f:296.f),l.w(),24),13,t.accent,true);
    }
    if(active) {
        const auto& p=snap_.permissions;
        const float y=l.t+231;
        const auto what=p.mouse||p.keyboard?tr(L"相手の操作を許可中",L"Remote control enabled"):
                        p.ink?tr(L"書き込みを許可中",L"Two-way ink enabled"):
                        p.clipboard?tr(L"テキスト共有を許可中",L"Text transfer enabled"):
                        p.audio?tr(L"遠隔操作は許可していません",L"Remote control is off"):
                        tr(L"閲覧のみ",L"View only");
        c.fill(box(l.l,y,l.w(),40),p.mouse||p.keyboard?t.danger_soft:t.soft,10);
        c.icon(Icon::Shield,box(l.l+11,y+10,20,20),p.mouse||p.keyboard?t.danger:t.accent);
        c.text(what,box(l.l+40,y,l.w()-48,40),14.5f,p.mouse||p.keyboard?t.danger:t.accent,true);
        const auto half=(l.w()-10)*.5f;
        action(c,s,Command::Stats,box(l.l,l.b-44,half,44),tr(L"通信統計",L"Statistics"),Icon::Stats,Variant::Outline);
        action(c,s,Command::Clip,box(l.l+half+10,l.b-44,half,44),incoming_clip_.empty()?
            tr(L"テキスト",L"Clipboard"):tr(L"受信あり",L"Received"),Icon::Clipboard,
            incoming_clip_.empty()?Variant::Outline:Variant::Selected,p.clipboard);
        if(!capped && l.h()>=400)c.text(tr(L"上部の共有バーで書き込み・停止",L"Use the sharing bar to draw or stop."),
            box(l.l,l.t+284,l.w(),28),13,t.light);
    }else {
        c.icon(Icon::Shield,box(l.l,l.t+235,20,20),t.accent);
        c.text(grants_.audio?tr(L"選んだ画面とPCの音声を共有します",L"Share this display and PC audio."):
                             tr(L"選んだ画面だけを共有します",L"Only this display will be shared."),
            box(l.l+28,l.t+231,l.w()-30,28),14,t.fg,true);
        c.text(tr(L"許可するまで画面も音声も送信されません。",L"No screen or sound until you approve."),
            box(l.l,l.t+269,l.w(),25),13.5f,t.light);
        action(c,s,Command::Deny,box(l.l,l.b-46,l.w(),46),tr(L"接続を拒否",L"Decline request"),
               Icon::Close,Variant::Outline,!approval_sent_);
    }
    heading(c,z,Icon::Shield,tr(L"共有と操作の権限",L"Sharing permissions"));
    const bool enabled=!approval_sent_ && !switching_ && !draining_ && snap_.host &&
        (active || snap_.remaining_seconds>0);
    const bool input=hot_ && session_watch_;
    const float row=std::clamp((z.h()-134)/5.f,47.f,62.f);
    auto slot=[&](float n) {return box(z.l-6,z.t+46+row*n,z.w()+12,row);};
    toggle(c,s,Command::PermitAudio,slot(0),tr(L"PCの音声を共有",L"Share PC audio"),
        tr(L"既定の出力先の全アプリの音（マイクなし）",L"All apps on the default output · no mic"),grants_.audio,enabled);
    toggle(c,s,Command::PermitInk,slot(1),tr(L"画面への書き込み",L"Two-way ink"),
        tr(L"ペンや図形を両方に表示",L"Show both people's annotations"),grants_.ink,enabled && (!active || overlay_ok_));
    toggle(c,s,Command::PermitMouse,slot(2),tr(L"マウス操作",L"Mouse"),
        tr(L"選択したモニターの範囲内のみ",L"Only inside the shared display"),grants_.mouse,enabled && input);
    toggle(c,s,Command::PermitKeys,slot(3),tr(L"キーボード操作",L"Keyboard"),
        tr(L"保護画面や別モニターでは停止",L"Stops off-display or on locked screens"),grants_.keyboard,enabled && input);
    toggle(c,s,Command::PermitClip,slot(4),tr(L"クリップボード",L"Clipboard"),
        tr(L"テキストのみ、送受信のたびに確認",L"Text only, confirm each transfer"),grants_.clipboard,enabled);
    const auto note=!input?tr(L"緊急キーまたはロック監視不可。操作は無効",L"Safeguard unavailable. Input is disabled."):
        (grants_.mouse || grants_.keyboard) && (!active || (grants_.mouse && !snap_.permissions.mouse) ||
            (grants_.keyboard && !snap_.permissions.keyboard))?
            (active?tr(L"「適用」後、共有画面上の設定は最小化します",L"Apply minimizes this panel on the shared display."):
                    tr(L"操作の許可後、共有画面上の設定は最小化します",L"This panel minimizes if on the shared display.")):
        active && (snap_.permissions.mouse || snap_.permissions.keyboard)?
            tr(L"変更は「適用」。操作の邪魔なら最小化してください",L"Apply changes, then minimize to free the display."):
        active?tr(L"変更は「適用」を押すと反映されます",L"Changes take effect when you press Apply."):
               tr(L"閲覧は必須。その他はすべて任意です",L"Viewing is required. Everything else is optional.");
    c.text(note,box(z.l,z.b-82,z.w(),26),13,input?t.light:t.danger);
    if(active) {
        const auto half=(z.w()-10)*.5f;
        action(c,s,Command::Revoke,box(z.l,z.b-46,half,46),tr(L"閲覧のみに戻す",L"View only"),
               Icon::View,Variant::Danger);
        const auto& p=snap_.permissions;
        const bool dirty=p.mouse!=grants_.mouse || p.keyboard!=grants_.keyboard ||
                         p.ink!=grants_.ink || p.clipboard!=grants_.clipboard || p.audio!=grants_.audio;
        action(c,s,Command::Apply,box(z.l+half+10,z.b-46,half,46),tr(L"適用",L"Apply"),
               Icon::Check,Variant::Primary,enabled && dirty);
    }else {
        action(c,s,Command::Approve,box(z.l,z.b-46,z.w(),46),
               approval_sent_?tr(L"承認中…",L"Approving…"):snap_.remaining_seconds<=0?tr(L"承認期限終了",L"Request expired"):
                              tr(L"許可して共有を開始",L"Approve and share"),
               Icon::Check,Variant::Primary,can_approve());
    }
}

void Shell::toolbar(Canvas& c,Surface& s) {
    const auto& t=theme_;
    const bool bar=s.hwnd==hud_.hwnd;
    constexpr float height=56;
    const float w=s.w;
    if(bar) {
        c.fill(box(0,0,w,height),t.card,static_cast<float>(sharing_bar_radius));
        c.border(box(.5f,.5f,w-1.f,height-1.f),t.line,
                 static_cast<float>(sharing_bar_radius)-.5f);
    }else {
        c.fill(box(0,0,w,height),t.card);
        c.line({0,height-.5f},{w,height-.5f},t.line);
    }
    float x=9;
    auto button=[&](Command id,float width,std::wstring_view label,Icon icon,
                    Variant variant,bool enable,std::wstring_view hint,bool dropdown=false) {
        action(c,s,id,box(x,10,width,36),label,icon,variant,enable,hint,dropdown);
        x+=width+(bar?5.f:4.f);
    };
    const bool ready=!draining_ && !switching_ && dialog_==Dialog::None;
    const bool ink_ok=can_draw() && ready;
    const auto& p=snap_.permissions;
    const bool remote=p.mouse || p.keyboard;
    button(Command::Collapse,33,L"",collapsed_?Icon::Expand:Icon::Collapse,Variant::Ghost,ready,
           collapsed_?tr(L"ツールバーを開く",L"Show toolbar"):tr(L"ツールバーをたたむ",L"Collapse toolbar"));
    if(bar || collapsed_) {
        const auto state=draining_?tr(L"切断中",L"Stopping"):
                         bar && remote?tr(L"操作許可中",L"Control on"):
                         bar?tr(L"共有中",L"Sharing"):
                         mode_==Mode::Control?tr(L"遠隔操作",L"Control"):
                         mode_==Mode::Draw?tr(L"書き込み中",L"Drawing"):tr(L"閲覧中",L"Viewing");
        const auto status=remote && bar?t.danger:t.accent;
        if(bar) {
            const auto badge=box(x-1,8,114,40);
            c.fill(badge,remote?t.danger_soft:t.soft,11);
            c.border(badge,remote?t.danger:t.line,11,1,remote?.35f:1.f);
        }
        c.circle({x+9,28},4.5f,status);
        if(bar && (p.audio || snap_.audio_failed) && !draining_) {
            c.text(state,box(x+21,8,88,21),14,status,true);
            c.text(snap_.audio_failed?tr(L"音声エラー",L"Audio error"):tr(L"PC音声共有中",L"Audio on"),
                   box(x+21,28,88,19),12.5f,snap_.audio_failed?t.danger:t.accent,true);
        }else c.text(state,box(x+21,9,bar?88.f:102.f,37),14.5f,status,true);
        x+=120;
    }
    const bool compact=!bar && w<830.f;
    const bool short_control=!bar && p.audio && w<874.f;
    if(!collapsed_) {
        if(!bar) {
            // Keep status and Escape visible *outside* the picture: a pill
            // over the bottom center hid Start and intercepted taskbar drags.
            const bool controlling=mode_==Mode::Control;
            button(Command::View,compact?34.f:73.f,compact?L"":controlling?tr(L"Esc 解除",L"Esc · Exit"):tr(L"閲覧",L"View"),
                   controlling && !compact?Icon::None:Icon::View,mode_==Mode::View?Variant::Selected:Variant::Ghost,
                   ready,tr(L"閲覧モード（Esc）",L"View mode (Esc)"));
            const auto control_label=!controlling?tr(L"遠隔操作",L"Control"):
                p.mouse && p.keyboard?tr(L"操作中",L"Active"):
                p.mouse?tr(L"マウス",L"Mouse"):tr(L"キー操作",L"Keys");
            const auto control_hint=!remote?tr(L"操作権限なし・許可方法を確認",L"Not granted. Show how to enable control"):
                p.mouse && p.keyboard?tr(L"マウスとキーボードの遠隔操作",L"Mouse and keyboard control"):
                p.mouse?tr(L"マウスのみ許可されています",L"Mouse only. Keyboard not granted"):
                        tr(L"キーボードのみ許可されています",L"Keyboard only. Mouse not granted");
            button(Command::Control,short_control?75.f:99.f,control_label,
                   short_control?Icon::None:remote?Icon::Cursor:Icon::Shield,
                   controlling?Variant::Active:Variant::Ghost,ready,control_hint);
            button(Command::Type,34,L"",Icon::Keyboard,Variant::Ghost,mode_==Mode::Control && p.keyboard && ready,
                   tr(L"日本語・テキスト入力",L"Type text or compose with IME"));
            x+=5;c.line({x-1,17},{x-1,39},t.line);x+=8;
        }
        button(Command::Draw,35,L"",mode_==Mode::Draw?Icon::Cursor:Icon::Pen,
               mode_==Mode::Draw?Variant::Selected:Variant::Ghost,ink_ok,
               mode_==Mode::Draw?tr(L"書き込みを終了（右クリック）",L"Stop drawing (right-click)"):
                                   tr(L"書き込みを開始",L"Start drawing"));
        button(Command::Tool,bar?113.f:(compact || short_control)?72.f:89.f,tool_name(tool_.type),Icon::None,
               mode_==Mode::Draw?Variant::Selected:Variant::Normal,ink_ok,tr(L"書き込みツール",L"Drawing tools"),true);
        button(Command::Style,34,L"",Icon::Palette,Variant::Ghost,ink_ok,tr(L"色・太さ・自動消去",L"Colour, width & expiry"));
        button(Command::Undo,34,L"",Icon::Undo,Variant::Ghost,ink_ok,tr(L"元に戻す",L"Undo"));
        button(Command::Redo,34,L"",Icon::Redo,Variant::Ghost,ink_ok,tr(L"やり直す",L"Redo"));
        button(Command::Clear,34,L"",Icon::Trash,Variant::Ghost,ink_ok,tr(L"消去メニュー",L"Clear annotations"));
        x+=6;c.line({x-1,17},{x-1,39},t.line);x+=8;
        if(bar) {
            button(Command::Revoke,106,tr(L"権限取消",L"Revoke"),Icon::Shield,Variant::Danger,
                   host() && (remote || p.ink || p.clipboard || p.audio),tr(L"閲覧以外の権限を取り消す",L"Revoke all but viewing"));
            button(Command::Settings,36,L"",Icon::Settings,Variant::Ghost,ready,
                   tr(L"共有する画面・権限・統計",L"Display, permissions & statistics"));
        }else {
            button(Command::Clip,34,L"",Icon::Clipboard,incoming_clip_.empty()?Variant::Ghost:Variant::Selected,
                   p.clipboard && ready,tr(L"クリップボード",L"Clipboard"));
            button(Command::Stats,34,L"",Icon::Stats,stats_?Variant::Selected:Variant::Ghost,ready,
                   tr(L"通信統計",L"Statistics"));
            if(!compact)button(Command::Full,34,L"",Icon::Full,Variant::Ghost,ready,tr(L"全画面（F11）",L"Full screen (F11)"));
        }
    }else if(!bar && mode_!=Mode::View) {
        button(Command::View,114,mode_==Mode::Control?tr(L"Esc 解除",L"Esc · Exit"):tr(L"閲覧に戻る",L"View only"),
               Icon::View,Variant::Selected,true,L"Esc");
    }
    const float stop_width=bar?101.f:93.f;
    if(!bar) {
        if(p.audio) {
            const auto hint=snap_.audio_muted?tr(L"共有音声のミュートを解除",L"Unmute shared audio"):
                snap_.audio_failed?tr(L"音声エラー：出力先を確認（クリックでミュート）",
                                      L"Audio error: check output. Click to mute."):
                                   tr(L"共有音声をミュート",L"Mute shared audio");
            button(Command::MuteAudio,34,L"",snap_.audio_muted?Icon::Muted:Icon::Volume,
                   snap_.audio_failed?Variant::Danger:snap_.audio_muted?Variant::Outline:Variant::Selected,
                   ready && viewer() && !snap_.host && p.view,hint);
        }
        const float capture_edge=w-stop_width-15.f;
        const bool label=capture_edge-x>=140.f;
        const float size=label?140.f:34.f;
        const auto state=capture_visible_?tr(L"外部共有 ON",L"Capture ON"):tr(L"外部共有 OFF",L"Capture OFF");
        action(c,s,Command::CaptureVisibility,box(capture_edge-size,10,size,36),label?state:L"",
               capture_visible_?Icon::Display:Icon::Shield,
               capture_visible_?Variant::Active:Variant::Outline,
               ready && (capture_visible_ || (viewer_frame() && snap_.permissions.view && !snap_.host)),
               capture_visible_?tr(L"外部共有：オン（クリックで非表示）",L"External capture: on. Click to hide."):
                                tr(L"外部共有：オフ（クリックで他のアプリに映す）",L"External capture: off. Click to show in other apps."));
    }
    action(c,s,Command::Stop,box(w-stop_width-10,9,stop_width,38),bar?tr(L"共有停止",L"Stop"):tr(L"切断",L"Leave"),
           Icon::Stop,Variant::Danger,true,bar?tr(L"停止（Ctrl + Alt + Esc）",L"Stop (Ctrl + Alt + Esc)"):
                                          tr(L"セッションを終了",L"End session"));
}
void Shell::watch(Canvas& c,Surface& s) {
    const auto& f=snap_.frame;
    const Rect frame_box{0,56,s.w,s.h};
    video_area_={};video_pixels_={};
    if(viewer_frame()) {
        const auto pixels=viewer_input::viewport(s.w,s.h,s.scale,static_cast<float>(f->width),static_cast<float>(f->height));
        const auto rect=viewer_input::in_dips(pixels,s.scale);
        if(s.paint.video(f,rect)) {
            video_pixels_=pixels;video_area_=rect;c.marks(board_,rect,can_draw() && !drafts_.empty()?&drafts_:nullptr);
        }
    }
    if(video_area_.w()<=0) {
        c.text(draining_?tr(L"切断中…",L"Disconnecting…"):tr(L"映像を待っています…",L"Waiting for video…"),
            frame_box,18,0xD9EAEE,true,center);
        clear_viewport();
    }
    toolbar(c,s);
    if(mode_==Mode::Draw) {
        const auto mark=tr(L"書き込み中   ·   右クリックで終了",L"Drawing   ·   Right-click to exit");
        indicator_=box((s.w-264)*.5f,s.h-48,264,33);
        c.fill(indicator_,0x06191A,16,.89f);
        c.text(mark,box((s.w-264)*.5f,s.h-48,264,33),13.5f,0xF0FAFF,true,center);
    }
    if(stats_)statistics(c,s);
    if(!notice_.empty()) {
        const auto rec=viewer_input::notice_rect(s.w,s.h,mode_==Mode::Control,notice_box_,s.pointer);
        notice_box_=rec;
        c.fill(rec,0x102321,10,.94f);c.text(notice_,pad(rec,12,0),14,0xECFFF7,true,center);
    }
}
void Shell::statistics(Canvas& c,Surface& s) {
    const auto& t=theme_;
    const auto& z=snap_.stats;
    const float w=365,h=std::min(s.h-90,553.f);
    const auto area=box(s.w-w-17,viewer()?68.f:79.f,w,h);
    stats_area_=area;
    // Don't leave the visible emergency Stop inert while statistics are open.
    if(!viewer())std::erase_if(s.actions,[](const Action& a){return a.cmd!=Command::Stop;});
    card(c,area,t);
    const auto r=pad(area,18,12);
    c.text(tr(L"通信統計",L"Session statistics"),box(r.l,r.t,r.w()-40,31),17,t.fg,true);
    action(c,s,Command::Dismiss,box(r.r-32,r.t,32,31),L"",Icon::Close,Variant::Ghost,true,
           tr(L"統計を閉じる",L"Close statistics"));
    float y=r.t+38;
    const float gap=(r.h()-72.f)/(18.f+(!z.video_adapter.empty()?1.f:0.f)+(!z.video_warning.empty()?1.f:0.f));
    auto row=[&](std::wstring_view key,std::wstring_view value) {
        c.text(key,box(r.l,y,173,gap),12.5f,t.light);
        c.text(value,box(r.l+157,y,r.w()-157,gap),13.f,t.fg,true,right);
        y+=gap;
    };
    // Display the measured route, not the home tab.
    c.text(tr(L"接続経路",L"Route"),box(r.l,y,82,gap),12.5f,t.light);
    c.text(route_label(z.route),box(r.l+84,y,r.w()-84,gap),13,t.accent,true,right);
    y+=gap;
    const auto fw=snap_.frame?snap_.frame->width:snap_.video_width;
    const auto fh=snap_.frame?snap_.frame->height:snap_.video_height;
    row(tr(L"映像サイズ / 上限",L"Frame size / limit"),fw && fh?
        std::to_wstring(fw)+L" × "+std::to_wstring(fh)+L" · "+std::to_wstring(snap_.quality.fps)+L" FPS":L"—");
    row(tr(L"取得 / エンコード FPS",L"Capture / encode FPS"),number(z.capture_fps,L"")+L" / "+number(z.encode_fps,L""));
    row(tr(L"受信 / 描画 FPS",L"Receive / draw FPS"),number(z.receive_fps,L"")+L" / "+number(z.render_fps,L""));
    row(L"RTT",number(z.rtt_ms,L" ms"));
    row(tr(L"推定映像遅延",L"Est. video latency"),number(z.estimated_ms,L" ms"));
    row(tr(L"キャプチャ",L"Capture"),number(z.capture_ms,L" ms"));
    row(tr(L"エンコード",L"Encode"),number(z.encode_ms,L" ms"));
    row(tr(L"デコード",L"Decode"),number(z.decode_ms,L" ms"));
    row(tr(L"描画",L"Render"),number(z.render_ms,L" ms"));
    row(tr(L"ビットレート",L"Bitrate"),number(z.mbps,L" Mbps",2));
    row(tr(L"欠落フレーム（推定）",L"Frame loss (est.)"),number(z.loss_percent,L" %",2));
    row(tr(L"ジッター",L"Jitter"),number(z.jitter_ms,L" ms"));
    row(tr(L"破棄フレーム",L"Dropped frames"),std::to_wstring(z.dropped));
    row(L"CPU / GPU",number(z.cpu_percent,L"%")+L" / "+number(z.gpu_percent,L"%"));
    row(L"RAM",number(z.ram_mb,L" MiB"));
    row(tr(L"コーデック",L"Codec"),z.codec.empty()?L"—":z.codec);
    if(!z.video_adapter.empty()){
        std::wstring_view adapter=z.video_adapter;
        if(adapter.starts_with(L"NVIDIA GeForce "))adapter.remove_prefix(15);
        row(tr(L"映像デバイス",L"Video adapter"),adapter);
    }
    row(tr(L"映像処理",L"Acceleration"),!z.video_path.empty()?z.video_path:z.codec.empty()?L"—":z.hardware?L"Hardware":L"Software");
    if(!z.video_warning.empty())row(tr(L"エンコーダー情報",L"Encoder status"),z.video_warning);
    c.text(tr(L"— は未計測。推定は実測の端末間遅延ではありません。",L"— unavailable. Estimate is not measured end-to-end."),
           box(r.l,r.b-25,r.w(),24),11.5f,t.light);
}
void Shell::dialog_view(Canvas& c,Surface& s) {
    const auto& t=theme_;
    const auto r=box((s.w-508)*.5f,(s.h-252)*.5f,508,252);
    c.fill(box(0,0,s.w,s.h),0x02171A,0,.56f);
    card(c,r,t);
    const auto q=pad(r,25,22);
    s.actions.clear();
    std::wstring title,sub,detail,ok;
    bool danger=false;
    switch(dialog_) {
    case Dialog::Text:case Dialog::Type: {
        const bool ink=dialog_==Dialog::Text;
        title=ink?tr(L"書き込むテキスト",L"Add a text annotation"):tr(L"相手に文字を入力",L"Enter text remotely");
        sub=ink?tr(L"共有画面の指定した位置に表示します（512文字まで）",L"Add up to 512 characters at the selected point."):
                tr(L"相手側で入力先を確認してください（64文字まで）",L"Check the host's focused field first. Up to 64 characters.");
        ok=ink?tr(L"書き込む",L"Add text"):tr(L"入力する",L"Send text");
        const auto field=box(q.l,q.t+84,q.w(),46);
        c.fill(field,t.surface,9);c.border(field,t.accent,9,1.5f);
        edit_rect(entry_,field,true);break;
    }
    case Dialog::Switch:
        title=tr(L"共有するモニターを変更しますか？",L"Change the shared display?");
        sub=monitor_label(switch_id_);
        detail=tr(L"書き込みを消去。操作・音声・クリップボードの許可を解除します。",L"Ink clears. Control, audio and clipboard access will stop.");
        ok=tr(L"切り替える",L"Switch");break;
    case Dialog::Quality:
        title=tr(L"共有中の画質を変更しますか？",L"Change video quality?");
        sub=quality(effective_quality(staged_));
        detail=tr(L"映像を再開し、書き込みを消去。遠隔操作は再許可が必要です。",L"Video restarts and ink clears. Grant control again to resume.");
        ok=tr(L"変更する",L"Change");break;
    case Dialog::Clear:
        title=tr(L"全員の書き込みを消去しますか？",L"Clear all annotations?");
        sub=tr(L"自分と相手の両方から消えます。",L"Marks from both participants will disappear.");
        detail=tr(L"この操作は元に戻せません。",L"This cannot be undone.");
        ok=tr(L"すべて消去",L"Clear all");danger=true;break;
    case Dialog::SendClip:
        title=tr(L"クリップボードを送信しますか？",L"Send your clipboard text?");
        sub=tr(L"現在のテキストだけを相手に送ります。",L"Only your current clipboard text will be sent.");
        detail=tr(L"認証コードやパスワードを含んでいないか確認してください。",L"Make sure it contains no credentials or private codes.");
        ok=tr(L"送信する",L"Send text");break;
    case Dialog::ReceiveClip:
        title=tr(L"受け取ったテキストをコピー？",L"Copy received text?");
        sub=std::to_wstring(incoming_clip_.size())+str(tr(L" 文字でクリップボードを上書きします。",L" characters will replace your clipboard."));
        detail=tr(L"貼り付けや実行は行いません。",L"Nothing will be pasted or run.");
        ok=tr(L"コピー",L"Copy");break;
    case Dialog::ControlHelp:
        title=tr(L"まだ遠隔操作は許可されていません",L"Remote control is not enabled");
        sub=tr(L"共有する人に、共有バーの設定を開いてもらってください。",L"Ask the host to open Settings on the sharing bar.");
        detail=tr(L"必要な操作だけオンにして「適用」後、ここで遠隔操作を開始します。",L"Once the host enables Mouse or Keyboard and clicks Apply, select Control.");
        c.text(title,box(q.l,q.t,q.w(),36),20,t.fg,true);
        c.text(sub,box(q.l,q.t+44,q.w(),28),14.5f,t.fg);
        c.text(detail,box(q.l,q.t+82,q.w(),37),13,t.light);
        action(c,s,Command::Cancel,box(q.r-134,q.b-44,134,44),tr(L"閉じる",L"Close"),Icon::None,Variant::Primary);
        return;
    case Dialog::Control:
        title=tr(L"遠隔操作に切り替えますか？",L"Enter remote control?");
        sub=snap_.permissions.mouse && snap_.permissions.keyboard?tr(L"マウスとキーボード入力を送ります。",L"Mouse and keyboard events will be sent."):
            snap_.permissions.mouse?tr(L"マウス操作だけを送ります。",L"Only mouse actions will be sent."):
                                    tr(L"キーボード入力だけを送ります。",L"Only keyboard events will be sent.");
        detail=tr(L"Esc またはフォーカスを外すと閲覧モードに戻ります。",L"Press Esc or switch away to return to viewing.");
        ok=tr(L"操作を開始",L"Start control");break;
    default:return;
    }
    c.text(title,box(q.l,q.t,q.w(),36),20,t.fg,true);
    c.text(sub,box(q.l,q.t+44,q.w(),28),14.5f,t.fg);
    c.text(detail,box(q.l,q.t+82,q.w(),37),14,t.light);
    action(c,s,Command::Cancel,box(q.r-278,q.b-44,132,44),tr(L"キャンセル",L"Cancel"),Icon::None,Variant::Outline);
    action(c,s,Command::Confirm,box(q.r-134,q.b-44,134,44),ok,Icon::None,danger?Variant::Danger:Variant::Primary);
}
void Shell::tooltip(Canvas& c,Surface& s) {
    if(menu_.open)return;
    const auto* a=s.find(s.hover);
    if(!a || s.hover==Command::None || last_hover_ || a->hint.empty() ||
       s.hwnd==hud_.hwnd || (!viewer() && a->rect.w()>55) || pending_stroke_ || remote_buttons_)return;
    const auto w=std::clamp(estimate(a->hint,13)+30,62.f,s.w-20);
    const auto x=std::clamp((a->rect.l+a->rect.r-w)*.5f,9.f,s.w-w-9);
    const auto y=a->rect.b+44<s.h?a->rect.b+9:a->rect.t-42;
    tip_=box(x,y,w,32);
    c.fill(tip_,0x102126,7,.96f);
    c.text(a->hint,box(x+8,y,w-16,32),13,0xFFFFFF,true,center);
}
void Shell::paint(HWND hwnd) {
    const bool main=hwnd==main_.hwnd;
    auto& s=main?main_:hud_;
    // Never even select a video surface if a new snapshot raced revocation.
    if(IsIconic(hwnd) || (main && !capture_scope_ok()))return;
    const auto prior_pixels=video_pixels_,prior_stats=stats_area_,prior_tip=tip_,prior_notice=notice_box_;
    const float prior_scale=s.scale;
    s.measure(main?830.f:collapsed_?294.f:760.f,main?570.f:56.f);
    const auto started=Clock::now();
    auto* rt=s.paint.begin(hwnd,graphics_,s.scale,main && (viewer() || preview_),main?viewer_frame():nullptr);
    if(!rt) {
        if(!main)++hud_errors_;
        else if(viewer()) {clear_viewport();retry_since_=GetTickCount64();}
        return;
    }
    auto color=main && viewer()?0x071212u:theme_.bg;
    rt->Clear(D2D1::ColorF(color));
    Canvas c(graphics_,rt);
    s.actions.clear();
    if(main) {
        tip_={};indicator_={};stats_area_={};
        if(!viewer() || notice_.empty())notice_box_={};
        update_edits();
        if(viewer())watch(c,s);else dashboard(c,s);
        if(dialog_!=Dialog::None)dialog_view(c,s);
        else tooltip(c,s);
    }else toolbar(c,s);
    const bool ok=s.paint.end(main && viewer()) && c.brush;
    if(!main) {if(ok)hud_errors_=0;else ++hud_errors_;}
    if(!ok) {
        if(main && viewer()) {
            const auto now=GetTickCount64();
            if(!retry_since_)retry_since_=now;
            // A busy GPU did not replace the visible frame. A brief deferral
            // may keep a drag alive only over exactly that same display,
            // transform and UI. Never target a new scope or invisible region.
            const bool same_view=s.paint.result()==Presentation::Busy && c.brush &&
                now-retry_since_<50 && shown_control_ && mode_==Mode::Control &&
                dialog_==Dialog::None && !menu_.open && !draining_ && !switching_ &&
                presented_ && viewer_frame() && presented_->session==snap_.session &&
                presented_->monitor==snap_.monitor && presented_->width==snap_.frame->width &&
                presented_->height==snap_.frame->height && prior_scale==s.scale &&
                viewer_input::same(prior_pixels,video_pixels_) && viewer_input::same(prior_stats,stats_area_) &&
                viewer_input::same(prior_tip,tip_) && viewer_input::same(prior_notice,notice_box_);
            if(!same_view) {
                clear_viewport();
                s.actions.clear(); // Do not activate a button which was never painted.
            }
            // Do not spin in WM_PAINT; tick() also retries a static last frame.
            return;
        }
        if(main)clear_viewport();
        s.invalidate();return;
    }
    if(main) {
        retry_since_=0;
        shown_control_=viewer() && mode_==Mode::Control && dialog_==Dialog::None &&
            !menu_.open && video_pixels_.w()>1 && video_pixels_.h()>1;
    }
    if(main && viewer() && video_area_.w()>0 && snap_.frame && snap_.frame!=presented_) {
        presented_=snap_.frame;
        if(const auto& progress=presented_->display) {
            const auto now_us=DisplayLease::clock_us();
            const auto prior=progress->interval(now_us);
            progress->presented(presented_->serial,presented_->source_us,presented_->received_us,now_us);
            // Clear stale local ownership even when the next Present beat
            // the timer that would normally notice the display gap.
            if(holding_input() && (!prior || !progress->interval(now_us)))release_input();
        }
        const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-started).count();
        engine_.rendered(elapsed);
    }
}
} // namespace sher::ui
