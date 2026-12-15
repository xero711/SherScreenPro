#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <utility>

namespace sher {
// All times are local monotonic microseconds. An input echo is evidence only
// if its challenge was sent by this host for the current monitor/grant. An
// inbound peer timestamp, video traffic, or a recovered tunnel cannot renew it.
class InputLease final {
    std::array<uint64_t,16> issued_{};
    unsigned cursor_{};
    uint64_t proof_{};
public:
    static constexpr uint64_t max_echo_age=1'200'000;
    static constexpr uint64_t max_event_age=125'000;
    static bool current(uint64_t stamp,uint64_t now,uint64_t max_age)noexcept{
        return stamp&&stamp<=now&&now-stamp<=max_age;
    }
    void reset()noexcept{issued_={};cursor_=0;proof_=0;}
    void issued(uint64_t stamp)noexcept{
        if(stamp){issued_[cursor_]=stamp;cursor_=(cursor_+1)%static_cast<unsigned>(issued_.size());}
    }
    bool known(uint64_t stamp,uint64_t now)const noexcept{
        return current(stamp,now,max_echo_age)&&std::find(issued_.begin(),issued_.end(),stamp)!=issued_.end();
    }
    void observed(uint64_t stamp,uint64_t arrived,uint64_t now)noexcept{
        if(known(stamp,now)&&arrived>=stamp&&current(arrived,now,max_event_age))proof_=std::max(proof_,arrived);
    }
    bool fresh(uint64_t now)const noexcept{return current(proof_,now,max_echo_age);}
    uint64_t last()const noexcept{return proof_;}
    bool allows(uint64_t stamp,uint64_t arrived,uint64_t now,bool route_ok)const noexcept{
        return route_ok&&fresh(now)&&known(stamp,now)&&arrived>=stamp&&current(arrived,now,max_event_age);
    }
};

// One replaceable sample before the unreliable Position channel. Retries use
// the original local arrival stamp, not the time of the latest send attempt.
// A reliable input action must never be delayed by or crossed by a retry.
enum class MotionResult { Sent, Busy, Drop };
template<class Event> class LatestMotion final {
    struct Sample { Event event; uint64_t arrival; };
    std::optional<Sample> sample_;
    uint64_t sent_{},busy_{};
public:
    static constexpr uint64_t max_age_us=32'000, period_us=4'000, retry_us=1'000;
    static bool fresh(uint64_t arrival,uint64_t now) noexcept {
        return InputLease::current(arrival,now,max_age_us);
    }
    bool pending()const noexcept{return sample_.has_value();}
    void clear()noexcept{sample_.reset();busy_=0;}
    void reset()noexcept{clear();sent_=0;}
    void offer(const Event& event,uint64_t arrival){
        sample_=Sample{event,arrival};
    }
    template<class Send> void flush(uint64_t now,bool barrier,Send&& send){
        if(!sample_)return;
        if(!fresh(sample_->arrival,now)){clear();return;}
        if(!barrier&&((sent_&&now-sent_<period_us)||(busy_&&now-busy_<retry_us)))return;
        // Validation may clear the slot on a display transition. Do not keep
        // a reference to its storage across that callback.
        auto item=std::move(*sample_);
        clear();
        const auto result=send(item.event,item.arrival);
        if(result==MotionResult::Sent)sent_=now;
        else if(result==MotionResult::Busy&&!barrier){
            sample_=std::move(item);
            busy_=now;
        }
    }
};
}
