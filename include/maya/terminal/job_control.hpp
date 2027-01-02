#pragma once
// maya::JobControl -- being stopped and continued by the shell.
//
// A stop that comes from outside (`kill -TSTP`, a shell's `suspend` of the
// job) finds the terminal in raw mode with the UI's modes on, and by default
// leaves it that way for the shell. And after `fg` nothing puts raw mode
// back. This turns both signals into something the host's loop can wait on,
// so it can give the terminal back first, stop, and take it again after.
//
// One at a time, on the loop thread. Nothing happens on Windows, which has
// no job control: handle() is invalid there.

#include "../platform/io.hpp"

namespace maya {

class JobControl {
public:
    JobControl() noexcept;      // installs the handlers
    ~JobControl();              // puts back what was there
    JobControl(const JobControl&)            = delete;
    JobControl& operator=(const JobControl&) = delete;

    enum class Event { none, stop, resumed };

    /// Readable when take() has something; invalid_handle when not installed.
    [[nodiscard]] platform::NativeHandle handle() const noexcept { return read_; }

    /// What came in since the last call. A stop wins over a continue.
    [[nodiscard]] Event take() noexcept;

    /// Stop this process the way the signal would have, and return when it is
    /// continued. Like the default action, it does nothing in a process group
    /// no shell looks after: nobody could continue it.
    void stop_process() noexcept;

    /// Give the signals their old meaning while a child owns the terminal. An
    /// editor's Ctrl+Z stops its whole group, this process with it, and that
    /// is how the shell learns the job stopped.
    void yield(bool to_child) noexcept;

private:
    platform::NativeHandle read_  = platform::invalid_handle;
    platform::NativeHandle write_ = platform::invalid_handle;
};

}  // namespace maya
