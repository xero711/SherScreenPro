#include "capture/device.h"
#include <roapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <atomic>
#include <cmath>
#include <limits>
#include <optional>
namespace sher::media {
namespace wc=winrt::Windows::Graphics::Capture;
namespace wd=winrt::Windows::Graphics::DirectX;
namespace {
BOOL CALLBACK enumerate(HMONITOR h,HDC,LPRECT,LPARAM context) noexcept {
    auto& out=*reinterpret_cast<std::vector<Monitor>*>(context);
    MONITORINFOEXW info{};
    info.cbSize=sizeof(info);
    if(GetMonitorInfoW(h,&info)) {
        try {
            std::wstring name=info.szDevice;
            auto idx=name.find(L"DISPLAY");
            if(idx!=std::wstring::npos) name=name.substr(idx);
            name+=L"  "+std::to_wstring(info.rcMonitor.right-info.rcMonitor.left)+L" × "+std::to_wstring(info.rcMonitor.bottom-info.rcMonitor.top);
            out.push_back({reinterpret_cast<uint64_t>(h),std::move(name),info.rcMonitor,(info.dwFlags&MONITORINFOF_PRIMARY)!=0});
        } catch(...) {return FALSE;}
    }
    return TRUE;
}
D3D11_TEXTURE2D_DESC describe(ID3D11Texture2D* tex) {
    D3D11_TEXTURE2D_DESC desc{}; tex->GetDesc(&desc);return desc;
}
}
std::vector<Monitor> monitors(){
    std::vector<Monitor> out;
    if (!EnumDisplayMonitors(nullptr,nullptr,enumerate,reinterpret_cast<LPARAM>(&out))) out.clear();
    std::stable_sort(out.begin(),out.end(),[](auto& a,auto& b){return a.primary&&!b.primary;});
    return out;
}
bool matches(const Monitor& monitor){
    MONITORINFO info{}; info.cbSize=sizeof(info);
    return monitor.id&&GetMonitorInfoW(reinterpret_cast<HMONITOR>(monitor.id),&info)&&EqualRect(&info.rcMonitor,&monitor.bounds);
}
Dims scale_to(Dims source,int height) {
    demand(source.w>0&&source.h>0&&source.w<=32768&&source.h<=32768,"invalid source dimensions");
    const auto target=height==0?1440:std::clamp(height,1,1440);
    const double ratio=std::min({1.0,double(target)/source.h, double(2560)/source.w});
    return {std::max(2u,UINT(std::lround(source.w*ratio/2.0))*2),std::max(2u,UINT(std::lround(source.h*ratio/2.0))*2)};
}
Device::Device(HMONITOR selected,UINT adapterIndex) {
    demand(!selected||adapterIndex==UINT_MAX,"explicit adapter conflicts with monitor");
    ComPtr<IDXGIFactory6> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"DXGI factory");
    ComPtr<IDXGIAdapter1> adapter;
    for(UINT n=0;;++n) {
        ComPtr<IDXGIAdapter1> test;
        if(FAILED(factory->EnumAdapterByGpuPreference(n,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,IID_PPV_ARGS(&test)))) break;
        DXGI_ADAPTER_DESC1 ad{}; if(FAILED(test->GetDesc1(&ad))||(ad.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        if (!selected){if(adapterIndex!=UINT_MAX&&n!=adapterIndex)continue;adapter=test;break;}
        for(UINT i=0;;i++){
            ComPtr<IDXGIOutput> out;
            if(FAILED(test->EnumOutputs(i,&out))) break;
            DXGI_OUTPUT_DESC details{};
            if(SUCCEEDED(out->GetDesc(&details))&&details.AttachedToDesktop&&details.Monitor==selected){
                adapter=test; check(out.As(&output),"DXGI output");break;
            }
        }
        if(adapter) break;
    }
    demand(adapterIndex==UINT_MAX||adapter,"GPU not found");
    // WGC may capture virtual/indirect displays via another GPU, but DXGI fallback
    // is then prohibited: no output was selected on that device.
    constexpr UINT flags=D3D11_CREATE_DEVICE_BGRA_SUPPORT|D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    const D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_11_0};
    check(D3D11CreateDevice(adapter.Get(),adapter?D3D_DRIVER_TYPE_UNKNOWN:D3D_DRIVER_TYPE_HARDWARE,nullptr,
                            flags,levels,2,D3D11_SDK_VERSION,&d3d,nullptr,&context),"create D3D11 video device");
    if(!adapter){
        ComPtr<IDXGIDevice> device; ComPtr<IDXGIAdapter> base;
        check(d3d.As(&device),"DXGI device"); check(device->GetAdapter(&base),"default adapter");
        check(base.As(&adapter),"adapter1");
    }
    check(adapter->GetDesc1(&description),"adapter description");
    ComPtr<ID3D10Multithread> mt;
    if(SUCCEEDED(context.As(&mt))){
        mt->SetMultithreadProtected(TRUE);
        protected_context=mt->GetMultithreadProtected()!=FALSE;
    }
    UINT token{};
    check(MFCreateDXGIDeviceManager(&token,&dxgi),"MF DXGI device manager");
    check(dxgi->ResetDevice(d3d.Get(),token),"attach device manager");
}
Texture Device::surface(Dims size,DXGI_FORMAT format, UINT bind){
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width=size.w;desc.Height=size.h;desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=format;desc.Usage=D3D11_USAGE_DEFAULT;desc.BindFlags=bind;
    Texture texture;check(d3d->CreateTexture2D(&desc,nullptr,&texture),"video surface");return texture;
}
void Device::Readback::copy(Device& dev,ID3D11Texture2D* tex,UINT sub,std::span<uint8_t> dest,Dims crop){
    auto in=describe(tex);
    demand(crop.w&&crop.h&&crop.w<=in.Width&&crop.h<=in.Height&&sub<in.ArraySize,"invalid readback crop");
    const bool nv12=in.Format==DXGI_FORMAT_NV12;
    const size_t pitch=nv12?crop.w:4ull*crop.w;
    const size_t extent=nv12?crop.h*3/2:crop.h;
    demand(pitch*extent<=dest.size(),"destination too small");
    const auto old=staging?describe(staging.Get()):D3D11_TEXTURE2D_DESC{};
    if(in.Width!=old.Width||in.Height!=old.Height||in.Format!=old.Format){
        in.Usage=D3D11_USAGE_STAGING;in.ArraySize=1;in.MipLevels=1;
        in.BindFlags=in.MiscFlags=0;in.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        check(dev.d3d->CreateTexture2D(&in,nullptr,staging.ReleaseAndGetAddressOf()),"staging surface");
    }
    dev.context->CopySubresourceRegion(staging.Get(),0,0,0,0,tex,sub,nullptr);
    D3D11_MAPPED_SUBRESOURCE data{};
    check(dev.context->Map(staging.Get(),0,D3D11_MAP_READ,0,&data),"read GPU surface");
    const auto* src=static_cast<const uint8_t*>(data.pData);
    if(pitch>data.RowPitch){dev.context->Unmap(staging.Get(),0);throw std::runtime_error("invalid GPU pitch");}
    if(!nv12&&pitch==data.RowPitch){
        memcpy(dest.data(),src,pitch*extent);   // one copy when rows are contiguous
    }else{
        for(UINT y=0;y<extent;++y){
            const UINT sy=y>=crop.h?in.Height+y-crop.h:y;
            memcpy(dest.data()+y*pitch,src+size_t(sy)*data.RowPitch,pitch);
        }
    }
    dev.context->Unmap(staging.Get(),0);
}
void Converter::convert(ID3D11Texture2D* in,UINT sub,ID3D11Texture2D* out,Dims crop,UINT rotation,UINT outputSlice) {
    auto a=describe(in),b=describe(out);
    Dims size{a.Width,a.Height},target{b.Width,b.Height};
    if(!crop.w)crop=size;
    demand(crop.w&&crop.h&&crop.w<=size.w&&crop.h<=size.h&&sub<a.ArraySize&&rotation<4,"invalid video rectangle");
    demand(b.MipLevels==1&&outputSlice<b.ArraySize,"invalid processor output slice");
    if(!vp_||source_!=size||output_!=target||rotation_!=rotation||
       inputFormat_!=a.Format||outputFormat_!=b.Format) {
        outputs_={};nextOutput_=0;
        vp_.Reset();enumerator_.Reset();video_.Reset();vc_.Reset();
        check(dev_.d3d.As(&video_),"D3D11 video support");check(dev_.context.As(&vc_),"D3D11 video context");
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
        desc.InputFrameFormat=D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        desc.InputFrameRate=desc.OutputFrameRate={fps_,1};
        desc.InputWidth=size.w;desc.InputHeight=size.h;desc.OutputWidth=target.w;desc.OutputHeight=target.h;
        desc.Usage=D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        auto selectProcessor=[&](){
            enumerator_.Reset();vp_.Reset();
            HRESULT hr=video_->CreateVideoProcessorEnumerator(&desc,&enumerator_);
            return FAILED(hr)?hr:video_->CreateVideoProcessor(enumerator_.Get(),0,&vp_);
        };
        HRESULT hr=selectProcessor();
        if(FAILED(hr)&&fps_!=60) {
            // Some older drivers reject a high-rate capability hint. A 1:1
            // progressive blit has no frame clock: never cap the actual stream.
            desc.InputFrameRate=desc.OutputFrameRate={60,1};
            hr=selectProcessor();
        }
        if(FAILED(hr)) {
            desc.Usage=D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
            check(selectProcessor(),"video processor");
        }
        vc_->VideoProcessorSetStreamAutoProcessingMode(vp_.Get(),0,FALSE);
        vc_->VideoProcessorSetStreamFrameFormat(vp_.Get(),0,D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        if(rotation){
            D3D11_VIDEO_PROCESSOR_CAPS caps{}; check(enumerator_->GetVideoProcessorCaps(&caps),"video processor capabilities");
            demand((caps.FeatureCaps&D3D11_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION)!=0,"unsupported monitor rotation");
            vc_->VideoProcessorSetStreamRotation(vp_.Get(),0,TRUE,static_cast<D3D11_VIDEO_PROCESSOR_ROTATION>(rotation));
        }
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE input{},output{};
        input.YCbCr_Matrix=output.YCbCr_Matrix=1;
        input.Nominal_Range=(a.Format==DXGI_FORMAT_NV12)?D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235:D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        output.Nominal_Range=(b.Format==DXGI_FORMAT_NV12)?D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235:D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
        vc_->VideoProcessorSetStreamColorSpace(vp_.Get(),0,&input);vc_->VideoProcessorSetOutputColorSpace(vp_.Get(),&output);
        source_=size;output_=target;rotation_=rotation;inputFormat_=a.Format;outputFormat_=b.Format;
    }
    RECT src{0,0,LONG(crop.w),LONG(crop.h)},dst{0,0,LONG(target.w),LONG(target.h)};
    vc_->VideoProcessorSetStreamSourceRect(vp_.Get(),0,TRUE,&src);
    vc_->VideoProcessorSetStreamDestRect(vp_.Get(),0,TRUE,&dst);
    vc_->VideoProcessorSetOutputTargetRect(vp_.Get(),TRUE,&dst);
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC id{};
    id.ViewDimension=D3D11_VPIV_DIMENSION_TEXTURE2D;id.Texture2D.ArraySlice=sub;
    // Only cache bounded output resources. In particular, retaining a capture
    // input view would pin WGC's pool or a DXGI duplication texture.
    ID3D11VideoProcessorOutputView* ov{};
    for(const auto& slot:outputs_)if(slot.texture==out && slot.slice==outputSlice){
        ov=slot.view.Get();break;
    }
    if(!ov){
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC od{};
        if(b.ArraySize>1){
            od.ViewDimension=D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
            od.Texture2DArray.FirstArraySlice=outputSlice;
            od.Texture2DArray.ArraySize=1;
        }else od.ViewDimension=D3D11_VPOV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorOutputView> view;
        check(video_->CreateVideoProcessorOutputView(out,enumerator_.Get(),&od,&view),"processor output view");
        ov=view.Get();outputs_[nextOutput_]={out,outputSlice,std::move(view)};
        nextOutput_=(nextOutput_+1)%outputs_.size();
    }
    ComPtr<ID3D11VideoProcessorInputView> iv;
    check(video_->CreateVideoProcessorInputView(in,enumerator_.Get(),&id,&iv),"processor input view");
    D3D11_VIDEO_PROCESSOR_STREAM stream{};stream.Enable=TRUE;stream.pInputSurface=iv.Get();
    check(vc_->VideoProcessorBlt(vp_.Get(),ov,0,1,&stream),"GPU scale/convert");
}
struct Capture::Impl {
    static constexpr int poolDepth=3;
    Device& device;
    Monitor selected;
    std::shared_ptr<void> arrivedEvent;
    wc::GraphicsCaptureItem item{nullptr};
    wc::Direct3D11CaptureFramePool pool{nullptr};
    wc::GraphicsCaptureSession session{nullptr};
    wc::Direct3D11CaptureFrame frame{nullptr};
    winrt::event_token arrivedToken{},closedToken{};
    const std::shared_ptr<std::atomic<bool>> closed=std::make_shared<std::atomic<bool>>(false);
    bool watchesClose{};
    bool subscribed{};
    ComPtr<IDXGIOutputDuplication> dup;
    bool held{};
    Texture current;
    UINT rot{};
    Impl(Device& d,const Monitor& m):device(d),selected(m) {
        demand(matches(selected),"monitor changed");
        if(HANDLE ev=CreateEventW(nullptr,FALSE,FALSE,nullptr))
            arrivedEvent.reset(ev,[](HANDLE h){CloseHandle(h);});
        try {
            auto factory=winrt::get_activation_factory<wc::GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
            winrt::check_hresult(factory->CreateForMonitor(reinterpret_cast<HMONITOR>(m.id),
               winrt::guid_of<wc::GraphicsCaptureItem>(),winrt::put_abi(item)));
            // The item may be closed independently of the stream transport.
            // The callback must not capture Impl: a final callback can arrive
            // after unsubscription. A closure is terminal, not an excuse to
            // try a different backend or continue transmitting the cache.
            closedToken=item.Closed([flag=closed,wake=arrivedEvent](auto&&,auto&&) noexcept {
                flag->store(true,std::memory_order_release);
                if(wake)SetEvent(wake.get());
            });
            watchesClose=true;
            ComPtr<IDXGIDevice> dx;check(d.d3d.As(&dx),"WGC device");
            winrt::com_ptr<IInspectable> surface;
            winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dx.Get(),surface.put()));
            auto winDevice=surface.as<wd::Direct3D11::IDirect3DDevice>();
            // 3 pool buffers avoid DWM stalling on 120-240Hz monitors while we drain to latest.
            pool=wc::Direct3D11CaptureFramePool::CreateFreeThreaded(winDevice,wd::DirectXPixelFormat::B8G8R8A8UIntNormalized,poolDepth,item.Size());
            if(arrivedEvent) {
                // A final free-threaded callback may outlive unsubscription.
                arrivedToken=pool.FrameArrived([ev=arrivedEvent](auto&&,auto&&) noexcept { SetEvent(ev.get()); });
                subscribed=true;
            }
            session=pool.CreateCaptureSession(item);
            session.IsCursorCaptureEnabled(true);
            // 1ms floor (10,000 100ns ticks) avoids Windows 11 24H2+ DWM clamping with TimeSpan{0}.
            try { session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{10000}); } catch(...) {}
            session.StartCapture();
        } catch(const winrt::hresult_error& e) {
            closeWgc();
            check_open();
            // Respect OS capture denial; fallback only for availability/compatibility.
            const HRESULT reason=e.code();
            const bool compatible=reason==E_NOTIMPL||reason==E_NOINTERFACE||reason==REGDB_E_CLASSNOTREG||
                reason==DXGI_ERROR_UNSUPPORTED||reason==HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
            if(!compatible||!device.output) {
                arrivedEvent.reset();
                throw WinError(reason,"WGC unavailable");
            }
            DXGI_OUTPUT_DESC desc{};check(device.output->GetDesc(&desc),"DXGI output id");
            demand(desc.Monitor==reinterpret_cast<HMONITOR>(m.id)&&EqualRect(&desc.DesktopCoordinates,&m.bounds),"DXGI target changed");
            check(device.output->DuplicateOutput(d.d3d.Get(),&dup),"duplicate selected output");
            DXGI_OUTDUPL_DESC info{};dup->GetDesc(&info);
            rot=info.Rotation>=DXGI_MODE_ROTATION_IDENTITY?UINT(info.Rotation)-1:0;
            arrivedEvent.reset();
        }
    }
    void closeWgc() noexcept{
        try{
            if(watchesClose&&item){item.Closed(closedToken);watchesClose=false;}
            if(subscribed&&pool){pool.FrameArrived(arrivedToken);subscribed=false;}
            if(frame)frame.Close();
            if(session)session.Close();
            if(pool)pool.Close();
        }catch(...){}
        frame=nullptr;session=nullptr;pool=nullptr;item=nullptr;
    }
    void release() noexcept{
        current.Reset();
        if(held&&dup){(void)dup->ReleaseFrame();held=false;}
        if(frame){try{frame.Close();}catch(...){} frame=nullptr;}
    }
    ~Impl(){
        release();
        closeWgc();
        arrivedEvent.reset();
    }
    void check_open() const {
        if(!dup&&closed->load(std::memory_order_acquire))
            throw WinError(E_ACCESSDENIED,"selected capture ended");
    }
    void validate_still() const {
        check_open();
        demand(matches(selected),"selected monitor no longer available");
        check(device.d3d->GetDeviceRemovedReason(),"capture device unavailable");
        if(!dup) {
            try {
                const auto size=item.Size();
                demand(size.Width==selected.bounds.right-selected.bounds.left &&
                       size.Height==selected.bounds.bottom-selected.bounds.top,"selected monitor dimensions changed");
            } catch(const winrt::hresult_error&) {
                throw WinError(E_ACCESSDENIED,"selected capture unavailable");
            }
            check_open();
        }
    }
    ID3D11Texture2D* next(){
        check_open();
        demand(matches(selected),"selected monitor no longer available");
        const auto expected=Dims{UINT(selected.bounds.right-selected.bounds.left),UINT(selected.bounds.bottom-selected.bounds.top)};
        release();
        if(dup){
            DXGI_OUTDUPL_FRAME_INFO info{};ComPtr<IDXGIResource> resource;
            HRESULT hr=dup->AcquireNextFrame(0,&info,&resource);
            if(hr==DXGI_ERROR_WAIT_TIMEOUT)return nullptr;
            check(hr,"DXGI capture");held=true;
            check(resource.As(&current),"duplicated texture");
        }else{
            // Drain queued frames so high-refresh displays always encode the freshest desktop image.
            wc::Direct3D11CaptureFrame latest{nullptr};
            // Bound a single drain to one pool. A saturated producer cannot
            // indefinitely postpone encoding, cancellation or monitor changes.
            for(int i=0;i<poolDepth;++i){
                auto candidate=pool.TryGetNextFrame();
                if(!candidate)break;
                if(latest)latest.Close();
                latest=std::move(candidate);
            }
            check_open();
            if(!latest)return nullptr;
            frame=std::move(latest);
            const auto bounds=frame.ContentSize();
            demand(UINT(bounds.Width)==expected.w&&UINT(bounds.Height)==expected.h,"monitor dimensions changed");
            auto access=frame.Surface().as<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            check(access->GetInterface(IID_PPV_ARGS(&current)),"WGC texture");
        }
        const auto src=describe(current.Get());
        const Dims upright=(rot&1)?Dims{src.Height,src.Width}:Dims{src.Width,src.Height};
        demand(upright==expected,"capture size mismatch");
        return current.Get();
    }
};
Capture::Capture(Device& dev,const Monitor& m):impl_(std::make_unique<Impl>(dev,m)){}
Capture::~Capture()=default;
ID3D11Texture2D* Capture::next(){
    try{return impl_->next();}
    catch(const winrt::hresult_error& e){
        // Closed may race a pool read. Never interpret that exception as
        // a recoverable codec failure and silently reopen the capture.
        impl_->check_open();
        if(e.code()==RO_E_CLOSED || e.code()==E_ACCESSDENIED)
            throw WinError(E_ACCESSDENIED,"selected capture ended");
        throw;
    }
}
void Capture::validate_still() const{impl_->validate_still();}
void Capture::release() noexcept{impl_->release();}
HANDLE Capture::event() const noexcept{return impl_->arrivedEvent.get();}
UINT Capture::rotation()const{return impl_->rot;}
const char* Capture::method()const{return impl_->dup?"DXGI":"WGC";}
}
