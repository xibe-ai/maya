#pragma once
// maya::AgentWindow — a subagent's conversation in a framed window floating
// over the bottom of the main transcript.
//
//   ╭─ ◆ explorer · Map the auth flow ───────────── ● working · 1m 12s ─╮
//   │ ❯ You                                                              │
//   │ map the auth flow                                                  │
//   │                                                                    │
//   │ ◆ Sonnet 5.5                                                       │
//   │   ▸ Read  src/auth/session.cpp                                     │
//   │ ↑↓ scroll · type to message · esc back          ↑ 120 earlier rows │
//   ╰────────────────────────────────────────────────────────────────────╯
//
// It sits in AppLayout's above_composer slot with above_composer_fill: it
// takes every row the live frame has above the composer and never a row of
// its own (with above_composer_covers it takes the composer's rows too). So
// going inside an agent and coming back changes nothing about the frame's
// height, and nothing of the agent ever reaches the terminal's scrollback,
// which stays the main conversation's, in order. The agent's history lives
// here instead: the window shows its newest rows and scrolls up through the
// rest (Scroll::up, rows above the bottom).
//
// The rows are the host's conversation rows (the same turns, cards and
// replies the main thread draws), laid out at the window's inner width.

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "../../dsl.hpp"
#include "../../element/builder.hpp"
#include "../../style/border.hpp"
#include "../../style/color.hpp"
#include "../../style/theme.hpp"
#include "agent_window_scroll.hpp"
#include "look.hpp"

namespace maya {

struct AgentWindow {
    // Scroll position, kept by the host across frames and written back at
    // paint (the window is the one that knows its height and content).
    using Scroll = AgentWindowScroll;

    struct Config {
        std::string          label;    // top border, left: "◆ explorer · Map the auth flow"
        std::string          state;    // top border, right: "● working · 1m 12s"
        // Footer row: the keys ("↑↓ scroll · type to message · esc back"),
        // and on its right where you are ("↑ 120 earlier rows"). Off: no
        // footer, and the position rides the top border instead.
        bool                 keys = false;
        // What typing does, for the footer ("message", "carry it on").
        // Empty: typing does nothing, so the footer doesn't offer it.
        std::string          write;
        // One more key the host offers here ("ctrl+b background"). Empty: none.
        std::string          also;
        Color                frame = Color::slot(ThemeSlot::Accent);
        std::vector<Element> rows;     // the conversation, top to bottom
        Scroll*              scroll = nullptr;
    };

    Config cfg;

    operator Element() const { return build(); }

    [[nodiscard]] Element build() const {
        return detail::fill([c = cfg](int w, int h) -> Element { return draw(c, w, h); },
                            /*min_w=*/0, /*min_h=*/3);
    }

    // The window at exactly w x h. Public for tests.
    [[nodiscard]] static Element draw(const Config& c, int w, int h) {
        h = std::max(3, h);
        const int inner_w = std::max(1, w - 4);   // borders + one column of padding a side
        const bool footer = c.keys && h >= 5;
        const int body_h  = h - 2 - (footer ? 1 : 0);

        auto content = detail::vstack().shrink(0.0f)(c.rows);
        const int total = measure_element(content, inner_w).height.value;
        const int max_up = std::max(0, total - body_h);

        int up = c.scroll ? c.scroll->up : 0;
        // Scrolled up while the agent writes: keep the rows being read still,
        // not the distance from a bottom that keeps moving.
        if (c.scroll && up > 0 && c.scroll->total > 0 && total > c.scroll->total)
            up += total - c.scroll->total;
        up = std::clamp(up, 0, max_up);
        if (c.scroll) {
            c.scroll->up    = up;
            c.scroll->total = total;
            c.scroll->max   = max_up;
            c.scroll->page  = std::max(1, body_h - 2);
        }

        auto body = detail::vstack()
            .height(Dimension::fixed(body_h))
            .overflow(Overflow::Hidden)(std::move(content));
        if (auto* bx = as_box(body)) bx->layout.scroll_y = max_up - up;

        auto rows_word = [](int n, const char* one, const char* many) {
            return std::to_string(n) + " " + (n == 1 ? one : many);
        };
        std::string right = c.state;
        std::vector<Element> foot;
        if (footer) {
            using namespace dsl;
            std::string where;
            if (up > 0)
                where = std::string{"\xe2\x86\x93 "} + rows_word(up, "newer row", "newer rows");   // ↓
            else if (max_up > 0)
                where = std::string{"\xe2\x86\x91 "} + rows_word(max_up, "earlier row", "earlier rows");   // ↑
            const Style dim = Style{}.with_fg(Color::slot(ThemeSlot::Muted));
            const std::string hint = std::string{"\xe2\x86\x91\xe2\x86\x93 scroll"}   // ↑↓
                + (c.write.empty() ? "" : " \xc2\xb7 type to " + c.write)
                + (c.also.empty() ? "" : " \xc2\xb7 " + c.also)
                + " \xc2\xb7 esc back";
            foot.push_back(detail::hstack().width(Dimension::percent(100))(
                text(hint, dim) | clip | grow(1.0f) | shrink(1.0f),
                text(where, up > 0 ? Style{}.with_fg(c.frame) : dim)).build()
                | height(1) | overflow(Overflow::Hidden));
        } else if (up > 0) {
            right += (right.empty() ? "" : "  ") + std::string{"\xe2\x86\x93 "}   // ↓
                   + std::to_string(up) + (up == 1 ? " newer row" : " newer rows") + " \xc2\xb7 PgDn";
        } else if (max_up > 0) {
            right += (right.empty() ? "" : "  ") + std::string{"\xe2\x86\x91 PgUp"};   // ↑
        }

        auto box = detail::vstack()
            .border(look::shape().frame)
            .border_color(c.frame)
            .padding(0, 1)
            .bg(theme::live().background)
            .height(Dimension::fixed(h))
            .min_height(Dimension::fixed(h))
            .shrink(0.0f);
        if (!c.label.empty())
            box.border_text(" " + c.label + " ", BorderTextPos::Top, BorderTextAlign::Start);
        if (!right.empty())
            box.border_text_end(" " + right + " ", BorderTextPos::Top, BorderTextAlign::End);
        if (footer) return box(std::move(body), std::move(foot.front()));
        return box(std::move(body));
    }
};

}  // namespace maya
