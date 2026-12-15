#pragma once
#include "ui/paint.h"
#include "app/api.h"
#include <string>
#include <vector>

namespace sher::ui {

enum class Command;

enum class MenuEntryKind {
    Option,
    Chip,
    Swatch,
    Header,
    Separator
};

struct MenuEntry {
    MenuEntryKind kind{MenuEntryKind::Option};
    UINT id{};
    std::wstring label;
    std::wstring detail;
    std::wstring badge;
    Icon icon{Icon::None};
    Color swatch{};
    float row_height{36.f};
    float preview_stroke{};
    bool checked{};
    bool enabled{true};
    bool danger{};
    bool has_dot{};
    bool trailing_chevron{};
    int group{};
    int columns{1};
    Rect rect{};
};

struct MenuPopup {
    HWND hwnd{};
    WindowPaint paint;
    bool dwm_round{};
    bool excluded{};
    bool open{};
    bool opening{};
    bool stay_open{};
    bool activatable{};
    Command cmd{};
    HWND owner{};
    uint64_t session{};
    uint64_t monitor{};
    State state{State::Idle};
    float scale{1.f};
    float w{};
    float h{};
    float content_h{};
    float scroll_y{};
    float max_scroll{};
    std::vector<MenuEntry> entries;
    int hover{-1};
    int press{-1};
    int focus{-1};
    bool keyboard{};
    bool tracking{};
    Point pointer{-1.f, -1.f};

    void clear() noexcept;
    void layout(float preferred_width, float max_height);
    bool interactive(int idx) const noexcept;
    int first_interactive() const noexcept;
    int checked_interactive() const noexcept;
    int hit(Point p) const noexcept;
    int move_focus(WPARAM key) noexcept;
    void ensure_visible(int idx) noexcept;
    bool scroll_by(float delta_dip) noexcept;
    void render(Canvas& c, const Theme& t, bool dark) const;
};

}  // namespace sher::ui
