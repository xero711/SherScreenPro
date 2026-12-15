#include "protocol/wire.h"
namespace sher::wire {
namespace {
bool point(float x,float y){return std::isfinite(x)&&std::isfinite(y)&&x>=0&&y>=0&&x<=1&&y<=1;}
}
bool valid_text(std::wstring_view s,size_t maxChars){
    if(s.size()>maxChars||s.find(L'\0')!=s.npos)return false;
    return s.empty()||WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0,nullptr,nullptr)>0;
}
bool valid(Quality q){
    return (q.height==0||q.height==480||q.height==720||q.height==1080||q.height==1440)&&
        (q.fps==15||q.fps==30||q.fps==60||q.fps==120)&&q.mode<=VideoMode::LowBandwidth;
}
bool valid(const InkEvent& e){
    return e.op<=InkOp::Cancel&&e.tool<=InkTool::Eraser&&
        ((e.op>InkOp::End&&e.op!=InkOp::Cancel)||e.stroke!=0)&&point(e.x,e.y)&&
        e.width>=.25f&&e.width<=100&&e.opacity>=.01f&&e.opacity<=1&&
        e.text_size>=6&&e.text_size<=200&&e.rgb<=0xFFFFFF&&e.ttl_ms<=3600000&&
        valid_text(e.text,512)&&(e.tool==InkTool::Text||e.text.empty());
}
bool valid(const InputEvent& e){
    return e.op<=InputOp::Release&&point(e.x,e.y)&&e.delta>=-1200&&e.delta<=1200&&e.key<256&&
        (e.op==InputOp::Text?(!e.text.empty()&&valid_text(e.text,64)):e.text.empty());
}
Header Reader::header(Lane l){
    demand(data.size()>=header_size&&data.size()<=net::message_limit&&take<uint32_t>()==signature,"invalid packet header");
    auto k=take<Kind>();
    demand(k>=Kind::Grant&&k<=Kind::Audio&&lane(k)==l&&take<uint8_t>()==protocol_version&&take<uint16_t>()==0,"unexpected packet lane");
    Header h{k,take<uint64_t>(),take<uint64_t>(),take<uint64_t>()};
    demand(h.seq!=0,"zero sequence");return h;
}
void Writer::put_text(std::wstring_view s,size_t maxChars){
    demand(valid_text(s,maxChars)&&s.size()<=8192,"invalid UTF16");
    put(uint16_t(s.size()));
    if(!s.empty()){
        auto first=reinterpret_cast<const uint8_t*>(s.data());data.insert(data.end(),first,first+s.size()*2);
    }
}
std::wstring Reader::text(size_t maxChars){
    const auto count=take<uint16_t>();
    demand(count<=maxChars&&data.size()>=2ull*count,"text length");
    std::wstring s(count,L'\0');
    if(count)memcpy(s.data(),data.data(),size_t(count)*2);
    data=data.subspan(size_t(count)*2);demand(valid_text(s,maxChars),"malformed UTF16");return s;
}
void Writer::put_quality(Quality q){demand(valid(q),"invalid quality");put(uint16_t(q.height));put(uint8_t(q.fps));put(q.mode);}
Quality Reader::quality(){
    Quality q{int(take<uint16_t>()),int(take<uint8_t>()),take<VideoMode>()};demand(valid(q),"invalid quality");return q;
}
void Writer::put_grant(Permissions p,Quality q,Dims d){
    put(uint8_t((p.view?1:0)|(p.ink?2:0)|(p.mouse?4:0)|(p.keyboard?8:0)|(p.clipboard?16:0)|(p.audio?32:0)));
    put_quality(q);put(uint16_t(d.w));put(uint16_t(d.h));
}
void Reader::grant(Permissions& p,Quality& q,Dims& d){
    auto mask=take<uint8_t>();demand(mask<64&&(mask&1),"invalid permission flags");
    auto qualityValue=quality();Dims shape{take<uint16_t>(),take<uint16_t>()};
    demand(shape.w>=16&&shape.h>=16&&shape.w<=2560&&shape.h<=1440&&!(shape.w%2)&&!(shape.h%2),"invalid frame size");end();
    p={true,bool(mask&2),bool(mask&4),bool(mask&8),bool(mask&16),bool(mask&32)};
    q=qualityValue;d=shape;
}
void Writer::put_sound(const audio::Chunk& chunk){
    const auto* first=reinterpret_cast<const uint8_t*>(chunk.data());
    data.insert(data.end(),first,first+audio::kChunkBytes);
}
audio::Chunk Reader::sound(){
    demand(data.size()==audio::kChunkBytes,"invalid audio packet size");
    audio::Chunk chunk{};
    memcpy(chunk.data(),data.data(),audio::kChunkBytes);
    data=data.subspan(audio::kChunkBytes);
    return chunk;
}
void Writer::put_ink(const InkEvent& e){
    demand(valid(e),"invalid drawing");
    put(e.op);put(e.tool);put(e.stroke);put(e.author);
    put(e.x);put(e.y);put(e.width);put(e.opacity);put(e.text_size);put(e.rgb);put(e.ttl_ms);put_text(e.text,512);
}
InkEvent Reader::ink(Header h){
    InkEvent e{};e.order=h.seq;e.session=h.session;e.monitor=h.monitor;
    e.op=take<InkOp>();e.tool=take<InkTool>();e.stroke=take<uint64_t>();e.author=take<uint64_t>();
    e.x=take<float>();e.y=take<float>();e.width=take<float>();e.opacity=take<float>();e.text_size=take<float>();
    e.rgb=take<uint32_t>();e.ttl_ms=take<uint32_t>();e.text=text(512);
    end();demand(valid(e),"invalid ink payload");return e;
}
void Writer::put_input(const InputEvent& e,uint64_t sent,uint64_t barrier){
    demand(valid(e),"invalid input");
    put(e.op);put(e.x);put(e.y);put(e.delta);put(e.key);put(uint8_t(e.extended));put(sent);put(barrier);put_text(e.text,64);
}
InputEvent Reader::input(Header h,uint64_t& sent,uint64_t& barrier){
    InputEvent e{};e.session=h.session;e.monitor=h.monitor;e.op=take<InputOp>();e.x=take<float>();e.y=take<float>();
    e.delta=take<int32_t>();e.key=take<uint16_t>();
    const auto extended=take<uint8_t>();demand(extended<2,"invalid key flag");e.extended=extended==1;
    sent=take<uint64_t>();barrier=take<uint64_t>();e.text=text(64);end();
    demand(valid(e)&&((e.op==InputOp::Move)==(h.kind==Kind::Motion)),"invalid input payload");
    return e;
}
Fragment fragment(Header h,Reader& r){
    Fragment f{h.seq,r.take<uint64_t>(),r.take<uint32_t>(),r.take<uint32_t>()};
    const auto idr=r.take<uint8_t>();f.idr=idr==1;f.data=r.data;
    demand(idr<2&&f.size&&f.size<=frame_limit&&f.index<frame_limit/chunk_size&&
        f.index*chunk_size<f.size&&f.data.size()==std::min(chunk_size,f.size-f.index*chunk_size),"invalid video fragment");
    return f;
}
void Reassembly::expire(uint64_t t){
    // A frame is given up when its fragments stop coming (1 s without one: a
    // slice can wait out a few SCTP retransmissions on the ordered video lane)
    // or after 3 s in total. Not 250 ms in total: on a slow link a keyframe
    // takes longer than that, and expiring it would ask for keyframes forever.
    // (A fragment of a newer frame ends an older one at once: see accept.)
    while(!pending.empty()){
        const auto& p=pending.front();
        const bool stalled=t>p.updated&&t-p.updated>1000000;
        const bool too_old=t>p.started&&t-p.started>3000000;
        if(!stalled&&!too_old)break;
        pending.pop_front();++discarded;seeking=request=true;
    }
}
bool Reassembly::accept(const Fragment& f,uint64_t arrived,Image& result){
    demand(f.number&&f.size&&f.size<=frame_limit&&f.index<frame_limit/chunk_size&&f.index*chunk_size<f.size&&
        f.data.size()==std::min(chunk_size,f.size-f.index*chunk_size),"invalid reassembly fragment");
    expire(arrived);
    if(f.number<=last_id)return false;
    // The video lane is ordered: once a fragment of a newer frame arrives, the
    // missing parts of older frames were given up by the sender's transport.
    while(!pending.empty()&&pending.front().image.id<f.number){
        pending.pop_front();++discarded;seeking=request=true;
    }
    // While seeking an IDR, ignore non-IDR packets. Count each skipped frame once
    // (not each of its fragments): the count is reported as frame loss and
    // drives the sender's rate.
    if(seeking&&!f.idr){if(f.number!=skipped){skipped=f.number;++discarded;}request=true;return false;}
    auto it=std::find_if(pending.begin(),pending.end(),[&](const Partial& p){return p.image.id==f.number;});
    if(it==pending.end()){
        if(pending.size()>=6){pending.pop_front();++discarded;seeking=request=true;}
        auto& p=pending.emplace_back();
        p.image.id=f.number;p.image.start_us=f.start;p.image.idr=f.idr;p.image.bytes.resize(f.size);
        p.started=p.updated=arrived;it=pending.end()-1;
    }
    auto& p=*it;
    demand(p.image.bytes.size()==f.size&&p.image.idr==f.idr&&p.image.start_us==f.start,"inconsistent fragment metadata");
    if(p.seen[f.index])return false;
    p.seen[f.index]=true;memcpy(p.image.bytes.data()+f.index*chunk_size,f.data.data(),f.data.size());p.have+=f.data.size();
    p.updated=arrived;
    if(p.have!=p.image.bytes.size())return false;
    if(last_id&&last_id+1!=f.number){seeking=request=true;++discarded;}
    last_id=f.number;
    if(f.idr)seeking=request=false;
    if(seeking){++discarded;request=true;}
    else{p.image.received_us=arrived;result=std::move(p.image);}
    std::erase_if(pending,[&](const Partial& x){return x.image.id<=last_id;});
    return !seeking;
}
}

