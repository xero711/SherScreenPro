#include "overlay/layer.h"

namespace sher::ui {
bool Layer::exclude(HWND hwnd) noexcept {
    constexpr DWORD exclude=0x11; // WDA_EXCLUDEFROMCAPTURE (10 2004+)
    if(!hwnd || !SetWindowDisplayAffinity(hwnd,exclude)) return false;
    DWORD actual{};
    return GetWindowDisplayAffinity(hwnd,&actual)!=FALSE && actual==exclude;
}
void Layer::release() {
    target_.Reset();
    if(dc_ && old_) SelectObject(dc_,old_);
    if(bitmap_) DeleteObject(bitmap_);
    if(dc_) DeleteDC(dc_);
    dc_=nullptr; old_=nullptr; bitmap_=nullptr; width_=0; height_=0;
}
bool Layer::resize(Graphics& g,LONG w,LONG h) {
    if(w<1 || h<1 || w>16384 || h>16384 || int64_t(w)*h>40000000) return false;
    if(target_ && w==width_ && h==height_) return true;
    release();
    dc_=CreateCompatibleDC(nullptr); if(!dc_) return false;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biPlanes=1; bmi.bmiHeader.biBitCount=32;
    bmi.bmiHeader.biWidth=w; bmi.bmiHeader.biHeight=-h;
    bmi.bmiHeader.biCompression=BI_RGB;
    void* bits{};
    bitmap_=CreateDIBSection(dc_,&bmi,DIB_RGB_COLORS,&bits,nullptr,0);
    if(!bitmap_ || !bits) {release();return false;}
    old_=SelectObject(dc_,bitmap_);
    if(!old_ || old_==HGDI_ERROR) {old_=nullptr;release();return false;}
    const auto p=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED),96,96);
    const RECT r{0,0,w,h};
    if(FAILED(g.d2d->CreateDCRenderTarget(&p,target_.GetAddressOf())) ||
       FAILED(target_->BindDC(dc_,&r))) {release();return false;}
    target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    width_=w; height_=h; return true;
}
bool Layer::show(HWND hwnd, HWND hud, RECT bounds, Graphics& g,
                 const ink::Board& board, bool interactive) {
    if(!IsWindow(hwnd) || !IsWindow(hud)) return false;
    if(!interactive && board.empty()) {
        ShowWindow(hwnd,SW_HIDE);
        release(); return true;
    }
    if(!resize(g,bounds.right-bounds.left,bounds.bottom-bounds.top)) return false;
    auto style=GetWindowLongPtrW(hwnd,GWL_EXSTYLE);
    const auto next=interactive ? (style&~LONG_PTR(WS_EX_TRANSPARENT)) : (style|WS_EX_TRANSPARENT);
    const bool changed=next!=style || interactive_!=interactive || !IsWindowVisible(hwnd);
    if(next!=style && !SetWindowLongPtrW(hwnd,GWL_EXSTYLE,next)) return false;
    interactive_=interactive;
    target_->BeginDraw();
    // Fully transparent pixels are click-through even without WS_EX_TRANSPARENT.
    // Use alpha 1/255 only during an explicit, local drawing gesture/mode.
    target_->Clear(D2D1::ColorF(0u,interactive ? 1.f/255.f : 0.f));
    Canvas c(g,target_.Get());
    c.marks(board,box(0,0,static_cast<float>(width_),static_cast<float>(height_)));
    if(FAILED(target_->EndDraw())) {release();return false;}
    POINT at{bounds.left,bounds.top}, origin{};
    SIZE size{width_,height_};
    BLENDFUNCTION blend{AC_SRC_OVER,0,255,AC_SRC_ALPHA};
    if(!UpdateLayeredWindow(hwnd,nullptr,&at,&size,dc_,&origin,0,&blend,ULW_ALPHA)) return false;
    if(changed) {
        if(!SetWindowPos(hwnd,HWND_TOPMOST,0,0,0,0,
            SWP_NOACTIVATE|SWP_FRAMECHANGED|SWP_NOMOVE|SWP_NOSIZE|SWP_SHOWWINDOW)) return false;
        // The stop control must remain above even the input-opaque drawing layer.
        if(!SetWindowPos(hud,HWND_TOPMOST,0,0,0,0,SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOSIZE)) return false;
    }
    return true;
}
}  // namespace sher::ui
