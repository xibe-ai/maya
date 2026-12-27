#pragma once
// maya/style/terminal_depth.hpp - does this terminal draw 24-bit colour?
//
// COLORTERM says so where it is set, and it does not cross ssh: the far side
// sees TERM=xterm-256color and nothing more. A truecolor terminal was then
// drawn in 256 colours with its own colours never measured, so under native
// nothing was tinted and every filled panel fell back to a frame.
//
// So a terminal whose environment claims nothing is ASKED, in the device's
// startup write (no extra round trip):
//
//   - measured: a colour only a 24-bit terminal keeps is set and the pen read
//     back (DECRQSS). xterm, kitty, foot, WezTerm, Windows Terminal and mintty
//     answer with the colour in it.
//   - inferred: it has synchronized output (DECRQM 2026). Every terminal that
//     does draws 24-bit colour (VTE, xterm.js, iTerm2, Alacritty, Ghostty),
//     and several of those answer no DECRQSS, or a constant one.
//
// Neither answer: nothing changes. The answer counts only when the device
// asked, and it asks only where detection was left to guess: never past an
// override (MAYA_COLOR, NO_COLOR, TERM=dumb).
//
// Like the colours (terminal_colors.hpp) an answer is taken whenever it
// arrives, so one that missed the startup window (a slow ssh hop) still
// lands; it bumps the same generation, which re-themes and repaints.

#include <algorithm>
#include <cstdint>
#include <string_view>

#include "terminal_colors.hpp"

namespace maya::theme {

enum class DepthAnswer : std::uint8_t {
    Unasked,     // the environment decided; nothing was asked
    Asked,       // asked, and so far it has not said 24-bit
    Truecolor,   // asked, and it said so
};
namespace detail {
// (Read and written where the colours are: the thread that owns the terminal.)
inline DepthAnswer& terminal_depth_slot() noexcept {
    static DepthAnswer d = DepthAnswer::Unasked;
    return d;
}
}  // namespace detail

[[nodiscard]] inline DepthAnswer terminal_depth() noexcept { return detail::terminal_depth_slot(); }
/// The terminal said it draws 24-bit colour (and was asked).
[[nodiscard]] inline bool terminal_truecolor() noexcept { return terminal_depth() == DepthAnswer::Truecolor; }

/// The device sent terminal_depth_query.
inline void set_terminal_depth_asked() noexcept {
    if (auto& d = detail::terminal_depth_slot(); d == DepthAnswer::Unasked) d = DepthAnswer::Asked;
}
/// Its answer said 24-bit. Nothing unless it was asked: an answer nobody
/// asked for (a child's query, a paste) never overrules the environment.
inline void set_terminal_truecolor() noexcept {
    auto& d = detail::terminal_depth_slot();
    if (d != DepthAnswer::Asked) return;
    d = DepthAnswer::Truecolor;
    ++detail::terminal_colors_slot().generation;
}
/// Forget the answer (tests; a host that re-probes).
inline void clear_terminal_depth() noexcept { detail::terminal_depth_slot() = DepthAnswer::Unasked; }

/// The question. The pen is set between a cursor save and its restore
/// (DECSC keeps the pen too), so it is as it was after, even in a terminal
/// that read `48;2;1;2;3` as five attributes. Then: do you know mode 2026.
inline constexpr std::string_view terminal_depth_query = "\x1b" "7\x1b[48;2;1;2;3m\x1bP$qm\x1b\\\x1b" "8\x1b[?2026$p";

/// A DECRQSS answer's body (`1$r ... m`, between DCS and ST) with that colour
/// in it, however the terminal spells one (48;2;1;2;3, 48:2:1:2:3,
/// 48:2::1:2:3). A terminal that kept the nearest of its 256 says `48;5;n`.
[[nodiscard]] constexpr bool says_truecolor(std::string_view body) noexcept {
    if (!body.starts_with("1$r") || !body.ends_with('m')) return false;
    body.remove_prefix(3);
    body.remove_suffix(1);
    constexpr std::string_view want[] = {"48", "2", "1", "2", "3"};
    std::size_t at = 0;   // parameters of `want` matched so far
    while (!body.empty()) {
        const std::size_t end = std::min(body.find_first_of(";:"), body.size());
        const std::string_view p = body.substr(0, end);
        body.remove_prefix(std::min(end + 1, body.size()));
        if (p.empty()) continue;   // 48:2::1:2:3 has an empty colourspace
        at = p == want[at] ? at + 1 : p == want[0] ? 1 : 0;
        if (at == 5) return true;
    }
    return false;
}

/// A DECRPM report (`?2026;Ps$y`, the CSI's body with its final byte) saying
/// the terminal has synchronized output: set, reset, or always set.
[[nodiscard]] constexpr bool says_synchronized(std::string_view report) noexcept {
    return report.size() == 9 && report.starts_with("?2026;") && report.ends_with("$y")
        && report[6] >= '1' && report[6] <= '3';
}

}  // namespace maya::theme
