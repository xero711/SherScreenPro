#include "encoder/nvenc.h"
#include "third_party/nvenc/nvEncodeAPI.h"
#include <array>
#include <bit>
#include <atomic>
namespace sher::media {
namespace {
// On a delayed driver shutdown keep the original registered resources alive,
// and refuse to grow an unbounded queue of replacement NVENC sessions.
std::atomic<unsigned> retiring{};
void nvcheck(NVENCSTATUS status,const char* stage){
    if(status!=NV_ENC_SUCCESS)throw std::runtime_error(std::string("NVENC ")+stage+" (status "+std::to_string(unsigned(status))+")");
}
// Keep the high cadence within an 8.33 ms frame budget. In the scroll
// fixture P1 gave almost no gain over P2, but P4/P5 on every frame left
// little room for rendering at 120 Hz. All tiers remain single pass.
constexpr unsigned preset_tier(VideoMode mode,UINT fps) noexcept{
    if(mode==VideoMode::Quality)return fps>60?3u:4u;
    if(mode==VideoMode::Balanced&&fps<=60)return 3u;
    return 2u;
}
static_assert(preset_tier(VideoMode::LowLatency,120)==2&&preset_tier(VideoMode::Quality,120)==3);
struct PresetRejected final {};
void preset_check(NVENCSTATUS status,unsigned tier,const char* stage){
    if(tier!=2&&(status==NV_ENC_ERR_INVALID_PARAM||status==NV_ENC_ERR_UNSUPPORTED_PARAM||
                 status==NV_ENC_ERR_UNSUPPORTED_DEVICE))throw PresetRejected{};
    nvcheck(status,stage);
}
template<typename F> F symbol(HMODULE module,const char* name){
    auto ptr=GetProcAddress(module,name);
    demand(ptr!=nullptr,"NVENC export unavailable");
    return std::bit_cast<F>(ptr);
}
struct Completion {
    HANDLE handle{};
    bool registered{};
    ~Completion(){if(handle)CloseHandle(handle);}
};
struct Surface {
    Texture texture;
    NV_ENC_REGISTERED_PTR registered{};
    NV_ENC_INPUT_PTR mapped{};
    NV_ENC_OUTPUT_PTR output{};
    Completion done;
    uint64_t pts{};
};
}
struct NvEncoder::Session {
    ComPtr<ID3D11Device> owner;
    Dims dims;
    UINT fps,windowMs;
    unsigned tier{2};
    HMODULE driver{};
    NV_ENCODE_API_FUNCTION_LIST api{};
    void* encoder{};
    NV_ENC_INITIALIZE_PARAMS init{};
    NV_ENC_CONFIG config{};
    bool streaming{},dynamicRate{};
    // Four pre-registered IO pairs per the NVENC asynchronous API. This is
    // allocation capacity, not target depth. Never queue a third picture.
    std::array<Surface,4> slots;
    Completion drained;
    size_t head{},pending{};
    Session(Dims sz,UINT rate,UINT window):dims(sz),fps(rate),windowMs(window){}
    void register_event(Completion& ev){
        // A manual-reset event survives both WaitForMultipleObjects (pipeline)
        // and wait(0) (receive). Never reset it before that slot is retired.
        ev.handle=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        demand(ev.handle!=nullptr,"NVENC completion event");
        NV_ENC_EVENT_PARAMS p{};p.version=NV_ENC_EVENT_PARAMS_VER;p.completionEvent=ev.handle;
        nvcheck(api.nvEncRegisterAsyncEvent(encoder,&p),"register event");
        ev.registered=true;
    }
    void unregister_event(Completion& ev) noexcept{
        if(!ev.registered)return;
        NV_ENC_EVENT_PARAMS p{};p.version=NV_ENC_EVENT_PARAMS_VER;p.completionEvent=ev.handle;
        (void)api.nvEncUnregisterAsyncEvent(encoder,&p);
        ev.registered=false;
    }
    int capability(NV_ENC_CAPS name)const{
        NV_ENC_CAPS_PARAM p{};p.version=NV_ENC_CAPS_PARAM_VER;p.capsToQuery=name;
        int value{};
        return api.nvEncGetEncodeCaps(encoder,NV_ENC_CODEC_H264_GUID,&p,&value)==NV_ENC_SUCCESS?value:0;
    }
    void rate(NV_ENC_CONFIG& cfg,UINT bits)const{
        auto& rc=cfg.rcParams;
        rc.averageBitRate=rc.maxBitRate=bits;
        // NVENC's VBV is in bits, not Media Foundation HRD bytes. Keep at
        // least one frame, without turning the small WAN window into seconds.
        rc.vbvBufferSize=UINT(std::max(uint64_t(bits)/fps,uint64_t(bits)*windowMs/1000));
        rc.vbvInitialDelay=rc.vbvBufferSize;
    }
    void setup(Device& dev,UINT bits,VideoMode mode){
        tier=preset_tier(mode,fps);
        demand(!retiring.load(),"NVENC previous session still draining");
        owner=dev.d3d;
        demand(dev.description.VendorId==0x10de,"not an NVIDIA adapter");
        demand(dev.protected_context,"NVENC requires protected D3D11 context");
        driver=LoadLibraryExW(L"nvEncodeAPI64.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        demand(driver!=nullptr,"NVENC system driver unavailable");
        auto maxVersion=symbol<decltype(&NvEncodeAPIGetMaxSupportedVersion)>(driver,"NvEncodeAPIGetMaxSupportedVersion");
        auto create=symbol<decltype(&NvEncodeAPICreateInstance)>(driver,"NvEncodeAPICreateInstance");
        uint32_t supported{};nvcheck(maxVersion(&supported),"driver API version");
        demand(supported>=((NVENCAPI_MAJOR_VERSION<<4)|NVENCAPI_MINOR_VERSION),"NVENC driver API too old");
        api.version=NV_ENCODE_API_FUNCTION_LIST_VER;
        nvcheck(create(&api),"function table");
        demand(api.nvEncOpenEncodeSessionEx&&api.nvEncGetEncodeCaps&&api.nvEncGetEncodePresetConfigEx&&
               api.nvEncInitializeEncoder&&api.nvEncRegisterAsyncEvent&&api.nvEncUnregisterAsyncEvent&&
               api.nvEncRegisterResource&&api.nvEncUnregisterResource&&api.nvEncMapInputResource&&
               api.nvEncUnmapInputResource&&api.nvEncCreateBitstreamBuffer&&api.nvEncDestroyBitstreamBuffer&&
               api.nvEncEncodePicture&&api.nvEncLockBitstream&&api.nvEncUnlockBitstream&&api.nvEncDestroyEncoder,
               "incomplete NVENC driver table");
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
        open.version=NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        open.device=dev.d3d.Get();open.deviceType=NV_ENC_DEVICE_TYPE_DIRECTX;open.apiVersion=NVENCAPI_VERSION;
        nvcheck(api.nvEncOpenEncodeSessionEx(&open,&encoder),"D3D11 session");
        demand(encoder!=nullptr&&capability(NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT)>0,"NVENC async H.264 unsupported");
        dynamicRate=api.nvEncReconfigureEncoder&&capability(NV_ENC_CAPS_SUPPORT_DYN_BITRATE_CHANGE)>0;
        init.version=NV_ENC_INITIALIZE_PARAMS_VER;
        init.encodeGUID=NV_ENC_CODEC_H264_GUID;
        if(tier>2&&(capability(NV_ENC_CAPS_SUPPORT_CABAC)<=0||
                    capability(NV_ENC_CAPS_SUPPORT_ADAPTIVE_TRANSFORM)<=0))tier=2;
        init.presetGUID=tier==4?NV_ENC_PRESET_P4_GUID:tier==3?NV_ENC_PRESET_P3_GUID:NV_ENC_PRESET_P2_GUID;
        // 1440p120 needs AVC Level 5.2. On Ampere and Blackwell the older
        // MB_PER_SEC_MAX query can report 5.1 even when a real 5.2 round trip
        // succeeds. Use level support, and let the driver signal the real SPS.
        const UINT blocks=((dims.w+15)/16)*((dims.h+15)/16);
        if(blocks*fps>983040u){
            const int level=capability(NV_ENC_CAPS_LEVEL_MAX);
            demand(level<=0||level>=NV_ENC_LEVEL_H264_52,"NVENC H.264 level 5.2 unavailable");
        }
        init.tuningInfo=NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
        init.encodeWidth=init.darWidth=init.maxEncodeWidth=dims.w;
        init.encodeHeight=init.darHeight=init.maxEncodeHeight=dims.h;
        init.frameRateNum=fps;init.frameRateDen=1;
        init.enableEncodeAsync=1;init.enablePTD=1;
        NV_ENC_PRESET_CONFIG preset{};
        preset.version=NV_ENC_PRESET_CONFIG_VER;preset.presetCfg.version=NV_ENC_CONFIG_VER;
        preset_check(api.nvEncGetEncodePresetConfigEx(encoder,init.encodeGUID,init.presetGUID,init.tuningInfo,&preset),
                     tier,"H.264 low-delay preset");
        config=preset.presetCfg;config.version=NV_ENC_CONFIG_VER;
        config.profileGUID=tier>2?NV_ENC_H264_PROFILE_HIGH_GUID:NV_ENC_H264_PROFILE_MAIN_GUID;
        config.frameFieldMode=NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;
        config.gopLength=fps*60u;config.frameIntervalP=1;
        auto& rc=config.rcParams;
        rc.rateControlMode=NV_ENC_PARAMS_RC_CBR;rc.multiPass=NV_ENC_MULTI_PASS_DISABLED;
        // Spatial AQ traded fine text for gradients in the desktop fixture.
        // Temporal AQ also introduces CUDA work and less predictable CBR bursts.
        rc.enableLookahead=0;rc.lookaheadDepth=0;rc.enableTemporalAQ=0;rc.enableAQ=0;rc.aqStrength=0;
        rc.zeroReorderDelay=1;rate(config,bits);
        auto& avc=config.encodeCodecConfig.h264Config;
        avc.level=NV_ENC_LEVEL_AUTOSELECT;
        if(tier>2){
            avc.entropyCodingMode=NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
            avc.adaptiveTransformMode=NV_ENC_H264_ADAPTIVE_TRANSFORM_ENABLE;
        }
        avc.idrPeriod=config.gopLength;avc.repeatSPSPPS=1;avc.disableSPSPPS=0;
        avc.chromaFormatIDC=1;avc.maxNumRefFrames=1;
        auto& vui=avc.h264VUIParameters;
        vui.videoSignalTypePresentFlag=1;vui.videoFullRangeFlag=0;vui.colourDescriptionPresentFlag=1;
        vui.colourPrimaries=NV_ENC_VUI_COLOR_PRIMARIES_BT709;
        vui.transferCharacteristics=NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
        vui.colourMatrix=NV_ENC_VUI_MATRIX_COEFFS_BT709;
        init.encodeConfig=&config;
        preset_check(api.nvEncInitializeEncoder(encoder,&init),tier,"initialize H.264");
        register_event(drained);
        for(auto& s:slots){
            s.texture=dev.surface(dims,DXGI_FORMAT_NV12,D3D11_BIND_RENDER_TARGET);
            NV_ENC_REGISTER_RESOURCE resource{};
            resource.version=NV_ENC_REGISTER_RESOURCE_VER;
            resource.resourceType=NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
            resource.width=dims.w;resource.height=dims.h;
            resource.resourceToRegister=s.texture.Get();
            resource.bufferFormat=NV_ENC_BUFFER_FORMAT_NV12;resource.bufferUsage=NV_ENC_INPUT_IMAGE;
            nvcheck(api.nvEncRegisterResource(encoder,&resource),"register NV12 surface");
            s.registered=resource.registeredResource;
            NV_ENC_CREATE_BITSTREAM_BUFFER createBuffer{};createBuffer.version=NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
            nvcheck(api.nvEncCreateBitstreamBuffer(encoder,&createBuffer),"create bitstream");
            s.output=createBuffer.bitstreamBuffer;
            register_event(s.done);
        }
        streaming=true;
    }
    bool eosSubmitted{};
    bool wait_for_release(DWORD ms) const noexcept{
        if(!streaming)return true;
        if(FAILED(owner->GetDeviceRemovedReason()))return true;
        if(eosSubmitted)return WaitForSingleObject(drained.handle,ms)==WAIT_OBJECT_0;
        // EOS was not accepted. Never unmap a picture still owned by the GPU.
        if(!pending)return true;
        HANDLE events[2]{};
        for(size_t i=0;i<pending;++i)events[i]=slots[(head+i)%slots.size()].done.handle;
        return WaitForMultipleObjects(DWORD(pending),events,TRUE,ms)==WAIT_OBJECT_0;
    }
    bool stop() noexcept{
        if(!streaming)return true;
        NV_ENC_PIC_PARAMS p{};p.version=NV_ENC_PIC_PARAMS_VER;
        p.encodePicFlags=NV_ENC_PIC_FLAG_EOS;p.completionEvent=drained.handle;
        eosSubmitted=api.nvEncEncodePicture(encoder,&p)==NV_ENC_SUCCESS;
        return wait_for_release(150);
    }
    static DWORD WINAPI retire(void* context) noexcept{
        // No pointers back to capture, the host, or its device wrapper. Only
        // this GPU session, its owning COM references and event handles survive.
        std::unique_ptr<Session> session(static_cast<Session*>(context));
        while(!session->wait_for_release(1000)){}
        session.reset();
        --retiring;
        return 0;
    }
    ~Session(){
        if(encoder){
            for(auto& s:slots){
                if(s.mapped)(void)api.nvEncUnmapInputResource(encoder,s.mapped);
                if(s.registered)(void)api.nvEncUnregisterResource(encoder,s.registered);
                if(s.output)(void)api.nvEncDestroyBitstreamBuffer(encoder,s.output);
                unregister_event(s.done);
            }
            unregister_event(drained);
            (void)api.nvEncDestroyEncoder(encoder);
        }
        if(driver)FreeLibrary(driver);
    }
    bool submit(Converter& convert,ID3D11Texture2D* image,UINT rotation,int64_t pts,bool key){
        if(pending>=2)return false;
        auto& s=slots[(head+pending)%slots.size()];
        demand(!s.mapped&&pts>=0,"NVENC mapping lifecycle");
        convert.convert(image,0,s.texture.Get(),{},rotation);
        // MapInputResource orders access to this resource after the D3D11 blit;
        // no CPU readback or unconditional context-wide Flush per frame.
        NV_ENC_MAP_INPUT_RESOURCE map{};map.version=NV_ENC_MAP_INPUT_RESOURCE_VER;
        map.registeredResource=s.registered;
        nvcheck(api.nvEncMapInputResource(encoder,&map),"map D3D11 input");
        s.mapped=map.mappedResource;s.pts=uint64_t(pts);
        demand(s.mapped&&map.mappedBufferFmt==NV_ENC_BUFFER_FORMAT_NV12,"NVENC invalid surface format");
        demand(ResetEvent(s.done.handle)!=0,"NVENC reset event");
        NV_ENC_PIC_PARAMS p{};p.version=NV_ENC_PIC_PARAMS_VER;
        p.inputBuffer=s.mapped;p.bufferFmt=map.mappedBufferFmt;
        p.inputWidth=dims.w;p.inputHeight=dims.h;p.pictureStruct=NV_ENC_PIC_STRUCT_FRAME;
        p.inputTimeStamp=s.pts;p.inputDuration=10000000u/fps;
        p.outputBitstream=s.output;p.completionEvent=s.done.handle;
        if(key)p.encodePicFlags=NV_ENC_PIC_FLAG_FORCEIDR|NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        const auto result=api.nvEncEncodePicture(encoder,&p);
        if(result==NV_ENC_ERR_ENCODER_BUSY){
            nvcheck(api.nvEncUnmapInputResource(encoder,s.mapped),"release busy slot");
            s.mapped=nullptr;
            return false;
        }
        if(result!=NV_ENC_ERR_NEED_MORE_INPUT)nvcheck(result,"encode picture");
        ++pending;return true;
    }
    bool receive(Packet& packet){
        if(!pending)return false;
        auto& s=slots[head];
        auto state=WaitForSingleObject(s.done.handle,0);
        if(state==WAIT_TIMEOUT)return false;
        demand(state==WAIT_OBJECT_0,"NVENC invalid completion");
        NV_ENC_LOCK_BITSTREAM b{};b.version=NV_ENC_LOCK_BITSTREAM_VER;
        b.outputBitstream=s.output;b.doNotWait=1;
        const auto locked=api.nvEncLockBitstream(encoder,&b);
        if(locked==NV_ENC_ERR_LOCK_BUSY){
            // Rare driver race: this manual-reset completion remains signaled.
            // Bound the retry rate; Pipeline retains its wall-clock stall limit.
            Sleep(1);return false;
        }
        nvcheck(locked,"lock bitstream");
        try{
            // hwEncodeStatus is a driver picture field, not the NVENCSTATUS return code.
            // Trust the checked API status, bounded data, exact FIFO timestamp and Annex B parser.
            demand(b.bitstreamBufferPtr&&b.bitstreamSizeInBytes&&
                   b.bitstreamSizeInBytes<=4u*1024*1024,"NVENC invalid output");
            demand(b.outputTimeStamp==s.pts,"NVENC reordered output");
            const auto* data=static_cast<const uint8_t*>(b.bitstreamBufferPtr);
            packet.bytes.assign(data,data+b.bitstreamSizeInBytes);
            packet.pts=int64_t(s.pts);
        }catch(...){
            (void)api.nvEncUnlockBitstream(encoder,s.output);throw;
        }
        nvcheck(api.nvEncUnlockBitstream(encoder,s.output),"unlock bitstream");
        nvcheck(api.nvEncUnmapInputResource(encoder,s.mapped),"unmap D3D11 input");
        s.mapped=nullptr;head=(head+1)%slots.size();--pending;return true;
    }
};
NvEncoder::NvEncoder(Device& dev,Dims dim,UINT fps,UINT bits,UINT windowMs,VideoMode mode)
    :convert_(dev,fps),s_(std::make_unique<Session>(dim,fps,windowMs)){
    try{s_->setup(dev,bits,mode);}
    catch(const PresetRejected&){
        // Discard the partially configured driver object before retrying.
        // An unsupported quality tool must not demote direct NVENC to CPU.
        s_.reset();
        s_=std::make_unique<Session>(dim,fps,windowMs);
        s_->setup(dev,bits,VideoMode::LowLatency);
    }
}
const wchar_t* NvEncoder::name()const noexcept{
    return s_->tier==4?L"NVENC H.264 P4":s_->tier==3?L"NVENC H.264 P3":L"NVENC H.264 P2";
}
NvEncoder::~NvEncoder(){
    if(s_->stop())return;
    ++retiring;
    auto* pending=s_.release();
    if(!QueueUserWorkItem(&Session::retire,pending,WT_EXECUTELONGFUNCTION)){
        // The media worker is the last-resort owner if the thread pool is
        // exhausted. No input grant is retained by this object.
        (void)Session::retire(pending);
    }
}
bool NvEncoder::can_submit()const noexcept{return s_->pending<2;}
bool NvEncoder::submit(ID3D11Texture2D* image,UINT rot,int64_t pts,bool key){return s_->submit(convert_,image,rot,pts,key);}
bool NvEncoder::receive(Packet& packet){return s_->receive(packet);}
HANDLE NvEncoder::event()const noexcept{return s_->pending?s_->slots[s_->head].done.handle:nullptr;}
bool NvEncoder::set_bitrate(UINT bits){
    if(!s_->dynamicRate||!bits)return false;
    NV_ENC_CONFIG updated=s_->config;s_->rate(updated,bits);
    NV_ENC_RECONFIGURE_PARAMS p{};p.version=NV_ENC_RECONFIGURE_PARAMS_VER;
    p.reInitEncodeParams=s_->init;p.reInitEncodeParams.encodeConfig=&updated;
    if(s_->api.nvEncReconfigureEncoder(s_->encoder,&p)!=NV_ENC_SUCCESS)return false;
    s_->config=updated;return true;
}
}
