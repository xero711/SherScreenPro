#pragma once
#include "annotation/model.h"
#include "input/policy.h"
#include <windowsx.h>

namespace sher::ui::viewer_input {
using ink::Rect;
using ink::Point;

// A DIP is not a desktop pixel. Round the actual D2D viewport once and use
// this very same half-open physical box for drawing and remote input.
inline Rect viewport(float width,float height,float scale,float frame_w,float frame_h) noexcept {
    if(!(scale>0) || !std::isfinite(scale) || !std::isfinite(width) || !std::isfinite(height))
        return {};
    return ink::fit({0,std::ceil(56.f*scale),std::round(width*scale),std::round(height*scale)},
                    frame_w,frame_h);
}
inline Rect in_dips(Rect pixels,float scale) noexcept {
    if(!(scale>0))return {};
    return {pixels.l/scale,pixels.t/scale,pixels.r/scale,pixels.b/scale};
}
inline bool same(Rect a,Rect b) noexcept {
    return a.l==b.l && a.t==b.t && a.r==b.r && a.b==b.b;
}

// Passive status banners must stay visible, but not mask the same part of
// the desktop on every refresh. Keep the last slot until approached, so the
// notice cannot oscillate as the pointer crosses the middle of the frame.
inline bool near_notice(Rect r,Point p) noexcept {
    constexpr float pad=24.f;
    return r.w()>0 && r.h()>0 && Rect{r.l-pad,r.t-pad,r.r+pad,r.b+pad}.contains(p);
}
inline Rect notice_rect(float width,float height,bool control,Rect prior,Point p) noexcept {
    const float left=(width-545.f)*.5f;
    const Rect top{left,69,left+545,109};
    const Rect bottom{left,height-53,left+545,height-13};
    if(!control || bottom.t<top.b+48.f)return top;
    bool lower=prior.t>top.b;
    if(near_notice(lower?bottom:top,p))lower=!lower;
    return lower?bottom:top;
}

enum class Result { Ignore, Send, Release };
inline Result pointer(UINT msg,WPARAM w,unsigned held,unsigned& next,InputEvent& e) noexcept {
    next=held;
    unsigned down=0,up=0;
    switch(msg) {
    case WM_MOUSEMOVE:
        // An omitted up (lost capture, a mode change or a menu loop) must
        // not turn ordinary pointer travel into a continuing remote drag.
        if(held && !(w&(held==1?MK_LBUTTON:held==2?MK_RBUTTON:MK_MBUTTON)))
            return Result::Release;
        e.op=InputOp::Move;break;
    case WM_LBUTTONDOWN:case WM_LBUTTONDBLCLK:e.op=InputOp::LeftDown;down=1;break;
    case WM_LBUTTONUP:e.op=InputOp::LeftUp;up=1;break;
    case WM_RBUTTONDOWN:case WM_RBUTTONDBLCLK:e.op=InputOp::RightDown;down=2;break;
    case WM_RBUTTONUP:e.op=InputOp::RightUp;up=2;break;
    case WM_MBUTTONDOWN:case WM_MBUTTONDBLCLK:e.op=InputOp::MiddleDown;down=4;break;
    case WM_MBUTTONUP:e.op=InputOp::MiddleUp;up=4;break;
    case WM_MOUSEWHEEL:case WM_MOUSEHWHEEL:
        e.op=msg==WM_MOUSEWHEEL?InputOp::Wheel:InputOp::HWheel;
        // Preserve precision touchpad deltas. Never send an invalid packet
        // when a high-speed scroll wheel exceeds the wire limit.
        e.delta=std::clamp<int>(GET_WHEEL_DELTA_WPARAM(w),-1200,1200);
        if(!e.delta)return Result::Ignore;
        break;
    default:return Result::Ignore;
    }
    // The host admits one active button at a time. Do not break a drag by
    // sending duplicate/chorded downs or an up that is not ours.
    if((down && held) || (up && held!=up))return Result::Ignore;
    if(down)next=down;
    if(up)next=0;
    return Result::Send;
}

// The host accepts one logical Shift/Ctrl. Keep independent physical owners
// so releasing the first side does not end the other side's modifier.
using Keys=std::array<uint8_t,256>;
inline Result key(UINT msg,WPARAM raw,LPARAM l,Keys& held,InputEvent& e) noexcept {
    if((msg!=WM_KEYDOWN && msg!=WM_KEYUP) || !raw || raw>255)return Result::Ignore;
    const WORD k=input_detail::canonical(static_cast<WORD>(raw));
    if(!input_detail::allowed_key(k) || k==VK_ESCAPE || k==VK_F6 || k==VK_F11)
        return Result::Ignore;
    const bool extended=(l&(1ll<<24))!=0;
    const bool right=raw==VK_RSHIFT || raw==VK_RCONTROL ||
        (raw==VK_SHIFT && ((l>>16)&0xff)==0x36) || (raw==VK_CONTROL && extended);
    const uint8_t bit=right?2:1;
    auto& sides=held[k];
    if(msg==WM_KEYDOWN) {
        // Never replay a held local key when entering control, or after an
        // explicit Release while the OS is still delivering auto-repeat.
        if(((l&(1ll<<30)) && !sides) || (sides&bit))return Result::Ignore;
        const bool first=sides==0;
        sides|=bit;
        if(!first)return Result::Ignore;
        e.op=InputOp::KeyDown;
    } else {
        if(!(sides&bit))return Result::Ignore;
        sides=static_cast<uint8_t>(sides&~bit);
        if(sides)return Result::Ignore;
        e.op=InputOp::KeyUp;
    }
    e.key=k;e.extended=extended;
    return Result::Send;
}
} // namespace sher::ui::viewer_input
