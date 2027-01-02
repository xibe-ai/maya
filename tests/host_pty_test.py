#!/usr/bin/env python3
"""tests/host_pty_test.py — maya on jaal, driven in a REAL terminal.

Unit tests can't catch what this catches. Every bug below was found by this
harness and was invisible to the 67 unit tests jaal already had, because each
one lives in the seam between a real terminal, a real signal and a real
renderer:

  * keystrokes updated the model but never reached the screen: jaal folded a
    host event inside route(), so the next step() reported "no change" and
    the host never redrew (fixed in jaal: route() carries the change)
  * every keystroke drew the PREVIOUS model: maya's renderer defers a frame
    under load and expects its loop to retry within a few ms; jaal's loop
    didn't know (fixed: host.owes_frame() / host.wait_hint())
  * resizes were silently dropped: maya's terminal layer leaves SIGWINCH at
    SIG_IGN, and jaal treated that as "leave ignored" (fixed: an inherited
    SIG_IGN is honoured only for signals that STOP a process)
  * the host had no way to hear about a resize at all (fixed:
    host.on_signal)

It reads the SCREEN, through a terminal emulator (pyte), not the byte stream:
maya draws diffs with cursor moves, so the text on the wire is never the text
on the screen. And it waits for output to go QUIET rather than sleeping a
fixed time, so it tests behaviour instead of timing.

    python3 tests/host_pty_test.py build/host_probe

Needs: pip install pyte. Exits non-zero on the first failure.
"""
import fcntl
import os
import pty
import re
import select
import signal
import struct
import sys
import termios
import time

try:
    import pyte
except ImportError:
    print("SKIP: needs pyte (pip install pyte)")
    sys.exit(77)   # ctest SKIP_RETURN_CODE: reported as skipped, not passed

BIN = sys.argv[1] if len(sys.argv) > 1 else "build/host_probe"
failures = 0


def check(cond, what):
    global failures
    print(("  ok    " if cond else "  FAIL  ") + what)
    if not cond:
        failures += 1


def set_size(fd, rows, cols):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))


pid, fd = pty.fork()
if pid == 0:
    os.execv(BIN, [BIN])

set_size(fd, 24, 80)
screen = pyte.Screen(80, 24)
stream = pyte.ByteStream(screen)


def settle(quiet=0.25, cap=3.0):
    """Feed output to the emulator until nothing arrives for `quiet` s."""
    end, last = time.time() + cap, time.time()
    while time.time() < end:
        ready, _, _ = select.select([fd], [], [], 0.02)
        if ready:
            try:
                stream.feed(os.read(fd, 65536))
                last = time.time()
            except OSError:
                return
        elif time.time() - last > quiet:
            return


def field(name):
    for line in screen.display:
        m = re.search(name + r": ?(-?[\dx]+)", line)
        if m:
            return m.group(1)
    return None


def ticks():
    v = field("ticks")
    return int(v) if v is not None else None


settle(0.4)
check(field("count") == "0", "first frame drawn, count 0")
check(field("terminal") == "80x24", "program told its size before first frame")

os.write(fd, b"+")
settle()
check(field("count") == "1", "a single key reaches the screen (route() redraw)")

os.write(fd, b"++")
settle()
check(field("count") == "3", "a burst of keys all land, none dropped")

os.write(fd, b"-")
settle()
check(field("count") == "2", "each key draws ITS model, not the previous one")

# timer: measure the cadence, not a count after a sleep
os.write(fd, b" ")
settle(0.1)
t0, s0 = ticks(), time.time()
settle(quiet=10, cap=2.0)
t1, s1 = ticks(), time.time()
n = (t1 or 0) - (t0 or 0)
period_ms = (s1 - s0) / n * 1000 if n else 0
check(6 <= n <= 9 and 200 <= period_ms <= 300,
      f"a 250ms timer ticks at its period ({n} ticks, {period_ms:.0f} ms each)")

os.write(fd, b" ")
settle()
stopped_at = ticks()
settle(quiet=10, cap=0.8)
check(ticks() == stopped_at, "a Sub that goes away stops (no tick after unsubscribe)")

set_size(fd, 30, 100)
screen.resize(30, 100)
os.kill(pid, signal.SIGWINCH)
settle()
check(field("terminal") == "100x30", "SIGWINCH reaches the program as a resize")

os.write(fd, b"q")
t_end, rc = time.time() + 3, None
while time.time() < t_end:
    w = os.waitpid(pid, os.WNOHANG)
    if w[0] != 0:
        rc = os.waitstatus_to_exitcode(w[1])
        break
    settle(0.05, 0.1)
check(rc == 0, f"'q' quits with exit 0 (got {rc})")
if rc is None:
    os.kill(pid, signal.SIGKILL)


# Job control, with this script's child standing in for the shell: it starts the
# program in its own group, and on a stop takes the terminal, notes whether it
# was left usable, and continues the program.
def job_shell(out, sig):
    signal.signal(signal.SIGTTOU, signal.SIG_IGN)
    kid = os.fork()
    if kid == 0:
        os.setpgid(0, 0)
        os.tcsetpgrp(0, os.getpid())
        signal.signal(signal.SIGTTOU, signal.SIG_DFL)
        os.execv(BIN, [BIN])
    time.sleep(0.8)
    os.kill(kid, sig)
    _, st = os.waitpid(kid, os.WUNTRACED)
    os.tcsetpgrp(0, os.getpgrp())
    cooked = bool(termios.tcgetattr(0)[3] & termios.ICANON)
    # What a shell does before its prompt, whatever state it finds.
    mode = termios.tcgetattr(0)
    mode[3] |= termios.ICANON | termios.ECHO
    termios.tcsetattr(0, termios.TCSANOW, mode)
    os.tcsetpgrp(0, kid)
    os.kill(kid, signal.SIGCONT)
    time.sleep(0.5)
    raw = not termios.tcgetattr(0)[3] & termios.ICANON
    os.write(out, b"%d%d%d" % (os.WIFSTOPPED(st), cooked, raw))
    os.waitpid(kid, 0)
    os._exit(0)


for sig, name in ((signal.SIGTSTP, "SIGTSTP"), (signal.SIGSTOP, "SIGSTOP")):
    r, w = os.pipe()
    pid, fd = pty.fork()
    if pid == 0:
        job_shell(w, sig)
    set_size(fd, 24, 80)
    screen.reset()
    screen.resize(24, 80)
    end, got = time.time() + 6, b""
    while time.time() < end and not got:
        settle(0.05, 0.1)
        if select.select([r], [], [], 0)[0]:
            got = os.read(r, 3)
    check(got[:1] == b"1", f"{name} stops the program")
    if sig == signal.SIGTSTP:      # SIGSTOP gives no chance to tidy up
        check(got[1:2] == b"1", f"{name} hands the shell a cooked terminal")
    check(got[2:] == b"1", f"{name}: raw mode is back after it is continued")
    os.write(fd, b"+")
    settle()
    check(field("count") == "1", f"{name}: keys work after it is continued")
    os.write(fd, b"q")
    settle(0.3)
    os.close(fd)
    os.waitpid(pid, 0)

print(f"\nhost_pty_test: {'ok' if failures == 0 else f'{failures} FAILED'}")
sys.exit(1 if failures else 0)
