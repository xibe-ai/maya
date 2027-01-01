#pragma once
// maya/element/picture.hpp — a picture file's pixels as an element.
//
//     auto p = graphics::make(pixmap, 40, 12, graphics::cell_pixels(), ground, graphics::support());
//     view:  picture(p) | width(p->cols) | height(p->rows)
//
// Drawn by the terminal itself where it can (terminal/graphics.hpp), in blocks
// elsewhere. pixels() is the other one: an Image a program computes each frame.

#include <algorithm>
#include <memory>
#include <utility>

#include "../render/canvas.hpp"
#include "../terminal/graphics.hpp"
#include "builder.hpp"

namespace maya {

namespace detail {

/// The cells of `p` from its row `top` and column `left` on, in the w x h cells at (x0, y0).
inline void paint_picture(Canvas& c, const std::shared_ptr<const graphics::Picture>& p, Style base, int top, int left, int x0, int y0, int w, int h) {
    if (!p) return;
    StylePool& pool = *c.style_pool();
    const auto color = [](std::uint32_t v) {
        return Color::rgb(static_cast<std::uint8_t>(v >> 16 & 255), static_cast<std::uint8_t>(v >> 8 & 255), static_cast<std::uint8_t>(v & 255));
    };
    w = std::min(w, p->cols - left);
    h = std::min(h, p->rows - top);
    if (w <= 0 || h <= 0) return;
    if (p->id != 0) {
        auto& shown = graphics::detail::painted();
        if (std::ranges::find(shown, p) == shown.end()) shown.push_back(p);
        const auto style = pool.intern(base.with_fg(color(p->id)));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) c.set(x0 + x, y0 + y, graphics::placeholder(top + y, left + x), style);
        return;
    }
    const graphics::Block* was = nullptr;
    std::uint16_t style = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const auto& b = p->blocks[static_cast<std::size_t>(top + y) * static_cast<std::size_t>(p->cols) + static_cast<std::size_t>(left + x)];
            if (!was || was->fg != b.fg || was->bg != b.bg || (was->ch == U' ') != (b.ch == U' ')) {
                const Style on = Style{}.with_bg(color(b.bg));
                style = pool.intern(b.ch == U' ' ? on : on.with_fg(color(b.fg)));
            }
            was = &b;
            c.set(x0 + x, y0 + y, b.ch, style);
        }
}

}  // namespace detail

/// `p`, or the part of it from row `top` and column `left` on. `base` is what
/// is behind its clear pixels. It fills the slot it gets; give it p->cols by p->rows.
[[nodiscard]] inline auto picture(std::shared_ptr<const graphics::Picture> p, Style base = {}, int top = 0, int left = 0) -> ComponentBuilder {
    return detail::paint([p = std::move(p), base, top, left](Canvas& c, int x, int y, int w, int h) {
        detail::paint_picture(c, p, base, top, left, x, y, w, h);
    });
}

}  // namespace maya
