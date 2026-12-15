#pragma once
#include "ui/paint.h"

namespace sher::ui {

// A per-pixel-alpha Win32 layered window. The DC below backs only our own transparent
// annotation bitmap. No screen DC, BitBlt, user pixels, or video are read.
class Layer {
    ComPtr<ID2D1DCRenderTarget> target_;
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ old_{};
    LONG width_{},height_{};
    bool interactive_{};
    bool resize(Graphics& g,LONG w,LONG h);
public:
    Layer()=default;
    ~Layer(){release();}
    Layer(const Layer&)=delete;
    Layer& operator=(const Layer&)=delete;
    void release();
    bool show(HWND hwnd, HWND hud, RECT bounds, Graphics& g,
              const ink::Board& board, bool interactive);
    static bool exclude(HWND hwnd) noexcept;
};
}  // namespace sher::ui
