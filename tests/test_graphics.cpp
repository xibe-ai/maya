// Pictures: the kitty protocol's bytes, who is sent what and when, and the blocks.
#undef NDEBUG
#include "agtest.hpp"

#include <algorithm>
#include <chrono>
#include <print>
#include <string>

#include <maya/element/picture.hpp>
#include <maya/render/diff.hpp>
#include <maya/render/serialize.hpp>
#include <maya/terminal/graphics.hpp>
#include <maya/terminal/input.hpp>

namespace g = maya::graphics;
using Shown = std::vector<std::shared_ptr<const g::Picture>>;

namespace {

g::Pixmap solid(int w, int h, std::uint32_t rgba) {
    g::Pixmap p{w, h, {}};
    for (int i = 0; i < w * h; ++i)
        for (const int s : {24, 16, 8, 0}) p.rgba.push_back(static_cast<std::uint8_t>(rgba >> s & 255));
    return p;
}
void put(g::Pixmap& p, int x, int y, std::uint32_t rgba) {
    for (int k = 0; k < 4; ++k) p.rgba[static_cast<std::size_t>((y * p.w + x) * 4 + k)] = static_cast<std::uint8_t>(rgba >> (24 - 8 * k) & 255);
}
std::size_t count(std::string_view s, std::string_view what) {
    std::size_t n = 0;
    for (auto at = s.find(what); at != s.npos; at = s.find(what, at + 1)) ++n;
    return n;
}
/// The payloads of the commands in `s`, joined; none may be longer than the protocol lets it.
std::string payloads(std::string_view s) {
    std::string out;
    for (auto at = s.find("\x1b_G"); at != s.npos; at = s.find("\x1b_G", at + 1)) {
        const auto end = s.find("\x1b\\", at), semi = s.find(';', at);
        if (semi >= end) continue;
        CHECK(end - semi - 1 <= 4096);
        if (s.find(",m=1", at) < end) CHECK((end - semi - 1) % 4 == 0);
        out += s.substr(semi + 1, end - semi - 1);
    }
    return out;
}

}  // namespace

TEST_CASE("graphics: a picture is sent in chunks") {
    const auto p = g::make(solid(80, 64, 0x102030FF), 10, 4, {8, 16, true}, 0, g::Support::kitty);
    REQUIRE(p != nullptr);
    CHECK(p->id > 0);
    CHECK(p->id <= 0xFFFFFF);
    std::string out;
    g::append_transmit(*p, {}, out);
    const std::string first = "\x1b_Ga=T,U=1,q=2,i=" + std::to_string(p->id) + ",f=32,s=80,v=64,c=10,r=4,m=1;";
    CHECK(out.starts_with(first));
    const std::size_t want = (80 * 64 * 4 + 2) / 3 * 4;
    CHECK(payloads(out).size() == want);
    CHECK(payloads(out).starts_with("ECAw/xAgMP8Q"));
    CHECK(count(out, "\x1b_G") == (want + 4095) / 4096);
    CHECK(count(out, "m=0;") == 1);
    CHECK(out.find("m=0;") > out.rfind("m=1;"));

    out.clear();
    g::append_transmit(*p, "/tmp/a", out);
    CHECK(out.ends_with(",t=t;L3RtcC9h\x1b\\"));
    CHECK(count(out, "\x1b_G") == 1);
}

TEST_CASE("graphics: a smaller picture keeps its size in its cells") {
    const auto p = g::make(solid(10, 10, 0xFF0000FF), 2, 1, {8, 16, true}, 0, g::Support::kitty);
    CHECK(p->pixels.w == 16);
    CHECK(p->pixels.h == 16);
    CHECK(p->pixels.rgba[3] == 255);
    CHECK(p->pixels.rgba[10 * 4 + 3] == 0);   // clear beside it
}

TEST_CASE("graphics: placeholders are cells") {
    std::string out;
    g::append_placeholder(g::placeholder(0, 1), out);
    CHECK(out == "\xF4\x8E\xBB\xAE\xCC\x85\xCC\x8D");   // U+10EEEE U+0305 U+030D
    out.clear();
    g::append_placeholder(g::placeholder(296, 296), out);
    CHECK(out == "\xF4\x8E\xBB\xAE\xF0\x9D\x89\x84\xF0\x9D\x89\x84");   // U+1D244 twice

    maya::StylePool pool;
    maya::Canvas a(12, 6, &pool), b(12, 6, &pool);
    const auto p = g::make(solid(32, 48, 0x00FF00FF), 4, 3, {8, 16, true}, 0, g::Support::kitty);
    g::detail::painted().clear();
    maya::detail::paint_picture(a, p, {}, 0, 0, 2, 1, 4, 3);
    CHECK(g::detail::painted().size() == 1);
    CHECK(a.get(2, 1).character == g::placeholder(0, 0));
    CHECK(a.get(5, 3).character == g::placeholder(2, 3));
    CHECK(a.get(6, 3).character == U' ');
    out.clear();
    maya::serialize(a, pool, out);
    CHECK(count(out, "\xF4\x8E\xBB\xAE") == 12);
    const auto id = p->id;
    CHECK(out.contains("38;2;" + std::to_string(id >> 16) + ";" + std::to_string(id >> 8 & 255) + ";" + std::to_string(id & 255)));

    // one row on: its top row is off the page, and only cells are sent
    maya::detail::paint_picture(b, p, {}, 1, 0, 2, 1, 4, 2);
    CHECK(b.get(2, 1).character == g::placeholder(1, 0));
    out.clear();
    maya::diff(a, b, pool, out);
    CHECK(count(out, "\xF4\x8E\xBB\xAE") == 8);
    CHECK(!out.contains("\x1b_G"));
    CHECK(out.size() < 200);
}

TEST_CASE("graphics: sent once, deleted when nobody holds it") {
    g::reset();
    g::Store store;
    auto p = g::make(solid(16, 16, 0x0000FFFF), 2, 1, {8, 16, true}, 0, g::Support::kitty);
    const std::string id = "i=" + std::to_string(p->id);
    std::string out;
    store.frame({p}, out);
    CHECK(count(out, "a=T") == 1);
    out.clear();
    store.frame({p}, out);
    store.frame({}, out);   // out of sight, still held
    store.frame({p}, out);
    CHECK(out.empty());
    store.forget();
    store.frame({}, out);
    CHECK(count(out, "a=T") == 1);
    out.clear();
    p.reset();
    store.frame({}, out);
    CHECK(out == "\x1b_Ga=d,d=I,q=2," + id + "\x1b\\");
    CHECK(store.empty());

    p = g::make(solid(16, 16, 0x0000FFFF), 2, 1, {8, 16, true}, 0, g::Support::kitty);
    out.clear();
    store.frame({p}, out);
    out.clear();
    store.clear(out);
    CHECK(count(out, "a=d,d=I") == 1);
    out.clear();
    store.clear(out);
    CHECK(out.empty());

    // too much of it: the one out of sight goes, and is sent again when it is back
    store.most = 16 * 16 * 4;
    auto q = g::make(solid(16, 16, 0xFFFFFFFF), 2, 1, {8, 16, true}, 0, g::Support::kitty);
    store.frame({p}, out);
    out.clear();
    store.frame({q}, out);
    CHECK(count(out, "a=d,d=I,q=2,i=" + std::to_string(p->id)) == 1);
    CHECK(count(out, "a=T") == 1);
    out.clear();
    store.frame({p}, out);
    CHECK(count(out, "a=T,U=1,q=2,i=" + std::to_string(p->id)) == 1);
}

TEST_CASE("graphics: who draws placeholders is asked, and an answer is no key") {
    g::reset();
    CHECK(g::take("\x1b_Gi=3373;OK\x1b\\"));
    CHECK(g::take("\x1bP>|WezTerm 20240203\x1b\\"));   // says OK, but doesn't know them
    CHECK(g::support() != g::Support::kitty);
    CHECK(g::take("\x1bP>|kitty(0.40.1)\x1b\\"));
    CHECK(g::support() == g::Support::kitty);
    CHECK(g::take("\x1b[6;20;10t"));
    CHECK((g::cell_pixels() == g::CellPixels{10, 20, true}));
    CHECK(!g::take("\x1b[A"));

    g::reset();
    maya::InputParser in;   // late, in two pieces, a letter after it
    CHECK(in.feed("\x1bP>|ghostty 1.2\x1b\\").empty());
    CHECK(in.feed("\x1b_Gi=33").empty());
    const auto keys = in.feed("73;OK\x1b\\x");
    CHECK(keys.size() == 1);
    CHECK(g::support() == g::Support::kitty);
    g::reset();
}

TEST_CASE("graphics: blocks") {
    // red over blue: a half block
    auto p = solid(2, 2, 0xFF0000FF);
    put(p, 0, 1, 0x0000FFFF);
    put(p, 1, 1, 0x0000FFFF);
    CHECK((g::to_blocks(p, 1, 1, 0)[0] == g::Block{U'\u2580', 0xFF0000, 0x0000FF}));
    // one corner: a quadrant
    p = solid(2, 2, 0x000000FF);
    put(p, 1, 1, 0xFFFFFFFF);
    CHECK((g::to_blocks(p, 1, 1, 0)[0] == g::Block{U'\u2597', 0xFFFFFF, 0x000000}));
    // left and right
    p = solid(2, 2, 0x000000FF);
    put(p, 0, 0, 0xFFFFFFFF);
    put(p, 0, 1, 0xFFFFFFFF);
    CHECK((g::to_blocks(p, 1, 1, 0)[0] == g::Block{U'\u258c', 0xFFFFFF, 0x000000}));
    // clear pixels show the ground, half clear ones half of it
    CHECK((g::to_blocks(solid(4, 4, 0xFF000000), 1, 1, 0x102030)[0] == g::Block{U' ', 0x102030, 0x102030}));
    CHECK(g::to_blocks(solid(4, 4, 0xFFFFFF80), 1, 1, 0)[0].bg == 0x808080);
    // larger and smaller than its cells
    CHECK(g::to_blocks(solid(1, 1, 0x112233FF), 5, 3, 0).size() == 15);
    const auto many = g::to_blocks(solid(301, 203, 0x112233FF), 7, 5, 0);
    CHECK((std::ranges::all_of(many, [](const g::Block& b) { return b == g::Block{U' ', 0x112233, 0x112233}; })));
}
