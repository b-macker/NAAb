/**
 * Pure C Wrapper for Python Execution - Implementation
 *
 * Thread-safe Python execution using pre-created PyThreadState objects.
 * Avoids PyGILState_Ensure which triggers Android bionic CFI crashes.
 *
 * GIL management strategy:
 * - Worker threads: PyThreadState_New() at startup, then
 *   PyEval_RestoreThread/SaveThread for GIL acquire/release
 * - Main thread: PyGILState_Ensure/Release (safe on main thread)
 */

#include "naab/python_c_wrapper.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#ifndef _WIN32
#  include <fcntl.h>   // O_ACCMODE / O_WRONLY for audit write-detection
#  include <limits.h>  // PATH_MAX, for reading a directory descriptor back
#  include <unistd.h>  // readlink
#endif

// Global state
static int python_initialized = 0;
static PyThreadState* main_thread_state = NULL;

// Thread-local storage for pre-created worker thread states
// __thread is supported on Android/bionic (GCC/Clang extension)
static __thread PyThreadState* worker_tstate = NULL;

// Sentinel value: python_c_gil_acquire returns -1 when using pre-created state
#define GIL_HANDLE_PRECREATED (-1)

// --- Execution-timeout interrupt (see python_c_wrapper.h) ------------------
static NaabPyTimeoutCheckFn timeout_check = NULL;

void python_c_set_timeout_check(NaabPyTimeoutCheckFn check) {
    timeout_check = check;
}

// Raised into Python code when its deadline passes. A BaseException subclass,
// like KeyboardInterrupt, so `except Exception:` cannot swallow it: a worker's
// interrupt is a single async exception, delivered at the next eval-breaker
// check, which in a `while ...: try: <loop> except Exception: pass` is almost
// always INSIDE the try (measured: re-sending every 100 ms never escaped a 20 s
// loop). A bare `except:` can still catch it, as with KeyboardInterrupt.
static PyObject* naab_timeout_exc = NULL;

static int naab_timeout_pending_call(void* arg) {
    (void)arg;
    if (!timeout_check || !timeout_check()) return 0;  // stale: timeout cleared
    PyErr_SetString(naab_timeout_exc ? naab_timeout_exc : PyExc_TimeoutError,
                    "execution timeout exceeded while running Python code");
    // Re-arm: the next eval-breaker check raises again, so a broad except
    // clause cannot keep the block alive past the timeout.
    Py_AddPendingCall(naab_timeout_pending_call, NULL);
    return -1;
}

// Threads currently running Python bytecode (see python_c_running_enter).
// Each registration carries a sequence number, so an interrupt can target the
// executions that were running when the deadline fired and not a later,
// unrelated block that happens to run on the same thread. Guarded by a CPython
// lock so it builds wherever the interpreter does. Lock order is always
// GIL -> running_lock: the interrupt takes the GIL first, enter() holds the
// GIL, and leave() takes only the lock.
#define NAAB_MAX_RUNNING_PY_THREADS 64
typedef struct { unsigned long ident; unsigned long owner; unsigned long long seq; } NaabRunning;
static NaabRunning running[NAAB_MAX_RUNNING_PY_THREADS];
static int running_count = 0;
static unsigned long long running_seq = 0;
static PyThread_type_lock running_lock = NULL;
static unsigned long main_ident = 0;
// The thread whose deadline an execution on THIS thread answers to: the
// confined Python thread runs blocks for its caller (Bundle 24 PR 4), whose
// deadline fires with the caller's key. 0: the thread itself.
static __thread unsigned long running_owner = 0;

void python_c_set_running_owner(unsigned long owner_key) {
    running_owner = owner_key;
}

void python_c_running_enter(void) {
    if (!running_lock) return;
    unsigned long me = PyThread_get_thread_ident();
    // A worker interrupt that landed after this thread's previous block ended
    // is still pending on its thread state; drop it before new code runs.
    PyThreadState_SetAsyncExc(me, NULL);
    PyThread_acquire_lock(running_lock, WAIT_LOCK);
    if (running_count < NAAB_MAX_RUNNING_PY_THREADS) {
        running[running_count].ident = me;
        running[running_count].owner = running_owner ? running_owner : me;
        running[running_count].seq = ++running_seq;
        ++running_count;
    }
    PyThread_release_lock(running_lock);
}

void python_c_running_leave(void) {
    if (!running_lock) return;
    unsigned long me = PyThread_get_thread_ident();
    PyThread_acquire_lock(running_lock, WAIT_LOCK);
    for (int i = 0; i < running_count; ++i) {
        if (running[i].ident == me) {
            running[i] = running[--running_count];
            break;
        }
    }
    PyThread_release_lock(running_lock);
}

#if !defined(__ANDROID__)
// Send TimeoutError to each worker in `targets` that is STILL running the same
// execution; returns how many were sent. GIL and lock taken here, in order.
static int naab_interrupt_targets(const NaabRunning* targets, int n) {
    int sent = 0;
    PyGILState_STATE g = PyGILState_Ensure();
    PyThread_acquire_lock(running_lock, WAIT_LOCK);
    for (int t = 0; t < n; ++t) {
        for (int i = 0; i < running_count; ++i) {
            if (running[i].ident == targets[t].ident && running[i].seq == targets[t].seq) {
                if (PyThreadState_SetAsyncExc(targets[t].ident,
                        naab_timeout_exc ? naab_timeout_exc : PyExc_TimeoutError) > 0) ++sent;
                break;
            }
        }
    }
    PyThread_release_lock(running_lock);
    PyGILState_Release(g);
    return sent;
}
#endif

void python_c_interrupt(unsigned long key, int all) {
    if (!Py_IsInitialized() || !running_lock) return;
#if defined(__ANDROID__)
    // No GIL from a foreign thread here: main thread only, via pending call.
    if (all || key == main_ident) Py_AddPendingCall(naab_timeout_pending_call, NULL);
#else
    // Snapshot the executions to stop. Taking the GIL also serves the main
    // thread: on CPython 3.11, Py_AddPendingCall computes the eval breaker on
    // the CALLING thread, where "can handle pending calls" is false, so the
    // running loop is never told (measured: the call was queued and never
    // ran). Taking the GIL makes the running thread drop it; when it re-takes
    // it, it recomputes the breaker on its own thread and runs the call.
    NaabRunning targets[NAAB_MAX_RUNNING_PY_THREADS];
    int n = 0;
    int main_running = 0;
    PyGILState_STATE g = PyGILState_Ensure();
    PyThread_acquire_lock(running_lock, WAIT_LOCK);
    for (int i = 0; i < running_count; ++i) {
        if (!all && running[i].ident != key && running[i].owner != key) continue;
        if (running[i].ident == main_ident) main_running = 1;
        else targets[n++] = running[i];
    }
    PyThread_release_lock(running_lock);
    // The main thread's pending call re-arms itself while the timeout stands.
    if (main_running) Py_AddPendingCall(naab_timeout_pending_call, NULL);
    PyGILState_Release(g);

    // A worker's interrupt is ONE async exception, which `except Exception:
    // pass` in a loop swallows. Keep re-sending to the executions snapshotted
    // above until each has left Python. This deliberately does not consult
    // the timeout flags: the thread that armed a script-wide deadline clears
    // them as it unwinds, and then blocks waiting for the very worker still
    // spinning (measured: an async fn swallowing the interrupt held the VM
    // for its full 20 s). A later block on the same thread has a new sequence
    // number and is left alone.
    while (n > 0 && naab_interrupt_targets(targets, n) > 0) {
        struct timespec ts = {0, 100 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }
#endif
}

// --- Sandbox audit hook (see python_c_wrapper.h) ---------------------------
// Policy lives in C++ (it owns the sandbox); this side only decodes CPython's
// audit arguments and recognises the interpreter loading its own modules.
static NaabPyAuditPolicyFn audit_policy = NULL;

const char* python_c_version(void) {
    return Py_GetVersion();
}

void python_c_set_audit_policy(NaabPyAuditPolicyFn fn) {
    audit_policy = fn;
}

static NaabPyNetPolicyFn net_policy = NULL;

void python_c_set_net_policy(NaabPyNetPolicyFn fn) {
    net_policy = fn;
}

static NaabPyRuntimeReadFn runtime_read_policy = NULL;

void python_c_set_runtime_read_policy(NaabPyRuntimeReadFn fn) {
    runtime_read_policy = fn;
}

// Cached module-search roots, resolved lazily on the first audit event that
// arrives after the interpreter is usable.
//
// This carve-out is load-bearing, not cosmetic. Measured: three imports raise
// 19 "open" events, 19 of 19 under the module search path. Reading the
// interpreter's own files is the implementation of "you may run Python", not
// an I/O capability the block exercised -- and under mode: enforce the sandbox
// upgrades to `standard`, which refuses absolute paths, so without this every
// block that imports anything would break.
#define NAAB_MAX_ROOTS 64
static char* runtime_roots[NAAB_MAX_ROOTS];
static int runtime_roots_n = 0;
static int runtime_roots_ready = 0;

static void add_root(const char* p) {
    if (!p || !*p || runtime_roots_n >= NAAB_MAX_ROOTS) return;
    for (int i = 0; i < runtime_roots_n; i++) {
        if (strcmp(runtime_roots[i], p) == 0) return;
    }
    runtime_roots[runtime_roots_n] = strdup(p);
    if (runtime_roots[runtime_roots_n]) runtime_roots_n++;
}

static void resolve_runtime_roots(void) {
    if (runtime_roots_ready) return;
    if (!Py_IsInitialized()) return;
    runtime_roots_ready = 1;  // one attempt; never retry from inside a hook

    PyObject* sp = PySys_GetObject("path");   // borrowed
    if (sp && PyList_Check(sp)) {
        Py_ssize_t n = PyList_Size(sp);
        for (Py_ssize_t i = 0; i < n; i++) {
            PyObject* it = PyList_GetItem(sp, i);  // borrowed
            if (it && PyUnicode_Check(it)) {
                const char* c = PyUnicode_AsUTF8(it);
                if (c && *c) add_root(c);
            }
        }
    }
    PyObject* px = PySys_GetObject("prefix");
    if (px && PyUnicode_Check(px)) add_root(PyUnicode_AsUTF8(px));
    PyObject* bx = PySys_GetObject("base_prefix");
    if (bx && PyUnicode_Check(bx)) add_root(PyUnicode_AsUTF8(bx));
}

// The module-search root `path` lies under, or NULL. The match stops at a
// directory boundary: a root /x/proj does not cover /x/projx/vault -- the raw
// prefix match it replaced did, so a read there skipped every check (observed
// with PYTHONPATH naming /x/proj, Bundle 24 PR 2). A root reached here only
// skips the allowlists; the deny side is still asked (runtime_read_policy).
static const char* runtime_root_of(const char* path) {
    if (!path || !*path) return NULL;
    resolve_runtime_roots();
    for (int i = 0; i < runtime_roots_n; i++) {
        const char* root = runtime_roots[i];
        size_t rl = strlen(root);
        if (rl == 0) continue;
        if (strncmp(path, root, rl) != 0) continue;
        if (path[rl] == '\0' || path[rl] == '/' || root[rl - 1] == '/') return root;
    }
    return NULL;
}

int python_c_runtime_roots(const char* const** out) {
    if (out) *out = (const char* const*)runtime_roots;
    return runtime_roots_n;
}

// --- Native code under OS confinement (decision 18) ------------------------
static NaabPyConfinedActiveFn confined_active = NULL;

void python_c_set_confined_active(NaabPyConfinedActiveFn fn) {
    confined_active = fn;
}

// The interpreter's own install: sysconfig's stdlib, platstdlib, purelib and
// platlib, canonical, read once at init (before any block can change
// sys.path or sysconfig). An extension module from anywhere else is foreign.
#define NAAB_MAX_NATIVE_ROOTS 8
static char* native_roots[NAAB_MAX_NATIVE_ROOTS];
static int native_roots_n = 0;

static void resolve_native_roots(void) {
    PyObject* sc = PyImport_ImportModule("sysconfig");
    if (!sc) { PyErr_Clear(); return; }
    PyObject* paths = PyObject_CallMethod(sc, "get_paths", NULL);
    Py_DECREF(sc);
    if (!paths || !PyDict_Check(paths)) { Py_XDECREF(paths); PyErr_Clear(); return; }
    static const char* const keys[] = {"stdlib", "platstdlib", "purelib", "platlib"};
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        PyObject* v = PyDict_GetItemString(paths, keys[i]);  // borrowed
        if (!v || !PyUnicode_Check(v)) continue;
        const char* c = PyUnicode_AsUTF8(v);
        if (!c || !*c) continue;
        char* real = realpath(c, NULL);
        if (!real) continue;
        int dup = 0;
        for (int k = 0; k < native_roots_n; k++)
            if (strcmp(native_roots[k], real) == 0) dup = 1;
        if (dup || native_roots_n >= NAAB_MAX_NATIVE_ROOTS) { free(real); continue; }
        native_roots[native_roots_n++] = real;
    }
    Py_DECREF(paths);
    PyErr_Clear();
}

static int under_native_root(const char* real) {
    for (int i = 0; i < native_roots_n; i++) {
        size_t rl = strlen(native_roots[i]);
        if (strncmp(real, native_roots[i], rl) == 0 &&
            (real[rl] == '\0' || real[rl] == '/'))
            return 1;
    }
    return 0;
}

// A module whose whole purpose is calling native code the program chooses.
static int native_bridge_module(const char* m) {
    if (!m) return 0;
    if (strcmp(m, "ctypes") == 0 || strncmp(m, "ctypes.", 7) == 0) return 1;
    if (strcmp(m, "_ctypes") == 0 || strcmp(m, "_cffi_backend") == 0) return 1;
    if (strcmp(m, "cffi") == 0 || strncmp(m, "cffi.", 5) == 0) return 1;
    return 0;
}

static int refuse_native(const char* what) {
    PyErr_Format(PyExc_PermissionError,
                 "Governance: %s refused: native code cannot be loaded into a "
                 "Python block while OS confinement applies", what);
    return -1;
}

// Pull argument `idx` out of the audit args tuple as a C long. Returns
// have_val=0 when the slot is absent or not an integer (e.g. None).
static long audit_long(PyObject* args, Py_ssize_t idx, int* have_val) {
    *have_val = 0;
    if (!args || !PyTuple_Check(args)) return 0;
    if (PyTuple_Size(args) <= idx) return 0;
    PyObject* o = PyTuple_GetItem(args, idx);  // borrowed
    if (!o || !PyLong_Check(o)) return 0;
    long v = PyLong_AsLong(o);
    if (v == -1 && PyErr_Occurred()) { PyErr_Clear(); return 0; }
    *have_val = 1;
    return v;
}

// A path argument as the bytes the OS will be given (A256). str is encoded
// with the filesystem encoding and surrogateescape, as os.fsencode() does;
// bytes are taken as they are. The hook used to read a path only when it was
// a str, so open(b"vault/s.txt") skipped every check (observed: a blocked file
// read at sandbox standard). Returns NAAB_PATH_OK with *out a new reference
// to a bytes object; NAAB_PATH_NONE for an absent slot, None, or an int (a
// file descriptor: no path to judge -- the descriptor was judged when it was
// opened); NAAB_PATH_BAD for anything else, for text the encoding cannot
// represent and for an embedded NUL, which the caller refuses rather than let
// an unreadable path through. Before the interpreter is initialised (its own
// start-up; no block has run) a str that does not encode is skipped, as before.
enum { NAAB_PATH_NONE = 0, NAAB_PATH_OK = 1, NAAB_PATH_BAD = 2 };
static int audit_path(PyObject* args, Py_ssize_t idx, PyObject** out) {
    *out = NULL;
    if (!args || !PyTuple_Check(args) || PyTuple_Size(args) <= idx) return NAAB_PATH_NONE;
    PyObject* o = PyTuple_GetItem(args, idx);  // borrowed
    if (!o || o == Py_None || PyLong_Check(o)) return NAAB_PATH_NONE;
    PyObject* b = NULL;
    if (PyUnicode_Check(o)) {
        b = Py_IsInitialized() ? PyUnicode_EncodeFSDefault(o) : PyUnicode_AsUTF8String(o);
        if (!b) {
            PyErr_Clear();
            return Py_IsInitialized() ? NAAB_PATH_BAD : NAAB_PATH_NONE;
        }
    } else if (PyBytes_Check(o)) {
        Py_INCREF(o);
        b = o;
    } else {
        return NAAB_PATH_BAD;
    }
    if ((Py_ssize_t)strlen(PyBytes_AS_STRING(b)) != PyBytes_GET_SIZE(b)) {
        Py_DECREF(b);
        return NAAB_PATH_BAD;
    }
    *out = b;
    return NAAB_PATH_OK;
}

// A254: the path the OS will use for a call given a directory descriptor. A
// relative path is resolved against the descriptor's directory, while the
// policy resolves a relative path against the working directory -- so
// os.remove("../vault/s.txt", dir_fd=<fd of data>) was judged as a file
// outside the project and deleted vault/s.txt (observed at standard and
// elevated), and shutil.rmtree, which removes with dir_fd, was refused inside
// an allowed directory. dir_fd < 0 is the working directory (CPython audits an
// absent dir_fd as -1; AT_FDCWD is negative too). Returns a new reference, or
// NULL when the descriptor cannot be read back to a directory path -- the
// caller refuses then.
static PyObject* at_dir_fd(PyObject* path, long dir_fd) {
    const char* p = PyBytes_AS_STRING(path);
    if (dir_fd < 0 || p[0] == '/') {
        Py_INCREF(path);
        return path;
    }
#if defined(__linux__) || defined(__APPLE__)
    char dir[PATH_MAX];
#  if defined(__linux__)
    char link[64];
    snprintf(link, sizeof link, "/proc/self/fd/%ld", dir_fd);
    ssize_t n = readlink(link, dir, sizeof dir - 1);
    if (n <= 0 || (size_t)n >= sizeof dir - 1) return NULL;
    dir[n] = '\0';
    // A directory removed since it was opened reads back "<path> (deleted)".
    static const char deleted[] = " (deleted)";
    size_t dl = strlen(deleted);
    if ((size_t)n >= dl && strcmp(dir + n - dl, deleted) == 0) return NULL;
#  else
    if (fcntl((int)dir_fd, F_GETPATH, dir) == -1) return NULL;
#  endif
    // A socket, pipe or anonymous inode reads back as no absolute path.
    if (dir[0] != '/') return NULL;
    PyObject* joined = PyBytes_FromFormat("%s/%s", dir, p);
    if (!joined) PyErr_Clear();
    return joined;
#else
    return NULL;   // no way to read a descriptor back: refuse
#endif
}

// Pull argument `idx` out of the audit args tuple as a UTF-8 string.
static const char* audit_str(PyObject* args, Py_ssize_t idx) {
    if (!args || !PyTuple_Check(args)) return NULL;
    if (PyTuple_Size(args) <= idx) return NULL;
    PyObject* o = PyTuple_GetItem(args, idx);  // borrowed
    if (!o) return NULL;
    if (PyUnicode_Check(o)) return PyUnicode_AsUTF8(o);
    return NULL;
}

// A35: the host of one address element, as the policy reads it. CPython's
// idna converter takes str, bytes and bytearray for a host, so all three are
// read; bytes are passed as they are. Returns NAAB_NET_HOST with `buf` filled,
// NAAB_NET_BAD_HOST for host text the hook cannot hand on (longer than `n`,
// or an embedded NUL), NAAB_NET_NONE for None, NAAB_NET_NOT_INET otherwise.
static int audit_host(PyObject* o, char* buf, size_t n) {
    const char* p = NULL;
    Py_ssize_t len = 0;
    if (!o || o == Py_None) return NAAB_NET_NONE;
    if (PyUnicode_Check(o)) {
        p = PyUnicode_AsUTF8AndSize(o, &len);
        if (!p) { PyErr_Clear(); return NAAB_NET_BAD_HOST; }
    } else if (PyBytes_Check(o)) {
        p = PyBytes_AS_STRING(o); len = PyBytes_GET_SIZE(o);
    } else if (PyByteArray_Check(o)) {
        p = PyByteArray_AS_STRING(o); len = PyByteArray_GET_SIZE(o);
    } else {
        return NAAB_NET_NOT_INET;
    }
    if (len < 0 || (size_t)len >= n || memchr(p, 0, (size_t)len)) return NAAB_NET_BAD_HOST;
    memcpy(buf, p, (size_t)len);
    buf[len] = 0;
    return NAAB_NET_HOST;
}

// A35: hand one socket event to the network policy. `addr` is the address
// object -- a (host, port, ...) tuple, an AF_UNIX path, None -- or, for the
// forward lookups, the host itself (`host_is_addr`). The policy decides on
// the host lists; this side only decodes. A lookup releases the GIL around the
// call, because the policy may resolve the name itself.
static int naab_net_event(const char* event, int kind, PyObject* addr,
                          PyObject* port_obj, int host_is_addr) {
    char host[1024];
    int address;
    int port = -1;
    host[0] = 0;
    if (host_is_addr) {
        address = audit_host(addr, host, sizeof host);
    } else if (!addr || addr == Py_None) {
        address = NAAB_NET_NONE;
    } else if (PyTuple_Check(addr) && PyTuple_Size(addr) >= 1) {
        address = audit_host(PyTuple_GetItem(addr, 0), host, sizeof host);
        if (address == NAAB_NET_NONE) address = NAAB_NET_NOT_INET;
        if (PyTuple_Size(addr) >= 2) port_obj = PyTuple_GetItem(addr, 1);
    } else {
        address = NAAB_NET_NOT_INET;   // AF_UNIX path, or an address the lists cannot read
    }
    if (port_obj && PyLong_Check(port_obj)) {
        long v = PyLong_AsLong(port_obj);
        if (v == -1 && PyErr_Occurred()) PyErr_Clear();
        else if (v >= 0 && v <= 65535) port = (int)v;
    }

    int ok;
    if (kind == NAAB_NET_LOOKUP) {
        Py_BEGIN_ALLOW_THREADS
        ok = net_policy(event, kind, address, address == NAAB_NET_HOST ? host : NULL, port);
        Py_END_ALLOW_THREADS
    } else {
        ok = net_policy(event, kind, address, address == NAAB_NET_HOST ? host : NULL, port);
    }
    if (ok) return 0;
    PyErr_Format(PyExc_PermissionError, "Governance: %s denied by network policy%s%s",
                 event, address == NAAB_NET_HOST ? ": " : "",
                 address == NAAB_NET_HOST ? host : "");
    return -1;
}

// Refuse `event`, naming `path` (bytes, may be NULL). Python sees the refusal
// as PermissionError at the call.
static int refuse_path(const char* event, PyObject* path) {
    PyObject* shown = path ? PyUnicode_DecodeFSDefaultAndSize(PyBytes_AS_STRING(path),
                                                              PyBytes_GET_SIZE(path))
                           : NULL;
    if (shown) {
        PyErr_Format(PyExc_PermissionError, "Governance: %s denied by sandbox policy: %U",
                     event, shown);
        Py_DECREF(shown);
    } else {
        PyErr_Clear();
        PyErr_Format(PyExc_PermissionError, "Governance: %s denied by sandbox policy", event);
    }
    return -1;
}

// Judge a path already resolved to what the OS will use. A read under one of
// the interpreter's module-search roots is the interpreter loading itself: it
// skips the allowlists but not the deny side (runtime_read_policy). Anything
// else is asked of the full policy. Returns 0 to allow, -1 refused.
static int judge_resolved(const char* event, PyObject* path, int is_write) {
    const char* p = PyBytes_AS_STRING(path);
    const char* root = is_write ? NULL : runtime_root_of(p);
    int ok = root ? (runtime_read_policy ? runtime_read_policy(event, p, root) : 1)
                  : audit_policy(event, p, is_write);
    return ok ? 0 : refuse_path(event, path);
}

// Judge one path argument of `event`: slot `path_idx`, with its directory
// descriptor in slot `dirfd_idx` (-1: the event carries none), as a write or
// a read. `none_is_cwd`: no path means the working directory (os.listdir(),
// os.scandir(), os.listxattr()). Returns 0 to allow, -1 refused.
static int judge_path(const char* event, PyObject* args, Py_ssize_t path_idx,
                      Py_ssize_t dirfd_idx, int is_write, int none_is_cwd) {
    PyObject* raw = NULL;
    int k = audit_path(args, path_idx, &raw);
    if (k == NAAB_PATH_BAD) {
        PyErr_Format(PyExc_PermissionError,
                     "Governance: %s denied: the path argument could not be read", event);
        return -1;
    }
    if (k == NAAB_PATH_NONE) {
        PyObject* o = (args && PyTuple_Check(args) && PyTuple_Size(args) > path_idx)
                          ? PyTuple_GetItem(args, path_idx) : NULL;
        if (!none_is_cwd || (o && o != Py_None)) return 0;   // a descriptor
        raw = PyBytes_FromString(".");
        if (!raw) { PyErr_Clear(); return refuse_path(event, NULL); }
    }
    long dir_fd = -1;
    if (dirfd_idx >= 0) {
        int have = 0;
        long v = audit_long(args, dirfd_idx, &have);
        if (have) dir_fd = v;
    }
    PyObject* path = at_dir_fd(raw, dir_fd);
    Py_DECREF(raw);
    if (!path) {
        PyErr_Format(PyExc_PermissionError,
                     "Governance: %s denied: its directory descriptor could not be resolved",
                     event);
        return -1;
    }
    int rc = judge_resolved(event, path, is_write);
    Py_DECREF(path);
    return rc;
}

// Every audited call that takes one path and is judged by the path policy,
// with the slot of its directory descriptor (-1: none). Argument layouts are
// CPython's audit table, each confirmed by measurement (Bundle 24 PR 2:
// tests/governance_v4/test_python_hook_metadata.sh records the events). Until
// that PR only open, rename, link, symlink, remove, rmdir and truncate were
// judged: chmod, chown, utime, mkdir, the xattr calls and the directory
// listings took effect on a blocked path (observed, A249). os.mkdir was left
// out by #311 for __pycache__ and makedirs(exist_ok): measured, a refused
// mkdir there is what the caller already expects (importlib skips the
// bytecode write, makedirs swallows the error for a directory that exists).
// Not here because CPython raises no audit event for them: os.mkfifo,
// os.mknod, os.stat and os.access (a stat of a blocked file is not judged).
typedef struct {
    const char* event;
    Py_ssize_t path_idx;
    Py_ssize_t dirfd_idx;
    int is_write;
    int none_is_cwd;
} NaabPathEvent;

static const NaabPathEvent kPathEvents[] = {
    // reads: what is in a directory, or a file's extended attributes
    {"os.listdir",     0, -1, 0, 1},
    {"os.scandir",     0, -1, 0, 1},
    {"os.listxattr",   0, -1, 0, 1},
    {"os.getxattr",    0, -1, 0, 0},
    // writes: a change to an existing path's content, metadata or existence
    {"os.chmod",       0,  2, 1, 0},
    {"os.chown",       0,  3, 1, 0},
    {"os.utime",       0,  3, 1, 0},
    {"os.chflags",     0, -1, 1, 0},
    {"os.setxattr",    0, -1, 1, 0},
    {"os.removexattr", 0, -1, 1, 0},
    {"os.mkdir",       0,  2, 1, 0},
    // os.unlink audits as os.remove. A bare fd (truncate on a descriptor)
    // carries no path.
    {"os.remove",      0,  1, 1, 0},
    {"os.rmdir",       0,  1, 1, 0},
    {"os.truncate",    0, -1, 1, 0},
};

static int naab_audit_hook(const char* event, PyObject* args, void* userData) {
    (void)userData;
    // With lazy initialization (WS1.2), ScopedSandbox is already active while
    // CPython boots its own encodings/stdlib before resolve_runtime_roots()
    // populates the runtime root allowlist. Bundled apps boot with -I -S -B so
    // no user code runs during boot; once python_initialized becomes 1, every
    // user block event is enforced.
    if (!python_initialized || !audit_policy || !event) return 0;

    const char* target = NULL;
    int relevant = 0;

    // Decision 18: under OS confinement no native code the program chooses.
    // "import" fires as (name, None) before a module is found and, for an
    // extension module loaded from a file, again as (name, path) -- observed
    // on CPython 3.13 for _cffi_backend from site-packages.
    if (strcmp(event, "import") == 0) {
        if (!confined_active || !confined_active()) return 0;
        const char* mod = audit_str(args, 0);
        if (native_bridge_module(mod)) return refuse_native(mod);
        PyObject* raw = NULL;
        int k = audit_path(args, 1, &raw);
        if (k == NAAB_PATH_NONE) return 0;
        if (k == NAAB_PATH_BAD) return refuse_native("an extension module whose path could not be read");
        char* real = realpath(PyBytes_AS_STRING(raw), NULL);
        Py_DECREF(raw);
        int ok = real && under_native_root(real);
        free(real);
        if (ok) return 0;
        return refuse_native(mod ? mod : "an extension module from outside the interpreter's install");
    }
    if (strncmp(event, "ctypes.", 7) == 0) {
        if (!confined_active || !confined_active()) return 0;
        return refuse_native(event);
    }

    if (strcmp(event, "open") == 0) {
        // args: (path, mode, flags) -- path may be an int fd, which carries no
        // path to adjudicate. The open event carries no dir_fd, so
        // os.open(path, flags, dir_fd=fd) is judged against the working
        // directory: that route stays open (A254) until the Python thread is
        // confined by the OS (Bundle 24 PR 4).
        PyObject* raw = NULL;
        int k = audit_path(args, 0, &raw);
        if (k == NAAB_PATH_NONE) return 0;
        if (k == NAAB_PATH_BAD) {
            PyErr_Format(PyExc_PermissionError,
                         "Governance: %s denied: the path argument could not be read", event);
            return -1;
        }
        int is_write = 0;
        // builtin open() carries a mode STRING (arg 1); os.open() carries
        // mode=None and the O_* access mode in the integer flags (arg 2).
        // Measured: os.open(p, O_WRONLY|O_CREAT) audits ("open", (p, None, int)),
        // so reading only the mode string classified a low-level write as a
        // read. Inspect both.
        const char* mode = audit_str(args, 1);
        if (mode && (strchr(mode, 'w') || strchr(mode, 'a') ||
                     strchr(mode, '+') || strchr(mode, 'x'))) {
            is_write = 1;
        }
        int have_flags = 0;
        long flags = audit_long(args, 2, &have_flags);
        if (have_flags) {
#ifdef O_ACCMODE
            if ((flags & O_ACCMODE) != O_RDONLY) is_write = 1;   // O_WRONLY / O_RDWR
#else
            if ((flags & 3) != 0) is_write = 1;   // POSIX access-mode bits
#endif
#ifdef O_CREAT
            if (flags & O_CREAT) is_write = 1;
#endif
#ifdef O_TRUNC
            if (flags & O_TRUNC) is_write = 1;
#endif
#ifdef O_APPEND
            if (flags & O_APPEND) is_write = 1;
#endif
        }
        int rc = judge_resolved(event, raw, is_write);
        Py_DECREF(raw);
        return rc;
    } else if (strcmp(event, "os.system") == 0) {
        target = audit_str(args, 0);
        relevant = 1;
    } else if (strcmp(event, "subprocess.Popen") == 0) {
        target = audit_str(args, 0);
        relevant = 1;
    } else if (strncmp(event, "os.exec", 7) == 0 ||
               strcmp(event, "os.posix_spawn") == 0) {
        target = audit_str(args, 0);
        relevant = 1;
    } else if (strncmp(event, "socket.", 7) == 0) {
        // A35: the network capability AND the host lists, which this hook used
        // to skip -- it judged socket.connect on NET_CONNECT alone, and never
        // saw sendto/sendmsg (a UDP datagram left with network disabled,
        // observed) or a lookup. Each event's arguments, per CPython's audit
        // table: getaddrinfo (host, port, family, type, proto);
        // gethostbyname[_ex] (hostname,); gethostbyaddr (ip_address,);
        // getnameinfo (sockaddr, flags); connect, sendto, sendmsg (self, address).
        if (!net_policy) {
            // No network policy registered: the capability check alone, as
            // before A35.
            relevant = strcmp(event, "socket.connect") == 0;
            if (!relevant) return 0;
            if (audit_policy(event, NULL, 0)) return 0;
            PyErr_Format(PyExc_PermissionError, "Governance: %s denied by sandbox policy", event);
            return -1;
        }
        const char* e = event + 7;
        PyObject* a0 = (args && PyTuple_Check(args) && PyTuple_Size(args) > 0) ? PyTuple_GetItem(args, 0) : NULL;
        PyObject* a1 = (args && PyTuple_Check(args) && PyTuple_Size(args) > 1) ? PyTuple_GetItem(args, 1) : NULL;
        if (strcmp(e, "getaddrinfo") == 0)
            return naab_net_event(event, NAAB_NET_LOOKUP, a0, a1, 1);
        if (strcmp(e, "gethostbyname") == 0 || strcmp(e, "gethostbyname_ex") == 0)
            return naab_net_event(event, NAAB_NET_LOOKUP, a0, NULL, 1);
        if (strcmp(e, "gethostbyaddr") == 0)
            return naab_net_event(event, NAAB_NET_REVERSE, a0, NULL, 1);
        if (strcmp(e, "getnameinfo") == 0)
            return naab_net_event(event, NAAB_NET_REVERSE, a0, NULL, 0);
        if (strcmp(e, "connect") == 0 || strcmp(e, "sendto") == 0 || strcmp(e, "sendmsg") == 0)
            return naab_net_event(event, NAAB_NET_SEND, a1, NULL, 0);
        return 0;
    } else if (strcmp(event, "os.rename") == 0) {
        // (src, dst, src_dir_fd, dst_dir_fd): os.rename and os.replace both
        // audit here, and same-filesystem shutil.move routes through os.rename
        // too. The destination is overwritten and the source is removed, so
        // BOTH paths are write-intent -- deny on the first the policy refuses.
        if (judge_path(event, args, 0, 2, 1, 0) < 0) return -1;
        return judge_path(event, args, 1, 3, 1, 0);
    } else if (strcmp(event, "os.link") == 0) {
        // (src, dst, src_dir_fd, dst_dir_fd): a new name (dst) is created for
        // the source's file. A255: the source is judged too, as a write -- a
        // hard link from an allowed directory to a blocked file read it and
        // overwrote it (observed), because the policy judges a name and the
        // link is a second name for the same file. A source the program may
        // write gains nothing from a second name.
        if (judge_path(event, args, 0, 2, 1, 0) < 0) return -1;
        return judge_path(event, args, 1, 3, 1, 0);
    } else if (strcmp(event, "os.symlink") == 0) {
        // (src, dst, dir_fd): a new name (dst) is created. The source is the
        // link's text, not a file this call touches; a later open through the
        // link is judged at its canonical target.
        return judge_path(event, args, 1, 2, 1, 0);
    } else {
        for (size_t i = 0; i < sizeof kPathEvents / sizeof kPathEvents[0]; i++) {
            const NaabPathEvent* pe = &kPathEvents[i];
            if (strcmp(event, pe->event) == 0)
                return judge_path(event, args, pe->path_idx, pe->dirfd_idx, pe->is_write,
                                  pe->none_is_cwd);
        }
    }

    if (!relevant) return 0;

    if (audit_policy(event, target, 0)) return 0;

    PyErr_Format(PyExc_PermissionError,
                 "Governance: %s denied by sandbox policy%s%s",
                 event,
                 target ? ": " : "",
                 target ? target : "");
    return -1;
}

/**
 * Initialize Python interpreter
 */
int python_c_init(void) {
    if (python_initialized) {
        return 0;
    }
    if (!naabPythonLoad()) {
        return -1;
    }

    // Install the sandbox audit hook BEFORE Py_Initialize so it observes
    // the interpreter from the start and cannot be displaced afterwards.
    PySys_AddAuditHook(naab_audit_hook, NULL);

    // Initialize Python (returns -1 cleanly on config/init failure)
    if (naabPythonStart() != 0) {
        return -1;
    }
    main_ident = PyThread_get_thread_ident();
    // Read once, here, before any block runs: the module-search roots (a
    // block that changed sys.path before its first audited call used to have
    // its own roots read) and the interpreter's install (decision 18).
    resolve_runtime_roots();
    resolve_native_roots();
    running_lock = PyThread_allocate_lock();
    naab_timeout_exc = PyErr_NewException("naab.ExecutionTimeout", PyExc_BaseException, NULL);

    // Release the GIL and save the main thread state
    // This allows worker threads to create their own thread states
    main_thread_state = PyEval_SaveThread();

    python_initialized = 1;
    return 0;
}

/**
 * Create a Python thread state for the current thread.
 *
 * PyThreadState_New() is safe to call from any thread without the GIL.
 * It uses its own internal lock (HEAD_LOCK) for thread safety.
 * The thread_id will be set to the CALLING thread's ID (correct for workers).
 */
void* python_c_create_thread_state(void) {
    if (!python_initialized) {
        fprintf(stderr, "[PythonC] Cannot create thread state: not initialized\n");
        return NULL;
    }

    // Get the main interpreter state (safe without GIL - just returns a pointer)
    PyInterpreterState* interp = PyInterpreterState_Main();
    if (!interp) {
        fprintf(stderr, "[PythonC] Cannot create thread state: no main interpreter\n");
        return NULL;
    }

    // Create a new thread state for this thread
    // PyThreadState_New has its own internal lock, safe without GIL
    // Sets thread_id = PyThread_get_thread_ident() = this thread's ID
    PyThreadState* tstate = PyThreadState_New(interp);
    if (!tstate) {
        fprintf(stderr, "[PythonC] Failed to create thread state\n");
        return NULL;
    }

    return (void*)tstate;
}

/**
 * Register a pre-created thread state for the current thread (TLS)
 */
void python_c_set_thread_state(void* tstate) {
    worker_tstate = (PyThreadState*)tstate;
}

/**
 * Destroy a pre-created thread state
 */
void python_c_destroy_thread_state(void* tstate) {
    if (!tstate) return;

    PyThreadState* ts = (PyThreadState*)tstate;

    // Need GIL to clear thread state (may trigger Python object finalization)
    PyEval_RestoreThread(ts);
    PyThreadState_Clear(ts);

    // Release GIL and delete the thread state
    // PyThreadState_DeleteCurrent() does both atomically
    PyThreadState_DeleteCurrent();

    // Clear TLS if this was our state
    if (worker_tstate == ts) {
        worker_tstate = NULL;
    }

}

/**
 * Acquire the GIL safely from any thread.
 *
 * Worker threads (with pre-created state): PyEval_RestoreThread
 *   - No TLS lookup via Python's autoTSSkey
 *   - No potential PyThreadState_New allocation
 *   - Minimal code path: just swap tstate + acquire mutex
 *
 * Main/unregistered threads: PyGILState_Ensure (fallback)
 *
 * Returns GIL_HANDLE_PRECREATED (-1) for pre-created, or PyGILState_STATE for fallback
 */
int python_c_gil_acquire(void) {
    if (worker_tstate) {
        // Worker thread: use pre-created state
        // PyEval_RestoreThread sets tstate as current + acquires GIL mutex
        // This is a MUCH simpler code path than PyGILState_Ensure
        PyEval_RestoreThread(worker_tstate);
        return GIL_HANDLE_PRECREATED;
    } else {
        // Main thread or unregistered thread: use PyGILState
        // (safe on main thread, risky on workers - but workers have pre-created states)
        PyGILState_STATE gstate = PyGILState_Ensure();
        return (int)gstate;
    }
}

/**
 * Release the GIL safely. Companion to python_c_gil_acquire().
 */
void python_c_gil_release(int handle) {
    if (handle == GIL_HANDLE_PRECREATED) {
        // Worker thread: save thread state and release GIL
        // PyEval_SaveThread returns the current tstate and releases GIL
        worker_tstate = PyEval_SaveThread();
    } else {
        // Main thread: use PyGILState
        PyGILState_Release((PyGILState_STATE)handle);
    }
}

/**
 * Execute Python code (statement mode) - thread-safe
 */
PythonCResult python_c_execute(const char* code) {
    PythonCResult result = {0};

    if (!python_initialized) {
        result.success = 0;
        result.error_message = strdup("Python not initialized. Call python_c_init() first.");
        result.result = NULL;
        return result;
    }

    // Acquire GIL safely (pre-created state on workers, PyGILState on main)
    int gil_handle = python_c_gil_acquire();

    // Get __main__ module
    PyObject* main_module = PyImport_AddModule("__main__");
    if (!main_module) {
        result.success = 0;
        result.error_message = strdup("Failed to get __main__ module");
        result.result = NULL;
        python_c_gil_release(gil_handle);
        return result;
    }

    // Get global dict
    PyObject* globals = PyModule_GetDict(main_module);
    if (!globals) {
        result.success = 0;
        result.error_message = strdup("Failed to get globals dict");
        result.result = NULL;
        python_c_gil_release(gil_handle);
        return result;
    }

    // Execute code as file input (allows statements)
    python_c_running_enter();
    PyObject* py_result = PyRun_String(code, Py_file_input, globals, globals);
    python_c_running_leave();

    if (py_result == NULL) {
        // Error occurred
        PyObject *ptype, *pvalue, *ptraceback;
        PyErr_Fetch(&ptype, &pvalue, &ptraceback);

        if (pvalue) {
            PyObject* str_exc = PyObject_Str(pvalue);
            if (str_exc) {
                const char* error_str = PyUnicode_AsUTF8(str_exc);
                result.error_message = strdup(error_str ? error_str : "Unknown Python error");
                Py_DECREF(str_exc);
            } else {
                result.error_message = strdup("Unknown Python error");
            }
        } else {
            result.error_message = strdup("Unknown Python error");
        }

        Py_XDECREF(ptype);
        Py_XDECREF(pvalue);
        Py_XDECREF(ptraceback);

        result.success = 0;
        result.result = NULL;
    } else {
        // Success
        result.success = 1;
        result.error_message = NULL;
        result.result = py_result;  // Transfer ownership
    }

    // Release GIL
    python_c_gil_release(gil_handle);

    return result;
}

/**
 * Execute Python expression (eval mode) - thread-safe
 */
PythonCResult python_c_eval(const char* code) {
    PythonCResult result = {0};

    if (!python_initialized) {
        result.success = 0;
        result.error_message = strdup("Python not initialized. Call python_c_init() first.");
        result.result = NULL;
        return result;
    }

    // Acquire GIL safely
    int gil_handle = python_c_gil_acquire();

    // Get __main__ module
    PyObject* main_module = PyImport_AddModule("__main__");
    if (!main_module) {
        result.success = 0;
        result.error_message = strdup("Failed to get __main__ module");
        result.result = NULL;
        python_c_gil_release(gil_handle);
        return result;
    }

    // Get global dict
    PyObject* globals = PyModule_GetDict(main_module);
    if (!globals) {
        result.success = 0;
        result.error_message = strdup("Failed to get globals dict");
        result.result = NULL;
        python_c_gil_release(gil_handle);
        return result;
    }

    // Evaluate expression
    python_c_running_enter();
    PyObject* py_result = PyRun_String(code, Py_eval_input, globals, globals);
    python_c_running_leave();

    if (py_result == NULL) {
        // Error occurred
        PyObject *ptype, *pvalue, *ptraceback;
        PyErr_Fetch(&ptype, &pvalue, &ptraceback);

        if (pvalue) {
            PyObject* str_exc = PyObject_Str(pvalue);
            if (str_exc) {
                const char* error_str = PyUnicode_AsUTF8(str_exc);
                result.error_message = strdup(error_str ? error_str : "Unknown Python error");
                Py_DECREF(str_exc);
            } else {
                result.error_message = strdup("Unknown Python error");
            }
        } else {
            result.error_message = strdup("Unknown Python error");
        }

        Py_XDECREF(ptype);
        Py_XDECREF(pvalue);
        Py_XDECREF(ptraceback);

        result.success = 0;
        result.result = NULL;
    } else {
        // Success
        result.success = 1;
        result.error_message = NULL;
        result.result = py_result;  // Transfer ownership
    }

    // Release GIL
    python_c_gil_release(gil_handle);

    return result;
}

/**
 * Convert PyObject to string
 */
char* python_c_object_to_string(PyObject* obj) {
    if (!obj) {
        return strdup("(null)");
    }

    // Acquire GIL safely
    int gil_handle = python_c_gil_acquire();

    PyObject* str = PyObject_Str(obj);
    char* result = NULL;

    if (str) {
        const char* utf8 = PyUnicode_AsUTF8(str);
        result = strdup(utf8 ? utf8 : "(error)");
        Py_DECREF(str);
    } else {
        result = strdup("(error)");
    }

    python_c_gil_release(gil_handle);

    return result;
}

/**
 * Free PythonCResult
 */
void python_c_free_result(PythonCResult* result) {
    if (!result) return;

    if (result->error_message) {
        free(result->error_message);
        result->error_message = NULL;
    }

    if (result->result) {
        // Acquire GIL safely to decref Python object
        int gil_handle = python_c_gil_acquire();
        Py_DECREF(result->result);
        python_c_gil_release(gil_handle);
        result->result = NULL;
    }
}

/**
 * Warm up Python C API from worker thread.
 *
 * Exercises all Python C API functions that will be used during actual
 * polyglot execution. This creates CFI shadow entries in Android's bionic
 * linker EARLY (before address space gets fragmented by QuickJS etc.).
 *
 * Must be called after python_c_set_thread_state() and with GIL NOT held.
 */
void python_c_warmup(void) {
    // === CRITICAL: Warm up libc functions FIRST ===
    // On Android, bionic's CFI allocates shadow memory (via mmap) the first
    // time each function pointer target is called from a shared library.
    // We must exercise all libc functions that Python's .so will use
    // BEFORE address space gets fragmented by other allocations.
    // Without this, later Python calls to printf/write/malloc/etc trigger
    // mmap for CFI shadow entries, which fails on fragmented address space.
    {
        // stdio functions used by Python internals
        char buf[64];
        snprintf(buf, sizeof(buf), "warmup %d", 42);
        fprintf(stderr, "%s", "");  // Zero-length write exercises fprintf
        fflush(stderr);
        fflush(stdout);

        // Memory allocation (Python's allocator uses these)
        void* p = malloc(1024);
        if (p) {
            memset(p, 0, 1024);
            free(p);
        }
        p = calloc(1, 256);
        if (p) free(p);
        p = realloc(NULL, 128);
        if (p) free(p);

        // String operations (used throughout Python)
        char tmp[32];
        strncpy(tmp, "test", sizeof(tmp));
        strlen(tmp);
        strcmp(tmp, "test");
        memcpy(buf, tmp, 4);
        memmove(buf + 4, tmp, 4);
    }

    // Acquire GIL using our pre-created thread state
    int gil_handle = python_c_gil_acquire();

    // === Exercise all Python C API functions used in execution path ===

    // 1. Module and globals access (used in every eval/execute)
    PyObject* main_module = PyImport_AddModule("__main__");
    PyObject* globals = PyModule_GetDict(main_module);

    // 2. Expression evaluation (Py_eval_input) - the main execution path
    PyObject* result = PyRun_String("1+1", Py_eval_input, globals, globals);
    if (result) {
        // 3. Integer type checking and conversion
        if (PyLong_Check(result)) {
            long long ll_val = PyLong_AsLongLong(result);
            (void)ll_val;  // Suppress unused warning
        }

        // 4. Object-to-string conversion
        PyObject* str_repr = PyObject_Str(result);
        if (str_repr) {
            PyUnicode_AsUTF8(str_repr);
            Py_DECREF(str_repr);
        }

        Py_DECREF(result);
    } else {
        PyErr_Clear();
    }

    // 5. Statement execution (Py_file_input)
    result = PyRun_String("_warmup_var = 42", Py_file_input, globals, globals);
    Py_XDECREF(result);

    // 6. Float operations
    PyObject* float_val = PyFloat_FromDouble(3.14);
    if (float_val) {
        PyFloat_Check(float_val);
        PyFloat_AsDouble(float_val);
        Py_DECREF(float_val);
    }

    // 7. String operations
    PyObject* str_val = PyUnicode_FromString("warmup");
    if (str_val) {
        PyUnicode_Check(str_val);
        PyUnicode_AsUTF8(str_val);
        Py_DECREF(str_val);
    }

    // 8. Boolean operations
    PyBool_Check(Py_True);
    PyBool_Check(Py_False);

    // 9. None check
    (void)(Py_None);

    // 10. List operations (used for array conversion)
    PyObject* list = PyList_New(2);
    if (list) {
        PyList_SetItem(list, 0, PyLong_FromLong(1));   // Steals ref
        PyList_SetItem(list, 1, PyLong_FromLong(2));   // Steals ref
        PyList_Size(list);
        PyList_GetItem(list, 0);  // Borrowed ref
        PyList_Check(list);
        Py_DECREF(list);
    }

    // 11. Tuple operations (used for tuple->array conversion)
    PyObject* tuple = PyTuple_New(1);
    if (tuple) {
        PyTuple_SetItem(tuple, 0, PyLong_FromLong(42));  // Steals ref
        PyTuple_Size(tuple);
        PyTuple_GetItem(tuple, 0);  // Borrowed ref
        PyTuple_Check(tuple);
        Py_DECREF(tuple);
    }

    // 12. Dict operations (used for dict conversion)
    PyObject* dict = PyDict_New();
    if (dict) {
        PyObject* key = PyUnicode_FromString("key");
        PyObject* val = PyLong_FromLong(99);
        PyDict_SetItem(dict, key, val);
        Py_DECREF(key);
        Py_DECREF(val);

        // Dict iteration
        PyObject *dk, *dv;
        Py_ssize_t pos = 0;
        while (PyDict_Next(dict, &pos, &dk, &dv)) {
            // Just iterate - exercises the function
        }
        PyDict_Check(dict);
        Py_DECREF(dict);
    }

    // 13. Error handling functions
    PyErr_Clear();
    // Trigger and fetch an error
    PyObject* bad_result = PyRun_String("undefined_var_xyz", Py_eval_input, globals, globals);
    if (!bad_result) {
        PyObject *ptype, *pvalue, *ptraceback;
        PyErr_Fetch(&ptype, &pvalue, &ptraceback);
        if (pvalue) {
            PyObject* err_str = PyObject_Str(pvalue);
            if (err_str) Py_DECREF(err_str);
        }
        Py_XDECREF(ptype);
        Py_XDECREF(pvalue);
        Py_XDECREF(ptraceback);
    } else {
        Py_DECREF(bad_result);
    }

    // 14. Long conversion edge cases
    PyObject* big_int = PyLong_FromLongLong(2147483647LL);
    if (big_int) {
        PyLong_AsDouble(big_int);
        Py_DECREF(big_int);
    }

    // 15. Py_INCREF/Py_DECREF/Py_XDECREF exercise
    Py_INCREF(Py_None);
    Py_DECREF(Py_None);

    // Clean up warmup variable
    result = PyRun_String("del _warmup_var", Py_file_input, globals, globals);
    Py_XDECREF(result);

    // Release GIL
    python_c_gil_release(gil_handle);

}

/**
 * Shutdown Python
 */
int python_c_shutdown(void) {
    if (!python_initialized) {
        fprintf(stderr, "[PythonC] Not initialized\n");
        return -1;
    }

    // Skip Py_Finalize on Android.
    // Py_Finalize triggers bionic CFI crashes when thread pool workers
    // have touched Python (CFI shadow memory mmap fails during finalization).
    // This is safe: the OS cleans up all process resources on exit.
    // Many Python embedding applications skip Py_Finalize for similar reasons.
    python_initialized = 0;
    main_thread_state = NULL;

    return 0;
}
