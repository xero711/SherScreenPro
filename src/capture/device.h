#pragma once
#include "app/api.h"
#include "core/common.h"
#include <wrl/client.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfapi.h>
#include <mfidl.h>
#include <array>
#include <span>
namespace sher::media {
using Microsoft::WRL::ComPtr;
using Texture=ComPtr<ID3D11Texture2D>;
struct Dims { UINT w{}, h{}; bool operator==(const Dims&) const = default; };
Dims scale_to(Dims source,int height);
struct Runtime {
    Runtime(){check(MFStartup(MF_VERSION),"MFStartup");}
    ~Runtime(){MFShutdown();}
    Runtime(const Runtime&)=delete;
    Runtime& operator=(const Runtime&)=delete;
};
std::vector<Monitor> monitors();
bool matches(const Monitor&);
struct Device {
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IMFDXGIDeviceManager> dxgi;
    ComPtr<IDXGIOutput1> output;
    DXGI_ADAPTER_DESC1 description{};
    bool protected_context{};
    // Non-default adapter index selects a GPU in DXGI high-performance order for generated tests only.
    explicit Device(HMONITOR selected=nullptr,UINT adapterIndex=UINT_MAX);
    Texture surface(Dims size,DXGI_FORMAT format,UINT bind=0);
    struct Readback {
        Texture staging;
        void copy(Device&, ID3D11Texture2D*, UINT subresource,
                  std::span<uint8_t> dest, Dims crop);
    };
};
class Converter {
    Device& dev_;
    ComPtr<ID3D11VideoDevice> video_;
    ComPtr<ID3D11VideoContext> vc_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> vp_;
    Dims source_{}, output_{};
    UINT rotation_{},fps_{};
    DXGI_FORMAT inputFormat_{},outputFormat_{};
    struct OutputView {
        // A video-processor view holds a strong reference to its texture.
        ID3D11Texture2D* texture{};
        UINT slice{};
        ComPtr<ID3D11VideoProcessorOutputView> view;
    };
    std::array<OutputView,4> outputs_{};
    size_t nextOutput_{};
public:
    explicit Converter(Device& dev,UINT fps=60):dev_(dev),fps_(fps){}
    void convert(ID3D11Texture2D* in, UINT arrayIndex, ID3D11Texture2D* out,
                 Dims crop={},UINT rotation=0,UINT outputSlice=0);
};
class Capture {
    struct Impl;
    std::unique_ptr<Impl> impl_;
public:
    Capture(Device&,const Monitor&);
    ~Capture();
    // Drains to the freshest frame from the selected monitor only.
    // Call release() as soon as the texture has been copied/processed.
    ID3D11Texture2D* next();
    void validate_still() const;
    void release() noexcept;
    HANDLE event() const noexcept;
    UINT rotation() const;
    const char* method() const;
};
}
