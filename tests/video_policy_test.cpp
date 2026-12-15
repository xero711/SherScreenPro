#include "app/video_policy.h"
#include "app/video_recovery.h"
#include "decoder/limit.h"
#include "app/latency.h"
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>

using namespace sher;

namespace {
unsigned checks{};
void require(bool ok,int line){
    ++checks;
    if(!ok)throw std::runtime_error("video policy check failed at line "+std::to_string(line));
}
#define CHECK(x) require((x),__LINE__)
struct Raster {unsigned w,h;};
constexpr std::array<Raster,9> sizes{{
    {16,16},{640,480},{854,480},{1280,720},{810,1440},
    {1920,1080},{2560,1080},{2400,1200},{2560,1440}
}};
constexpr std::array modes{VideoMode::LowLatency,VideoMode::Balanced,VideoMode::Quality,VideoMode::LowBandwidth};
constexpr std::array<int,4> rates{15,30,60,120};

// Independent 0.6.3 budget oracle, applied before any 120 fps multiplication.
unsigned previous(Raster d,Quality q){
    double bpp=.060,cap=12'000'000.,floor=800'000.;
    if(q.mode==VideoMode::LowBandwidth){bpp=.025;cap=4'000'000.;floor=400'000.;}
    else if(q.mode==VideoMode::LowLatency){bpp=.045;cap=8'000'000.;floor=600'000.;}
    else if(q.mode==VideoMode::Quality){bpp=.105;cap=20'000'000.;floor=1'000'000.;}
    return unsigned(std::clamp(double(d.w)*d.h*std::min(q.fps,60)*bpp,floor,cap));
}

void profiles(){
    for(const auto size:sizes)for(const auto m:modes){
        unsigned last=0,burst=1000;
        for(const int fps:rates){
            const Quality q{0,fps,m};
            const auto lan=video_policy(size.w,size.h,q);
            const auto direct=video_policy(size.w,size.h,q,true);
            const auto relay=video_policy(size.w,size.h,q,true,true);
            const auto forced=video_policy(size.w,size.h,q,false,true);
            const auto legacy=previous(size,q);
            CHECK(lan.max_bps>=last&&lan.max_bps>=legacy&&lan.max_bps<=40'000'000u);
            CHECK(direct.max_bps==lan.max_bps);
            CHECK(direct.start_bps<=legacy&&direct.start_bps<=lan.start_bps);
            CHECK(relay.max_bps==legacy&&relay.start_bps<=direct.start_bps);
            CHECK(forced.start_bps==relay.start_bps&&forced.max_bps==relay.max_bps);
            CHECK(video_vbv_ms(q)<=burst&&video_vbv_ms(q)*unsigned(fps)>=1000);
            for(auto p:{lan,direct,relay}){
                CHECK(p.start_bps>=LatencyControl::floor_bps&&p.start_bps<=p.max_bps);
                if(m==VideoMode::LowBandwidth)CHECK(p.max_bps<=4'000'000u);
                if(fps<=30)CHECK(p.max_bps==legacy);
            }
            // Auto and user-selected sizes have the same rate at the same
            // encoded dimensions. A 480p monitor must not use a 1440p budget.
            const auto manual=video_policy(size.w,size.h,{1440,fps,m});
            CHECK(lan.start_bps==manual.start_bps&&lan.max_bps==manual.max_bps);
            last=lan.max_bps;
            burst=video_vbv_ms(q);
        }
    }
}

void decoder_recovery(){
    using Recovery=VideoRecovery;
    constexpr uint64_t session=7285,generation=6029;
    constexpr int32_t samples[]{-100,-53,0,176,1800};
    for(const auto m:modes)for(const auto height:{0,480,720,1080,1440})for(const auto fps:rates){
        const Quality wanted{height,fps,m};
        for(const auto d:sizes){
            if(height&&int(d.h)>height)continue;
            auto current=wanted;
            unsigned steps=0;
            const auto expected=(fps!=120?0u:(d.h>1080?2u:1u));
            while(auto next=Recovery::lower(current,d.h)){
                CHECK(++steps<=2);
                CHECK(next->mode==m);
                CHECK(next->fps==60||next->fps==120);
                CHECK(next->height<=1440);
                CHECK(!current.height||next->height<=current.height);
                CHECK(next->fps<current.fps||(next->height==1080&&d.h>1080));
                current=*next;
            }
            CHECK(steps==expected);
            CHECK(current.fps==std::min(60,fps));
        }
    }
    const auto safe=Recovery::safe_rights();
    CHECK(safe.view&&!safe.ink&&!safe.mouse&&!safe.keyboard&&!safe.clipboard);
    Recovery host,guest;
    CHECK(!guest.begin(1,true,true));
    for(int32_t value:samples)CHECK(host.metric(value,true,true)==std::max(0,value)-(value<0?100:0));
    host.scope(session,generation);guest.scope(session,generation);
    CHECK(!guest.begin(0,true,true));
    CHECK(!guest.begin(12,false,true));
    CHECK(!guest.begin(12,true,false));
    CHECK(!guest.waiting()&&!guest.expired(1'000'000));
    host.observe(session,generation,true,true,Recovery::decline);
    CHECK(!host.requested());
    CHECK(guest.begin(17,true,true));
    CHECK(!guest.begin(25,true,true));
    CHECK(!guest.expired(17+Recovery::waitLimit-1));
    CHECK(guest.expired(17+Recovery::waitLimit));
    CHECK(guest.expired(15));
    for(bool offerDelivered:{false,true}){
        host.scope(session,generation);guest.scope(session,generation);
        CHECK(guest.begin(17,true,true));
        const auto offer=host.metric(1,true,true);
        CHECK(offer==Recovery::offer);
        host.sent(true,offer,offerDelivered);
        host.observe(session,generation,true,true,Recovery::decline);
        CHECK(host.requested()==offerDelivered);
        CHECK(guest.metric(1,false,true)==1);
        for(auto which:{0,1,2,3}){
            guest.observe(session+int(which==0),generation+int(which==1),which==2,which!=3,offer);
            CHECK(guest.metric(1,false,true)==1);
        }
        guest.observe(session,generation,false,true,offer);
        CHECK(guest.metric(1,false,true)==Recovery::decline);
        CHECK(guest.metric(1,false,false)==1);
        guest.scope(session,generation+1);
        CHECK(!guest.waiting()&&guest.metric(1,false,true)==1);
        host.scope(session,generation+1);
        host.sent(true,offer,true);
        host.observe(session,generation,true,true,Recovery::decline);
        CHECK(!host.requested());
        host.observe(session,generation+1,true,false,Recovery::decline);
        CHECK(!host.requested());
        for(int32_t normal:samples){
            host.observe(session,generation+1,true,true,normal);
            CHECK(!host.requested());
        }
    }
    for(HRESULT code:{MF_E_INVALIDMEDIATYPE,MF_E_UNSUPPORTED_FORMAT,MF_E_UNSUPPORTED_D3D_TYPE}){
        bool typed=false;
        try{media::check_decoder_format(code,"synthetic decoder");}catch(const media::DecoderLimit&){typed=true;}
        CHECK(typed);
    }
    for(HRESULT code:{E_ACCESSDENIED,E_ABORT,E_OUTOFMEMORY,E_UNEXPECTED,MF_E_INVALID_STREAM_DATA}){
        bool ordinary=false;
        try{media::check_decoder_format(code,"synthetic error");}catch(const WinError& e){ordinary=e.hr==code;}
        CHECK(ordinary);
    }
    media::check_decoder_format(S_OK,"synthetic success");
}

void high_resolution(){
    constexpr unsigned mb=1'000'000;
    constexpr std::array starts{12u,16u,24u,4u};
    constexpr std::array peaks{20u,28u,40u,4u};
    constexpr std::array wanStarts{6u,8u,10u,4u};
    constexpr std::array relayStarts{4u,5u,6u,3u};
    constexpr std::array relayCaps{8u,12u,20u,4u};
    constexpr std::array windows60{60u,90u,150u,200u};
    constexpr std::array windows120{35u,60u,95u,100u};
    for(std::size_t i=0;i<modes.size();++i){
        const Quality fast{1440,120,modes[i]},normal{1440,60,modes[i]};
        const auto lan=video_policy(2560,1440,fast);
        const auto wan=video_policy(2560,1440,fast,true);
        const auto relay=video_policy(2560,1440,fast,true,true);
        CHECK(lan.start_bps==starts[i]*mb&&lan.max_bps==peaks[i]*mb);
        CHECK(wan.start_bps==wanStarts[i]*mb&&wan.max_bps==lan.max_bps);
        CHECK(relay.start_bps==relayStarts[i]*mb&&relay.max_bps==relayCaps[i]*mb);
        CHECK(video_policy(2560,1440,normal).max_bps==lan.start_bps);
        CHECK(video_vbv_ms(fast)==windows120[i]&&video_vbv_ms(normal)==windows60[i]);
        // The initial 120 fps keyframe envelope is *smaller* than at 60.
        CHECK(std::uint64_t(lan.start_bps)*windows120[i]<std::uint64_t(lan.start_bps)*windows60[i]);
        // No unconstrained increase even on an endless clean, busy path.
        for(const auto p:{lan,wan,relay}){
            LatencyControl control;
            control.reset(p.start_bps,p.max_bps,fast.fps);
            for(unsigned n=1;n<=300;++n){
                const auto t=n*100u;
                control.rtt(20.,t);
                const auto rate=control.bitrate();
                control.update(t,{0,12,0,12,0,rate/80u});
                CHECK(control.bitrate()>=rate&&control.bitrate()<=p.max_bps);
            }
            CHECK(control.bitrate()==p.max_bps);
        }
    }
}
}

int main(){
    try{
        profiles();
        decoder_recovery();
        high_resolution();
        std::printf("PASS: %u video-policy checks\n",checks);
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
