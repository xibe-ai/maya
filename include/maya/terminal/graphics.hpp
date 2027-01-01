#pragma once
// maya/terminal/graphics.hpp — pictures in a terminal.
//
// Two ways, and the terminal decides which:
//
//   kitty   the kitty graphics protocol with Unicode placeholders. The pixels
//           are sent once; where the picture stands is ordinary cells (U+10EEEE
//           with a row and a column mark, the picture's id as their foreground),
//           so it scrolls, clips and goes under a popup by the same cell diff
//           as text, and tmux can carry it.
//   blocks  two colours a cell: half blocks, or quadrants where they fit
//           clearly better. Any terminal of 256 colours or more.
//
// A placeholder is one cell value above Unicode's range (placeholder()), so
// a Canvas holds and compares it like a letter; it becomes its three code
// points where cells become UTF-8 (append_placeholder).
//
// Everything but make() and the encoders is the UI thread's.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../platform/io.hpp"
#include "replies.hpp"

namespace maya::graphics {

// ── what the terminal can do ──────────────────────────────────────────────
enum class Support : std::uint8_t { none, blocks, kitty };
/// What pictures are drawn with here. MAYA_GRAPHICS=kitty|blocks|none says so by hand.
[[nodiscard]] Support support() noexcept;

/// A cell's size in pixels; 8x16 until the terminal said.
struct CellPixels {
    int  w = 8, h = 16;
    bool known = false;
    friend bool operator==(const CellPixels&, const CellPixels&) = default;
};
[[nodiscard]] CellPixels cell_pixels() noexcept;
/// Does this terminal read pixels from a file of ours (it is on this machine)? Else they go down the wire.
[[nodiscard]] bool reads_files() noexcept;

/// The questions a fullscreen program asks at the start, "" when there is
/// nothing to ask. In tmux they go through to the terminal it runs in, and
/// only when it lets them and that terminal is known to draw placeholders.
[[nodiscard]] std::string ask();
/// Is an answer still out that comes after the DA1 fence (tmux answers that one itself)?
[[nodiscard]] bool waiting() noexcept;
/// An answer, whenever it comes; false when it is not about pictures.
bool take(std::string_view reply);
/// The cell's size from the window's (TIOCGWINSZ); false when the terminal doesn't say.
bool measure_cell(platform::NativeHandle tty) noexcept;
/// Start over (tests).
void reset(Support as = Support::none) noexcept;

// ── a picture ─────────────────────────────────────────────────────────────
/// RGBA, straight alpha, top down.
struct Pixmap {
    int w = 0, h = 0;
    std::vector<std::uint8_t> rgba;
    [[nodiscard]] bool ok() const noexcept {
        return w > 0 && h > 0 && rgba.size() == static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4;
    }
};

/// One cell of a picture in blocks; ' ' is all `bg`. Colours are 0x00RRGGBB.
struct Block {
    char32_t      ch = U' ';
    std::uint32_t fg = 0, bg = 0;
    friend bool operator==(const Block&, const Block&) = default;
};

/// A picture made ready for the cells it stands in. The terminal keeps its
/// pixels for as long as somebody holds it.
struct Picture {
    int                cols = 0, rows = 0;
    std::uint32_t      id = 0;     // kitty: its id there (24 bits: it is written as a colour)
    Pixmap             pixels;     // kitty
    std::vector<Block> blocks;     // blocks: cols * rows
};

/// The most rows and columns a placeholder can name.
inline constexpr int kMostCells = 297;

/// `p` for a box of `cols` by `rows` cells. One smaller than the box stands at
/// its top left, a larger one is brought down to it. `ground` (0x00RRGGBB) is
/// what shows through it in blocks. Pure: any thread.
[[nodiscard]] std::shared_ptr<const Picture> make(Pixmap p, int cols, int rows, CellPixels cell, std::uint32_t ground, Support how);
/// The blocks alone: `p` over the whole box.
[[nodiscard]] std::vector<Block> to_blocks(const Pixmap& p, int cols, int rows, std::uint32_t ground);

// ── the protocol ──────────────────────────────────────────────────────────
inline constexpr char32_t kPlaceholder = 0x8000'0000;
/// The cell at `row`, `col` of a picture (its id is the cell's foreground).
[[nodiscard]] constexpr char32_t placeholder(int row, int col) noexcept {
    return kPlaceholder | (static_cast<char32_t>(row) << 9) | static_cast<char32_t>(col);
}
/// Such a cell as the terminal reads it. Every cell names its row and column:
/// one that leaves them out takes them from its left neighbour, which a popup may have covered.
void append_placeholder(char32_t cell, std::string& out);

/// The pixels of `p` and the place it has, in chunks of at most 4096 bytes.
/// `file`: they are in this file, which the terminal deletes; "" sends them here.
void append_transmit(const Picture& p, std::string_view file, std::string& out);
/// Forget picture `id`, its pixels too.
void append_delete(std::uint32_t id, std::string& out);

/// The pictures a terminal holds: sent when first painted, deleted when nobody holds them any more.
class Store {
public:
    /// What a frame that painted `shown` has to say before its cells.
    void frame(const std::vector<std::shared_ptr<const Picture>>& shown, std::string& out);
    /// The terminal lost them (or may have): those still held are sent again.
    void forget() noexcept;
    /// Delete them all, on the way out.
    void clear(std::string& out);
    [[nodiscard]] bool empty() const noexcept { return held_.empty(); }

    /// Past this many bytes of pixels the ones longest out of sight go (kitty's own limit is 320 MB).
    std::size_t most = std::size_t{192} << 20;

private:
    struct Held {
        std::uint32_t                id = 0;
        std::weak_ptr<const Picture> of;
        std::size_t                  bytes = 0;
        std::uint64_t                seen = 0;   // the last frame that painted it
        enum class At : std::uint8_t { to_send, sent, dropped } at = At::to_send;
    };
    std::vector<Held>        held_;
    std::vector<std::string> files_;   // handed over; the terminal deletes what it reads
    std::uint64_t            now_ = 0;
};

namespace detail {
/// The kitty pictures painted since the frame began (picture() adds to it).
[[nodiscard]] std::vector<std::shared_ptr<const Picture>>& painted() noexcept;
}  // namespace detail

}  // namespace maya::graphics
