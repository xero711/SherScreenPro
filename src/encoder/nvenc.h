#pragma once
#include "encoder/codec.h"

namespace sher::media {
// Dedicated D3D11 path: the only data read back is the compressed Annex B payload.
// The media worker alone owns this session, including all registrations and events.
class NvEncoder final {
    struct Session;
    Converter convert_; // never moved to the deferred handoff
    std::unique_ptr<Session> s_;
public:
    NvEncoder(Device&,Dims,UINT fps,UINT bits,UINT windowMs,VideoMode mode);
    ~NvEncoder();
    NvEncoder(const NvEncoder&)=delete;
    const wchar_t* name() const noexcept;
    bool can_submit() const noexcept;
    bool submit(ID3D11Texture2D*,UINT rotation,int64_t pts,bool key);
    bool receive(Packet&);
    HANDLE event() const noexcept;
    bool set_bitrate(UINT bits);
};
}
