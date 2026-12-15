#pragma once
#include "annotation/drafts.h"
#include <d2d1.h>
#include <dxgi.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <map>
#include <string_view>

namespace sher::ui {
using Microsoft::WRL::ComPtr;
using ink::Point;
using ink::Rect;
using Color = uint32_t;
constexpr Rect box(float x,float y,float w,float h) noexcept { return {x,y,x+w,y+h}; }
inline constexpr int sharing_bar_radius = 15; // DIPs; shared by GDI clipping and D2D art.
bool round_sharing_bar(HWND window,int dpi) noexcept;
constexpr D2D1_RECT_F d2d(Rect r) noexcept {return {r.l,r.t,r.r,r.b};}
inline D2D1_POINT_2F d2d(Point p) noexcept {return {p.x,p.y};}
inline COLORREF colorref(Color c) noexcept {return RGB((c>>16)&255,(c>>8)&255,c&255);}
inline Color rgb24(COLORREF c) noexcept {
    return (Color(GetRValue(c))<<16)|(Color(GetGValue(c))<<8)|GetBValue(c);
}
struct Theme {
    Color bg,card,surface,fg,light,line,brand,accent,soft,danger,danger_soft,good,good_soft;
    static Theme make(bool dark) noexcept {
        return dark
           ? Theme{0x101418,0x191F25,0x222A32,0xEDF5F7,0xA8BAC4,0x303E49,
                   0x097765,0x62E6C9,0x173C38,0xFF8D88,0x452326,0x64DD9B,0x163C2F}
           : Theme{0xF1F5F6,0xFFFFFF,0xF2F6F7,0x122831,0x4C6470,0xD7E2E7,
                   0x057562,0x006856,0xDCF5EF,0xB62634,0xFFE9EC,0x116640,0xDEF5E9};
    }
};
enum class Icon {
    None, Logo, Display, Join, Network, History, Settings, View, Pen, Cursor, Shield, Back,
    Expand, Collapse, Palette, Undo, Redo, Trash, Full, Stats, Clipboard, Stop, Check,
    Down, Close, Copy, Refresh, Keyboard, Dot, Arrow, Text, Mouse, Info, Pause, Play,
    ChevronRight, Sun, Moon, Marker, Highlighter, Line, Circle, Rect, Laser, Eraser, Volume, Muted
};
struct Graphics {
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IDWriteFactory> write;
    ComPtr<ID2D1StrokeStyle> rounded;
    std::map<int,ComPtr<IDWriteTextFormat>> fonts;
    // Device-independent geometry for sealed strokes only. The cache is bounded by
    // the same point budget as Board, and scoped to the current screen generation.
    std::map<uint64_t,ComPtr<ID2D1PathGeometry>> paths;
    Rect path_area{};
    uint64_t path_session{},path_monitor{};
    size_t path_points{};
    void discard_ink() noexcept {paths.clear();path_points=0;}
    ID2D1PathGeometry* path(const sher::ink::Mark& mark,Rect area,ComPtr<ID2D1PathGeometry>& live);
    bool init() noexcept;
    IDWriteTextFormat* format(float size,bool bold,bool mono);
};
class Canvas {
public:
    ID2D1RenderTarget* target{};
    Graphics& g;
    ComPtr<ID2D1SolidColorBrush> brush;
    Canvas(Graphics& graphics,ID2D1RenderTarget* render);
    ID2D1SolidColorBrush* ink(Color c,float opacity=1.f);
    void fill(Rect r, Color c, float radius=0, float opacity=1);
    void border(Rect r,Color c,float radius=0,float width=1,float opacity=1);
    void line(Point a,Point b,Color c,float width=1,float opacity=1);
    void circle(Point p,float radius,Color c,float opacity=1);
    void ring(Point p,float radius,Color c,float width,float opacity=1.f);
    void text(std::wstring_view s,Rect r,float size,Color c,bool bold=false,
              DWRITE_TEXT_ALIGNMENT align=DWRITE_TEXT_ALIGNMENT_LEADING,
              bool mono=false,float opacity=1.f,bool top=false);
    void icon(Icon kind,Rect r,Color c);
    void marks(const ink::Board& board,Rect area,const ink::Drafts* drafts=nullptr);
    void clip(Rect r) {target->PushAxisAlignedClip(d2d(r),D2D1_ANTIALIAS_MODE_ALIASED);}
    void unclip() {target->PopAxisAlignedClip();}
};
enum class Presentation { Ready, Busy, Occluded, Lost };
constexpr Presentation present_result(HRESULT hr) noexcept {
    if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return Presentation::Busy;
    if(hr==DXGI_STATUS_OCCLUDED)return Presentation::Occluded;
    return FAILED(hr)?Presentation::Lost:Presentation::Ready;
}
class WindowPaint {
    struct VideoTarget;
    std::unique_ptr<VideoTarget> display_;
    ComPtr<ID2D1HwndRenderTarget> target_;
    ComPtr<ID2D1Bitmap> bitmap_;
    uint64_t frame_session_{},frame_monitor_{},frame_serial_{};
    bool has_frame_{};
    HWND hwnd_{};
    D2D1_SIZE_U size_{};
    bool accelerated_{};
    Presentation result_{Presentation::Ready};
public:
    WindowPaint();
    ~WindowPaint();
    ID2D1RenderTarget* begin(HWND hwnd,Graphics& g,float scale,bool video_surface,
                            const Frame* frame=nullptr);
    bool end(bool nonblocking=false);
    Presentation result() const noexcept {return result_;}
    void clear_video();
    void release();
    bool direct() const noexcept { return bool(display_); }
    bool video(const std::shared_ptr<const Frame>& f,Rect area);
};
}  // namespace sher::ui
