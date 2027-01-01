#!/usr/bin/env python3
"""The terminal must come back on SIGTERM, SIGINT (Ctrl-C) and exit."""
import fcntl
import os
import pty
import signal
import subprocess
import sys
import termios
import time

LEAVE = b"\x1b[0m\x1b[?25h\x1b[?1049l"
ENTER = b"\x1b[?1049h\x1b[?25l"


def run_case(client, how):
    master, slave = pty.openpty()
    before = termios.tcgetattr(slave)
    def make_ctty():
        os.setsid()
        fcntl.ioctl(slave, termios.TIOCSCTTY, 0)

    proc = subprocess.Popen([client], stdin=slave, stdout=slave,
                            stderr=subprocess.PIPE, close_fds=True,
                            pass_fds=(slave,), preexec_fn=make_ctty)
    os.close(slave)
    assert proc.stderr.readline() == b"READY\n"
    during = termios.tcgetattr(master)
    assert not (during[3] & termios.ICANON), "raw mode not set"
    assert not (during[3] & termios.ECHO), "echo still on"
    if how == "ctrl-c":
        os.write(master, b"\x03")
        want = -signal.SIGINT
    else:
        proc.send_signal(how)
        want = -how
    out = b""
    deadline = time.time() + 5
    os.set_blocking(master, False)
    while time.time() < deadline:
        try:
            chunk = os.read(master, 65536)
            if chunk:
                out += chunk
        except BlockingIOError:
            pass
        except OSError:
            break
        if proc.poll() is not None:
            try:
                while True:
                    chunk = os.read(master, 65536)
                    if not chunk:
                        break
                    out += chunk
            except OSError:
                pass
            break
        time.sleep(0.02)
    rc = proc.wait(timeout=5)
    after = termios.tcgetattr(master)
    os.close(master)
    assert rc == want, (how, rc, want)
    assert ENTER in out, out
    assert LEAVE in out, (how, out)
    assert after[3] & termios.ICANON, "ICANON not restored"
    assert after[3] & termios.ECHO, "ECHO not restored"
    assert after[3] == before[3], (before[3], after[3])
    print(f"{how}: terminal restored, exit {rc}")


def main():
    client = sys.argv[1]
    run_case(client, signal.SIGTERM)
    run_case(client, signal.SIGINT)
    run_case(client, "ctrl-c")
    print("signal checks passed")


if __name__ == "__main__":
    main()
