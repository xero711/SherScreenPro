#include "app/pipeline.h"
#include "app/priority.h"
#include "decoder/limit.h"
#include "app/video_policy.h"
#include <mmsystem.h>
#include <winrt/base.h>
#include <deque>
#include <map>
#pragma comment(lib, "winmm.lib")
namespace sher {
using namespace std::chrono_literals;
using namespace media;
namespace {
struct Timer {
    HANDLE h{};
    Timer(){h=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_MODIFY_STATE|SYNCHRONIZE);}
    ~Timer(){if(h)CloseHandle(h);}
    void pause(uint64_t us,HANDLE* handles,DWORD count)const{
        if(!us)return;
        if(h){
            LARGE_INTEGER due{};due.QuadPart=-static_cast<LONGLONG>(std::min<uint64_t>(us,16000)*10);
            if(SetWaitableTimer(h,&due,0,nullptr,nullptr,FALSE)){
                handles[count++]=h;
                WaitForMultipleObjects(count,handles,FALSE,25);
                return;
            }
        }
        if(count)WaitForMultipleObjects(count,handles,FALSE,DWORD((std::min<uint64_t>(us,16000)+999)/1000));
        else std::this_thread::sleep_for(std::chrono::microseconds(std::min<uint64_t>(us,16000)));
    }
};
// Active only while a live video stream is running; never affects idle power.
struct TimerResolution {
    bool active{};
    TimerResolution() noexcept { active = (timeBeginPeriod(1) == TIMERR_NOERROR); }
    ~TimerResolution() { if(active) timeEndPeriod(1); }
    TimerResolution(const TimerResolution&)=delete;
    TimerResolution& operator=(const TimerResolution&)=delete;
};
}
Pipeline::Pipeline(VideoScope v,RuntimeMetrics& m,const std::atomic<uint64_t>& g,std::function<void()> signal)
    :scope_(std::move(v)),metrics_(m),gate_(g),rate_(scope_.start_bps?scope_.start_bps:video_policy(scope_.size.w,scope_.size.h,scope_.quality).start_bps),
     wakeEvent_(CreateEventW(nullptr,FALSE,FALSE,nullptr)),
     notify_(std::move(signal)),worker_([this](std::stop_token s){run(s);}){}
Pipeline::~Pipeline(){
    worker_.request_stop();
    wake();
    ready_.notify_all();
    if(worker_.joinable())worker_.join();
    if(wakeEvent_){CloseHandle(wakeEvent_);wakeEvent_=nullptr;}
}
std::shared_ptr<Frame> Pipeline::latest(){std::lock_guard l(lock_);return std::exchange(output_,{});}
bool Pipeline::pop(wire::Image& frame,bool& gap){
    std::lock_guard l(lock_);if(q_.empty())return false;
    frame=std::move(q_.front());q_.pop_front();
    gap=std::exchange(gap_,false);   // with the frame it precedes, atomically
    return true;
}
bool Pipeline::push(wire::Image frame){
    std::lock_guard l(lock_);
    const size_t limit=scope_.host?4u:6u;
    if(q_.size()>=limit){
        q_.clear();
        if(scope_.host)gap_=true;   // the next frame popped follows a gap
        if(!frame.idr){need_key_=true;wake();return false;}
    }
    q_.push_back(std::move(frame));ready_.notify_one();if(scope_.host)notify_();return true;
}
void Pipeline::run(std::stop_token token){
    try{
        Apartment apartment;Runtime mf;TimerResolution timerRes;LatencyThread realtime;
        using Path=Encoder::Path;
        std::string reason;
        auto reset=[&](const char* why){
            if(reason.size()<1500)reason+=(reason.empty()?std::string{}:std::string("; "))+why;
            std::lock_guard l(lock_);
            q_.clear();output_.reset();need_key_=true;gap_=true;
        };
        if(scope_.host){
            // Prefer the monitor's own GPU. If it cannot accept direct textures,
            // try WGC on the faster adapter (same selected monitor only), then a
            // staged NV12 hardware MFT. The CPU is the last, visibly marked path.
            for(auto [path,alternate]:{std::pair{Path::RequireDirect,false},
                                    std::pair{Path::MediaFoundation,false},
                                    std::pair{Path::RequireDirect,true},
                                    std::pair{Path::StagedHardware,false},
                                    std::pair{Path::Software,false}}){
                if(alternate&&(scope_.fixture||!primaryKnown_))continue;
                if(path==Path::MediaFoundation&&!lastWasNative_)continue;
                if(!valid(token))return;
                for(int retry=0;retry<2;++retry){
                    const auto began=micros();
                    try{encode(token,path,alternate,reason);return;}
                    catch(const std::exception& e){
                        if(!valid(token))return;
                        // A capture denial is not an encoder incompatibility.
                        if(const auto* w=dynamic_cast<const WinError*>(&e);w&&w->hr==E_ACCESSDENIED)throw;
                        reset(e.what());
                        if(path==Path::Software)throw;
                        if(micros()-began<10000000)break;
                    }
                }
            }
        }else{
            bool codecOnly=true;
            for(int attempt=0;attempt<2&&valid(token);++attempt){
                const auto began=micros();
                try{decode(token,false);return;}
                catch(const std::exception& e){
                    if(!valid(token))return;
                    if(!dynamic_cast<const DecoderLimit*>(&e))codecOnly=false;
                    if(micros()-began>10000000)attempt=-1;
                    reset(e.what());
                }
            }
            if(valid(token)){
                try{decode(token,true);}
                catch(const DecoderLimit&){
                    if(codecOnly&&valid(token)&&scope_.quality.fps==120)decoder_limit_=true;
                    throw;
                }
            }
        }
    }catch(...){error_=true;}
}
void Pipeline::encode(std::stop_token token,Encoder::Path path,bool alternate,const std::string& reason) {
    const auto& v=scope_;
    auto active=[&](){return valid(token)&&(v.fixture||matches(v.target));};
    if(!active())return;
    {
        std::lock_guard l(metrics_.lock);
        auto& stats=metrics_.values;
        stats.hardware=false;stats.codec.clear();stats.video_adapter.clear();
        stats.video_path.clear();stats.video_warning.clear();
    }
    auto dev=std::make_unique<Device>(v.fixture||alternate?nullptr:reinterpret_cast<HMONITOR>(v.target.id));
    const auto luid=dev->description.AdapterLuid;
    if(alternate){
        demand(luid.LowPart!=primaryLuid_.LowPart||luid.HighPart!=primaryLuid_.HighPart,"same preferred adapter");
    }else{primaryLuid_=luid;primaryKnown_=true;}
    auto rate=rate_.load();
    const UINT window=video_vbv_ms(v.quality);
    lastWasNative_=false;
    auto codec=std::make_unique<Encoder>(*dev,v.size,v.quality.fps,rate,path,window,v.quality.mode);
    lastWasNative_=codec->native();
    std::unique_ptr<Capture> capture;
    Texture test;
    if(!active())return;
    if(v.fixture)test=synthetic(*dev,v.size);
    else capture=std::make_unique<Capture>(*dev,v.target);
    std::wstring source=codec->hardware()?(codec->gpu_input()?L"D3D11":L"HW · NV12 upload"):L"CPU · fallback";
    if(capture)source+=std::string(capture->method())=="DXGI"?L" · DXGI":L" · WGC";
    bool fixedRate=false;
    auto publish=[&](Stats& stats){
        // Only after the first validated IDR. Device creation and a GPU decoder
        // are not evidence that the current encoder produced a picture.
        stats.codec=codec->name();stats.hardware=codec->hardware();
        stats.video_adapter=dev->description.Description;stats.video_path=source;
        metrics_.encoder_diagnostic=reason;
        if(!codec->hardware_failure().empty()){
            if(!metrics_.encoder_diagnostic.empty())metrics_.encoder_diagnostic+="; ";
            metrics_.encoder_diagnostic+=codec->hardware_failure();
        }
        if(!codec->hardware()){
            const auto hex=reason.find("0x");
            stats.video_warning=L"GPU unavailable";
            if(hex!=reason.npos&&reason.size()-hex>=10)stats.video_warning=L"GPU: "+std::wstring(reason.begin()+ptrdiff_t(hex),reason.begin()+ptrdiff_t(hex+10));
        }else if(fixedRate)stats.video_warning=L"Fixed rate";
    };
    Timer timer;
    uint64_t next=micros(),lastSubmit=next,first=next,ticket{},slot{};
    const auto fps=uint64_t(v.quality.fps);
    constexpr uint64_t second=1000000;
    const uint64_t interval=second/fps;
    struct Submission {int64_t pts;uint64_t start,submit;};
    std::deque<Submission> times; // at most two, exact sample time identifies each result
    unsigned keySubmits{},keyRetry{6};               // frames submitted since a keyframe was asked for
    double credit=1.0;uint64_t creditAt=micros(),holdUntil=0;   // frame credit (captured frames)
    bool keyPending=true;                             // the first frame must be a keyframe
    Texture cache;
    D3D11_TEXTURE2D_DESC cacheDesc{};
    UINT rotation{};
    double lastCaptureMs{};
    bool hasNewFrame=false,hasCache=false,awaitingKey=false,produced=false;
    while(active()){
        bool progress=false;
        if(rate!=rate_.load()){
            rate=rate_.load();
            if(!codec->set_bitrate(rate)) {
                // No unsupported dynamic reconfiguration; never claim rates are applied by an unwilling driver.
                fixedRate=true;
            }else fixedRate=false;
            if(produced){
                std::lock_guard l(metrics_.lock);auto& stats=metrics_.values;
                if(stats.hardware)stats.video_warning=fixedRate?L"Fixed rate":L"";
            }
        }
        if(need_key_.exchange(false)){
            codec->request_key();awaitingKey=true;
            if(!keyPending){keyPending=true;keySubmits=0;keyRetry=6;}
        }
        if(!v.fixture&&active()){
            const auto before=now();
            if(ID3D11Texture2D* image=capture->next()){
                rotation=capture->rotation();
                D3D11_TEXTURE2D_DESC desc{};image->GetDesc(&desc);
                if(!cache||cacheDesc.Width!=desc.Width||cacheDesc.Height!=desc.Height||cacheDesc.Format!=desc.Format){
                    cache=dev->surface({desc.Width,desc.Height},desc.Format,
                        D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE);
                    cacheDesc=desc;
                }
                // Copy onto our selected-monitor cache and release WGC/DXGI frame immediately.
                dev->context->CopyResource(cache.Get(),image);
                capture->release();
                hasNewFrame=true;hasCache=true;
                lastCaptureMs=elapsed(before);
                progress=true;
            }
        }
        const auto t=micros();
        if(!v.fixture){
            // Frame credit: earned at the frame rate, at most one in hand. A captured
            // frame goes out as soon as it arrives if most of a credit is there, so
            // frames follow the display's beat (no fixed cadence that could start
            // off-beat and delay every frame) while the average stays at the rate.
            credit=std::min(1.0,credit+double(t-creditAt)*double(v.quality.fps)/1e6);
            creditAt=t;
            next=credit>=0.85?t:t+uint64_t((0.85-credit)*1e6/double(v.quality.fps));
            if(holdUntil>next)next=holdUntil;   // a held encoder retries once per interval
        }
        if(kick_.exchange(false)){holdUntil=0;if(next>t)next=t;} // queue drained: send the newest screen now
        // Keyframe requests and the 1 s keepalive also respect the frame slot, so
        // a held encoder is retried once per slot (not spun on every wake-up).
        const bool keepalive=hasCache&&t>=next&&(awaitingKey||(t>=lastSubmit&&t-lastSubmit>=1000000));
        bool wantFrame=v.fixture?(t>=next):((hasNewFrame&&t>=next)||keepalive);
        if(wantFrame&&hold_.load()){
            // Network queue is full: skip this slot; the newest capture stays pending.
            ++held_;wantFrame=false;
            next=holdUntil=t+interval;
        }
        // One frame inside the encoder at a time (each one queued there is latency);
        // a second only if the first has taken longer than a frame interval.
        const bool room=times.empty()||(times.size()<2&&t-times.front().submit>=interval);
        if(wantFrame&&room&&codec->can_submit()&&active()){
            ID3D11Texture2D* submitTex=nullptr;
            double capMs=lastCaptureMs;
            if(v.fixture){
                const auto before=now();
                pattern(*dev,test.Get(),UINT(ticket));
                submitTex=test.Get();
                capMs=elapsed(before);
            }else{
                // A cached still picture is safe to refresh only while the
                // selected capture session and device are still available.
                if(!hasNewFrame)capture->validate_still();
                submitTex=cache.Get();
            }
            const uint64_t submitted=micros();
            if(submitTex&&codec->submit(submitTex,rotation)){
                times.push_back({codec->last_pts(),t,submitted});++ticket;lastSubmit=t;
                if(keyPending)++keySubmits;
                hasNewFrame=false;awaitingKey=false;progress=true;
                // Synthetic frames keep a fixed cadence. Captured frames only keep a
                // minimum gap (4/5 of the interval) from the previous one: a fixed
                // cadence that once started off the display's beat would make every
                // later frame wait for it (up to a whole interval).
                if(v.fixture){
                    // Exact chronometric 120 Hz, including fractional slots. A
                    // late wake never causes a burst of stale synthetic pictures.
                    slot=std::max(slot+1,((t-first)*fps+fps-1)/second+1);
                    next=first+slot*second/fps;
                }
                else credit=std::max(-0.5,credit-1.0);
                std::lock_guard l(metrics_.lock);
                ++metrics_.count[0];RuntimeMetrics::ema(metrics_.values.capture_ms,capMs);
                if(v.fixture)metrics_.peak_pending=std::max<uint64_t>(metrics_.peak_pending,times.size());
            }
        }
        Packet pkt;
        while(active()&&codec->receive(pkt)){
            const auto end=micros();
            // Frames an encoder skipped never come out: everything up to this
            // packet's sample time is done (or the slot would stay used forever).
            Submission picture{pkt.pts,end,end};bool retired=false;
            while(!times.empty()&&times.front().pts<=pkt.pts){picture=times.front();times.pop_front();retired=true;}
            if(!retired&&!times.empty()){picture=times.front();times.pop_front();retired=true;}
            const bool exact=retired&&picture.pts==pkt.pts;
            if(!produced){
                std::lock_guard l(metrics_.lock);publish(metrics_.values);
            }
            if(pkt.idr){keyPending=false;keySubmits=0;keyRetry=6;}
            else if(keyPending)awaitingKey=true;   // also a still screen retries next slot
            if(!pkt.idr&&keyPending&&keySubmits>=keyRetry){
                // The encoder did not honour the request (yet): ask again, and give
                // up on an encoder that never does (run() then starts a new one).
                if(keySubmits>=24)throw std::runtime_error("encoder ignores keyframe requests");
                codec->request_key();keyRetry=keySubmits+6;
            }
            ++frameSequence_;
            wire::Image image{frameSequence_,picture.start,0,pkt.idr,std::move(pkt.bytes)};
            ++encoded_;
            if(!push(std::move(image))){
                std::lock_guard l(metrics_.lock);++metrics_.values.dropped;
            }
            {
                std::lock_guard l(metrics_.lock);
                ++metrics_.count[1];
                if(retired)RuntimeMetrics::ema(metrics_.values.encode_ms,double(end-picture.submit)/1000.);
                if(v.fixture){
                    if(exact)RuntimeMetrics::record(metrics_.encode_us,end-picture.submit);
                    else ++metrics_.unmatched_pts;
                    if(codec->hardware())++metrics_.hardware_frames;
                    else ++metrics_.software_frames;
                    if(codec->gpu_input())++metrics_.direct_frames;
                }
            }
            produced=progress=true;
        }
        const auto tick=micros();
        if(!produced&&tick-first>6000000)throw std::runtime_error("no encoder output");
        // Cold D3D11 video initialization can take longer than the steady-state
        // stall window. During startup use the bounded first-output deadline
        // above; after the first valid picture apply the shorter live limit.
        if(produced&&!times.empty()&&tick-times.front().submit>2500000)throw std::runtime_error("encoder stalled");
        if(!progress){
            uint64_t waitUs=16000;
            const bool waitingEncoder=!times.empty()||(wantFrame&&!codec->can_submit());
            if(waitingEncoder){
                waitUs=codec->event()?8000:1000;
                if(wantFrame&&!times.empty()&&times.size()<2){
                    const uint64_t opens=times.front().submit+interval;
                    if(opens>tick)waitUs=std::min<uint64_t>(waitUs,opens-tick);
                }
            }else if(wantFrame){
                // A temporarily busy encoder may accept nothing even if it
                // advertised a free slot. Back off, never spin at high priority.
                waitUs=1000;
            }else if(v.fixture||hasNewFrame){
                waitUs=next>tick?std::min<uint64_t>(next-tick,16000):500;
            }else if(hasCache){
                const uint64_t due=std::max<uint64_t>(awaitingKey?next:lastSubmit+1000000,next);
                waitUs=due>tick?std::min<uint64_t>(due-tick,25000):1000;
            }
            // DXGI duplication has no arrival event: poll it often enough that a
            // new screen is not left waiting (WGC signals capEv instead).
            if(capture&&!capture->event()&&!hasNewFrame)waitUs=std::min<uint64_t>(waitUs,v.quality.fps==120?1000:2000);
            if(!waitUs)continue;   // due now: no sleep (it would round up to 1 ms)
            HANDLE handles[4]{};
            DWORD count=0;
            if(wakeEvent_)handles[count++]=wakeEvent_;
            if(HANDLE encEv=codec->event())handles[count++]=encEv;
            if(capture&&!hasNewFrame){
                if(HANDLE capEv=capture->event())handles[count++]=capEv;
            }
            // The timer participates in the same wait as stop, NVENC and WGC.
            // Keep the sub-ms remainder instead of rounding a 120 Hz slot.
            timer.pause(waitUs,handles,count);
        }
    }
    if(valid(token))throw std::runtime_error("target removed");
}
void Pipeline::decode(std::stop_token token,bool software){
    const auto& v=scope_;
    Device d;std::unique_ptr<Decoder> codec;
    uint64_t last{};
    struct DecodeStamp {uint64_t begin,origin,arrival;};
    std::deque<DecodeStamp> times;
    bool gotOne=false;
    while(valid(token)){
        wire::Image image;
        {
            std::unique_lock l(lock_);ready_.wait_for(l,55ms,[&]{return !q_.empty()||!valid(token);});
            if(q_.empty())continue;
            image=std::move(q_.front());q_.pop_front();
        }
        if(!valid(token))break;
        if(!codec){
            if(!image.idr){need_key_=true;continue;}
            codec=std::make_unique<Decoder>(d,v.size,v.quality.fps,!software);
            times.clear();
        }else if(last&&image.id!=last+1){
            if(!image.idr){need_key_=true;continue;}
            try{codec->flush();}
            catch(const std::exception&){codec=std::make_unique<Decoder>(d,v.size,v.quality.fps,!software);}
            times.clear();
        }
        last=image.id;
        const auto start=micros();
        auto publish=[&](std::shared_ptr<Frame> frame){
            const auto finish=micros();
            const auto stamp=times.empty()?DecodeStamp{start,0,0}:times.front();if(!times.empty())times.pop_front();
            frame->session=v.session;frame->monitor=v.monitor;frame->serial=++frameSequence_;
            frame->source_us=stamp.origin;frame->received_us=stamp.arrival;frame->display=display_;
            bool overwrite{};
            {
                std::lock_guard l(lock_);overwrite=bool(output_);output_=std::move(frame);
            }
            notify_();
            std::lock_guard l(metrics_.lock);
            auto& stats=metrics_.values;
            if(overwrite)++stats.dropped;
            stats.hardware=codec->hardware();stats.codec=stats.hardware?L"H.264 · DXVA / D3D11":L"H.264 · CPU";
            RuntimeMetrics::ema(stats.decode_ms,double(finish-stamp.begin)/1000.);
            if(v.fixture&&stamp.origin&&finish>=stamp.origin)RuntimeMetrics::record(metrics_.video_us,finish-stamp.origin);
            ++metrics_.received_frames;gotOne=true;
        };
        bool accepted=codec->submit(image.bytes);
        if(!accepted){
            // The decoder is full (MF_E_NOTACCEPTING): take its pending output and
            // retry once before throwing it away and waiting for a keyframe.
            while(auto frame=codec->receive(!v.fixture))publish(std::move(frame));
            accepted=codec->submit(image.bytes);
        }
        if(!accepted){codec.reset();times.clear();need_key_=true;continue;}
        times.push_back({start,image.start_us,image.received_us});
        while(auto frame=codec->receive(!v.fixture))publish(std::move(frame));
        if(times.size()>12)throw DecoderLimit(gotOne?"decoder stalled":"unable to decode");
    }
}
}
