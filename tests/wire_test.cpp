#include "protocol/wire.h"
#include "app/audio_stream.h"
#include "app/video_recovery.h"
#include <iostream>
#include <limits>
using namespace sher;
using namespace sher::wire;
template<class F> bool rejects(F f){try{f();}catch(...){return true;}return false;}
namespace {
// Only in-memory PCM and counters. No OS playback, recording, socket or GUI.
struct Source {
    static inline unsigned starts{},stops{},pending{};
    static inline bool broken{};
    bool start(){++starts;return true;}
    void stop(){++stops;pending=0;}
    bool failed()const{return broken;}
    bool pop(audio::Chunk& value){
        if(!pending)return false;
        --pending;
        value[0]=-32768;value[1]=32767;value.back()=-711;
        return true;
    }
};
struct Sink {
    static inline unsigned starts{},stops{},pushed{};
    static inline bool broken{};
    bool start(){++starts;return true;}
    void stop(){++stops;}
    bool failed()const{return broken;}
    bool push(const audio::Chunk& value){
        demand(value[0]==-32768&&value[1]==32767&&value.back()==-711,"PCM round trip");
        ++pushed;return true;
    }
};
void system_audio(){
    for(unsigned mask=0;mask<256;++mask){
        Writer offer({Kind::Grant,10,20,1});
        offer.put_grant({true,false,false,false,false,true},{720,60,VideoMode::Balanced},{1280,720});
        demand(offer.data[header_size]==33,"separate sound flag");
        offer.data[header_size]=static_cast<uint8_t>(mask);
        Reader check{offer.data};(void)check.header(Lane::Session);
        Permissions p;Quality q;Dims d;
        const bool ok=!rejects([&]{check.grant(p,q,d);});
        demand(ok==((mask&1)!=0&&mask<64),"grant reserved bits");
        if(ok)demand(p.audio==bool(mask&32)&&p.clipboard==bool(mask&16)&&
                     p.mouse==bool(mask&4)&&p.ink==bool(mask&2)&&p.keyboard==bool(mask&8),
                     "audio grant alias");
    }
    AudioStream<Source,Sink> tx,rx;
    AudioScope host{10,20,true,false,false,true,false,false,{true,false,false,false,false,true}};
    std::vector<Bytes> samples;
    auto send=[&](const Bytes& bytes){samples.push_back(bytes);return true;};
    tx.service(host,1,send);host.granted=true;
    tx.service(host,2,send);host.acked=true;host.rights.audio=false;
    tx.service(host,3,send);host.rights.audio=true;host.fixture=true;
    tx.service(host,4,send);host.fixture=false;host.current=false;
    tx.service(host,5,send);host.current=true;host.rights.view=false;
    tx.service(host,6,send);host.rights.view=true;
    demand(!Source::starts&&samples.empty(),"unapproved or fixture audio opened");
    Source::pending=8;
    tx.service(host,7,send);
    demand(Source::starts==1&&samples.size()==4&&Source::pending==4,"bounded audio burst");
    const auto& first=samples[0];
    demand(first.size()==audio_packet_size&&first.size()==992,"audio size");
    demand(rejects([&]{(void)Reader{first}.header(Lane::Video);}),"sound on video lane");
    auto old=first;old[5]=1;
    demand(rejects([&]{(void)Reader{old}.header(Lane::Audio);}),"old protocol accepted");
    for(size_t i=0;i<first.size();++i){
        Reader r{std::span(first).first(i)};
        demand(rejects([&]{(void)r.header(Lane::Audio);(void)r.sound();}),"truncated audio accepted");
    }
    auto extra=first;extra.push_back(0);
    Reader over{extra};(void)over.header(Lane::Audio);
    demand(rejects([&]{(void)over.sound();}),"oversize audio accepted");
    auto viewer=host;viewer.host=false;
    auto take=[&](size_t i,uint64_t arrival,uint64_t now){
        Reader r{samples.at(i)};const auto h=r.header(Lane::Audio);
        return rx.receive(viewer,h,r,arrival,now);
    };
    viewer.acked=false;
    rx.service(viewer,10,send);
    demand(!Sink::starts&&!take(0,11,11),"viewer not yet ready");
    viewer.acked=true;rx.service(viewer,12,send);
    demand(Sink::starts==1&&take(0,12,13)&&!take(0,13,14),"receive sequence replay");
    demand(!take(1,14,40'015)&&!take(1,20,19),"stale/future local arrival");
    demand(take(2,15,16)&&!take(1,16,17),"loss or reordering");
    viewer.muted=true;
    rx.service(viewer,17,send);
    demand(Sink::stops==1&&!take(3,18,19),"mute failed");
    viewer.muted=false;rx.service(viewer,21,send);
    demand(Sink::starts==2&&!take(3,20,22)&&!take(2,22,23)&&take(3,23,24),
           "replay after unmute");
    host.rights.audio=false;
    tx.service(host,25,send);
    demand(Source::stops==1&&Source::pending==0&&samples.size()==4,"revoke not flushed");
    viewer.current=false;rx.service(viewer,26,send);
    demand(Sink::stops==2,"playback route loss");
    viewer.current=true;viewer.monitor=21;rx.service(viewer,27,send);
    demand(!take(3,28,29)&&Sink::pushed==3,"stale audio generation");
    host.rights.audio=true;host.monitor=21;Source::pending=1;
    tx.service(host,30,send);
    demand(take(4,31,32),"new audio generation");
    Source::broken=Sink::broken=true;
    tx.service(host,33,send);rx.service(viewer,33,send);
    tx.service(host,34,send);rx.service(viewer,34,send);
    demand(tx.failed()&&rx.failed()&&Source::starts==2&&Source::stops==2&&
           Sink::starts==3&&Sink::stops==3,"failed device retry or leak");
    tx.reset();rx.reset();
    demand(!tx.failed()&&!rx.failed(),"failed scope retained");
}
}
int main(){
    try{
        system_audio();
        Header h{Kind::Grant,10,20,30};Writer w(h);w.put_grant({true,true,false,false,false},{720,30,VideoMode::Balanced},{1280,720});
        for(size_t i=0;i<w.data.size();++i){
            Reader r{std::span(w.data).first(i)};
            demand(rejects([&]{auto msg=r.header(Lane::Session);(void)msg;Permissions p;Quality q;Dims d;r.grant(p,q,d);}),"short grant accepted");
        }
        demand(rejects([&]{Reader{w.data}.header(Lane::Input);}),"wrong lane accepted");
        {
            Writer high(h);high.put_grant({true,false,false,false,false},{1440,120,VideoMode::Quality},{2560,1440});
            Reader r120{high.data};(void)r120.header(Lane::Session);Permissions p;Quality q;Dims d;
            r120.grant(p,q,d);
            demand(p.view&&q.fps==120&&q.mode==VideoMode::Quality&&d==Dims{2560,1440},"120 fps grant");
            for(int fps:{0,24,59,61,119,121,240,255})demand(!valid(Quality{1080,fps,VideoMode::Balanced}),"invalid cadence");
        }
        {
            // Serialize the full original status layout and parse with the 0.6.7
            // range/order, including the two new in-grant negative metric codes.
            constexpr uint64_t session=10,scope=20;
            auto legacy_render_ms=[&](int32_t metric,Kind kind){
                Writer packet({kind,session,scope,2});
                packet.put(uint64_t{333});
                for(int32_t n:{12000,12000,11500,11000,240,160,370})packet.put(n);
                packet.put(metric);
                packet.put(uint64_t{31});packet.put(uint64_t{1});packet.put(int32_t{25});
                demand(packet.data.size()==header_size+8+8*4+8+8+4,"status layout changed");
                Reader rd{packet.data};
                const auto meta=rd.header(Lane::Health);
                demand(meta.kind==kind&&meta.session==session&&meta.monitor==scope,"status scope");
                demand(rd.take<uint64_t>()==333,"status timestamp");
                auto legacy_raw=[&](){
                    const auto n=rd.take<int32_t>();
                    demand(n>=-100&&n<=10000000,"legacy metric");
                    return n;
                };
                for(int32_t n:{12000,12000,11500,11000,240,160,370})demand(legacy_raw()==n,"status slot");
                const auto rm=legacy_raw();
                demand(rd.take<uint64_t>()==31&&rd.take<uint64_t>()==1&&legacy_raw()==25,"status tail");
                rd.end();return rm;
            };
            for(const auto kind:{Kind::Ping,Kind::Pong}){
                VideoRecovery host,guest;
                host.scope(session,scope);guest.scope(session,scope);
                const auto offer=legacy_render_ms(host.metric(500,true,true),kind);
                host.sent(true,offer,true);
                guest.observe(session,scope,false,true,offer);
                demand(guest.metric(370,false,true)==370,"healthy guest did not retain render ms");
                demand(guest.begin(1,true,true),"decoder did not request recovery");
                const auto decline=legacy_render_ms(guest.metric(370,false,true),kind);
                host.observe(session,scope,true,true,decline);
                demand(host.requested(),"scoped receiver downgrade request");
                guest.scope(session,scope+1);
                demand(guest.begin(1,true,true),"legacy trial");
                guest.observe(session,scope+1,false,true,legacy_render_ms(-100,kind));
                demand(guest.metric(370,false,true)==370,"legacy host received downgrade cue");
                demand(guest.expired(1+VideoRecovery::waitLimit),"legacy fallback must be bounded");
            }
        }
        InkEvent e{};e.x=std::numeric_limits<float>::quiet_NaN();e.stroke=3;
        demand(!valid(e),"invalid ink accepted");
        e.x=.7f;e.tool=InkTool::Text;e.text=L"透明なメモ ✨";
        Writer ink({Kind::Annotation,1,2,3});ink.put_ink(e);
        Reader r{ink.data};auto head=r.header(Lane::Ink);demand(r.ink(head).text==e.text,"text roundtrip");
        Image image{1,123,0,true,Bytes(chunk_size*3+59,42)};
        std::vector<Bytes> chunks;
        auto collect=[&](auto& bytes){chunks.push_back(bytes);return true;};
        slice({Kind::Slice,1,2,1},image,collect);
        Reassembly assembler;Image out;
        auto add=[&](Bytes& b,uint64_t t){Reader rd{b};auto hd=rd.header(Lane::Video);return assembler.accept(fragment(hd,rd),t,out);};
        demand(!add(chunks[1],1)&&!add(chunks[1],2)&&!add(chunks[0],3)&&!add(chunks[3],4)&&add(chunks[2],5)&&out.bytes==image.bytes,"fragment reorder");
        demand(!add(chunks[2],6),"duplicate fragment");
        image.id=3;image.idr=false;image.bytes.resize(64);chunks.clear();slice({Kind::Slice,1,2,3},image,collect);
        demand(!add(chunks[0],7)&&assembler.request,"gap without request");
        image.id=4;image.idr=true;chunks.clear();slice({Kind::Slice,1,2,4},image,collect);
        demand(add(chunks[0],8)&&!assembler.request,"recovery");
        {
            // A keyframe that takes longer than 250 ms in total but keeps arriving
            // (slow link) completes; one whose fragments stop is given up.
            Reassembly slow;Image done;
            Image key{10,1,0,true,Bytes(chunk_size*4,7)};std::vector<Bytes> parts;
            slice({Kind::Slice,1,2,10},key,[&](auto& b){parts.push_back(b);return true;});
            auto put=[&](Reassembly& a,Bytes& b,uint64_t t){Reader rd{b};auto hd=rd.header(Lane::Video);return a.accept(fragment(hd,rd),t,done);};
            bool ok=true;
            for(size_t i=0;i+1<parts.size();++i)ok=ok&&!put(slow,parts[i],1000+i*200000);   // 200 ms apart
            demand(ok&&put(slow,parts.back(),1000+(parts.size()-1)*200000)&&done.bytes==key.bytes,"slow keyframe completes");
            Reassembly stall;
            demand(!put(stall,parts[0],1000)&&!put(stall,parts[1],2000),"stall start");
            stall.expire(2000+900000);
            demand(stall.pending.size()==1,"a slow retransmission is waited for");
            stall.expire(2000+1010000);
            demand(stall.pending.empty()&&stall.seeking&&stall.request,"stalled frame expires");
            // On the ordered lane a newer frame's fragment ends an incomplete older one.
            Reassembly ordered;
            demand(!put(ordered,parts[0],1000),"older frame starts");
            Image next{11,2,0,true,Bytes(64,9)};std::vector<Bytes> one;
            slice({Kind::Slice,1,2,11},next,[&](auto& b){one.push_back(b);return true;});
            demand(put(ordered,one[0],2000)&&ordered.discarded==1&&done.id==11,"newer keyframe replaces a lost one");
        }
        std::cout<<"PASS: scoped synthetic PCM, grant/ACK, mute, revoke, route loss, device failure, framed protocol, malformed/truncated records, reorder, duplication, loss, slow keyframes and IDR recovery\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

