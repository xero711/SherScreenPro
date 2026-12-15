#include "app/internal.h"
#include "app/acceptance.h"
#include <iostream>
#include <iomanip>
#include <numeric>
#include <sstream>
namespace sher {
using namespace std::chrono_literals;
namespace {
std::string diagnostic(const Snapshot& s){
    std::string label;
    for(auto c:s.message)if(c>31&&c<127)label.push_back(char(c));
    return label.empty()?"no detail":label;
}
struct PollTimer {
    HANDLE timer{CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_MODIFY_STATE|SYNCHRONIZE)};
    ~PollTimer(){if(timer)CloseHandle(timer);}
    void wait(unsigned milliseconds){
        LARGE_INTEGER interval{};interval.QuadPart=-10000ll*milliseconds;
        if(timer&&SetWaitableTimer(timer,&interval,0,nullptr,nullptr,FALSE))WaitForSingleObject(timer,25);
        else std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
    }
};
template<class F> void until(F check,unsigned timeout,const char* condition){
    PollTimer timer;auto deadline=now()+std::chrono::milliseconds(timeout);
    while(now()<deadline){if(check())return;timer.wait(1);}
    throw std::runtime_error(condition);
}
std::string printable(std::wstring_view value){
    std::string out;
    for(auto c:value)out+=c>=32&&c<127?char(c):'?';
    return out;
}
void percentiles(std::ostream& out,const char* label,std::vector<uint32_t> data){
    out<<label<<" samples="<<data.size();
    if(!data.empty()){
        std::sort(data.begin(),data.end());
        auto nth=[&](size_t p){return double(data[(p*data.size()+99)/100-1])/1000.;};
        out<<" p50_ms="<<nth(50)<<" p95_ms="<<nth(95)<<" p99_ms="<<nth(99)<<" max_ms="<<double(data.back())/1000.;
    }
    out<<'\n';
}
void check_state(const Snapshot& s){
    if(s.state==State::Error)throw std::runtime_error(diagnostic(s));
}
}
bool ControlledTest::run(std::ostream& out,bool benchmark,unsigned durationSeconds,bool requireGpu,unsigned fps,unsigned requestedHeight,int requestedMode){
    try {
        out<<std::fixed<<std::setprecision(3);
        out<<"SherScreenPro "<<(benchmark?"benchmark":"self-test")<<": generated D3D11 images; 127.0.0.1; no desktop capture, OS input, or desktop clipboard access\n";
        Engine host(Engine::FixtureTag{}),guest(Engine::FixtureTag{});
        auto started=now();
        host.listen();
        until([&]{auto s=host.snapshot();check_state(s);return s.state==State::Listening&&!s.code.empty();},10000,"host request code timeout");
        demand(net::valid_connect_code(host.snapshot().code),"expected only four digits");
        guest.connect(host.snapshot().code);
        auto pair=[&](){
            auto a=host.snapshot(),b=guest.snapshot();check_state(a);check_state(b);return std::make_pair(std::move(a),std::move(b));
        };
        until([&]{auto [a,b]=pair();return a.state==State::Verifying&&b.state==State::Verifying;},10000,"comparison timeout");
        const auto challenge=host.snapshot().comparison;
        demand(challenge.size()==19&&guest.snapshot().comparison==challenge,"bad TLS comparison");
        auto wrong=challenge;wrong[0]=wrong[0]==L'0'?L'1':L'0';
        host.confirm_match(wrong);guest.confirm_match(wrong);
        demand(!host.snapshot().matched&&!guest.snapshot().matched,"incorrect comparison accepted");
        host.confirm_match(challenge);
        const auto checked=now()+150ms;
        until([&]{auto [a,b]=pair();demand(a.state==State::Verifying&&b.state==State::Verifying&&
            a.matched&&!b.matched&&!a.frame&&!b.frame&&!a.permissions.view&&!b.permissions.view,"one-sided comparison shared data");
            return now()>=checked;},2000,"one-sided comparison check");
        guest.confirm_match(challenge);
        until([&]{auto [a,b]=pair();return a.state==State::Pending&&b.state==State::Waiting;},10000,"connection timeout");
        auto [a0,b0]=pair();
        demand(a0.code.empty()&&!a0.permissions.view&&!b0.permissions.view&&!a0.permissions.audio&&!b0.permissions.audio&&!a0.frame&&!b0.frame,"data before approval");
        out<<"PASS four-digit lookup -> mutual TLS comparison -> direct DTLS (ms): "<<elapsed(started)<<"; no capture before approval\n";
        const auto targets=host.monitors();
        auto height=benchmark?int(requestedHeight):720;
        const auto mode=requestedMode>=0?static_cast<VideoMode>(requestedMode):requireGpu?VideoMode::LowLatency:VideoMode::Balanced;
        out<<"profile="<<int(mode)<<" requested_fps="<<fps<<" require_direct_gpu="<<requireGpu<<'\n';
        const auto approveAt=now();
        host.approve(targets.at(0).id,{true,true,false,false,true,true},{height,int(fps),mode});
        until([&]{auto [a,b]=pair();return a.state==State::Sharing&&b.state==State::Viewing&&a.session==b.session&&a.monitor==b.monitor&&b.frame;},14000,"first frame timeout");
        auto [a,b]=pair();
        auto w=UINT(height*16/9)&~1u;
        demand(b.quality.fps==int(fps)&&a.quality.fps==int(fps),"requested FPS not negotiated");
        demand(b.frame->width==w&&b.frame->height==UINT(height)&&b.permissions.view&&b.permissions.ink&&b.permissions.audio&&!b.permissions.keyboard&&!b.permissions.mouse,"invalid viewer rights/dimensions");
        guest.set_audio_muted(true);
        until([&]{return guest.snapshot().audio_muted;},2000,"fixture audio mute did not take effect");
        guest.set_audio_muted(false);
        until([&]{return !guest.snapshot().audio_muted;},2000,"fixture audio unmute did not take effect");
        const size_t pixel=(size_t(b.frame->width)*b.frame->height*3/4+b.frame->width/2)*4;
        demand(b.frame->bgra.size()==size_t(w)*height*4&&b.frame->bgra[pixel]>100&&b.frame->bgra[pixel+2]<70,"incorrect H.264 pixels");
        out<<"PASS approved H.264 first decoded frame "<<w<<"x"<<height<<" (ms): "<<elapsed(approveAt)<<"; hardware encoder="<<a.stats.hardware<<" DXVA surface="<<b.stats.hardware<<'\n';
        auto checkEncoder=[&](std::string_view phase,const Snapshot& snap){
            out<<"host "<<phase<<": encoder="<<printable(snap.stats.codec)<<" adapter="<<printable(snap.stats.video_adapter)
               <<" path="<<printable(snap.stats.video_path)<<" hardware="<<snap.stats.hardware<<'\n';
            if(requireGpu)demand(snap.stats.hardware&&snap.stats.video_path.starts_with(L"D3D11"),"GPU encoder required; no staged/CPU output accepted");
        };
        checkEncoder("first-IDR",a);
        InkEvent mark{};mark.session=a.session;mark.monitor=a.monitor;mark.stroke=8;mark.tool=InkTool::Arrow;mark.x=.1f;mark.y=.3f;
        auto arrow=[&](Engine& endpoint,InkEvent e){
            e.op=InkOp::Begin; endpoint.send_ink(e);
            e.op=InkOp::Point;e.x=.5f;endpoint.send_ink(e);
            e.op=InkOp::End;e.x=.8f;endpoint.send_ink(e);
        };
        auto inkStart=now();
        arrow(guest,mark);
        std::vector<InkEvent> first,second;
        auto readInk=[&](){
            auto local=host.drain_ink();auto remote=guest.drain_ink();
            first.insert(first.end(),local.begin(),local.end());second.insert(second.end(),remote.begin(),remote.end());
        };
        until([&]{readInk();return first.size()>=3;},2500,"viewer-to-host annotation");
        const auto inkDelay=elapsed(inkStart);
        mark.stroke++;arrow(host,mark);
        until([&]{readInk();return second.size()>=6&&first.size()>=6;},2500,"host-to-viewer annotation");
        demand(first.size()==6&&second.size()==6,"ink count");
        for(size_t i=0;i<6;i++){
            demand(first[i].author==(i<3?2u:1u)&&first[i].order==i+1&&first[i].order==second[i].order&&first[i].x==second[i].x&&first[i].author==second[i].author,"ink authority or order");
        }
        out<<"PASS bidirectional ink: 6/6 ordered events; guest submission to host app queue incl. test polling (ms): "<<inkDelay<<'\n';
        mark.op=InkOp::ClearAll;guest.send_ink(mark);
        const std::wstring note=L"双方向の確認";
        guest.send_clipboard(note);
        until([&]{auto values=host.drain_clipboard();return values.size()==1&&values[0]==note;},2000,"private text exchange");
        demand(host.drain_ink().empty(),"viewer clear-all must not be authorized");
        out<<"PASS approved text transport only, unauthorized clear-all ignored\n";
        PollTimer timer;auto sampleStart=now();
        auto lastSerial=b.frame->serial;uint64_t count{};
        const auto duration=benchmark?1000.*durationSeconds:1200.;
        uint64_t baseline{},baseSent{};size_t baseEnc{},baseVideo{};
        auto metric=[](Engine& e){std::lock_guard l(e.p_->lock);return e.p_->metrics;};
        auto hostStats=metric(host),guestStats=metric(guest);
        demand(hostStats&&guestStats,"metrics unavailable");
        {std::lock_guard l(guestStats->lock);baseVideo=guestStats->video_us.size();baseline=guestStats->received_frames;}
        {std::lock_guard l(hostStats->lock);baseEnc=hostStats->encode_us.size();baseSent=hostStats->sent_frames;}
        while(elapsed(sampleStart)<duration){
            auto snap=guest.snapshot();check_state(snap);
            demand(snap.state==State::Viewing,"connection dropped");
            if(snap.frame&&snap.frame->serial!=lastSerial){lastSerial=snap.frame->serial;++count;}
            timer.wait(2);
        }
        const double seconds=elapsed(sampleStart)/1000.;
        uint64_t decoded{},sent{};
        std::vector<uint32_t> enc,video;
        {
            std::lock_guard l(guestStats->lock);decoded=guestStats->received_frames-baseline;
            video.assign(guestStats->video_us.begin()+ptrdiff_t(baseVideo),guestStats->video_us.end());
        }
        {
            std::lock_guard l(hostStats->lock);sent=hostStats->sent_frames-baseSent;
            enc.assign(hostStats->encode_us.begin()+ptrdiff_t(baseEnc),hostStats->encode_us.end());
            if(!hostStats->encoder_diagnostic.empty())out<<"Host backend diagnostics: "<<hostStats->encoder_diagnostic<<'\n';
        }
        demand(decoded>=10&&count>=5&&!video.empty(),"too few timed frames");

        const auto meanMs=std::accumulate(video.begin(),video.end(),0.)/(1000.*double(video.size()));
        auto [ha,gb]=pair();
        out<<"sample_seconds="<<seconds<<" sent="<<sent<<" decoded="<<decoded<<" observed="<<count
           <<" decoded_fps="<<double(decoded)/seconds<<" generated_to_BGRA_mean_ms="<<meanMs
           <<" RTT_ms="<<gb.stats.rtt_ms<<" encoded_Mbps="<<ha.stats.mbps<<" process_CPU_percent="<<ha.stats.cpu_percent
           <<" GPU_busiest_engine_percent="<<ha.stats.gpu_percent<<" combined_process_working_set_MiB="<<ha.stats.ram_mb<<" frame_loss_percent="<<gb.stats.loss_percent<<"\n";
        percentiles(out,"submit_to_valid_H264",std::move(enc));
        percentiles(out,"generated_to_BGRA_loopback",std::move(video));
        out<<"Sample excludes setup. Submit starts before GPU conversion. Generated starts before synthetic drawing; BGRA includes decode + readback.\n";
        out<<"Not a desktop, render, monitor scanout, physical LAN, internet, or extended-duration performance measurement.\n";
        if(requireGpu&&fps==120)demand(double(decoded)/seconds>=114.,"strict 120 fps throughput below 114 fps");
        host.switch_monitor(targets.at(1).id);
        until([&]{auto [h,v]=pair();return h.monitor!=a.monitor&&v.frame&&v.frame->monitor==h.monitor&&v.monitor==h.monitor&&v.frame->width<v.frame->height;},12000,"monitor transition");
        checkEncoder("portrait-IDR",host.snapshot());
        auto changed=guest.snapshot();
        demand(!changed.permissions.keyboard&&!changed.permissions.mouse&&!changed.permissions.clipboard&&!changed.permissions.audio,"monitor switch grant leak");
        arrow(guest,mark); // old generation, must not be echoed
        guest.send_clipboard(note);
        auto fresh=mark;fresh.monitor=changed.monitor;fresh.stroke+=3;
        arrow(guest,fresh);
        first.clear();second.clear();
        until([&]{readInk();return first.size()>=3&&second.size()>=3;},2500,"new monitor annotations");
        demand(first.size()==3&&first[0].monitor==changed.monitor&&first[0].stroke==fresh.stroke&&host.drain_clipboard().empty(),"stale monitor data");
        out<<"PASS portrait monitor switch, old-generation rejection, permission reset\n";
        host.set_permissions({true,false,false,false,false});
        until([&]{auto [h,v]=pair();return h.monitor!=changed.monitor&&h.monitor==v.monitor&&!v.permissions.ink&&v.frame&&v.frame->monitor==v.monitor;},12000,"view-only revocation");
        checkEncoder("revoke-IDR",host.snapshot());
        auto revoked=guest.snapshot();fresh.monitor=revoked.monitor;arrow(guest,fresh);
        host.set_quality({480,30,VideoMode::LowBandwidth});
        until([&]{auto [h,v]=pair();return h.monitor!=revoked.monitor&&h.monitor==v.monitor&&v.frame&&v.frame->height==480;},12000,"quality change");
        demand(host.drain_ink().empty(),"ink after revocation");
        out<<"PASS view-only downgrade and live video profile change to 480p30\n";
        checkEncoder("480p-IDR",host.snapshot());
        {
            std::lock_guard l(hostStats->lock);
            out<<"host totals: hardware_frames="<<hostStats->hardware_frames<<" direct_gpu_frames="<<hostStats->direct_frames
               <<" cpu_frames="<<hostStats->software_frames<<" peak_in_flight="<<hostStats->peak_pending
               <<" unmatched_pts="<<hostStats->unmatched_pts<<'\n';
            demand(hostStats->peak_pending<=2,"encoder queue bound");
            if(requireGpu)demand(hostStats->software_frames==0&&hostStats->hardware_frames>=10&&
                hostStats->direct_frames==hostStats->hardware_frames&&hostStats->unmatched_pts==0,
                "strict GPU verification failed");
        }
        host.disconnect();
        until([&]{auto h=host.snapshot(),v=guest.snapshot();return h.state==State::Idle&&(v.state==State::Idle||v.state==State::Error)&&!h.frame&&!v.frame&&!v.permissions.view;},7000,"disconnect/exhaustion timeout");
        out<<"PASS emergency disconnect cleanup, no grants or frames remain\n";
        return true;
    }catch(const std::exception& e){out<<"FAIL: "<<e.what()<<'\n';return false;}
}
}

