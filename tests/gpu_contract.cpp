// Explicit opt-in GPU path test. No monitor, capture, transport, input or desktop APIs.
#include "encoder/codec.h"
#include "app/video_policy.h"
#include "decoder/annexb.h"
#include <charconv>
#include <iomanip>
#include <iostream>
#include <string_view>
#include <thread>
using namespace sher;
using namespace sher::media;
namespace {
UINT number(std::string_view s,UINT lo,UINT hi){
    UINT n{};
    const auto r=std::from_chars(s.data(),s.data()+s.size(),n);
    demand(r.ec==std::errc{}&&r.ptr==s.data()+s.size()&&n>=lo&&n<=hi,"invalid argument");
    return n;
}
std::string printable(std::wstring_view s){
    std::string out;for(auto c:s)out+=c>=32&&c<=126?char(c):'?';return out;
}
void report(const char* what,std::vector<uint64_t> samples){
    std::sort(samples.begin(),samples.end());
    const auto quant=[&](size_t p){return double(samples[(samples.size()*p+99)/100-1])/1000.;};
    std::cout<<what<<" n="<<samples.size()<<" p50_ms="<<quant(50)<<" p95_ms="<<quant(95)
             <<" p99_ms="<<quant(99)<<" max_ms="<<quant(100)<<std::endl;
}
VideoMode parse_mode(std::string_view label){
    if(label=="low")return VideoMode::LowLatency;
    if(label=="balanced")return VideoMode::Balanced;
    if(label=="quality")return VideoMode::Quality;
    if(label=="bandwidth")return VideoMode::LowBandwidth;
    throw std::runtime_error("unknown video mode");
}
// Check the emitted stream rather than just the settings passed to the driver.
struct StreamCheck {
    unsigned profile{},level{},slices{};
    void check(std::span<const uint8_t> bytes,Dims size,UINT fps){
        const auto before=slices;
        for(size_t i=2;i+1<bytes.size();++i){
            if(bytes[i]!=1||bytes[i-1]||bytes[i-2])continue;
            const unsigned type=bytes[i+1]&31u;
            if(type==7){
                h264::Bits b(bytes.subspan(i+2));
                profile=b.read(8);b.read(8);level=b.read(8);
                const auto mbps=((size.w+15)/16)*((size.h+15)/16)*fps;
                if(mbps>983040)demand(level>=52,"SPS level too low for macroblock rate");
            }else if(type==1||type==5){
                h264::Bits b(bytes.subspan(i+2));
                b.ue();const unsigned slice=b.ue();
                demand(slice<=9&&(slice%5==0||slice%5==2),"non-I/P slice in low-delay stream");
                ++slices;
            }
        }
        demand(slices>before&&profile&&level,"incomplete Annex B picture");
    }
};
void stop_in_flight(Device& d,Dims size,UINT fps,VideoMode mode){
    auto image=synthetic(d,size);
    for(int i=0;i<3;++i){
        Encoder enc(d,size,int(fps),8000000,Encoder::Path::RequireNative,80,mode);
        demand(enc.native()&&enc.gpu_input(),"NVENC restart regressed");
        for(UINT j=0;j<2;++j){
            pattern(d,image.Get(),j);
            demand(enc.can_submit()&&enc.submit(image.Get()),"two in-flight submissions");
        }
        demand(!enc.can_submit()&&!enc.submit(image.Get()),"unbounded NVENC queue");
        // Intentionally leave both slots submitted. The next open also fails
        // if drain teardown left a stale deferred registration outstanding.
    }
    std::cout<<"PASS 3 restarts while two slots in flight; third refused"<<std::endl;
}
void measure(Device& d,Encoder::Path path,Dims size,UINT frames,UINT fps,VideoMode mode,bool legacy){
    const Quality quality{int(size.h),int(fps),mode};
    const auto policy=video_policy(size.w,size.h,quality);
    const UINT bits=legacy?8000000u:policy.start_bps;
    const UINT window=legacy?80u:video_vbv_ms(quality);
    StreamCheck stream;
    auto image=synthetic(d,size);
    Encoder enc(d,size,int(fps),bits,path,window,mode);
    if(enc.native()){
        demand(!enc.set_bitrate(0)&&!enc.set_bitrate(9999)&&!enc.set_bitrate(100000001),"invalid bitrate accepted");
        demand(enc.set_bitrate(bits),"same-rate NVENC configuration rejected");
    }
    std::cout<<"encoder="<<printable(enc.name())<<" hardware="<<enc.hardware()
             <<" direct_gpu="<<enc.gpu_input()<<" size="<<size.w<<'x'<<size.h<<" fps_request="<<fps
             <<" mode="<<unsigned(mode)<<" initial_bps="<<bits<<" window_ms="<<window<<std::endl;
    if(path==Encoder::Path::RequireNative)demand(enc.native()&&enc.gpu_input()&&enc.hardware(),"not native D3D11");
    if(path==Encoder::Path::Software)demand(!enc.hardware()&&!enc.native(),"CPU baseline not active");
    Decoder dec(d,size,int(fps),true);
    std::vector<uint64_t> submit,decode;
    submit.reserve(frames);decode.reserve(frames);
    uint64_t bytes=0;UINT idrs=0,decoded=0,motionChecks=0;
    bool down=false,up=false;
    const auto started=now();
    for(UINT n=0;n<frames;++n){
        const auto due=started+std::chrono::microseconds(uint64_t(n)*1000000/fps);
        std::this_thread::sleep_until(due);
        if(n==frames/4)down=enc.set_bitrate(bits/2);
        if(n==frames*3/4)up=enc.set_bitrate(legacy?bits:policy.max_bps);
        if(n==frames/2){dec.flush();enc.request_key();}
        const auto generation=micros();
        pattern(d,image.Get(),n);
        const auto begin=micros();
        while(!enc.can_submit()||!enc.submit(image.Get())){
            demand(micros()-begin<1500000,"submit timeout");Sleep(1);
        }
        const auto inputPts=enc.last_pts();
        Packet p;
        if(enc.native()){
            auto h=enc.event();
            demand(h&&WaitForSingleObject(h,1500)==WAIT_OBJECT_0&&WaitForSingleObject(h,0)==WAIT_OBJECT_0,
                   "native completion must survive an external wait");
        }
        while(!enc.receive(p)){
            demand(micros()-begin<1500000,"no single-slot output");
            if(auto h=enc.event())WaitForSingleObject(h,2);else Sleep(1);
        }
        submit.push_back(micros()-begin);
        demand(!p.bytes.empty()&&p.pts==inputPts,"wrong access unit timestamp");
        if(n==0||n==frames/2)demand(p.idr&&h264::inspect(p.bytes,size,false),"no independent IDR at required timestamp");
        if(enc.native())stream.check(p.bytes,size,fps);
        idrs+=p.idr?1:0;bytes+=p.bytes.size();
        demand(dec.submit(p.bytes),"decoder rejected access unit");
        auto pixels=dec.receive();
        demand(pixels&&pixels->width==size.w&&pixels->height==size.h,"missing decoded picture or dimensions");
        decode.push_back(micros()-generation);
        const auto& bgra=pixels->bgra;
        const auto base=(size_t(size.h)*3/4*size.w+size.w/2)*4;
        demand(bgra.size()==size_t(size.w)*size.h*4&&bgra[base]>100&&bgra[base+2]<70,"decoded background");
        // Both the leading and trailing edges move. A stale frame or incorrect
        // array slice cannot pass a whole run by painting just the background.
        const auto x=(n*17)%size.w;
        if(x+16<size.w){
            const auto probe=(size_t(size.h)/4*size.w+x+8)*4;
            demand(bgra[probe+2]>150&&bgra[probe]<105,"moving pixel absent");
            if(x>16)demand(bgra[probe-16*4]>90&&bgra[probe-16*4+2]<95,"stale moving pixel");
            ++motionChecks;
        }
        ++decoded;
    }
    demand(idrs>=2&&decoded==frames&&motionChecks>=frames*9/10,"round trip incomplete");
    if(enc.native()){
        demand(down&&up,"dynamic bitrate change rejected");
        std::cout<<"PASS h264_profile_idc="<<stream.profile<<" level_idc="<<stream.level
                 <<" ip_slices="<<stream.slices<<" b_slices=0"<<std::endl;
    }
    std::cout<<"PASS output="<<decoded<<" idrs="<<idrs<<" moving_pixel_checks="<<motionChecks
             <<" bytes="<<bytes<<" rate_down="<<down<<" rate_up="<<up<<" DXVA="<<dec.hardware()<<std::endl;
    report("submit_to_H264",std::move(submit));report("generated_to_BGRA_no_transport",std::move(decode));
}
}
int main(int argc,char** argv){
    try{
        demand(argc>=5&&argc<=7,"usage: gpu_contract_test <adapterIndex> native|software|direct <720|1080|1440> <24..360> [15|30|60|120] [low|balanced|quality|bandwidth]");
        const auto fps=argc>=6?number(argv[5],15,120):60u;
        demand(fps==15||fps==30||fps==60||fps==120,"unsupported fps");
        const auto preset=argc==7?parse_mode(argv[6]):VideoMode::LowLatency;
        const auto adapter=number(argv[1],0,31);
        const auto mode=std::string_view(argv[2]);
        demand(mode=="native"||mode=="software"||mode=="direct","unknown encoder");
        const auto height=number(argv[3],720,1440),frames=number(argv[4],24,360);
        demand(height==720||height==1080||height==1440,"unsupported height");
        Apartment apartment;Runtime runtime;Device d(nullptr,adapter);
        std::cout<<std::fixed<<std::setprecision(3)<<"adapter="<<adapter<<' '<<printable(d.description.Description)
                 <<" vendor=0x"<<std::hex<<d.description.VendorId<<std::dec<<" generated pixels only"<<std::endl;
        const auto path=mode=="native"?Encoder::Path::RequireNative:
                        mode=="direct"?Encoder::Path::RequireDirect:Encoder::Path::Software;
        if(mode=="native")stop_in_flight(d,{1280,720},fps,preset);
        measure(d,path,{height*16/9,height},frames,fps,preset,argc==5);
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<std::endl;return 1;}
}
