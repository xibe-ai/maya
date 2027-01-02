#include <maya/terminal/job_control.hpp>

#include <maya/core/target.hpp>

#if MAYA_OS_WINDOWS

namespace maya {
JobControl::JobControl() noexcept = default;
JobControl::~JobControl() = default;
JobControl::Event JobControl::take() noexcept { return Event::none; }
void JobControl::stop_process() noexcept {}
void JobControl::yield(bool) noexcept {}
}  // namespace maya

#else

#include <atomic>
#include <cerrno>
#include <csignal>

#include <fcntl.h>
#include <unistd.h>

namespace maya {
namespace {

// The handler's only state: where to write. -1 when no JobControl is alive.
std::atomic<int> g_write{-1};
struct sigaction g_prior_stop{}, g_prior_cont{};   // loop thread only

extern "C" void on_job_signal(int sig) {
    const int saved = errno;
    const char c = sig == SIGCONT ? 'c' : 's';
    if (const int fd = g_write.load(std::memory_order_relaxed); fd >= 0)
        (void)!::write(fd, &c, 1);
    errno = saved;
}

void catch_signals() noexcept {
    struct sigaction sa{};
    sa.sa_handler = on_job_signal;
    sa.sa_flags   = SA_RESTART;
    sigemptyset(&sa.sa_mask);        // unqualified: a macro on macOS
    // An ignored SIGTSTP stays ignored: whoever started us meant it.
    if (g_prior_stop.sa_handler != SIG_IGN) ::sigaction(SIGTSTP, &sa, nullptr);
    ::sigaction(SIGCONT, &sa, nullptr);
}

void restore_signals() noexcept {
    ::sigaction(SIGTSTP, &g_prior_stop, nullptr);
    ::sigaction(SIGCONT, &g_prior_cont, nullptr);
}

}  // namespace

JobControl::JobControl() noexcept {
    if (g_write.load(std::memory_order_relaxed) >= 0) return;   // one at a time
    int fds[2];
    if (::pipe(fds) != 0) return;
    for (const int fd : fds) {
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        (void)::fcntl(fd, F_SETFL, O_NONBLOCK);
    }
    read_  = fds[0];
    write_ = fds[1];
    ::sigaction(SIGTSTP, nullptr, &g_prior_stop);
    ::sigaction(SIGCONT, nullptr, &g_prior_cont);
    g_write.store(write_, std::memory_order_relaxed);
    catch_signals();
}

JobControl::~JobControl() {
    if (read_ == platform::invalid_handle) return;
    restore_signals();
    g_write.store(-1, std::memory_order_relaxed);
    ::close(read_);
    ::close(write_);
}

JobControl::Event JobControl::take() noexcept {
    Event out = Event::none;
    if (read_ == platform::invalid_handle) return out;
    char buf[32];
    for (ssize_t n; (n = ::read(read_, buf, sizeof buf)) > 0;)
        for (ssize_t i = 0; i < n; ++i) {
            if (buf[i] == 's') out = Event::stop;
            else if (out == Event::none) out = Event::resumed;
        }
    return out;
}

void JobControl::stop_process() noexcept {
    struct sigaction dfl{};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    ::sigaction(SIGTSTP, &dfl, nullptr);
    (void)::raise(SIGTSTP);          // returns after SIGCONT
    catch_signals();
}

void JobControl::yield(bool to_child) noexcept {
    if (read_ == platform::invalid_handle) return;
    if (to_child) { restore_signals(); return; }
    catch_signals();
    (void)take();
}

}  // namespace maya

#endif
