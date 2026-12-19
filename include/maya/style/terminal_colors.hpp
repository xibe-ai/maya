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
//
// The answer is kept current, not just read once. The terminal may change
// its colours under a running program (a light/dark switch, a theme picked
// in its settings, `kitten themes`), so maya also:
//   - turns on colour-scheme reports (DEC mode 2031: kitty, Ghostty,
//     contour, hand, ...) and asks again when one arrives (CSI ? 997 ; n);
//   - asks again when the window regains focus, for terminals without 2031
//     (xterm, foot, WezTerm, Alacritty), since a theme is usually changed
//     from somewhere else;
//   - takes a colour reply at any time, so one that missed the startup
//     window (a slow ssh hop) still lands.
// Only a reply that differs bumps `generation`, and a bump re-themes and
// repaints (Screen), so asking again is free when nothing changed.

#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "color.hpp"

namespace maya::theme {

struct TerminalColors {
    bool     have_fgbg = false;
    LitColor fg = LitColor::rgb(0, 0, 0), bg = LitColor::rgb(0, 0, 0);
    std::uint16_t have_palette = 0;           // bit i = palette[i] known
    LitColor palette[16]{};
    bool     have_fg = false, have_bg = false; // each half of have_fgbg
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

// From the device's probe at startup, and from any later reply. A value the
// terminal already reported is not news: generation moves only on a change.
inline void set_terminal_colors(LitColor fg, LitColor bg) noexcept {
    auto& tc = detail::terminal_colors_slot();
    if (tc.have_fgbg && tc.fg == fg && tc.bg == bg) return;
    tc.fg = fg; tc.bg = bg; tc.have_fgbg = true; ++tc.generation;
    tc.have_fg = tc.have_bg = true;
}
inline void set_terminal_fg(LitColor fg) noexcept {
    auto& tc = detail::terminal_colors_slot();
    if (tc.have_fg && tc.fg == fg) return;
    tc.fg = fg; tc.have_fg = true;
    tc.have_fgbg = tc.have_fg && tc.have_bg;
    ++tc.generation;
}
inline void set_terminal_bg(LitColor bg) noexcept {
    auto& tc = detail::terminal_colors_slot();
    if (tc.have_bg && tc.bg == bg) return;
    tc.bg = bg; tc.have_bg = true;
    tc.have_fgbg = tc.have_fg && tc.have_bg;
    ++tc.generation;
}
inline void set_terminal_palette(int index, LitColor rgb) noexcept {
    if (index < 0 || index > 15) return;
    auto& tc = detail::terminal_colors_slot();
    if ((tc.have_palette & (1u << index)) && tc.palette[index] == rgb) return;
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

// Did the terminal ever answer? (Then it is worth asking again later.)
[[nodiscard]] inline bool terminal_answered() noexcept {
    const auto& tc = terminal_colors();
    return tc.have_fg || tc.have_bg || tc.have_palette != 0;
}

// The question: foreground, background and the 16-colour palette, each
// ST-terminated. No fence: replies are taken whenever they arrive.
[[nodiscard]] inline const std::string& terminal_colors_query() {
    static const std::string q = [] {
        std::string s = "\x1b]10;?\x1b\\\x1b]11;?\x1b\\";
        for (int k = 0; k < 16; ++k) s += "\x1b]4;" + std::to_string(k) + ";?\x1b\\";
        return s;
    }();
    return q;
}

// An XParseColor spec as terminals report it: `rgb:R/G/B` with 1-4 hex
// digits per channel (scaled to 8 bits), or `#RGB`, `#RRGGBB`,
// `#RRRGGGBBB`, `#RRRRGGGGBBBB`. Nothing for anything else.
[[nodiscard]] inline std::optional<LitColor> parse_color_spec(std::string_view s) noexcept {
    auto hex = [](char x) -> int {
        if (x >= '0' && x <= '9') return x - '0';
        const char l = static_cast<char>(std::tolower(static_cast<unsigned char>(x)));
        return (l >= 'a' && l <= 'f') ? l - 'a' + 10 : -1;
    };
    auto scale = [&](std::string_view d) -> int {   // n hex digits -> 0..255
        if (d.empty() || d.size() > 4) return -1;
        int v = 0;
        for (char x : d) { const int h = hex(x); if (h < 0) return -1; v = v * 16 + h; }
        const int max = (1 << (4 * static_cast<int>(d.size()))) - 1;
        return (v * 255 + max / 2) / max;
    };
    int ch[3];
    if (s.substr(0, 4) == "rgb:") {
        s.remove_prefix(4);
        for (int c = 0; c < 3; ++c) {
            const auto slash = c < 2 ? s.find('/') : s.size();
            if (slash == std::string_view::npos) return std::nullopt;
            if ((ch[c] = scale(s.substr(0, slash))) < 0) return std::nullopt;
            s.remove_prefix(c < 2 ? slash + 1 : slash);
        }
    } else if (!s.empty() && s[0] == '#' && (s.size() - 1) % 3 == 0 && s.size() > 1) {
        const std::size_t n = (s.size() - 1) / 3;
        for (int c = 0; c < 3; ++c)
            if ((ch[c] = scale(s.substr(1 + n * static_cast<std::size_t>(c), n))) < 0) return std::nullopt;
    } else {
        return std::nullopt;
    }
    return LitColor::rgb(static_cast<std::uint8_t>(ch[0]), static_cast<std::uint8_t>(ch[1]),
                         static_cast<std::uint8_t>(ch[2]));
}

// An OSC colour reply's body (terminator and `ESC ]` stripped):
// `10;<spec>`, `11;<spec>` or `4;<n>;<spec>`. Applied when it parses; true
// when the body was a colour reply at all (taken, even if malformed).
inline bool take_color_reply(std::string_view body) noexcept {
    auto num = [](std::string_view& b) -> int {
        int v = 0, n = 0;
        while (!b.empty() && b[0] >= '0' && b[0] <= '9' && n < 4) { v = v * 10 + (b[0] - '0'); b.remove_prefix(1); ++n; }
        if (n == 0 || b.empty() || b[0] != ';') return -1;
        b.remove_prefix(1);
        return v;
    };
    std::string_view b = body;
    const int ps = num(b);
    if (ps == 10 || ps == 11) {
        if (b == "?") return true;            // our own query echoed back
        if (auto c = parse_color_spec(b)) (ps == 10 ? set_terminal_fg : set_terminal_bg)(*c);
        return true;
    }
    if (ps == 4) {
        const int k = num(b);
        if (k < 0) return true;
        if (b == "?") return true;
        if (auto c = parse_color_spec(b); c && k < 16) set_terminal_palette(k, *c);
        return true;
    }
    return false;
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
