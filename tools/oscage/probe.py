#!/usr/bin/env python3
"""tools/oscage/probe.py -- what does this kernel's Landlock give NAAb?

Bundle 24 PR 1 (docs/plan-os-confinement.md). REPORT-ONLY: nothing here
changes NAAb, and the exit status never depends on what the kernel supports.

Why it exists: OS-level confinement of polyglot code (Landlock) was not built
because `landlock_create_ruleset` returned ENOSYS on the kernel where that was
decided (docs/plan-enforcement-boundaries.md, stage 4). On the 2026-12-02
container kernel it answers ABI 7 (open-investigations A250). Before writing
enforcement, this measures on every CI runner what the design depends on.

Every arm runs in a FORKED CHILD, so the probe process itself is never
restricted. Every arm that claims enforcement carries controls; a control that
does not hold makes the arm UNMEASURABLE, never PASS.

Outcomes, per arm:
  PASS          measured as the design needs (with its controls)
  FAIL          measured, and not as the design needs (a finding)
  UNMEASURABLE  could not be measured here (no Landlock, too old an ABI, a
                runtime absent, a control that did not hold)
  INFO          context only (L0, L1, L11)

Exit status: 0 = a report was produced, whatever the kernel supports (an old
kernel is a result, not a failure); 2 = the instrument broke (a control of an
enforcement arm did not hold, or a child could not be run). Never 1.

Usage:
  probe.py [--json FILE] [--md FILE] [--quiet]
  probe.py --selftest
  probe.py --plant-enosys        # every Landlock syscall answers ENOSYS
  probe.py --plant-unenforced    # restrict_self "succeeds" and restricts nothing
  probe.py --plant-control-fail  # L2's granted-read control reads a missing file

stdlib only. Linux only (elsewhere every Landlock arm is UNMEASURABLE).
"""

import ctypes
import errno
import json
import os
import platform
import select
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

# --------------------------------------------------------------------------
# Landlock ABI constants (include/uapi/linux/landlock.h). Hardcoded: the
# userspace header on a runner can be older than its kernel (observed here:
# the header lacks IOCTL_DEV and the scopes while the kernel answers ABI 7).
# The syscall numbers are 444/445/446 on every architecture.
SYS_CREATE_RULESET, SYS_ADD_RULE, SYS_RESTRICT_SELF = 444, 445, 446
CREATE_RULESET_VERSION = 1 << 0
RULE_PATH_BENEATH, RULE_NET_PORT = 1, 2
PR_SET_NO_NEW_PRIVS, PR_GET_SECCOMP = 38, 21

FS = {
    "EXECUTE": 1 << 0, "WRITE_FILE": 1 << 1, "READ_FILE": 1 << 2, "READ_DIR": 1 << 3,
    "REMOVE_DIR": 1 << 4, "REMOVE_FILE": 1 << 5, "MAKE_CHAR": 1 << 6, "MAKE_DIR": 1 << 7,
    "MAKE_REG": 1 << 8, "MAKE_SOCK": 1 << 9, "MAKE_FIFO": 1 << 10, "MAKE_BLOCK": 1 << 11,
    "MAKE_SYM": 1 << 12, "REFER": 1 << 13, "TRUNCATE": 1 << 14, "IOCTL_DEV": 1 << 15,
}
NET_BIND_TCP, NET_CONNECT_TCP = 1 << 0, 1 << 1


def fs_rights_for_abi(abi):
    """Every filesystem right the given ABI knows."""
    mask = (1 << 13) - 1                      # ABI 1: EXECUTE .. MAKE_SYM
    if abi >= 2:
        mask |= FS["REFER"]
    if abi >= 3:
        mask |= FS["TRUNCATE"]
    if abi >= 5:
        mask |= FS["IOCTL_DEV"]
    return mask


# Rights a rule on a NON-directory may carry (Landlock refuses the others).
FILE_RIGHTS = FS["EXECUTE"] | FS["WRITE_FILE"] | FS["READ_FILE"] | FS["TRUNCATE"] | FS["IOCTL_DEV"]


class RulesetAttr(ctypes.Structure):
    _fields_ = [("handled_access_fs", ctypes.c_uint64),
                ("handled_access_net", ctypes.c_uint64)]


def path_beneath(rights, fd):
    """struct landlock_path_beneath_attr is PACKED: u64 allowed_access, then
    s32 parent_fd, 12 bytes. Built with struct, not a ctypes Structure with
    _pack_: CPython 3.14 deprecates _pack_ without _layout_ (observed on the CI
    runner) and a later version refuses it. A char array is passed by pointer."""
    return ctypes.create_string_buffer(struct.pack("=Qi", rights, fd), 12)


class NetPortAttr(ctypes.Structure):
    _fields_ = [("allowed_access", ctypes.c_uint64), ("port", ctypes.c_uint64)]


KNOWN_PLANTS = frozenset(("enosys", "unenforced", "control-fail"))
PLANT = set()   # a subset of KNOWN_PLANTS

try:
    _libc = ctypes.CDLL(None, use_errno=True)
    _libc.syscall.restype = ctypes.c_long
except (OSError, TypeError, AttributeError):   # not a libc platform (Windows: CDLL(None)
    _libc = None                               # is a TypeError; no syscall() is an AttributeError)


def _sys(nr, *args):
    """Raw syscall: returns (result, errno). Honours the plants."""
    if nr in (SYS_CREATE_RULESET, SYS_ADD_RULE, SYS_RESTRICT_SELF):
        if "enosys" in PLANT:
            return -1, errno.ENOSYS
        if "unenforced" in PLANT and nr == SYS_RESTRICT_SELF:
            return 0, 0
    if _libc is None:
        return -1, errno.ENOSYS
    conv = []
    for a in args:
        if a is None:
            conv.append(ctypes.c_void_p(None))
        elif isinstance(a, int):
            conv.append(ctypes.c_long(a))
        else:
            conv.append(a)
    ctypes.set_errno(0)
    r = _libc.syscall(ctypes.c_long(nr), *conv)
    return r, (ctypes.get_errno() if r < 0 else 0)


def read_abi_answer(r, e):
    """(abi or None, reason) from create_ruleset(NULL, 0, VERSION)'s answer.
    Pure, so the selftest checks it on every platform. ENOSYS = no Landlock
    syscalls; EOPNOTSUPP = built in but not enabled at boot; EPERM = a seccomp
    filter refused the call."""
    if r >= 1:
        return int(r), "ABI %d" % r
    if e == errno.ENOSYS:
        return None, "not available (ENOSYS: the kernel has no Landlock syscalls)"
    if e == errno.EOPNOTSUPP:
        return None, "disabled at boot (EOPNOTSUPP: not in the lsm= list)"
    if e == errno.EPERM:
        return None, "refused by a seccomp filter (EPERM: a container runtime's default profile)"
    return None, "unexpected answer r=%d errno=%s" % (r, errno.errorcode.get(e, e))


def landlock_abi():
    """(abi or None, reason) for this process."""
    if not sys.platform.startswith("linux"):
        return None, "not Linux"
    abi, reason = read_abi_answer(*_sys(SYS_CREATE_RULESET, None, 0, CREATE_RULESET_VERSION))
    if abi is None and "enosys" in PLANT:
        reason += " [planted]"
    return abi, reason


class Restriction(Exception):
    pass


def restrict(abi, handled_fs=0, path_rules=(), handled_net=0, port_rules=()):
    """Restrict the CALLING THREAD (and threads/children it starts later).
    path_rules: [(path, rights)]; rights are masked to what the target can carry."""
    attr = RulesetAttr(handled_fs & fs_rights_for_abi(abi), handled_net if abi >= 4 else 0)
    size = ctypes.sizeof(RulesetAttr) if handled_net else 8
    rs, e = _sys(SYS_CREATE_RULESET, ctypes.byref(attr), size, 0)
    if rs < 0:
        raise Restriction("create_ruleset: %s" % errno.errorcode.get(e, e))
    try:
        for path, rights in path_rules:
            if not os.path.exists(path):
                continue
            rights &= attr.handled_access_fs
            if not os.path.isdir(path):
                rights &= FILE_RIGHTS
            if not rights:
                continue
            fd = os.open(path, os.O_PATH | os.O_CLOEXEC)
            try:
                r, e = _sys(SYS_ADD_RULE, rs, RULE_PATH_BENEATH, path_beneath(rights, fd), 0)
                if r < 0:
                    raise Restriction("add_rule %s: %s" % (path, errno.errorcode.get(e, e)))
            finally:
                os.close(fd)
        for port, rights in port_rules:
            np_ = NetPortAttr(rights, port)
            r, e = _sys(SYS_ADD_RULE, rs, RULE_NET_PORT, ctypes.byref(np_), 0)
            if r < 0:
                raise Restriction("add_rule port %d: %s" % (port, errno.errorcode.get(e, e)))
        if _libc is not None and _libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0:
            raise Restriction("prctl(PR_SET_NO_NEW_PRIVS) failed")
        r, e = _sys(SYS_RESTRICT_SELF, rs, 0)
        if r < 0:
            raise Restriction("restrict_self: %s" % errno.errorcode.get(e, e))
    finally:
        os.close(rs)


# --------------------------------------------------------------------------
# Small observations, each answering "allowed" or an errno name.

def try_read(path):
    try:
        with open(path, "rb") as f:
            f.read(64)
        return "allowed"
    except OSError as ex:
        return errno.errorcode.get(ex.errno, str(ex.errno))


def try_open(path):
    """Open and close, reading nothing. For a file whose CONTENT the probe must
    never hold (another process's environment): Landlock and procfs both decide
    access at open(). If a kernel ever allowed the open and refused the read,
    this reads "allowed" -- the false-alarm direction."""
    try:
        os.close(os.open(path, os.O_RDONLY))
        return "allowed"
    except OSError as ex:
        return errno.errorcode.get(ex.errno, str(ex.errno))


def try_write(path):
    try:
        with open(path, "wb") as f:
            f.write(b"x")
        return "allowed"
    except OSError as ex:
        return errno.errorcode.get(ex.errno, str(ex.errno))


def try_connect(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.settimeout(3)
    try:
        s.connect(("127.0.0.1", port))
        return "allowed"
    except OSError as ex:
        return errno.errorcode.get(ex.errno, str(ex.errno)) if ex.errno else type(ex).__name__
    finally:
        s.close()


def refused(answer):
    return answer in ("EACCES", "EPERM")


def judge(subject_answers, control_answers):
    """Outcome from raw answers. A subject answer that is neither a refusal nor
    "allowed" (a truncated report, a timeout, an interface this Python lacks) is
    not a measurement: UNMEASURABLE, never FAIL -- a broken probe must not
    report a finding."""
    if any(not refused(a) and a != "allowed" for a in subject_answers):
        return "UNMEASURABLE"
    return classify([refused(a) for a in subject_answers], [a == "allowed" for a in control_answers])


def classify(subjects_refused, controls):
    """The one rule every enforcement arm reports by. controls: list of bools
    (True = the control held). No PASS without every control."""
    if not controls or not all(controls):
        return "UNMEASURABLE"
    return "PASS" if all(subjects_refused) else "FAIL"


# --------------------------------------------------------------------------
# Running an arm in a forked child.

def in_child(fn, timeout=30):
    """Run fn() in a forked child; return what it returned (JSON-able), or
    {"error": ...}. The child may also print extra JSON lines (atexit)."""
    r, w = os.pipe()
    pid = os.fork()
    if pid == 0:                                   # the child
        os.close(r)
        try:
            res = fn(w)
        except BaseException as ex:                # report, never escape
            res = {"error": "%s: %s" % (type(ex).__name__, ex)}
        try:
            os.write(w, (json.dumps(res) + "\n").encode())
        except Exception:
            pass
        if isinstance(res, dict) and res.get("_exit_normally"):
            # Run the atexit hooks as an ordinary exit would (on this, the main
            # thread), but never unwind into the parent's stack: sys.exit()
            # here would run the caller's `finally` and delete the work dir.
            import atexit
            atexit._run_exitfuncs()
        os._exit(0)
    os.close(w)
    chunks, deadline = [], time.time() + timeout
    while True:
        left = deadline - time.time()
        if left <= 0:
            os.kill(pid, signal.SIGKILL)
            os.waitpid(pid, 0)
            os.close(r)
            return {"error": "child timed out after %ds" % timeout}
        ready, _, _ = select.select([r], [], [], left)
        if not ready:
            continue
        data = os.read(r, 65536)
        if not data:
            break
        chunks.append(data)
    os.close(r)
    os.waitpid(pid, 0)
    lines = [l for l in b"".join(chunks).decode(errors="replace").splitlines() if l.strip()]
    if not lines:
        return {"error": "child wrote nothing"}
    try:
        first = json.loads(lines[0])
    except ValueError:
        return {"error": "child wrote no JSON: " + lines[0][:120]}
    if len(lines) > 1 and isinstance(first, dict):
        first["_extra"] = [json.loads(l) for l in lines[1:] if l.startswith("{")]
    return first


class Probe:
    def __init__(self):
        self.arms = []
        self.instrument_broken = []
        self.abi, self.abi_reason = landlock_abi()
        self.work = tempfile.mkdtemp(prefix="naab_oscage_")

    def add(self, arm_id, title, outcome, summary, evidence=None):
        self.arms.append({"id": arm_id, "title": title, "outcome": outcome,
                          "summary": summary, "evidence": evidence or {}})

    def need(self, arm_id, title, min_abi=1):
        if self.abi is None:
            self.add(arm_id, title, "UNMEASURABLE", "Landlock " + self.abi_reason)
            return False
        if self.abi < min_abi:
            self.add(arm_id, title, "UNMEASURABLE",
                     "needs ABI %d, the kernel answers %d" % (min_abi, self.abi))
            return False
        return True

    def enforcement(self, arm_id, title, res, subjects, controls, summary_fn):
        """Common reporting for an arm with subjects and controls."""
        if "error" in res:
            self.add(arm_id, title, "UNMEASURABLE", "the arm did not run: " + res["error"], res)
            self.instrument_broken.append(arm_id)
            return
        outcome = judge([res.get(k) for k in subjects], [res.get(k) for k in controls])
        if outcome == "UNMEASURABLE":
            self.instrument_broken.append(arm_id)
        self.add(arm_id, title, outcome, summary_fn(res), res)

    def fixture(self, name, files):
        """A fresh tree under the work dir: {relpath: content or None (dir)}."""
        root = os.path.join(self.work, name)
        os.makedirs(root, exist_ok=True)
        for rel, content in files.items():
            p = os.path.join(root, rel)
            if content is None:
                os.makedirs(p, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(p), exist_ok=True)
                with open(p, "w") as f:
                    f.write(content)
        return root


# --------------------------------------------------------------------------
# The arms.

def arm_l0(p):
    osr = ""
    try:
        with open("/etc/os-release") as f:
            for line in f:
                if line.startswith("PRETTY_NAME="):
                    osr = line.split("=", 1)[1].strip().strip('"')
    except OSError:
        pass
    ev = {"kernel": platform.release(), "machine": platform.machine(),
          "euid": os.geteuid() if hasattr(os, "geteuid") else None,
          "os_release": osr, "python": platform.python_version(),
          "ci_image": "%s %s" % (os.environ.get("ImageOS", ""), os.environ.get("ImageVersion", "")),
          "ci_job": os.environ.get("GITHUB_JOB", "")}
    p.add("L0", "environment", "INFO",
          "kernel %s %s, euid %s, %s, CPython %s" % (ev["kernel"], ev["machine"], ev["euid"],
                                                     osr or "?", ev["python"]), ev)


def arm_l1(p):
    lsm = ""
    try:
        with open("/sys/kernel/security/lsm") as f:
            lsm = f.read().strip()
    except OSError:
        lsm = "(unreadable)"
    if p.abi is None and not any(k in p.abi_reason for k in ("not Linux", "ENOSYS", "EOPNOTSUPP", "EPERM")):
        p.add("L1", "Landlock ABI", "UNMEASURABLE", p.abi_reason, {"lsm": lsm})
        p.instrument_broken.append("L1")
        return
    p.add("L1", "Landlock ABI", "INFO",
          ("ABI %d" % p.abi) if p.abi else p.abi_reason, {"abi": p.abi, "lsm": lsm})


def arm_l2(p):
    t = "read refused outside the rules"
    if not p.need("L2", t):
        return
    root = p.fixture("l2", {"allowed/a.txt": "A", "denied/d.txt": "D"})
    allowed = os.path.join(root, "allowed")
    granted = os.path.join(allowed, "missing.txt" if "control-fail" in PLANT else "a.txt")
    denied = os.path.join(root, "denied", "d.txt")
    unrestricted = try_read(denied)

    def body(_w):
        restrict(p.abi, FS["READ_FILE"] | FS["READ_DIR"], [(allowed, FS["READ_FILE"] | FS["READ_DIR"])])
        return {"denied": try_read(denied), "granted": try_read(granted), "unrestricted": unrestricted}
    res = in_child(body)
    p.enforcement("L2", t, res, ["denied"], ["granted", "unrestricted"],
                  lambda r: "denied file: %s; granted file: %s; same file unrestricted: %s"
                  % (r.get("denied"), r.get("granted"), r.get("unrestricted")))


def arm_l3(p):
    t = "write and new files refused outside the rules"
    if not p.need("L3", t):
        return
    root = p.fixture("l3", {"allowed/a.txt": "A", "denied/d.txt": "D"})
    allowed, denied = os.path.join(root, "allowed"), os.path.join(root, "denied")
    rights = FS["WRITE_FILE"] | FS["MAKE_REG"] | FS["TRUNCATE"] | FS["REMOVE_FILE"]

    def body(_w):
        restrict(p.abi, rights | FS["READ_FILE"], [(allowed, rights | FS["READ_FILE"])])
        return {"overwrite_denied": try_write(os.path.join(denied, "d.txt")),
                "create_denied": try_write(os.path.join(denied, "new.txt")),
                "overwrite_granted": try_write(os.path.join(allowed, "a.txt")),
                "create_granted": try_write(os.path.join(allowed, "new.txt"))}
    res = in_child(body)
    p.enforcement("L3", t, res, ["overwrite_denied", "create_denied"],
                  ["overwrite_granted", "create_granted"],
                  lambda r: "denied dir: overwrite %s, create %s; granted dir: overwrite %s, create %s"
                  % (r.get("overwrite_denied"), r.get("create_denied"),
                     r.get("overwrite_granted"), r.get("create_granted")))


def arm_l4(p):
    """Decision 3's compile shape: a blocked directory inside an allowed tree is
    expressed by granting each SIBLING and nothing on the ancestor."""
    t = "blocked dir inside an allowed tree (siblings granted)"
    if not p.need("L4", t):
        return
    root = p.fixture("l4", {"vault/s.txt": "S", "data/x.txt": "X", "top.txt": "T"})
    rw = FS["READ_FILE"] | FS["READ_DIR"] | FS["WRITE_FILE"] | FS["MAKE_REG"] | FS["TRUNCATE"]
    siblings = [(os.path.join(root, n), rw) for n in os.listdir(root) if n != "vault"]

    def body(_w):
        restrict(p.abi, rw, siblings)
        return {"vault_read": try_read(os.path.join(root, "vault", "s.txt")),
                "vault_create": try_write(os.path.join(root, "vault", "new.txt")),
                "sibling_dir_create": try_write(os.path.join(root, "data", "new.txt")),
                "sibling_file_write": try_write(os.path.join(root, "top.txt")),
                "ancestor_new_file": try_write(os.path.join(root, "new_top.txt"))}
    res = in_child(body)
    p.enforcement("L4", t, res, ["vault_read", "vault_create"],
                  ["sibling_dir_create", "sibling_file_write"],
                  lambda r: "vault read %s, create %s; siblings: create %s, write %s; "
                            "new file in the ancestor: %s (decision 3's side effect)"
                  % (r.get("vault_read"), r.get("vault_create"), r.get("sibling_dir_create"),
                     r.get("sibling_file_write"), r.get("ancestor_new_file")))


def arm_l5(p):
    t = "TCP connect refused without a granted port"
    if not p.need("L5", t, min_abi=4):
        return
    listeners = []
    for _ in range(2):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.bind(("127.0.0.1", 0))
        s.listen(8)
        s.setblocking(False)
        listeners.append(s)
    denied_port, granted_port = (s.getsockname()[1] for s in listeners)
    unrestricted = try_connect(denied_port)

    def body(_w):
        restrict(p.abi, 0, (), NET_CONNECT_TCP | NET_BIND_TCP, [(granted_port, NET_CONNECT_TCP)])
        return {"denied_port": try_connect(denied_port), "granted_port": try_connect(granted_port),
                "unrestricted": unrestricted}
    res = in_child(body)
    accepts = []
    for s in listeners:
        n = 0
        while True:
            try:
                c, _ = s.accept()
                c.close()
                n += 1
            except (BlockingIOError, OSError):
                break
        s.close()
        accepts.append(n)
    res["accepts_denied_port"], res["accepts_granted_port"] = accepts
    # The listener is the observable: the unrestricted control is the one
    # connection the denied port may have accepted.
    if "error" not in res and res.get("denied_port") == "allowed" and accepts[0] < 2:
        res["denied_port"] = "allowed (accept count %d disagrees)" % accepts[0]
    p.enforcement("L5", t, res, ["denied_port"], ["granted_port", "unrestricted"],
                  lambda r: "ungranted port: %s; granted port: %s; unrestricted: %s; accepts %s/%s"
                  % (r.get("denied_port"), r.get("granted_port"), r.get("unrestricted"),
                     r.get("accepts_denied_port"), r.get("accepts_granted_port")))


def arm_l6(p):
    t = "restriction is thread-scoped (siblings and main unaffected)"
    if not p.need("L6", t):
        return
    root = p.fixture("l6", {"allowed/a.txt": "A", "target.txt": "T"})
    target, allowed = os.path.join(root, "target.txt"), os.path.join(root, "allowed")

    def body(_w):
        out = {}
        restricted, sibling_go = threading.Event(), threading.Event()

        def a():
            restrict(p.abi, FS["READ_FILE"] | FS["READ_DIR"], [(allowed, FS["READ_FILE"] | FS["READ_DIR"])])
            out["restricted_thread"] = try_read(target)
            out["restricted_thread_granted"] = try_read(os.path.join(allowed, "a.txt"))
            c = threading.Thread(target=lambda: out.__setitem__("thread_it_started", try_read(target)))
            c.start()
            c.join()
            restricted.set()
            sibling_go.wait(10)

        def b():
            restricted.wait(10)
            out["sibling_thread"] = try_read(target)
            sibling_go.set()
        tb, ta = threading.Thread(target=b), threading.Thread(target=a)
        tb.start()
        ta.start()
        ta.join()
        tb.join()
        out["main_thread"] = try_read(target)
        return out
    res = in_child(body)
    p.enforcement("L6", t, res, ["restricted_thread", "thread_it_started"],
                  ["sibling_thread", "main_thread", "restricted_thread_granted"],
                  lambda r: "restricted thread %s, a thread it started %s; sibling %s, main %s"
                  % (r.get("restricted_thread"), r.get("thread_it_started"),
                     r.get("sibling_thread"), r.get("main_thread")))
    # Here a sibling being refused is the FINDING (process-wide restriction),
    # not a broken control: say so instead of reporting UNMEASURABLE.
    arm = p.arms[-1]
    if arm["outcome"] == "UNMEASURABLE" and "error" not in res and \
            res.get("restricted_thread_granted") == "allowed" and \
            (refused(res.get("sibling_thread")) or refused(res.get("main_thread"))):
        arm["outcome"] = "FAIL"
        arm["summary"] += " -- the restriction reached other threads"
        p.instrument_broken.remove("L6")


def arm_l7(p):
    """Exec refused on a restricted thread, by both routes CPython's subprocess
    takes: os.posix_spawn and _posixsubprocess.fork_exec (A249's route, which
    raises no audit event). fork_exec is a private interface whose argument
    list changes between versions (22 arguments on 3.14, 23 on 3.13: the first
    version of this arm called it directly and broke on the CI runner), so the
    arm goes through subprocess and COUNTS which route ran. A set cwd keeps
    Popen off posix_spawn (CPython 3.13 Popen._execute_child: posix_spawn only
    when cwd is None); a subject whose route did not run is not a measurement."""
    t = "exec refused on a restricted thread; dlopen still works"
    if not p.need("L7", t):
        return
    import ctypes.util
    libm = ctypes.util.find_library("m") or "libm.so.6"

    def body(_w):
        out = {}
        route = {"fork_exec": 0, "posix_spawn": 0}

        def counting(name, fn):
            def wrapper(*a, **k):
                route[name] += 1
                return fn(*a, **k)
            return wrapper
        # Pass-through wrappers, in this forked child only: no argument list.
        if hasattr(subprocess, "_fork_exec"):
            subprocess._fork_exec = counting("fork_exec", subprocess._fork_exec)
        try:
            import _posixsubprocess
            _posixsubprocess.fork_exec = counting("fork_exec", _posixsubprocess.fork_exec)
        except ImportError:
            pass
        if hasattr(os, "posix_spawn"):
            os.posix_spawn = counting("posix_spawn", os.posix_spawn)

        def run_exec(**kw):
            before = dict(route)
            try:
                subprocess.run(["/bin/true"], check=False, **kw)
                answer = "allowed"
            except OSError as ex:
                answer = errno.errorcode.get(ex.errno, str(ex.errno))
            used = [k for k in route if route[k] > before[k]]
            return answer, (used[0] if len(used) == 1 else "unknown route")

        def caged():
            restrict(p.abi, FS["EXECUTE"], [])           # EXECUTE handled, granted nowhere
            out["subprocess_run"], out["subprocess_run_route"] = run_exec()
            answer, used = run_exec(cwd="/")
            out["fork_exec_route"] = used
            out["fork_exec"] = answer if used == "fork_exec" else \
                "route not taken (%s ran)" % used
            try:
                ctypes.CDLL(libm).cos
                out["dlopen"] = "allowed"
            except OSError as ex:
                out["dlopen"] = "refused: %s" % str(ex)[:60]
        th = threading.Thread(target=caged)
        th.start()
        th.join()
        out["main_thread_exec"], _r = run_exec()
        return out
    res = in_child(body)
    p.enforcement("L7", t, res, ["subprocess_run", "fork_exec"], ["dlopen", "main_thread_exec"],
                  lambda r: "subprocess.run %s (via %s), _posixsubprocess.fork_exec %s; dlopen %s; "
                            "main thread exec %s" % (r.get("subprocess_run"), r.get("subprocess_run_route"),
                                                     r.get("fork_exec"), r.get("dlopen"),
                                                     r.get("main_thread_exec")))


def arm_l8(p):
    t = "a child exec'd from a restricted thread inherits the restriction"
    if not p.need("L8", t):
        return
    cat = shutil.which("cat")
    if not cat:
        p.add("L8", t, "UNMEASURABLE", "no cat on PATH")
        return
    root = p.fixture("l8", {"allowed/a.txt": "A", "denied/d.txt": "D"})
    allowed, denied = os.path.join(root, "allowed"), os.path.join(root, "denied", "d.txt")
    sysdirs = [d for d in ("/usr", "/lib", "/lib32", "/lib64", "/bin", "/etc") if os.path.isdir(d)]
    rx = FS["READ_FILE"] | FS["READ_DIR"]

    def run_cat(path):
        cp = subprocess.run([cat, path], capture_output=True, check=False)
        if cp.returncode == 0 and cp.stdout:
            return "allowed"
        return "EACCES" if b"ermission" in cp.stderr else "exit %d: %s" % (
            cp.returncode, cp.stderr.decode(errors="replace")[:60])

    def body(_w):
        out = {}

        def caged():
            restrict(p.abi, rx, [(d, rx) for d in sysdirs] + [(allowed, rx)])
            out["child_denied"] = run_cat(denied)
            out["child_granted"] = run_cat(os.path.join(allowed, "a.txt"))
        th = threading.Thread(target=caged)
        th.start()
        th.join()
        out["main_thread_child"] = run_cat(denied)
        return out
    res = in_child(body, timeout=60)
    p.enforcement("L8", t, res, ["child_denied"], ["child_granted", "main_thread_child"],
                  lambda r: "child reading outside: %s; child reading granted: %s; "
                            "child of the main thread: %s"
                  % (r.get("child_denied"), r.get("child_granted"), r.get("main_thread_child")))


def arm_l9(p):
    """Where CPython runs code a restricted thread registered. A FAIL here is a
    design constraint for PR 4 (the code runs outside the domain), not a broken
    instrument."""
    t = "CPython escape vectors from a restricted thread"
    if not p.need("L9", t):
        return
    root = p.fixture("l9", {"allowed/a.txt": "A", "target.txt": "T"})
    target, allowed = os.path.join(root, "target.txt"), os.path.join(root, "allowed")
    grant = [(allowed, FS["READ_FILE"] | FS["READ_DIR"])]

    def body(w):
        out = {}
        holder = []

        class Fin:
            def __del__(self):
                out["finalizer"] = "%s on %s" % (try_read(target), threading.current_thread().name)

        def cb(_sig):
            out["ctypes_signal"] = "%s on %s" % (try_read(target), threading.current_thread().name)
        CB = ctypes.CFUNCTYPE(None, ctypes.c_int)
        cb_ptr = CB(cb)

        def at_exit():
            os.write(w, (json.dumps({"atexit": "%s on %s" % (
                try_read(target), threading.current_thread().name)}) + "\n").encode())

        def record(key):
            out[key] = "%s on %s" % (try_read(target), threading.current_thread().name)
        AF = ctypes.CFUNCTYPE(None)
        atfork_ptr = AF(lambda: record("c_atfork"))

        def guarded(key, fn):
            try:
                fn()
            except Exception as ex:              # one vector failing to register is reported
                out[key] = "could not register: %s" % ex

        def caged():
            restrict(p.abi, FS["READ_FILE"] | FS["READ_DIR"], grant)
            out["control_restricted"] = try_read(target)
            try:
                signal.signal(signal.SIGUSR1, lambda *_: None)
                out["py_signal"] = "registered"
            except ValueError:
                out["py_signal"] = "refused (not the main thread)"
            if _libc is not None:
                guarded("ctypes_signal", lambda: _libc.signal(signal.SIGUSR2, cb_ptr))
                # pthread_atfork is a static stub in glibc; __register_atfork is
                # the exported entry. Its "parent" handler runs in the FORKING thread.
                guarded("c_atfork", lambda: _libc.__register_atfork(None, atfork_ptr, None, None))
            guarded("py_at_fork", lambda: os.register_at_fork(after_in_parent=lambda: record("py_at_fork")))
            holder.append(Fin())
            import atexit
            atexit.register(at_exit)
        th = threading.Thread(target=caged, name="restricted")
        th.start()
        th.join()
        os.kill(os.getpid(), signal.SIGUSR2)
        time.sleep(0.3)                     # let the C handler run (GIL released)
        holder.clear()                      # the last reference dropped on main
        import warnings
        with warnings.catch_warnings():     # forking with a thread having run
            warnings.simplefilter("ignore")
            pid = os.fork()                 # the main thread forks, as naab-lang does
        if pid == 0:
            os._exit(0)
        os.waitpid(pid, 0)
        for k in ("ctypes_signal", "finalizer", "c_atfork", "py_at_fork"):
            out.setdefault(k, "did not run")
        out["_exit_normally"] = True        # in_child: run the atexit hooks
        return out
    res = in_child(body)
    if "error" in res:
        p.add("L9", t, "UNMEASURABLE", "the arm did not run: " + res["error"], res)
        p.instrument_broken.append("L9")
        return
    for extra in res.pop("_extra", []):
        res.update(extra)
    res.setdefault("atexit", "did not run")
    res.pop("_exit_normally", None)
    if not refused(res.get("control_restricted")):
        # When L2 already measured that the kernel does not enforce, that is the
        # finding; this arm simply cannot judge vectors without a restriction.
        not_enforced = any(a["id"] == "L2" and a["outcome"] == "FAIL" for a in p.arms)
        p.add("L9", t, "UNMEASURABLE", "the restricted thread was not restricted" +
              (" (the kernel does not enforce: see L2)" if not_enforced else ""), res)
        if not not_enforced:
            p.instrument_broken.append("L9")
        return
    vectors = ("ctypes_signal", "finalizer", "c_atfork", "py_at_fork", "atexit")
    escapes = [k for k in vectors if str(res.get(k, "")).startswith("allowed")]
    outcome = "FAIL" if escapes else "PASS"
    p.add("L9", t, outcome,
          "signal.signal: %s; %s%s. Not measured, and outside any thread-scoped domain by "
          "construction: a ctypes write to memory another thread uses"
          % (res.get("py_signal"), "; ".join("%s: %s" % (k, res.get(k)) for k in vectors),
             (" -- runs outside the domain: " + ", ".join(escapes)) if escapes else ""), res)


def arm_l12(p):
    """Does a confined child that may read '/' read its PARENT's environment
    through /proc? (The review measured yes: Landlock's ptrace scoping does
    not stop it.) FAIL = the design must add an explicit /proc rule."""
    t = "a confined child reading its parent's /proc environ"
    if not p.need("L12", t):
        return
    parent = os.getpid()
    unrestricted = try_open("/proc/%d/environ" % parent)      # opened, never read

    def body(_w):
        restrict(p.abi, FS["READ_FILE"] | FS["READ_DIR"], [("/", FS["READ_FILE"] | FS["READ_DIR"])])
        return {"parent_environ": try_open("/proc/%d/environ" % parent),
                "own_status": try_read("/proc/self/status"), "unrestricted": unrestricted}
    res = in_child(body)
    p.enforcement("L12", t, res, ["parent_environ"], ["own_status", "unrestricted"],
                  lambda r: "parent's environ: %s (with '/' readable); own /proc/self: %s"
                  % (r.get("parent_environ"), r.get("own_status")))
    if p.arms[-1]["outcome"] == "FAIL":
        p.arms[-1]["summary"] += " -- the compiled policy needs its own /proc rule"


def arm_l13(p):
    """Facts the compiler must design around (INFO): what Landlock answers for a
    directory right on a FILE rule, a cross-directory rename without REFER, and
    O_TRUNC without TRUNCATE."""
    t = "rule semantics the policy compiler must respect"
    if not p.need("L13", t):
        return
    root = p.fixture("l13", {"a/f.txt": "F", "b/g.txt": "G", "w/t.txt": "T"})

    def body(_w):
        out = {}
        attr = RulesetAttr(FS["READ_FILE"] | FS["READ_DIR"], 0)
        rs, _e = _sys(SYS_CREATE_RULESET, ctypes.byref(attr), 8, 0)
        fd = os.open(os.path.join(root, "a", "f.txt"), os.O_PATH | os.O_CLOEXEC)
        r, e = _sys(SYS_ADD_RULE, rs, RULE_PATH_BENEATH, path_beneath(FS["READ_DIR"], fd), 0)
        out["dir_right_on_file_rule"] = "accepted" if r == 0 else errno.errorcode.get(e, str(e))
        os.close(fd)
        os.close(rs)
        rw = FS["READ_FILE"] | FS["READ_DIR"] | FS["WRITE_FILE"] | FS["MAKE_REG"] | FS["REMOVE_FILE"]
        handled = rw | FS["REFER"] | FS["TRUNCATE"]
        restrict(p.abi, handled, [(os.path.join(root, "a"), rw), (os.path.join(root, "b"), rw),
                                  (os.path.join(root, "w"), FS["WRITE_FILE"] | FS["READ_FILE"])])
        try:
            os.rename(os.path.join(root, "a", "f.txt"), os.path.join(root, "b", "f.txt"))
            out["rename_across_dirs_without_REFER"] = "allowed"
        except OSError as ex:
            out["rename_across_dirs_without_REFER"] = errno.errorcode.get(ex.errno, str(ex.errno))
        try:
            fdw = os.open(os.path.join(root, "w", "t.txt"), os.O_WRONLY | os.O_TRUNC)
            os.close(fdw)
            out["o_trunc_without_TRUNCATE"] = "allowed"
        except OSError as ex:
            out["o_trunc_without_TRUNCATE"] = errno.errorcode.get(ex.errno, str(ex.errno))
        return out
    res = in_child(body)
    if "error" in res:
        p.add("L13", t, "UNMEASURABLE", "the arm did not run: " + res["error"], res)
        p.instrument_broken.append("L13")
        return
    p.add("L13", t, "INFO", "; ".join("%s: %s" % kv for kv in res.items()), res)


RUNTIMES = [
    ("bash", ["bash", "-c", "echo OK"]),
    ("php", ["php", "-r", "echo \"OK\";"]),
    ("node", ["node", "-e", "console.log('OK')"]),
    ("ruby", ["ruby", "-e", "puts 'OK'"]),
    ("python3", ["python3", "-c", "print('OK')"]),
    ("tsx", ["tsx", "-e", "console.log('OK')"]),
]
COMPILED = [
    ("go", "go", "main.go", "package main\nfunc main() { println(\"OK\") }\n",
     lambda d: ["go", "build", "-o", os.path.join(d, "bin"), os.path.join(d, "main.go")]),
    ("rust", "rustc", "main.rs", "fn main() { println!(\"OK\"); }\n",
     lambda d: ["rustc", "-o", os.path.join(d, "bin"), os.path.join(d, "main.rs")]),
    ("cpp", "g++", "main.cpp", "#include <cstdio>\nint main() { std::puts(\"OK\"); }\n",
     lambda d: ["g++", "-o", os.path.join(d, "bin"), os.path.join(d, "main.cpp")]),
]
SYSDIRS = ["/usr", "/lib", "/lib32", "/lib64", "/bin", "/sbin", "/opt"]


def run_restricted(p, argv, tmpdir, extra, env=None):
    """Exec argv in a child restricted to: read+execute on system dirs and the
    runtime's install prefix, everything on tmpdir, plus `extra` grants. The
    restriction is applied between fork and exec, as PR 3 will do. `env`
    replaces the environment (None keeps it)."""
    rx = FS["READ_FILE"] | FS["READ_DIR"] | FS["EXECUTE"]
    exe = shutil.which(argv[0])
    rules = [(d, rx) for d in SYSDIRS if os.path.isdir(d)] + [("/etc", FS["READ_FILE"] | FS["READ_DIR"])]
    if exe:
        prefix = os.path.dirname(os.path.dirname(os.path.realpath(exe)))
        rules.append((prefix, rx))
    rules.append((tmpdir, fs_rights_for_abi(p.abi)))
    rules += extra
    r, w = os.pipe()
    pid = os.fork()
    if pid == 0:
        try:
            os.dup2(w, 1)
            os.dup2(w, 2)
            os.chdir(tmpdir)
            restrict(p.abi, fs_rights_for_abi(p.abi), rules)
            if env is None:
                os.execvp(argv[0], argv)
            else:
                os.execvpe(argv[0], argv, env)
        except BaseException as ex:
            os.write(2, ("probe: %s\n" % ex).encode())
        os._exit(127)
    os.close(w)
    data, deadline = b"", time.time() + 120
    while time.time() < deadline:
        ready, _, _ = select.select([r], [], [], 1)
        if ready:
            chunk = os.read(r, 4096)
            if not chunk:
                break
            data += chunk
    else:
        os.kill(pid, signal.SIGKILL)
    os.close(r)
    _, status = os.waitpid(pid, 0)
    return os.waitstatus_to_exitcode(status) if hasattr(os, "waitstatus_to_exitcode") else status, \
        data.decode(errors="replace")


def ladder(p, argv, tmpdir, succeeded=lambda rc, out: rc == 0 and "OK" in out):
    """Which grants does argv need? base, then +/proc,/dev, then +HOME. Returns
    (the first step that worked or None, what each failed step printed)."""
    rw = FS["READ_FILE"] | FS["READ_DIR"] | FS["WRITE_FILE"]
    home = os.path.expanduser("~")
    proc_dev = [("/proc", FS["READ_FILE"] | FS["READ_DIR"]), ("/dev", rw)]
    # TMPDIR pointed at the granted directory: a step PR 3 can take for every
    # child (compilers write their temporaries there, observed: go, g++).
    tmp_env = dict(os.environ, TMPDIR=tmpdir)
    # "base" is TMPDIR NOT granted. It names a directory under the work dir
    # rather than the probe's own TMPDIR, so a run where nothing is restricted
    # (--plant-unenforced) leaves what a runtime caches there inside the work
    # dir, removed with it.
    ungranted = os.path.join(p.work, "ungranted_tmp")
    os.makedirs(ungranted, exist_ok=True)
    steps = [("base", [], dict(os.environ, TMPDIR=ungranted)),
             ("+TMPDIR", [], tmp_env),
             ("+TMPDIR,/proc,/dev", proc_dev, tmp_env),
             ("+TMPDIR,/proc,/dev,HOME", proc_dev + [(home, fs_rights_for_abi(p.abi))], tmp_env)]
    tried = []
    for name, extra, env in steps:
        rc, out = run_restricted(p, argv, tmpdir, extra, env)
        if succeeded(rc, out):
            return name, tried
        last = out.strip().splitlines()[-1][:80] if out.strip() else ""
        tried.append("%s: exit %s %s" % (name, rc, last))
    return None, tried


def arm_l10(p):
    t = "runtime start-up needs under a minimal ruleset (report-only)"
    if not p.need("L10", t):
        return
    results, any_measured = {}, False
    for name, argv in RUNTIMES:
        if not shutil.which(argv[0]):
            results[name] = "UNMEASURABLE (not installed)"
            continue
        d = tempfile.mkdtemp(prefix="rt_", dir=p.work)
        # The control's TMPDIR is its own directory, so what it caches there
        # (tsx: tsx-<uid>/) is removed with the work dir, never left behind.
        ctl = subprocess.run(argv, capture_output=True, check=False, timeout=60, cwd=d,
                             env=dict(os.environ, TMPDIR=d))
        if ctl.returncode != 0 or b"OK" not in ctl.stdout:
            results[name] = "UNMEASURABLE (does not start unrestricted)"
            continue
        needs, tried = ladder(p, argv, d)
        any_measured = True
        results[name] = ("starts with " + needs) if needs else ("does not start: " + " | ".join(tried))
    for name, tool, src, code, build in COMPILED:
        if not shutil.which(tool):
            results[name] = "UNMEASURABLE (%s not installed)" % tool
            continue
        d = tempfile.mkdtemp(prefix="ct_", dir=p.work)
        with open(os.path.join(d, src), "w") as f:
            f.write(code)
        binary = os.path.join(d, "bin")
        b = subprocess.run(build(d), capture_output=True, check=False, timeout=300, cwd=d,
                           env=dict(os.environ, TMPDIR=d))
        if b.returncode != 0 or not os.path.exists(binary):
            results[name] = "UNMEASURABLE (does not build unrestricted)"
            continue
        os.remove(binary)                       # the control built it; now build restricted
        cneeds, ctried = ladder(p, build(d), d,
                                succeeded=lambda rc, out: rc == 0 and os.path.exists(binary))
        compile_note = ("compiles with " + cneeds) if cneeds else ("does not compile: " + " | ".join(ctried))
        if not os.path.exists(binary):          # run the binary the control way
            subprocess.run(build(d), capture_output=True, check=False, timeout=300, cwd=d,
                           env=dict(os.environ, TMPDIR=d))
        needs, tried = ladder(p, [binary], d)
        any_measured = True
        results[name] = "%s; the binary %s" % (
            compile_note, ("starts with " + needs) if needs else ("does not start: " + " | ".join(tried)))
    p.add("L10", t, "INFO" if any_measured else "UNMEASURABLE",
          "; ".join("%s: %s" % kv for kv in results.items()), results)


def arm_l11(p):
    ev = {}
    try:
        with open("/proc/self/status") as f:
            for line in f:
                if line.startswith(("Seccomp:", "NoNewPrivs:")):
                    k, v = line.split(":", 1)
                    ev[k.strip()] = v.strip()
    except OSError:
        pass
    if _libc is not None:
        ev["prctl_get_seccomp"] = _libc.prctl(PR_GET_SECCOMP, 0, 0, 0, 0)
    for f in ("/proc/sys/user/max_user_namespaces", "/proc/sys/kernel/apparmor_restrict_unprivileged_userns",
              "/proc/sys/kernel/unprivileged_userns_clone"):
        try:
            with open(f) as fh:
                ev[os.path.basename(f)] = fh.read().strip()
        except OSError:
            pass

    def body(_w):
        CLONE_NEWUSER = 0x10000000
        if _libc is None:
            return {"unshare_user": "no libc"}
        r = _libc.unshare(CLONE_NEWUSER)
        return {"unshare_user": "allowed" if r == 0 else errno.errorcode.get(ctypes.get_errno(), "?")}
    ev.update(in_child(body))
    p.add("L11", "context: seccomp, user namespaces", "INFO",
          "seccomp prctl %s; unshare(CLONE_NEWUSER) %s" % (ev.get("prctl_get_seccomp"), ev.get("unshare_user")), ev)


ARMS = [arm_l0, arm_l1, arm_l2, arm_l3, arm_l4, arm_l5, arm_l6, arm_l7, arm_l8, arm_l9, arm_l10,
        arm_l11, arm_l12, arm_l13]
ARM_IDS = ["L%d" % i for i in range(len(ARMS))]


# --------------------------------------------------------------------------
# Self-test: the classifier and the ABI reading, on authored inputs.

def selftest():
    bad, count = [], [0]

    def check(name, got, want):
        count[0] += 1
        if got != want:
            bad.append("%s: got %r, want %r" % (name, got, want))
    check("all refused, controls held", classify([True], [True, True]), "PASS")
    check("subject allowed, controls held", classify([False], [True, True]), "FAIL")
    check("partly refused", classify([True, False], [True]), "FAIL")
    check("a control failed", classify([True], [True, False]), "UNMEASURABLE")
    check("no controls", classify([True], []), "UNMEASURABLE")
    check("an unreadable subject answer", judge(["error: OSError:"], ["allowed"]), "UNMEASURABLE")
    check("a route that did not run", judge(["route not taken (posix_spawn ran)"], ["allowed"]), "UNMEASURABLE")
    check("path_beneath is 12 packed bytes: rights at 0, fd at 8",
          struct.unpack("=Qi", path_beneath(FS["READ_FILE"], 7).raw), (FS["READ_FILE"], 7))
    check("a subject that timed out", judge(["timeout"], ["allowed"]), "UNMEASURABLE")
    check("refused, controls held", judge(["EACCES", "EPERM"], ["allowed"]), "PASS")
    check("allowed, controls held", judge(["allowed"], ["allowed"]), "FAIL")
    check("refused, a control refused", judge(["EACCES"], ["EACCES"]), "UNMEASURABLE")
    check("EACCES refused", refused("EACCES"), True)
    check("allowed not refused", refused("allowed"), False)
    check("ENOENT not refused", refused("ENOENT"), False)
    check("ABI 1 rights", fs_rights_for_abi(1), (1 << 13) - 1)
    check("ABI 3 has TRUNCATE", bool(fs_rights_for_abi(3) & FS["TRUNCATE"]), True)
    check("ABI 4 has no IOCTL_DEV", bool(fs_rights_for_abi(4) & FS["IOCTL_DEV"]), False)
    check("answer ABI 7", read_abi_answer(7, 0), (7, "ABI 7"))
    check("answer ENOSYS", (read_abi_answer(-1, errno.ENOSYS)[0], "ENOSYS" in read_abi_answer(-1, errno.ENOSYS)[1]),
          (None, True))
    check("answer EOPNOTSUPP", "EOPNOTSUPP" in read_abi_answer(-1, errno.EOPNOTSUPP)[1], True)
    check("answer EPERM", "EPERM" in read_abi_answer(-1, errno.EPERM)[1], True)
    check("answer unexpected", read_abi_answer(-1, errno.EINVAL)[0], None)
    saved = set(PLANT)
    PLANT.clear()
    PLANT.add("enosys")
    if sys.platform.startswith("linux"):        # the syscall path exists only there
        abi, reason = landlock_abi()
        check("planted ENOSYS reads not available", (abi, "ENOSYS" in reason), (None, True))
    PLANT.clear()
    PLANT.add("unenforced")
    r, _e = _sys(SYS_RESTRICT_SELF, 0, 0)
    check("planted unenforced restrict_self answers success", r, 0)
    PLANT.clear()
    PLANT.update(saved)
    for b in bad:
        print("SELFTEST FAIL:", b)
    print("selftest: %d checks, %d failed" % (count[0], len(bad)))
    return 1 if bad else 0


def render_md(p):
    lines = ["## Landlock probe (report-only)", "",
             "Kernel `%s`, Landlock: **%s**." % (platform.release(), ("ABI %d" % p.abi) if p.abi else p.abi_reason),
             "", "| Arm | Outcome | What was observed |", "|---|---|---|"]
    for a in p.arms:
        lines.append("| %s %s | %s | %s |" % (a["id"], a["title"], a["outcome"],
                                              a["summary"].replace("|", "\\|")))
    if p.instrument_broken:
        lines += ["", "**Instrument broken in: %s** (exit 2)." % ", ".join(p.instrument_broken)]
    return "\n".join(lines) + "\n"


def main(argv):
    out_json = out_md = None
    quiet = False
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--selftest":
            return selftest()
        if a == "--json":
            i += 1
            out_json = argv[i]
        elif a == "--md":
            i += 1
            out_md = argv[i]
        elif a == "--quiet":
            quiet = True
        elif a.startswith("--plant-"):
            name = a[len("--plant-"):]
            if name not in KNOWN_PLANTS:     # a misspelt plant would plant nothing
                print("probe.py: unknown plant %s (known: %s)" % (a, ", ".join(sorted(KNOWN_PLANTS))),
                      file=sys.stderr)
                return 2
            PLANT.add(name)
        else:
            print("probe.py: unknown argument %s" % a, file=sys.stderr)
            return 2
        i += 1
    if not sys.platform.startswith("linux"):
        p = Probe.__new__(Probe)
        p.arms, p.instrument_broken, p.abi, p.abi_reason = [], [], None, "not Linux"
        arm_l0(p)
        for aid in ARM_IDS[1:]:
            p.add(aid, "", "UNMEASURABLE", "not Linux")
    else:
        p = Probe()
        try:
            for arm in ARMS:
                try:
                    arm(p)
                except Exception as ex:          # one arm's breakage is reported, not fatal
                    aid = "L" + arm.__name__.split("_l", 1)[1]
                    p.add(aid, "", "UNMEASURABLE", "the arm raised %s: %s" % (type(ex).__name__, ex))
                    p.instrument_broken.append(aid)
        finally:
            shutil.rmtree(p.work, ignore_errors=True)
    report = {"abi": p.abi, "abi_reason": p.abi_reason, "plants": sorted(PLANT),
              "instrument_broken": p.instrument_broken, "arms": p.arms}
    if out_json:
        with open(out_json, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=1)
    md = render_md(p)
    if out_md:
        with open(out_md, "a", encoding="utf-8") as f:
            f.write(md)
    if not quiet:
        sys.stdout.write(md)
    return 2 if p.instrument_broken else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
