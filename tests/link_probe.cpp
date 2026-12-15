// End-to-end video latency through the real transport stack, on one PC.
//
// Two Peers (libdatachannel: SCTP over DTLS, the same lanes and reliability as
// the app) talk through the TCP-relay bridges, joined by an in-memory link that
// is shaped like a real network: a bottleneck rate, one-way delay, a router or
// TCP buffer of a given depth, and optional random loss. The host side sends
// 60 fps "video" the way the app does (16 KiB slices on the Video lane, IDR
// frames, health pings every 200 ms, the viewer's frame/loss counters and key
// requests) with either the 0.6.0 sender logic or the 0.6.1 latency control
// (app/latency.h, unchanged). The viewer measures, per frame, the time from
// "frame ready to send" to "last slice received": the part of a remote
// operation's delay that depends on the network and on the sender's choices.
//
// Manual probe (real time, ~3-4 minutes for all scenarios):
//   link_probe [scenario-number] [seconds] [sctp-profile] [which]
//   sctp-profile: 0 libdatachannel defaults, 1 = the app's settings, 2.. experiments (net::tune_sctp)
//   which: 0 both, 1 only 0.6.0, 2 only current
//   ping-ms: health ping interval of the current logic (default: the app's)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mmsystem.h>
#include "network/relay.h"
#include "signaling/lan.h"
#include "app/latency.h"
#include "network/peer.h"
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
#pragma comment(lib, "winmm.lib")

using namespace sher;
using namespace sher::net;
using namespace std::chrono_literals;

namespace {
struct Link {
    std::function<double(double)> rate;   // bit/s at t seconds
    double delay_ms{10};
    std::size_t buffer{4u << 20};         // bytes queued at the bottleneck before drops
    double loss{};                        // random datagram loss (0..1)
};

struct Shaped {
    std::mutex lock;
    std::condition_variable wake;
    struct Item { Clock::time_point at; std::vector<std::uint8_t> data; };
    std::deque<Item> q[2];                // q[d]: datagrams arriving at side d
    Clock::time_point free_at[2];
    Link link[2];                         // link[s]: direction sent by side s
    Clock::time_point t0{now()};
    std::uint64_t rng{88172645463325252ull};
    bool closed{};
    std::uint64_t dropped[2]{};
    double random(){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;return double(rng%1000000ull)/1000000.0;}
};

class ShapedEnd final : public relay::Channel {
    std::shared_ptr<Shaped> s_;
    int side_;
public:
    ShapedEnd(std::shared_ptr<Shaped> s,int side):s_(std::move(s)),side_(side){}
    ~ShapedEnd() override {abort();}
    bool send(std::span<const std::uint8_t> m) override {
        std::lock_guard g(s_->lock);
        if(s_->closed||m.empty()||m.size()>relay::max_message)return false;
        const auto t=now();
        auto& L=s_->link[side_];
        const double rate=std::max(1e5,L.rate(std::chrono::duration<double>(t-s_->t0).count()));
        auto& free=s_->free_at[side_];
        if(free<t)free=t;
        const double backlog=std::chrono::duration<double>(free-t).count()*rate/8.0;
        if(backlog+double(m.size())>double(L.buffer)||(L.loss>0&&s_->random()<L.loss)){++s_->dropped[side_];return true;}
        free+=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(m.size())*8.0/rate));
        const auto at=free+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double,std::milli>(L.delay_ms));
        s_->q[1-side_].push_back({at,{m.begin(),m.end()}});
        s_->wake.notify_all();
        return true;
    }
    bool receive(std::vector<std::uint8_t>& out) override {
        std::unique_lock g(s_->lock);
        for(;;){
            if(s_->closed)return false;
            auto& q=s_->q[side_];
            if(q.empty()){s_->wake.wait(g);continue;}
            const auto at=q.front().at;
            if(at<=now()){out=std::move(q.front().data);q.pop_front();return true;}
            s_->wake.wait_until(g,at);
        }
    }
    void abort() noexcept override {
        std::lock_guard g(s_->lock);
        s_->closed=true;
        s_->wake.notify_all();
    }
};

template<class T> void put(std::vector<std::uint8_t>& v,T x){const auto* p=reinterpret_cast<const std::uint8_t*>(&x);v.insert(v.end(),p,p+sizeof(T));}
template<class T> T get(const std::vector<std::uint8_t>& v,std::size_t at){T x{};if(at+sizeof(T)<=v.size())memcpy(&x,v.data()+at,sizeof(T));return x;}
std::uint64_t fine_ms(){return micros()/1000;}   // as the app's rate control
double pct(std::vector<double> v,double p){
    if(v.empty())return 0;
    std::sort(v.begin(),v.end());
    return v[std::min(v.size()-1,std::size_t(p*double(v.size()-1)+0.5))];
}

struct Options {
    const char* name{};
    bool controlled{true};
    double gop_s{2};
    unsigned window_ms{250};      // encoder HRD window (bounds IDR size)
    Link up,down;
    int seconds{30};
    int warmup_s{3};
    unsigned max_bps{7500000};
    int fps{60};
    unsigned ping_ms{200};
};
struct Result {
    double p50{},p95{},p99{},max{},fps{},mbps{},freeze_ms{};
    std::uint64_t held{},dropped{},lost{},idr{},link_drops{};
    unsigned rebases{},min_kbps{};
    double max_at_s{};
};

constexpr std::size_t chunk=16*1024;

Result run(const Options& o){
    const std::string ip=relay::loopback;
    auto shaped=std::make_shared<Shaped>();
    shaped->link[0]=o.up;shaped->link[1]=o.down;
    Peer host(ip),guest(ip);
    auto hostBridge=std::make_shared<relay::Bridge>(std::make_unique<ShapedEnd>(shaped,0));
    auto guestBridge=std::make_shared<relay::Bridge>(std::make_unique<ShapedEnd>(shaped,1));
    const auto offer=host.local(true,{});
    hostBridge->pin(relay::loopback_port(offer));
    guest.remote(true,relay::repoint(offer,guestBridge->port()),ip);
    const auto answer=guest.local(false,{});
    guestBridge->pin(relay::loopback_port(answer));
    host.remote(false,relay::repoint(answer,hostBridge->port()),ip);
    hostBridge->expect_peer_observation(guestBridge->port());
    guestBridge->expect_peer_observation(hostBridge->port());
    host.attach_relay(hostBridge);guest.attach_relay(guestBridge);
    hostBridge->start();guestBridge->start();
    if(!host.wait_ready({},10000)||!guest.wait_ready({},10000))throw std::runtime_error("relay session did not open");

    // ---- viewer ----
    std::mutex rl;
    std::vector<double> lat;
    double worst{},worst_at{};
    std::atomic<bool> stop{};
    std::atomic<std::uint64_t> completed{},lostFrames{};
    double maxGap{};
    const auto measureFrom=micros()+std::uint64_t(o.warmup_s)*1000000ull;
    std::thread viewer([&]{
        std::map<std::uint32_t,std::pair<std::uint16_t,std::uint16_t>> partial; // id -> (got, parts)
        std::uint32_t last{};std::uint64_t lastDone{},lastReport{};
        bool want_key=false;std::uint64_t lastKey{};
        while(!stop){
            for(auto& m:guest.drain()){
                if(m.data.empty())continue;
                if(m.lane==Lane::Health&&m.data[0]=='P'){
                    auto echo=m.data;echo[0]='Q';(void)guest.send(Lane::Health,echo);
                }else if(m.lane==Lane::Video&&m.data[0]=='F'){
                    const auto id=get<std::uint32_t>(m.data,1);
                    const auto sent=get<std::uint64_t>(m.data,5);
                    const auto parts=get<std::uint16_t>(m.data,13);
                    if(id<=last)continue;
                    auto& e=partial[id];e.second=parts;
                    if(++e.first<parts)continue;
                    const auto t=micros();
                    if(id>last+1&&last){lostFrames+=id-last-1;want_key=true;}
                    last=id;++completed;
                    for(auto it=partial.begin();it!=partial.end()&&it->first<=id;)it=partial.erase(it);
                    if(sent>=measureFrom){
                        std::lock_guard g(rl);
                        lat.push_back(double(t-sent)/1000.0);
                        if(lat.back()>worst){worst=lat.back();worst_at=double(sent-(measureFrom-std::uint64_t(o.warmup_s)*1000000ull))/1e6;}
                        if(lastDone)maxGap=std::max(maxGap,double(t-lastDone)/1000.0);
                    }
                    lastDone=t;
                }
            }
            const auto t=micros();
            if(t-lastReport>=200000){
                lastReport=t;
                std::vector<std::uint8_t> r{'R'};put(r,completed.load());put(r,lostFrames.load());
                (void)guest.send(Lane::Session,r);
            }
            if(want_key&&t-lastKey>=350000){
                const std::uint8_t k[]{'K'};
                if(guest.send(Lane::Session,k)){lastKey=t;want_key=false;}
            }
            guest.wait(1);
        }
    });

    // ---- host (sender) ----
    LatencyControl ctl;ctl.reset(o.max_bps,o.max_bps);
    unsigned bitrate=o.max_bps;
    Result r;
    std::uint64_t remoteReceived{},remoteLoss{},acks{},drops{},encoded{},held{};
    std::uint64_t lastPing{},lastAdapt{},lastDropKey{},lastKeyReq{},lastIdr{};
    const auto start=micros();
    const auto interval=1000000ull/std::uint64_t(o.fps);
    auto next=start;
    std::uint32_t id{};
    bool key=true,wasHeld=false;
    double debt{};                       // bytes an IDR borrowed from the next frames (CBR)
    std::uint64_t bytes{},sentFrames{};
    std::map<std::uint64_t,std::uint64_t> marks;   // ping stamp -> video bytes sent by then
    std::uint64_t lastPong{},windowBytes{};
    char tr[64]{};                                   // LINK_TRACE="from-to" seconds
    const bool trace=GetEnvironmentVariableA("LINK_TRACE",tr,sizeof(tr))>0;
    double trace_from=0,trace_to=1e9;std::uint64_t lastTrace=0;
    if(trace)(void)sscanf_s(tr,"%lf-%lf",&trace_from,&trace_to);
    while(micros()-start<std::uint64_t(o.seconds)*1000000ull){
        const auto t=micros();
        for(auto& m:host.drain()){
            if(m.data.empty())continue;
            if(m.lane==Lane::Health&&m.data[0]=='Q'){
                const auto stamp=get<std::uint64_t>(m.data,1);
                if(stamp>lastPong)lastPong=stamp;
                if(t>=stamp&&o.controlled){
                    const auto it=marks.find(stamp);
                    const auto now=fine_ms(),age=(t-stamp)/1000;
                    if(it!=marks.end()&&now>=age)ctl.rtt(double(t-stamp)/1000.0,now,now-age,it->second);
                    else ctl.rtt(double(t-stamp)/1000.0,now);
                }
            }else if(m.lane==Lane::Session&&m.data[0]=='R'){
                remoteReceived=get<std::uint64_t>(m.data,1);remoteLoss=get<std::uint64_t>(m.data,9);
            }else if(m.lane==Lane::Session&&m.data[0]=='K'){
                if(millis()-lastKeyReq>=350){key=true;lastKeyReq=millis();}
            }
        }
        if(t-lastPing>=std::uint64_t(o.ping_ms)*1000){
            lastPing=t;std::vector<std::uint8_t> p{'P'};put(p,t);(void)host.send(Lane::Health,p);
            marks[t]=bytes;
            while(marks.size()>64)marks.erase(marks.begin());
        }
        const auto added=remoteReceived>=acks?remoteReceived-acks:0;
        const auto lost=remoteLoss>=drops?remoteLoss-drops:0;
        if(o.controlled){
            acks=remoteReceived;drops=remoteLoss;
            {
                std::uint64_t oldest=0;unsigned seen=0;   // the second-oldest unanswered ping (as the app)
                for(const auto& [stamp,b]:marks)if(stamp>lastPong&&++seen==2){oldest=stamp;break;}
                const auto now=fine_ms(),age=oldest&&t>oldest?(t-oldest)/1000:0;
                ctl.outstanding(oldest&&now>age?now-age:0,now);
            }
            LatencyControl::Window w;w.buffered=host.buffered(Lane::Video);w.received=added;w.lost=lost;
            w.bytes=bytes-windowBytes;windowBytes=bytes;
            w.sent=std::exchange(encoded,0);w.held=std::exchange(held,0);
            if(ctl.update(fine_ms(),w))bitrate=std::min(o.max_bps,ctl.bitrate());
            if(t-start>std::uint64_t(o.warmup_s)*1000000ull&&(!r.min_kbps||bitrate/1000<r.min_kbps))r.min_kbps=bitrate/1000;
        }else if(millis()-lastAdapt>=1000){           // 0.6.0 Link::adapt
            lastAdapt=millis();acks=remoteReceived;drops=remoteLoss;
            const auto pressure=host.buffered(Lane::Video);
            const std::size_t highWater=std::max<std::size_t>(163840,bitrate/8u/6u);
            const bool highLoss=(added+lost>=5)&&(lost*25>added+lost);
            if(pressure>highWater*2u)bitrate=std::max(400000u,bitrate*2u/3u);
            else if(pressure>highWater||highLoss)bitrate=std::max(400000u,bitrate*3u/4u);
            else if(lost==0&&pressure<49152)bitrate=std::min(o.max_bps,bitrate+o.max_bps/16u);
        }
        if(trace&&o.controlled&&t-lastTrace>=100000){
            lastTrace=t;
            const double ts=double(t-start)/1e6;
            if(ts>=trace_from&&ts<=trace_to){
                double backlog=0;
                {
                    std::lock_guard g(shaped->lock);
                    const auto n=now();
                    const double rate=std::max(1e5,shaped->link[0].rate(std::chrono::duration<double>(n-shaped->t0).count()));
                    if(shaped->free_at[0]>n)backlog=std::chrono::duration<double,std::milli>(shaped->free_at[0]-n).count();
                    (void)rate;
                }
                std::printf("  t=%5.1f br=%5.2f hold=%d drain=%d q=%6.1f m=%5.1f buffered=%6zu link-queue=%6.1f ms\n",ts,bitrate/1e6,
                            int(ctl.holding()),int(ctl.draining()),ctl.queue_delay(),ctl.margin(),host.buffered(Lane::Video),backlog);
            }
        }
        bool hold=false;
        if(o.controlled){
            hold=ctl.hold(host.buffered(Lane::Video),fine_ms());
            if(ctl.bitrate()!=bitrate)bitrate=std::min(o.max_bps,ctl.bitrate());
            if(wasHeld&&!hold&&next>t)next=t;          // queue drained: send the newest screen now
            wasHeld=hold;
        }
        if(t>=next){
            next=(t>next+interval*2)?t+interval:next+interval;
            if(hold){++held;++r.held;}
            else{
                if(o.gop_s>0&&t-lastIdr>=std::uint64_t(o.gop_s*1e6))key=true;
                const double p=double(bitrate)/8.0/o.fps;
                double size=0;
                const bool idr=key;
                if(idr){
                    const double hrd=std::max(o.window_ms>=250?65536.0:24576.0,double(bitrate)/8.0*o.window_ms/1000.0);
                    size=std::min(8.0*p,hrd);debt+=size-p;key=false;lastIdr=t;++r.idr;
                }else{
                    const double pay=std::min(debt,p*0.5);debt-=pay;size=p-pay;
                }
                const auto total=std::max<std::size_t>(64,std::size_t(size));
                ++encoded;
                // 0.6.0/0.6.1 Link::service_media: drop non-key frames over the send budget.
                const std::size_t budget=std::max<std::size_t>(262144,bitrate/8u/4u);
                if(!idr&&host.buffered(Lane::Video)>budget){
                    ++r.dropped;
                    if(millis()-lastDropKey>=500){key=true;lastDropKey=millis();}
                }else{
                    ++id;
                    const auto parts=std::uint16_t((total+chunk-1)/chunk);
                    bool ok=true;
                    for(std::uint16_t i=0;i<parts&&ok;++i){
                        std::vector<std::uint8_t> m{'F'};put(m,id);put(m,t);put(m,parts);
                        const std::size_t n=std::min(chunk,total-std::size_t(i)*chunk);
                        m.resize(m.size()+n,std::uint8_t(0x5a));
                        ok=host.send(Lane::Video,m);
                    }
                    if(!ok){++r.dropped;key=true;}
                    else{bytes+=total;++sentFrames;}
                    if(idr)lastDropKey=millis();
                }
            }
        }
        host.wait(1);
    }
    stop=true;viewer.join();
    r.rebases=ctl.rebases();
    {
        std::lock_guard g(rl);
        r.p50=pct(lat,.5);r.p95=pct(lat,.95);r.p99=pct(lat,.99);r.max=pct(lat,1);
        r.fps=double(lat.size())/double(o.seconds-o.warmup_s);r.freeze_ms=maxGap;r.max_at_s=worst_at;
    }
    r.mbps=double(bytes)*8.0/double(o.seconds)/1e6;
    r.lost=lostFrames;
    {std::lock_guard g(shaped->lock);r.link_drops=shaped->dropped[0];}
    shaped->closed=true;shaped->wake.notify_all();
    return r;
}

void report(const Options& o,const Result& r){
    std::printf("%-36s %-7s frame delay p50 %6.1f  p95 %6.1f  p99 %6.1f  max %6.1f ms | %4.1f fps  %5.2f Mbit/s  longest gap %5.0f ms  held %4llu dropped %3llu lost %3llu idr %3llu link-drop %llu rebase %u min %u kbit/s max@%.1fs\n",
        o.name,o.controlled?"now":"0.6.0",r.p50,r.p95,r.p99,r.max,r.fps,r.mbps,r.freeze_ms,
        (unsigned long long)r.held,(unsigned long long)r.dropped,(unsigned long long)r.lost,(unsigned long long)r.idr,(unsigned long long)r.link_drops,r.rebases,r.min_kbps,r.max_at_s);
    std::fflush(stdout);
}
}

int main(int argc,char** argv){
    WSADATA d{};
    if(WSAStartup(MAKEWORD(2,2),&d))return 4;
    timeBeginPeriod(1);
    const int only=argc>1?std::atoi(argv[1]):0;
    const int seconds=argc>2?std::atoi(argv[2]):30;
    const int sctp=argc>3?std::atoi(argv[3]):1;
    const int which=argc>4?std::atoi(argv[4]):0;
    const unsigned ping_ms=argc>5?unsigned(std::atoi(argv[5])):100;
    tune_sctp(sctp);
    auto fixed=[](double bps){return [bps](double){return bps;};};
    const Link back{fixed(20e6),15,1u<<20,0};
    std::vector<Options> list;
    // 1) School Wi-Fi / Cloudflare TCP relay: 5 Mbit/s, deep buffer, no loss.
    {Options o;o.name="5 Mbit/s, 15 ms, deep buffer (relay)";o.up={fixed(5e6),15,8u<<20,0};o.down=back;list.push_back(o);}
    // 2) Capacity collapses for 10 s.
    {Options o;o.name="20 -> 3 -> 20 Mbit/s, 10 ms";o.up={[](double t){return (t>=12&&t<22)?3e6:20e6;},10,2u<<20,0};o.down=back;list.push_back(o);}
    // 3) Direct UDP through a home router: 12 Mbit/s, 256 KiB buffer, 0.5% loss.
    {Options o;o.name="12 Mbit/s, 20 ms, 0.5% loss (UDP)";o.up={fixed(12e6),20,256u<<10,0.005};o.down=back;list.push_back(o);}
    // 4) Plenty of bandwidth.
    {Options o;o.name="50 Mbit/s, 5 ms";o.up={fixed(50e6),5,2u<<20,0};o.down=back;list.push_back(o);}
    int rc=0;
    try{
        std::printf("link_probe: real SCTP/DTLS over shaped in-memory relay link, 60 fps, 7.5 Mbit/s max (1080p60 Balanced), SCTP profile %d\n",
                    sctp);
        for(std::size_t i=0;i<list.size();++i){
            if(only&&int(i+1)!=only)continue;
            auto o=list[i];o.seconds=seconds;
            auto before=o;before.controlled=false;before.gop_s=2;before.window_ms=250;
            if(which!=2)report(before,run(before));
            auto after=o;after.controlled=true;after.gop_s=0;after.window_ms=120; // keyframes on request only
            after.ping_ms=ping_ms;
            if(which!=1)report(after,run(after));
        }
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL: %s\n",e.what());rc=1;}
    cleanup();
    timeEndPeriod(1);
    WSACleanup();
    return rc;
}
