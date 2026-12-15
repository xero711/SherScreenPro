#pragma once
#include "protocol/wire.h"

namespace sher {
// One unidirectional system-output stream. Both endpoints must be in the
// approved media generation. No sound device is opened by a test session.
struct AudioScope {
    uint64_t session{},monitor{};
    bool host{},granted{},acked{},current{},muted{},fixture{};
    Permissions rights{};
    bool allowed()const noexcept {
        return session&&monitor&&granted&&acked&&current&&rights.view&&rights.audio&&
               !fixture&&(host||!muted);
    }
};

// Plain template endpoints let deterministic tests exercise this same
// authorization, sequence and teardown path without activating Windows audio.
template<class Capture=audio::Capture,class Playback=audio::Playback>
class AudioStream final {
    Capture capture_;
    Playback playback_;
    uint64_t session_{},monitor_{},seq_{},started_{};
    bool active_{},host_{},failed_{};
    void pause()noexcept{
        if(!active_)return;
        active_=false;
        if(host_)capture_.stop();else playback_.stop();
    }
    void fail()noexcept{failed_=true;pause();}
public:
    AudioStream()=default;
    AudioStream(const AudioStream&)=delete;
    AudioStream& operator=(const AudioStream&)=delete;
    ~AudioStream()noexcept{pause();}
    void reset()noexcept{
        pause();session_=monitor_=seq_=started_=0;failed_=false;
    }
    bool failed()const noexcept{return failed_;}
    template<class Send>
    void service(const AudioScope& s,uint64_t now,Send&& send){
        if(s.session!=session_||s.monitor!=monitor_||s.host!=host_){
            reset();session_=s.session;monitor_=s.monitor;host_=s.host;
        }
        if(!s.allowed()){pause();return;}
        if(failed_)return; // Don't spin retrying a missing or disconnected device.
        if(!active_){
            started_=now;
            active_=true;
            if(!(host_?capture_.start():playback_.start())){fail();return;}
        }
        if(host_?capture_.failed():playback_.failed()){fail();return;}
        if(!host_)return;
        // WASAPI commonly wakes with two 5 ms chunks. Never let a burst
        // monopolize the session loop, and never retransmit stale samples.
        audio::Chunk chunk{};
        for(unsigned i=0;i<4&&capture_.pop(chunk);++i){
            wire::Writer packet({wire::Kind::Audio,session_,monitor_,++seq_},wire::audio_packet_size);
            packet.put_sound(chunk);
            if(!send(packet.data))break;
        }
    }
    bool receive(const AudioScope& s,wire::Header h,wire::Reader& r,uint64_t arrival,uint64_t now){
        // The local arrival clock is comparable to our start/unmute and now,
        // never to a peer timestamp. Sequence remains monotonic across mute.
        if(!active_||host_||s.host||!s.allowed()||h.kind!=wire::Kind::Audio||
           s.session!=session_||s.monitor!=monitor_||h.session!=session_||h.monitor!=monitor_||
           h.seq<=seq_||arrival<started_||arrival>now||now-arrival>40'000)return false;
        if(playback_.failed()){fail();return false;}
        const auto chunk=r.sound();
        seq_=h.seq;
        return playback_.push(chunk);
    }
};
}
