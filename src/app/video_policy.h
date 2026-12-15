#pragma once
#include "app/api.h"
#include <algorithm>

namespace sher {
// H.264 payload budgets, in bits per second (not a promised network rate).
// Select the initial rate before the encoder thread starts: lowering a large
// first IDR after it has entered SCTP cannot undo the queueing delay.
struct VideoPolicy {
    unsigned start_bps, max_bps;
};

namespace video_detail {
struct Profile {
    double legacy_bpp, direct_bpp;
    unsigned floor, legacy_cap, cap60, cap120;
    unsigned wan_start, relay_start;
    unsigned legacy_ms, window60_ms, window120_ms;
};

constexpr Profile profile(VideoMode mode) noexcept {
    switch(mode){
    case VideoMode::LowLatency:
        return {.045, .060,   600'000,  8'000'000, 12'000'000, 20'000'000,
                6'000'000, 4'000'000, 80, 60, 35};
    case VideoMode::Balanced:
        return {.060, .085,   800'000, 12'000'000, 16'000'000, 28'000'000,
                8'000'000, 5'000'000, 120, 90, 60};
    case VideoMode::Quality:
        return {.105, .130, 1'000'000, 20'000'000, 24'000'000, 40'000'000,
                10'000'000, 6'000'000, 250, 150, 95};
    case VideoMode::LowBandwidth:
    default:
        return {.025, .025,   400'000,  4'000'000,  4'000'000,  4'000'000,
                4'000'000, 3'000'000, 200, 200, 100};
    }
}
}

// Use the actual encoded raster (including rotation/scaling), not the user's
// requested height. 15/30 retain the previous per-pixel targets. A relay never
// receives a higher target than the old <=60 fps profile for those dimensions.
[[nodiscard]] constexpr VideoPolicy video_policy(unsigned w,unsigned h,Quality q,
                                                 bool wan=false,bool relayed=false) noexcept {
    const auto p=video_detail::profile(q.mode);
    const auto rate=[&](int fps,double bpp,unsigned cap){
        return static_cast<unsigned>(std::clamp(double(w)*h*fps*bpp,double(p.floor),double(cap)));
    };
    const auto legacy=rate(std::min(q.fps,60),p.legacy_bpp,p.legacy_cap);
    if(relayed)return {std::min(legacy,p.relay_start),legacy};
    const auto target=q.fps<=30?legacy:rate(q.fps,p.direct_bpp,q.fps==120?p.cap120:p.cap60);
    // Public paths first use a conservative 60 fps budget. On LAN, even a
    // 120 fps request begins no higher than the mode's 60 fps ceiling. Only
    // sustained demand with actual delivery feedback can unlock the headroom.
    const auto start=wan?std::min(p.wan_start,legacy):p.cap60;
    return {std::min(start,target),target};
}

// Rate control burst window, not a playout delay. Limit keyframe bursts even
// as the sustained rate rises. The encoder enforces at least one frame of VBV.
[[nodiscard]] constexpr unsigned video_vbv_ms(Quality q) noexcept {
    const auto p=video_detail::profile(q.mode);
    return q.fps==120?p.window120_ms:q.fps==60?p.window60_ms:p.legacy_ms;
}
}
