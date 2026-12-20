// examples/thinking_gallery.cpp — every "thinking" animation, live, at once.
//
// The thinking row (widget/xibe/thinking.hpp) has a menu of styles: the hex
// tape ActivityIndicator draws itself, plus one draw function per style in
// look::kThinkings. This gallery draws every one of them side by side, all
// on the shared animation clock, with its name and one-line description —
// plus the nine classic glyph Spinners up top.
//
//   ↑/↓ j/k   select        PgUp/PgDn  page       Home/End  first/last
//   c         cycle accent  w          rotate words on/off
//   q / Esc   quit

#include <maya/host/run.hpp>
#include <maya/maya.hpp>
#include <maya/widget/xibe/activity_indicator.hpp>
#include <maya/widget/xibe/spinner.hpp>
#include <maya/widget/xibe/thinking.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace maya;
using namespace maya::dsl;

namespace {

// The words the row cycles through, the way a host would supply them.
constexpr std::array<std::string_view, 8> kWords{
    "thinking", "pondering", "reasoning", "musing",
    "planning", "weighing", "mulling", "computing",
};

struct Accent { std::string_view name; Color color; };
const std::array<Accent, 6> kAccents{{
    {"theme info", Color::slot(ThemeSlot::Info)},
    {"violet",     Color::rgb(180, 140, 255)},
    {"amber",      Color::rgb(255, 184,  76)},
    {"mint",       Color::rgb( 96, 224, 168)},
    {"rose",       Color::rgb(255, 110, 150)},
    {"sky",        Color::rgb( 90, 180, 255)},
}};

constexpr std::int64_t kWordMs = 3200;   // same cadence ActivityIndicator uses
constexpr int kNameW = 12;

// Every style except "random", which isn't a style but a picker over them.
std::vector<const look::Thinking*> styles() {
    std::vector<const look::Thinking*> out;
    for (const auto& t : look::kThinkings)
        if (!t.pick_random) out.push_back(&t);
    return out;
}

} // namespace

struct ThinkingGallery {
    struct Model {
        int  sel    = 0;
        int  accent = 0;
        bool rotate = true;
        std::int64_t start_ms = anim_now_ms();
    };

    struct Move { int by; };
    struct Jump { bool to_end; };
    struct CycleAccent {};
    struct ToggleWords {};
    struct Quit {};
    using Msg = std::variant<Move, Jump, CycleAccent, ToggleWords, Quit>;
    using Cmd = jaal::Cmd<Msg>;

    static int count() { return static_cast<int>(styles().size()); }

    static Cmd update(Model& m, Move mv) {
        m.sel = std::clamp(m.sel + mv.by, 0, count() - 1);
        return {};
    }
    static Cmd update(Model& m, Jump j)   { m.sel = j.to_end ? count() - 1 : 0; return {}; }
    static Cmd update(Model& m, CycleAccent) {
        m.accent = (m.accent + 1) % static_cast<int>(kAccents.size());
        return {};
    }
    static Cmd update(Model& m, ToggleWords) { m.rotate = !m.rotate; return {}; }
    static Cmd update(Model&, Quit)          { return Cmd::quit(0); }

    // ── the nine glyph spinners ─────────────────────────────────────────
    template <SpinnerStyle S>
    static Element spin(const char* label, Color c) {
        return h(Spinner<S>{Style{}.with_fg(c)}.build(),
                 text(std::string{" "} + label + "   ") | Dim).build();
    }

    static Element spinner_strip(Color c) {
        return h(
            spin<SpinnerStyle::Dots>("dots", c),   spin<SpinnerStyle::Line>("line", c),
            spin<SpinnerStyle::Arc>("arc", c),     spin<SpinnerStyle::Arrow>("arrow", c),
            spin<SpinnerStyle::Bounce>("bounce", c), spin<SpinnerStyle::Bar>("bar", c),
            spin<SpinnerStyle::Clock>("clock", c), spin<SpinnerStyle::Star>("star", c),
            spin<SpinnerStyle::Pulse>("pulse", c)
        ).build();
    }

    // ── view ────────────────────────────────────────────────────────────
    static Element view(const Model& m) {
        const auto all    = styles();
        const Color acc   = kAccents[static_cast<std::size_t>(m.accent)].color;
        const std::int64_t now = std::max<std::int64_t>(0, anim_now_ms());

        // Keep the loop ticking at the fastest style's cadence.
        int fastest = 1000;
        for (const auto* t : all)
            if (t->step_ms > 0) fastest = std::min(fastest, t->step_ms);
        anim::keep_animating_after(fastest - (now % fastest));

        const std::int64_t turn = now / kWordMs;
        const std::string_view word =
            m.rotate ? kWords[static_cast<std::size_t>(turn % kWords.size())] : "thinking";
        const std::int64_t word_ms = m.rotate ? now - turn * kWordMs : now;
        const std::string detail =
            std::format("{:.1f}s", static_cast<double>(now - m.start_ms) / 1000.0);

        const int sel = m.sel;
        auto list = fill([all, acc, now, word, word_ms, detail, sel](int w, int hgt) -> Element {
            const int n    = static_cast<int>(all.size());
            const int rows = std::max(1, hgt);
            const int top  = std::clamp(sel - rows / 2, 0, std::max(0, n - rows));
            // name | art | blurb — the art gets the lion's share.
            const int art  = std::clamp(w - kNameW - 4 - 30, 24, 72);

            std::vector<Element> out;
            for (int i = top; i < std::min(n, top + rows); ++i) {
                const look::Thinking& t = *all[static_cast<std::size_t>(i)];
                const bool on = (i == sel);

                Element anim;
                if (t.draw) {
                    look::ThinkingFrame f;
                    f.now_ms = now; f.width = art; f.accent = acc;
                    f.word = word; f.word_ms = word_ms; f.word_span = kWordMs;
                    f.detail = detail;
                    anim = t.draw(f);
                } else {   // the hex tape: ActivityIndicator draws it itself
                    ActivityIndicator::Config c;
                    c.edge_color = acc;
                    c.detail = detail;
                    c.words.assign(kWords.begin(), kWords.end());
                    anim = ActivityIndicator{std::move(c)}.build();
                }

                std::string name{t.name};
                name.resize(kNameW, ' ');
                std::string blurb{t.blurb};
                std::string tags;
                if (t.simple)       tags = " \xc2\xb7simple";
                if (t.step_ms == 0) tags += " \xc2\xb7still";

                out.push_back(h(
                    when(on, text(" \xe2\x96\xb8 ") | Bold | fgc(acc), text("   ")) | shrink(0),
                    when(on, text(name) | Bold | fgc(acc), text(name)) | shrink(0),
                    h(std::move(anim)) | width(art) | shrink(0),
                    text(" \xe2\x94\x82 ") | Dim | shrink(0),
                    when(on, text(blurb + tags) | clip, text(blurb + tags) | Dim | clip) | grow(1) | shrink(1)
                ).build());
            }
            return v(std::move(out)).build();
        });

        const auto& a = kAccents[static_cast<std::size_t>(m.accent)];
        // Did the terminal report its colours (OSC 10/11/4)? Measured, every
        // fade is a real blend into YOUR background; not reported, maya can
        // only use the terminal's faint (SGR 2): two steps, not a ramp.
        const auto& tc = theme::terminal_colors();
        auto hexs = [](LitColor c) { return std::format("#{:02x}{:02x}{:02x}", c.r(), c.g(), c.b()); };
        const std::string colours = tc.have_fgbg
            ? std::format("terminal colours: measured \xc2\xb7 fg {} bg {} \xc2\xb7 palette {}/16",
                          hexs(tc.fg), hexs(tc.bg), std::popcount(tc.have_palette))
            : std::string{"terminal colours: NOT reported \xc2\xb7 fades fall back to faint (SGR 2)"};
        return v(
            h(text(" Thinking animations") | Bold | fgc(acc),
              text(std::format("  {} styles \xc2\xb7 {} / {} \xc2\xb7 accent: {} \xc2\xb7 words: {}",
                               all.size(), m.sel + 1, all.size(), a.name,
                               m.rotate ? "rotating" : "fixed")) | Dim),
            when(tc.have_fgbg, text(" " + colours) | Dim, text(" " + colours) | Bold | fgc(Color::slot(ThemeSlot::Warning))),
            h(text(" "), spinner_strip(acc)),
            text(""),
            std::move(list),
            text(""),
            text(" \xe2\x86\x91\xe2\x86\x93/jk select  PgUp/PgDn page  Home/End  "
                 "c accent  w words  q quit    "
                 "(\"random\" picks a non-simple style per episode)") | Dim
        ) | grow(1);
    }

    // ── input ───────────────────────────────────────────────────────────
    static std::optional<Msg> on(const Model&, const KeyEvent& k) {
        static const keymap<Msg> keys{
            {SpecialKey::Up, Move{-1}},     {'k', Move{-1}},
            {SpecialKey::Down, Move{+1}},   {'j', Move{+1}},
            {SpecialKey::PageUp, Move{-10}}, {SpecialKey::PageDown, Move{+10}},
            {SpecialKey::Home, Jump{false}}, {SpecialKey::End, Jump{true}},
            {'g', Jump{false}},              {'G', Jump{true}},
            {'c', CycleAccent{}},            {'w', ToggleWords{}},
            {'q', Quit{}},                   {SpecialKey::Escape, Quit{}},
        };
        return keys(k);
    }
};

static_assert(Program<ThinkingGallery>);

int main() {
    // The tape row goes through ActivityIndicator, which draws whatever style
    // is in force — pin it to the tape so that row shows the tape.
    look::set_thinking("tape");
    return run<ThinkingGallery>({.title = "thinking gallery"});
}
