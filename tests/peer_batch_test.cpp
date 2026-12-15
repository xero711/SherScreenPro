#include "network/peer_batch.h"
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
        all_lane_subsets();
        interleave();
        std::printf("PASS: %u peer-batch checks\n",checks);
        return 0;
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
