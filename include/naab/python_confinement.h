#ifndef NAAB_PYTHON_CONFINEMENT_H
#define NAAB_PYTHON_CONFINEMENT_H

// OS confinement of embedded Python (Bundle 24 PR 4; docs/plan-os-confinement.md,
// decisions 17-22).
//
// Under mode: enforce, on a kernel with Landlock, a <<python>> block no longer
// runs on the thread that asked for it. Each calling thread has ONE partner
// thread (decision 17) that restricted itself with the Landlock ruleset a child
// the program starts would get -- the same file rules (decision 19), nothing
// under /proc (decision 21), and no execute right unless the sandbox lets the
// program start processes -- and the block runs there, with its caller's
// engine, sandbox, function stack, tool role, check location and timeout key.
// A thread the block starts inherits the domain. A domain cannot be widened or
// dropped, so a caller whose ruleset changes (a reload, another function
// scope, another role) gets a NEW partner and the old one is joined (decision
// 22): each partner holds one layer, and Landlock's 16-layer limit is only a
// backstop, at which the block is refused (decision 20).
//
// Where confinement does not apply (audit, off, or a process that never made
// an engine current) the block runs on the calling thread, as before. A
// calling thread with no engine of its own takes the run's (A281), as the
// audit hook does for a thread a block starts (A85). Where it applies and Landlock is missing,
// "auto" runs it on the calling thread (the audit hook alone; CONTRA-013 says
// so at load) and "required" refuses it.
//
// The hook stays in force on the confined thread: it is what refuses
// /proc/<id>/mem and environ where Landlock is absent (A269), what asks the
// filesystem gate (decision 23), and what refuses native code a program
// chooses (decision 18) once any Python thread is confined.

#include <functional>

namespace naab {
namespace pyconf {

// Run one block's whole Python execution: here, or on this thread's confined
// partner. `work` must not capture state that only this thread may touch.
// Exceptions `work` throws reach the caller unchanged. Throws
// std::runtime_error when the block must be confined and cannot be.
void runEmbeddedPython(const std::function<void()>& work);

// True on a confined partner thread (and only there).
bool onConfinedPythonThread();

// True once any Python thread in this process has been confined. Sticky: the
// interpreter is shared, so what one confined thread may not load, no thread
// may (decision 18).
bool confinedPythonActive();

// Diagnostics for the suite: partner threads started in this process.
unsigned long partnersStarted();

}  // namespace pyconf
}  // namespace naab

#endif  // NAAB_PYTHON_CONFINEMENT_H
