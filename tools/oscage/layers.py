#!/usr/bin/env python3
"""Run a command under N inherited Landlock layers.

Usage: layers.py N COMMAND [ARGS...]

Restricts this process with N Landlock layers, each handling and granting
read on "/" only (so it refuses nothing a test reads), then execs COMMAND,
which inherits them. Landlock allows 16 layers on one thread: under 16, the
next restriction fails with E2BIG -- what naab-lang meets when it confines a
Python block's thread (decision 20) or a child process it starts (decision 25)
inside a process that is already that deeply confined. Under 15 the next one
still fits. Used by test_python_confinement.sh PC-16/PC-24 and
test_os_confinement.sh OC-20 (docs/plan-os-confinement.md).

A step that fails prints "LAYERS_FAIL <step> <errno>" and exits 97, which a
test reads as UNMEASURABLE. Linux only; standard library only.
"""

import ctypes
import os
import struct
import sys

SYS_CREATE_RULESET = 444
SYS_ADD_RULE = 445
SYS_RESTRICT_SELF = 446
PR_SET_NO_NEW_PRIVS = 38
LANDLOCK_RULE_PATH_BENEATH = 1
READ_FILE = 1 << 2


def fail(step):
    sys.stderr.write("LAYERS_FAIL %s %d\n" % (step, ctypes.get_errno()))
    sys.exit(97)


def main():
    if len(sys.argv) < 3:
        sys.stderr.write("usage: layers.py N COMMAND [ARGS...]\n")
        return 2
    libc = ctypes.CDLL(None, use_errno=True)
    libc.syscall.restype = ctypes.c_long
    n = int(sys.argv[1])
    for _ in range(n):
        attr = struct.pack("=Q", READ_FILE)
        buf = ctypes.create_string_buffer(attr)
        fd = libc.syscall(SYS_CREATE_RULESET, buf, ctypes.c_size_t(len(attr)), 0)
        if fd < 0:
            fail("create")
        root = os.open("/", os.O_PATH)
        rule = ctypes.create_string_buffer(struct.pack("=Qi", READ_FILE, root))
        if libc.syscall(SYS_ADD_RULE, fd, LANDLOCK_RULE_PATH_BENEATH, rule, 0) != 0:
            fail("add")
        if libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0:
            fail("no_new_privs")
        if libc.syscall(SYS_RESTRICT_SELF, fd, 0) != 0:
            fail("restrict")
        os.close(root)
        os.close(fd)
    os.execv(sys.argv[2], sys.argv[2:])
    return 1


if __name__ == "__main__":
    sys.exit(main())
