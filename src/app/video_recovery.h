#pragma once
#include "app/api.h"
#include <optional>

namespace sher {
// The control lane and its version are unchanged. Render ms is a signed
// hundredth: -100 means missing, nonnegative is measured, -99..-1 are legal
// "unavailable" values for older versions. Only the host advertises during a
// confirmed 120 fps grant. Only a viewer with an exhausted decoder can reply.
// This cue can never grant a permission or select a display.
class VideoRecovery final {
    uint64_t session_{},generation_{},waitStart_{};
    bool offerSent_{},offerSeen_{},requested_{};
public:
    static constexpr int32_t offer=-44,decline=-43;
    static constexpr uint64_t waitLimit=2'500'000;
    void scope(uint64_t session,uint64_t generation)noexcept{
        *this={};session_=session;generation_=generation;
    }
    static constexpr std::optional<Quality> lower(Quality q,unsigned encodedHeight)noexcept{
        if(q.fps!=120)return {};
        if(encodedHeight>1080&&(q.height==0||q.height>1080))q.height=1080;
        else q.fps=60;
        return q;
    }
    static constexpr Permissions safe_rights()noexcept{return {true,false,false,false,false};}
    bool waiting()const noexcept{return waitStart_!=0;}
    bool requested()const noexcept{return requested_;}
    bool expired(uint64_t now)const noexcept{
        return waiting()&&(now<waitStart_||now-waitStart_>=waitLimit);
    }
    bool begin(uint64_t now,bool eligible,bool decoderLimit)noexcept{
        if(!now||!session_||!generation_||!eligible||!decoderLimit||waiting())return false;
        waitStart_=now;return true;
    }
    int32_t metric(int32_t measured,bool host,bool eligible)const noexcept{
        // A negative diagnostic is never echoed as a capability by accident.
        if(eligible&&session_&&generation_){
            if(host)return offer;
            if(waiting()&&offerSeen_)return decline;
        }
        return measured<0?-100:measured;
    }
    void sent(bool host,int32_t metric,bool delivered)noexcept{
        if(host&&metric==offer&&delivered)offerSent_=true;
    }
    void observe(uint64_t session,uint64_t generation,bool host,bool eligible,int32_t metric)noexcept{
        if(!eligible||!session||!generation||session!=session_||generation!=generation_)return;
        if(host&&offerSent_&&metric==decline)requested_=true;
        if(!host&&metric==offer)offerSeen_=true;
    }
};
}
