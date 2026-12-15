#include "app/internal.h"
#include "annotation/flow.h"
#include "app/input_lease.h"
#include "app/audio_stream.h"
#include "app/latency.h"
#include "app/video_policy.h"
#include "app/video_recovery.h"
#include "app/priority.h"
#include <array>
#include <cmath>
#include "diagnostics/gpu.h"
namespace sher {
using namespace std::chrono_literals;
using net::Lane;
using wire::Header;
using wire::Kind;
using wire::Reader;
using wire::Writer;
namespace {
// The rate control needs ms precision; millis() (GetTickCount64) moves in ~16 ms steps.
uint64_t fine_ms(){return micros()/1000;}
}
using media::Dims;
namespace {
bool control(const Permissions& p){return p.mouse||p.keyboard;}
struct Bucket {
    double rate,credit;
    uint64_t last{};
    explicit Bucket(double r):rate(r),credit(r){}
    bool spend(){
        auto t=micros();credit=std::min(rate,credit+double(t-last)*rate/1e6);last=t;
        if(credit<1)return false;credit-=1;return true;
    }
};
}
struct Engine::Impl::Link {
    Impl& app;
    std::shared_ptr<net::Peer> transport;
    std::stop_token stop;
    const bool host;
    std::shared_ptr<RuntimeMetrics> stats=std::make_shared<RuntimeMetrics>();
    uint64_t session{},monitor{},epoch{},sender{},author{},lastCommand{},lastInk{},lastAction{},lastMove{},lastHealth{},lastPingStamp{},lastPongStamp{};
    uint64_t sentInk{},sentInput{},sentControl{},sentHealth{},barrier{},frameNo{};
    uint64_t lastSeen{},lastPing{},lastKey{},lastDropKey{},lastAdapt{},lastAck{},deadline{},lastFrame{},frameBase{},lastFrameTime{};
    uint64_t videoTotal{},videoLost{},remoteReceived{},remoteLoss{},remoteAcks{},remoteDrops{};
    uint64_t seenSamples{},echoedInput{},lastVideoTraffic{},grantAckedAt{};
    InputLease inputLease;
    DisplayInterlock displayInterlock;
    uint64_t lastSourceImage{};
    bool check_display(uint64_t queued);
    UINT bitrate{},maxRate{};
    LatencyControl latency;
    VideoRecovery recovery;
    bool can_recover_video()const{
        return granted&&acked&&quality.fps==120&&current()&&!routeLost&&!transport->video_relay();
    }
    // Video bytes handed to the transport, and that count at each recent ping
    // (by its stamp), so a Pong also says how much went out meanwhile.
    uint64_t videoBytes{},windowBytes{},routeLost{};
    bool skipToKey{}, feedbackBaselinePending{};
    std::array<std::pair<uint64_t,uint64_t>,64> pingMarks{};
    size_t pingMark{};
    bool running{},granted{},acked{},done{},peer120{};
    std::optional<Command> pending120;
    uint64_t pending120Until{};
    Monitor target{};
    Permissions rights{};Quality quality{};Dims dims{};
    wire::Reassembly assemble;
    AudioStream<> sound;
    bool soundFailurePublished{};
    Bucket soundRate{260};
    std::unique_ptr<Pipeline> media;
    std::unique_ptr<GpuSampler> gpu;
    InputGuard guard; // released before waiting on video teardown
    Bucket events{1600},clipboardRate{4},grants{8},heartbeats{120};
    ink::Flow inkFlow;
    Link(Impl& owner,std::shared_ptr<net::Peer> peer,std::stop_token token,bool isHost)
        :app(owner),transport(std::move(peer)),stop(token),host(isHost) {
        session=host?security::session_id():0;epoch=app.gate.load();author=host?1:2;sender=host?2:1;
        lastSeen=micros();deadline=millis()+90000;
        stats->values.route=transport->route();
    }
    ~Link(){guard.revoke();sound.reset();media.reset();}
    bool live()const{return !stop.stop_requested()&&!done&&!transport->failed();}
    bool current()const{return live()&&app.gate.load()==epoch;}
    bool matches(const Header& h)const{return h.session==session&&h.monitor==monitor&&h.session&&h.monitor;}
    // A positive result is reused for 50 ms (it is asked per loop, per frame and
    // per input event); a failure is never cached.
    mutable uint64_t healthyUntil{};
    bool healthy()const{
        if(app.fixture)return true;
        const auto t=micros();
        if(healthyUntil&&t<healthyUntil)return true;
        const bool ok=app.hud_alive()&&media::matches(target)&&(!rights.ink||app.overlay_safe());
        healthyUntil=ok?t+50000:0;
        return ok;
    }
    // True when sent. Pointer moves and health pings may be lost by design: a
    // full queue there is not a broken session (returns false instead).
    bool emit(const Writer& w,Lane lane){
        if(transport->send(lane,w.data))return true;
        if((lane==Lane::Position||lane==Lane::Health)&&!transport->failed())return false;
        throw std::runtime_error("channel unavailable");
    }
    Writer control_packet(Kind k){return Writer({k,session,monitor,++sentControl});}
    // How long a route that cannot be confirmed is tolerated (Wi-Fi roaming and
    // ICE consent checks take longer over the internet).
    uint64_t routeGrace()const{return transport->is_wan()?8000000ull:3000000ull;}
    void execute();
    void publish(State state,bool reset=true,bool decoderFallback=false);
    void grant(const Monitor&,Permissions,Quality,uint64_t,bool explicitInput,bool decoderFallback=false);
    void stop_input();
    void apply_rate();
    void flush_motion(bool force);
    bool send_now(const InputEvent& e);
    LatestMotion<InputEvent> motionOut;
    struct WaitingMotion { InputEvent event; uint64_t seq, barrier, echo, arrival; };
    std::optional<WaitingMotion> waitingMotion;
    std::vector<net::Message> inputBatch;
    void dispatch(Command& c);
    void receive(net::Message& m);
    void annotation(InkEvent e,uint64_t who);
    void send_input(const InputEvent& e,uint64_t arrival);
    void receive_input(Reader& r,Header h,uint64_t arrival);
    bool status(Kind kind,uint64_t stamp);
    void health(Reader& r,Header h,uint64_t arrival);
    void check_deadline()const{if(millis()>=deadline)throw std::runtime_error(granted?"session time limit":"approval expired");}
    void service_media();
    AudioScope sound_scope()const noexcept{
        return {session,monitor,host,granted,acked,
                current()&&media&&!routeLost&&!recovery.waiting()&&!recovery.requested(),
                app.audioMuted.load(),app.fixture,rights};
    }
    void service_audio(){
        if(!granted||!acked||!rights.audio)return;
        auto scope=sound_scope();
        if(scope.allowed()&&!transport->valid_active_route())scope.current=false;
        sound.service(scope,micros(),[&](const wire::Bytes& packet){
            // A concurrent revocation invalidates this epoch before the
            // session thread can next drain its command queue.
            return current()&&!routeLost&&host&&rights.audio&&granted&&acked&&
                   transport->send(Lane::Audio,packet);
        });
        if(sound.failed()&&!soundFailurePublished){
            std::lock_guard g(app.lock);
            if(current()&&app.state.session==session&&app.state.monitor==monitor){
                app.state.audio_failed=true;
                soundFailurePublished=true;
            }
        }
    }
    void adapt();
    void start_media(){
        if(media||!current()||!acked||!granted)return;
        check_deadline();demand(transport->valid_active_route(),"ICE direct route lost");
        const auto policy=video_policy(dims.w,dims.h,quality,transport->video_wan(),transport->video_relay());
        bitrate=policy.start_bps;maxRate=policy.max_bps;
        latency.reset(bitrate,maxRate,quality.fps);
        windowBytes=videoBytes;
        remoteAcks=remoteReceived;remoteDrops=remoteLoss;
        if(host)transport->set_low_threshold(Lane::Video,latency.resume_bytes());
        VideoScope v{session,monitor,epoch,target,quality,dims,host,app.fixture,bitrate};
        media=std::make_unique<Pipeline>(v,*stats,app.gate,[p=transport]{p->notify();});
        if(!gpu)gpu=std::make_unique<GpuSampler>(*stats);
    }
};
void Engine::Impl::Link::publish(State state,bool reset,bool decoderFallback){
    std::lock_guard g(app.lock);
    if(!live())return;
    auto& s=app.state;
    if(reset){s.frame.reset();app.ink.clear();app.clips.clear();}
    s.state=state;s.phase=ConnectPhase::None;s.author=author;s.session=session;s.monitor=monitor;s.host=host;
    s.supports_120=peer120&&!transport->video_relay();
    s.decoder_fallback=decoderFallback;
    s.audio_failed=soundFailurePublished=false;
    s.audio_muted=!host&&rights.audio&&app.audioMuted.load();
    s.permissions=rights;s.quality=quality;s.selected_id=target.id;s.video_width=dims.w;s.video_height=dims.h;
    s.message.clear();app.metrics=stats;app.expires=deadline;
}
void Engine::Impl::Link::grant(const Monitor& selected,Permissions requested,Quality q,uint64_t gen,bool explicitInput,bool decoderFallback){
    demand(host&&requested.view&&wire::valid(q),"invalid grant");
    check_deadline();
    healthyUntil=0;skipToKey=false;lastSourceImage=0;
    if(transport->valid_active_route())routeLost=0;
    else{
        // Same 3 s grace as the session loop (a short Wi-Fi hiccup is not a lost route).
        const auto now=micros();
        if(!routeLost)routeLost=now;
        demand(now<routeLost||now-routeLost<routeGrace(),"ICE direct route lost");
    }
    guard.revoke();
    sound.reset();
    media.reset();
    target=selected;
    if(!live()||gen!=app.gate.load())return;
    demand(app.hud_alive()&&(app.fixture||media::matches(target)),"HUD unavailable");
    if(!app.overlay_safe())requested.ink=false;
    {
        std::unique_lock lockPreview(app.lock);
        app.previewId=0;++app.previewGen;app.wake_preview();app.wake.notify_all();
        demand(app.wake.wait_for(lockPreview,2500ms,[&]{return !app.previewRunning||stop.stop_requested();}),"preview shutdown");
    }
    if(!live()||gen!=app.gate.load())return;
    check_deadline();
    if(explicitInput||!granted)demand(transport->valid_active_route(),"ICE direct route lost");
    epoch=gen;monitor=security::session_id();
    if(control(requested)&&(!explicitInput||app.fixture||
        !guard.grant(target.bounds,requested,app.hud,app.hotkey,session,monitor,app.gate,epoch)))requested.mouse=requested.keyboard=false;
    // Missing advertisement (older receiver or lost preflight) and relayed
    // routes stay at 60. Never send a Grant the earlier peer will reject.
    if(q.fps==120&&(!peer120||transport->video_relay()))q.fps=60;
    rights=requested;quality=q;
    dims=media::scale_to({UINT(target.bounds.right-target.bounds.left),UINT(target.bounds.bottom-target.bounds.top)},q.height);
    if(!granted)deadline=millis()+60*60*1000;
    // Remote frame counters are connection-wide. The first new-grant
    // report can include final, previously unreported old-grant frames.
    feedbackBaselinePending=granted;
    granted=true;acked=false;
    recovery.scope(session,monitor);
    inputLease.reset();pingMarks={};grantAckedAt=0;lastAck=millis();
    waitingMotion.reset();motionOut.reset();
    lastMove=lastAction=lastInk=sentInk=sentInput=barrier=frameNo=0;
    lastPingStamp=0;lastDropKey=0;
    publish(State::Sharing,true,decoderFallback);
    auto msg=control_packet(Kind::Grant);msg.put_grant(rights,quality,dims);
    if(current())emit(msg,Lane::Session);
}
void Engine::Impl::Link::stop_input(){
    auto safe=rights;safe.mouse=safe.keyboard=false;
    auto expected=epoch;
    if(app.gate.compare_exchange_strong(expected,epoch+1))grant(target,safe,quality,epoch+1,false);
    else guard.revoke();
}
void Engine::Impl::Link::annotation(InkEvent e,uint64_t who){
    if(!granted||!rights.ink||!current()||e.session!=session||e.monitor!=monitor)return;
    if(who!=1&&e.op==InkOp::ClearAll)return;
    // Sample before assigning the authoritative order, never after echo.
    // Per-author edit budgets are independent from pointer sample bursts.
    const auto admission=inkFlow.before_order(e.op,who,micros());
    if(admission==ink::Flow::Admission::SkipSample)return;
    demand(admission==ink::Flow::Admission::Accept,"annotation edit backpressure");
    e.author=who;
    e.order=++sentInk;
    Writer w({Kind::Annotation,session,monitor,e.order});w.put_ink(e);
    emit(w,Lane::Ink);
    // Only records echoed by this host may enter the shared Board.
    if(host)app.publish_ink(std::move(e));
}
bool Engine::Impl::Link::check_display(uint64_t queued){
    if(host||!granted||!control(rights)||!current())return false;
    const auto active=media&&!routeLost?media->display_interval(micros()):0;
    if(displayInterlock.observe(active)){
        motionOut.clear();
        // Runs on the transport thread even when UI Present or message
        // dispatch is wedged. A release never requires fresh video.
        // During route loss the recovery path sends this instead.
        if(!routeLost) {
            InputEvent release{};release.op=InputOp::Release;
            release.session=session;release.monitor=monitor;
            send_now(release);
        }
    }
    return displayInterlock.allows(queued);
}
void Engine::Impl::Link::send_input(const InputEvent& e,uint64_t arrival){
    if(host||!granted||!control(rights)||routeLost||!current()||e.session!=session||e.monitor!=monitor)return;
    if(e.op!=InputOp::Release && !check_display(arrival))return;
    if(e.op==InputOp::Move){
        if(!rights.mouse)return;
        // A 1000 Hz mouse would send 1000 tiny messages per second (each one a
        // WebSocket frame on the relay): send at most one move per 4 ms (250 Hz,
        // still faster than the video cadence), always the newest position.
        motionOut.offer(e,arrival);
        flush_motion(false);
        return;
    }
    const bool pointer=e.op!=InputOp::KeyDown&&e.op!=InputOp::KeyUp&&e.op!=InputOp::Text&&e.op!=InputOp::Release;
    if(pointer)motionOut.clear();   // a click or wheel carries its own position; never move back after it
    else if(e.op==InputOp::Release)motionOut.clear();
    else {
        flush_motion(true);            // keys: the pointer should be where the user left it
        if(!check_display(arrival))return;  // the flush itself can observe a pause
    }
    send_now(e);
}
void Engine::Impl::Link::flush_motion(bool force){
    motionOut.flush(micros(),force,[&](const InputEvent& point,uint64_t arrival){
        if(routeLost||!check_display(arrival)||host||!granted||!rights.mouse||
           !current()||point.session!=session||point.monitor!=monitor)return MotionResult::Drop;
        return send_now(point)?MotionResult::Sent:MotionResult::Busy;
    });
}
bool Engine::Impl::Link::send_now(const InputEvent& e){
    const auto kind=e.op==InputOp::Move?Kind::Motion:Kind::Action;
    const auto seq=sentInput+1;
    Writer w({kind,session,monitor,seq});w.put_input(e,lastPingStamp,barrier);
    if(!emit(w,wire::lane(kind)))return false;
    sentInput=seq;
    if(kind==Kind::Action)barrier=seq;
    return true;
}
void Engine::Impl::Link::receive_input(Reader& r,Header h,uint64_t arrival){
    if(!host||!control(rights)||!current()){guard.release();return;}
    uint64_t echo{},priorAction{};
    auto e=r.input(h,echo,priorAction);
    const bool motion=h.kind==Kind::Motion;
    auto permitted=[&](uint64_t stamp,uint64_t time){
        return acked&&inputLease.allows(stamp,time,micros(),!routeLost)&&current()&&healthy()&&guard.active()&&
               (e.op==InputOp::Release||DisplayLease::recent(lastSourceImage,micros()));
    };
    if(motion){
        if(!rights.mouse||!LatestMotion<InputEvent>::fresh(arrival,micros())||h.seq<=lastMove||h.seq<=lastAction||priorAction<lastAction||priorAction>=h.seq||
           !events.spend()||!permitted(echo,arrival))return;
        if(priorAction>lastAction){
            // Unordered positions can overtake their preceding reliable click
            // or key. Hold just the newest one, never apply before that action.
            if(!waitingMotion||h.seq>waitingMotion->seq)waitingMotion=WaitingMotion{std::move(e),h.seq,priorAction,echo,arrival};
            return;
        }
        lastMove=h.seq;
        if(waitingMotion&&waitingMotion->seq<=lastMove)waitingMotion.reset();
        (void)guard.deliver(e);
        return;
    }
    if(h.seq<=lastAction){waitingMotion.reset();guard.release();return;}
    // Record reliable ordering even when the action itself is refused, so a
    // transient local pause never permanently desynchronizes the sequence.
    const bool chained=priorAction==lastAction;
    lastAction=h.seq;
    if(!chained||!events.spend()||!permitted(echo,arrival)){
        waitingMotion.reset();guard.release();return;
    }
    const bool delivered=guard.deliver(e);
    if(!delivered||e.op==InputOp::Release){waitingMotion.reset();return;}
    if(waitingMotion&&waitingMotion->barrier<=lastAction){
        const auto next=std::exchange(waitingMotion,{});
        if(next->barrier==lastAction&&next->seq>lastAction&&next->seq>lastMove&&
           LatestMotion<InputEvent>::fresh(next->arrival,micros())&&permitted(next->echo,next->arrival)){
            lastMove=next->seq;
            (void)guard.deliver(next->event);
        }
    }
}
void Engine::Impl::Link::dispatch(Command& c){
    if(!live()||c.session!=session)return;
    if(auto permission=std::get_if<Grant>(&c.data)){
        if(host&&!granted&&c.gate==app.gate.load()){
            if(permission->q.fps==120&&!peer120&&!transport->video_relay()){
                // An immediate approval can beat the first lossy status. Hold
                // only this explicit grant for at most 400ms; the link stays
                // responsive and no capture starts during the wait.
                epoch=c.gate;pending120=std::move(c);pending120Until=micros()+400000;
            }else{
                pending120.reset();
                grant(app.find(permission->id),permission->p,permission->q,c.gate,true);
            }
        }
        return;
    }
    if(!granted)return;
    if(auto requested=std::get_if<Permissions>(&c.data)){
        if(host&&c.gate==app.gate.load()&&c.monitor==monitor)grant(target,*requested,quality,c.gate,true);
        return;
    }
    if(auto sw=std::get_if<Switch>(&c.data)){
        if(host&&c.gate==app.gate.load()&&c.monitor==monitor)grant(app.find(sw->id),{true,rights.ink,false,false,false,false},quality,c.gate,false);
        return;
    }
    if(c.monitor!=monitor||!current())return;
    if(auto q=std::get_if<Quality>(&c.data)){
        if(host&&wire::valid(*q)){
            auto expected=epoch;
            if(app.gate.compare_exchange_strong(expected,epoch+1))grant(target,{true,rights.ink,false,false,rights.clipboard,rights.audio},*q,epoch+1,false);
        }
    }else if(auto draw=std::get_if<InkEvent>(&c.data)){
        annotation(std::move(*draw),author);
    }else if(auto input=std::get_if<InputEvent>(&c.data)){
        if(micros()-c.arrival>InputLease::max_event_age){
            if(input->op!=InputOp::Move){InputEvent release{};release.op=InputOp::Release;release.session=session;release.monitor=monitor;send_input(release,micros());}
        }
        else send_input(*input,c.arrival);
    }else if(auto clipboard=std::get_if<Clipboard>(&c.data);clipboard&&rights.clipboard){
        auto msg=control_packet(Kind::Clipboard);msg.put_text(clipboard->text,8192);emit(msg,Lane::Session);
    }
}
bool Engine::Impl::Link::status(Kind k,uint64_t stamp){
    Writer w({k,session,monitor,++sentHealth});w.put(stamp);
    const bool eligible=can_recover_video();
    int32_t renderMetric{};
    {
        std::lock_guard g(stats->lock);
        auto& v=stats->values;
        auto value=[](double n){return int32_t(std::isfinite(n)?std::clamp(n*100.,-100.,10000000.):(-100.));};
        w.put(value(v.capture_fps));w.put(value(v.encode_fps));w.put(value(v.receive_fps));
        w.put(!granted?wire::status_fps120:value(v.render_fps));
        w.put(value(v.capture_ms));w.put(value(v.encode_ms));w.put(value(v.decode_ms));
        renderMetric=recovery.metric(value(v.render_ms),host,eligible);w.put(renderMetric);
        w.put(videoTotal);w.put(videoLost);w.put(value(v.jitter_ms));
    }
    const bool delivered=emit(w,Lane::Health);
    recovery.sent(host,renderMetric,delivered);
    return delivered;
}
void Engine::Impl::Link::health(Reader& r,Header h,uint64_t arrival){
    if(!heartbeats.spend())return;
    auto stamp=r.take<uint64_t>();const auto t=micros();
    auto raw=[&](){auto n=r.take<int32_t>();demand(n>=-100&&n<=10000000,"invalid metric");return n;};
    auto read=[&](){return double(raw())/100.;};
    auto cf=read(),ef=read(),rf=read();const auto renderFps=raw();
    auto df=double(renderFps)/100.,cm=read(),em=read(),dm=read();
    const auto renderMetric=raw();
    const auto rm=renderMetric<0?-1.:double(renderMetric)/100.;
    auto frames=r.take<uint64_t>(),loss=r.take<uint64_t>();auto jitter=read();r.end();
    // Health is unordered: a late Pong (the very sample that shows a queue) may
    // arrive after a newer Ping. Judge Pongs by their own echoed stamp, not by
    // the shared sequence number.
    if(!stamp||!InputLease::current(arrival,t,1'200'000))return;
    const bool newer=h.seq>lastHealth;
    if(h.kind==Kind::Pong){
        const auto mark=std::find_if(pingMarks.begin(),pingMarks.end(),[&](const auto& item){return item.first==stamp;});
        if(mark==pingMarks.end()||stamp<=lastPongStamp||stamp>arrival||arrival-stamp>=5000000)return;
        lastPongStamp=stamp;lastSeen=std::max(lastSeen,arrival);
        if(host&&granted&&acked&&!routeLost){
            const auto since=std::max(grantAckedAt,inputLease.last());
            // Do not let the first late Pong after a prolonged suspension
            // renew a prior authorization before the revocation tick.
            if(since&&t-since<(transport->is_wan()?5'000'000ull:3'000'000ull))inputLease.observed(stamp,arrival,t);
        }
        {std::lock_guard g(stats->lock);RuntimeMetrics::ema(stats->values.rtt_ms,double(arrival-stamp)/1000.);}
        ++seenSamples;
        if(host){
            const auto now=fine_ms(),age=(arrival-stamp)/1000;
            if(now>=age)latency.rtt(double(arrival-stamp)/1000.,now,now-age,mark->second);
            else latency.rtt(double(arrival-stamp)/1000.,now);
        }
    }
    // Answer every Ping, also one that a newer Pong overtook on this unordered
    // lane (otherwise the peer misses that RTT sample); the input echo stamp
    // only ever moves forward.
    if(h.kind==Kind::Ping){
        if(stamp<=lastPingStamp)return;
        lastPingStamp=stamp;
        lastSeen=std::max(lastSeen,arrival);
        status(Kind::Pong,stamp);
    }
    if(!newer)return;
    if(!granted&&!h.monitor&&renderFps==wire::status_fps120&&!peer120){
        peer120=true;
        const bool can120=!transport->video_relay();
        std::lock_guard l(app.lock);
        if(current())app.state.supports_120=can120;
    }
    recovery.observe(h.session,h.monitor,host,can_recover_video(),renderMetric);
    if(host&&recovery.requested()){
        // Never act on a later command from the retiring grant, including
        // an action already buffered by the opposite lane.
        inputLease.reset();waitingMotion.reset();guard.revoke();
    }
    lastHealth=h.seq;
    std::lock_guard g(stats->lock);auto& v=stats->values;
    if(host){
        if(frames<=10000000&&loss<=10000000){
            remoteReceived=frames;remoteLoss=loss;
            if(feedbackBaselinePending){
                remoteAcks=frames;remoteDrops=loss;
                feedbackBaselinePending=false;
            }
        }
        v.receive_fps=rf;v.render_fps=df;v.decode_ms=dm;v.render_ms=rm;v.jitter_ms=jitter;
        if(remoteReceived+remoteLoss)v.loss_percent=100.*double(remoteLoss)/double(remoteReceived+remoteLoss);
    }else {
        v.capture_fps=cf;v.encode_fps=ef;v.capture_ms=cm;v.encode_ms=em;
    }
    if(v.rtt_ms>=0&&v.encode_ms>=0&&v.decode_ms>=0) v.estimated_ms=v.encode_ms+.5*v.rtt_ms+v.decode_ms+std::max(0.,v.render_ms);
}

void Engine::Impl::Link::receive(net::Message& message){
    Reader r{message.data};auto h=r.header(message.lane);
    if(message.lane==Lane::Session){
        if(h.seq<=lastCommand)return;
        lastCommand=h.seq;
        if(h.kind==Kind::Quit){r.end();done=true;return;}
        if(h.kind==Kind::Grant){
            demand(!host&&h.session&&h.monitor&&(!session||h.session==session)&&h.monitor!=monitor&&grants.spend(),"unexpected grant");
            Permissions p;Quality q;Dims shape;
            r.grant(p,q,shape);
            ++app.gate;epoch=app.gate.load();sound.reset();media.reset();
            app.previewId=0;++app.previewGen;app.wake_preview();app.wake.notify_all();
            check_deadline();demand(transport->valid_active_route(),"ICE direct route lost");
            const auto lower=VideoRecovery::lower(quality,dims.h);
            const bool reduced=recovery.waiting()&&lower&&q.height==lower->height&&
                               q.fps==lower->fps&&q.mode==lower->mode&&
                               p.view&&!p.ink&&!control(p)&&!p.clipboard&&!p.audio;
            session=h.session;monitor=h.monitor;rights=p;quality=q;dims=shape;
            recovery.scope(session,monitor);
            inputLease.reset();pingMarks={};motionOut.reset();displayInterlock={};
            if(!granted)deadline=millis()+60*60*1000;
            granted=acked=true;assemble={};lastInk=sentInk=lastAction=lastMove=sentInput=barrier=frameBase=lastFrameTime=0;
            lastPingStamp=0;frameBase=videoLost;
            publish(State::Viewing,true,reduced);
            if(!current())return;
            start_media();
            emit(control_packet(Kind::Ack),Lane::Session);
            return;
        }
    }
    if(h.kind==Kind::Ping||h.kind==Kind::Pong){
        // Liveness works during human approval; no grant can ever be inferred from a heartbeat.
        if((!granted&&!h.monitor)||matches(h))health(r,h,message.arrived);
        return;
    }
    if(!granted||!matches(h)||!current()||recovery.waiting()||recovery.requested())return;
    switch(h.kind){
    case Kind::Ack:
        r.end();demand(host&&!acked,"unexpected approval ack");acked=true;grantAckedAt=micros();
        // Ask for the first same-grant challenge at the next scheduler pass,
        // rather than waiting as much as one whole heartbeat after approval.
        if(control(rights))lastPing=0;
        start_media();break;
    case Kind::RequestKey:
        r.end();if(host&&media&&millis()-lastKey>=200){media->key();lastKey=millis();}break;
    case Kind::Clipboard:{
        if(!rights.clipboard||!clipboardRate.spend())break;
        auto text=r.text(8192);r.end();
        if(!text.empty()){
            std::lock_guard g(app.lock);if(app.clips.empty()&&current())app.clips.push_back(std::move(text));
        }
        break;
    }
    case Kind::Annotation:{
        if(!rights.ink||h.seq<=lastInk)break;
        // Canonical records cannot be independently thinned on the viewer:
        // lost finalization, erasure or undo would permanently fork the boards.
        if(!host)demand(inkFlow.canonical(micros()),"annotation receive backpressure");
        auto e=r.ink(h);
        lastInk=h.seq;
        if(host){annotation(std::move(e),sender);}
        else {demand(e.author==1||e.author==2,"invalid ink author");app.publish_ink(std::move(e));}
        break;
    }
    case Kind::Motion:case Kind::Action:receive_input(r,h,message.arrived);break;
    case Kind::Audio:{
        // This is a host-to-viewer lane only. Old, unauthorized, muted and
        // burst samples have no effect on the clock or any other media lane.
        if(!host&&rights.audio&&acked&&!routeLost&&soundRate.spend())
            (void)sound.receive(sound_scope(),h,r,message.arrived,micros());
        break;
    }
    case Kind::Slice:{
        demand(!host&&media,"unexpected video");
        auto f=wire::fragment(h,r);
        wire::Image received;
        const bool complete=assemble.accept(f,message.arrived,received);
        videoLost=frameBase+assemble.discarded;   // also while skipping to a keyframe
        if(!complete)break;
        const auto t=micros();const auto bytes=received.bytes.size();
        if(!media->push(std::move(received))){++frameBase;videoLost=frameBase+assemble.discarded;assemble.seeking=assemble.request=true;break;}
        if(InputLease::current(message.arrived,t,1'200'000))lastVideoTraffic=std::max(lastVideoTraffic,message.arrived);
        ++videoTotal;
        std::lock_guard g(stats->lock);
        auto& v=stats->values;
        ++stats->count[2];stats->bytes+=bytes;
        if(lastFrameTime){
            const double diff=double(t-lastFrameTime)/1000.;
            if(diff<250)RuntimeMetrics::ema(v.jitter_ms,std::abs(diff-1000./quality.fps));
        }
        lastFrameTime=t;
        videoLost=frameBase+assemble.discarded;
        v.dropped+=videoLost>lastFrame?videoLost-lastFrame:0;
        lastFrame=videoLost;
        v.loss_percent=100.*double(videoLost)/double(videoLost+videoTotal);
        break;
    }
    default:throw std::runtime_error("unsupported session command");
    }
}
void Engine::Impl::Link::adapt(){
    // Latency first: queueing delay (RTT above its recent minimum) lowers the
    // bitrate within a few hundred ms; see app/latency.h.
    if(!host||!media||!current())return;
    const auto added=remoteReceived>=remoteAcks?remoteReceived-remoteAcks:0;
    const auto lost=remoteLoss>=remoteDrops?remoteLoss-remoteDrops:0;
    remoteAcks=remoteReceived;remoteDrops=remoteLoss;
    LatencyControl::Window w;
    w.buffered=transport->buffered(Lane::Video);
    w.received=added;w.lost=lost;
    w.sent=media->take_encoded();w.held=media->take_held();
    w.bytes=videoBytes-windowBytes;windowBytes=videoBytes;
    {
        // The second-oldest ping not answered yet (Pongs carry their ping's
        // stamp): one lost or retransmitted ping alone is not a stalled path.
        uint64_t first=0,second=0;
        for(const auto& m:pingMarks){
            if(m.first<=lastPongStamp)continue;
            if(!first||m.first<first){second=first;first=m.first;}
            else if(!second||m.first<second)second=m.first;
        }
        const auto t=micros(),now=fine_ms();
        const auto age=second&&t>second?(t-second)/1000:0;
        latency.outstanding(second&&now>age?now-age:0,now);
    }
    (void)latency.update(fine_ms(),w);
    apply_rate();
}
void Engine::Impl::Link::apply_rate(){
    // Compare with what the encoder runs at: hold() may also change the rate.
    const auto next=std::min(maxRate,latency.bitrate());
    if(media&&next!=bitrate){
        bitrate=next;media->rate(bitrate);
        // Wake as soon as the queue is low enough for the encoder gate to open.
        transport->set_low_threshold(Lane::Video,latency.resume_bytes());
    }
}
void Engine::Impl::Link::service_media(){
    if(!media||!current())return;
    if(media->failed()){
        if(!host&&recovery.waiting()){
            demand(!recovery.expired(micros()),"120 fps video processing failed");
            return;
        }
        // Only an exhausted, format-limited decoder on an authorized direct
        // stream can request fallback. A malformed frame, denial, lost route
        // or encoder failure still follows the existing fail-closed path.
        if(host||!recovery.begin(micros(),can_recover_video(),media->decoder_limit()))
            throw std::runtime_error(quality.fps==120?"120 fps video processing failed":"video pipeline stopped");
        if(control(rights)){
            InputEvent release{};release.op=InputOp::Release;
            release.session=session;release.monitor=monitor;
            send_input(release,micros());
        }
        sound.reset();
        rights=VideoRecovery::safe_rights();motionOut.clear();waitingMotion.reset();
        assemble={};publish(State::Viewing);lastPing=0;
        return;
    }
    if(host){
        // Gate the encoder on the send queue so frames never pile up behind the network.
        media->hold(latency.hold(transport->buffered(Lane::Video),fine_ms()));
        apply_rate();
        const auto budget=std::max<size_t>(262144,bitrate/8u/4u);
        for(int burst=0;burst<4&&current()&&healthy();++burst){
            wire::Image frame;bool gap=false;
            if(!media->pop(frame,gap))break;
            if(gap&&!frame.idr&&!skipToKey){
                // The pipeline itself dropped frames before this one.
                ++frameNo;skipToKey=true;media->key();lastDropKey=millis();
            }
            if(!frame.idr&&(skipToKey||transport->buffered(Lane::Video)>budget)){
                // Later P-frames would reference the dropped one: send none until
                // the next keyframe, and leave a gap in the numbering so the viewer
                // knows (it then waits for that keyframe instead of decoding garbage).
                const auto t=millis();
                if(!skipToKey){++frameNo;skipToKey=true;media->key();lastDropKey=t;}
                else if(t-lastDropKey>=500){media->key();lastDropKey=t;}
                std::lock_guard g(stats->lock);++stats->values.dropped;continue;
            }
            if(frame.idr)skipToKey=false;
            frame.id=++frameNo;
            bool complete=wire::slice({Kind::Slice,session,monitor,frame.id},frame,[&](const auto& bytes){
                return current()&&transport->send(Lane::Video,bytes);
            });
            if(!complete){
                // A frame cut short: the viewer discards it; nothing after it
                // decodes until the next keyframe, so send none.
                skipToKey=true;
                media->key();lastDropKey=millis();
                std::lock_guard g(stats->lock);++stats->values.dropped;break;
            }
            lastSourceImage=frame.start_us;
            videoBytes+=frame.bytes.size();
            std::lock_guard g(stats->lock);stats->bytes+=frame.bytes.size();++stats->sent_frames;
        }
    }else {
        assemble.expire(micros());
        videoLost=frameBase+assemble.discarded;
        // Both sources are consumed together (no second request later for the
        // same loss); while still waiting for a keyframe, ask again every 500 ms
        // (the first request may have been throttled, and a still screen sends
        // nothing that would trigger another).
        const bool wanted=assemble.request|media->key_requested();
        const auto since=millis()-lastKey;
        if((wanted&&since>=350)||(assemble.seeking&&lastKey&&since>=500)){
            emit(control_packet(Kind::RequestKey),Lane::Session);lastKey=millis();assemble.request=false;
        }else if(wanted)assemble.request=true;   // keep it for the next allowed time
        auto frame=media->latest();if(!frame)return;
        bool published=false;
        {std::lock_guard g(app.lock);if(current()&&frame->session==session&&frame->monitor==monitor){app.state.frame=std::move(frame);published=true;}}
        if(published)app.notify_frame();
    }
}
void Engine::Impl::Link::execute(){
    LatencyThread realtime;   // input, health pings and video sending run here
    running=true;publish(host?State::Pending:State::Waiting);
    const uint64_t liveness_us=transport->is_wan()?10000000ull:4500000ull;
    const uint64_t ack_ms=transport->is_wan()?10000ull:6500ull;
    bool inputCommandsPending{};
    while(live()){
        check_deadline();
        if(!current())guard.revoke();
        std::deque<Command> batch;
        {std::lock_guard g(app.lock);batch.swap(app.commands);}
        for(auto& c:batch){if(!live())break;dispatch(c);}
        if(!live())break;
        // An invalidated permission change must never leave an orphaned session.
        if(!current()){
            guard.revoke();
            std::lock_guard g(app.lock);
            if(app.commands.empty()&&!stop.stop_requested())throw std::runtime_error("stale local authorization");
            continue;
        }
        // 10 pings/s: queueing shows up in the RTT within ~0.2 s (the rate
        // control's main signal), at a cost of ~1 kB/s.
        // (Fresh time: dispatch/grant above may have taken a while, and a stale
        // stamp would read as a huge RTT.)
        if(const auto now=micros();now-lastPing>=100000){
            // A route that cannot be confirmed for a moment (ICE consent check,
            // Wi-Fi hiccup) is tolerated for 3 s; a lasting failure ends the session.
            if(transport->valid_active_route()){
                const bool recovered=routeLost!=0;
                routeLost=0;
                if(recovered&&!host&&granted&&control(rights)){
                    // If only the viewer saw route loss, the host may still
                    // hold a paired down whose up could not be sent. A scoped
                    // reliable Release is safe; never replay other actions.
                    InputEvent release{};release.op=InputOp::Release;
                    release.session=session;release.monitor=monitor;
                    send_input(release,now);
                }
            }else if(!routeLost){routeLost=now;inputLease.reset();waitingMotion.reset();motionOut.clear();guard.release();}
            demand(!routeLost||now<routeLost||now-routeLost<routeGrace(),"ICE direct route lost");
            // ICE can nominate a TURN candidate later. Bring an active high-FPS
            // stream back to the relay cap without extending input privileges.
            if(host&&granted&&acked&&!routeLost&&quality.fps==120&&transport->video_relay()){
                auto expected=epoch;
                if(app.gate.compare_exchange_strong(expected,epoch+1)){
                    {std::lock_guard g(stats->lock);stats->values.route=transport->route();}
                    auto capped=quality;capped.fps=60;
                    grant(target,{true,rights.ink,false,false,rights.clipboard,rights.audio},capped,epoch+1,false);
                    continue;
                }
            }
            // Only a ping that was actually sent may later count as unanswered.
            if(status(Kind::Ping,now)){
                pingMarks[pingMark++%pingMarks.size()]={now,videoBytes};
                if(host&&granted&&acked&&!routeLost&&control(rights))inputLease.issued(now);
            }
            lastPing=now;
        }
        // Recheck priority queues between short batches so newly arrived
        // clicks, keys and acknowledgments don't sit behind a large video batch.
        inputCommandsPending=false;
        for(unsigned i=0;i<8&&current();++i){
            transport->drain(inputBatch,12,net::DrainPolicy::Fair);
            for(auto& packet:inputBatch){
                if(!current())break;
                receive(packet);
            }
            if(!host){
                // Video traffic on the viewer cannot put a fresh local
                // click behind the remaining network-only batches.
                std::lock_guard g(app.lock);
                inputCommandsPending=!app.commands.empty();
            }
            if(inputCommandsPending||inputBatch.size()<12)break;
        }
        if(!live())break;
        if(pending120&&(peer120||micros()>=pending120Until)){
            auto pending=std::exchange(pending120,{});
            if(!granted&&pending->gate==app.gate.load()){
                const auto& p=std::get<Grant>(pending->data);
                grant(app.find(p.id),p.p,p.q,pending->gate,true);
            }
        }
        const auto after=micros();
        // Judge liveness after a bounded drain using locally timestamped input.
        // A complete frame can bridge a brief telemetry gap, not a false route.
        if(after-std::max(lastSeen,lastVideoTraffic)>liveness_us||after-lastSeen>liveness_us+5'000'000)
            throw std::runtime_error("connection interrupted");
        if(host&&granted){
            demand(healthy(),"HUD or capture target unavailable");
            if(recovery.requested()){
                // A request can only move downhill; no guest-provided dimensions,
                // target, permissions, session lifetime or codec parameters.
                if(!current())continue;
                const auto lower=VideoRecovery::lower(quality,dims.h);
                demand(lower&&can_recover_video()&&transport->valid_active_route(),"120 fps video processing failed");
                auto expected=epoch;
                if(app.gate.compare_exchange_strong(expected,epoch+1))
                    grant(target,VideoRecovery::safe_rights(),*lower,epoch+1,false,true);
                continue;
            }
            if(control(rights)){
                guard.tick();
                if(routeLost||!inputLease.fresh(after)||!DisplayLease::recent(lastSourceImage,after)){
                    waitingMotion.reset();guard.release();
                }
                const auto last=std::max(grantAckedAt,inputLease.last());
                if(!app.hotkey||!guard.active()||(acked&&last&&after-last>(transport->is_wan()?5'000'000ull:3'000'000ull))){
                    stop_input();continue;
                }
            }
            if(!acked&&millis()-lastAck>ack_ms)throw std::runtime_error("peer did not acknowledge grant");
        }
        // Rate first: a sample that just arrived lowers the rate before the gate
        // may start a drain on it (cuts are limited while draining).
        if(current())adapt();
        if(current())service_media();
        if(current())service_audio();
        if(current()&&!host){
            (void)check_display(micros());
            flush_motion(false);
        }
        {std::lock_guard g(stats->lock);stats->sample();}
        if(!inputCommandsPending)transport->wait(motionOut.pending()?1:(granted?3:20));
    }
    guard.revoke();sound.reset();media.reset();
    if(!done&&!transport->failed()){
        try{emit(control_packet(Kind::Quit),Lane::Session);}catch(...){}
    }
    running=false;
    if(!done&&!stop.stop_requested()&&transport->failed())throw std::runtime_error("connection interrupted");
}
void Engine::Impl::serve(Begin& b,std::stop_token token) {
    struct CodeWiper{
        std::wstring& code;
        ~CodeWiper(){if(!code.empty())SecureZeroMemory(code.data(),code.size()*sizeof(wchar_t));}
    } scrub{b.code};
    const auto readyFor=[&](const net::ReadyInfo& info){
        std::lock_guard g(lock);if(token.stop_requested()||state.state!=State::Connecting)return;
        demand(net::valid_connect_code(info.code)&&info.remaining_ms&&info.remaining_ms<=120000u,"invalid request code");
        state.code=info.code;state.wan_ready=info.wan_ready;
        state.state=State::Listening;expires=millis()+info.remaining_ms;
    };
    const auto confirm=[&](const auto& shown,const auto& remote){return match(shown,remote,token);};
    const auto phase=[&](net::Phase current){connection_phase(static_cast<ConnectPhase>(current),token);};
    auto connected=net::introduce_unified(b.host,b.code,token,readyFor,confirm,phase,fixture,b.internet);
    if(token.stop_requested())return;
    {
        std::lock_guard g(lock);
        if(token.stop_requested())return;
        if(!state.code.empty())SecureZeroMemory(state.code.data(),state.code.size()*sizeof(wchar_t));
        state.code.clear();state.wan_ready=false;state.peer=connected.remote;peer=std::move(connected.peer);
    }
    Link link(*this,peer,token,b.host);
    link.execute();
}
}
