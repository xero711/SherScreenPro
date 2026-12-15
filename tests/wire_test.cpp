#include "protocol/wire.h"
#include "app/video_recovery.h"
#include <iostream>
#include <limits>
using namespace sher;
using namespace sher::wire;
template<class F> bool rejects(F f){try{f();}catch(...){return true;}return false;}
int main(){
    try{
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
        std::cout<<"PASS: framed protocol, malformed/truncated records, reorder, duplication, loss, slow keyframes and IDR recovery\n";
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}

