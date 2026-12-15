#include "ui/shell.h"
#include "signaling/lan.h"
#include "signaling/wan_invite.h"
#include <cwctype>
#include <utility>

namespace sher::ui {
namespace {
constexpr std::array<int,5> kHeights={0,480,720,1080,1440};
constexpr auto& kRates=Config::frame_rates;
constexpr std::array<int,6> kWidths={2,4,6,10,16,24};
constexpr std::array<int,4> kAlpha={25,50,75,100};
constexpr std::array<int,7> kTextSizes={16,22,28,36,48,64,96};
constexpr std::array<int,6> kDurations={0,3,5,10,30,60};
constexpr std::array<Color,10> kColors={
    0x1474FF,0x00B3AC,0x18BC61,0xFCCC28,0xFF9533,
    0xFF7254,0xFF365C,0x9951F3,0xFFFFFF,0x111827
};

Icon tool_icon(InkTool type) noexcept {
    switch(type) {
    case InkTool::Pen:return Icon::Pen;
    case InkTool::Marker:return Icon::Marker;
    case InkTool::Highlighter:return Icon::Highlighter;
    case InkTool::Line:return Icon::Line;
    case InkTool::Arrow:return Icon::Arrow;
    case InkTool::Ellipse:return Icon::Circle;
    case InkTool::Rectangle:return Icon::Rect;
    case InkTool::Text:return Icon::Text;
    case InkTool::Laser:return Icon::Laser;
    case InkTool::Eraser:return Icon::Eraser;
    default:return Icon::Pen;
    }
}
} // namespace
std::wstring Shell::code_input() const {
    auto s=input_text(code_);
    while(!s.empty() && (s.front()==L' ' || s.front()==L'\t' || s.front()==L'\r' || s.front()==L'\n'))
        s.erase(s.begin());
    while(!s.empty() && (s.back()==L' ' || s.back()==L'\t' || s.back()==L'\r' || s.back()==L'\n'))
        s.pop_back();
    for(wchar_t& ch:s) {
        if(ch>=L'０' && ch<=L'９') ch=static_cast<wchar_t>(L'0'+(ch-L'０'));
    }
    return s;
}
bool Shell::current_invitation() const {
    if(draining_ || snap_.state!=State::Listening || snap_.remaining_seconds<=0 || snap_.code.empty())return false;
    const auto fresh=engine_.snapshot();
    return fresh.state==State::Listening && fresh.remaining_seconds>0 &&
        fresh.wan_ready==snap_.wan_ready && fresh.code==snap_.code;
}
size_t Shell::comparison_groups() const noexcept {
    // Display and confirm exactly the same complete fingerprint. Reject a truncated tail,
    // unexpected separator, embedded control or unrecognised format instead of drawing a prefix.
    const std::wstring_view value=snap_.comparison;
    if(value.size()==19 && snap_.peer.starts_with(L"Internet / "))return 0;
    if(value.size()!=19 && value.size()!=39)return 0;
    for(size_t i=0;i<value.size();++i) {
        const auto ch=value[i];
        if(i%5==4) {
            if(ch!=L'-')return 0;
        } else if(!(ch>=L'0' && ch<=L'9') && !(ch>=L'A' && ch<=L'F'))return 0;
    }
    return (value.size()+1)/5;
}
bool Shell::can_match() const {
    return verifying() && !draining_ && !snap_.matched && snap_.remaining_seconds>0 &&
        comparison_groups()!=0 && GetTickCount64()-comparison_since_>=900;
}
std::wstring Shell::connection_error() const {
    // Engine errors are fixed, local strings in "Japanese / English" order.
    const std::wstring_view message=snap_.message;
    const auto split=message.find(L" / ");
    const auto local=split==message.npos?message:config_.en?message.substr(split+3):message.substr(0,split);
    return str(local.empty()?tr(L"接続を終了しました",L"Connection ended."):local);
}
std::wstring Shell::monitor_label(uint64_t id) const {
    const auto* m=monitor(id);
    if(!m)return str(tr(L"モニターがありません",L"No displays available"));
    const auto n=static_cast<size_t>(m-monitors_.data())+1;
    const auto& b=m->bounds;
    return str(tr(L"画面 ",L"Display "))+std::to_wstring(n)+L"   ·   "+
        std::to_wstring(b.right-b.left)+L" × "+std::to_wstring(b.bottom-b.top)+
        (m->primary?str(tr(L"   メイン",L"   Main")):L"");
}
std::wstring Shell::route_label(std::wstring_view route) const {
    if(route==L"Internet / TCP relay / DTLS")return str(tr(L"インターネット · 暗号化TCP中継",L"Internet · encrypted TCP relay"));
    if(route==L"Internet / Relay / DTLS")return str(tr(L"インターネット · 暗号化中継",L"Internet · encrypted relay"));
    if(route==L"Internet / P2P / DTLS")return str(tr(L"インターネット · 直接接続（P2P）",L"Internet · direct P2P"));
    if(route==L"LAN / P2P / DTLS")return str(tr(L"同じネットワーク · 直接接続",L"Local network · direct P2P"));
    if(route.empty())return L"—";
    return short_peer(route);
}
std::wstring Shell::state_name() const {
    if(draining_)return str(tr(L"切断中",L"Stopping"));
    switch(snap_.state) {
    case State::Idle:return str(tr(L"待機中",L"Ready"));
    case State::Listening:return str(snap_.remaining_seconds>0 && !snap_.code.empty()?
        tr(L"接続待ち",L"Waiting"):tr(L"期限切れ",L"Expired"));
    case State::Connecting:
        switch(snap_.phase) {
        case ConnectPhase::Signaling:return str(snap_.host?tr(L"準備中",L"Preparing"):tr(L"相手を検索中",L"Finding peer"));
        case ConnectPhase::Direct:return str(tr(L"直接接続中",L"Trying P2P"));
        case ConnectPhase::Relay:return str(tr(L"中継を試行中",L"Trying relay"));
        case ConnectPhase::Authenticating:return str(tr(L"安全性を確認中",L"Securing link"));
        default:return str(tr(L"接続中",L"Connecting"));
        }
    case State::Verifying:return str(tr(L"番号を確認中",L"Verify"));
    case State::Pending:return str(tr(L"承認待ち",L"Review request"));
    case State::Waiting:return str(tr(L"承認待ち",L"Waiting for host"));
    case State::Sharing:return str(tr(L"画面共有中",L"Sharing"));
    case State::Viewing:return str(tr(L"閲覧中",L"Viewing"));
    default:return str(show_connection_error()?tr(L"接続終了",L"Disconnected"):tr(L"待機中",L"Ready"));
    }
}
std::wstring Shell::video_mode(VideoMode mode) const {
    switch(mode) {
    case VideoMode::LowLatency:return str(tr(L"最低遅延",L"Lowest latency"));
    case VideoMode::Quality:return str(tr(L"高画質",L"High quality"));
    case VideoMode::LowBandwidth:return str(tr(L"低帯域幅",L"Low bandwidth"));
    default:return str(tr(L"バランス",L"Balanced"));
    }
}
bool Shell::relayed() const noexcept {
    const auto& route=snap_.stats.route;
    return route==L"Internet / TCP relay / DTLS" || route==L"Internet / Relay / DTLS";
}
bool Shell::limited_rate() const noexcept {
    return (host() || pending()) && !snap_.supports_120;
}
Quality Shell::effective_quality(Quality requested) const noexcept {
    if(limited_rate() && requested.fps>60)requested.fps=60;
    return requested;
}
std::wstring Shell::quality() const {
    return quality(host()?snap_.quality:effective_quality(config_.quality));
}
std::wstring Shell::quality(const Quality& q) const {
    return (q.height?std::to_wstring(q.height)+L"p":str(tr(L"自動",L"Auto")))+
           L"  /  "+std::to_wstring(q.fps)+L" FPS  /  "+video_mode(q.mode);
}
std::wstring Shell::tool_name(InkTool type) const {
    switch(type) {
    case InkTool::Pen:return str(tr(L"ペン",L"Pen"));
    case InkTool::Marker:return str(tr(L"マーカー",L"Marker"));
    case InkTool::Highlighter:return str(tr(L"蛍光ペン",L"Highlighter"));
    case InkTool::Line:return str(tr(L"直線",L"Line"));
    case InkTool::Arrow:return str(tr(L"矢印",L"Arrow"));
    case InkTool::Ellipse:return str(tr(L"円・楕円",L"Ellipse"));
    case InkTool::Rectangle:return str(tr(L"四角形",L"Rectangle"));
    case InkTool::Text:return str(tr(L"テキスト",L"Text"));
    case InkTool::Laser:return str(tr(L"レーザー",L"Laser"));
    case InkTool::Eraser:return str(tr(L"消しゴム",L"Eraser"));
    default:return L"";
    }
}
void Shell::dialog(Dialog d) {
    if(d!=Dialog::None) {
        if(capture_visible_ && !hide_from_capture()) {
            notify(tr(L"非表示に戻せませんでした。外部アプリの共有を停止してください。",
                      L"Could not hide the window. Stop sharing in the other app."));
            return;
        }
        close_menu();
        release_input();cancel_stroke();
        if(host() && mode_==Mode::Draw)set_mode(Mode::View);
        if(IsIconic(main_.hwnd))ShowWindow(main_.hwnd,SW_RESTORE);
        SetForegroundWindow(main_.hwnd);
    }
    dialog_=d;main_.actions.clear();main_.focus=Command::None;main_.keyboard=false;
    SetWindowTextW(entry_,d==Dialog::Turn?config_.turn_url.c_str():L"");
    SendMessageW(entry_,EM_SETLIMITTEXT,d==Dialog::Type?64:d==Dialog::Turn?960:512,0);
    update_edits();repaint();
    if(d==Dialog::Text || d==Dialog::Type || d==Dialog::Turn) {
        UpdateWindow(main_.hwnd);SetFocus(entry_);
        if(d==Dialog::Turn) SendMessageW(entry_,EM_SETSEL,0,-1);
    }else SetFocus(main_.hwnd);
}
void Shell::invoke_clip(bool receive) {
    if(!live() || !snap_.permissions.clipboard)return;
    if(receive && incoming_clip_.empty())return;
    dialog(receive?Dialog::ReceiveClip:Dialog::SendClip);
}
void Shell::confirm() {
    if(draining_ || dialog_==Dialog::None)return;
    if(dialog_==Dialog::Turn) {
        const auto text=input_text(entry_);
        if(!config_.save_turn(text)) {
            notify(tr(L"turn: または turns: 形式で入力してください（空欄で解除）",
                      L"Enter turn: or turns: URL (leave empty to clear)."));
            SetFocus(entry_);
            return;
        }
        dialog(Dialog::None);
        notify(config_.turn_url.empty()
            ? tr(L"TURN リレー設定を解除しました",L"TURN relay cleared.")
            : tr(L"TURN リレーを保存しました",L"TURN relay saved."));
        return;
    }
    if(!live())return;
    const auto which=dialog_;
    const auto text=(which==Dialog::Text || which==Dialog::Type)?input_text(entry_):L"";
    if((which==Dialog::Text || which==Dialog::Type) && text.empty())return;
    const auto current=engine_.snapshot();
    if(current.state!=snap_.state || current.session!=snap_.session || current.monitor!=snap_.monitor) {
        dialog(Dialog::None);tick();return;
    }
    dialog(Dialog::None);
    switch(which) {
    case Dialog::Text:
        if(can_draw() && current.permissions.ink && text.size()<=512) {
            InkEvent e=tool_.style();e.tool=InkTool::Text;e.text=text;
            e.stroke=++stroke_serial_;e.session=snap_.session;e.monitor=snap_.monitor;
            e.x=text_point_.x;e.y=text_point_.y;e.op=InkOp::Begin;
            engine_.send_ink(e);
            e.op=InkOp::End;e.text.clear();engine_.send_ink(std::move(e));
        }break;
    case Dialog::Type:
        if(!current.permissions.keyboard || !control_text(text))
            notify(tr(L"キーボード操作が許可されていません",L"Keyboard input unavailable."));
        break;
    case Dialog::Clear:if(host() && can_draw())emit_ink(InkOp::ClearAll);break;
    case Dialog::Switch:
        if(host() && monitor(switch_id_)) {
            set_mode(Mode::View);
            switching_=true;monitor_generation_=GetTickCount64();
            board_.clear();ShowWindow(overlay_,SW_HIDE);layer_.release();
            incoming_clip_.clear();grants_.mouse=false;grants_.keyboard=false;grants_.clipboard=false;
            // Keep the indicator over the old display until the engine changes generation.
            engine_.switch_monitor(switch_id_);
        }break;
    case Dialog::Quality:
        if(host()) {
            set_mode(Mode::View);
            engine_.set_quality(effective_quality(staged_));
            config_.quality=staged_;
            config_.save();
        }
        break;
    case Dialog::SendClip:
        if(current.permissions.clipboard && snap_.permissions.clipboard) {
            auto local=paste_text(main_.hwnd);
            if(!local.empty()) {
                engine_.send_clipboard(std::move(local));notify(tr(L"テキストを送信しました",L"Text sent."));
            }else notify(tr(L"8,192文字以内のテキストをコピーしてください",L"Copy up to 8,192 text characters first."));
        }break;
    case Dialog::ReceiveClip:
        if(current.permissions.clipboard && snap_.permissions.clipboard && !incoming_clip_.empty()) {
            const bool ok=copy_text(main_.hwnd,incoming_clip_);
            if(ok)incoming_clip_.clear();
            notify(ok?tr(L"テキストをコピーしました",L"Text copied."):
                      tr(L"クリップボードを開けませんでした",L"Clipboard unavailable."));
        }break;
    case Dialog::Control:
        // Never accept a broader/different grant than the one just shown.
        if(current.permissions.view && current.permissions.mouse==snap_.permissions.mouse &&
           current.permissions.keyboard==snap_.permissions.keyboard &&
           (current.permissions.mouse || current.permissions.keyboard))set_mode(Mode::Control);
        else tick();
        break;
    case Dialog::ControlHelp:break; // Local information only. Not a grant or a request.
    default:break;
    }
}
void Shell::close_menu() {
    if(!menu_.open && (!menu_.hwnd || !IsWindowVisible(menu_.hwnd))) {
        menu_.clear();
        return;
    }
    const HWND prev_owner=menu_.owner;
    if(menu_.hwnd && GetCapture()==menu_.hwnd) ReleaseCapture();
    if(menu_.hwnd && IsWindow(menu_.hwnd)) ShowWindow(menu_.hwnd,SW_HIDE);
    menu_.clear();
    if(prev_owner==hud_.hwnd) hud_.invalidate();
    else if(prev_owner==main_.hwnd) main_.invalidate();
}

void Shell::populate_menu(Command cmd) {
    menu_.entries.clear();
    auto& items=menu_.entries;
    const auto q=host()?snap_.quality:effective_quality(config_.quality);

    auto add_opt=[&](UINT id,std::wstring label,bool checked=false,bool enabled=true,
                     Icon icon=Icon::None,std::wstring detail={},std::wstring badge={},
                     float row_h=36.f,bool danger=false) {
        MenuEntry e;
        e.kind=MenuEntryKind::Option;
        e.id=id;
        e.label=std::move(label);
        e.detail=std::move(detail);
        e.badge=std::move(badge);
        e.icon=icon;
        e.row_height=row_h;
        e.checked=checked;
        e.enabled=enabled;
        e.danger=danger;
        items.push_back(std::move(e));
    };
    auto add_header=[&](std::wstring label,int grp=0,std::wstring detail={}) {
        MenuEntry e;
        e.kind=MenuEntryKind::Header;
        e.label=std::move(label);
        e.detail=std::move(detail);
        e.group=grp;
        e.enabled=false;
        items.push_back(std::move(e));
    };
    auto add_sep=[&]() {
        MenuEntry e;
        e.kind=MenuEntryKind::Separator;
        e.enabled=false;
        items.push_back(std::move(e));
    };
    auto add_chip=[&](UINT id,std::wstring label,bool checked,int grp,int cols,
                      float row_h=32.f,float stroke=0.f) {
        MenuEntry e;
        e.kind=MenuEntryKind::Chip;
        e.id=id;
        e.label=std::move(label);
        e.checked=checked;
        e.group=grp;
        e.columns=cols;
        e.row_height=row_h;
        e.preview_stroke=stroke;
        items.push_back(std::move(e));
    };

    if(cmd==Command::Monitor) {
        for(size_t i=0;i<monitors_.size();++i) {
            const auto& m=monitors_[i];
            const auto& b=m.bounds;
            const auto name=str(tr(L"画面 ",L"Display "))+std::to_wstring(i+1);
            const auto res=std::to_wstring(b.right-b.left)+L" × "+std::to_wstring(b.bottom-b.top);
            const auto badge=m.primary?str(tr(L"メイン",L"Main")):L"";
            add_opt(100+static_cast<UINT>(i),name,selected_==m.id,true,Icon::Display,res,badge,42.f);
        }
    }else if(cmd==Command::Size) {
        const std::array<std::wstring,5> meta={
            str(tr(L"元の解像度",L"Native")),L"SD",L"HD",L"Full HD",L"QHD"
        };
        for(UINT i=0;i<kHeights.size();++i) {
            const auto label=kHeights[i]?std::to_wstring(kHeights[i])+L"p":str(tr(L"自動",L"Auto"));
            add_opt(200+i,label,q.height==kHeights[i],true,Icon::None,meta[i],{},36.f);
        }
    }else if(cmd==Command::Rate) {
        const std::array<std::wstring,kRates.size()> meta={
            str(tr(L"省電力",L"Low load")),
            str(tr(L"標準",L"Standard")),
            str(tr(L"滑らか",L"Smooth")),
            str(tr(L"120 Hz 以上向け",L"120 Hz+ displays"))
        };
        for(UINT i=0;i<kRates.size();++i) {
            add_opt(210+i,std::to_wstring(kRates[i])+L" FPS",q.fps==kRates[i],
                    !limited_rate() || kRates[i]<=60,Icon::None,meta[i],{},36.f);
        }
    }else if(cmd==Command::Mode) {
        const std::array<std::wstring,4> meta={
            str(tr(L"応答優先",L"Fastest")),
            str(tr(L"おすすめ",L"Recommended")),
            str(tr(L"文字くっきり",L"Sharp text")),
            str(tr(L"通信量を抑える",L"Low data"))
        };
        for(UINT i=0;i<4;++i) {
            const auto vm=static_cast<VideoMode>(i);
            add_opt(220+i,video_mode(vm),q.mode==vm,true,Icon::None,meta[i],{},36.f);
        }
    }else if(cmd==Command::Quality) {
        add_header(str(tr(L"最大解像度",L"Resolution")));
        for(UINT i=0;i<kHeights.size();++i) {
            const auto label=kHeights[i]?std::to_wstring(kHeights[i])+L"p":str(tr(L"自動",L"Auto"));
            add_chip(200+i,label,q.height==kHeights[i],1,5,33.f);
        }
        const auto limit=limited_rate()?
            (relayed()?tr(L"中継：上限60 FPS",L"Relay: 60 FPS max"):tr(L"今回：上限60 FPS",L"60 FPS max here")):
            tr(L"120 FPSは直接接続時",L"120 FPS on P2P");
        add_header(str(tr(L"最大フレームレート",L"Frame rate limit")),0,str(limit));
        for(UINT i=0;i<kRates.size();++i) {
            add_chip(210+i,std::to_wstring(kRates[i])+L" FPS",q.fps==kRates[i],2,static_cast<int>(kRates.size()),33.f);
            items.back().enabled=!limited_rate() || kRates[i]<=60;
        }
        add_header(str(tr(L"映像モード",L"Video mode")));
        for(UINT i=0;i<4;++i) {
            const auto vm=static_cast<VideoMode>(i);
            add_chip(220+i,video_mode(vm),q.mode==vm,3,2,34.f);
        }
    }else if(cmd==Command::Tool) {
        add_opt(300,str(tr(L"閲覧・書き込み終了",L"View · leave drawing")),
                mode_==Mode::View,true,Icon::View,{},{},34.f);
        add_sep();
        for(UINT i=0;i<=static_cast<UINT>(InkTool::Eraser);++i) {
            if(i==3 || i==7) add_sep();
            const auto tool=static_cast<InkTool>(i);
            add_opt(310+i,tool_name(tool),mode_==Mode::Draw && tool_.type==tool,
                    true,tool_icon(tool),{},{},33.f);
        }
        add_sep();
        MenuEntry style_row;
        style_row.kind=MenuEntryKind::Option;
        style_row.id=330;
        style_row.label=str(tr(L"色・太さ・自動消去…",L"Colour, width & expiry…"));
        style_row.has_dot=true;
        style_row.swatch=tool_.color;
        style_row.trailing_chevron=true;
        style_row.row_height=34.f;
        items.push_back(std::move(style_row));
    }else if(cmd==Command::Style) {
        add_header(str(tr(L"色",L"Colour")),10);
        const std::array<std::wstring_view,10> labels={
            tr(L"ブルー",L"Blue"),tr(L"ターコイズ",L"Teal"),
            tr(L"グリーン",L"Green"),tr(L"イエロー",L"Yellow"),tr(L"オレンジ",L"Orange"),
            tr(L"コーラル",L"Coral"),tr(L"レッド",L"Red"),tr(L"パープル",L"Purple"),
            tr(L"ホワイト",L"White"),tr(L"ブラック",L"Black")
        };
        for(UINT i=0;i<kColors.size();++i) {
            MenuEntry sw;
            sw.kind=MenuEntryKind::Swatch;
            sw.id=400+i;
            sw.label=str(labels[i]);
            sw.swatch=kColors[i];
            sw.checked=(kColors[i]==tool_.color);
            sw.group=10;
            sw.columns=5;
            items.push_back(std::move(sw));
        }
        add_header(str(tr(L"線の太さ",L"Stroke width")),0,std::to_wstring(ipx(tool_.width))+L" px");
        for(UINT i=0;i<kWidths.size();++i) {
            add_chip(420+i,std::to_wstring(kWidths[i]),ipx(tool_.width)==kWidths[i],
                     11,6,40.f,static_cast<float>(kWidths[i]));
        }
        add_header(str(tr(L"不透明度",L"Opacity")));
        for(UINT i=0;i<kAlpha.size();++i) {
            add_chip(440+i,std::to_wstring(kAlpha[i])+L"%",ipx(tool_.opacity*100.f)==kAlpha[i],
                     12,4,30.f);
        }
        add_header(str(tr(L"文字サイズ",L"Text size")),0,std::to_wstring(ipx(tool_.text_size))+L" px");
        for(UINT i=0;i<kTextSizes.size();++i) {
            add_chip(460+i,std::to_wstring(kTextSizes[i]),ipx(tool_.text_size)==kTextSizes[i],
                     13,7,30.f);
        }
        add_header(str(tr(L"自動消去",L"Auto-clear")));
        for(UINT i=0;i<kDurations.size();++i) {
            const auto label=kDurations[i]
                ? std::to_wstring(kDurations[i])+str(tr(L"秒",L"s"))
                : str(tr(L"なし",L"Off"));
            add_chip(480+i,label,tool_.ttl==static_cast<uint32_t>(kDurations[i])*1000u,
                     14,6,30.f);
        }
    }else if(cmd==Command::Clear) {
        add_opt(500,str(tr(L"自分の書き込みを消去",L"Clear my annotations")),
                false,true,Icon::Trash,{},{},36.f,false);
        add_opt(501,str(tr(L"全員の書き込みを消去…",L"Clear everyone's annotations…")),
                false,host(),Icon::Trash,{},{},36.f,true);
    }else if(cmd==Command::Clip) {
        add_opt(510,str(tr(L"テキストを送信…",L"Send clipboard text…")),
                false,true,Icon::Clipboard,{},{},36.f);
        add_sep();
        const bool has_clip=!incoming_clip_.empty();
        const auto clip_meta=has_clip
            ? std::to_wstring(incoming_clip_.size())+str(tr(L"文字",L" ch"))
            : L"";
        add_opt(511,str(tr(L"受信テキストをコピー…",L"Copy received text…")),
                false,has_clip,Icon::Copy,clip_meta,{},36.f);
        add_opt(512,str(tr(L"受信テキストを破棄",L"Discard received text")),
                false,has_clip,Icon::Close,{},{},36.f,true);
    }else if(cmd==Command::Theme) {
        add_opt(520,str(tr(L"システムに合わせる",L"System")),config_.theme==0,true,Icon::Display,{},{},36.f);
        add_opt(521,str(tr(L"ライト",L"Light")),config_.theme==1,true,Icon::Sun,{},{},36.f);
        add_opt(522,str(tr(L"ダーク",L"Dark")),config_.theme==2,true,Icon::Moon,{},{},36.f);
    }else if(cmd==Command::Language) {
        add_opt(530,L"日本語",!config_.en,true,Icon::None,L"JA",{},36.f);
        add_opt(531,L"English",config_.en,true,Icon::None,L"EN",{},36.f);
    }
}

void Shell::popup(Command cmd,Surface& surface) {
    cancel_stroke();release_input();
    if(menu_.open) close_menu();
    if(!menu_.hwnd || !IsWindow(menu_.hwnd)) return;
    if(host() && hud_ok_ && !menu_.excluded) {
        menu_.excluded=SetWindowDisplayAffinity(menu_.hwnd,0x11)!=FALSE;
        if(!menu_.excluded) {
            notify(tr(L"メニューを画面共有から除外できないため開けません",
                      L"Unable to exclude the menu from screen capture."));
            return;
        }
    }

    populate_menu(cmd);
    if(menu_.entries.empty()) return;

    const auto* a=surface.find(cmd);
    const float trigger_w=a?a->rect.w():220.f;
    float preferred_w=240.f;
    switch(cmd) {
    case Command::Monitor:preferred_w=std::clamp(trigger_w,300.f,460.f);break;
    case Command::Size:
    case Command::Rate:
    case Command::Mode:preferred_w=std::clamp(trigger_w,220.f,440.f);break;
    case Command::Quality:preferred_w=std::clamp(trigger_w,340.f,420.f);break;
    case Command::Theme:preferred_w=std::clamp(trigger_w,196.f,280.f);break;
    case Command::Language:preferred_w=std::clamp(trigger_w,172.f,260.f);break;
    case Command::Tool:preferred_w=240.f;break;
    case Command::Style:preferred_w=308.f;break;
    case Command::Clear:preferred_w=244.f;break;
    case Command::Clip:preferred_w=272.f;break;
    default:break;
    }

    const float scale=std::max(0.5f,surface.scale);
    RECT anchor{};
    if(a) {
        anchor={ipx(a->rect.l*scale),ipx(a->rect.t*scale),ipx(a->rect.r*scale),ipx(a->rect.b*scale)};
    }else {
        const int px_x=ipx(surface.pointer.x*scale),px_y=ipx(surface.pointer.y*scale);
        anchor={px_x,px_y,px_x+1,px_y+1};
    }
    MapWindowPoints(surface.hwnd,nullptr,reinterpret_cast<POINT*>(&anchor),2);

    MONITORINFO mi{sizeof(mi)};
    HMONITOR mon=MonitorFromRect(&anchor,MONITOR_DEFAULTTONEAREST);
    if(!mon) mon=MonitorFromWindow(surface.hwnd,MONITOR_DEFAULTTONEAREST);
    RECT work{0,0,1920,1080};
    if(mon && GetMonitorInfoW(mon,&mi)) work=mi.rcWork;

    const int gap=std::max(4,ipx(5.f*scale));
    const int margin=std::max(6,ipx(8.f*scale));
    const int avail_below=std::max(0,static_cast<int>(work.bottom-anchor.bottom-gap-margin));
    const int avail_above=std::max(0,static_cast<int>(anchor.top-work.top-gap-margin));
    const int work_h=std::max(160,static_cast<int>(work.bottom-work.top-margin*2));
    const int work_w=std::max(180,static_cast<int>(work.right-work.left-margin*2));

    const float max_w_dip=static_cast<float>(work_w)/scale;
    preferred_w=std::min(preferred_w,max_w_dip);
    const float max_h_dip=static_cast<float>(std::max({avail_below,avail_above,std::min(work_h,ipx(320.f*scale))}))/scale;
    menu_.layout(preferred_w,std::min(max_h_dip,static_cast<float>(work_h)/scale));

    const int pw=std::min(work_w,std::max(1,ipx(menu_.w*scale)));
    const int ph=std::min(work_h,std::max(1,ipx(menu_.h*scale)));

    int x=anchor.left;
    if(x+pw>work.right-margin) {
        const int right_aligned=anchor.right-pw;
        x=(right_aligned>=work.left+margin)?right_aligned:(work.right-margin-pw);
    }
    x=std::clamp<int>(x,work.left+margin,std::max<int>(work.left+margin,work.right-margin-pw));

    int y=anchor.bottom+gap;
    if(y+ph>work.bottom-margin) {
        if(anchor.top-gap-ph>=work.top+margin) {
            y=anchor.top-gap-ph;
        }else if(avail_above>avail_below) {
            y=work.top+margin;
        }else {
            y=std::max<int>(work.top+margin,work.bottom-margin-ph);
        }
    }

    menu_.cmd=cmd;
    menu_.owner=surface.hwnd;
    menu_.session=snap_.session;
    menu_.monitor=snap_.monitor;
    menu_.state=snap_.state;
    menu_.scale=scale;
    menu_.stay_open=(cmd==Command::Style) || (cmd==Command::Quality && !host());
    menu_.activatable=(surface.hwnd==hud_.hwnd);
    menu_.hover=-1;
    menu_.press=-1;
    menu_.keyboard=surface.keyboard;
    menu_.focus=menu_.keyboard?menu_.checked_interactive():-1;
    if(menu_.focus>=0) menu_.ensure_visible(menu_.focus);

    LONG_PTR ex=GetWindowLongPtrW(menu_.hwnd,GWL_EXSTYLE);
    if(menu_.activatable) ex&=~static_cast<LONG_PTR>(WS_EX_NOACTIVATE);
    else ex|=static_cast<LONG_PTR>(WS_EX_NOACTIVATE);
    SetWindowLongPtrW(menu_.hwnd,GWL_EXSTYLE,ex);

    menu_.opening=true;
    menu_.open=true;
    SetWindowPos(menu_.hwnd,HWND_TOPMOST,x,y,pw,ph,
                 SWP_SHOWWINDOW|(menu_.activatable?0u:SWP_NOACTIVATE));
    if(menu_.activatable) {
        SetForegroundWindow(menu_.hwnd);
        SetFocus(menu_.hwnd);
    }
    menu_.opening=false;
    InvalidateRect(menu_.hwnd,nullptr,FALSE);
    surface.invalidate();
}

void Shell::refresh_menu() {
    if(!menu_.open)return;
    const float keep_w=menu_.w;
    const float keep_max_h=menu_.h+menu_.max_scroll;
    const float keep_scroll=menu_.scroll_y;
    populate_menu(menu_.cmd);
    menu_.layout(keep_w,keep_max_h);
    menu_.scroll_y=std::clamp(keep_scroll,0.f,menu_.max_scroll);
    if(!menu_.interactive(menu_.hover))menu_.hover=-1;
    if(!menu_.interactive(menu_.focus))menu_.focus=menu_.keyboard?menu_.checked_interactive():-1;
    if(menu_.hwnd && IsWindowVisible(menu_.hwnd))InvalidateRect(menu_.hwnd,nullptr,FALSE);
}

void Shell::apply_menu(UINT id) {
    if(!id || !menu_.open || snap_.session!=menu_.session || snap_.monitor!=menu_.monitor ||
       snap_.state!=menu_.state || draining_) {
        close_menu();
        return;
    }
    const bool stay=menu_.stay_open;
    Surface& owner_surf=(menu_.owner==hud_.hwnd)?hud_:main_;
    const auto q=host()?snap_.quality:effective_quality(config_.quality);

    if(id>=100 && id<200 && id-100<monitors_.size()) {
        close_menu();
        const auto next=monitors_[id-100].id;
        if(next==selected_) {repaint();return;}
        if(host()) {switch_id_=next;dialog(Dialog::Switch);return;}
        if(preview_) {preview_=false;engine_.preview(0);main_.paint.clear_video();}
        selected_=next;
    }else if(id>=200 && id<224) {
        staged_=config_.quality;
        if(id<205) staged_.height=kHeights[id-200];
        else if(id>=210 && id-210<kRates.size()) {
            const auto rate=kRates[id-210];
            // Ignore stale key/mouse activation, including a disabled 120 chip.
            if((limited_rate() && rate>60) || rate==q.fps) {
                if(!stay)close_menu();
                return;
            }
            staged_.fps=rate;
        }
        else if(id>=220) staged_.mode=static_cast<VideoMode>(id-220);
        else {return;}
        const auto next=effective_quality(staged_);
        if(next.height==q.height && next.fps==q.fps && next.mode==q.mode) {
            if(!stay) close_menu();
            return;
        }
        if(host()) {
            close_menu();
            dialog(Dialog::Quality);
            return;
        }
        config_.quality=staged_;
        config_.save();
        if(stay) refresh_menu();
        else close_menu();
    }else if(id==300) {
        close_menu();
        set_mode(Mode::View);
    }else if(id>=310 && id<=319) {
        close_menu();
        tool_.type=static_cast<InkTool>(id-310);
        set_mode(Mode::Draw);
    }else if(id==330) {
        popup(Command::Style,owner_surf);
        return;
    }else if(id>=400 && id<410) {
        tool_.color=kColors[id-400];tool_.colored=true;
        if(stay) refresh_menu(); else close_menu();
    }else if(id>=420 && id<426) {
        tool_.width=static_cast<float>(kWidths[id-420]);
        if(stay) refresh_menu(); else close_menu();
    }else if(id>=440 && id<444) {
        tool_.opacity=static_cast<float>(kAlpha[id-440])/100.f;
        if(stay) refresh_menu(); else close_menu();
    }else if(id>=460 && id<467) {
        tool_.text_size=static_cast<float>(kTextSizes[id-460]);
        if(stay) refresh_menu(); else close_menu();
    }else if(id>=480 && id<486) {
        tool_.ttl=static_cast<uint32_t>(kDurations[id-480])*1000u;
        if(stay) refresh_menu(); else close_menu();
    }else if(id==500) {
        close_menu();emit_ink(InkOp::ClearMine);
    }else if(id==501) {
        close_menu();if(host())dialog(Dialog::Clear);
    }else if(id==510) {
        close_menu();invoke_clip(false);
    }else if(id==511) {
        close_menu();invoke_clip(true);
    }else if(id==512) {
        close_menu();incoming_clip_.clear();
    }else if(id>=520 && id<=522) {
        close_menu();config_.theme=static_cast<int>(id)-520;config_.save();appearance();
    }else if(id==530 || id==531) {
        close_menu();config_.en=(id==531);config_.save();
    }else {
        close_menu();
    }
    repaint();
}

void Shell::command(Command cmd,Surface& s) {
    if(cmd==Command::Stop) {stop();return;}
    if(draining_ || !capture_scope_ok())return;
    if(dialog_!=Dialog::None && cmd!=Command::Confirm && cmd!=Command::Cancel &&
       cmd!=Command::Revoke)return;
    const auto state=snap_.state;
    const bool idle=state==State::Idle || state==State::Error;
    auto next_page=[&](Page p) {
        close_menu();
        if(preview_){engine_.preview(0);preview_=false;main_.paint.clear_video();}
        page_=p;main_.focus=Command::None;main_.actions.clear();
        update_edits();main_.invalidate();
    };
    switch(cmd) {
    case Command::Home:next_page(Page::Home);break;
    case Command::Settings:
        if(host()) {
            if(mode_==Mode::Draw)set_mode(Mode::View);
            ShowWindow(main_.hwnd,SW_RESTORE);SetForegroundWindow(main_.hwnd);
        }else if(idle) next_page(Page::Settings);
        break;
    case Command::Trouble:
        if(idle && internet_ && page_==Page::Home)next_page(Page::Trouble);
        break;
    case Command::Help:case Command::History:
        if(idle)next_page(cmd==Command::Help?Page::Help:Page::History);
        break;
    case Command::Turn:
        if(idle)dialog(Dialog::Turn);
        break;
    case Command::ChooseInternet:
        if(idle && page_==Page::Home) {
            close_menu();internet_code_available_=engine_.internet_code_available();
            internet_=true;notice_.clear();main_.invalidate();
        }
        break;
    case Command::ChooseLan:
        if(idle && page_==Page::Home) {close_menu();internet_=false;notice_.clear();main_.invalidate();}
        break;
    case Command::Device0:case Command::Device1:case Command::Device2:
    case Command::Device3:case Command::Device4: {
        const auto n=static_cast<size_t>(cmd)-static_cast<size_t>(Command::Device0);
        if(!idle||page_!=Page::History||n>=history_.size())break;
        next_page(Page::Home);UpdateWindow(main_.hwnd);
        SetWindowTextW(code_,L"");SetFocus(code_);
        notify(tr(L"相手から新しいコードか招待テキストを受け取ってください",L"Ask for a new code or invite text."));
        break;
    }
    case Command::Match:{
        if(!can_match())break;
        auto fresh=engine_.snapshot();
        if(fresh.state==State::Verifying&&fresh.comparison==snap_.comparison&&fresh.peer==snap_.peer&&
           fresh.host==snap_.host && fresh.session==snap_.session && fresh.monitor==snap_.monitor &&
           !fresh.matched && fresh.remaining_seconds>0){
            engine_.confirm_match(snap_.comparison);
            main_.focus=Command::None;main_.press=Command::None;
        }
        break;
    }
    case Command::Preview:
        if(idle && selected_) {
            preview_=!preview_;
            main_.paint.clear_video();engine_.preview(preview_?selected_:0);
        }break;
    case Command::Listen:case Command::ListenInternet:
        // Start the external helper only after an explicitly labelled invite action.
        if(idle && selected_ && (cmd==Command::Listen ? page_==Page::Home && (!internet_ || internet_code_available_) :
                                (internet_ && (page_==Page::Trouble || (page_==Page::Home && !internet_code_available_))))) {
            if(preview_){preview_=false;engine_.preview(0);main_.paint.clear_video();}
            disconnect_hotkey(true);
            if(!hide_from_capture(true)) {
                notify(tr(L"接続情報を画面共有から隠せないため、開始できません",
                          L"Unable to exclude the invitation from capture."));
                disconnect_hotkey(false);break;
            }
            SetWindowTextW(code_,L"");sync_edit_font(code_);
            const bool quick=(cmd==Command::ListenInternet);
            if(quick)next_page(Page::Home);
            last_host_=true;last_internet_=internet_;quick_invite_=quick;
            engine_.listen(internet_,quick);
        }break;
    case Command::Join:
        if(idle && page_==Page::Home) {
            const auto code=code_input();
            const bool is_ssp4=net::wan::invitation(code).has_value();
            const bool is_tail=net::lan::tail_invite(code).has_value();
            const bool is_digits=net::lan::digits(code);
            if(is_ssp4 && !internet_) {
                // Pasting into a LAN-only session must never silently enable an external connection.
                notify(tr(L"招待テキストを使うには、上の「インターネット」を選んでください",
                          L"Select Internet above to use invite text."));
                break;
            }
            if(is_digits && internet_ && !internet_code_available_) {
                notify(tr(L"インターネット接続では、相手から届いた招待テキストを貼り付けてください",
                          L"For an internet connection, paste invite text from the host."));
                SetFocus(code_);SendMessageW(code_,EM_SETSEL,0,-1);break;
            }
            if(!is_digits && !is_tail && !is_ssp4) {
                notify(internet_
                    ? tr(L"4桁のコードを入力するか、招待テキストをすべて貼り付けてください",L"Enter 4 digits or paste the entire invite text.")
                    : tr(L"同じネットワークで発行した4桁のコードを入力してください",L"Enter the 4-digit code from your local network."));
                SetFocus(code_);SendMessageW(code_,EM_SETSEL,0,-1);break;
            }
            if(preview_){preview_=false;engine_.preview(0);main_.paint.clear_video();}
            const bool use_internet=internet_ && !is_tail;
            last_host_=false;last_internet_=internet_;quick_invite_=is_ssp4;
            engine_.connect(code,use_internet);SetWindowTextW(code_,L"");sync_edit_font(code_);
        }break;
    case Command::CopyCode:
        if(state==State::Listening) {
            if(current_invitation())
                notify(copy_text(main_.hwnd,snap_.code)?
                    (snap_.code.size()>4?
                        tr(L"招待テキストをコピーしました。信頼できる相手だけに送ってください",
                           L"Invite text copied. Share only with someone you trust."):
                        tr(L"コードをコピーしました。信頼できる相手だけに伝えてください",
                           L"Code copied. Share only with someone you trust.")):
                    tr(L"コピーできませんでした",L"Could not copy."));
            else {tick();notify(tr(L"このコードまたは招待テキストはもう使えません",L"This code or invite text is no longer valid."));}
        }break;
    case Command::PermitInk:
        if(pending() || (host() && overlay_ok_))grants_.ink=!grants_.ink;
        break;
    case Command::PermitMouse:case Command::PermitKeys:
        if((pending() || host()) && hot_ && session_watch_) {
            if(cmd==Command::PermitMouse)grants_.mouse=!grants_.mouse;
            else grants_.keyboard=!grants_.keyboard;
        }break;
    case Command::PermitClip:
        if(pending() || host())grants_.clipboard=!grants_.clipboard;
        break;
    case Command::Approve:case Command::Apply: {
        if((cmd==Command::Approve && !pending()) || (cmd==Command::Apply && !host()))break;
        if(approval_sent_ || !selected_ || switching_ ||
           (pending() && (snap_.remaining_seconds<=0 || GetTickCount64()-pending_since_<800)))break;
        const auto current=engine_.snapshot();
        if(current.state!=state || current.peer!=snap_.peer || current.session!=snap_.session ||
           current.monitor!=snap_.monitor || (pending() && current.remaining_seconds<=0)) {tick();break;}
        grants_.view=true;
        if(!hot_ || !session_watch_){grants_.keyboard=false;grants_.mouse=false;}
        if(cmd==Command::Approve && pending() && req_session_==current.session) {
            if(!position_host(selected_,true)) {
                ShowWindow(hud_.hwnd,SW_HIDE);
                notify(tr(L"共有バーを安全に表示できません。承認していません",
                          L"Cannot display a protected sharing bar. No approval sent."));break;
            }
            if(grants_.ink && !overlay_ok_) {
                grants_.ink=false;ShowWindow(hud_.hwnd,SW_HIDE);
                notify(tr(L"書き込みを映像から除外できません。内容を確認して再度承認してください",
                          L"Ink cannot be excluded from capture. Recheck and approve without ink."));
                break;
            }
            approval_sent_=true;
            // The link gives a late capability report one brief chance on
            // direct routes, then applies the final cap before sending a grant.
            engine_.approve(selected_,grants_,config_.quality);
        }else if(cmd==Command::Apply && host()) {
            if(grants_.ink && !overlay_ok_)grants_.ink=false;
            set_mode(Mode::View);
            engine_.set_permissions(grants_);
        }
        break;
    }
    case Command::Deny:if(pending() && !approval_sent_) {engine_.deny();reset_grants();}break;
    case Command::Revoke:if(host())revoke();break;
    case Command::View:set_mode(Mode::View);break;
    case Command::Draw:set_mode(mode_==Mode::Draw?Mode::View:Mode::Draw);break;
    case Command::Undo:emit_ink(InkOp::Undo);break;
    case Command::Redo:emit_ink(InkOp::Redo);break;
    case Command::Control:if(viewer()) {
        if(mode_==Mode::Control)set_mode(Mode::View);
        else if(snap_.permissions.view && (snap_.permissions.mouse || snap_.permissions.keyboard))
            dialog(Dialog::Control);
        else dialog(Dialog::ControlHelp);
        }break;
    case Command::Stats:
        if(mode_==Mode::Control)set_mode(Mode::View);
        stats_=!stats_;break;
    case Command::CaptureVisibility:if(s.hwnd==main_.hwnd)toggle_capture_visibility();break;
    case Command::Full:if(viewer()){close_menu();release_input();toggle_full();}break;
    case Command::Collapse:
        if(live()) {
            close_menu();
            cancel_stroke();release_input();
            collapsed_=!collapsed_;
            if(host() && !position_host(selected_,false))stop();
            clear_viewport();
        }break;
    case Command::Dismiss:stats_=false;break;
    case Command::Confirm:confirm();break;
    case Command::Cancel:dialog(Dialog::None);break;
    case Command::Type:
        if(mode_==Mode::Control && viewer() && snap_.permissions.keyboard)dialog(Dialog::Type);
        break;
    case Command::Language:case Command::Theme:case Command::Quality:case Command::Rate:
    case Command::Mode:case Command::Size:case Command::Style:case Command::Monitor:
    case Command::Tool:case Command::Clear:case Command::Clip:
        popup(cmd,s);break;
    default:break;
    }
    repaint();
}
} // namespace sher::ui
