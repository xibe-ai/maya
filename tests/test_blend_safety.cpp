// blend_safety_test — arithmetic never runs on a colour that has no numbers.
//
// ── The bug this exists to prevent ──────────────────────────────────────
//
// A LitColor is PAINTABLE, not necessarily NUMERIC. Four of its five kinds
// carry no channels:
//
//     Rgb        r/g/b are channels           — arithmetic is meaningful
//     Named      r is a PALETTE INDEX, g/b 0  — arithmetic is nonsense
//     Indexed    r is a PALETTE INDEX, g/b 0  — arithmetic is nonsense
//     Default    nothing at all (SGR 39/49)   — arithmetic is nonsense
//     Unset      nothing at all               — arithmetic is nonsense
//
// The Res::Sym/Res::Lit split made `Slot -> channels` unrepresentable. It
// did NOT close Named/Default -> channels, because r()/g()/b() are gated on
// Res::Lit only. So every blend helper happily read a palette index as a
// red channel:
//
//     bright_black -> Named(8) -> lerp -> rgb(8,0,0) -> "38;2;8;0;0"
//
// which is xibe #45: reasoning blocks painted near-black on a black
// terminal, invisible but selectable. It was reported against the reasoning
// widget, but nothing about it was specific to reasoning — it was reachable
// from lerp(), the gradients and the colour springs, i.e. anywhere maya
// fades anything.
//
// ── Why theme::native is the canary ─────────────────────────────────────
//
// `native` is the ONLY built-in theme that states Named/Default slots, and
// it does so deliberately: that is how the user's own palette, already
// contrast-checked by them, reaches the screen. So native is simultaneously
// the theme most likely to break under a blend and the one least likely to
// be noticed breaking, because every developer runs a scheme.
//
// ── The invariant ───────────────────────────────────────────────────────
//
// An effect that cannot be computed must become NO EFFECT, never a computed
// wrong answer. Concretely: a blend with a channel-less endpoint returns one
// of its endpoints unchanged, or (toward the canvas) the terminal's own
// faint of it. It CAN be computed once the terminal has reported its
// colours (OSC 10/11/4): then the ends are measured and blended for real.
#include <maya/maya.hpp>
#include <maya/widget/gradient.hpp>
#include <maya/widget/xibe/thinking.hpp>
#undef NDEBUG
#include "agtest.hpp"

#include <cassert>
#include <print>
#include <string>
#include <vector>

using namespace maya;

namespace {

// Every kind that carries no channels, with a name for the failure message.
struct Channelless { const char* name; LitColor c; };

std::vector<Channelless> channelless_colors() {
    return {
        {"Default",      LitColor::default_color()},
        {"Named(black)", LitColor::black()},
        {"Named(br_blk)",LitColor::bright_black()},
        {"Named(red)",   LitColor::red()},
        {"Named(white)", LitColor::white()},
        {"Indexed(8)",   LitColor::indexed(8)},
        {"Indexed(240)", LitColor::indexed(240)},
    };
}

// An endpoint is "preserved" when the blend handed back one of its inputs
// verbatim — kind AND payload. Comparing the emitted SGR is the honest
// check: that is the byte sequence the terminal actually receives.
bool same_color(LitColor a, LitColor b) {
    return a.kind() == b.kind() && a.fg_sgr() == b.fg_sgr();
}

} // namespace

TEST_CASE("blend safety: has_channels is exactly the Rgb kind") {
    CHECK(LitColor::rgb(1, 2, 3).has_channels());
    CHECK(LitColor::hex(0x282A36).has_channels());
    for (const auto& [name, c] : channelless_colors())
        CHECK(!c.has_channels(), "%s must report no channels", name);
    CHECK(!LitColor{}.has_channels(), "a default-constructed colour has none");
}

TEST_CASE("blend safety: lerp never fabricates channels") {
    // The exact #45 reproduction, as a value: bright_black must never
    // become rgb(8,0,0) — nor anything else with an r of 8 and no g/b.
    const LitColor muted = LitColor::bright_black();
    for (double t : {0.0, 0.25, 0.5, 0.75, 1.0}) {
        const LitColor got = anim::lerp(muted, muted, t);
        CHECK(got.kind() != ColorKind::Rgb,
              "lerp(bright_black, bright_black, %.2f) fabricated an Rgb triple "
              "— this is xibe #45", t);
        CHECK(same_color(got, muted),
              "a flat blend must be the identity, got SGR '%s' want '%s'",
              got.fg_sgr().c_str(), muted.fg_sgr().c_str());
    }

    // Mixed pairs: one channel-less endpoint poisons the blend, so the
    // result must snap to an endpoint rather than interpolate.
    const LitColor rgb = LitColor::rgb(200, 180, 255);
    for (const auto& [name, c] : channelless_colors()) {
        for (double t : {0.0, 0.3, 0.7, 1.0}) {
            const LitColor a = anim::lerp(c, rgb, t);
            CHECK(same_color(a, c) || same_color(a, rgb),
                  "lerp(%s, rgb, %.2f) invented a colour: SGR '%s'",
                  name, t, a.fg_sgr().c_str());
            const LitColor b = anim::lerp(rgb, c, t);
            CHECK(same_color(b, c) || same_color(b, rgb),
                  "lerp(rgb, %s, %.2f) invented a colour: SGR '%s'",
                  name, t, b.fg_sgr().c_str());
        }
    }

    // Two genuine Rgb endpoints must still interpolate — the guard must not
    // have turned every fade into a snap.
    const LitColor mid = anim::lerp(LitColor::rgb(0, 0, 0),
                                    LitColor::rgb(100, 200, 40), 0.5);
    CHECK(mid.kind() == ColorKind::Rgb);
    // An OKLab blend: strictly between the ends, never a snap to either.
    CHECK(mid.r() > 0 && mid.r() < 100 && mid.g() > 0 && mid.g() < 200 && mid.b() < 40,
          "real blends must still blend, got rgb(%d,%d,%d)",
          mid.r(), mid.g(), mid.b());
}

TEST_CASE("blend safety: darken/lighten leave channel-less colours alone") {
    for (const auto& [name, c] : channelless_colors()) {
        CHECK(same_color(c.darken(0.45f), c),  "darken mutated %s",  name);
        CHECK(same_color(c.lighten(0.45f), c), "lighten mutated %s", name);
    }
}

TEST_CASE("blend safety: gradients never fabricate channels") {
    for (const auto& [name, c] : channelless_colors()) {
        const Gradient g{{c, LitColor::rgb(200, 180, 255)}};
        for (float t : {0.0f, 0.4f, 0.6f, 1.0f}) {
            const LitColor got = g.at(t);
            CHECK(got.kind() == ColorKind::Rgb || same_color(got, c),
                  "Gradient::at(%.2f) over %s invented a colour: SGR '%s'",
                  t, name, got.fg_sgr().c_str());
        }
    }
}

// ── The end-to-end guard ────────────────────────────────────────────────
//
// The three tests above check the helpers in isolation. This one checks the
// PROPERTY that actually matters to a user, across every slot of the theme
// that is most exposed to it: after resolving and blending, is the result
// still something the terminal will render as the user's own colour?
//
// Under native every slot is Named or Default, so the answer must be that
// no blend of any slot with any other ever yields an Rgb triple. That is a
// stronger and much cheaper statement than a WCAG contrast sweep, and it is
// the exact statement #45 violated.
TEST_CASE("blend safety: theme::native survives every pairwise blend") {
    const Theme& th = theme::native;
    std::vector<std::string> offenders;

    for (std::size_t i = 0; i < kThemeSlotCount; ++i) {
        const auto si = static_cast<ThemeSlot>(i);
        const LitColor a = th.resolve(Color::slot(si));
        const std::string ni{slot_field_name(si)};

        CHECK(!a.has_channels(),
              "native slot '%s' resolved to an Rgb triple — native must state "
              "only Named/Default so the user's palette shows through",
              ni.c_str());

        for (std::size_t j = 0; j < kThemeSlotCount; ++j) {
            const auto sj = static_cast<ThemeSlot>(j);
            const LitColor b = th.resolve(Color::slot(sj));
            for (double t : {0.0, 0.5, 1.0}) {
                const LitColor got = anim::lerp(a, b, t);
                if (got.kind() == ColorKind::Rgb)
                    offenders.push_back(ni + " x "
                                        + std::string(slot_field_name(sj))
                                        + " -> " + got.fg_sgr());
            }
        }
    }

    if (!offenders.empty()) {
        std::println("{} native slot blend(s) fabricated an RGB triple:",
                     offenders.size());
        for (std::size_t i = 0; i < offenders.size() && i < 20; ++i)
            std::println("   {}", offenders[i]);
        std::println("\nA blend against a channel-less colour must return an");
        std::println("endpoint, not arithmetic on a palette index. See");
        std::println("BasicColor::has_channels() and anim::lerp().");
    }
    CHECK(offenders.empty());
}

// ── Measured: the terminal told us its colours ──────────────────────────
//
// Under native a fade used to snap, so a graph's depth, a faded sparkline or
// a tinted band was simply not drawn. When the terminal answers OSC 10/11/4
// (maya asks at startup) the ends are its real colours and the blend is a
// real one -- made of the user's palette, not maya's idea of it.
TEST_CASE("blend safety: a measured terminal blends native colours for real") {
    theme::clear_terminal_colors();
    theme::set_terminal_colors(LitColor::rgb(220, 220, 220), LitColor::rgb(20, 20, 30));
    theme::set_terminal_palette(2, LitColor::rgb(80, 200, 120));   // the user's green
    const LitColor green = LitColor::green();
    const LitColor canvas = LitColor::default_color();
    const LitColor mid = anim::lerp(green, canvas, 0.5);
    CHECK(mid.kind() == ColorKind::Rgb, "a measured fade is a real colour");
    CHECK(mid.g() < 200 && mid.g() > 20 && mid.r() >= 20 && mid.r() < 80,
          "between the user's green and the reported canvas, got rgb(%d,%d,%d)", mid.r(), mid.g(), mid.b());
    const LitColor deeper = anim::lerp(green, canvas, 0.8);
    CHECK(deeper.g() < mid.g(), "a deeper fade is darker: a gradient, not a step");
    CHECK(same_color(anim::lerp(green, canvas, 0.0), green) && same_color(anim::lerp(green, canvas, 1.0), canvas),
          "the ends stay the terminal's own named colours");
    // unreported slots still have no numbers: no invented blend
    const LitColor red_mix = anim::lerp(LitColor::red(), LitColor::rgb(0, 0, 0), 0.5);
    CHECK(red_mix.kind() != ColorKind::Rgb || same_color(red_mix, LitColor::rgb(0, 0, 0)),
          "an unreported palette slot is never guessed");
    theme::clear_terminal_colors();
}

// ── A gradient is one ramp, ends included ───────────────────────────────
//
// Named ends beside RGB middles split as soon as the terminal draws a named
// colour differently from what it reported: bold-as-bright drew a bold
// magenta->blue ramp bright at both ends and dim between (rb's header).
TEST_CASE("blend safety: a measured gradient draws every stop from the numbers") {
    theme::clear_terminal_colors();
    theme::set_terminal_colors(LitColor::rgb(220, 220, 220), LitColor::rgb(20, 20, 30));
    theme::set_terminal_palette(4, LitColor::rgb(97, 175, 239));
    theme::set_terminal_palette(5, LitColor::rgb(198, 120, 221));
    const auto g = Gradient::two(LitColor::magenta(), LitColor::blue());
    CHECK(same_color(g.at(0.0f), LitColor::rgb(198, 120, 221)), "t=0 is the measured magenta");
    CHECK(same_color(g.at(1.0f), LitColor::rgb(97, 175, 239)), "t=1 is the measured blue");
    const LitColor mid = g.at(0.5f);
    CHECK(mid.kind() == ColorKind::Rgb && mid.r() > 97 && mid.r() < 198, "the middle is between them");
    theme::clear_terminal_colors();
    CHECK(same_color(Gradient::two(LitColor::magenta(), LitColor::blue()).at(0.2f), LitColor::magenta()),
          "unmeasured, the stops snap (no invented palette)");
}

// ── dim reaches the screen ──────────────────────────────────────────────
//
// Style::dim was dropped on the wire (a bare SGR 2 vanished dark inks on
// Windows Terminal), so every soft label, hint and context line in xibe drew
// at full strength. It is drawn in the ink now: measured, a blend toward the
// ground that keeps 3:1; unmeasured, the colour's own faint (SGR 2).
TEST_CASE("blend safety: dim is drawn, measured or as the terminal's faint") {
    if (terminal_color_level() < 3) return;   // the depth is the environment's
    theme::set_live(theme::native);
    theme::clear_terminal_colors();
    theme::set_terminal_colors(LitColor::rgb(220, 220, 220), LitColor::rgb(20, 20, 30));
    StylePool pool;
    (void)pool.retheme();
    const auto id = pool.intern(Style{}.with_dim());
    const std::string on = std::string{pool.sgr(id)};
    CHECK(on.find("38;2;") != std::string::npos, "measured: dim ink is a real colour, got %s", on.c_str());
    unsigned r = 0, g = 0, b = 0;
    (void)std::sscanf(on.c_str() + on.find("38;2;") + 5, "%u;%u;%u", &r, &g, &b);
    CHECK(r < 220 && r > 20, "between the ink and the canvas, got %u", r);
    CHECK(oklab::contrast(LitColor::rgb(static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b)),
                          LitColor::rgb(20, 20, 30)) >= 2.95, "and still readable (3:1)");
    theme::clear_terminal_colors();
    (void)pool.retheme();
    const std::string off = std::string{pool.sgr(id)};
    CHECK(off.find("2;39") != std::string::npos, "unmeasured: the terminal's own faint, got %s", off.c_str());
}

// ── dim recedes even a quiet ink ────────────────────────────────────────
//
// The floor used to be min(3:1, the ink's own contrast), so any ink already
// under 3:1 -- native's muted, a palette's bright black at ~2.6:1 -- was
// pushed straight back to where it started: muted + dim drew exactly as
// muted, and the thinking tape's noise sat level with its offset and sweep.
TEST_CASE("blend safety: dim recedes an ink that is already under 3:1") {
    if (terminal_color_level() < 3) return;
    theme::set_live(theme::native);
    theme::clear_terminal_colors();
    const LitColor paper = LitColor::rgb(0x14, 0x15, 0x1a);
    const LitColor grey  = LitColor::rgb(0x58, 0x5a, 0x62);   // Orchid Night bright black
    theme::set_terminal_colors(LitColor::rgb(0xe8, 0xe9, 0xee), paper);
    theme::set_terminal_palette(8, grey);
    StylePool pool;
    (void)pool.retheme();
    auto ink_of = [&](Style st) {
        const std::string s = std::string{pool.sgr(pool.intern(st))};
        unsigned r = 0, g = 0, b = 0;
        if (const auto at = s.find("38;2;"); at != std::string::npos)
            (void)std::sscanf(s.c_str() + at + 5, "%u;%u;%u", &r, &g, &b);
        return LitColor::rgb(static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b));
    };
    const double full = oklab::contrast(grey, paper);
    const double dim  = oklab::contrast(ink_of(Style{}.with_fg(Color::slot(ThemeSlot::Muted)).with_dim()), paper);
    CHECK(dim < full - 0.3, "muted + dim recedes from muted (%.2f -> %.2f)", full, dim);
    CHECK(dim > 1.4, "and is still there (%.2f)", dim);
    const double text_dim = oklab::contrast(ink_of(Style{}.with_dim()), paper);
    CHECK(text_dim > full, "dim text stays above muted (%.2f vs %.2f)", text_dim, full);
    theme::clear_terminal_colors();
    (void)pool.retheme();
}

// ── No answer: the terminal's own dimming ───────────────────────────────
TEST_CASE("blend safety: unmeasured, a fade toward the canvas is the terminal's faint") {
    theme::clear_terminal_colors();
    const LitColor got = anim::lerp(LitColor::green(), LitColor::default_color(), 0.5);
    CHECK(got.kind() == ColorKind::Named && got.is_faint() && got.index() == 2,
          "green faded toward the canvas is green, faint");
    CHECK(got.fg_sgr() == "2;32", "faint ink is SGR 2 with the colour, got '%s'", got.fg_sgr().c_str());
    CHECK(got.bg_sgr() == "49", "a faint ground is the canvas, got '%s'", got.bg_sgr().c_str());
    CHECK(!LitColor::rgb(1, 2, 3).faint().is_faint(), "faint is for colours without channels");
    CHECK(LitColor::green().faint() != LitColor::green(), "faint and full are different colours");
}

// ── Native: the canvas is the canvas, not the ink ───────────────────────
//
// Under native, Text AND Background resolve to the same Default colour, so a
// blend that measured the RESOLVED value could not tell them apart and took
// both as the ink: a fade "toward the background" ran toward the text colour.
// Every thinking style's trail, ember, edge and twinkle brightened where it
// should have receded, and gradients into the canvas washed toward the ink.
// RGB schemes hid it: their background is a real number. Slot-aware
// measuring (theme::measured) keeps the role a slot names.
TEST_CASE("blend safety: under native a fade toward Background reaches the canvas") {
    theme::set_live(theme::native);
    theme::clear_terminal_colors();
    theme::set_terminal_colors(LitColor::rgb(220, 220, 220), LitColor::rgb(20, 20, 30));
    const Color text = Color::slot(ThemeSlot::Text), canvas = Color::slot(ThemeSlot::Background);

    CHECK(same_color(theme::measured(canvas), LitColor::rgb(20, 20, 30)), "Background measures as the canvas");
    CHECK(same_color(theme::measured(text), LitColor::rgb(220, 220, 220)), "Text measures as the ink");

    const LitColor end = theme::live().resolve(look::thinking_detail::mix(text, canvas, 1.0));
    CHECK(same_color(end, LitColor::rgb(20, 20, 30)), "thinking mix: all the way is the canvas, got %s",
          end.fg_sgr().c_str());
    const LitColor half = theme::live().resolve(look::thinking_detail::mix(text, canvas, 0.5));
    CHECK(half.kind() == ColorKind::Rgb && half.r() < 200 && half.r() > 40,
          "thinking mix: half way is between them, got %s", half.fg_sgr().c_str());

    const LitColor g = theme::live().resolve(detail::lerp_color(text, canvas, 1.0f));
    CHECK(same_color(g, LitColor::rgb(20, 20, 30)), "lerp_color: all the way is the canvas, got %s",
          g.fg_sgr().c_str());
    theme::clear_terminal_colors();
}

// No answer (the terminal never replied to OSC 10/11/4). A fade out of the
// canvas used to snap to the canvas SLOT, and Background painted as ink is
// SGR 39: the user's text colour. Every "dark" end of a thinking animation
// (plasma's edges, a comet's tail, unlit stars) lit up in the foreground.
TEST_CASE("blend safety: unmeasured native never paints the canvas as ink") {
    theme::set_live(theme::native);
    theme::clear_terminal_colors();
    const Color canvas = Color::slot(ThemeSlot::Background);
    const Color info = Color::slot(ThemeSlot::Info);   // native: cyan
    for (const double t : {0.0, 0.1, 0.3, 0.6, 0.85}) {
        const LitColor got = theme::live().resolve(look::thinking_detail::mix(canvas, info, t));
        CHECK(got.kind() != ColorKind::Default || got.is_faint(),
              "mix(canvas, info, %.2f) is not the default ink, got %s", t, got.fg_sgr().c_str());
        CHECK(got.fg_sgr() == "2;36", "it is cyan, faint: got '%s' at %.2f", got.fg_sgr().c_str(), t);
        CHECK(got.bg_sgr() == "49", "and as a ground, the canvas: got '%s'", got.bg_sgr().c_str());
    }
    const LitColor full = theme::live().resolve(look::thinking_detail::mix(canvas, info, 1.0));
    CHECK(full.fg_sgr() == "36", "all the way is the ink itself, got '%s'", full.fg_sgr().c_str());
    const LitColor g = theme::live().resolve(detail::lerp_color(canvas, info, 0.2f));
    CHECK(g.fg_sgr() == "2;36", "lerp_color too, got '%s'", g.fg_sgr().c_str());
}

// Every thinking style, measured and not, at every width and many clock
// values: one row that fits its width, and no glyph inked in the canvas
// (Background as a FOREGROUND is SGR 39 under native: the text colour).
// The Mandelbrot interior did exactly that.
TEST_CASE("blend safety: every thinking style fits and never inks the canvas") {
    theme::set_live(theme::native);
    for (const bool measured : {false, true}) {
        theme::clear_terminal_colors();
        if (measured) {
            theme::set_terminal_colors(LitColor::rgb(220, 220, 220), LitColor::rgb(20, 20, 30));
            for (std::uint8_t i = 0; i < 16; ++i)
                theme::set_terminal_palette(i, LitColor::rgb(static_cast<std::uint8_t>(40 + i * 12),
                                                             static_cast<std::uint8_t>(200 - i * 9), 150));
        }
        for (const auto& s : look::kThinkings) {
            if (!s.draw) continue;
            for (const int w : {1, 6, 14, 30, 48, 80, 140})
                for (const std::int64_t now : {std::int64_t{0}, std::int64_t{37}, std::int64_t{1234},
                                               std::int64_t{98765}, std::int64_t{3'600'017},
                                               std::int64_t{1'700'000'000'123}}) {
                    look::ThinkingFrame fr;
                    fr.now_ms = now; fr.width = w; fr.word = "pondering";
                    fr.word_ms = now % 3200; fr.word_span = 3200; fr.detail = "3.4s";
                    const Element e = s.draw(fr);
                    const auto* te = std::get_if<TextElement>(&e.inner);
                    CHECK(te != nullptr, "%s draws one text row", std::string{s.name}.c_str());
                    if (!te) continue;
                    const std::string where = std::string{s.name} + " at w=" + std::to_string(w)
                        + " t=" + std::to_string(now) + (measured ? " (measured)" : " (unmeasured)");
                    CHECK(string_width(te->content) <= w, "%s overflows: %d cols", where.c_str(),
                          string_width(te->content));
                    for (const auto& run : te->runs)
                        CHECK(!run.style.fg || !theme::is_canvas(*run.style.fg),
                              "%s inks a glyph in the canvas", where.c_str());
                }
        }
    }
    theme::clear_terminal_colors();
}
