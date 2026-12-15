#include "encoder/mf_util.h"
#include "encoder/nvenc.h"
#include "decoder/annexb.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cwctype>
#include <limits>
#include <mutex>
#include <vector>
namespace sher::media {
namespace {
struct Activators {
    IMFActivate** items{};UINT32 count{};
    ~Activators(){
        for(UINT32 i=0;i<count;i++)items[i]->Release();
        CoTaskMemFree(items);
    }
    HRESULT load(const LUID& luid){
        ComPtr<IMFAttributes> attrs;
        check(MFCreateAttributes(&attrs,1),"enumerator attributes");
        // A UINT64 silently disables the MFTEnum2 adapter filter. Use the raw
        // LUID blob and never try an unrelated GPU under this device's name.
        check(attrs->SetBlob(MFT_ENUM_ADAPTER_LUID,reinterpret_cast<const BYTE*>(&luid),sizeof(LUID)),"GPU adapter");
        MFT_REGISTER_TYPE_INFO out{MFMediaType_Video,MFVideoFormat_H264};
        return MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER,MFT_ENUM_FLAG_HARDWARE|MFT_ENUM_FLAG_SORTANDFILTER,
                        nullptr,&out,attrs.Get(),&items,&count);
    }
};
Type make_minimal_type(const GUID& subtype,Dims size,UINT fps){
    Type mt;
    check(MFCreateMediaType(&mt),"media type");
    check(mt->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video),"set video");
    check(mt->SetGUID(MF_MT_SUBTYPE,subtype),"set format");
    check(MFSetAttributeSize(mt.Get(),MF_MT_FRAME_SIZE,size.w,size.h),"set frame size");
    check(MFSetAttributeRatio(mt.Get(),MF_MT_FRAME_RATE,fps,1),"set frame rate");
    check(MFSetAttributeRatio(mt.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1),"square pixels");
    check(mt->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive),"progressive frames");
    return mt;
}
// Annex B NAL units: [start, end) of each, start code included.
template<class Fn> void each_nal(std::span<const uint8_t> b,Fn&& fn){
    size_t i=0,begin=SIZE_MAX;
    auto startcode=[&](size_t k)->size_t{   // length of a start code at k, or 0
        if(k+3<=b.size()&&b[k]==0&&b[k+1]==0&&b[k+2]==1)return 3;
        if(k+4<=b.size()&&b[k]==0&&b[k+1]==0&&b[k+2]==0&&b[k+3]==1)return 4;
        return 0;
    };
    while(i<b.size()){
        if(const size_t n=startcode(i)){
            if(begin!=SIZE_MAX)fn(begin,i);
            begin=i;i+=n;
        }else ++i;
    }
    if(begin!=SIZE_MAX)fn(begin,b.size());
}
uint8_t nal_type(std::span<const uint8_t> b,size_t start){
    size_t k=start;while(k<b.size()&&b[k]==0)++k;
    return (k+1<b.size())?static_cast<uint8_t>(b[k+1]&31):0;   // b[k]==1 ends the start code
}
bool complete_idr(std::span<const uint8_t> bytes,Dims size){
    bool sps=false,pps=false,idr=false;
    each_nal(bytes,[&](size_t start,size_t){
        switch(nal_type(bytes,start)){
        case 7:sps=true;break;
        case 8:pps=sps;break;
        case 5:idr=pps;break;
        }
    });
    return idr&&h264::inspect(bytes,size,false);
}
bool is_idr(std::span<const uint8_t> bytes) {
    // Slices of an access unit agree on IDR status. Stop at the first
    // VCL NAL instead of scanning the entire compressed P-picture at 120 Hz.
    for(size_t i=2;i+1<bytes.size();++i){
        if(bytes[i]!=1||bytes[i-1]||bytes[i-2])continue;
        const auto kind=bytes[i+1]&31;
        if(kind>=1&&kind<=5)return kind==5;
    }
    return false;
}
class AsyncEvents final : public IMFAsyncCallback {
    std::atomic<ULONG> ref_{1};
    mutable std::mutex lock_;
    ComPtr<IMFMediaEventGenerator> gen_;
    HANDLE notify_{};
    UINT requests_{},available_{};
    bool failed_{},closed_{};
public:
    AsyncEvents(ComPtr<IMFMediaEventGenerator> gen,HANDLE notify):gen_(std::move(gen)),notify_(notify){}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid,void** ppv) override {
        if(!ppv)return E_POINTER;
        if(riid==IID_IUnknown||riid==IID_IMFAsyncCallback){
            *ppv=static_cast<IMFAsyncCallback*>(this);AddRef();return S_OK;
        }
        *ppv=nullptr;return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return ++ref_;}
    ULONG STDMETHODCALLTYPE Release() override {
        const auto r=--ref_;
        if(!r)delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE GetParameters(DWORD* flags,DWORD* queue) override {
        if(!flags||!queue)return E_POINTER;
        *flags=0;*queue=MFASYNC_CALLBACK_QUEUE_MULTITHREADED;return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* result) override {
        ComPtr<IMFMediaEventGenerator> localGen;
        {
            std::lock_guard g(lock_);
            if(closed_||!gen_)return S_OK;
            localGen=gen_;
        }
        ComPtr<IMFMediaEvent> ev;
        const HRESULT hr=localGen->EndGetEvent(result,&ev);
        if(FAILED(hr)||!ev){
            std::lock_guard g(lock_);
            if(!closed_){failed_=true;if(notify_)SetEvent(notify_);}
            return S_OK;
        }
        MediaEventType type{};
        HRESULT status=S_OK;
        (void)ev->GetType(&type);
        (void)ev->GetStatus(&status);
        bool keepGoing=false;
        {
            std::lock_guard g(lock_);
            if(!closed_){
                if(FAILED(status)||type==MEError){
                    failed_=true;
                }else{
                    if(type==METransformNeedInput)++requests_;
                    else if(type==METransformHaveOutput)++available_;
                    keepGoing=true;
                }
                if(notify_)SetEvent(notify_);
            }
        }
        if(keepGoing){
            const HRESULT nextHr=localGen->BeginGetEvent(this,nullptr);
            if(FAILED(nextHr)){
                std::lock_guard g(lock_);
                if(!closed_){failed_=true;if(notify_)SetEvent(notify_);}
            }
        }
        return S_OK;
    }
    void begin(){
        ComPtr<IMFMediaEventGenerator> localGen;
        {std::lock_guard g(lock_);localGen=gen_;}
        if(localGen)check(localGen->BeginGetEvent(this,nullptr),"async MFT BeginGetEvent");
    }
    void close() noexcept {
        std::lock_guard g(lock_);
        closed_=true;notify_=nullptr;gen_.Reset();
    }
    bool can_input() const {
        std::lock_guard g(lock_);
        if(failed_)throw std::runtime_error("H.264 MFT failed");
        return requests_>0;
    }
    bool consume_input(){
        std::lock_guard g(lock_);
        if(failed_)throw std::runtime_error("H.264 MFT failed");
        if(!requests_)return false;
        --requests_;return true;
    }
    void restore_input() noexcept {
        std::lock_guard g(lock_);
        ++requests_;
    }
    bool consume_output(){
        std::lock_guard g(lock_);
        if(failed_)throw std::runtime_error("H.264 MFT failed");
        if(!available_)return false;
        --available_;return true;
    }
};
}
struct Encoder::Impl {
    Device& dev;Dims dims;UINT fps;
    UINT windowMs{250};
    VideoMode mode{VideoMode::LowLatency};
    UINT configured{};     // bitrate currently set on the encoder
    std::vector<uint8_t> sps,pps;          // last SPS and PPS seen (Annex B, with start code)
    std::string failure;   // why hardware encoders were skipped (diagnostics)
    bool hardware{},direct{},verified{};
    std::unique_ptr<NvEncoder> native;
    std::wstring name;
    ComPtr<IMFTransform> transform;
    ComPtr<IMFMediaEventGenerator> events;
    ComPtr<AsyncEvents> asyncCb;
    ComPtr<IMFVideoSampleAllocatorEx> allocator;
    HANDLE readyEvent{};
    DWORD input{},output{};
    uint64_t index{},startUs{};
    int64_t lastPts{-10000};
    bool key{true};
    Converter convert;
    Texture nv12;
    Device::Readback readback;
    Impl(Device& d,Dims size,int rate):dev(d),dims(size),fps(UINT(rate)),convert(d,UINT(rate)){}
    ~Impl(){reset();}
    void reset() noexcept {
        native.reset();
        if(asyncCb){asyncCb->close();asyncCb.Reset();}
        stop(transform.Get());
        if(allocator)allocator->UninitializeSampleAllocator();
        transform.Reset();events.Reset();allocator.Reset();nv12.Reset();
        if(readyEvent){CloseHandle(readyEvent);readyEvent=nullptr;}
        hardware=direct=false;index=0;startUs=0;lastPts=-10000;
    }
    UINT hrd_bytes(UINT bits)const{
        const unsigned long long bytes=static_cast<unsigned long long>(bits)/8ull*windowMs/1000ull;
        const UINT floor=windowMs>=250?65536u:24576u;
        return static_cast<UINT>(std::clamp<unsigned long long>(bytes,floor,16ull*1024*1024));
    }
    void apply_props(UINT bits){
        prop(transform.Get(),CODECAPI_AVLowLatencyMode,TRUE,true);
        prop(transform.Get(),CODECAPI_AVEncCommonRealTime,TRUE,true);
        prop(transform.Get(),CODECAPI_AVEncMPVDefaultBPictureCount,0);
        // No periodic IDR: a keyframe is several times a normal frame and arrived as
        // a latency spike every 2 s. Viewers ask for one when they need it (start,
        // loss, decoder reset), so a long GOP only bounds how long a stream runs
        // without any keyframe at all.
        prop(transform.Get(),CODECAPI_AVEncMPVGOPSize,fps*60);
        prop(transform.Get(),CODECAPI_AVEncCommonRateControlMode,eAVEncCommonRateControlMode_CBR);
        prop(transform.Get(),CODECAPI_AVEncCommonMeanBitRate,bits);
        prop(transform.Get(),CODECAPI_AVEncCommonMaxBitRate,bits);
        // For H.264 CODECAPI_AVEncCommonBufferSize is the HRD size in BYTES.
        prop(transform.Get(),CODECAPI_AVEncCommonBufferSize,hrd_bytes(bits));
        // Hardware MFTs can spend a little more effort when asked. At high
        // cadence bias toward throughput and leave the CPU fallback light.
        ULONG effort=20;
        if(hardware&&mode==VideoMode::Quality)effort=fps>60?30u:50u;
        else if(hardware&&mode==VideoMode::Balanced&&fps<=60)effort=35;
        else if(fps>60&&(!hardware||mode==VideoMode::LowLatency))effort=10;
        prop(transform.Get(),CODECAPI_AVEncCommonQualityVsSpeed,effort);
        configured=bits;
    }
    void negotiate_types(UINT bits,Type& chosenInput){
        // Output type: full BT.709 + Main -> minimal + Main -> minimal default profile.
        auto tryOut=[&](bool full,bool setProfile)->bool {
            Type encoded=full?make_type(MFVideoFormat_H264,dims,fps):make_minimal_type(MFVideoFormat_H264,dims,fps);
            if(FAILED(encoded->SetUINT32(MF_MT_AVG_BITRATE,bits)))return false;
            if(setProfile&&FAILED(encoded->SetUINT32(MF_MT_MPEG2_PROFILE,eAVEncH264VProfile_Main)))return false;
            return SUCCEEDED(transform->SetOutputType(output,encoded.Get(),0));
        };
        demand(tryOut(true,true)||tryOut(false,true)||tryOut(false,false),"set H.264 output type");

        // Input type: full NV12 -> minimal NV12 -> first driver-enumerated NV12 type.
        Type raw=make_type(MFVideoFormat_NV12,dims,fps);
        if(SUCCEEDED(transform->SetInputType(input,raw.Get(),0))){chosenInput=raw;return;}
        raw=make_minimal_type(MFVideoFormat_NV12,dims,fps);
        if(SUCCEEDED(transform->SetInputType(input,raw.Get(),0))){chosenInput=raw;return;}
        for(DWORD i=0;i<32;++i){
            Type avail;
            if(FAILED(transform->GetInputAvailableType(input,i,&avail)))break;
            GUID sub{};
            if(SUCCEEDED(avail->GetGUID(MF_MT_SUBTYPE,&sub))&&sub==MFVideoFormat_NV12){
                (void)MFSetAttributeSize(avail.Get(),MF_MT_FRAME_SIZE,dims.w,dims.h);
                (void)MFSetAttributeRatio(avail.Get(),MF_MT_FRAME_RATE,fps,1);
                if(SUCCEEDED(transform->SetInputType(input,avail.Get(),0))){chosenInput=avail;return;}
            }
        }
        throw std::runtime_error("set NV12 input type");
    }
    void configure(IMFActivate* activation,UINT bits,bool useD3D){
        hardware=activation!=nullptr;
        direct=useD3D;
        if(activation) {
            GUID clsid{};
            if(SUCCEEDED(activation->GetGUID(MFT_TRANSFORM_CLSID_Attribute,&clsid)))
                demand(clsid!=CLSID_CMSH264EncoderMFT,"CPU MFT misregistered as hardware");
            WCHAR human[256]{};UINT32 length{};
            if(SUCCEEDED(activation->GetString(MFT_FRIENDLY_NAME_Attribute,human,256,&length)))name=human;
            else name=L"Hardware H.264 MFT";
            check(activation->ActivateObject(IID_PPV_ARGS(&transform)),"ActivateObject");
            activation->DetachObject();
        } else {
            name=L"Microsoft H.264 (CPU)";
            check(CoCreateInstance(CLSID_CMSH264EncoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&transform)),"software H.264 encoder");
        }
        ComPtr<IMFAttributes> attr;
        if(SUCCEEDED(transform->GetAttributes(&attr))){
            if(MFGetAttributeUINT32(attr.Get(),MF_TRANSFORM_ASYNC,0)){
                check(attr->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK,TRUE),"async MFT unlock");
                check(transform.As(&events),"async MFT events");
            }
            attr->SetUINT32(MF_LOW_LATENCY,TRUE);
        }
        if(direct)demand(dev.protected_context&&attr&&MFGetAttributeUINT32(attr.Get(),MF_SA_D3D11_AWARE,FALSE)!=FALSE,"MFT has no protected D3D11 manager");
        stream_ids(transform.Get(),input,output);
        if(direct)check(transform->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,reinterpret_cast<ULONG_PTR>(dev.dxgi.Get())),"encoder device manager");
        apply_props(bits);
        Type raw;
        negotiate_types(bits,raw);
        // Re-apply low-latency & CBR settings after media types: NVENC/AMF often reset them during SetOutputType.
        apply_props(bits);
        if(direct){
            check(MFCreateVideoSampleAllocatorEx(IID_PPV_ARGS(&allocator)),"GPU sample allocator");
            check(allocator->SetDirectXManager(dev.dxgi.Get()),"GPU sample manager");
            auto tryPool=[&](UINT bindFlags)->bool {
                ComPtr<IMFAttributes> attrs;
                if(FAILED(MFCreateAttributes(&attrs,2)))return false;
                if(bindFlags&&FAILED(attrs->SetUINT32(MF_SA_D3D11_BINDFLAGS,bindFlags)))return false;
                return SUCCEEDED(allocator->InitializeSampleAllocatorEx(4,8,attrs.Get(),raw.Get()));
            };
            demand(tryPool(D3D11_BIND_RENDER_TARGET)||
                   tryPool(D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE),"GPU sample pool");
        }else nv12=dev.surface(dims,DXGI_FORMAT_NV12,D3D11_BIND_RENDER_TARGET);
        if(events){
            readyEvent=CreateEventW(nullptr,FALSE,FALSE,nullptr);
            demand(readyEvent!=nullptr,"encoder event handle");
            asyncCb.Attach(new AsyncEvents(events,readyEvent));
            asyncCb->begin();
        }
        start(transform.Get());
    }
    bool can_submit() const {
        if(native)return native->can_submit();
        return asyncCb?asyncCb->can_input():true;
    }
    bool submit(ID3D11Texture2D* source,UINT rotation) {
        if(native){
            const uint64_t timestamp=micros();
            if(!index)startUs=timestamp;
            const auto pts=std::max<int64_t>(lastPts+1,int64_t(timestamp-startUs)*10);
            if(!native->submit(source,rotation,pts,key))return false;
            lastPts=pts;++index;key=false;return true;
        }
        if(asyncCb&&!asyncCb->consume_input())return false;
        bool submitted=false;
        struct Restore {
            AsyncEvents* cb;bool& ok;
            ~Restore(){if(cb&&!ok)cb->restore_input();}
        } restore{asyncCb.Get(),submitted};
        Sample sample;Buffer buffer;
        if(direct) {
            HRESULT hr=allocator->AllocateSample(&sample);
            if(hr==MF_E_SAMPLEALLOCATOR_EMPTY)return false;
            check(hr,"get GPU sample");
            check(sample->GetBufferByIndex(0,&buffer),"get GPU buffer");
            ComPtr<IMFDXGIBuffer> surface;check(buffer.As(&surface),"get DXGI sample");
            Texture outputTex;check(surface->GetResource(IID_PPV_ARGS(&outputTex)),"get texture");
            UINT slice{};check(surface->GetSubresourceIndex(&slice),"GPU sample slice");
            convert.convert(source,0,outputTex.Get(),{},rotation,slice);
            // Submit VideoProcessorBlt immediately so NVENC/AMF does not wait on deferred D3D11 batches.
            dev.context->Flush();
            DWORD capacity{};check(buffer->GetMaxLength(&capacity),"NV12 capacity");
            const DWORD len=dims.w*dims.h*3u/2u;
            demand(capacity>=len,"short NV12 texture");
            check(buffer->SetCurrentLength(len),"set GPU sample length");
        }else {
            convert.convert(source,0,nv12.Get(),{},rotation);
            const auto amount=dims.w*dims.h*3u/2u;
            sample=alloc_sample(amount);
            check(sample->GetBufferByIndex(0,&buffer),"get NV12 buffer");
            {Locked mem(buffer.Get());readback.copy(dev,nv12.Get(),0,{mem.data,mem.capacity},dims);}
            check(buffer->SetCurrentLength(amount),"NV12 length");
        }
        const auto nowUs=micros();
        int64_t pts=0;
        if(index==0){
            startUs=nowUs;
            pts=0;
            sample->SetUINT32(MFSampleExtension_Discontinuity,TRUE);
        }else{
            pts=static_cast<int64_t>((nowUs>=startUs?nowUs-startUs:0ull)*10ull);
            if(pts<=lastPts)pts=lastPts+1000;
        }
        check(sample->SetSampleTime(pts),"frame time");
        check(sample->SetSampleDuration(10000000/fps),"frame duration");
        if(key)prop(transform.Get(),CODECAPI_AVEncVideoForceKeyFrame,TRUE);
        HRESULT hr=transform->ProcessInput(input,sample.Get(),0);
        if(hr==MF_E_NOTACCEPTING&&!asyncCb)return false;
        check(hr,"H.264 encode");
        submitted=true;lastPts=pts;++index;key=false;return true;
    }
    bool receive_mft(Packet& result){
        if(asyncCb&&!asyncCb->consume_output())return false;
        Sample sample;
        HRESULT hr=pull(transform.Get(),output,sample);
        if(hr==MF_E_TRANSFORM_NEED_MORE_INPUT)return false;
        for(int changes=0;hr==MF_E_TRANSFORM_STREAM_CHANGE&&changes<4;++changes){
            Type t;check(transform->GetOutputAvailableType(output,0,&t),"encoder format change");
            check(transform->SetOutputType(output,t.Get(),0),"encoder output type");
            apply_props(configured);   // drivers may reset rate control with the type
            // An async MFT does not announce this output again: collect it now, or
            // every later frame would come out one frame late.
            sample.Reset();
            hr=pull(transform.Get(),output,sample);
            if(hr==MF_E_TRANSFORM_NEED_MORE_INPUT)return false;
        }
        check(hr,"H.264 output");
        if(!sample)return false;
        Buffer b;check(sample->ConvertToContiguousBuffer(&b),"encoded sample");
        Locked mem(b.Get());
        demand(mem.length<=4u*1024*1024&&mem.length<=mem.capacity,"invalid coded frame length");
        if(!mem.length)return false;
        result.bytes.assign(mem.data,mem.data+mem.length);
        if(FAILED(sample->GetSampleTime(&result.pts)))result.pts=-1;
        return true;
    }
    bool receive(Packet& result){
        if(!(native?native->receive(result):receive_mft(result)))return false;
        result.idr=is_idr(result.bytes);
        if(native){
            // With repeatSPSPPS every IDR is an independently decodable restart.
            // Check the bitstream, never trust session creation as proof of encoding.
            if(!verified||result.idr){
                demand(result.idr&&complete_idr(result.bytes,dims),"invalid NVENC first/recovery picture");
                verified=true;
            }
            return true;
        }
        // Keep the latest SPS and PPS, and give a keyframe that came without them
        // a copy (after an access unit delimiter, where H.264 wants them): a
        // viewer that reset its decoder needs them to start.
        bool hasSps=false,hasPps=false;size_t after_aud=0;
        each_nal(result.bytes,[&](size_t from,size_t to){
            const auto type=nal_type(result.bytes,from);
            const auto first=result.bytes.begin()+ptrdiff_t(from),last=result.bytes.begin()+ptrdiff_t(to);
            if(type==7){hasSps=true;sps.assign(first,last);}
            else if(type==8){hasPps=true;pps.assign(first,last);}
            else if(type==9&&from==after_aud)after_aud=to;
        });
        if(result.idr&&(!hasSps||!hasPps)){
            std::vector<uint8_t> missing;
            if(!hasSps)missing.insert(missing.end(),sps.begin(),sps.end());
            if(!hasPps)missing.insert(missing.end(),pps.begin(),pps.end());
            result.bytes.insert(result.bytes.begin()+ptrdiff_t(after_aud),missing.begin(),missing.end());
        }
        if(!verified){
            demand(result.idr&&complete_idr(result.bytes,dims),"invalid H.264 first picture");
            verified=true;
        }
        return true;
    }
};
Encoder::Encoder(Device& dev,Dims size,int fps,UINT bits,Path path,UINT window,VideoMode mode):impl_(std::make_unique<Impl>(dev,size,fps)){
    demand(size.w&&size.h&&size.w<=2560&&size.h<=1440&&!(size.w&1)&&!(size.h&1)&&fps>0&&fps<=120,"unsupported encode size");
    impl_->windowMs=std::clamp<UINT>(window,25u,1000u);
    impl_->mode=mode;
    demand(bits>=10000&&bits<=100000000,"invalid video bitrate");
    auto note=[&](const std::string& msg){
        if(impl_->failure.size()<1500)impl_->failure+=(impl_->failure.empty()?"":"; ")+msg;
    };
    const bool automatic=path==Path::PreferHardware||path==Path::RequireHardware||path==Path::RequireDirect;
    if(path==Path::RequireNative||(automatic&&dev.description.VendorId==0x10DE)){
        try{
            impl_->native=std::make_unique<NvEncoder>(dev,size,UINT(fps),bits,impl_->windowMs,mode);
            impl_->hardware=impl_->direct=true;
            impl_->name=impl_->native->name();
            impl_->configured=bits;
            return;
        }catch(const std::exception& e){
            if(path==Path::RequireNative)throw;
            note(e.what());
        }
    }
    if(path!=Path::Software){
        for(bool gpu:{true,false}){
            if(gpu&&path==Path::StagedHardware)continue;
            if(!gpu&&(path==Path::MediaFoundation||path==Path::RequireDirect))continue;
            Activators list; // Fresh activation objects: failed MFTs are not reusable.
            const HRESULT found=list.load(dev.description.AdapterLuid);
            if(FAILED(found)||!list.count){
                char reason[96];std::snprintf(reason,sizeof(reason),"no H.264 MFT on adapter (0x%08lX)",static_cast<unsigned long>(found));
                note(reason);break;
            }
            for(UINT32 idx=0;idx<list.count;++idx){
                try{impl_->configure(list.items[idx],bits,gpu);return;}
                catch(const std::exception& e){
                    note(std::string(gpu?"MFT D3D11: ":"MFT NV12: ")+e.what());
                    impl_->reset();
                }
            }
        }
        if(path!=Path::PreferHardware)throw std::runtime_error(impl_->failure.empty()?"hardware H.264 unavailable":impl_->failure);
    }
    impl_->configure(nullptr,bits,false);
}
Encoder::~Encoder()=default;
bool Encoder::can_submit()const{return impl_->can_submit();}
bool Encoder::submit(ID3D11Texture2D* image,UINT rotation){return impl_->submit(image,rotation);}
bool Encoder::receive(Packet& result){return impl_->receive(result);}
void Encoder::request_key(){impl_->key=true;}
int64_t Encoder::last_pts()const{return impl_->lastPts;}
bool Encoder::set_bitrate(UINT value){
    // CBR (mean == max). Some hardware MFTs reject a mean above the current max,
    // so the order depends on the direction of the change.
    if(value<10000||value>100000000)return false;
    if(value==impl_->configured)return true;
    if(impl_->native){
        if(!impl_->native->set_bitrate(value))return false;
        impl_->configured=value;
        return true;
    }
    auto* t=impl_->transform.Get();
    const bool up=value>impl_->configured;
    if(up){
        (void)prop(t,CODECAPI_AVEncCommonMaxBitRate,value);
        (void)prop(t,CODECAPI_AVEncCommonBufferSize,impl_->hrd_bytes(value));
    }
    const bool ok=prop(t,CODECAPI_AVEncCommonMeanBitRate,value);
    if(ok){
        impl_->configured=value;
        if(!up){
            (void)prop(t,CODECAPI_AVEncCommonMaxBitRate,value);
            (void)prop(t,CODECAPI_AVEncCommonBufferSize,impl_->hrd_bytes(value));
        }
    }else if(up){
        // Leave the encoder consistent with the rate that is still in effect.
        (void)prop(t,CODECAPI_AVEncCommonMaxBitRate,impl_->configured);
        (void)prop(t,CODECAPI_AVEncCommonBufferSize,impl_->hrd_bytes(impl_->configured));
    }
    return ok;
}
bool Encoder::hardware()const{return impl_->hardware;}
bool Encoder::gpu_input()const{return impl_->direct;}
bool Encoder::native()const{return bool(impl_->native);}
HANDLE Encoder::event()const noexcept{return impl_->native?impl_->native->event():impl_->readyEvent;}
const std::wstring& Encoder::name()const{return impl_->name;}
const std::string& Encoder::hardware_failure()const{return impl_->failure;}
Texture synthetic(Device& dev,Dims size){return dev.surface(size,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);}
void pattern(Device& d,ID3D11Texture2D* tex,UINT i){
    ComPtr<ID3D11RenderTargetView> view;
    check(d.d3d->CreateRenderTargetView(tex,nullptr,&view),"test render target");
    float color[]={0.10f,0.26f,0.59f,1.f};
    d.context->ClearRenderTargetView(view.Get(),color);
    ComPtr<ID3D11DeviceContext1> c;check(d.context.As(&c),"test D3D context");
    D3D11_TEXTURE2D_DESC desc{};tex->GetDesc(&desc);
    LONG left=LONG((i*17)%desc.Width);
    RECT rect{left,0,std::min(left+LONG(desc.Width/6),LONG(desc.Width)),LONG(desc.Height/2)};
    float accent[]={0.91f,0.67f,0.15f,1.f};
    c->ClearView(view.Get(),accent,&rect,1);
}
}
