#include "encoder/mf_util.h"
#include "decoder/annexb.h"
#include "decoder/limit.h"
#include "renderer/surface.h"
#include <cmath>
#include <array>
namespace sher::media {
struct Decoder::Impl {
    Device& dev;
    Dims dims{};
    UINT fps{};
    bool gpu{},gpuObserved{},established{};
    ComPtr<IMFTransform> transform;
    DWORD input{},output{};
    uint64_t index{};
    Converter convert;
    Texture bgra,upload;
    Device::Readback readback;
    std::array<std::shared_ptr<Frame>,4> pool;
    std::shared_ptr<std::atomic_bool> present;
    Dims padded{};
    UINT stride{};
    Impl(Device& d,Dims size,int rate):dev(d),dims(size),fps(UINT(rate)),convert(dev,fps),
        present(std::make_shared<std::atomic_bool>(d.protected_context)){}
    ~Impl(){stop(transform.Get());}
    void select_type(){
        for(DWORD i=0;i<64;++i) {
            Type raw;
            HRESULT hr=transform->GetOutputAvailableType(output,i,&raw);
            if(hr==MF_E_NO_MORE_TYPES)break;
            check_decoder_format(hr,"decoder output enumeration");
            GUID subtype{};if(FAILED(raw->GetGUID(MF_MT_SUBTYPE,&subtype))||subtype!=MFVideoFormat_NV12)continue;
            check(MFGetAttributeSize(raw.Get(),MF_MT_FRAME_SIZE,&padded.w,&padded.h),"decoded size");
            demand(padded.w>=dims.w&&padded.h>=dims.h&&padded.w<=dims.w+64&&padded.h<=dims.h+64,"unexpected coded size");
            stride=MFGetAttributeUINT32(raw.Get(),MF_MT_DEFAULT_STRIDE,padded.w);
            demand(stride>=padded.w&&stride<=8192,"unexpected decoder pitch");
            check_decoder_format(transform->SetOutputType(output,raw.Get(),0),"set decoder output");
            upload.Reset();
            return;
        }
        throw DecoderLimit("decoder has no NV12 output");
    }
    void configure(bool useHardware){
        gpu=useHardware;
        check(CoCreateInstance(CLSID_CMSH264DecoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&transform)),"H.264 decoder");
        stream_ids(transform.Get(),input,output);
        ComPtr<IMFAttributes> attrs;
        if(SUCCEEDED(transform->GetAttributes(&attrs))) {
            attrs->SetUINT32(MF_LOW_LATENCY,TRUE);
            if(gpu)demand(MFGetAttributeUINT32(attrs.Get(),MF_SA_D3D11_AWARE,FALSE)!=FALSE,"decoder has no DXVA");
        }
        if(gpu)check(transform->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,reinterpret_cast<ULONG_PTR>(dev.dxgi.Get())),"decoder device manager");
        // Microsoft's H.264 decoder uses VT_UI4 here (the encoder uses
        // VT_BOOL). Leave a compatibility retry for older codec versions.
        if(!prop(transform.Get(),CODECAPI_AVLowLatencyMode,TRUE))
            prop(transform.Get(),CODECAPI_AVLowLatencyMode,TRUE,true);
        Type coded=make_type(MFVideoFormat_H264,dims,fps);
        check_decoder_format(transform->SetInputType(input,coded.Get(),0),"set H.264 input");
        select_type();
        start(transform.Get());
    }
    void flush(){
        if(!transform)return;
        check(transform->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH,0),"decoder flush");
        start(transform.Get());
        index=0;established=false;
    }
    bool submit(std::span<const uint8_t> bytes){
        demand(bytes.size()&&bytes.size()<=4*1024*1024,"invalid H.264 sample");
        bool hasParameters=h264::inspect(bytes,dims,established);
        const auto count=static_cast<DWORD>(bytes.size());
        Sample s=alloc_sample(count);
        Buffer b;check(s->GetBufferByIndex(0,&b),"decoder input");
        {Locked mem(b.Get());demand(mem.capacity>=count,"decoder input allocation");memcpy(mem.data,bytes.data(),count);}
        check(b->SetCurrentLength(count),"decoder length");
        const auto pts=index*10000000ull/fps;
        check(s->SetSampleTime(static_cast<LONGLONG>(pts)),"decoder time");
        check(s->SetSampleDuration(static_cast<LONGLONG>((index+1)*10000000ull/fps-pts)),"decoder duration");
        if(!index)s->SetUINT32(MFSampleExtension_Discontinuity,TRUE);
        auto hr=transform->ProcessInput(input,s.Get(),0);
        if(hr==MF_E_NOTACCEPTING)return false;
        check_decoder_format(hr,"decode packet");established=hasParameters;++index;return true;
    }
    std::shared_ptr<Frame> destination(bool gpuPresentation){
        std::shared_ptr<Frame> f;
        for(auto& entry:pool){
            if(!entry)entry=std::make_shared<Frame>();
            // A copied Frame can also keep the surface alive. Never overwrite
            // a texture while a caller or an unfinished D2D draw still owns it.
            if(entry.use_count()==1 && (!entry->surface || entry->surface.use_count()==1)){
                f=entry;break;
            }
        }
        // Exceptional external retention may consume all slots. Keep GPU
        // allocations bounded instead of reusing a published surface.
        if(!f){f=std::make_shared<Frame>();gpuPresentation=false;}
        f->width=dims.w;f->height=dims.h;f->serial=index;
        if(gpuPresentation && present->load()){
            try{
                if(!f->surface){
                    auto tex=dev.surface(dims,DXGI_FORMAT_B8G8R8A8_UNORM,
                        D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
                    f->surface=std::make_shared<DisplaySurface>(std::move(tex),present);
                }
                f->bgra.clear();
                return f;
            }catch(const WinError&){present->store(false);}
        }
        f->surface.reset();
        if(!bgra)bgra=dev.surface(dims,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_RENDER_TARGET);
        return f;
    }
    std::shared_ptr<Frame> receive(bool gpuPresentation){
        Sample s;
        for(unsigned i=0;i<4;i++){
            HRESULT hr=pull(transform.Get(),output,s);
            if(hr==MF_E_TRANSFORM_NEED_MORE_INPUT)return {};
            if(hr==MF_E_TRANSFORM_STREAM_CHANGE){s.Reset();select_type();continue;}
            check_decoder_format(hr,"decode frame");break;
        }
        if(!s)return {};
        Buffer b;check(s->GetBufferByIndex(0,&b),"decoder result");
        auto f=destination(gpuPresentation);
        ID3D11Texture2D* out=f->surface?f->surface->texture.Get():bgra.Get();
        ComPtr<IMFDXGIBuffer> dx;
        if(SUCCEEDED(b.As(&dx))){
            Texture tex;check(dx->GetResource(IID_PPV_ARGS(&tex)),"decoded texture");
            UINT indexInArray{};check(dx->GetSubresourceIndex(&indexInArray),"decoded slice");
            D3D11_TEXTURE2D_DESC desc{};tex->GetDesc(&desc);
            demand(desc.Format==DXGI_FORMAT_NV12&&desc.Width<=2688&&desc.Height<=1568,"invalid decoded texture");
            convert.convert(tex.Get(),indexInArray,out,dims);
            gpuObserved=true;
        }else{
            gpuObserved=false;
            Locked mem(b.Get());
            demand(mem.length>=size_t(stride)*padded.h*3/2&&mem.length<=mem.capacity,"invalid decoded NV12");
            if(!upload)upload=dev.surface(padded,DXGI_FORMAT_NV12,0);
            dev.context->UpdateSubresource(upload.Get(),0,nullptr,mem.data,stride,0);
            convert.convert(upload.Get(),0,out,dims);
        }
        if(!f->surface){
            f->bgra.resize(size_t(dims.w)*dims.h*4);
            readback.copy(dev,out,0,f->bgra,dims);
        }
        return f;
    }
};
Decoder::Decoder(Device& dev,Dims size,int fps,bool useGPU):impl_(std::make_unique<Impl>(dev,size,fps)){
    demand(size.w&&size.h&&size.w<=2560&&size.h<=1440&&!(size.w&1)&&!(size.h&1)&&fps>0&&fps<=120,"invalid decoder size");
    if(useGPU){
        try {impl_->configure(true);return;}
        catch(const std::exception&){impl_=std::make_unique<Impl>(dev,size,fps);}
    }
    impl_->configure(false);
}
Decoder::~Decoder()=default;
bool Decoder::submit(std::span<const uint8_t> bytes){return impl_->submit(bytes);}
std::shared_ptr<Frame> Decoder::receive(bool gpuPresentation){return impl_->receive(gpuPresentation);}
void Decoder::flush(){impl_->flush();}
bool Decoder::hardware()const{return impl_->gpuObserved;}
}
