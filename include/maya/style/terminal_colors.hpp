#pragma once
// maya: the terminal's own colours, as it reported them.
//
// theme::native states no RGB: text and background are "the terminal's
// default" and hues are ANSI palette entries, so nothing can be mixed from
// them (tinted bands, panels, gradients, fades). At startup maya asks the
// terminal for its foreground, background and 16-colour palette (OSC 10,
// 11, 4) in the same round-trip it already makes. When the terminal
// answers, measure() turns those into real RGB; when it doesn't, measure()
// stays honest and returns the colour unmeasured.
//
// Its own header (only color.hpp beneath it) so the blend itself,
// anim::lerp, can measure without pulling in the whole theme.

#include <cstdint>

#include "color.hpp"

namespace maya::theme {

struct TerminalColors {
    bool     have_fgbg = false;
    LitColor fg = LitColor::rgb(0, 0, 0), bg = LitColor::rgb(0, 0, 0);
    std::uint16_t have_palette = 0;           // bit i = palette[i] known
    LitColor palette[16]{};
    // Bumped on every change, so a theme completed against an older answer
    // (completed() memoises) is recomputed rather than served stale.
    std::uint32_t generation = 0;
};
namespace detail {
inline TerminalColors& terminal_colors_slot() noexcept {
    static TerminalColors tc;
    return tc;
}
}  // namespace detail

// Set once at startup, from the device's probe, before the first frame.
inline void set_terminal_colors(LitColor fg, LitColor bg) noexcept {
    auto& tc = detail::terminal_colors_slot();
    tc.fg = fg; tc.bg = bg; tc.have_fgbg = true; ++tc.generation;
}
inline void set_terminal_palette(int index, LitColor rgb) noexcept {
    if (index < 0 || index > 15) return;
    auto& tc = detail::terminal_colors_slot();
    tc.palette[index] = rgb;
    tc.have_palette = static_cast<std::uint16_t>(tc.have_palette | (1u << index));
    ++tc.generation;
}
// Forget everything the terminal reported (tests; a host that re-probes).
inline void clear_terminal_colors() noexcept {
    auto& tc = detail::terminal_colors_slot();
    const std::uint32_t g = tc.generation + 1;
    tc = TerminalColors{};
    tc.generation = g;
}
[[nodiscard]] inline const TerminalColors& terminal_colors() noexcept {
    return detail::terminal_colors_slot();
}

// `c` as real RGB, or `c` unchanged when that isn't known. `as_bg` picks
// which default a Default colour means (the canvas or the ink). A faint
// colour (LitColor::faint) is the terminal's own dimming, whose amount is
// the terminal's to choose: it is not measured.
[[nodiscard]] inline LitColor measure(LitColor c, bool as_bg = false) noexcept {
    if (c.has_channels() || c.is_faint()) return c;
    const auto& tc = terminal_colors();
    if (c.kind() == ColorKind::Default)
        return tc.have_fgbg ? (as_bg ? tc.bg : tc.fg) : c;
    if (c.kind() == ColorKind::Named && c.index() < 16
        && (tc.have_palette & (1u << c.index())))
        return tc.palette[c.index()];
    if (c.kind() == ColorKind::Indexed) {
        if (c.index() < 16)
            return (tc.have_palette & (1u << c.index())) ? tc.palette[c.index()] : c;
        return tc.have_fgbg ? c.to_rgb() : c;   // 16-255: the xterm cube and grey ramp, once the terminal answered
    }
    return c;
}

}  // namespace maya::theme
