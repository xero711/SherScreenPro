#include "ui/menu.h"
#include <algorithm>
#include <cmath>

namespace sher::ui {
namespace {
constexpr auto kLeft = DWRITE_TEXT_ALIGNMENT_LEADING;
constexpr auto kCenter = DWRITE_TEXT_ALIGNMENT_CENTER;
constexpr auto kRight = DWRITE_TEXT_ALIGNMENT_TRAILING;
constexpr float kPadX = 7.f;
constexpr float kPadY = 7.f;

float estimate_text(std::wstring_view text, float size) noexcept {
    float value = 0.f;
    for (const auto ch : text) {
        value += ch >= 0x3000 ? 1.02f
               : ch == L' '   ? 0.31f
               : (ch == L'm' || ch == L'w' || ch == L'M' || ch == L'W') ? 0.86f
               : (ch >= L'A' && ch <= L'Z') ? 0.72f
                                            : 0.58f;
    }
    return value * size;
}

bool is_light_color(Color c) noexcept {
    const float r = static_cast<float>((c >> 16) & 255u);
    const float g = static_cast<float>((c >> 8) & 255u);
    const float b = static_cast<float>(c & 255u);
    return (0.299f * r + 0.587f * g + 0.114f * b) > 175.f;
}

Rect offset_y(Rect r, float dy) noexcept {
    return {r.l, r.t + dy, r.r, r.b + dy};
}
}  // namespace

void MenuPopup::clear() noexcept {
    open = false;
    opening = false;
    stay_open = false;
    activatable = false;
    owner = nullptr;
    entries.clear();
    hover = -1;
    press = -1;
    focus = -1;
    keyboard = false;
    tracking = false;
    pointer = {-1.f, -1.f};
    scroll_y = 0.f;
    max_scroll = 0.f;
}

bool MenuPopup::interactive(int idx) const noexcept {
    if (idx < 0 || static_cast<size_t>(idx) >= entries.size()) return false;
    const auto& e = entries[static_cast<size_t>(idx)];
    return e.enabled && (e.kind == MenuEntryKind::Option ||
                         e.kind == MenuEntryKind::Chip ||
                         e.kind == MenuEntryKind::Swatch);
}

int MenuPopup::first_interactive() const noexcept {
    for (size_t i = 0; i < entries.size(); ++i) {
        if (interactive(static_cast<int>(i))) return static_cast<int>(i);
    }
    return -1;
}

int MenuPopup::checked_interactive() const noexcept {
    for (size_t i = 0; i < entries.size(); ++i) {
        if (interactive(static_cast<int>(i)) && entries[i].checked) return static_cast<int>(i);
    }
    return first_interactive();
}

void MenuPopup::layout(float preferred_width, float max_height) {
    w = std::max(160.f, preferred_width);
    const float inner_w = std::max(80.f, w - kPadX * 2.f);
    float y = kPadY;

    for (size_t i = 0; i < entries.size();) {
        auto& e = entries[i];
        if (e.kind == MenuEntryKind::Header) {
            if (i > 0) y += 4.f;
            e.rect = box(kPadX, y, inner_w, 22.f);
            y += 24.f;
            ++i;
        } else if (e.kind == MenuEntryKind::Separator) {
            e.rect = box(kPadX, y, inner_w, 9.f);
            y += 9.f;
            ++i;
        } else if (e.kind == MenuEntryKind::Option) {
            const float rh = std::max(28.f, e.row_height);
            e.rect = box(kPadX, y, inner_w, rh);
            y += rh;
            if (i + 1 < entries.size() && entries[i + 1].kind == MenuEntryKind::Option) {
                y += 2.f;
            }
            ++i;
        } else {
            // Contiguous Chip or Swatch grid with the same kind & group.
            const auto kind = e.kind;
            const int grp = e.group;
            const int cols = std::max(1, e.columns);
            size_t end = i + 1;
            while (end < entries.size() && entries[end].kind == kind && entries[end].group == grp) {
                ++end;
            }
            bool has_stroke = false;
            for (size_t k = i; k < end; ++k) {
                if (entries[k].preview_stroke > 0.f) has_stroke = true;
            }
            const float gap = (kind == MenuEntryKind::Swatch) ? 4.f : 5.f;
            const float cell_w = (inner_w - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
            const float cell_h = (kind == MenuEntryKind::Swatch)
                ? 34.f
                : (has_stroke ? 40.f : (e.row_height > 0.f ? e.row_height : 32.f));
            const size_t count = end - i;
            const size_t rows = (count + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols);
            for (size_t k = 0; k < count; ++k) {
                const size_t r = k / static_cast<size_t>(cols);
                const size_t col = k % static_cast<size_t>(cols);
                const float cx = kPadX + static_cast<float>(col) * (cell_w + gap);
                const float cy = y + static_cast<float>(r) * (cell_h + gap);
                entries[i + k].rect = box(cx, cy, cell_w, cell_h);
            }
            y += static_cast<float>(rows) * cell_h + static_cast<float>(rows - 1) * gap + 4.f;
            i = end;
        }
    }

    content_h = y + kPadY;
    const float clamped_max = std::max(80.f, max_height);
    h = std::min(content_h, clamped_max);
    max_scroll = std::max(0.f, content_h - h);
    scroll_y = std::clamp(scroll_y, 0.f, max_scroll);
}

int MenuPopup::hit(Point p) const noexcept {
    if (p.x < 0.f || p.y < 0.f || p.x > w || p.y > h) return -1;
    const Point cp{p.x, p.y + scroll_y};
    for (size_t i = 0; i < entries.size(); ++i) {
        if (!interactive(static_cast<int>(i))) continue;
        if (entries[i].rect.contains(cp)) return static_cast<int>(i);
    }
    return -1;
}

void MenuPopup::ensure_visible(int idx) noexcept {
    if (idx < 0 || static_cast<size_t>(idx) >= entries.size() || max_scroll <= 0.f) return;
    const auto r = entries[static_cast<size_t>(idx)].rect;
    if (r.t - scroll_y < kPadY) {
        scroll_y = std::max(0.f, r.t - kPadY);
    } else if (r.b - scroll_y > h - kPadY) {
        scroll_y = std::min(max_scroll, r.b - (h - kPadY));
    }
}

bool MenuPopup::scroll_by(float delta_dip) noexcept {
    if (max_scroll <= 0.f) return false;
    const float next = std::clamp(scroll_y + delta_dip, 0.f, max_scroll);
    if (std::abs(next - scroll_y) < 0.25f) return false;
    scroll_y = next;
    return true;
}

int MenuPopup::move_focus(WPARAM key) noexcept {
    const int n = static_cast<int>(entries.size());
    if (n <= 0) return -1;

    auto step_linear = [&](int start, int dir) -> int {
        for (int s = 1; s <= n; ++s) {
            const int idx = (start + dir * s + n * 4) % n;
            if (interactive(idx)) return idx;
        }
        return -1;
    };

    if (key == VK_HOME) {
        focus = first_interactive();
        ensure_visible(focus);
        return focus;
    }
    if (key == VK_END) {
        for (int i = n - 1; i >= 0; --i) {
            if (interactive(i)) {
                focus = i;
                ensure_visible(focus);
                return focus;
            }
        }
        return -1;
    }

    int cur = interactive(focus) ? focus : (interactive(hover) ? hover : -1);
    if (cur < 0) {
        focus = (key == VK_UP || key == VK_LEFT)
            ? step_linear(0, -1)
            : first_interactive();
        ensure_visible(focus);
        return focus;
    }

    if (key == VK_RIGHT) {
        focus = step_linear(cur, 1);
    } else if (key == VK_LEFT) {
        focus = step_linear(cur, -1);
    } else if (key == VK_DOWN || key == VK_UP) {
        const auto& ce = entries[static_cast<size_t>(cur)];
        const int dir = (key == VK_DOWN) ? 1 : -1;
        int next = -1;
        if ((ce.kind == MenuEntryKind::Chip || ce.kind == MenuEntryKind::Swatch) && ce.columns > 1) {
            const int cand = cur + dir * ce.columns;
            if (cand >= 0 && cand < n &&
                entries[static_cast<size_t>(cand)].kind == ce.kind &&
                entries[static_cast<size_t>(cand)].group == ce.group &&
                interactive(cand)) {
                next = cand;
            } else {
                // Jump cleanly out of the current grid row to the next/prev visual band.
                for (int i = cur + dir; i >= 0 && i < n; i += dir) {
                    if (!interactive(i)) continue;
                    const auto& target = entries[static_cast<size_t>(i)];
                    if ((dir > 0 && target.rect.t >= ce.rect.b - 1.f) ||
                        (dir < 0 && target.rect.b <= ce.rect.t + 1.f)) {
                        next = i;
                        break;
                    }
                }
                if (next < 0) {
                    next = (dir > 0) ? first_interactive() : step_linear(0, -1);
                }
            }
        } else {
            next = step_linear(cur, dir);
        }
        focus = next;
    }

    ensure_visible(focus);
    return focus;
}

void MenuPopup::render(Canvas& c, const Theme& t, bool) const {
    const bool is_dark = is_light_color(t.card) == false;
    c.fill(box(0.f, 0.f, w, h), t.card);

    bool has_check_col = false;
    for (const auto& entry : entries) {
        if (entry.kind == MenuEntryKind::Option && entry.checked) {
            has_check_col = true;
            break;
        }
    }

    const bool clipped = max_scroll > 0.f;
    if (clipped) {
        c.clip(box(2.f, 5.f, w - 4.f, h - 10.f));
    }

    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        const Rect r = offset_y(e.rect, -scroll_y);
        if (r.b < -4.f || r.t > h + 4.f) continue;

        const int idx = static_cast<int>(i);
        const bool is_hover = (hover == idx) && e.enabled;
        const bool is_press = (press == idx) && is_hover;
        const bool is_focus = (focus == idx) && keyboard && e.enabled;

        if (e.kind == MenuEntryKind::Header) {
            std::wstring_view right_meta = e.detail;
            // For the Swatch section header, show the hovered (or selected) color name live!
            if (e.group > 0) {
                if (hover >= 0 && static_cast<size_t>(hover) < entries.size() &&
                    entries[static_cast<size_t>(hover)].kind == MenuEntryKind::Swatch &&
                    entries[static_cast<size_t>(hover)].group == e.group) {
                    right_meta = entries[static_cast<size_t>(hover)].label;
                } else {
                    for (const auto& sw : entries) {
                        if (sw.kind == MenuEntryKind::Swatch && sw.group == e.group && sw.checked) {
                            right_meta = sw.label;
                            break;
                        }
                    }
                }
            }
            const float meta_w = right_meta.empty() ? 0.f : std::min(120.f, estimate_text(right_meta, 11.5f) + 8.f);
            c.text(e.label, box(r.l + 6.f, r.t, std::max(10.f, r.w() - 12.f - meta_w), r.h()),
                   11.5f, t.light, true, kLeft);
            if (!right_meta.empty()) {
                c.text(right_meta, box(r.r - meta_w - 6.f, r.t, meta_w, r.h()),
                       11.5f, t.accent, true, kRight);
            }
            continue;
        }

        if (e.kind == MenuEntryKind::Separator) {
            const float ly = (r.t + r.b) * 0.5f;
            c.line({r.l + 6.f, ly}, {r.r - 6.f, ly}, t.line, 1.f, 0.85f);
            continue;
        }

        if (e.kind == MenuEntryKind::Option) {
            if (e.checked) {
                c.fill(r, t.soft, 8.f);
                if (is_hover) {
                    c.fill(r, t.fg, 8.f, is_press ? 0.09f : 0.045f);
                }
                const float pill_h = std::min(18.f, r.h() - 14.f);
                c.fill(box(r.l + 3.5f, (r.t + r.b - pill_h) * 0.5f, 3.f, pill_h), t.accent, 1.5f);
            } else if (is_hover) {
                c.fill(r, e.danger ? t.danger_soft : t.surface, 8.f);
                if (is_press) {
                    c.fill(r, e.danger ? t.danger : t.fg, 8.f, 0.07f);
                }
            }
            if (is_focus) {
                c.border(box(r.l + 0.75f, r.t + 0.75f, r.w() - 1.5f, r.h() - 1.5f), t.accent, 8.f, 1.5f);
            }

            const Color text_color = e.danger ? t.danger : (e.checked ? t.accent : t.fg);
            const Color icon_color = e.danger ? t.danger : (e.checked ? t.accent : t.light);

            float x = r.l + 12.f;
            if (e.has_dot) {
                const float cy = (r.t + r.b) * 0.5f;
                c.circle({x + 7.5f, cy}, 6.5f, e.swatch);
                c.ring({x + 7.5f, cy}, 6.5f, is_dark ? 0xFFFFFFu : 0x000000u, 1.f, 0.25f);
                x += 24.f;
            } else if (e.icon != Icon::None) {
                const float side = 16.5f;
                c.icon(e.icon, box(x, (r.t + r.b - side) * 0.5f, side, side), icon_color);
                x += side + 9.f;
            }

            float right_edge = has_check_col ? (r.r - 30.f) : (r.r - 11.f);
            if (e.checked) {
                const float cs = 14.5f;
                c.icon(Icon::Check, box(r.r - 24.5f, (r.t + r.b - cs) * 0.5f, cs, cs), t.accent);
                right_edge = r.r - 30.f;
            } else if (e.trailing_chevron) {
                const float cs = 13.5f;
                c.icon(Icon::ChevronRight, box(r.r - 22.5f, (r.t + r.b - cs) * 0.5f, cs, cs), t.light);
                right_edge = r.r - 27.f;
            }

            if (!e.detail.empty()) {
                const float detail_w = std::min(154.f, estimate_text(e.detail, 12.f) + 14.f);
                c.text(e.detail, box(right_edge - detail_w, r.t, detail_w, r.h()),
                       12.f, e.checked ? t.accent : t.light, false, kRight, false, e.checked ? 0.88f : 1.f);
                right_edge -= detail_w + 8.f;
            }

            float label_right = right_edge;
            if (!e.badge.empty()) {
                const float badge_w = std::min(68.f, estimate_text(e.badge, 10.5f) + 14.f);
                const float est_label = estimate_text(e.label, 13.5f) + 8.f;
                const float max_bx = right_edge - badge_w;
                const float bx = std::min(x + est_label, max_bx);
                if (bx > x + 28.f && bx + badge_w <= right_edge + 0.5f) {
                    const Rect br = box(bx, (r.t + r.b - 19.f) * 0.5f, badge_w, 19.f);
                    c.fill(br, e.checked ? t.card : t.soft, 6.f);
                    if (e.checked) {
                        c.border(br, t.accent, 6.f, 1.f, 0.45f);
                    }
                    c.text(e.badge, br, 10.5f, t.accent, true, kCenter);
                    label_right = bx - 6.f;
                }
            }

            c.text(e.label, Rect{x, r.t, std::max(x + 12.f, label_right), r.b},
                   13.5f, text_color, e.checked, kLeft);

            if (!e.enabled) {
                c.fill(r, t.card, 8.f, 0.48f);
            }
            continue;
        }

        if (e.kind == MenuEntryKind::Chip) {
            if (e.checked) {
                c.fill(r, t.soft, 8.f);
                if (is_hover) {
                    c.fill(r, t.fg, 8.f, is_press ? 0.08f : 0.04f);
                }
                c.border(box(r.l + 0.75f, r.t + 0.75f, r.w() - 1.5f, r.h() - 1.5f),
                         t.accent, 8.f, 1.5f, 0.88f);
            } else {
                c.fill(r, t.surface, 8.f);
                if (is_hover) {
                    c.fill(r, t.fg, 8.f, is_press ? 0.11f : 0.055f);
                }
                c.border(box(r.l + 0.5f, r.t + 0.5f, r.w() - 1.f, r.h() - 1.f),
                         t.line, 8.f, 1.f, is_hover ? 1.f : 0.75f);
            }
            if (is_focus) {
                c.border(box(r.l + 0.75f, r.t + 0.75f, r.w() - 1.5f, r.h() - 1.5f), t.accent, 8.f, 1.75f);
            }

            const Color fg = e.checked ? t.accent : t.fg;
            if (e.preview_stroke > 0.f) {
                const float cx = (r.l + r.r) * 0.5f;
                const float dot_r = std::clamp(1.25f + std::sqrt(e.preview_stroke) * 0.86f, 1.8f, 5.6f);
                c.circle({cx, r.t + 12.5f}, dot_r, fg);
                c.text(e.label, box(r.l + 2.f, r.t + 20.5f, r.w() - 4.f, r.h() - 21.f),
                       11.5f, fg, e.checked, kCenter);
            } else {
                c.text(e.label, box(r.l + 4.f, r.t, r.w() - 8.f, r.h()),
                       12.5f, fg, e.checked, kCenter);
            }

            if (!e.enabled) {
                c.fill(r, t.card, 8.f, 0.48f);
            }
            continue;
        }

        if (e.kind == MenuEntryKind::Swatch) {
            if (is_hover) {
                c.fill(r, t.surface, 8.f);
                if (is_press) c.fill(r, t.fg, 8.f, 0.07f);
            }
            if (is_focus) {
                c.border(box(r.l + 0.75f, r.t + 0.75f, r.w() - 1.5f, r.h() - 1.5f), t.accent, 8.f, 1.5f);
            }
            const Point center{(r.l + r.r) * 0.5f, (r.t + r.b) * 0.5f};
            if (e.checked) {
                c.ring(center, 13.2f, t.accent, 2.f);
            }
            c.circle(center, 10.f, e.swatch);
            const bool light_swatch = is_light_color(e.swatch);
            const bool low_contrast = (!is_dark && light_swatch) || (is_dark && !light_swatch);
            c.ring(center, 10.f, is_dark ? 0xFFFFFFu : 0x000000u, 1.f, low_contrast ? 0.28f : 0.16f);
            if (e.checked) {
                const Color check_col = light_swatch ? 0x122831u : 0xFFFFFFu;
                c.icon(Icon::Check, box(center.x - 5.5f, center.y - 5.5f, 11.f, 11.f), check_col);
            }
            continue;
        }
    }

    if (clipped) {
        c.unclip();
        const float track_h = std::max(24.f, h - 16.f);
        const float thumb_h = std::max(24.f, track_h * (h / content_h));
        const float ratio = max_scroll > 0.f ? (scroll_y / max_scroll) : 0.f;
        const float thumb_y = 8.f + ratio * (track_h - thumb_h);
        c.fill(box(w - 5.5f, thumb_y, 3.5f, thumb_h), t.light, 1.75f, 0.45f);
    }

    // Crisp outer border flush with Windows 11 DWMWCP_ROUND (8 DIP) or sharp Win10 frame.
    c.border(box(0.5f, 0.5f, w - 1.f, h - 1.f), t.line, dwm_round ? 8.f : 0.f, 1.f);
}

}  // namespace sher::ui
