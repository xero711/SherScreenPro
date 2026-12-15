// Simulation of the video sender against a bottleneck link, to check that the
// latency controller keeps the queue (= delay before a remote operation's result
// becomes visible) short. The link has a deep drop-tail buffer, like a TCP relay
// or a busy Wi-Fi uplink, so the sender's own send queue stays empty and only
// the RTT reveals the queue. Deterministic, no I/O.
#include "app/latency.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace sher;

namespace {
unsigned checks{};
void require(bool ok,int line){++checks;if(!ok)throw std::runtime_error("latency check failed at line "+std::to_string(line));}
#define CHECK(x) require((x),__LINE__)

unsigned ping_ms=100;        // the app's health ping interval
struct Result { double p50{},p95{},max{},mbps{},final_bps{},recover_s{-1},probe_bps{},longest_hold_ms{}; unsigned rebases{}; };

double pct(std::vector<double> v,double p){
    if(v.empty())return 0;
    std::sort(v.begin(),v.end());
    return v[std::min(v.size()-1,std::size_t(p*double(v.size()-1)+0.5))];
}

// capacity(t_ms) in bit/s; base(t_ms) the path RTT without queue; jitter adds
// deterministic +-jitter_ms noise to RTT samples. probe_ms: report bitrate then.
template<class Capacity,class Base>
Result run(bool controlled,unsigned start_bps,unsigned max_bps,Capacity capacity,Base base,
           int seconds,int measure_from_s,double jitter_ms=0,std::uint64_t event_ms=0,std::uint64_t probe_ms=0,
           int fps=30){
    std::uint64_t recovered=0,hold_since=0;int calm=0;bool in_hold=false;double longest=0,probe=0;
    LatencyControl c;c.reset(start_bps,max_bps,fps);
    unsigned bitrate=start_bps;
    double queue_bytes=0;                       // bottleneck queue
    const double queue_limit=2.0*1024*1024;     // deep buffer (bufferbloat)
    std::uint64_t frame_index=0,next_ping=0,sent=0,held=0,lost=0;
    double sent_bytes=0,window_bytes=0;
    struct Ping { std::uint64_t at, bytes; double arrive; };
    std::vector<Ping> flight;
    std::vector<double> delays;
    unsigned noise=12345;
    for(std::uint64_t t=0;t<std::uint64_t(seconds)*1000;++t){
        const double cap=capacity(t);
        queue_bytes=std::max(0.0,queue_bytes-cap/8.0/1000.0);
        const double qdelay=queue_bytes*8.0/cap*1000.0;

        if(t*std::uint64_t(fps)>=frame_index*1000){ // 8/9 ms cadence at 120, not 125 fps
            ++frame_index;
            if(controlled&&c.hold(0,t)){
                ++held;
                if(!in_hold){in_hold=true;hold_since=t;}
                longest=std::max(longest,double(t-hold_since)+1000.0/fps);
            }
            else{
                in_hold=false;
                const double frame=double(bitrate)/8.0/fps;
                if(queue_bytes+frame>queue_limit)++lost;else queue_bytes+=frame;
                sent_bytes+=frame;window_bytes+=frame;
                ++sent;
            }
        }
        if(t>=next_ping){
            next_ping+=ping_ms;
            noise=noise*1103515245u+12345u;
            const double n=jitter_ms*((double((noise>>8)%2001)/1000.0)-1.0);
            // The ping waits in the same queue: its answer arrives only after
            // the queue it saw, plus the path RTT.
            const double sample=std::max(1.0,base(t)+qdelay+n);
            flight.push_back({t,std::uint64_t(sent_bytes),double(t)+sample});
            if(t>=std::uint64_t(measure_from_s)*1000)delays.push_back(qdelay);
            // Recovery: after the event, the queue as seen by pings stays under
            // 100 ms for one full second.
            if(event_ms&&t>=event_ms&&!recovered){
                if(qdelay>=100)calm=0;
                else if(++calm>=int(1000/ping_ms))recovered=t-(1000-ping_ms);
            }
        }
        while(!flight.empty()&&flight.front().arrive<=double(t)){
            const auto p=flight.front();flight.erase(flight.begin());
            if(controlled)c.rtt(p.arrive-double(p.at),t,p.at,p.bytes);
        }
        if(controlled){
            c.outstanding(flight.size()<2?0:flight[1].at,t);   // second-oldest, as the app
            LatencyControl::Window w;w.buffered=0;w.received=sent;w.lost=lost;w.sent=sent;w.held=held;
            w.bytes=std::uint64_t(window_bytes);window_bytes=0;
            sent=held=lost=0;
            if(c.update(t,w))bitrate=c.bitrate();
            if(c.bitrate()!=bitrate)bitrate=c.bitrate(); // rebase inside hold()
        }
        if(probe_ms&&t==probe_ms)probe=bitrate;
    }
    Result r;r.p50=pct(delays,.5);r.p95=pct(delays,.95);r.max=pct(delays,1);
    r.final_bps=bitrate;r.probe_bps=probe;r.longest_hold_ms=longest;r.rebases=c.rebases();
    if(event_ms)r.recover_s=recovered?double(recovered-event_ms)/1000.0:-1;
    return r;
}

void report(const char* name,const Result& r){
    std::printf("%-46s queue p50 %6.1f  p95 %6.1f  max %6.1f ms  pause %4.0f ms  final %5.2f Mbit/s\n",
                name,r.p50,r.p95,r.max,r.longest_hold_ms,r.final_bps/1e6);
}
}

int main(){
    try{
        auto flat30=[](std::uint64_t){return 30.0;};
        // 1) 8 Mbit/s video into a 4 Mbit/s path (school Wi-Fi / TCP relay).
        auto four=[](std::uint64_t){return 4e6;};
        const auto fixed=run(false,8000000,8000000,four,flat30,40,10);
        const auto ctl=run(true,8000000,8000000,four,flat30,40,10);
        report("4 Mbit/s path, fixed 8 Mbit/s (before)",fixed);
        report("4 Mbit/s path, latency control (after)",ctl);
        CHECK(fixed.p50>1000);                  // the old behaviour fills the buffer: seconds
        CHECK(ctl.p95<120&&ctl.p50<60);         // controlled: short queue
        CHECK(ctl.final_bps>=2.0e6&&ctl.final_bps<=4.4e6); // uses most of the path
        CHECK(ctl.longest_hold_ms<1500);

        // 2) Capacity suddenly drops from 20 to 3 Mbit/s for 20 s, then recovers.
        auto drop=[](std::uint64_t t){return (t>=20000&&t<40000)?3e6:20e6;};
        const auto df=run(false,12000000,12000000,drop,flat30,60,25,0,20000);
        const auto d=run(true,12000000,12000000,drop,flat30,60,25,0,20000);
        report("20 -> 3 -> 20 Mbit/s, fixed (before)",df);
        report("20 -> 3 -> 20 Mbit/s, latency control (after)",d);
        std::printf("%-46s backlog cleared after %.1f s (before: %.1f s)\n","  capacity drop:",d.recover_s,df.recover_s);
        CHECK(d.recover_s>=0&&d.recover_s<3.0); // backlog from the drop clears within 3 s
        CHECK(d.p95<100);                       // afterwards stays short
        CHECK(d.final_bps>=6e6);                // climbs back after recovery
        // The pause is the backlog that built before the first ping was overdue
        // (the queue grows 3 ms per ms here); new frames would only have waited
        // behind it.
        CHECK(d.longest_hold_ms<1500);
        CHECK(ctl.rebases==0&&d.rebases==0);    // real congestion is never mistaken for a route change

        // 2b) A collapse to 1 Mbit/s: the queue reaches seconds before any ping
        //     returns. Draining it must not be mistaken for a longer route.
        auto collapse=[](std::uint64_t t){return (t>=20000&&t<40000)?1e6:20e6;};
        const auto deep=run(true,12000000,12000000,collapse,flat30,60,30,0,20000);
        report("20 -> 1 -> 20 Mbit/s, latency control",deep);
        std::printf("%-46s backlog cleared after %.1f s, rebases %u\n","  collapse:",deep.recover_s,deep.rebases);
        CHECK(deep.rebases==0);
        CHECK(deep.recover_s>=0&&deep.recover_s<4.0);

        // 3) No congestion but noisy RTT (+-15 ms): must not throttle needlessly.
        auto wide=[](std::uint64_t){return 100e6;};
        const auto n=run(true,8000000,8000000,wide,[](std::uint64_t){return 40.0;},40,5,15);
        report("100 Mbit/s path, noisy RTT, latency control",n);
        CHECK(n.final_bps>=6e6);

        // 4) The route gets longer (no congestion): RTT 30 -> 230 ms, and 30 -> 90 ms.
        //    Must not freeze video or stay throttled: the new RTT becomes the baseline.
        auto ample=[](std::uint64_t){return 20e6;};
        const auto big=run(true,8000000,8000000,ample,[](std::uint64_t t){return t>=20000?230.0:30.0;},40,25,0,0,24000);
        report("route 30 -> 230 ms RTT, latency control",big);
        std::printf("%-46s longest video pause %.0f ms, bitrate 4 s later %.2f Mbit/s, rebases %u\n","  route change:",
                    big.longest_hold_ms,big.probe_bps/1e6,big.rebases);
        CHECK(big.longest_hold_ms<2000);          // one short pause to test the queue
        CHECK(big.probe_bps>=6e6&&big.final_bps>=7e6);
        const auto mid=run(true,8000000,8000000,ample,[](std::uint64_t t){return t>=20000?90.0:30.0;},40,25,0,0,25000);
        report("route 30 -> 90 ms RTT, latency control",mid);
        std::printf("%-46s bitrate 5 s later %.2f Mbit/s, rebases %u\n","  route change:",mid.probe_bps/1e6,mid.rebases);
        CHECK(mid.probe_bps>=6e6&&mid.final_bps>=7e6);

        // 5) Encoder gate: hysteresis on the local send queue.
        LatencyControl g;g.reset(8000000,8000000);
        const std::size_t high=8000000/8*80/1000;
        CHECK(!g.hold(high,0));CHECK(g.hold(high+1,0));CHECK(g.hold(high/2+1,0));CHECK(!g.hold(high/2-1,0));
        LatencyControl small;small.reset(1000000,1000000);
        CHECK(!small.hold(40*1024,0)&&small.hold(49*1024+1,0)); // never below one 48 KiB frame

        // 6) The low-water callback must match the encoder gate exactly.
        LatencyControl fast;fast.reset(20'000'000,20'000'000,120);
        CHECK(fast.resume_bytes()==39'999);
        CHECK(!fast.hold(80'000,0)&&fast.hold(80'001,1));
        CHECK(fast.hold(fast.resume_bytes()+1,2)&&!fast.hold(fast.resume_bytes(),3));
        fast.reset(400'000,4'000'000,120);
        CHECK(fast.resume_bytes()==12*1024-1);
        CHECK(!fast.hold(24*1024,0)&&fast.hold(24*1024+1,1));
        fast.reset(8'000'000,8'000'000);
        CHECK(!fast.holding()&&fast.resume_bytes()==g.resume_bytes());

        // 7) Never probe higher on still images, stale RTT, or one-way data.
        // The receiver's current grant must report actual recent delivery.
        fast.reset(12'000'000,20'000'000,120);
        const auto start=fast.bitrate();
        const auto delivered=LatencyControl::Window{0,120,0,120,0,start/8};
        fast.update(1000,delivered);
        CHECK(fast.bitrate()==start); // no RTT at all
        for(unsigned tick=11;tick<=20;++tick)fast.rtt(10.,tick*100);
        fast.update(2000,{0,0,0,120,0,start/8});
        CHECK(fast.bitrate()==start); // no received frames
        fast.update(3000,delivered);
        CHECK(fast.bitrate()==start); // old RTT samples
        fast.rtt(10.,4000);fast.update(4000,{0,1,0,1,0,512});
        CHECK(fast.bitrate()==start); // still image
        fast.rtt(10.,5000);fast.update(5000,{0,50,0,120,0,start/8});
        CHECK(fast.bitrate()==start); // falling behind despite a quiet uplink
        fast.rtt(10.,6000);fast.update(6000,delivered);
        CHECK(fast.bitrate()>start&&fast.bitrate()<=20'000'000);
        const auto before=fast.bitrate();
        fast.rtt(10.,7000);fast.update(7000,{0,100,20,120,0,start/8});
        CHECK(fast.bitrate()<before);
        CHECK(fast.resume_bytes()==std::size_t(fast.bitrate()/8)*32/1000/2-1);

        // 8) A loaded 120 fps direct stream can grow into a clean path. A
        // deep-buffer relay must pace itself instead of filling a 2 MiB queue.
        const auto clean=run(true,24'000'000,40'000'000,wide,flat30,30,5,0,0,0,120);
        report("120 fps, 100 Mbit/s path",clean);
        CHECK(clean.final_bps==40e6&&clean.longest_hold_ms==0&&clean.p95<5);
        const auto relay=run(true,4'000'000,8'000'000,four,flat30,40,10,0,0,0,120);
        report("120 fps, 4 Mbit/s deep-buffer path",relay);
        CHECK(relay.p95<120&&relay.p50<60&&relay.longest_hold_ms<1500);
        CHECK(relay.final_bps>=2e6&&relay.final_bps<=4.5e6);
        const auto dip=run(true,6'000'000,20'000'000,drop,flat30,60,25,0,20000,0,120);
        report("120 fps, 20 -> 3 -> 20 Mbit/s path",dip);
        CHECK(dip.p95<150&&dip.final_bps>=8e6&&dip.rebases==0);
        CHECK(dip.recover_s>=0&&dip.recover_s<4);

        // A profile switch midway through a lossy window must not instantly
        // cut the new profile on the first evaluation (system uptime > 1 s).
        LatencyControl switched;
        switched.reset(8'000'000,8'000'000);
        switched.update(10'000,{});
        switched.update(10'010,{.received=16,.lost=4,.sent=16,.held=3,.bytes=50'000});
        switched.reset(12'000'000,20'000'000,120);
        CHECK(!switched.update(10'020,{})&&switched.bitrate()==12'000'000);
        switched.update(11'020,{.received=16,.lost=4,.sent=16,.held=3,.bytes=50'000});
        CHECK(switched.bitrate()==9'600'000); // current loss must still be acted on
        switched.reset(8'000'000,8'000'000);
        CHECK(!switched.update(1'000'000,{})&&switched.bitrate()==8'000'000);

        std::printf("PASS: %u latency-control checks\n",checks);
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
