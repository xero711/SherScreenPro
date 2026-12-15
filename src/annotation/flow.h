#pragma once
#include "app/api.h"
#include <algorithm>
#include <array>

namespace sher::ink {
// Apply only to unsent adjacent UI points. Begin, End (which carries the
// final coordinates), Cancel, history edits and changes of scope are barriers.
inline bool coalescible(const InkEvent& older,const InkEvent& newer) noexcept {
    return older.op==InkOp::Point && newer.op==InkOp::Point && older.stroke &&
           older.session==newer.session && older.monitor==newer.monitor &&
           older.stroke==newer.stroke && older.author==newer.author && older.tool==newer.tool;
}

class Flow {
    // Fixed point, microsecond clock. No unbounded queues and no burst after
    // a long idle period. The two authors cannot spend one another's tokens.
    struct Budget {
        static constexpr uint64_t unit=1'000'000;
        uint64_t rate,cap,credit,last{};
        constexpr Budget(uint64_t perSecond,uint64_t burst) noexcept:
            rate(perSecond),cap(burst*unit),credit(cap){}
        bool spend(uint64_t now) noexcept {
            if(now>last) {
                const auto delta=std::min(now-last,unit);
                credit=std::min(cap,credit+delta*rate);
                last=now;
            }
            if(credit<unit)return false;
            credit-=unit;
            return true;
        }
    };
    struct Author {Budget samples{240,16},edits{160,64};};
    std::array<Author,2> authors_{};
    // Unlike pre-sequencing samples, accepted host records must not be
    // selectively skipped. Keep a hard fail-closed bound for older senders.
    Budget canonical_{1000,1000};
public:
    enum class Admission { Accept, SkipSample, Overflow };
    Admission before_order(InkOp op,uint64_t author,uint64_t now) noexcept {
        if(author!=1 && author!=2)return Admission::Overflow;
        auto& a=authors_[static_cast<size_t>(author-1)];
        if(op==InkOp::Point)
            return a.samples.spend(now)?Admission::Accept:Admission::SkipSample;
        return a.edits.spend(now)?Admission::Accept:Admission::Overflow;
    }
    bool canonical(uint64_t now) noexcept {return canonical_.spend(now);}
};
} // namespace sher::ink

