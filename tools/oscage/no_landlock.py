#!/usr/bin/env python3
"""Run a command on a kernel that seems to have no Landlock.

Usage: no_landlock.py COMMAND [ARGS...]

Installs a seccomp filter that answers ENOSYS to the three Landlock system
calls (444-446, the same on every architecture) and then execs COMMAND, so a
test can measure what naab-lang does where Landlock is missing --
security.os_confinement "auto" runs unconfined and warns, "required" refuses
-- without a test hook in the shipped binary (Bundle 24 PR 3; Review 11 in
docs/plan-os-confinement.md). Every other system call is allowed. The filter
needs no_new_privs, which it sets: COMMAND and its children run with it.

Linux on x86_64 or aarch64 only; anywhere else it prints why and exits 2, which
a test reads as UNMEASURABLE. Standard library only.
"""

import ctypes
import os
import platform
import struct
import sys

PR_SET_NO_NEW_PRIVS = 38
PR_SET_SECCOMP = 22
SECCOMP_MODE_FILTER = 2
SECCOMP_RET_ALLOW = 0x7FFF0000
SECCOMP_RET_ERRNO = 0x00050000
ENOSYS = 38

# BPF opcodes
BPF_LD_W_ABS = 0x20    # BPF_LD | BPF_W | BPF_ABS
BPF_JEQ_K = 0x15       # BPF_JMP | BPF_JEQ | BPF_K
BPF_RET_K = 0x06       # BPF_RET | BPF_K

AUDIT_ARCH = {
    "x86_64": 0xC000003E,
    "aarch64": 0xC00000B7,
}
LANDLOCK_SYSCALLS = (444, 445, 446)


def insn(code, jt, jf, k):
    return struct.pack("HBBI", code, jt, jf, k)


def build_filter(arch):
    # seccomp_data: nr at offset 0, arch at offset 4.
    prog = [
        insn(BPF_LD_W_ABS, 0, 0, 4),
        # A different architecture (an x32 or compat call): allow, untouched.
        insn(BPF_JEQ_K, 0, 4, arch),
        insn(BPF_LD_W_ABS, 0, 0, 0),
        insn(BPF_JEQ_K, 3, 0, LANDLOCK_SYSCALLS[0]),
        insn(BPF_JEQ_K, 2, 0, LANDLOCK_SYSCALLS[1]),
        insn(BPF_JEQ_K, 1, 0, LANDLOCK_SYSCALLS[2]),
        insn(BPF_RET_K, 0, 0, SECCOMP_RET_ALLOW),
        insn(BPF_RET_K, 0, 0, SECCOMP_RET_ERRNO | ENOSYS),
    ]
    return b"".join(prog), len(prog)


def main(argv):
    if len(argv) < 2:
        sys.stderr.write(__doc__)
        return 2
    if not sys.platform.startswith("linux"):
        sys.stderr.write("no_landlock: not Linux\n")
        return 2
    arch = AUDIT_ARCH.get(platform.machine())
    if arch is None:
        sys.stderr.write("no_landlock: unsupported architecture %s\n" % platform.machine())
        return 2
    libc = ctypes.CDLL(None, use_errno=True)
    code, n = build_filter(arch)
    buf = ctypes.create_string_buffer(code, len(code))

    class SockFprog(ctypes.Structure):
        _fields_ = [("len", ctypes.c_ushort), ("filter", ctypes.c_void_p)]

    fprog = SockFprog(n, ctypes.cast(buf, ctypes.c_void_p))
    if libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0:
        sys.stderr.write("no_landlock: prctl(NO_NEW_PRIVS) failed: errno %d\n" % ctypes.get_errno())
        return 2
    if libc.prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, ctypes.byref(fprog), 0, 0) != 0:
        sys.stderr.write("no_landlock: prctl(SECCOMP) failed: errno %d\n" % ctypes.get_errno())
        return 2
    try:
        os.execvp(argv[1], argv[1:])
    except OSError as e:
        sys.stderr.write("no_landlock: exec %s: %s\n" % (argv[1], e))
        return 2
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
