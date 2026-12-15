#pragma once
#include <atomic>
#include <memory>
#include <d3d11.h>
#include <wrl/client.h>

namespace sher::media {
// Immutable for the lifetime of a published Frame. Each decoder owns its
// fallback signal, so an old window/device cannot disable the next stream.
struct DisplaySurface {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    std::shared_ptr<std::atomic_bool> usable;
};
}
