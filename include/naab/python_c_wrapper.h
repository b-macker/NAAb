#pragma once
/**
 * Pure C Wrapper for Python Execution
 *
 * Provides thread-safe Python execution from any thread.
 * Uses pre-created PyThreadState + PyEval_RestoreThread/SaveThread
 * to avoid PyGILState_Ensure which crashes on Android (bionic CFI).
 *
 * No pybind11 overhead - uses raw Python C API for 5x better performance.
 */


#ifdef HAVE_PYBIND11
#include <Python.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Execution result structure
 */
typedef struct {
    int success;           // 1 = success, 0 = error
    char* error_message;   // Error message (NULL if success)
#ifdef HAVE_PYBIND11
    PyObject* result;      // Python result object (NULL if error or void)
#else
    void* result;          // Opaque when Python is unavailable
#endif
} PythonCResult;

/**
 * Initialize Python interpreter (call once from main thread)
 *
 * This function:
 * - Initializes Python via Py_Initialize()
 * - Releases the GIL via PyEval_SaveThread()
 * - Saves main thread state for later GIL re-acquisition
 *
 * Returns: 0 on success, -1 on error
 */
int python_c_init(void);

/**
 * Audit policy callback — the sandbox's call site inside CPython.
 *
 * Every other I/O path in NAAb asks the sandbox directly (file.read ->
 * canRead, http.get -> canConnect, process.run -> canExecuteCommand). A
 * polyglot block is the one path with no NAAb call site: once control enters
 * CPython there is nowhere to put the question, which is why polyglot
 * governance has been source-text-only and why an object-graph traversal
 * (reaching an already-cached module without importing) escaped it.
 *
 * PySys_AddAuditHook is CPython's own embedder hook. It fires at the moment
 * of the operation regardless of how the module reference was obtained, so it
 * supplies the missing call site. This wrapper handles the Python-side
 * mechanics (decoding audit args, and recognising the interpreter loading its
 * own modules); the policy decision belongs to C++, which owns the sandbox.
 *
 * Returns 1 to allow, 0 to deny. `target` is the primary argument for the
 * event (path, command, or host) and may be NULL. `is_write` is 1 when the
 * event carries write intent.
 *
 * Must be set before python_c_init(); the hook is installed prior to
 * Py_Initialize() and, per CPython's guarantee, can never be removed
 * afterwards — unlike the builtins.__import__ override, which the executed
 * block can reassign.
 */
typedef int (*NaabPyAuditPolicyFn)(const char* event, const char* target, int is_write);
void python_c_set_audit_policy(NaabPyAuditPolicyFn fn);

/**
 * The interpreter reading its own runtime (Bundle 24 PR 2): a read of `path`
 * under one of its module-search roots (`root`, as sys.path, sys.prefix or
 * sys.base_prefix held it when the hook first looked). Such a read skips the
 * allowlists -- the interpreter loading its modules is what "you may run
 * Python" means -- but not the deny side: a blocked path under a root (the
 * operator's PYTHONPATH naming the project, observed) is still refused.
 * Return 1 to allow, 0 to deny. Unset: allowed, as before.
 */
typedef int (*NaabPyRuntimeReadFn)(const char* event, const char* path, const char* root);
void python_c_set_runtime_read_policy(NaabPyRuntimeReadFn fn);

/**
 * Network policy for the socket audit events (A35): a lookup
 * (socket.getaddrinfo, gethostbyname, gethostbyname_ex), a reverse lookup
 * (gethostbyaddr, getnameinfo), or a send to an address (socket.connect --
 * connect_ex audits as connect -- sendto, sendmsg).
 *
 * `address` says what the event carried: NAAB_NET_HOST with `host` the host
 * text exactly as the program wrote it (str, bytes or bytearray, decoded as
 * bytes); NAAB_NET_BAD_HOST for host text the hook could not take (too long,
 * an embedded NUL); NAAB_NET_NOT_INET for an address with no host text (an
 * AF_UNIX path, an AF_NETLINK pair); NAAB_NET_NONE for no address at all
 * (sendmsg on a connected socket, getaddrinfo(None, ...)). `port` is -1 when
 * the address carries no integer port. Returns 1 to allow, 0 to deny.
 *
 * A lookup is called with the GIL RELEASED: when the policy admits a name it
 * resolves it itself (python_c_executor.cpp), and a DNS wait must not stall
 * every other Python thread.
 */
enum { NAAB_NET_LOOKUP = 0, NAAB_NET_REVERSE = 1, NAAB_NET_SEND = 2 };
enum { NAAB_NET_NONE = -1, NAAB_NET_NOT_INET = 0, NAAB_NET_HOST = 1, NAAB_NET_BAD_HOST = 2 };
typedef int (*NaabPyNetPolicyFn)(const char* event, int kind, int address,
                                 const char* host, int port);
void python_c_set_net_policy(NaabPyNetPolicyFn fn);

/**
 * The version of the EMBEDDED interpreter (Py_GetVersion()), e.g.
 * "3.11.2 (main, ...) [GCC ...]". Valid before python_c_init().
 */
const char* python_c_version(void);

/**
 * Create a Python thread state for the current thread.
 *
 * Safe to call from any thread WITHOUT the GIL.
 * Uses PyThreadState_New() which has its own internal lock.
 * The thread state will have the correct thread_id for the calling thread.
 *
 * Call this from each worker thread at startup, then pass the result
 * to python_c_set_thread_state().
 *
 * @return Opaque handle (void* wrapping PyThreadState*). NULL on error.
 */
void* python_c_create_thread_state(void);

/**
 * Register a pre-created thread state for the current thread.
 *
 * After calling this, python_c_gil_acquire/release will use the
 * pre-created state instead of PyGILState_Ensure (which crashes on Android).
 *
 * @param tstate Handle from python_c_create_thread_state()
 */
void python_c_set_thread_state(void* tstate);

/**
 * Destroy a pre-created thread state.
 *
 * Call when the worker thread is about to exit.
 * Acquires GIL internally to safely clean up.
 *
 * @param tstate Handle from python_c_create_thread_state()
 */
void python_c_destroy_thread_state(void* tstate);

/**
 * Acquire the GIL safely from any thread.
 *
 * On worker threads (with pre-created state): uses PyEval_RestoreThread
 * On main/unregistered threads: uses PyGILState_Ensure
 *
 * This avoids the Android bionic CFI crash that occurs with
 * repeated PyGILState_Ensure calls from thread pool workers.
 *
 * @return Handle to pass to python_c_gil_release(). Opaque int.
 */
int python_c_gil_acquire(void);

/**
 * Release the GIL safely. Companion to python_c_gil_acquire().
 *
 * @param handle Value returned by python_c_gil_acquire()
 */
void python_c_gil_release(int handle);

/**
 * Execute Python code from ANY thread (thread-safe)
 *
 * Uses python_c_gil_acquire/release internally for safe GIL management.
 *
 * @param code Python code to execute
 * @return PythonCResult containing success/error and result
 *
 * IMPORTANT: Caller must free result with python_c_free_result()
 */
PythonCResult python_c_execute(const char* code);

/**
 * Execute Python expression and return result (thread-safe)
 *
 * Uses python_c_gil_acquire/release internally for safe GIL management.
 *
 * @param code Python expression to evaluate
 * @return PythonCResult containing success/error and result
 *
 * IMPORTANT: Caller must free result with python_c_free_result()
 */
PythonCResult python_c_eval(const char* code);

/**
 * Free PythonCResult resources
 *
 * @param result Result to free
 */
void python_c_free_result(PythonCResult* result);

/**
 * Convert PyObject to string representation
 *
 * @param obj PyObject to convert
 * @return String representation (caller must free with free())
 */
#ifdef HAVE_PYBIND11
char* python_c_object_to_string(PyObject* obj);
#else
char* python_c_object_to_string(void* obj);
#endif

/**
 * Warm up Python C API from worker thread.
 *
 * Must be called AFTER python_c_set_thread_state().
 * Acquires GIL and exercises all Python C API functions that will be
 * used later (PyRun_String, type conversion, list/dict operations).
 *
 * Purpose: On Android, bionic's CFI (Control Flow Integrity) allocates
 * shadow memory via mmap() the first time each function pointer target
 * is called. If this happens LATE (after address space is fragmented
 * by QuickJS/other allocations), mmap() fails and the process crashes.
 * By warming up ALL Python functions EARLY during worker startup, we
 * ensure CFI shadow entries exist before address space fills up.
 */
void python_c_warmup(void);

/**
 * Execution-timeout interrupt.
 *
 * `--timeout` is a flag the NAAb interpreter polls; code running inside
 * CPython never polls it, so a <<python>> busy loop ran to completion however
 * long it took. python_c_interrupt() queues a CPython pending call
 * that raises TimeoutError in the running code. It needs neither a thread
 * state nor the GIL (so no PyGILState_Ensure on a foreign thread), and is
 * called from the timeout's timer thread.
 *
 * The pending call re-checks `check` when it runs, so a stale request cannot
 * fire into a later, unrelated block; while the timeout stands it re-queues
 * itself, so `except Exception: pass` in a loop cannot swallow it.
 *
 * CPython runs pending calls on its MAIN thread only, so a worker thread
 * (parallel polyglot groups, async executors) is interrupted differently: with
 * PyThreadState_SetAsyncExc, which needs the GIL. Workers are found through a
 * registry of threads currently running Python (python_c_running_enter/leave).
 *
 * python_c_interrupt(key, all): interrupt the Python execution running on
 * the thread whose PyThread ident equals `key`, or every running execution
 * when `all` is nonzero. Blocks the calling (timer) thread until each targeted
 * WORKER execution has left Python, re-sending the exception every 100 ms,
 * since a single async exception can be caught and swallowed. Not on Android,
 * where taking the GIL from a foreign thread is the bionic CFI crash this file
 * avoids: there, only the main thread is interrupted.
 */
typedef int (*NaabPyTimeoutCheckFn)(void);
void python_c_set_timeout_check(NaabPyTimeoutCheckFn check);
void python_c_interrupt(unsigned long key, int all);

/* Bracket code that runs Python bytecode on the calling thread. enter() must
 * be called with the GIL held (it drops any async exception left over from an
 * interrupt that arrived after the previous block ended); leave() may be
 * called with or without it. */
void python_c_running_enter(void);
void python_c_running_leave(void);

/* The confined Python thread (Bundle 24 PR 4) runs a block for ANOTHER
 * thread, whose deadline is armed and fires with that thread's key. Set the
 * key the next python_c_running_enter() on THIS thread registers as the
 * execution's owner, so python_c_interrupt(owner_key, 0) reaches the confined
 * thread; 0 means the thread itself, as before. */
void python_c_set_running_owner(unsigned long owner_key);

/* --- Native code under OS confinement (Bundle 24 PR 4, decision 18) -------
 * Native code loaded into NAAb runs outside a thread's Landlock domain once it
 * registers something another thread runs (a C signal or fork handler), and
 * Landlock cannot stop code being mapped. While `active()` answers nonzero,
 * the hook refuses: importing ctypes, _ctypes or _cffi_backend (and cffi);
 * every ctypes.* audit event; and loading an extension module whose file
 * lies outside the interpreter's own install (sysconfig's stdlib,
 * platstdlib, purelib and platlib, read once at init). */
typedef int (*NaabPyConfinedActiveFn)(void);
void python_c_set_confined_active(NaabPyConfinedActiveFn fn);

/* The interpreter's module-search roots (sys.path entries, prefix,
 * base_prefix), resolved once with the GIL held: what a confined Python
 * thread must still read to import its own modules. Returns the count and
 * sets *out to an array the wrapper owns. */
int python_c_runtime_roots(const char* const** out);

/**
 * Shutdown Python interpreter (call once from main thread)
 *
 * Returns: 0 on success, -1 on error
 */
int python_c_shutdown(void);

#ifdef __cplusplus
}
#endif

