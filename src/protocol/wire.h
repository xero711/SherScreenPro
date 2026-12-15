#pragma once
#include "app/api.h"
#include "audio/audio.h"
#include "network/peer.h"
#include "capture/device.h"
#include <bit>
#include <cmath>
#include <type_traits>
#include <deque>
namespace sher::wire {
using Bytes=std::vector<uint8_t>;
using net::Lane;
using media::Dims;
static_assert(std::endian::native==std::endian::little && sizeof(wchar_t)==2);
enum class Kind:uint8_t { Grant=1, Ack, Quit, RequestKey, QualityRequest, Clipboard, Ping, Pong, Annotation, Motion, Action, Slice, Audio };
struct Header { Kind kind{}; uint64_t session{},monitor{},seq{}; };
constexpr uint32_t signature=0x31524853;
constexpr size_t chunk_size=16*1024;
constexpr size_t frame_limit=4*1024*1024;
constexpr size_t header_size=32;
constexpr uint8_t protocol_version=2; // Seven negotiated channels and the independent system-audio grant.
constexpr size_t audio_packet_size=header_size+audio::kChunkBytes;
static_assert(audio_packet_size==992&&audio_packet_size<=1024);
// Status Render FPS is normally -100 before a grant (unavailable), then >=0.
// Reserve a distinct negative code on zero-monitor status only. Old readers
// already accept [-100,0) as unavailable. No new packets or route changes.
constexpr int32_t status_fps120=-42;
inline Lane lane(Kind k){
    switch(k){
    case Kind::Annotation:return Lane::Ink;
    case Kind::Motion:return Lane::Position;
    case Kind::Action:return Lane::Input;
    case Kind::Ping:case Kind::Pong:return Lane::Health;
    case Kind::Slice:return Lane::Video;
    case Kind::Audio:return Lane::Audio;
    default:return Lane::Session;
    }
}
struct Writer {
    Bytes data;
    template<class T> void put(T x) {
        static_assert(std::is_arithmetic_v<T>||std::is_enum_v<T>);
        auto b=std::bit_cast<std::array<uint8_t,sizeof(T)>>(x);
        data.insert(data.end(),b.begin(),b.end());
    }
    explicit Writer(Header h,size_t reserve=128){
        data.reserve(reserve);
        put(signature);put(h.kind);put(protocol_version);put(uint16_t{0});
        put(h.session);put(h.monitor);put(h.seq);
    }
    void put_text(std::wstring_view s,size_t maxChars);
    void put_quality(Quality q);
    void put_grant(Permissions p,Quality q,Dims dims);
    void put_sound(const audio::Chunk&);
    void put_ink(const InkEvent&);
    void put_input(const InputEvent&,uint64_t sample_us,uint64_t barrier);
};
struct Reader {
    std::span<const uint8_t> data;
    template<class T> T take(){
        static_assert(std::is_arithmetic_v<T>||std::is_enum_v<T>);
        demand(data.size()>=sizeof(T),"truncated message");
        T value{};memcpy(&value,data.data(),sizeof(T));data=data.subspan(sizeof(T));
        return value;
    }
    void end()const{demand(data.empty(),"trailing payload");}
    Header header(Lane l);
    std::wstring text(size_t maxChars);
    Quality quality();
    void grant(Permissions& p,Quality& q,Dims& dims);
    audio::Chunk sound();
    InkEvent ink(Header h);
    InputEvent input(Header h,uint64_t& sample_us,uint64_t& barrier);
};
bool valid_text(std::wstring_view text,size_t maxChars);
bool valid(Quality q);
bool valid(const InkEvent& e);
bool valid(const InputEvent& e);
struct Image {
    uint64_t id{},start_us{},received_us{};
    bool idr{};
    Bytes bytes;
};
struct Fragment {
    uint64_t number{},start{};
    uint32_t size{},index{};
    bool idr{};
    std::span<const uint8_t> data;
};
Fragment fragment(Header,Reader&);
template<class Fn> bool slice(Header h,const Image& image,Fn&& callback){
    demand(!image.bytes.empty()&&image.bytes.size()<=frame_limit&&image.id>0&&h.seq==image.id,"invalid frame");
    for(size_t p=0;p<image.bytes.size();p+=chunk_size) {
        Writer w(h,chunk_size+64);
        w.put(image.start_us);w.put(uint32_t(image.bytes.size()));w.put(uint32_t(p/chunk_size));w.put(uint8_t(image.idr));
        const auto pos=image.bytes.begin()+ptrdiff_t(p);
        w.data.insert(w.data.end(),pos,pos+ptrdiff_t(std::min(chunk_size,image.bytes.size()-p)));
        if(!callback(w.data))return false;
    }
    return true;
}
struct Reassembly {
    struct Partial {
        Image image;std::array<bool,frame_limit/chunk_size> seen{};
        size_t have{};uint64_t started{},updated{};
    };
    std::deque<Partial> pending;
    uint64_t discarded{},last_id{},skipped{};
    bool seeking{true},request{};
    void expire(uint64_t arrived);
    bool accept(const Fragment&,uint64_t arrived,Image& complete);
};
}

