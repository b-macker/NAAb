#!/usr/bin/env python3
"""Runs a program in a terminal of its own and types for it.

  typed.py SECONDS STEPS.json PROGRAM [ARGUMENT...]

STEPS is a list; each step is one of
  "text"            typed in one go, as a paste arrives ("\\n" is the Enter key, "\\u0004" Ctrl-D)
  {"see": "text"}   wait until the program has written this, after what the last step saw
  {"wait": 0.3}     wait that many seconds
What the program wrote goes to stdout; the exit status is the program's, 97 when a
"see" never came, 98 when it did not end, 99 when there is no terminal to be had.
"""
import json
import os
import select
import signal
import sys
import time


def main():
    try:
        import pty           # not on Windows
    except ImportError:
        return 99
    limit, argv = float(sys.argv[1]), sys.argv[3:]
    with open(sys.argv[2], encoding="utf-8") as f:
        steps = json.load(f)
    try:
        pid, fd = pty.fork()
    except OSError:
        return 99
    if pid == 0:
        os.execvp(argv[0], argv)
    end, out, seen, status = time.monotonic() + limit, b"", 0, None

    def read(seconds):
        nonlocal out
        ready, _, _ = select.select([fd], [], [], max(0, seconds))
        if not ready:
            return True
        try:
            more = os.read(fd, 65536)
        except OSError:      # Linux: the program closed the terminal
            return False
        out += more
        return bool(more)

    for step in steps:
        if isinstance(step, str):
            data = step.encode()
            while data:      # a terminal takes only so much at once
                try:
                    data = data[os.write(fd, data[:512]):]
                except OSError:      # macOS: the program has ended, so nobody reads this
                    break
                read(0)
        elif "wait" in step:
            until = time.monotonic() + step["wait"]
            while time.monotonic() < until and read(until - time.monotonic()):
                pass
        else:
            want = step["see"].encode()
            while out.find(want, seen) < 0:
                if time.monotonic() > end or not read(0.2):
                    if out.find(want, seen) < 0:
                        status = 97
                    break
            if status:
                break
            seen = out.find(want, seen) + len(want)
    while status is None and time.monotonic() < end and read(0.2):
        pass
    while status is None and time.monotonic() < end:
        done, code = os.waitpid(pid, os.WNOHANG)
        if done:
            status = os.waitstatus_to_exitcode(code)
            pid = 0
        else:
            time.sleep(0.05)
    if pid:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        status = status or 98
    sys.stdout.buffer.write(out.replace(b"\r\n", b"\n"))
    sys.stdout.buffer.flush()
    return status if status >= 0 else 128 - status


sys.exit(main())
