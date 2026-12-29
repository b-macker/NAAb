/**
 * Finds the machine's Python and loads it (A364). See naab/python_api.h.
 *
 * Which Python: the one `python3` names, because its version and packages are
 * what the user expects a <<python>> block to have. `python3` on PATH resolves
 * to pythonX.Y, and the shared library of that same version is looked for
 * beside it and where the system's loader looks. Nothing is loaded, and blocks
 * run through python3 itself, when
 *   - it has no shared library (a Debian or Ubuntu python3 without the
 *     libpythonX.Y package, a pyenv build without --enable-shared). Another
 *     version's is never used in its place: a block would silently run on a
 *     different Python;
 *   - it does not say its version (a pyenv shim, the macOS stub);
 *   - a relative PATH entry names it (find_python3());
 *   - there is no `python3`. A library alone may lack its standard library,
 *     and CPython ends the process when it starts without one.
 */

#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   /* RTLD_DEFAULT and friends; must precede every include */
#endif

#define NAAB_PYTHON_API_TABLE_ONLY
#include "naab/python_api.h"

#ifndef _WIN32

#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NAAB_PY_OLDEST 10   /* 3.10 */

NaabPythonApi naab_py;
int naab_py_minor;

static pthread_once_t load_once = PTHREAD_ONCE_INIT;
static int loaded = 0;
static char library[PATH_MAX];
static char load_error[PATH_MAX + 256];

static int executable_file(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0;
}

/* The first `python3` on PATH, links resolved, as running it would find it.
 * Returns 1; 0 when there is none; -1 when a relative (or empty) entry names
 * it. That is a directory the project may write, and both the library and
 * CPython's own search for its standard library would follow it into NAAb's
 * process, so nothing is loaded then. */
static int find_python3(char out[PATH_MAX]) {
    const char* path = getenv("PATH");
    while (path) {
        const char* end = strchr(path, ':');
        size_t n = end ? (size_t)(end - path) : strlen(path);
        char file[PATH_MAX];
        if (n + sizeof "./python3" <= sizeof file) {
            memcpy(file, path, n);
            strcpy(file + n, n ? "/python3" : "./python3");
            if (executable_file(file) && realpath(file, out)) return file[0] == '/' ? 1 : -1;
        }
        path = end ? end + 1 : NULL;
    }
    return 0;
}

/* The Y of a file named exactly python3.Y, or -1 (python3, python3.13t). */
static int minor_version(const char* file) {
    const char* base = strrchr(file, '/');
    base = base ? base + 1 : file;
    if (strncmp(base, "python3.", 8) != 0 || !base[8]) return -1;
    char* end = NULL;
    long v = strtol(base + 8, &end, 10);
    return (*end == '\0' && v >= 0 && v < 1000) ? (int)v : -1;
}

/* Fill the table from an opened library. Returns 1, or 0 with load_error set. */
static int accept_library(void* lib, const char* name, int minor) {
    NaabPythonApi api;
    const char* missing = NULL;
    memset(&api, 0, sizeof api);
#define NAAB_PY_FIELD(ret, fn, args) \
    if (!(*(void**)(&api.fn) = dlsym(lib, #fn)) && !missing) missing = #fn;
    NAAB_PY_FUNCTIONS(NAAB_PY_FIELD)
#undef NAAB_PY_FIELD
#define NAAB_PY_FIELD(field, symbol) \
    if (!(api.field = dlsym(lib, #symbol)) && !missing) missing = #symbol;
    NAAB_PY_OBJECTS(NAAB_PY_FIELD)
#undef NAAB_PY_FIELD
#define NAAB_PY_FIELD(exc) \
    if (!(*(void**)(&api.exc) = dlsym(lib, #exc)) && !missing) missing = #exc;
    NAAB_PY_EXCEPTIONS(NAAB_PY_FIELD)
#undef NAAB_PY_FIELD
    if (missing) {
        snprintf(load_error, sizeof load_error, "%s has no %s", name, missing);
        return 0;
    }

    /* The library says what it is, not its file name. */
    int major = 0, found = 0;
    const char* version = api.Py_GetVersion();
    if (sscanf(version, "%d.%d", &major, &found) != 2 || major != 3 || found != minor) {
        snprintf(load_error, sizeof load_error, "%s is Python %d.%d, not 3.%d",
                 name, major, found, minor);
        return 0;
    }
    /* A free-threaded build lays objects out differently and has no global
     * lock; the check of a known object's type catches any other layout. */
    if (strstr(version, "free-threading") ||
        ((void**)api.true_object)[1] != api.bool_type) {
        snprintf(load_error, sizeof load_error,
                 "%s lays its objects out in a way NAAb does not read", name);
        return 0;
    }
    naab_py = api;
    naab_py_minor = found;
    return 1;
}

/* Open one candidate. A path is tried only when the file is there, so that
 * load_error keeps the reason the last real candidate was refused. */
static int try_library(const char* name, int minor) {
    if (strchr(name, '/') && access(name, R_OK) != 0) return 0;
    void* lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        if (strchr(name, '/'))
            snprintf(load_error, sizeof load_error, "%s", dlerror());
        return 0;
    }
    if (!accept_library(lib, name, minor)) {
        dlclose(lib);
        return 0;
    }
    snprintf(library, sizeof library, "%s", name);
    Dl_info where;
    char real[PATH_MAX];
    if (dladdr(naab_py.none_object, &where) && where.dli_fname &&
        realpath(where.dli_fname, real))
        snprintf(library, sizeof library, "%s", real);
    return 1;
}

#if defined(__x86_64__) && defined(__linux__)
#define NAAB_PY_MULTIARCH "x86_64-linux-gnu"
#elif defined(__aarch64__) && defined(__linux__)
#define NAAB_PY_MULTIARCH "aarch64-linux-gnu"
#endif

static int s_app_mode = 0;
static int s_disallow_bytecode = 0;

void naabPythonSetAppMode(int enabled) {
    s_app_mode = enabled ? 1 : 0;
}

void naabPythonSetDisallowBytecode(int enabled) {
    s_disallow_bytecode = enabled ? 1 : 0;
}

/* Python 3.`minor`'s library: beside its program (in the directory `bin`,
 * skipped in bundled-app mode to prevent PATH ../lib/ injection, F-NEW-02),
 * then where the system's loader looks. A Mac's loader has no such place, so an
 * app looks where Homebrew and python.org's installer put it, wherever PATH
 * leads (A401). A folder run does not: it has looked beside the program, and one
 * of those would have other packages. */
static int load_version(const char* bin, int minor) {
    static const char* const kBeside[] = {
#ifdef __APPLE__
        "%s/../Python",   /* .../Python.framework/Versions/3.Y/bin/python3.Y */
        "%s/../lib/libpython3.%d.dylib",
#else
#ifdef NAAB_PY_MULTIARCH
        "%s/../lib/" NAAB_PY_MULTIARCH "/libpython3.%d.so.1.0",
#endif
        "%s/../lib/libpython3.%d.so.1.0",
        "%s/../lib64/libpython3.%d.so.1.0",
#endif
    };
    static const char* const kSystem[] = {
#ifdef __APPLE__
        "/opt/homebrew/opt/python@3.%d/Frameworks/Python.framework/Versions/3.%d/Python",
        "/Library/Frameworks/Python.framework/Versions/3.%d/Python",
#else
        "libpython3.%d.so.1.0",
        "libpython3.%d.so",   /* Termux */
#endif
        NULL
    };
    char name[PATH_MAX + 64];
    if (!s_app_mode) {
        for (size_t i = 0; i < sizeof kBeside / sizeof kBeside[0]; i++) {
            snprintf(name, sizeof name, kBeside[i], bin, minor);
            if (try_library(name, minor)) return 1;
        }
#ifdef __APPLE__
        return 0;
#endif
    }
    for (size_t i = 0; kSystem[i]; i++) {
        snprintf(name, sizeof name, kSystem[i], minor, minor);   /* the second only where asked for */
        if (try_library(name, minor)) return 1;
    }
    return 0;
}

static void load(void) {
    char python3[PATH_MAX];
    const int found = find_python3(python3);
    if (found <= 0) {
        snprintf(load_error, sizeof load_error, "%s",
                 found ? "python3 is in a relative PATH entry" : "no python3 on PATH");
        return;
    }
    const int minor = minor_version(python3);
    if (minor < 0) {
        snprintf(load_error, sizeof load_error, "%s does not name its version", python3);
        return;
    }
    if (minor < NAAB_PY_OLDEST) {
        snprintf(load_error, sizeof load_error, "%s is older than 3.%d", python3, NAAB_PY_OLDEST);
        return;
    }
    char bin[PATH_MAX];
    snprintf(bin, sizeof bin, "%s", python3);
    *strrchr(bin, '/') = '\0';
    loaded = load_version(bin, minor);
    if (loaded)
        load_error[0] = '\0';  /* what the libraries tried before it said */
    else if (!load_error[0])
        snprintf(load_error, sizeof load_error,
                 "no shared library for Python 3.%d (%s)", minor, python3);
}

/* load() alone writes `loaded` and `load_error`, inside pthread_once: any
 * thread may ask here at any time (a program's async functions do, since
 * Python starts at its first block), so nothing is written after it. */
int naabPythonLoad(void) {
    pthread_once(&load_once, load);
    return loaded;
}

const char* naabPythonLibrary(void) {
    return library;
}

const char* naabPythonLoadError(void) {
    return load_error;
}

int naabPythonStart(void) {
    if (naab_py.Py_IsInitialized && naab_py.Py_IsInitialized()) {
        return 0;
    }
    /* Python's extension modules are not linked to libpython: they find it
     * among the process's global symbols. */
    dlopen(library, RTLD_NOW | RTLD_GLOBAL);

    /* Opaque max-aligned buffers so this binary depends on zero CPython
     * version-specific PyPreConfig / PyConfig struct field offsets (3.10+). */
    union { max_align_t align; unsigned char bytes[1024]; } precfg;
    union { max_align_t align; unsigned char bytes[4096]; } cfg;
    memset(&precfg, 0, sizeof precfg);
    memset(&cfg, 0, sizeof cfg);

    if (s_app_mode) {
        naab_py.PyPreConfig_InitIsolatedConfig(precfg.bytes);
        NaabPyStatus pst = naab_py.Py_PreInitialize(precfg.bytes);
        if (naab_py.PyStatus_Exception(pst)) {
            snprintf(load_error, sizeof load_error, "Python pre-init failed: %s",
                     pst.err_msg ? pst.err_msg : "unknown error");
            return -1;
        }
        naab_py.PyConfig_InitPythonConfig(cfg.bytes);
        char* av[4] = { (char*)"python3", (char*)"-I", (char*)"-S", (char*)"-B" };
        NaabPyStatus st = naab_py.PyConfig_SetBytesArgv(cfg.bytes, 4, av);
        if (!naab_py.PyStatus_Exception(st)) {
            st = naab_py.Py_InitializeFromConfig(cfg.bytes);
        }
        naab_py.PyConfig_Clear(cfg.bytes);
        if (naab_py.PyStatus_Exception(st)) {
            snprintf(load_error, sizeof load_error, "Python isolated init failed: %s",
                     st.err_msg ? st.err_msg : "unknown error");
            return -1;
        }
        return 0;
    }

    /* Normal CLI run: preserve A257 PYTHONPATH support, suppress __pycache__
     * writes (-B) when filesystem writes are disallowed, and return error on
     * bad PYTHON* env instead of calling exit(1) (F-NEW-06). */
    naab_py.PyConfig_InitPythonConfig(cfg.bytes);
    NaabPyStatus st;
    if (s_disallow_bytecode) {
        char* av[2] = { (char*)"python3", (char*)"-B" };
        st = naab_py.PyConfig_SetBytesArgv(cfg.bytes, 2, av);
    } else {
        char* av[1] = { (char*)"python3" };
        st = naab_py.PyConfig_SetBytesArgv(cfg.bytes, 1, av);
    }
    if (!naab_py.PyStatus_Exception(st)) {
        st = naab_py.Py_InitializeFromConfig(cfg.bytes);
    }
    naab_py.PyConfig_Clear(cfg.bytes);
    if (naab_py.PyStatus_Exception(st)) {
        snprintf(load_error, sizeof load_error, "Python init failed: %s",
                 st.err_msg ? st.err_msg : "unknown error");
        return -1;
    }
    return 0;
}

#else /* _WIN32 */

void naabPythonSetAppMode(int enabled) { (void)enabled; }
void naabPythonSetDisallowBytecode(int enabled) { (void)enabled; }

int naabPythonLoad(void) {
    return 0;
}

const char* naabPythonLibrary(void) {
    return "";
}

const char* naabPythonLoadError(void) {
    return "NAAb has no embedded Python on Windows";
}

#endif
