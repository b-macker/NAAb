// Process groups for the child processes a program starts (Bundle 24 PR 5,
// A251/A252, decisions 5 and 28-30 in docs/plan-os-confinement.md).
//
// A child gets a process group of its own, so that a block's time limit, a
// persistent executor's stop and a signal to naab-lang kill everything the
// child started -- not only the child. A one-pid kill left a command the child
// had started running on and finishing its work after the limit had refused
// the block (A251, observed).
//
// Three exceptions keep a child in naab-lang's own group:
//   - an MCP or REST worker (decision 29): the server SIGKILLs the worker's
//     group on cancel, on its deadline and after every exit, and a child in a
//     group of its own would escape that;
//   - naab-lang is the terminal's foreground group (Review 5): a child in a
//     background group that reads the terminal is stopped (SIGTTIN, observed),
//     and the terminal's Ctrl-C reaches naab-lang's group anyway;
//   - the registry is full (kRegistrySlots children running at once).
// In each, a time limit stops the direct child only, as before.
//
// Registered groups are killed by naab-lang's SIGINT, SIGTERM and SIGHUP
// handlers (`naab-lang run` only; decision 28 takes SIGINT from CPython). A
// group leaves the registry before its child is reaped, without being killed
// (decision 30): a background job the child left keeps running (A252's
// normal-exit case, open), and a reused group number is never signalled.
//
// POSIX only; on Windows the startup and handler functions are no-ops and
// the spawn helpers are not declared.
#pragma once

#ifndef _WIN32
#include <signal.h>
#include <sys/types.h>
#endif

namespace naab {
namespace childgroups {

constexpr int kRegistrySlots = 256;

// Before anything initializes Python (main(), and the two places that start
// it, for the REPL and libnaab): what SIGINT, SIGTERM and SIGHUP were when the
// process started -- an inherited SIG_IGN (a background job, nohup) is left
// alone, and the coverage build's handler is chained to -- and SIGPIPE and
// SIGXFSZ, which CPython's Py_Initialize() sets to SIG_IGN. Idempotent.
void recordStartupDispositions();

// Ignores SIGPIPE and SIGXFSZ, as CPython does when it starts. Python used to
// start with naab-lang, so every run had this: a write to a closed pipe was an
// error the program could end from, with its records written. Python now starts
// at the first <<python>> block, and without this `naab-lang p.naab | head`
// ended by signal. After recordStartupDispositions(), which is what
// Spawn::inChild() gives a child back.
void ignorePipeAndSizeSignals();

#ifndef _WIN32
// A277 (Bundle 24 PR 6). In a CHILD, between fork() and exec(): async-signal-
// safe. Puts SIGPIPE and SIGXFSZ back to the default for each that was not
// ignored when the process started; an ignored signal survives exec, so every
// child inherited CPython's SIG_IGN (`yes | head -1` in a block printed
// "Broken pipe" instead of `yes` dying of SIGPIPE). Python's own `subprocess`
// restores both the same way. Does nothing in a process that recorded
// nothing. Every fork child calls it: Spawn::inChild() for the program's
// children, and the hook, guidance-source, server-worker and package-manager
// children directly.
void restoreStartupSignals();
#endif

// `naab-lang run`: install the handlers. SIGINT replaces CPython's handler
// (decision 28); each signal is skipped when it was ignored at startup.
void installRunHandlers();
bool runHandlersInstalled();

// Decision 29: this process is a server's worker; children stay in its group.
void setWorkerMode(bool on);
bool workerMode();

#ifndef _WIN32
// One spawn, parent side. Decides before fork() whether the child gets its
// own group and reserves a registry slot for it; while handlers are installed
// it also blocks SIGINT/SIGTERM/SIGHUP on this thread across the fork, so a
// handler never runs in the child between fork() and exec().
class Spawn {
public:
    Spawn();
    ~Spawn();
    Spawn(const Spawn&) = delete;
    Spawn& operator=(const Spawn&) = delete;

    bool ownGroup() const { return slot_ >= 0; }
    // CHILD, right after fork(): async-signal-safe. Its own group when
    // decided; the three signals back to their defaults; the mask restored.
    void inChild() const;
    // PARENT, after a successful fork(): the group (also set here, whichever
    // runs first wins), the slot filled, the mask restored.
    void inParent(pid_t pid);

private:
    int slot_ = -1;
    bool blocked_ = false;
    sigset_t old_mask_;
};

// Is the child still running? 0 running, 1 it had exited and is now reaped
// (into *status), -1 not our child. A child that has exited leaves the
// registry BEFORE it is reaped (decision 30).
int pollChild(pid_t pid, int* status);
// Kill a running child -- its whole group when it has one -- and reap it.
void killAndReap(pid_t pid, bool own_group, int* status);
// Send `sig` to the child (its group when it has one), without reaping.
void signalChild(pid_t pid, bool own_group, int sig);
// Reap an exited child after leaving the registry (blocking).
void reap(pid_t pid, int* status);

#endif  // !_WIN32

// For tests and the dashboard: groups registered now.
int registeredCount();

}  // namespace childgroups
}  // namespace naab
