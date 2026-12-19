#pragma once
// maya::Gradient — smooth multi-stop color interpolation.
//
// A Gradient is an ordered list of color stops sampled by a normalized
// parameter t ∈ [0, 1]. at(0) is the first stop, at(1) the last, and any
// value between is a linear RGB blend across the two nearest stops. It is
// the shared color engine behind gradient() text, gradient_rule(), and any
// hand-rolled fade you want to drive per-cell.
//
//   Gradient g{{ Color::hex(0xFF5F6D), Color::hex(0xFFC371) }};
//   Color mid = g.at(0.5f);                 // a warm orange
//
//   // sweep a value bar through a health palette:
//   Gradient health{{ Color::hex(0x2ECC71),   // green
//                     Color::hex(0xF1C40F),   // amber
//                     Color::hex(0xE74C3C) }}; // red
//   Color c = health.at(load /* 0..1 */);
//
// Stops of any colour KIND work — Named / Indexed project to true RGB via
// to_rgb() before blending, so interpolation is always perceptually sensible
// (the raw r()/g()/b() accessors would mix a palette index as if it were a
// red channel). Pure arithmetic, constexpr-friendly, no dependencies beyond
// the color type.
//
// Stops are LitColor, not Color: blending needs channels, and a theme slot
// has none until it is resolved. Handing this a slot used to yield white
// silently — now it does not compile, and the caller resolves first. A
// themed gradient is therefore spelled
//
//     Gradient{ th.resolve(cfg.from), th.resolve(cfg.to) }
//
// which is one call longer and cannot be wrong.

#include "color.hpp"
#include "terminal_colors.hpp"

#include <algorithm>
#include <initializer_list>
#include <vector>

namespace maya {

struct Gradient {
    std::vector<LitColor> stops;

    Gradient() = default;
    Gradient(std::initializer_list<LitColor> s) : stops(s) {}
    explicit Gradient(std::vector<LitColor> s) : stops(std::move(s)) {}

    /// Two-stop convenience factory: from → to.
    [[nodiscard]] static Gradient two(LitColor from, LitColor to) {
        return Gradient{from, to};
    }

    /// Is there anything to sample?
    [[nodiscard]] bool empty() const noexcept { return stops.empty(); }

    /// Sample the gradient at t ∈ [0, 1] (clamped). Blends the two nearest
    /// stops in RGB space. Empty → white; single stop → that stop.
    ///
    /// A stop with no channels (Named/Indexed/Default — what theme::native
    /// states) is MEASURED: the terminal's own answer for it (OSC 10/11/4,
    /// theme::measure), never our guess at the palette. When every stop is
    /// measured, the whole ramp is drawn from those numbers, its two ends
    /// included. A ramp whose ends are named and whose middle is RGB is not
    /// one ramp: the terminal may draw the named ends differently from what
    /// it reported (bold-as-bright turns bold magenta into bright magenta),
    /// and the middle then reads as a dim dip. Unmeasured stops snap to the
    /// nearer one, as before (anim::lerp's rule).
    [[nodiscard]] LitColor at(float t) const noexcept {
        if (stops.empty()) return LitColor::rgb(255, 255, 255);
        if (stops.size() == 1) return stops.front();

        t = std::clamp(t, 0.0f, 1.0f);
        const float scaled = t * static_cast<float>(stops.size() - 1);
        auto  i = static_cast<std::size_t>(scaled);
        float frac = scaled - static_cast<float>(i);
        if (i >= stops.size() - 1) { i = stops.size() - 2; frac = 1.0f; }

        const LitColor a = theme::measure(stops[i]);
        const LitColor b = theme::measure(stops[i + 1]);
        if (!a.has_channels() || !b.has_channels())
            return frac < 0.5f ? stops[i] : stops[i + 1];
        auto mix = [frac](uint8_t x, uint8_t y) -> uint8_t {
            const float v = static_cast<float>(x) +
                            (static_cast<float>(y) - static_cast<float>(x)) * frac;
            return static_cast<uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f);
        };
        return LitColor::rgb(mix(a.r(), b.r()), mix(a.g(), b.g()), mix(a.b(), b.b()));
    }
};

} // namespace maya
