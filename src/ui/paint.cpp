#include "ui/paint.h"
#include "renderer/surface.h"
#include <array>
#include <d2d1_1.h>
#include <dxgi1_2.h>
#include <new>

namespace sher::ui {
bool Graphics::init() noexcept {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,d2d.GetAddressOf())) ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,__uuidof(IDWriteFactory),
              reinterpret_cast<IUnknown**>(write.GetAddressOf())))) return false;
    auto style=D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND,D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,D2D1_LINE_JOIN_ROUND);
    return SUCCEEDED(d2d->CreateStrokeStyle(style,nullptr,0,rounded.GetAddressOf()));
}
IDWriteTextFormat* Graphics::format(float size,bool bold,bool mono) {
    // Cache quarter-DIP sizes; a malicious peer cannot grow a font cache without bound.
    const int q=std::clamp(static_cast<int>(std::round(size*4)),12,1600);
    const int key=q*4+(bold?1:0)+(mono?2:0);
    if (auto it=fonts.find(key); it!=fonts.end()) return it->second.Get();
    if(fonts.size()>=128) fonts.clear();
    ComPtr<IDWriteTextFormat> fmt;
    if(FAILED(write->CreateTextFormat(mono?L"Consolas":L"Segoe UI",nullptr,
        bold?DWRITE_FONT_WEIGHT_SEMI_BOLD:DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,DWRITE_FONT_STRETCH_NORMAL,static_cast<float>(q)*.25f,
        L"ja-JP",fmt.GetAddressOf()))) return nullptr;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER,0,0};
    ComPtr<IDWriteInlineObject> ellipsis;
    if(SUCCEEDED(write->CreateEllipsisTrimmingSign(fmt.Get(),ellipsis.GetAddressOf())))
        fmt->SetTrimming(&trim,ellipsis.Get());
    return fonts.emplace(key,std::move(fmt)).first->second.Get();
}
Canvas::Canvas(Graphics& graphics,ID2D1RenderTarget* render):target(render),g(graphics) {
    target->CreateSolidColorBrush(D2D1::ColorF(0u),brush.GetAddressOf());
}
ID2D1SolidColorBrush* Canvas::ink(Color c,float opacity) {
    if(brush) brush->SetColor(D2D1::ColorF(c,opacity));
    return brush.Get();
}
void Canvas::fill(Rect r,Color c,float radius,float opacity) {
    if (!brush || r.w()<=0 || r.h()<=0) return;
    if(radius>0) target->FillRoundedRectangle({d2d(r),radius,radius},ink(c,opacity));
    else target->FillRectangle(d2d(r),ink(c,opacity));
}
bool round_sharing_bar(HWND window,int dpi) noexcept {
    RECT r{};
    if(!window || dpi<=0 || !GetClientRect(window,&r) || r.right<2 || r.bottom<2)return false;
    const int diameter=MulDiv(sharing_bar_radius*2,dpi,96);
    if(diameter<2)return false;
    // HUD is a borderless WS_POPUP, so its client and window origins match.
    HRGN corners=CreateRoundRectRgn(0,0,r.right+1,r.bottom+1,diameter,diameter);
    if(!corners)return false;
    if(SetWindowRgn(window,corners,TRUE))return true; // The window now owns it.
    DeleteObject(corners);
    return false;
}

void Canvas::border(Rect r,Color c,float radius,float width,float opacity) {
    if(!brush || r.w()<=0 || r.h()<=0) return;
    target->DrawRoundedRectangle({d2d(r),radius,radius},ink(c,opacity),width);
}
void Canvas::line(Point a,Point b,Color c,float width,float opacity) {
    if(brush) target->DrawLine(d2d(a),d2d(b),ink(c,opacity),width,g.rounded.Get());
}
void Canvas::circle(Point p,float radius,Color c,float opacity) {
    if(brush) target->FillEllipse({d2d(p),radius,radius},ink(c,opacity));
}
void Canvas::ring(Point p,float radius,Color c,float width,float opacity) {
    if(brush) target->DrawEllipse({d2d(p),radius,radius},ink(c,opacity),width);
}
void Canvas::text(std::wstring_view s,Rect r,float size,Color c,bool bold,
                  DWRITE_TEXT_ALIGNMENT align,bool mono,float opacity,bool top) {
    if(!brush || s.empty() || r.w()<1 || r.h()<1) return;
    auto* f=g.format(size,bold,mono); if(!f)return;
    f->SetTextAlignment(align);
    f->SetParagraphAlignment(top?DWRITE_PARAGRAPH_ALIGNMENT_NEAR:DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    target->DrawText(s.data(),static_cast<UINT32>(s.size()),f,d2d(r),ink(c,opacity),
        D2D1_DRAW_TEXT_OPTIONS_CLIP,DWRITE_MEASURING_MODE_NATURAL);
}
void Canvas::icon(Icon kind,Rect r,Color c) {
    if(kind==Icon::None) return;
    const float k=std::min(r.w(),r.h())/24.f, w=k*1.85f;
    const float ox=(r.l+r.r)*.5f-12*k, oy=(r.t+r.b)*.5f-12*k;
    auto p=[=](float x,float y){return Point{ox+x*k,oy+y*k};};
    auto b=[=](float x,float y,float a,float h){return box(ox+x*k,oy+y*k,a*k,h*k);};
    auto l=[&](float x,float y,float u,float v){line(p(x,y),p(u,v),c,w);};
    auto q=[&](float x,float y,float a,float h,float rad=2.f){border(b(x,y,a,h),c,k*rad,w);};
    auto dot=[&](float x,float y,float rad){circle(p(x,y),k*rad,c);};
    switch(kind) {
    case Icon::Logo:
        q(2,3,15,12,2.8f); fill(b(7,8,15,13),c,3*k);
        line(p(10,14.6f),p(13,17.2f),0x057562,1.8f*k);
        line(p(13,17.2f),p(18.7f,11.7f),0x057562,1.8f*k);break;
    case Icon::Display:q(2,3,20,14);l(12,17,12,21);l(7,21,17,21);break;
    case Icon::Join:q(13,3,8,18);l(2,12,16,12);l(8,7,13,12);l(8,17,13,12);break;
    case Icon::Network:q(8,2,8,6);q(2,16,7,6);q(15,16,7,6);l(12,8,12,12);
        l(5.5f,12,18.5f,12);l(5.5f,12,5.5f,16);l(18.5f,12,18.5f,16);break;
    case Icon::History:ring(p(12,12),9*k,c,w);l(12,7,12,12);l(12,12,16,15);break;
    case Icon::Settings:l(3,6,8,6);l(14,6,21,6);ring(p(11,6),3*k,c,w);
        l(3,17,12,17);l(18,17,21,17);ring(p(15,17),3*k,c,w);break;
    case Icon::View:l(2,12,7,7);l(7,7,12,5.5f);l(12,5.5f,17,7);l(17,7,22,12);
        l(2,12,7,17);l(7,17,12,18.5f);l(12,18.5f,17,17);l(17,17,22,12);dot(12,12,3.3f);break;
    case Icon::Pen:l(4,16,16,4);l(16,4,20,8);l(20,8,8,20);l(8,20,3,21);l(3,21,4,16);
        l(13,7,17,11);break;
    case Icon::Cursor:l(4,3,20,12);l(20,12,13,13);l(13,13,10,20);l(10,20,4,3);break;
    case Icon::Shield:l(3.5f,6,12,2);l(12,2,20.5f,6);l(20.5f,6,19,15);l(19,15,12,22);
        l(12,22,5,15);l(5,15,3.5f,6); l(8.5f,11,11,13.5f);l(11,13.5f,16,8.5f);break;
    case Icon::Back:l(3,12,21,12);l(3,12,10,5);l(3,12,10,19);break;
    case Icon::Expand:case Icon::Down:l(5,9,12,16);l(12,16,19,9);break;
    case Icon::Collapse:l(5,15,12,8);l(12,8,19,15);break;
    case Icon::Palette:ring(p(12,12),9*k,c,w);dot(8,10,1.6f);dot(12,7,1.6f);
        dot(16,10,1.6f);dot(9,15,1.6f);break;
    case Icon::Undo:l(3,9,9,3);l(3,9,9,15);l(3,9,16,9);l(16,9,20,13);l(20,13,20,20);break;
    case Icon::Redo:l(21,9,15,3);l(21,9,15,15);l(21,9,8,9);l(8,9,4,13);l(4,13,4,20);break;
    case Icon::Trash:l(4,6,20,6);l(9,3,15,3);q(6,6,12,15);l(10,10,10,17);l(14,10,14,17);break;
    case Icon::Full:l(3,9,3,3);l(3,3,9,3);l(15,3,21,3);l(21,3,21,9);l(3,15,3,21);
        l(3,21,9,21);l(15,21,21,21);l(21,21,21,15);break;
    case Icon::Stats:fill(b(3,12,4,9),c,1*k);fill(b(10,7,4,14),c,k);
        fill(b(17,3,4,18),c,k);break;
    case Icon::Volume:case Icon::Muted:
        l(2,9,6,9);l(6,9,12,4);l(12,4,12,20);l(12,20,6,15);l(6,15,2,15);l(2,15,2,9);
        if(kind==Icon::Volume) {
            l(15,9,16.5f,12);l(16.5f,12,15,15);
            l(18.5f,6,21,10);l(21,10,21,14);l(21,14,18.5f,18);
        }else {l(16,9,22,15);l(22,9,16,15);}
        break;
    case Icon::Clipboard:q(5,4,14,17);q(9,2,6,4);l(9,11,15,11);l(9,15,13,15);break;
    case Icon::Stop:fill(b(5,5,14,14),c,3*k);break;
    case Icon::Check:l(4,12,9,17);l(9,17,20,6);break;
    case Icon::Close:l(5,5,19,19);l(19,5,5,19);break;
    case Icon::Copy:q(8,8,13,13);l(4,15,3,14);l(3,14,3,4);l(3,4,4,3);l(4,3,14,3);
        l(14,3,15,4);break;
    case Icon::Refresh:ring(p(12,12),8*k,c,w);l(15,9,21,9);l(21,9,21,3);break;
    case Icon::Keyboard:q(2,5,20,14);for (int i=0;i<4;++i) dot(6.f+i*4.f,10,1);
        l(7,14,17,14);break;
    case Icon::Dot:dot(12,12,5);break;
    case Icon::Arrow:l(3,21,20,4);l(11,4,20,4);l(20,4,20,13);break;
    case Icon::Text:l(4,5,20,5);l(12,5,12,20);l(8,20,16,20);break;
    case Icon::Mouse:q(5,2,14,20,7);l(12,6,12,10);break;
    case Icon::Info:ring(p(12,12),9*k,c,w);dot(12,8,1.25f);l(12,12,12,16);break;
    case Icon::Pause:l(8,5,8,19);l(16,5,16,19);break;
    case Icon::Play:l(6,4,19,12);l(19,12,6,20);l(6,20,6,4);break;
    case Icon::ChevronRight:l(9,5,16,12);l(16,12,9,19);break;
    case Icon::Sun:ring(p(12,12),4.2f*k,c,w);
        l(12,2.5f,12,5);l(12,19,12,21.5f);l(2.5f,12,5,12);l(19,12,21.5f,12);
        l(5.3f,5.3f,7.1f,7.1f);l(16.9f,16.9f,18.7f,18.7f);
        l(18.7f,5.3f,16.9f,7.1f);l(7.1f,16.9f,5.3f,18.7f);break;
    case Icon::Moon:
        l(15.5f,4,10.5f,5.8f);l(10.5f,5.8f,7.5f,10.2f);l(7.5f,10.2f,8.2f,15.4f);
        l(8.2f,15.4f,12.2f,19);l(12.2f,19,17.8f,18.6f);l(17.8f,18.6f,19.8f,15.4f);
        l(19.8f,15.4f,15.8f,15.2f);l(15.8f,15.2f,13,12.4f);l(13,12.4f,13.2f,8);
        l(13.2f,8,15.5f,4);break;
    case Icon::Marker:l(5,15,15,5);l(15,5,19,9);l(19,9,9,19);l(9,19,4,20);l(4,20,5,15);
        line(p(11,11),p(15,15),c,w*1.25f);break;
    case Icon::Highlighter:l(6,14,14,6);l(14,6,18,10);l(18,10,10,18);l(10,18,5,18);
        l(5,18,6,14);l(4,21,20,21);break;
    case Icon::Line:l(5,19,19,5);dot(5,19,1.8f);dot(19,5,1.8f);break;
    case Icon::Circle:ring(p(12,12),8*k,c,w);break;
    case Icon::Rect:q(4,5,16,14,2.2f);break;
    case Icon::Laser:dot(12,12,2.8f);l(12,3.5f,12,6.5f);l(12,17.5f,12,20.5f);
        l(3.5f,12,6.5f,12);l(17.5f,12,20.5f,12);break;
    case Icon::Eraser:l(7,19,19,19);l(5,14,13,6);l(13,6,19,12);l(19,12,12,19);
        l(12,19,7,19);l(7,19,5,14);l(10,9,16,15);break;
    default:break;
    }
}

ID2D1PathGeometry* Graphics::path(const sher::ink::Mark& mark,Rect area,ComPtr<ID2D1PathGeometry>& live) {
    if(area.l!=path_area.l || area.t!=path_area.t || area.r!=path_area.r || area.b!=path_area.b ||
       mark.style.session!=path_session || mark.style.monitor!=path_monitor) {
        discard_ink();path_area=area;
        path_session=mark.style.session;path_monitor=mark.style.monitor;
    }
    if(mark.finished) {
        if(const auto it=paths.find(mark.id);it!=paths.end())return it->second.Get();
        if(path_points+mark.points.size()>ink::Board::max_points || paths.size()>=ink::Board::max_marks)
            discard_ink();
    }
    ComPtr<ID2D1GeometrySink> sink;
    if(FAILED(d2d->CreatePathGeometry(live.GetAddressOf())) ||
       FAILED(live->Open(sink.GetAddressOf()))) return nullptr;
    sink->BeginFigure(ui::d2d(area.place(mark.points.front())),D2D1_FIGURE_BEGIN_HOLLOW);
    for(size_t i=1;i<mark.points.size();++i) sink->AddLine(ui::d2d(area.place(mark.points[i])));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if(FAILED(sink->Close()))return nullptr;
    if(mark.finished) {
        path_points+=mark.points.size();
        paths.emplace(mark.id,live);
    }
    return live.Get();
}
void Canvas::marks(const sher::ink::Board& board,Rect area,const sher::ink::Drafts* drafts) {
    if(!brush || area.w()<1 || area.h()<1 || (board.empty() && !drafts)) return;
    clip(area);
    const float scalar=area.h()/1080.f;
    const auto draw=[&](const sher::ink::Mark& m) {
        if(!m.visible() || m.points.empty())return;
        const auto& s=m.style;
        const auto a=area.place(m.points.front()), b=area.place(m.points.back());
        const auto c=s.rgb;
        const float opacity=s.opacity;
        const float w=std::max(.7f,s.width*scalar);
        const Rect r{std::min(a.x,b.x),std::min(a.y,b.y),std::max(a.x,b.x),std::max(a.y,b.y)};
        switch(s.tool) {
        case InkTool::Line:case InkTool::Arrow: {
            line(a,b,c,w,opacity);
            const float d=std::hypot(b.x-a.x,b.y-a.y);
            if(s.tool==InkTool::Arrow && d>1) {
                const float h=std::min(d*.45f,std::max(w*3.25f,15*scalar));
                const float ux=(b.x-a.x)*h/d, uy=(b.y-a.y)*h/d;
                line({b.x-ux-uy*.6f,b.y-uy+ux*.6f},b,c,w,opacity);
                line({b.x-ux+uy*.6f,b.y-uy-ux*.6f},b,c,w,opacity);
            } break;
        }
        case InkTool::Rectangle:border(r,c,0,w,opacity);break;
        case InkTool::Ellipse:
            target->DrawEllipse({{(a.x+b.x)/2,(a.y+b.y)/2},r.w()/2,r.h()/2},ink(c,opacity),w);break;
        case InkTool::Text:
            text(s.text,{a.x,a.y,area.r,area.b},std::max(5.f,s.text_size*scalar),
                 c,true,DWRITE_TEXT_ALIGNMENT_LEADING,false,opacity,true);break;
        case InkTool::Laser:
            for(size_t i=1;i<m.points.size();++i) {
                const float alpha=static_cast<float>(i)/static_cast<float>(m.points.size());
                line(area.place(m.points[i-1]),area.place(m.points[i]),c,w,alpha*.65f);
            }
            circle(b,std::max(8.f,w*2.1f),c,.3f);
            circle(b,std::max(4.f,w*.9f),c); circle(b,std::max(1.3f,w*.33f),0xFFFFFF);
            break;
        case InkTool::Pen:case InkTool::Marker:case InkTool::Highlighter: {
            if(m.points.size()==1) {circle(a,w*.5f,c,opacity);break;}
            ComPtr<ID2D1PathGeometry> scratch;
            if(auto* path=g.path(m,area,scratch))
                target->DrawGeometry(path,ink(c,opacity),w,
                    s.tool==InkTool::Highlighter?nullptr:g.rounded.Get());
            break;
        }
        default:break;
        }
    };
    for(const auto& m:board.marks())
        if(!drafts || !drafts->replaces(m.style))draw(m);
    if(drafts)for(const auto& m:drafts->slots())if(m.style.stroke)draw(m);
    unclip();
}
namespace {
constexpr auto bgraFormat=DXGI_FORMAT_B8G8R8A8_UNORM;
bool valid_surface(const Frame& f) noexcept {
    if(!f.surface || !f.surface->texture || !f.surface->usable || !f.bgra.empty() ||
       !f.width || !f.height || f.width>2560 || f.height>1440)return false;
    D3D11_TEXTURE2D_DESC desc{};f.surface->texture->GetDesc(&desc);
    return desc.Format==bgraFormat && desc.Width==f.width && desc.Height==f.height &&
           desc.MipLevels==1 && desc.ArraySize==1 && desc.SampleDesc.Count==1;
}
// If GPU presenter creation fails, even the first picture (which was already
// decoded on the GPU) must remain visible. Future pictures use packed BGRA.
bool recover_picture(ID2D1RenderTarget* rt,const Frame& frame,ID2D1Bitmap** out) noexcept {
    if(!valid_surface(frame))return false;
    auto* tex=frame.surface->texture.Get();
    ComPtr<ID3D11Device> dev;tex->GetDevice(&dev);
    D3D11_TEXTURE2D_DESC d{};tex->GetDesc(&d);
    d.BindFlags=d.MiscFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> read;
    if(!dev || FAILED(dev->CreateTexture2D(&d,nullptr,&read)))return false;
    ComPtr<ID3D11DeviceContext> ctx;dev->GetImmediateContext(&ctx);
    ctx->CopyResource(read.Get(),tex);
    D3D11_MAPPED_SUBRESOURCE map{};
    if(FAILED(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&map)))return false;
    const auto p=D2D1::BitmapProperties(D2D1::PixelFormat(bgraFormat,D2D1_ALPHA_MODE_IGNORE),96,96);
    const bool ok=map.pData && map.RowPitch>=frame.width*4 &&
        SUCCEEDED(rt->CreateBitmap({frame.width,frame.height},map.pData,map.RowPitch,p,out));
    ctx->Unmap(read.Get(),0);
    return ok;
}
}

// Direct2D wraps the decoder's own BGRA texture. Its device is explicitly
// multithread-protected. The renderer never opens cross-process shared handles.
// Only the UI thread touches these D2D objects or calls Present.
struct WindowPaint::VideoTarget {
    struct Source {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID2D1Bitmap1> bitmap;
    };
    ComPtr<ID2D1DeviceContext> ctx;
    ComPtr<IDXGISwapChain1> chain;
    std::shared_ptr<std::atomic_bool> generation;
    std::shared_ptr<const media::DisplaySurface> active;
    std::array<Source,4> sources{};
    size_t next{};
    ID2D1Bitmap1* image{};
    float scale{};
    bool init(HWND hwnd,Graphics& g,D2D1_SIZE_U size,const media::DisplaySurface& surface) noexcept {
        ComPtr<ID3D11Device> dev;surface.texture->GetDevice(&dev);
        ComPtr<IDXGIDevice1> dx;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        ComPtr<ID2D1Factory1> factory2d;
        ComPtr<ID2D1Device> dev2d;
        if(!dev || FAILED(dev.As(&dx)) || FAILED(dx->GetAdapter(&adapter)) ||
           FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) ||
           FAILED(g.d2d.As(&factory2d)) || FAILED(factory2d->CreateDevice(dx.Get(),&dev2d)) ||
           FAILED(dev2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE,&ctx)))return false;
        DXGI_SWAP_CHAIN_DESC1 d{};
        d.Width=size.width;d.Height=size.height;d.Format=bgraFormat;
        d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.SampleDesc.Count=1;d.BufferCount=1;
        // This HWND also hosts GDI edits and a software dashboard outside the
        // session: DXGI flip model would suppress those mixed-mode updates.
        d.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
        if(FAILED(dx->SetMaximumFrameLatency(1)) ||
           FAILED(factory->CreateSwapChainForHwnd(dev.Get(),hwnd,&d,nullptr,nullptr,&chain)) ||
           FAILED(factory->MakeWindowAssociation(hwnd,DXGI_MWA_NO_ALT_ENTER)))return false;
        generation=surface.usable;
        return bind();
    }
    bool bind() noexcept {
        ComPtr<IDXGISurface> buffer;
        ComPtr<ID2D1Bitmap1> target;
        const auto props=D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(bgraFormat,D2D1_ALPHA_MODE_IGNORE),96,96);
        if(FAILED(chain->GetBuffer(0,IID_PPV_ARGS(&buffer))) ||
           FAILED(ctx->CreateBitmapFromDxgiSurface(buffer.Get(),&props,&target)))return false;
        ctx->SetTarget(target.Get());ctx->SetDpi(96,96);
        return true;
    }
    bool resize(D2D1_SIZE_U size) noexcept {
        ctx->SetTarget(nullptr);
        return SUCCEEDED(chain->ResizeBuffers(0,size.width,size.height,DXGI_FORMAT_UNKNOWN,0)) && bind();
    }
    bool select(const Frame& frame,float dpiScale) noexcept {
        active=frame.surface;scale=dpiScale;
        auto* tex=active->texture.Get();
        for(const auto& s:sources)if(s.texture.Get()==tex){image=s.bitmap.Get();return true;}
        ComPtr<IDXGISurface> surface;
        ComPtr<ID2D1Bitmap1> input;
        const auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(bgraFormat,D2D1_ALPHA_MODE_IGNORE),96,96);
        if(FAILED(tex->QueryInterface(IID_PPV_ARGS(&surface))) ||
           FAILED(ctx->CreateBitmapFromDxgiSurface(surface.Get(),&props,&input)))return false;
        image=input.Get();
        sources[next]={active->texture,std::move(input)};
        next=(next+1)%sources.size();
        return true;
    }
    bool draw(const Frame& frame,Rect area) const noexcept {
        if(!active || active!=frame.surface || !image)return false;
        const auto dest=d2d(area);
        // Multi-sample when shrinking thin strokes; keep 1:1 desktop pixels
        // crisp and avoid the cost of a full high-quality scale pass.
        const float ratio=std::min(area.w()/float(frame.width),area.h()/float(frame.height))*scale;
        const auto mode=ratio<.9f?D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR:
            ratio>1.1f?D2D1_INTERPOLATION_MODE_CUBIC:D2D1_INTERPOLATION_MODE_LINEAR;
        ctx->DrawBitmap(image,&dest,1.f,mode,nullptr,nullptr);
        return true;
    }
    Presentation present(bool nonblocking) noexcept {
        // Keep active alive until every texture read is submitted to the same
        // immediate context. Only then may the decoder recycle this slot.
        const auto result=FAILED(ctx->EndDraw())?Presentation::Lost:
            present_result(chain->Present(0,nonblocking?DXGI_PRESENT_DO_NOT_WAIT:0));
        active.reset();image=nullptr;
        // A congested queue or hidden HWND is not a broken decoder. Retain
        // the swap chain and retry the newest frame on the next normal wake.
        if(result==Presentation::Lost)generation->store(false);
        return result;
    }
};
WindowPaint::WindowPaint()=default;
WindowPaint::~WindowPaint()=default;
void WindowPaint::clear_video() {
    display_.reset();has_frame_=false;
    frame_session_=frame_monitor_=frame_serial_=0;bitmap_.Reset();
}
void WindowPaint::release() {clear_video();target_.Reset();hwnd_=nullptr;size_={};}
ID2D1RenderTarget* WindowPaint::begin(HWND hwnd,Graphics& g,float scale,bool video_surface,const Frame* frame) {
    RECT r{};
    if(!GetClientRect(hwnd,&r) || r.right<=0 || r.bottom<=0) return nullptr;
    const D2D1_SIZE_U size{static_cast<UINT32>(r.right),static_cast<UINT32>(r.bottom)};
    // Don't create an adapter/device just to paint an idle request-code card. A viewer
    // (or explicit preview) is rebuilt on the normal accelerated target instead.
    if(hwnd_!=hwnd || accelerated_!=video_surface) release();
    if(video_surface && frame && valid_surface(*frame) && frame->surface->usable->load()){
        if(target_ || (display_ && display_->generation!=frame->surface->usable))release();
        bool ok=true;
        if(!display_){
            display_.reset(new(std::nothrow) VideoTarget());
            ok=display_ && display_->init(hwnd,g,size,*frame->surface);
        }else if(size.width!=size_.width || size.height!=size_.height)ok=display_->resize(size);
        if(ok && display_->select(*frame,scale)){
            hwnd_=hwnd;size_=size;accelerated_=true;
            display_->ctx->BeginDraw();
            display_->ctx->SetTransform(D2D1::Matrix3x2F::Scale(scale,scale));
            return display_->ctx.Get();
        }
        frame->surface->usable->store(false);
    }
    if(display_)release();
    if(!target_) {
        accelerated_=video_surface;
        const auto kind=video_surface ? D2D1_RENDER_TARGET_TYPE_DEFAULT : D2D1_RENDER_TARGET_TYPE_SOFTWARE;
        auto p=D2D1::RenderTargetProperties(kind,D2D1::PixelFormat(
            DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE),96,96);
        auto hp=D2D1::HwndRenderTargetProperties(hwnd,size,D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        if(FAILED(g.d2d->CreateHwndRenderTarget(p,hp,target_.GetAddressOf()))) return nullptr;
        hwnd_=hwnd;
    } else if(size.width!=size_.width || size.height!=size_.height) {
        if(FAILED(target_->Resize(size))) {release();return nullptr;}
    }
    size_=size;
    target_->BeginDraw();
    target_->SetTransform(D2D1::Matrix3x2F::Scale(scale,scale));
    return target_.Get();
}
bool WindowPaint::end(bool nonblocking) {
    result_=Presentation::Ready;
    if(display_) {
        result_=display_->present(nonblocking);
        if(result_==Presentation::Lost)release();
        return result_==Presentation::Ready || (!nonblocking && result_==Presentation::Occluded);
    }
    if(!target_ || FAILED(target_->EndDraw())) {result_=Presentation::Lost;release();return false;}
    return true;
}
bool WindowPaint::video(const std::shared_ptr<const Frame>& f,Rect area) {
    if (!f || !f->width || !f->height || f->width>8192 || f->height>8192 || area.w()<1 || area.h()<1)
        return false;
    if(display_)return display_->draw(*f,area);
    if(!target_ || (f->surface?!valid_surface(*f):
        f->bgra.size()!=static_cast<size_t>(f->width)*f->height*4u))return false;
    if(bitmap_ && (bitmap_->GetPixelSize().width!=f->width || bitmap_->GetPixelSize().height!=f->height))
        clear_video();
    const bool same=has_frame_ && frame_session_==f->session &&
                    frame_monitor_==f->monitor && frame_serial_==f->serial;
    if(f->surface && (!same || !bitmap_)) {
        clear_video();
        if(!recover_picture(target_.Get(),*f,bitmap_.GetAddressOf()))return false;
        frame_session_=f->session;frame_monitor_=f->monitor;frame_serial_=f->serial;has_frame_=true;
    } else if(!bitmap_) {
        auto p=D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE),96,96);
        if(FAILED(target_->CreateBitmap({f->width,f->height},f->bgra.data(),f->width*4u,p,
                                       bitmap_.GetAddressOf()))) return false;
        frame_session_=f->session;frame_monitor_=f->monitor;frame_serial_=f->serial;has_frame_=true;
    } else if(!same) {
        if(FAILED(bitmap_->CopyFromMemory(nullptr,f->bgra.data(),f->width*4u))) {clear_video();return false;}
        frame_session_=f->session;frame_monitor_=f->monitor;frame_serial_=f->serial;has_frame_=true;
    }
    target_->DrawBitmap(bitmap_.Get(),d2d(area),1,D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    return true;
}
}  // namespace sher::ui
