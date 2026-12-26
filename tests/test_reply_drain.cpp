// A terminal's answers must not outlive the program that asked.
//
// Every inline frame ends with a DSR (`CSI 5 n`) and the terminal answers
// `CSI 0 n`. If maya stops reading before the answer arrives, the shell reads
// it and the user's next prompt has `^[[0n` in it. The exit used to wait a
// fixed 8 ms (twice) for answers: too long on a local terminal, where they
// are there in microseconds, and too short over any link slower than that.
// Now it asks one more question (DA1) and reads until that is answered.
//
// A child opens a maya::Screen on a pty, asks a DSR, and closes. The parent is
// the terminal: it answers queries after a set latency, and afterwards looks
// at what is left unread on the pty's input.
//   1. 30 ms latency: nothing is left for the shell (the 8 ms wait left it).
//   2. No latency: the exit ends at the fence's answer, not at a deadline.
//   3. A terminal that answers nothing: no fence is sent, and the exit is
//      bounded.
//
// POSIX-only (pty). Elsewhere the test is a no-op pass.

#include <maya/core/target.hpp>
#include <cstdio>
#include <cstdlib>
#define CHECK(cond) do {                                                  \
    if (!(cond)) {                                                        \
        std::fprintf(stderr, "\n  HARD FAIL at %s:%d: %s\n",            \
                     __FILE__, __LINE__, #cond);                         \
        std::abort();                                                    \
    }                                                                    \
} while (0)

#if MAYA_OS_POSIX

#include <maya/screen.hpp>

#include <chrono>
#include <deque>
#include <string>
#include <string_view>

#include <fcntl.h>
#if MAYA_OS_APPLE
#  include <util.h>
#else
#  include <pty.h>
#endif
#include <sys/select.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

namespace {

using Clock = std::chrono::steady_clock;

[[noreturn]] void child_body(int slave) {
    // Its own session with no controlling terminal: nothing here can reach
    // the terminal the tests were started from, and the pty is not hung up
    // when this process exits (the parent reads what is left on it).
    ::setsid();
    ::dup2(slave, STDIN_FILENO);
    ::dup2(slave, STDOUT_FILENO);
    ::dup2(slave, STDERR_FILENO);
    if (slave > STDERR_FILENO) ::close(slave);
    ::setenv("TERM", "xterm-256color", 1);
    ::unsetenv("TMUX");
    {
        auto term = maya::Screen::open({.mode = maya::Mode::Inline});
        if (!term) std::_Exit(99);
        term->emit_host_sequence("\x1b[5n");
    }
    std::_Exit(0);
}

struct Outcome {
    bool        exited = false;
    int         code = -1;
    int         da1_asked = 0;         // DA1 queries the terminal saw
    double      exit_after_fence_ms = -1;   // last DA1 answered -> child gone
    std::string left;                  // unread on the pty after the child
};

Outcome run(int latency_ms, bool answers) {
    int master = -1, slave = -1;
    CHECK(::openpty(&master, &slave, nullptr, nullptr, nullptr) == 0);
    const pid_t pid = ::fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        ::close(master);
        child_body(slave);
    }

    struct Due { Clock::time_point at; std::string bytes; bool da1; };
    std::deque<Due> due;
    std::string seen;
    std::size_t pos = 0;
    Outcome out;
    Clock::time_point fence_answered{}, gone{};
    const auto started = Clock::now();
    const auto latency = std::chrono::milliseconds{latency_ms};

    for (;;) {
        const auto now = Clock::now();
        if (now - started > std::chrono::seconds{10}) break;
        while (!due.empty() && due.front().at <= now) {
            (void)!::write(master, due.front().bytes.data(), due.front().bytes.size());
            if (due.front().da1) fence_answered = Clock::now();
            due.pop_front();
        }
        if (!out.exited) {
            int st = 0;
            if (::waitpid(pid, &st, WNOHANG) == pid) {
                out.exited = true;
                out.code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
                gone = Clock::now();
            }
        }
        // The terminal keeps answering after the program is gone: that is
        // the whole problem. Stop once every answer has been written.
        if (out.exited && due.empty()) break;

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(master, &rfds);
        timeval tv{0, 1000};
        if (::select(master + 1, &rfds, nullptr, nullptr, &tv) > 0) {
            char chunk[4096];
            const ssize_t n = ::read(master, chunk, sizeof chunk);
            if (n > 0) seen.append(chunk, static_cast<std::size_t>(n));
        }
        for (;;) {
            const auto da1 = seen.find("\x1b[c", pos);
            const auto dsr = seen.find("\x1b[5n", pos);
            if (da1 == std::string::npos && dsr == std::string::npos) break;
            const bool is_da1 = da1 < dsr;
            if (is_da1) ++out.da1_asked;
            pos = (is_da1 ? da1 + 3 : dsr + 4);
            if (answers)
                due.push_back({Clock::now() + latency,
                               is_da1 ? "\x1b[?62;4c" : "\x1b[0n", is_da1});
        }
    }
    if (!out.exited) { ::kill(pid, SIGKILL); ::waitpid(pid, nullptr, 0); }
    if (out.exited && fence_answered != Clock::time_point{})
        out.exit_after_fence_ms =
            std::chrono::duration<double, std::milli>(gone - fence_answered).count();

    // What the next reader of this terminal (the shell) would get. The child
    // left the pty cooked, where only whole lines are readable: make it raw.
    termios raw{};
    if (::tcgetattr(slave, &raw) == 0) {
        ::cfmakeraw(&raw);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        (void)::tcsetattr(slave, TCSANOW, &raw);
    }
    (void)::fcntl(slave, F_SETFL, ::fcntl(slave, F_GETFL) | O_NONBLOCK);
    char buf[256];
    for (;;) {
        const ssize_t n = ::read(slave, buf, sizeof buf);
        if (n <= 0) break;
        out.left.append(buf, static_cast<std::size_t>(n));
    }
    ::close(slave);
    ::close(master);
    return out;
}

void show(const char* what, const Outcome& o) {
    std::fprintf(stderr, "%s: exited=%d code=%d da1=%d after_fence=%.1f ms left=%zu bytes\n",
                 what, o.exited, o.code, o.da1_asked, o.exit_after_fence_ms, o.left.size());
}

} // namespace

int main() {
    // 1. A link slower than any fixed wait worth making.
    {
        const Outcome o = run(30, true);
        show("30 ms latency", o);
        CHECK(o.exited && o.code == 0);
        CHECK(o.da1_asked == 2);          // create's, and the exit's fence
        CHECK(o.left.empty());            // nothing for the shell to read
    }
    // 2. A local terminal: the exit follows the answer, not a deadline.
    {
        const Outcome o = run(0, true);
        show("no latency", o);
        CHECK(o.exited && o.code == 0);
        CHECK(o.da1_asked == 2);
        CHECK(o.left.empty());
        CHECK(o.exit_after_fence_ms >= 0 && o.exit_after_fence_ms < 100);
    }
    // 3. A terminal that answers nothing is asked nothing more, and the exit
    //    does not wait on it.
    {
        const Outcome o = run(0, false);
        show("silent terminal", o);
        CHECK(o.exited && o.code == 0);
        CHECK(o.da1_asked == 1);
        CHECK(o.left.empty());
    }
    return 0;
}

#else  // non-POSIX

int main() { return 0; }

#endif
