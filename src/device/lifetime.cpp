// src/device/lifetime.cpp — finalize, cleanup, destructor, moves.
#include "internal.hpp"
#include <chrono>

namespace maya::detail {

// ============================================================================
// Device::cleanup — final terminal cleanup
// ============================================================================

// ============================================================================
// Device::finalize_inline_frame — seal the inline chain, restore cursor
// ============================================================================

void Device::finalize_inline_frame() noexcept {
    if (!inline_terminal_) return;   // alt-screen path owes nothing here
    std::string buf;
    in_coherence_ = inline_frame::finalize_coherence(
        std::move(in_coherence_), buf);
    write_inline_bytes_(buf);
}

// Suspend's counterpart to finalize: a Synced or Stale frame (one that is
// on screen) erases its visible rows and becomes a Fresh frame that knows
// what is already in scrollback; any other state just finalizes, exactly as
// before. Never Sealed: the frame has to paint again after the child.
void Device::release_inline_frame(bool erase) noexcept {
    if (!inline_terminal_) return;
    using namespace inline_frame;
    std::string buf;
    if (auto* s = std::get_if<InlineFrame<Synced>>(&in_coherence_)) {
        in_coherence_ = std::move(*s).released_to_child(buf);
    } else if (auto* st = std::get_if<InlineFrame<Stale>>(&in_coherence_)) {
        in_coherence_ = std::move(*st).released_to_child(buf);
    } else {
        finalize_inline_frame();
        return;
    }
    // Not erasing: the cursor is no longer where the frame left it, and the
    // rows above it are someone else's.
    if (erase) write_inline_bytes_(buf);
}

void Device::write_inline_bytes_(const std::string& buf) noexcept {
    if (!buf.empty() && output_handle_ != platform::invalid_handle) {
        // Best effort through the writer first (keeps ordering with any
        // residue from the last frame), raw write as fallback.
        if (writer_) {
            (void)writer_->write_or_buffer(buf);
            for (int i = 0; i < 50 && writer_->has_residue(); ++i) {
                if (auto st = writer_->try_drain_residue(); !st) break;
                if (writer_->has_residue())
                    (void)platform::io_poll_writable(output_handle_, 2);
            }
        } else {
            (void)platform::io_write_all(output_handle_, buf);
        }
    }
}

void Device::drain_pending_replies() noexcept {
    if (input_handle_ == platform::invalid_handle || replies_drained_) return;
    replies_drained_ = true;

    // The byte cap stops a terminal that is genuinely streaming (a paste in
    // flight, a mouse drag) from holding up exit; the time cap stops us
    // waiting on one that will never answer.
    constexpr std::size_t kMaxBytes = 4096;
    char sink[256];
    std::size_t drained = 0;

    // How long to read, and what ends it early. A fixed wait is wrong both
    // ways: on a local tty the answers are here in microseconds and the rest
    // of the wait is exit latency (it was 8 ms, taken twice); over ssh the
    // round trip is often longer than any wait worth making, and the answer
    // lands on the shell. So ask one more question whose answer is unlike
    // the others and comes after them, and read until it arrives. Only for a
    // terminal that answered the same question at startup.
    const bool fence = answers_queries_ && output_handle_ != platform::invalid_handle
                    && platform::io_write_all(output_handle_, "\x1b[c").has_value();
    // Fenced: as long as create() gave the same answer. Not: the old budget.
    const auto deadline = std::chrono::steady_clock::now()
                        + std::chrono::milliseconds{fence ? 150 : 8};

    // The DA1 reply is `CSI ? Ps ; ... c`, matched across reads. No other
    // report has that shape: a mode report ends `$y`, a colour-scheme report
    // ends `n`, a key or mouse report has no `?`.
    enum class At { Text, Esc, Csi, Params } at = At::Text;
    const auto fenced = [&](std::string_view bytes) noexcept {
        for (const char ch : bytes) {
            switch (at) {
                case At::Text:   break;
                case At::Esc:    at = ch == '[' ? At::Csi : At::Text; break;
                case At::Csi:    at = ch == '?' ? At::Params : At::Text; break;
                case At::Params:
                    if (ch == 'c') return true;
                    if (ch != ';' && (ch < '0' || ch > '9')) at = At::Text;
                    break;
            }
            if (at == At::Text && ch == '\x1b') at = At::Esc;
        }
        return false;
    };

    int misses = 0;
    while (drained < kMaxBytes) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        // Rounded up: a wait of 0 would turn the last millisecond into a spin.
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count();
        if (!platform::io_poll_readable(input_handle_, static_cast<int>(left))) {
            // Timed out (the deadline check above ends it) or interrupted.
            // Only a fenced wait has a reason to go on, and only a few
            // times: a broken fd answers at once, every time.
            if (fence && ++misses < 4) continue;
            break;
        }

        const auto r = platform::io_read(input_handle_, sink, sizeof sink);
        if (!r) break;              // fd error: nothing more to drain
        if (*r == 0) break;         // EOF or EAGAIN
        drained += *r;
        if (fence && fenced(std::string_view{sink, *r})) break;
    }
}

auto Device::cleanup() -> Status {
    // ── Inline frame finalize ──────────────────────────────────
    // MUST run before the Terminal<InlineMode> destructor's teardown
    // bytes. The hardware-caret epilogue ends every frame with the
    // physical cursor AT THE CARET CELL — cursor_row_offset_ rows ABOVE
    // the frame's last wire row, inside the composer box. The terminal
    // destructor emits a bare \r\n to put the shell prompt on a fresh
    // line; issued from the caret row, that lands the prompt MID-BOX
    // and the shell's output then overwrites the remaining composer
    // rows in scrollback (the "xibe eats composer lines on close"
    // report). finalize_coherence emits exactly the bytes the state
    // knows it owes: CUD back to the resting row + \r, ?25h/?7h if
    // claimed, and the DECSCUSR `0 q` / OSC 112 cosmetic restores.
    // Idempotent — finalize on Sealed is a no-op, so the dtor calling
    // this again (exception path) emits nothing twice.
    finalize_inline_frame();
    if (!graphics_.empty() && output_handle_ != platform::invalid_handle) {   // its pictures stay in a terminal otherwise
        std::string gone;
        graphics_.clear(gone);
        (void)platform::io_write_all(output_handle_, gone);
    }
    // Disable mouse reporting if create() turned it on. The InlineMode /
    // AltScreen terminal destructors restore raw mode + screen state but
    // know nothing about mouse tracking, so without this the terminal is
    // left echoing SGR mouse reports (\x1b[<…M) as literal text into the
    // user's shell after the app exits. output_handle_ is still valid here
    // (cleanup runs before ~Device / the terminal destructors). Idempotent.
    if (mouse_enabled_) {
        static constexpr std::string_view kMouseOff =
            "\x1b[?1007l\x1b[?1006l\x1b[?1003l\x1b[?1002l\x1b[?1000l";
        (void)platform::io_write_all(output_handle_, kMouseOff);
        mouse_enabled_ = false;
    }
    // Focus reporting off — the shell doesn't expect CSI I/O on click.
    if (output_handle_ != platform::invalid_handle)
        (void)platform::io_write_all(output_handle_, ansi::disable_focus);
    // Pop the kitty keyboard protocol so the shell / next program sees the
    // key encoding it expects (leaving it pushed corrupts their input).
    if (kitty_kbd_enabled_ && output_handle_ != platform::invalid_handle) {
        (void)platform::io_write_all(output_handle_, ansi::kitty_keyboard_pop);
        kitty_kbd_enabled_ = false;
    }
    if (colors_live_ && output_handle_ != platform::invalid_handle) {
        (void)platform::io_write_all(output_handle_, "\x1b[?2031l");
        colors_live_ = false;
    }
    depth_pending_ = false;   // (a late answer no longer turns 2031 on)
    // Give the window its old title back (saved at create).
    if (title_pushed_ && output_handle_ != platform::invalid_handle) {
        (void)platform::io_write_all(output_handle_, "\x1b[23;0t");
        title_pushed_ = false;
    }
    // Swallow terminal REPLIES that are still in flight.
    //
    // Every inline frame ends with a DSR (`CSI 5 n`) for flow control, and the
    // terminal answers `CSI 0 n`. On exit the last frame's reply is typically
    // still travelling: we stop reading, the bytes arrive after the process is
    // gone, and the SHELL reads them — so the user's next prompt has a literal
    // `^[[0n` sitting in it. Same for a late Cursor-Position Report from the
    // inline mouse anchor.
    //
    // The app asked the questions, so the app owes the answers a reader:
    // read until the terminal has answered everything (a fence, one round
    // trip), or for a few milliseconds if it has never answered anything.
    drain_pending_replies();
    // Both terminal states (Terminal<AltScreen>, Terminal<Inline>) reverse
    // their own opt-ins in their destructors, so the rest of cleanup is
    // structurally guaranteed by the type system — there is no path where
    // ~Device runs without the terminal being restored. This method is
    // kept for ABI/API stability with pre-type-state callers that still
    // invoke (void)rt.cleanup().
    return ok();
}

// ============================================================================
// Device move constructor
// ============================================================================

Device::~Device() {
    // Guaranteed mouse-off on EVERY exit path, including stack unwinding
    // from an exception thrown inside a render/event callback (the simple
    // run() loops call cleanup() only on the normal path; a throwing
    // callback would skip it). Idempotent with cleanup() via the flag.
    // Runs BEFORE the terminal-state members' destructors (reverse member
    // order), so output_handle_ is still valid and raw mode is still on.
    // Inline-frame finalize first, same ordering rationale as cleanup():
    // the cursor must return to the resting row before the Terminal
    // dtor's \r\n. Idempotent (finalize on Sealed emits nothing).
    finalize_inline_frame();
    if (!graphics_.empty() && output_handle_ != platform::invalid_handle) {   // its pictures stay in a terminal otherwise
        std::string gone;
        graphics_.clear(gone);
        (void)platform::io_write_all(output_handle_, gone);
    }
    // The cursor's shape is the terminal's, for whatever runs next.
    if (fs_caret_shape_wire_ != 0 && output_handle_ != platform::invalid_handle) {
        (void)platform::io_write_all(output_handle_, "\x1b[0 q");
        fs_caret_shape_wire_ = 0;
    }
    if (mouse_enabled_ && output_handle_ != platform::invalid_handle) {
        static constexpr std::string_view kMouseOff =
            "\x1b[?1007l\x1b[?1006l\x1b[?1003l\x1b[?1002l\x1b[?1000l";
        (void)platform::io_write_all(output_handle_, kMouseOff);
        mouse_enabled_ = false;
    }
    if (kitty_kbd_enabled_ && output_handle_ != platform::invalid_handle) {
        (void)platform::io_write_all(output_handle_, ansi::kitty_keyboard_pop);
        kitty_kbd_enabled_ = false;
    }
    if (colors_live_ && output_handle_ != platform::invalid_handle) {
        (void)platform::io_write_all(output_handle_, "\x1b[?2031l");
        colors_live_ = false;
    }
    depth_pending_ = false;   // (a late answer no longer turns 2031 on)
    // Give the window its old title back (saved at create).
    if (title_pushed_ && output_handle_ != platform::invalid_handle) {
        (void)platform::io_write_all(output_handle_, "\x1b[23;0t");
        title_pushed_ = false;
    }
    // Same reason as cleanup(): a reply we asked for must not land on the
    // user's shell prompt. A no-op after cleanup(), which already drained.
    drain_pending_replies();
}

Device::Device(Device&& o) noexcept
    : alt_terminal_(std::move(o.alt_terminal_))
    , inline_terminal_(std::move(o.inline_terminal_))
    , output_handle_(std::exchange(o.output_handle_, platform::invalid_handle))
    , input_handle_(std::exchange(o.input_handle_, platform::invalid_handle))
    , writer_(std::move(o.writer_))
    , pool_(std::move(o.pool_))
    , canvas_(std::move(o.canvas_))
    , out_(std::move(o.out_))
    , layout_nodes_(std::move(o.layout_nodes_))
    , grid_mode_(o.grid_mode_)
    , grid_need_full_(o.grid_need_full_)
    , retheme_repaint_(o.retheme_repaint_)
    , grid_prev_w_(o.grid_prev_w_)
    , grid_prev_rows_(o.grid_prev_rows_)
    , grid_committed_rows_(o.grid_committed_rows_)
    , grid_prev_content_h_(o.grid_prev_content_h_)
    , grid_prev_cells_(std::move(o.grid_prev_cells_))
    , fs_coherence_(std::move(o.fs_coherence_))
    , in_coherence_(std::move(o.in_coherence_))
    , theme_(o.theme_)
    , size_(o.size_)
    , render_ctx_(o.render_ctx_)
    , resize_generation_(o.resize_generation_)
    , parser_(std::move(o.parser_))
    , inline_top_row_(o.inline_top_row_)
    , inline_frame_rows_(o.inline_frame_rows_)
    , startup_events_(std::move(o.startup_events_))
{
    mouse_enabled_ = std::exchange(o.mouse_enabled_, false);
    fs_caret_ = std::exchange(o.fs_caret_, std::nullopt);
    graphics_ = std::exchange(o.graphics_, {});
    fs_caret_shape_wire_ = std::exchange(o.fs_caret_shape_wire_, std::uint8_t{0});
    hover_motion_  = std::exchange(o.hover_motion_, false);
    title_pushed_  = std::exchange(o.title_pushed_, false);
    kitty_kbd_enabled_ = std::exchange(o.kitty_kbd_enabled_, false);
    colors_live_   = std::exchange(o.colors_live_, false);
    depth_pending_ = std::exchange(o.depth_pending_, false);
    answers_queries_ = o.answers_queries_;
    replies_drained_ = o.replies_drained_;
}

Device& Device::operator=(Device&& o) noexcept {
    if (this != &o) {
        alt_terminal_      = std::move(o.alt_terminal_);
        inline_terminal_   = std::move(o.inline_terminal_);
        output_handle_     = std::exchange(o.output_handle_, platform::invalid_handle);
        input_handle_      = std::exchange(o.input_handle_, platform::invalid_handle);
        writer_            = std::move(o.writer_);
        pool_              = std::move(o.pool_);
        canvas_            = std::move(o.canvas_);
        out_               = std::move(o.out_);
        layout_nodes_      = std::move(o.layout_nodes_);
        grid_mode_         = o.grid_mode_;
        grid_need_full_    = o.grid_need_full_;
        retheme_repaint_   = o.retheme_repaint_;
        grid_prev_w_       = o.grid_prev_w_;
        grid_prev_rows_    = o.grid_prev_rows_;
        grid_committed_rows_ = o.grid_committed_rows_;
        grid_prev_content_h_ = o.grid_prev_content_h_;
        grid_prev_cells_   = std::move(o.grid_prev_cells_);
        fs_coherence_      = std::move(o.fs_coherence_);
        in_coherence_      = std::move(o.in_coherence_);
        theme_             = o.theme_;
        size_              = o.size_;
        render_ctx_        = o.render_ctx_;
        resize_generation_ = o.resize_generation_;
        parser_            = std::move(o.parser_);
        inline_top_row_    = o.inline_top_row_;
        inline_frame_rows_ = o.inline_frame_rows_;
        startup_events_    = std::move(o.startup_events_);
        mouse_enabled_     = std::exchange(o.mouse_enabled_, false);
        graphics_          = std::exchange(o.graphics_, {});
        hover_motion_      = std::exchange(o.hover_motion_, false);
        title_pushed_      = std::exchange(o.title_pushed_, false);
        kitty_kbd_enabled_ = std::exchange(o.kitty_kbd_enabled_, false);
        colors_live_       = std::exchange(o.colors_live_, false);
        depth_pending_     = std::exchange(o.depth_pending_, false);
        answers_queries_   = o.answers_queries_;
        replies_drained_   = o.replies_drained_;
    }
    return *this;
}

} // namespace maya::detail
