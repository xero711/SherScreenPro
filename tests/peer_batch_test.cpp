#include "network/peer_batch.h"
#include "app/input_lease.h"
#include <array>
#include <cstdio>

using namespace sher;
using namespace sher::net;

namespace {
unsigned checks{};
void require(bool ok,int line){
    ++checks;
    if(!ok)throw std::runtime_error("peer-batch check failed at line "+std::to_string(line));
}
#define CHECK(x) require((x), __LINE__)
constexpr std::array expected_priority{Lane::Session,Lane::Input,Lane::Position,Lane::Health,Lane::Ink,Lane::Audio,Lane::Video};
constexpr auto index(Lane lane){return static_cast<size_t>(lane);}

struct Fixture {
    detail::Inbox inbox;
    size_t bytes{};
    std::vector<Message> out;
    std::array<unsigned,lanes> produced{},consumed{};
    explicit Fixture(size_t capacity=128){out.reserve(capacity);}
    void add(Lane lane,unsigned count,size_t payload=3){
        auto& seq=produced[index(lane)];
        auto& q=inbox[index(lane)];
        while(count--){
            bytes+=payload;
            q.push_back({lane,++seq,std::vector<uint8_t>(payload,uint8_t(seq))});
        }
    }
    void take(size_t budget,DrainPolicy policy){
        out.clear();
        const auto capacity=out.capacity();
        auto* const buffer=out.data();
        const auto before=bytes;
        detail::take_batch(inbox,bytes,out,budget,policy);
        CHECK(out.size()<=budget&&out.capacity()==capacity&&out.data()==buffer);
        auto it=expected_priority.begin();
        size_t popped{};
        for(const auto& m:out){
            const auto lane=index(m.lane);
            it=std::find(it,expected_priority.end(),m.lane);
            CHECK(it!=expected_priority.end());
            CHECK(m.arrived==++consumed[lane]&&m.data.front()==uint8_t(m.arrived));
            popped+=m.data.size();
        }
        CHECK(bytes+popped==before);
        size_t remaining{};
        for(const auto& q:inbox)for(const auto& m:q)remaining+=m.data.size();
        CHECK(bytes==remaining);
    }
};

void all_lane_subsets(){
    for(const auto policy:{DrainPolicy::Priority,DrainPolicy::Fair}){
        for(unsigned mask=0;mask<(1u<<lanes);++mask){
            for(unsigned limit=0;limit<=24;++limit){
                Fixture f;
                unsigned active{};
                for(size_t i=0;i<lanes;++i)if(mask&(1u<<i)){
                    f.add(static_cast<Lane>(i),i==index(Lane::Position)?1u:16u,i+1);
                    ++active;
                }
                f.take(limit,policy);
                const auto total=active*16u-(mask&(1u<<index(Lane::Position))?15u:0u);
                CHECK(f.out.size()==std::min(limit,total));
                if(policy==DrainPolicy::Fair&&limit>=active){
                    for(size_t i=0;i<lanes;++i)
                        CHECK(!(mask&(1u<<i))||f.consumed[i]>=1);
                }else{
                    unsigned slots=limit;
                    for(const auto lane:expected_priority){
                        const auto i=index(lane);
                        const auto n=std::min(slots,f.produced[i]);
                        CHECK(f.consumed[i]==n);
                        slots-=n;
                    }
                }
            }
        }
    }
}
void position_backpressure(){
    CHECK(!detail::position_writable(SIZE_MAX,66));
    CHECK(!detail::position_writable(0,0));
    CHECK(!detail::position_writable(0,257));
    for(size_t n=1;n<=256;++n){
        CHECK(detail::position_writable(0,n));
        CHECK(!detail::position_writable(1,n));
        CHECK(!detail::position_writable(16*1024,n));
    }
    // Model a blocked outgoing queue for one second at 250 Hz with
    // 66-byte wire messages. Count admissions, not end-to-end latency.
    size_t old_bytes{},new_bytes{};
    unsigned old_count{},new_count{},latest{};
    LatestMotion<unsigned> q;
    auto send=[&](unsigned sample,uint64_t){
        if(!detail::position_writable(new_bytes,66))return MotionResult::Busy;
        new_bytes+=66;++new_count;latest=sample;return MotionResult::Sent;
    };
    for(unsigned i=0;i<250;++i){
        if(old_bytes<=16*1024){old_bytes+=66;++old_count;}
        const auto time=1'000'000+i*4000ULL;
        q.offer(i,time);q.flush(time,false,send);
        CHECK(new_count==1 && new_bytes==66);
    }
    CHECK(old_count==249 && new_count==1 && q.pending());
    new_bytes=0;q.flush(2'000'000,false,send);
    CHECK(!q.pending() && latest==249 && new_count==2);
    std::printf("Modeled 1s backlog: old=%u messages (16 KiB gate), new=%u and one replaceable point; latest=%u after drain\n",
                old_count,new_count-1,latest);
}
void interleave(){
    Fixture f(12);
    f.add(Lane::Video,96,16u*1024);
    f.take(96,DrainPolicy::Fair); // bounded by existing capacity even if caller passes a larger limit
    CHECK(f.out.size()==12&&f.out.back().lane==Lane::Video);
    f.add(Lane::Health,1);
    f.add(Lane::Session,1);
    f.add(Lane::Input,2);
    f.add(Lane::Position,1);
    f.take(12,DrainPolicy::Fair);
    CHECK(f.out.size()==12&&f.out[0].lane==Lane::Session);
    CHECK(f.out[1].lane==Lane::Input&&f.out[2].lane==Lane::Input);
    CHECK(f.out[3].lane==Lane::Position&&f.out[4].lane==Lane::Health);
    CHECK(f.out[5].lane==Lane::Video&&f.out[5].arrived==13);
    while(f.bytes)f.take(12,DrainPolicy::Fair);
    CHECK(f.produced==f.consumed);
    f.take(12,DrainPolicy::Priority);
    CHECK(f.out.empty());
}
}

int main(){
    try{
        position_backpressure();
        all_lane_subsets();
        interleave();
        std::printf("PASS: %u peer-batch checks\n",checks);
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
