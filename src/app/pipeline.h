#pragma once
#include "diagnostics/metrics.h"
#include "app/display_lease.h"
#include "protocol/wire.h"
#include "encoder/codec.h"
#include <atomic>
#include <thread>
#include <condition_variable>
namespace sher {
struct VideoScope {
    uint64_t session{},monitor{},gate{};
    Monitor target{};
    Quality quality{};
    media::Dims size{};
    bool host{},fixture{};
    UINT start_bps{};
};
class Pipeline {
    const VideoScope scope_;
    RuntimeMetrics& metrics_;
    const std::atomic<uint64_t>& gate_;
    std::atomic<bool> error_{},need_key_{},hold_{},kick_{};
    std::atomic<bool> decoder_limit_{};
    bool gap_{};   // guarded by lock_: frames were dropped before the next one in q_
    std::atomic<uint64_t> held_{},encoded_{};
    std::atomic<UINT> rate_{};
    uint64_t frameSequence_{};
    LUID primaryLuid_{};
    bool primaryKnown_{},lastWasNative_{};
    HANDLE wakeEvent_{};
    std::mutex lock_;std::condition_variable ready_;
    std::deque<wire::Image> q_;
    std::shared_ptr<Frame> output_;
    const std::shared_ptr<DisplayLease> display_{scope_.host?nullptr:std::make_shared<DisplayLease>()};
    std::function<void()> notify_;
    std::jthread worker_;
    void wake() noexcept { if(wakeEvent_) SetEvent(wakeEvent_); }
    void encode(std::stop_token,media::Encoder::Path,bool alternate,const std::string& reason);
    void decode(std::stop_token,bool);
    bool valid(std::stop_token token)const {return !token.stop_requested()&&gate_.load()==scope_.gate;}
    void run(std::stop_token);
public:
    Pipeline(VideoScope,RuntimeMetrics&,const std::atomic<uint64_t>&,std::function<void()>);
    ~Pipeline();
    std::shared_ptr<Frame> latest();
    // gap: frames were dropped inside the pipeline right before this one (host).
    bool pop(wire::Image&,bool& gap);
    bool push(wire::Image);
    void key(){need_key_=true;wake();}
    bool key_requested(){return need_key_.exchange(false);}
    bool failed()const{return error_.load();}
    uint64_t display_interval(uint64_t now)const noexcept {
        return display_?display_->interval(now):0;
    }
    bool decoder_limit()const{return decoder_limit_.load();}
    void rate(UINT target){rate_=target;wake();}
    // Pause encoding new frames while the network queue is full (host only).
    // On release the newest screen is encoded, not a stale backlog.
    void hold(bool on){if(hold_.exchange(on)&&!on){kick_=true;wake();}}
    uint64_t take_held(){return held_.exchange(0);}

    uint64_t take_encoded(){return encoded_.exchange(0);}
};
}
