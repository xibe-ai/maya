// src/terminal/graphics.cpp — pictures: what the terminal can do, blocks, the kitty protocol.
#include "maya/terminal/graphics.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <utility>

#include "maya/core/target.hpp"   // MAYA_OS_*
#include "maya/render/canvas.hpp" // terminal_color_level
#include "maya/terminal/tmux.hpp"

#if MAYA_OS_POSIX
#  include <sys/ioctl.h>
#  include <unistd.h>
#endif

namespace maya::graphics {

namespace {

struct State {
    bool       draws = false;     // it answered the graphics question with OK
    bool       places = false;    // it is a terminal that knows placeholders
    bool       reads_files = false;   // it read a file of ours: the same machine
    bool       outer = false;     // asked through tmux, not answered yet
    CellPixels cell{};
    std::string probe;            // the file it is asked to read
    std::optional<Support> by_hand;
};
State& state() { static State s; return s; }

[[nodiscard]] std::string_view env(const char* name) noexcept {
    const char* v = std::getenv(name);
    return v ? std::string_view(v) : std::string_view{};
}

[[nodiscard]] std::optional<Support> asked_for() noexcept {
    const auto v = env("MAYA_GRAPHICS");
    if (v == "kitty") return Support::kitty;
    if (v == "blocks") return Support::blocks;
    if (v == "none" || v == "off" || v == "0") return Support::none;
    return std::nullopt;
}

/// Placeholders are not part of the answer to the graphics question: WezTerm
/// and Konsole say OK and then draw the cells as unknown letters. These two draw them.
[[nodiscard]] bool knows_placeholders(std::string_view name) noexcept {
    return name.find("kitty") != std::string_view::npos || name.find("ghostty") != std::string_view::npos;
}

inline constexpr int kFileProbeId = replies::kGraphicsProbeId + 1;

[[nodiscard]] std::string base64(std::string_view in) {
    static constexpr std::string_view k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.resize((in.size() + 2) / 3 * 4, '=');
    std::size_t o = 0;
    const auto at = [&](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(in[i])); };
    std::size_t i = 0;
    for (; i + 3 <= in.size(); i += 3) {
        const std::uint32_t v = at(i) << 16 | at(i + 1) << 8 | at(i + 2);
        out[o++] = k[v >> 18];
        out[o++] = k[(v >> 12) & 63];
        out[o++] = k[(v >> 6) & 63];
        out[o++] = k[v & 63];
    }
    if (const auto left = in.size() - i; left > 0) {
        const std::uint32_t v = at(i) << 16 | (left == 2 ? at(i + 1) << 8 : 0);
        out[o++] = k[v >> 18];
        out[o++] = k[(v >> 12) & 63];
        if (left == 2) out[o] = k[(v >> 6) & 63];
    }
    return out;
}

/// `bytes` in a new file a terminal agrees to read and delete: its name has to
/// say what it is for, and it has to be where temporary files are. "" when it can't be made.
[[nodiscard]] std::string temp_file([[maybe_unused]] std::string_view bytes) {
#if MAYA_OS_POSIX
    for (const std::string_view dir : {std::string_view("/dev/shm"), std::string_view("/tmp")}) {   // (memory first)
        std::string at = std::string(dir) + "/tty-graphics-protocol-XXXXXX";
        const int fd = ::mkstemp(at.data());
        if (fd < 0) continue;
        std::size_t done = 0;
        while (done < bytes.size()) {
            const auto n = ::write(fd, bytes.data() + done, bytes.size() - done);
            if (n <= 0) break;
            done += static_cast<std::size_t>(n);
        }
        ::close(fd);
        if (done == bytes.size()) return at;
        ::unlink(at.c_str());
    }
#endif
    return {};
}
void remove_file([[maybe_unused]] const std::string& at) noexcept {
#if MAYA_OS_POSIX
    if (!at.empty()) ::unlink(at.c_str());
#endif
}

/// One command, through tmux when it is in between.
void append_command(std::string_view keys, std::string_view payload, std::string& out) {
    if (!tmux::active()) {
        out += "\x1b_G";
        out += keys;
        if (!payload.empty()) out += ';', out += payload;
        out += "\x1b\\";
        return;
    }
    std::string one = "\x1b_G" + std::string(keys);
    if (!payload.empty()) one += ';', one += payload;
    out += tmux::wrap(one + "\x1b\\");
}

/// The marks that say which row and which column (kitty's rowcolumn-diacritics.txt).
constexpr std::array<std::uint32_t, kMostCells> kMarks{
    0x305, 0x30D, 0x30E, 0x310, 0x312, 0x33D, 0x33E, 0x33F, 0x346, 0x34A, 0x34B, 0x34C, 0x350, 0x351,
    0x352, 0x357, 0x35B, 0x363, 0x364, 0x365, 0x366, 0x367, 0x368, 0x369, 0x36A, 0x36B, 0x36C, 0x36D,
    0x36E, 0x36F, 0x483, 0x484, 0x485, 0x486, 0x487, 0x592, 0x593, 0x594, 0x595, 0x597, 0x598, 0x599,
    0x59C, 0x59D, 0x59E, 0x59F, 0x5A0, 0x5A1, 0x5A8, 0x5A9, 0x5AB, 0x5AC, 0x5AF, 0x5C4, 0x610, 0x611,
    0x612, 0x613, 0x614, 0x615, 0x616, 0x617, 0x657, 0x658, 0x659, 0x65A, 0x65B, 0x65D, 0x65E, 0x6D6,
    0x6D7, 0x6D8, 0x6D9, 0x6DA, 0x6DB, 0x6DC, 0x6DF, 0x6E0, 0x6E1, 0x6E2, 0x6E4, 0x6E7, 0x6E8, 0x6EB,
    0x6EC, 0x730, 0x732, 0x733, 0x735, 0x736, 0x73A, 0x73D, 0x73F, 0x740, 0x741, 0x743, 0x745, 0x747,
    0x749, 0x74A, 0x7EB, 0x7EC, 0x7ED, 0x7EE, 0x7EF, 0x7F0, 0x7F1, 0x7F3, 0x816, 0x817, 0x818, 0x819,
    0x81B, 0x81C, 0x81D, 0x81E, 0x81F, 0x820, 0x821, 0x822, 0x823, 0x825, 0x826, 0x827, 0x829, 0x82A,
    0x82B, 0x82C, 0x82D, 0x951, 0x953, 0x954, 0xF82, 0xF83, 0xF86, 0xF87, 0x135D, 0x135E, 0x135F, 0x17DD,
    0x193A, 0x1A17, 0x1A75, 0x1A76, 0x1A77, 0x1A78, 0x1A79, 0x1A7A, 0x1A7B, 0x1A7C, 0x1B6B, 0x1B6D, 0x1B6E, 0x1B6F,
    0x1B70, 0x1B71, 0x1B72, 0x1B73, 0x1CD0, 0x1CD1, 0x1CD2, 0x1CDA, 0x1CDB, 0x1CE0, 0x1DC0, 0x1DC1, 0x1DC3, 0x1DC4,
    0x1DC5, 0x1DC6, 0x1DC7, 0x1DC8, 0x1DC9, 0x1DCB, 0x1DCC, 0x1DD1, 0x1DD2, 0x1DD3, 0x1DD4, 0x1DD5, 0x1DD6, 0x1DD7,
    0x1DD8, 0x1DD9, 0x1DDA, 0x1DDB, 0x1DDC, 0x1DDD, 0x1DDE, 0x1DDF, 0x1DE0, 0x1DE1, 0x1DE2, 0x1DE3, 0x1DE4, 0x1DE5,
    0x1DE6, 0x1DFE, 0x20D0, 0x20D1, 0x20D4, 0x20D5, 0x20D6, 0x20D7, 0x20DB, 0x20DC, 0x20E1, 0x20E7, 0x20E9, 0x20F0,
    0x2CEF, 0x2CF0, 0x2CF1, 0x2DE0, 0x2DE1, 0x2DE2, 0x2DE3, 0x2DE4, 0x2DE5, 0x2DE6, 0x2DE7, 0x2DE8, 0x2DE9, 0x2DEA,
    0x2DEB, 0x2DEC, 0x2DED, 0x2DEE, 0x2DEF, 0x2DF0, 0x2DF1, 0x2DF2, 0x2DF3, 0x2DF4, 0x2DF5, 0x2DF6, 0x2DF7, 0x2DF8,
    0x2DF9, 0x2DFA, 0x2DFB, 0x2DFC, 0x2DFD, 0x2DFE, 0x2DFF, 0xA66F, 0xA67C, 0xA67D, 0xA6F0, 0xA6F1, 0xA8E0, 0xA8E1,
    0xA8E2, 0xA8E3, 0xA8E4, 0xA8E5, 0xA8E6, 0xA8E7, 0xA8E8, 0xA8E9, 0xA8EA, 0xA8EB, 0xA8EC, 0xA8ED, 0xA8EE, 0xA8EF,
    0xA8F0, 0xA8F1, 0xAAB0, 0xAAB2, 0xAAB3, 0xAAB7, 0xAAB8, 0xAABE, 0xAABF, 0xAAC1, 0xFE20, 0xFE21, 0xFE22, 0xFE23,
    0xFE24, 0xFE25, 0xFE26, 0x10A0F, 0x10A38, 0x1D185, 0x1D186, 0x1D187, 0x1D188, 0x1D189, 0x1D1AA, 0x1D1AB, 0x1D1AC, 0x1D1AD,
    0x1D242, 0x1D243, 0x1D244};

void append_utf8(std::uint32_t c, std::string& out) {
    if (c < 0x800) out += static_cast<char>(0xC0 | c >> 6);
    else {
        if (c < 0x10000) out += static_cast<char>(0xE0 | c >> 12);
        else {
            out += static_cast<char>(0xF0 | c >> 18);
            out += static_cast<char>(0x80 | (c >> 12 & 0x3F));
        }
        out += static_cast<char>(0x80 | (c >> 6 & 0x3F));
    }
    out += static_cast<char>(0x80 | (c & 0x3F));
}

/// A number no other program of this terminal is likely to use: from the process's own, then up.
[[nodiscard]] std::uint32_t next_id() noexcept {
#if MAYA_OS_POSIX
    static std::atomic<std::uint32_t> n{static_cast<std::uint32_t>(::getpid()) * 2654435761u >> 8};
#else
    static std::atomic<std::uint32_t> n{0x5A17u << 4};
#endif
    std::uint32_t id = 0;
    while (id == 0) id = n.fetch_add(1, std::memory_order_relaxed) & 0xFFFFFF;
    return id;
}

}  // namespace

// ── what the terminal can do ──────────────────────────────────────────────

Support support() noexcept {
    const auto& s = state();
    if (s.by_hand) return *s.by_hand;
    if (s.draws && s.places) return Support::kitty;
    return terminal_color_level() >= 2 ? Support::blocks : Support::none;
}

CellPixels cell_pixels() noexcept { return state().cell; }
bool reads_files() noexcept { return state().reads_files; }

std::string ask() {
    auto& s = state();
    s.by_hand = asked_for();
    std::string out;
    if (terminal_color_level() < 2) return out;
    if (!s.cell.known) out += "\x1b[16t";
    // (an id is a colour: a terminal that rounds colours can't be told it)
    if (s.by_hand || terminal_color_level() < 3) return out;
    if (tmux::active()) {
        // tmux answers for itself who it is; what it runs in is in its client's TERM
        if (!tmux::passthrough_allowed() || !tmux::has_feature(tmux::Feature::Rgb) || !knows_placeholders(tmux::client_term())) return out;
        s.places = s.outer = true;
    } else {
        s.places = knows_placeholders(env("TERM")) || knows_placeholders(env("TERM_PROGRAM"));
        out += replies::ask_version;
    }
    // may it read a file? Then pixels needn't go through the tty at all
    // (asked only of one known to answer: nobody else would take the file away)
    if (s.places && env("SSH_CONNECTION").empty() && env("SSH_TTY").empty())
        if (s.probe = temp_file(std::string_view("\0\0\0", 3)); !s.probe.empty())
            append_command("i=" + std::to_string(kFileProbeId) + ",s=1,v=1,a=q,t=t,f=24", base64(s.probe), out);
    out += tmux::wrap(replies::ask_graphics);   // last: with this answer the others are in
    return out;
}

bool waiting() noexcept { return state().outer; }

bool take(std::string_view reply) {
    auto& s = state();
    const auto r = replies::decode(reply);
    if (r.kind == replies::Reply::Kind::version) {
        s.places = knows_placeholders(r.version);
        return true;
    }
    if (r.kind == replies::Reply::Kind::graphics) {
        if (r.mode == kFileProbeId) {
            s.reads_files = r.mode_value == 1;
            remove_file(std::exchange(s.probe, {}));
        } else if (r.mode == replies::kGraphicsProbeId) {
            s.draws = r.mode_value == 1;
            s.outer = false;
            remove_file(std::exchange(s.probe, {}));
        }
        return true;   // (no key begins like it)
    }
    if (reply.starts_with("\x1b[6;") && reply.ends_with('t')) {   // CSI 6 ; height ; width t
        int h = 0, w = 0;
        const char* const end = reply.data() + reply.size();
        const auto a = std::from_chars(reply.data() + 4, end, h);
        if (a.ptr < end && *a.ptr == ';') std::from_chars(a.ptr + 1, end, w);
        if (w > 1 && h > 1 && w < 1000 && h < 1000) s.cell = {w, h, true};
        return true;
    }
    return false;
}

bool measure_cell([[maybe_unused]] platform::NativeHandle tty) noexcept {
#if MAYA_OS_POSIX
    struct winsize ws{};
    if (::ioctl(tty, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        const int w = ws.ws_xpixel / ws.ws_col, h = ws.ws_ypixel / ws.ws_row;
        if (w > 1 && h > 1) return state().cell = {w, h, true}, true;
    }
#endif
    return false;
}

void reset(Support as) noexcept {
    state() = {};
    if (as != Support::none) state().by_hand = as;
}

// ── blocks ────────────────────────────────────────────────────────────────

std::vector<Block> to_blocks(const Pixmap& p, int cols, int rows, std::uint32_t ground) {
    std::vector<Block> out;
    if (!p.ok() || cols <= 0 || rows <= 0) return out;
    out.reserve(static_cast<std::size_t>(cols) * static_cast<std::size_t>(rows));
    using Rgb = std::array<int, 3>;
    const Rgb under{static_cast<int>(ground >> 16 & 255), static_cast<int>(ground >> 8 & 255), static_cast<int>(ground & 255)};
    const auto cut = [](int i, int n, int size) { return static_cast<int>(static_cast<long long>(i) * size / n); };
    const int across = cols * 2;
    std::vector<Rgb> four[2] = {std::vector<Rgb>(static_cast<std::size_t>(across)), std::vector<Rgb>(static_cast<std::size_t>(across))};
    struct Sum { std::uint64_t r = 0, g = 0, b = 0, a = 0; };
    std::vector<Sum> sums(static_cast<std::size_t>(across));

    // the average of the pixels under each quarter of a cell, over the ground
    const auto sample = [&](int row, std::vector<Rgb>& to) {
        std::ranges::fill(sums, Sum{});
        const int y0 = cut(row, rows * 2, p.h), y1 = std::max(y0 + 1, cut(row + 1, rows * 2, p.h));
        for (int y = y0; y < y1; ++y) {
            const std::uint8_t* const line = p.rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(p.w) * 4;
            for (int i = 0; i < across; ++i) {
                const int x0 = cut(i, across, p.w), x1 = std::max(x0 + 1, cut(i + 1, across, p.w));
                Sum& s = sums[static_cast<std::size_t>(i)];
                for (const std::uint8_t *px = line + x0 * 4, *end = line + x1 * 4; px < end; px += 4) {
                    const std::uint32_t a = px[3];
                    s.r += px[0] * a;
                    s.g += px[1] * a;
                    s.b += px[2] * a;
                    s.a += a;
                }
            }
        }
        for (int i = 0; i < across; ++i) {
            const int x0 = cut(i, across, p.w), x1 = std::max(x0 + 1, cut(i + 1, across, p.w));
            const auto all = std::uint64_t{255} * static_cast<std::uint64_t>(x1 - x0) * static_cast<std::uint64_t>(y1 - y0);
            const Sum& s = sums[static_cast<std::size_t>(i)];
            const auto over = [&](std::uint64_t v, int g) { return static_cast<int>((v + static_cast<std::uint64_t>(g) * (all - s.a) + all / 2) / all); };
            to[static_cast<std::size_t>(i)] = {over(s.r, under[0]), over(s.g, under[1]), over(s.b, under[2])};
        }
    };

    // which quarters are the letter's colour: 1 top left, 2 top right, 4 bottom left, 8 bottom right
    struct Shape { int mask; char32_t ch; };
    static constexpr std::array<Shape, 7> kShapes{{{3, U'\u2580'}, {5, U'\u258c'}, {1, U'\u2598'}, {2, U'\u259d'}, {4, U'\u2596'}, {8, U'\u2597'}, {6, U'\u259e'}}};
    const auto packed = [](const Rgb& sum, int n) {
        const auto c = [&](std::size_t k) { return static_cast<std::uint32_t>((sum[k] + n / 2) / n); };
        return c(0) << 16 | c(1) << 8 | c(2);
    };
    for (int r = 0; r < rows; ++r) {
        sample(r * 2, four[0]);
        sample(r * 2 + 1, four[1]);
        for (std::size_t c = 0; c < static_cast<std::size_t>(cols); ++c) {
            const std::array<const Rgb*, 4> q{&four[0][c * 2], &four[0][c * 2 + 1], &four[1][c * 2], &four[1][c * 2 + 1]};
            Rgb all{};
            int squares = 0;
            for (const auto* v : q)
                for (std::size_t k = 0; k < 3; ++k) all[k] += (*v)[k], squares += (*v)[k] * (*v)[k];
            // How far two colours are from the four, times 12 (so that thirds stay whole).
            const auto off = [&](int mask, Rgb& in, int& n) {
                in = {};
                n = 0;
                for (std::size_t i = 0; i < 4; ++i)
                    if (mask >> i & 1) for (std::size_t k = (++n, 0); k < 3; ++k) in[k] += (*q[i])[k];
                int fit = 0;
                for (std::size_t k = 0; k < 3; ++k) fit += in[k] * in[k] * (12 / n) + (all[k] - in[k]) * (all[k] - in[k]) * (12 / (4 - n));
                return squares * 12 - fit;
            };
            Rgb in{};
            int n = 0;
            const int half = off(kShapes[0].mask, in, n);
            Rgb best_in = in;
            int best = half, best_n = n;
            char32_t ch = kShapes[0].ch;
            // Quadrants only where halves are visibly off and they are not: an
            // edge gets sharper, a soft picture keeps its even halves.
            if (half > 12 * 400)
                for (std::size_t i = 1; i < kShapes.size(); ++i)
                    if (const int e = off(kShapes[i].mask, in, n); e < best && e * 2 < half) best = e, best_in = in, best_n = n, ch = kShapes[i].ch;
            const Rgb rest{all[0] - best_in[0], all[1] - best_in[1], all[2] - best_in[2]};
            const auto fg = packed(best_in, best_n), bg = packed(rest, 4 - best_n);
            out.push_back(fg == bg ? Block{U' ', bg, bg} : Block{ch, fg, bg});
        }
    }
    return out;
}

std::shared_ptr<const Picture> make(Pixmap p, int cols, int rows, CellPixels cell, std::uint32_t ground, Support how) {
    if (!p.ok() || cols <= 0 || rows <= 0 || how == Support::none) return nullptr;
    auto out = std::make_shared<Picture>();
    out->cols = std::min(cols, kMostCells);
    out->rows = std::min(rows, kMostCells);
    // The terminal stretches a picture to its cells: with clear pixels up to
    // the box's edge it stays pixel for pixel.
    const int w = std::max(p.w, out->cols * cell.w), h = std::max(p.h, out->rows * cell.h);
    if ((w > p.w || h > p.h) && p.w <= out->cols * cell.w && p.h <= out->rows * cell.h) {
        Pixmap box{w, h, std::vector<std::uint8_t>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4)};
        for (int y = 0; y < p.h; ++y)
            std::copy_n(p.rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(p.w) * 4, static_cast<std::size_t>(p.w) * 4,
                        box.rgba.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4);
        p = std::move(box);
    }
    if (how == Support::blocks) out->blocks = to_blocks(p, out->cols, out->rows, ground);
    else {
        out->id = next_id();
        out->pixels = std::move(p);
    }
    return out;
}

// ── the protocol ──────────────────────────────────────────────────────────

void append_placeholder(char32_t cell, std::string& out) {
    const auto row = std::min<std::size_t>(cell >> 9 & 511, kMarks.size() - 1), col = std::min<std::size_t>(cell & 511, kMarks.size() - 1);
    out += "\xF4\x8E\xBB\xAE";   // U+10EEEE
    append_utf8(kMarks[row], out);
    append_utf8(kMarks[col], out);
}

void append_transmit(const Picture& p, std::string_view file, std::string& out) {
    const auto n = [](auto v) { return std::to_string(v); };
    // U=1: a place without a position, for placeholders to stand in for. q=2: no answers.
    const std::string keys = "a=T,U=1,q=2,i=" + n(p.id) + ",f=32,s=" + n(p.pixels.w) + ",v=" + n(p.pixels.h) + ",c=" + n(p.cols) + ",r=" + n(p.rows);
    if (!file.empty()) {
        append_command(keys + ",t=t", base64(file), out);
        return;
    }
    const std::string all = base64({static_cast<const char*>(static_cast<const void*>(p.pixels.rgba.data())), p.pixels.rgba.size()});
    constexpr std::size_t kChunk = 4096;
    out.reserve(out.size() + all.size() + all.size() / kChunk * 24 + keys.size() + 64);
    for (std::size_t at = 0; at < all.size(); at += kChunk) {
        const bool more = at + kChunk < all.size();
        append_command((at == 0 ? keys + ",m=" : std::string("q=2,m=")) + (more ? "1" : "0"), std::string_view(all).substr(at, kChunk), out);
    }
}

void append_delete(std::uint32_t id, std::string& out) { append_command("a=d,d=I,q=2,i=" + std::to_string(id), {}, out); }

void Store::frame(const std::vector<std::shared_ptr<const Picture>>& shown, std::string& out) {
    using At = Held::At;
    if (shown.empty() && held_.empty()) return;
    ++now_;
    for (const auto& p : shown) {
        auto it = std::ranges::find(held_, p->id, &Held::id);
        if (it == held_.end()) it = held_.insert(held_.end(), {.id = p->id, .of = p, .bytes = p->pixels.rgba.size()});
        it->seen = now_;
        if (it->at == At::dropped) it->at = At::to_send;
    }
    std::size_t bytes = 0;
    std::erase_if(held_, [&](const Held& h) {
        const bool gone = h.of.expired();
        if (gone && h.at == At::sent) append_delete(h.id, out);
        else if (!gone && h.at != At::dropped) bytes += h.bytes;
        return gone;
    });
    while (bytes > most) {   // the one longest out of sight; never one on screen
        Held* old = nullptr;
        for (auto& h : held_)
            if (h.at != At::dropped && h.seen != now_ && (!old || h.seen < old->seen)) old = &h;
        if (!old) break;
        if (old->at == At::sent) append_delete(old->id, out);
        old->at = At::dropped;
        bytes -= old->bytes;
    }
    for (auto& h : held_) {
        if (h.at != At::to_send) continue;
        const auto p = h.of.lock();
        if (!p) continue;
        std::string file;
        if (state().reads_files) {
            const auto& px = p->pixels.rgba;
            file = temp_file({static_cast<const char*>(static_cast<const void*>(px.data())), px.size()});
            if (!file.empty()) files_.push_back(file);
        }
        append_transmit(*p, file, out);
        h.at = At::sent;
    }
}

void Store::forget() noexcept {
    for (auto& h : held_)
        if (h.at == Held::At::sent) h.at = Held::At::to_send;
}

void Store::clear(std::string& out) {
    for (const auto& h : held_)
        if (h.at == Held::At::sent) append_delete(h.id, out);
    held_.clear();
    for (const auto& f : files_) remove_file(f);
    files_.clear();
}

namespace detail {
std::vector<std::shared_ptr<const Picture>>& painted() noexcept {
    static std::vector<std::shared_ptr<const Picture>> v;
    return v;
}
}  // namespace detail

}  // namespace maya::graphics
