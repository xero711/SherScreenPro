#include "app/input_lease.h"
#include "app/display_lease.h"
#include <cstdlib>
#include <iostream>

int main(){
    sher::InputLease lease;
    unsigned checked{};
    auto expect=[&](bool good){
        if(!good){std::cerr<<"input lease failure after "<<checked<<" checks\n";std::exit(1);}
        ++checked;
    };
    // Virtual 1 kHz pointer, healthy network: 250 Hz maximum with the
    // final point flushed once movement stops. This is not measured RTT.
    {
        using Queue=sher::LatestMotion<unsigned>;
        using R=sher::MotionResult;
        constexpr uint64_t start=1'000'000;
        Queue q;
        unsigned sent{},last{},attempts{};
        auto send=[&](unsigned value,uint64_t arrival){
            expect(arrival==start+value*1000ULL);
            expect(!sent||value>last);
            ++sent;last=value;return R::Sent;
        };
        for(unsigned i=0;i<1000;++i){
            const auto now=start+i*1000ULL;
            q.offer(i,now);
            q.flush(now,false,send);
            expect(last==i-i%4);
        }
        expect(sent==250 && last==996 && q.pending());
        q.flush(start+1'000'000,false,send);
        expect(sent==251 && last==999 && !q.pending());
        q.reset();sent=last=0;
        auto busy=[&](unsigned,uint64_t){++attempts;return R::Busy;};
        for(unsigned i=0;i<1000;++i){
            const auto now=start+i*1000ULL;
            q.offer(i,now);
            q.flush(now,false,busy);
            q.flush(now+400,false,busy);
            q.flush(now+999,false,busy);
            expect(q.pending()&&attempts==i+1);
        }
        q.flush(start+1'000'000,false,send);
        expect(sent==1 && last==999 && !q.pending());
        // Short congestion: the last point may be retried even when no
        // new mouse messages arrive. Every attempt retains the first stamp.
        for(unsigned age=1;age<=45;++age) {
            q.reset();sent=last=0;
            q.offer(0,start);
            q.flush(start,false,busy);
            for(unsigned ms=1;ms<age;++ms)q.flush(start+ms*1000ULL,false,busy);
            q.flush(start+age*1000ULL,false,send);
            expect(sent==unsigned(age<=32) && !q.pending());
        }
        expect(!Queue::fresh(0,0) && !Queue::fresh(start+1,start));
        expect(Queue::fresh(start,start+32'000) && !Queue::fresh(start,start+32'001));
        // A click/wheel/release clears the retry. Keyboard forces at most
        // one immediate pre-barrier attempt, not a retry after the action.
        for(unsigned cause=0;cause<4;++cause){
            q.reset();sent=last=0;
            q.offer(7,start+7000);
            q.flush(start+7000,false,busy);
            expect(q.pending());
            if(cause==0)q.clear();
            if(cause==1)q.flush(start+7001,true,busy);
            if(cause==2)q.reset();
            if(cause==3)q.flush(start+8000,false,[&](unsigned,uint64_t){q.clear();return R::Drop;});
            expect(!q.pending());
            q.flush(start+9000,false,send);
            expect(sent==0);
        }
        q.reset();sent=last=0;
        q.offer(2,start+2000);q.flush(start+2000,false,send);
        q.offer(3,start+3000);q.flush(start+3000,true,send);
        expect(sent==2 && last==3 && !q.pending());
    }
    lease.issued(2'000'000);
    expect(!lease.allows(2'000'000,2'010'000,2'015'000,true));
    lease.observed(2'000'001,2'010'000,2'015'000);
    expect(!lease.fresh(2'015'000));
    lease.observed(2'000'000,2'010'000,2'015'000);
    expect(lease.fresh(2'015'000));
    expect(lease.allows(2'000'000,2'010'000,2'015'000,true));
    expect(!lease.allows(2'000'000,2'010'000,2'015'000,false));
    expect(!lease.allows(2'000'000,2'010'000,2'135'001,true));
    expect(!lease.allows(2'000'000,2'015'000,2'014'000,true));
    expect(!lease.allows(2'000'000,1'999'999,2'014'000,true));
    expect(!lease.allows(2'000'000,3'201'000,3'201'000,true));
    expect(!lease.fresh(3'220'001));
    lease.reset();
    expect(!lease.fresh(2'015'000)&&!lease.known(2'000'000,2'015'000));
    lease.issued(5'000'000);
    lease.observed(5'000'000,5'000'500,5'125'501);
    expect(!lease.fresh(5'125'501));
    for(uint64_t i=1;i<=17;++i)lease.issued(6'000'000+i);
    expect(!lease.known(6'000'001,6'000'018)&&lease.known(6'000'017,6'000'018));
    expect(!lease.known(0,6'000'018));
    // Generated clocks only: no window, GPU, peer, desktop capture or OS input.
    using sher::DisplayLease;
    using sher::DisplayInterlock;
    constexpr uint64_t t=30'000'000,source=800'000'000'000ULL,limit=DisplayLease::max_age_us;
    expect(!DisplayLease::recent(0,t)&&!DisplayLease::recent(t+1,t));
    expect(DisplayLease::recent(t,t+limit-1)&&!DisplayLease::recent(t,t+limit));
    DisplayLease video;
    DisplayInterlock gate;
    expect(!gate.observe(video.interval(t))&&!gate.allows(t));
    video.presented(1,source,t,t+100);
    expect(video.interval(t+100)==t+100&&!gate.observe(video.interval(t+100)));
    expect(!gate.allows(t+99)&&gate.allows(t+100));
    // Heartbeats continue while output stalls; repeatedly repainting the
    // exact same serial, even with current timestamps, must not renew it.
    lease.reset();
    unsigned releases=0;
    for(uint64_t i=1;i<=25;++i){
        const auto tick=t+i*100'000;
        lease.issued(tick-3'000);
        lease.observed(tick-3'000,tick-2'000,tick);
        expect(lease.allows(tick-3'000,tick-2'000,tick,true));
        video.presented(1,source+i*100'000,tick,tick);
        if(gate.observe(video.interval(tick)))++releases;
        expect(gate.allows(tick)==(tick-t<limit));
        expect(releases==unsigned(tick-t>=limit));
    }
    // New serial, same old source; then a buffered image with only 20 ms
    // source progress. Neither should resume remote control.
    video.presented(2,source,t+2'510'000,t+2'510'001);
    expect(!video.interval(t+2'510'001));
    video.presented(3,source+20'000,t+2'520'000,t+2'520'001);
    expect(!video.interval(t+2'520'001));
    constexpr auto resumed=t+2'600'000;
    video.presented(4,source+2'600'000,resumed,resumed+5);
    expect(!gate.observe(video.interval(resumed+5)));
    expect(!gate.allows(resumed-1)&&!gate.allows(resumed+4)&&gate.allows(resumed+5));
    // A complete freeze/resume can occur between transport polls. Release
    // exactly once before accepting only actions queued after recovery.
    constexpr auto next=resumed+2'000'000;
    video.presented(5,source+4'600'000,next,next);
    expect(gate.observe(video.interval(next))&&!gate.allows(next-1)&&gate.allows(next));
    expect(!gate.observe(video.interval(next+1)));
    video.presented(6,source+4'600'000,next+1,next+1);
    expect(gate.observe(video.interval(next+1))&&!gate.allows(next+1));
    // Separate grant/monitor objects: a late presentation from the old
    // pipeline must not arm the new grant's gate.
    DisplayLease fresh;
    gate={};
    video.presented(7,source+5'000'000,next+400'000,next+400'000);
    expect(video.interval(next+400'000)&&!gate.observe(fresh.interval(next+400'000))&&!gate.allows(next+400'000));
    fresh.presented(1,0,t,t);
    fresh.presented(2,10,t+1,t);
    fresh.presented(3,20,t,t+limit);
    expect(!fresh.interval(t+limit));
    fresh.presented(4,30,t+limit,t+limit);
    expect(!gate.observe(fresh.interval(t+limit))&&gate.allows(t+limit));
    fresh.presented(5,40,t+limit-1,t+limit+1);
    expect(gate.observe(fresh.interval(t+limit+1))&&!gate.allows(t+limit+1));
    // A queued decoder and a delayed path each below the limit must still
    // share one age budget. Use the opposite host/viewer clock offset.
    DisplayLease delayed;
    delayed.presented(1,1,t,t);
    delayed.presented(2,100'001,t+900'000,t+1'600'000);
    expect(!delayed.interval(t+1'600'000));
    delayed.presented(3,2'000'001,t+2'000'000,t+2'000'005);
    expect(delayed.interval(t+2'000'005)==t+2'000'005);
    delayed.presented(4,2'000'000,t+2'000'010,t+2'000'012);
    expect(!delayed.interval(t+2'000'012));
    // Normal quiet desktop: old hosts send one still each second, even
    // when the WGC producer has no changed pixels to report.
    DisplayLease still;
    gate={};
    for(uint64_t i=0;i<3600;++i){
        const auto jitter=(i%11)*10'000;
        const auto arrival=t+i*1'000'000+jitter;
        const auto painted=arrival+20'000;
        if(i)expect(still.interval(painted-1)==t+20'000);
        still.presented(i+1,source+i*1'000'000,arrival,painted);
        expect(!gate.observe(still.interval(painted))&&gate.allows(painted));
        expect(still.interval(painted)==t+20'000);
    }
    std::cout<<"PASS "<<checked<<" input/route proof, display freeze, backlog, scope and recovery checks\n";
}
