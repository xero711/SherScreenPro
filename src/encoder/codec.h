#pragma once
#include "capture/device.h"
#include <functional>
namespace sher::media {
struct Packet { std::vector<uint8_t> bytes; int64_t pts{}; bool idr{}; };
class Encoder {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    enum class Path { PreferHardware, RequireHardware, RequireDirect, RequireNative, MediaFoundation, StagedHardware, Software };
    // window_ms: rate-control (HRD) buffer in milliseconds of bitrate. Smaller
    // means smaller frame-size bursts and lower worst-case transmission delay.
    Encoder(Device&,Dims,int fps,UINT bitrate, Path path=Path::PreferHardware, UINT window_ms=250,
            VideoMode mode=VideoMode::LowLatency);
    ~Encoder();
    bool can_submit() const;
    bool submit(ID3D11Texture2D* bgra,UINT rotation=0);
    bool receive(Packet&);
    void request_key();
    // Sample time (100 ns units) given to the most recently submitted frame;
    // Packet::pts of its output carries the same value.
    int64_t last_pts() const;
    bool set_bitrate(UINT bits);
    bool hardware() const;
    bool gpu_input() const;
    bool native() const;
    HANDLE event() const noexcept;
    const std::wstring& name() const;
    // Reasons hardware encoders were rejected before this one was chosen (empty if none).
    const std::string& hardware_failure() const;
};
class Decoder {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    Decoder(Device&, Dims,int fps,bool use_gpu=true);
    ~Decoder();
    bool submit(std::span<const uint8_t> annexB);
    std::shared_ptr<Frame> receive(bool gpuPresentation=false);
    void flush();
    bool hardware() const;
};
Texture synthetic(Device&,Dims);
void pattern(Device&,ID3D11Texture2D*,UINT index);
}
