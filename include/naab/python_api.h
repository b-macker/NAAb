#pragma once
/**
 * The part of Python's C API that NAAb uses, loaded at run time (A364).
 *
 * naab-lang used to link libpython, so a binary built on one machine started
 * only where the same libpythonX.Y.so was installed, whether or not the
 * program had a Python block. This header stands in for <Python.h>: it
 * declares the types NAAb needs, a table of function pointers, and the API's
 * own names as macros over that table, so the code that uses them reads as
 * CPython code does. python_api.c finds the machine's Python and fills the
 * table; nothing here needs Python at build time.
 *
 * One binary serves every Python from 3.10 on, so nothing that depends on a
 * version's struct layout may be used here: reference counts go through
 * Py_IncRef/Py_DecRef, sizes and items through functions. The one layout fact
 * used is where an object keeps its type, and naabPythonLoad() checks it on
 * a known object before it accepts a library.
 *
 * A new API function: one line in NAAB_PY_FUNCTIONS and one #define below. It
 * must exist, with the same signature, in every supported version.
 *
 * Never include <Python.h> in the same file.
 */

#ifdef Py_PYTHON_H
#error "naab/python_api.h replaces Python.h: include one or the other"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* --- the loader ----------------------------------------------------------- */

/* Find and load the machine's Python. The first call does the work, from the
 * environment naab-lang started with; every later call returns its answer.
 * 1: <<python>> blocks run inside this process. 0: they run through python3,
 * and naabPythonLoadError() says why. Always 0 on Windows, where NAAb has no
 * embedded Python. Loading does not start the interpreter. */
int naabPythonLoad(void);

/* The library that was loaded, "" when none was. */
const char* naabPythonLibrary(void);

/* Why no library was loaded, "" when one was. */
const char* naabPythonLoadError(void);

/* Configure bundled-app isolation (WS1 / F-NEW-02 / F-NEW-03): when enabled,
 * naabPythonLoad() skips PATH-relative ../lib/ lookups and naabPythonStart()
 * initializes CPython with isolated PreConfig + (-I -S -B). */
void naabPythonSetAppMode(int enabled);

/* Suppress __pycache__ writes (-B) when filesystem writes are disallowed. */
void naabPythonSetDisallowBytecode(int enabled);

#ifdef __cplusplus
}
#endif

/* Everything below needs an embedded Python, which Windows builds lack. */
#ifndef _WIN32

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --- types and constants, as CPython defines them ----------------------- */

typedef struct _object PyObject;
typedef struct _typeobject PyTypeObject;
typedef struct _ts PyThreadState;
typedef struct _is PyInterpreterState;
typedef ssize_t Py_ssize_t;
typedef enum { PyGILState_LOCKED, PyGILState_UNLOCKED } PyGILState_STATE;
typedef void* PyThread_type_lock;
typedef int (*Py_AuditHookFunction)(const char*, PyObject*, void*);
typedef struct {
    int cf_flags;
    int cf_feature_version;
} PyCompilerFlags;
typedef struct {
    enum {
        _NaabPyStatus_OK = 0,
        _NaabPyStatus_ERROR = 1,
        _NaabPyStatus_EXIT = 2
    } _type;
    const char* func;
    const char* err_msg;
    int exitcode;
} NaabPyStatus;

#define Py_file_input 257
#define Py_eval_input 258
#define PyCF_ONLY_AST 0x0400
/* The version whose syntax a parse to a tree accepts: the loaded Python's. */
#define _PyCompilerFlags_INIT { 0, naab_py_minor }
#define WAIT_LOCK 1

/* --- the functions ------------------------------------------------------- */

#define NAAB_PY_FUNCTIONS(X)                                                   \
    X(void, Py_IncRef, (PyObject*))                                            \
    X(void, Py_DecRef, (PyObject*))                                            \
    X(void, Py_Initialize, (void))                                             \
    X(void, PyPreConfig_InitIsolatedConfig, (void*))                           \
    X(NaabPyStatus, Py_PreInitialize, (const void*))                           \
    X(void, PyConfig_InitPythonConfig, (void*))                                \
    X(void, PyConfig_Clear, (void*))                                           \
    X(NaabPyStatus, PyConfig_SetBytesArgv, (void*, Py_ssize_t, char* const*))  \
    X(NaabPyStatus, Py_InitializeFromConfig, (const void*))                    \
    X(int, PyStatus_Exception, (NaabPyStatus))                                 \
    X(int, Py_IsInitialized, (void))                                           \
    X(const char*, Py_GetVersion, (void))                                      \
    X(int, Py_AddPendingCall, (int (*)(void*), void*))                         \
    X(PyObject*, Py_CompileStringExFlags,                                      \
      (const char*, const char*, int, PyCompilerFlags*, int))                  \
    X(int, PySys_AddAuditHook, (Py_AuditHookFunction, void*))                  \
    X(PyObject*, PySys_GetObject, (const char*))                               \
    X(int, PySys_SetObject, (const char*, PyObject*))                          \
    X(PyObject*, PyRun_StringFlags,                                            \
      (const char*, int, PyObject*, PyObject*, PyCompilerFlags*))              \
    X(int, PyRun_SimpleStringFlags, (const char*, PyCompilerFlags*))           \
    X(PyObject*, PyImport_AddModule, (const char*))                            \
    X(PyObject*, PyImport_ImportModule, (const char*))                         \
    X(PyObject*, PyModule_GetDict, (PyObject*))                                \
    X(PyObject*, PyObject_CallMethod,                                          \
      (PyObject*, const char*, const char*, ...))                              \
    X(PyObject*, PyObject_GetAttrString, (PyObject*, const char*))             \
    X(PyObject*, PyObject_Str, (PyObject*))                                    \
    X(unsigned long, PyType_GetFlags, (PyTypeObject*))                         \
    X(int, PyType_IsSubtype, (PyTypeObject*, PyTypeObject*))                   \
    X(void, PyErr_Clear, (void))                                               \
    X(void, PyErr_Fetch, (PyObject**, PyObject**, PyObject**))                 \
    X(void, PyErr_NormalizeException, (PyObject**, PyObject**, PyObject**))    \
    X(PyObject*, PyErr_Occurred, (void))                                       \
    X(void, PyErr_SetString, (PyObject*, const char*))                         \
    X(PyObject*, PyErr_Format, (PyObject*, const char*, ...))                  \
    X(PyObject*, PyErr_NewException, (const char*, PyObject*, PyObject*))      \
    X(PyThreadState*, PyEval_SaveThread, (void))                               \
    X(void, PyEval_RestoreThread, (PyThreadState*))                            \
    X(PyGILState_STATE, PyGILState_Ensure, (void))                             \
    X(void, PyGILState_Release, (PyGILState_STATE))                            \
    X(PyInterpreterState*, PyInterpreterState_Main, (void))                    \
    X(PyThreadState*, PyThreadState_New, (PyInterpreterState*))                \
    X(void, PyThreadState_Clear, (PyThreadState*))                             \
    X(void, PyThreadState_DeleteCurrent, (void))                               \
    X(int, PyThreadState_SetAsyncExc, (unsigned long, PyObject*))              \
    X(PyThread_type_lock, PyThread_allocate_lock, (void))                      \
    X(int, PyThread_acquire_lock, (PyThread_type_lock, int))                   \
    X(void, PyThread_release_lock, (PyThread_type_lock))                       \
    X(unsigned long, PyThread_get_thread_ident, (void))                        \
    X(PyObject*, PyLong_FromLong, (long))                                      \
    X(PyObject*, PyLong_FromLongLong, (long long))                             \
    X(long, PyLong_AsLong, (PyObject*))                                        \
    X(long long, PyLong_AsLongLong, (PyObject*))                               \
    X(double, PyLong_AsDouble, (PyObject*))                                    \
    X(PyObject*, PyFloat_FromDouble, (double))                                 \
    X(double, PyFloat_AsDouble, (PyObject*))                                   \
    X(PyObject*, PyUnicode_FromString, (const char*))                          \
    X(PyObject*, PyUnicode_AsUTF8String, (PyObject*))                          \
    X(const char*, PyUnicode_AsUTF8, (PyObject*))                              \
    X(const char*, PyUnicode_AsUTF8AndSize, (PyObject*, Py_ssize_t*))          \
    X(PyObject*, PyUnicode_EncodeFSDefault, (PyObject*))                       \
    X(PyObject*, PyUnicode_DecodeFSDefaultAndSize, (const char*, Py_ssize_t))  \
    X(int, PyUnicode_CompareWithASCIIString, (PyObject*, const char*))         \
    X(PyObject*, PyBytes_FromString, (const char*))                            \
    X(PyObject*, PyBytes_FromFormat, (const char*, ...))                       \
    X(char*, PyBytes_AsString, (PyObject*))                                    \
    X(Py_ssize_t, PyBytes_Size, (PyObject*))                                   \
    X(char*, PyByteArray_AsString, (PyObject*))                                \
    X(Py_ssize_t, PyByteArray_Size, (PyObject*))                               \
    X(PyObject*, PyList_New, (Py_ssize_t))                                     \
    X(Py_ssize_t, PyList_Size, (PyObject*))                                    \
    X(PyObject*, PyList_GetItem, (PyObject*, Py_ssize_t))                      \
    X(int, PyList_SetItem, (PyObject*, Py_ssize_t, PyObject*))                 \
    X(PyObject*, PyTuple_New, (Py_ssize_t))                                    \
    X(Py_ssize_t, PyTuple_Size, (PyObject*))                                   \
    X(PyObject*, PyTuple_GetItem, (PyObject*, Py_ssize_t))                     \
    X(int, PyTuple_SetItem, (PyObject*, Py_ssize_t, PyObject*))                \
    X(PyObject*, PyDict_New, (void))                                           \
    X(int, PyDict_Next, (PyObject*, Py_ssize_t*, PyObject**, PyObject**))      \
    X(PyObject*, PyDict_GetItemString, (PyObject*, const char*))               \
    X(int, PyDict_SetItem, (PyObject*, PyObject*, PyObject*))                  \
    X(int, PyDict_SetItemString, (PyObject*, const char*, PyObject*))          \
    X(int, PyDict_DelItemString, (PyObject*, const char*))

/* Objects the library exports as data: X(field, exported name). */
#define NAAB_PY_OBJECTS(X)              \
    X(none_object, _Py_NoneStruct)      \
    X(true_object, _Py_TrueStruct)      \
    X(false_object, _Py_FalseStruct)    \
    X(bool_type, PyBool_Type)           \
    X(float_type, PyFloat_Type)         \
    X(bytearray_type, PyByteArray_Type)

/* Exceptions: exported as pointer variables, read when used. */
#define NAAB_PY_EXCEPTIONS(X)       \
    X(PyExc_BaseException)          \
    X(PyExc_PermissionError)        \
    X(PyExc_TimeoutError)           \
    X(PyExc_ValueError)

typedef struct {
#define NAAB_PY_FIELD(ret, name, args) ret (*name) args;
    NAAB_PY_FUNCTIONS(NAAB_PY_FIELD)
#undef NAAB_PY_FIELD
#define NAAB_PY_FIELD(field, symbol) void* field;
    NAAB_PY_OBJECTS(NAAB_PY_FIELD)
#undef NAAB_PY_FIELD
#define NAAB_PY_FIELD(name) PyObject** name;
    NAAB_PY_EXCEPTIONS(NAAB_PY_FIELD)
#undef NAAB_PY_FIELD
} NaabPythonApi;

extern NaabPythonApi naab_py;

/* The loaded Python's minor version: 13 for 3.13. */
extern int naab_py_minor;

/* Initialize CPython (isolated -I -S -B in app mode; -B when writes disallowed)
 * after making the library's symbols visible to extension modules.
 * Returns 0 on success, -1 on failure (with naabPythonLoadError() set). */
int naabPythonStart(void);

/* --- CPython's names, over the table -------------------------------------- */
/* The loader fills the table and must not see it through these names. */
#ifndef NAAB_PYTHON_API_TABLE_ONLY

static inline PyTypeObject* naab_py_type(PyObject* o) {
    return ((PyTypeObject**)(void*)o)[1];   /* checked by naabPythonLoad() */
}
static inline int naab_py_has_flag(PyObject* o, int bit) {
    return (int)((naab_py.PyType_GetFlags(naab_py_type(o)) >> bit) & 1UL);
}
static inline int naab_py_is(PyObject* o, void* type) {
    return naab_py_type(o) == (PyTypeObject*)type ||
           naab_py.PyType_IsSubtype(naab_py_type(o), (PyTypeObject*)type);
}
static inline int naab_py_running(void) {
    return naab_py.Py_IsInitialized ? naab_py.Py_IsInitialized() : 0;
}

#define Py_TYPE(o) naab_py_type((PyObject*)(o))
#define PyLong_Check(o) naab_py_has_flag((o), 24)
#define PyList_Check(o) naab_py_has_flag((o), 25)
#define PyTuple_Check(o) naab_py_has_flag((o), 26)
#define PyBytes_Check(o) naab_py_has_flag((o), 27)
#define PyUnicode_Check(o) naab_py_has_flag((o), 28)
#define PyDict_Check(o) naab_py_has_flag((o), 29)
#define PyBool_Check(o) (naab_py_type(o) == (PyTypeObject*)naab_py.bool_type)
#define PyFloat_Check(o) naab_py_is((o), naab_py.float_type)
#define PyByteArray_Check(o) naab_py_is((o), naab_py.bytearray_type)

#define Py_None ((PyObject*)naab_py.none_object)
#define Py_True ((PyObject*)naab_py.true_object)
#define Py_False ((PyObject*)naab_py.false_object)

/* The function forms accept NULL, so the X forms are the same call. */
#define Py_INCREF(o) naab_py.Py_IncRef((PyObject*)(o))
#define Py_XINCREF(o) naab_py.Py_IncRef((PyObject*)(o))
#define Py_DECREF(o) naab_py.Py_DecRef((PyObject*)(o))
#define Py_XDECREF(o) naab_py.Py_DecRef((PyObject*)(o))
#define Py_CLEAR(o)                              \
    do {                                         \
        PyObject* naab_tmp = (PyObject*)(o);     \
        (o) = NULL;                              \
        naab_py.Py_DecRef(naab_tmp);             \
    } while (0)
#define NAAB_PY_RETURN(o) do { Py_INCREF(o); return (o); } while (0)
#define Py_RETURN_NONE NAAB_PY_RETURN(Py_None)
#define Py_RETURN_TRUE NAAB_PY_RETURN(Py_True)
#define Py_RETURN_FALSE NAAB_PY_RETURN(Py_False)

#define Py_BEGIN_ALLOW_THREADS { PyThreadState* naab_save = PyEval_SaveThread();
#define Py_END_ALLOW_THREADS PyEval_RestoreThread(naab_save); }

#define PyBytes_AS_STRING(o) naab_py.PyBytes_AsString(o)
#define PyBytes_GET_SIZE(o) naab_py.PyBytes_Size(o)
#define PyByteArray_AS_STRING(o) naab_py.PyByteArray_AsString(o)
#define PyByteArray_GET_SIZE(o) naab_py.PyByteArray_Size(o)
#define PyList_GET_SIZE(o) PyList_Size(o)
#define PyList_GET_ITEM(o, i) PyList_GetItem((o), (i))
#define PyList_SET_ITEM(o, i, v) ((void)PyList_SetItem((o), (i), (v)))
#define PyRun_String(s, m, g, l) naab_py.PyRun_StringFlags((s), (m), (g), (l), NULL)
#define PyRun_SimpleString(s) naab_py.PyRun_SimpleStringFlags((s), NULL)

#define PyExc_BaseException (*naab_py.PyExc_BaseException)
#define PyExc_PermissionError (*naab_py.PyExc_PermissionError)
#define PyExc_TimeoutError (*naab_py.PyExc_TimeoutError)
#define PyExc_ValueError (*naab_py.PyExc_ValueError)

/* 0, not a crash, when no library was loaded. */
#define Py_IsInitialized naab_py_running

#define Py_GetVersion naab_py.Py_GetVersion
#define Py_AddPendingCall naab_py.Py_AddPendingCall
#define Py_CompileStringExFlags naab_py.Py_CompileStringExFlags
#define PySys_AddAuditHook naab_py.PySys_AddAuditHook
#define PySys_GetObject naab_py.PySys_GetObject
#define PySys_SetObject naab_py.PySys_SetObject
#define PyImport_AddModule naab_py.PyImport_AddModule
#define PyImport_ImportModule naab_py.PyImport_ImportModule
#define PyModule_GetDict naab_py.PyModule_GetDict
#define PyObject_CallMethod naab_py.PyObject_CallMethod
#define PyObject_GetAttrString naab_py.PyObject_GetAttrString
#define PyObject_Str naab_py.PyObject_Str
#define PyErr_Clear naab_py.PyErr_Clear
#define PyErr_Fetch naab_py.PyErr_Fetch
#define PyErr_NormalizeException naab_py.PyErr_NormalizeException
#define PyErr_Occurred naab_py.PyErr_Occurred
#define PyErr_SetString naab_py.PyErr_SetString
#define PyErr_Format naab_py.PyErr_Format
#define PyErr_NewException naab_py.PyErr_NewException
#define PyEval_SaveThread naab_py.PyEval_SaveThread
#define PyEval_RestoreThread naab_py.PyEval_RestoreThread
#define PyGILState_Ensure naab_py.PyGILState_Ensure
#define PyGILState_Release naab_py.PyGILState_Release
#define PyInterpreterState_Main naab_py.PyInterpreterState_Main
#define PyThreadState_New naab_py.PyThreadState_New
#define PyThreadState_Clear naab_py.PyThreadState_Clear
#define PyThreadState_DeleteCurrent naab_py.PyThreadState_DeleteCurrent
#define PyThreadState_SetAsyncExc naab_py.PyThreadState_SetAsyncExc
#define PyThread_allocate_lock naab_py.PyThread_allocate_lock
#define PyThread_acquire_lock naab_py.PyThread_acquire_lock
#define PyThread_release_lock naab_py.PyThread_release_lock
#define PyThread_get_thread_ident naab_py.PyThread_get_thread_ident
#define PyLong_FromLong naab_py.PyLong_FromLong
#define PyLong_FromLongLong naab_py.PyLong_FromLongLong
#define PyLong_AsLong naab_py.PyLong_AsLong
#define PyLong_AsLongLong naab_py.PyLong_AsLongLong
#define PyLong_AsDouble naab_py.PyLong_AsDouble
#define PyFloat_FromDouble naab_py.PyFloat_FromDouble
#define PyFloat_AsDouble naab_py.PyFloat_AsDouble
#define PyUnicode_FromString naab_py.PyUnicode_FromString
#define PyUnicode_AsUTF8String naab_py.PyUnicode_AsUTF8String
#define PyUnicode_AsUTF8 naab_py.PyUnicode_AsUTF8
#define PyUnicode_AsUTF8AndSize naab_py.PyUnicode_AsUTF8AndSize
#define PyUnicode_EncodeFSDefault naab_py.PyUnicode_EncodeFSDefault
#define PyUnicode_DecodeFSDefaultAndSize naab_py.PyUnicode_DecodeFSDefaultAndSize
#define PyUnicode_CompareWithASCIIString naab_py.PyUnicode_CompareWithASCIIString
#define PyBytes_FromString naab_py.PyBytes_FromString
#define PyBytes_FromFormat naab_py.PyBytes_FromFormat
#define PyList_New naab_py.PyList_New
#define PyList_Size naab_py.PyList_Size
#define PyList_GetItem naab_py.PyList_GetItem
#define PyList_SetItem naab_py.PyList_SetItem
#define PyTuple_New naab_py.PyTuple_New
#define PyTuple_Size naab_py.PyTuple_Size
#define PyTuple_GetItem naab_py.PyTuple_GetItem
#define PyTuple_SetItem naab_py.PyTuple_SetItem
#define PyDict_New naab_py.PyDict_New
#define PyDict_Next naab_py.PyDict_Next
#define PyDict_GetItemString naab_py.PyDict_GetItemString
#define PyDict_SetItem naab_py.PyDict_SetItem
#define PyDict_SetItemString naab_py.PyDict_SetItemString
#define PyDict_DelItemString naab_py.PyDict_DelItemString

#endif /* NAAB_PYTHON_API_TABLE_ONLY */

#ifdef __cplusplus
}
#endif

#endif /* !_WIN32 */
