// The HWND is never shown. We inspect our own generated swap-chain buffer,
// never a desktop/window capture, and do not request network or input access.
#include "encoder/codec.h"
#include "renderer/surface.h"
#include "ui/paint.h"
#include <d2d1_1.h>
#include <iostream>
#include <thread>
#include <set>

namespace {
using namespace sher;
using namespace sher::media;
struct HiddenWindow {
    HWND h=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,L"STATIC",L"Generated frame test",
                          WS_POPUP,0,0,640,360,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    ~HiddenWindow(){if(h)DestroyWindow(h);}
};
void sample_target(Device& d,ID2D1RenderTarget* target){
    ComPtr<ID2D1DeviceContext> context;
    check(target->QueryInterface(IID_PPV_ARGS(&context)),"D2D device context");
    check(context->Flush(),"submit generated picture");
    ComPtr<ID2D1Image> image;context->GetTarget(&image);
    ComPtr<ID2D1Bitmap1> bitmap;check(image.As(&bitmap),"render bitmap");
    ComPtr<IDXGISurface> surface;check(bitmap->GetSurface(&surface),"render surface");
    Texture texture;check(surface.As(&texture),"render texture");
    const auto size=bitmap->GetPixelSize();
    std::vector<uint8_t> bytes(size_t(size.width)*size.height*4);
    Device::Readback probe;probe.copy(d,texture.Get(),0,bytes,{size.width,size.height});
    const auto at=[&](UINT x,UINT y){return &bytes[(size_t(y)*size.width+x)*4];};
    const auto* blue=at(size.width/2,size.height*3/4);
    const auto* red=at(8,8);
    demand(blue[0]>100 && blue[1]>30 && blue[2]<70,"generated video pixels");
    demand(red[2]>220 && red[1]<30 && red[0]<30,"D2D overlay pixels");
}
void draw(ui::WindowPaint& paint,HWND h,ui::Graphics& g,const std::shared_ptr<const Frame>& frame,
          bool gpu,Device* probe=nullptr){
    auto* target=paint.begin(h,g,1.f,true,frame.get());
    demand(target && paint.direct()==gpu,"unexpected presentation path");
    target->Clear(D2D1::ColorF(0u));
    const auto size=target->GetPixelSize();
    const auto area=ui::box(0,0,float(size.width),float(size.height));
    demand(paint.video(frame,area),"draw generated video");
    ui::Canvas canvas(g,target);
    canvas.fill(ui::box(0,0,16,16),0xff0000);
    if(probe)sample_target(*probe,target);
    demand(paint.end(),"present generated video");
}
int run(bool full){
    Apartment apartment;Runtime mf;
    HiddenWindow window;if(!window.h)return 77;
    ui::Graphics g;demand(g.init(),"Direct2D initialization");
    ui::WindowPaint paint;
    Device device;if(!device.protected_context)return 77;
    const Dims size=full?Dims{2560,1440}:Dims{1280,720};
    auto test=synthetic(device,size);
    Encoder encoder(device,size,120,full?24000000u:9000000u);
    auto decoder=std::make_unique<Decoder>(device,size,120);
    unsigned sent{},encoded{},decoded{};
    std::set<ID3D11Texture2D*> surfaces;
    std::shared_ptr<Frame> held;
    std::shared_ptr<std::atomic_bool> first;
    const auto start=now();
    while(decoded<24 && elapsed(start)<15000.){
        bool progress=false;
        if(sent-encoded<2 && encoder.can_submit()){
            pattern(device,test.Get(),sent);
            if(encoder.submit(test.Get())){++sent;progress=true;}
        }
        Packet packet;
        while(encoder.receive(packet)){
            ++encoded;progress=true;
            demand(decoder->submit(packet.bytes),"decode generated video");
            while(auto f=decoder->receive(true)){
                ++decoded;
                f->session=11;f->monitor=23;f->serial=decoded;
                if(decoded<=20){
                    demand(f->surface && f->bgra.empty(),"expected GPU-only decoded payload");
                    surfaces.insert(f->surface->texture.Get());
                    if(decoded==1){
                        first=f->surface->usable;held=f;
                        draw(paint,window.h,g,f,true,&device);
                        draw(paint,window.h,g,f,true); // no new frame: keep the last one visible
                    }else{
                        demand(f->surface!=held->surface,"overwrote retained picture");
                        if(decoded==5)demand(SetWindowPos(window.h,nullptr,0,0,800,450,
                          SWP_NOMOVE|SWP_NOACTIVATE|SWP_NOZORDER)!=FALSE,"resize hidden window");
                        draw(paint,window.h,g,f,true,decoded==5?&device:nullptr);
                    }
                    if(decoded==20){
                        demand(surfaces.size()>=2 && surfaces.size()<=4,"unbounded surface pool");
                        first->store(false); // emulate unsupported direct presentation
                        draw(paint,window.h,g,f,false);
                    }
                }else{
                    demand(!f->surface && f->bgra.size()==size_t(size.w)*size.h*4,"CPU fallback");
                    draw(paint,window.h,g,f,false);
                }
                if(decoded>=24)break;
            }
            if(decoded>=24)break;
        }
        if(!progress)std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    demand(decoded==24,"generated presentation deadline");
    const bool hardware=decoder->hardware();
    decoder.reset(); // held remains a legal immutable snapshot after decoder shutdown
    paint.clear_video();draw(paint,window.h,g,held,false);
    // A new adapter/device generation must not inherit stale resources or the
    // previous stream's presentation failure.
    Device next;
    auto f=std::make_shared<Frame>();f->width=size.w;f->height=size.h;
    f->session=11;f->monitor=24;f->serial=1;
    auto texture=synthetic(next,size);pattern(next,texture.Get(),2);
    f->surface=std::make_shared<DisplaySurface>(texture,std::make_shared<std::atomic_bool>(true));
    draw(paint,window.h,g,f,true,&next);
    paint.clear_video();
    auto* idle=paint.begin(window.h,g,1.f,false);
    demand(idle && !paint.direct(),"idle paint after GPU");
    idle->Clear(D2D1::ColorF(0u));demand(paint.end(),"restore software dashboard");
    paint.release();
    std::cout<<"generated="<<size.w<<"x"<<size.h<<"@120 decoded="<<decoded
             <<" direct=20 fallback=4 textures="<<surfaces.size()<<" DXVA="<<hardware
             <<" resize, static redraw, overlay, replacement device and shutdown OK\n";
    return 0;
}
}
int main(int argc,char** argv){
    try{return run(argc==2 && std::string_view(argv[1])=="--1440p");}
    catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
