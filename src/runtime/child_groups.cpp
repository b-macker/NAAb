// Process groups for the program's child processes. See include/naab/child_groups.h.
#include "naab/child_groups.h"

#include <atomic>

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace naab {
namespace childgroups {

namespace {
std::atomic<bool> g_worker{false};
std::atomic<bool> g_installed{false};
}  // namespace

void setWorkerMode(bool on) { g_worker.store(on, std::memory_order_release); }
bool workerMode() { return g_worker.load(std::memory_order_acquire); }
bool runHandlersInstalled() { return g_installed.load(std::memory_order_acquire); }

#ifdef _WIN32

void recordStartupDispositions() {}
void ignorePipeAndSizeSignals() {}
void installRunHandlers() {}
int registeredCount() { return 0; }

#else

namespace {

// A slot holds 0 (free), -1 (reserved before a fork) or a group id. The
// handler reads them with plain atomic loads, which are async-signal-safe
// because they are lock-free (checked below).
std::atomic<pid_t> g_slots[kRegistrySlots];
static_assert(std::atomic<pid_t>::is_always_lock_free,
              "the signal handler reads the registry: it must be lock-free");

constexpr int kSignals[] = {SIGINT, SIGTERM, SIGHUP};
struct sigaction g_startup[3];     // what each was when naab-lang started
// A277: what CPython ignores at startup, and whether each was already ignored.
constexpr int kRestored[] = {SIGPIPE, SIGXFSZ};
bool g_restore_ignored[2] = {false, false};
bool g_recorded = false;
bool g_ours[3] = {false, false, false};

int indexOf(int sig) {
    for (int i = 0; i < 3; ++i)
        if (kSignals[i] == sig) return i;
    return -1;
}

extern "C" void naabOnRunSignal(int sig) {
    const int saved_errno = errno;
    for (auto& s : g_slots) {
        const pid_t pg = s.load(std::memory_order_relaxed);
        if (pg > 0) ::kill(-pg, SIGKILL);
    }
    // Die of the signal: the disposition naab-lang started with -- the
    // default, or the coverage build's handler, which writes its counters and
    // then dies of it too. Never CPython's (decision 28): it only sets a flag.
    const int i = indexOf(sig);
    if (i >= 0) ::sigaction(sig, &g_startup[i], nullptr);
    errno = saved_errno;
    ::raise(sig);   // blocked until this handler returns, then delivered
}

int reserveSlot() {
    for (int i = 0; i < kRegistrySlots; ++i) {
        pid_t expected = 0;
        if (g_slots[i].compare_exchange_strong(expected, -1, std::memory_order_acq_rel))
            return i;
    }
    return -1;
}

void deregister(pid_t pg) {
    if (pg <= 0) return;
    for (auto& s : g_slots) {
        pid_t expected = pg;
        if (s.compare_exchange_strong(expected, 0, std::memory_order_acq_rel)) return;
    }
}

// Review 5: is naab-lang the foreground group of its controlling terminal?
// /dev/tty opens only when there is one, whichever of stdin/out/err is
// redirected; a child opening /dev/tty from a background group is stopped.
bool terminalForeground() {
    const int fd = ::open("/dev/tty", O_RDONLY | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) return false;
    const pid_t fg = ::tcgetpgrp(fd);
    ::close(fd);
    return fg > 0 && fg == ::getpgrp();
}

}  // namespace

void recordStartupDispositions() {
    if (g_recorded) return;
    for (int i = 0; i < 3; ++i) ::sigaction(kSignals[i], nullptr, &g_startup[i]);
    for (int i = 0; i < 2; ++i) {
        struct sigaction cur {};
        ::sigaction(kRestored[i], nullptr, &cur);
        g_restore_ignored[i] = !(cur.sa_flags & SA_SIGINFO) && cur.sa_handler == SIG_IGN;
    }
    g_recorded = true;
}

void restoreStartupSignals() {
    if (!g_recorded) return;
    for (int i = 0; i < 2; ++i) {
        if (g_restore_ignored[i]) continue;   // ignored when we started: stays so
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        ::sigaction(kRestored[i], &dfl, nullptr);
    }
}

void ignorePipeAndSizeSignals() {
    if (!g_recorded) return;   // children would inherit a disposition nobody restores
    struct sigaction ign {};
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    for (int sig : kRestored) ::sigaction(sig, &ign, nullptr);
}

void installRunHandlers() {
    if (!g_recorded) return;   // nothing recorded: no safe disposition to die by
    if (runHandlersInstalled()) return;
    for (int i = 0; i < 3; ++i) {
        const bool ignored = !(g_startup[i].sa_flags & SA_SIGINFO) &&
                             g_startup[i].sa_handler == SIG_IGN;
        if (ignored) continue;   // a background job's SIGINT, nohup's SIGHUP
        struct sigaction sa {};
        sa.sa_handler = naabOnRunSignal;
        sigemptyset(&sa.sa_mask);
        for (int s : kSignals) sigaddset(&sa.sa_mask, s);
        sa.sa_flags = 0;
        if (::sigaction(kSignals[i], &sa, nullptr) == 0) g_ours[i] = true;
    }
    g_installed.store(true, std::memory_order_release);
}

int registeredCount() {
    int n = 0;
    for (auto& s : g_slots)
        if (s.load(std::memory_order_relaxed) > 0) ++n;
    return n;
}

Spawn::Spawn() {
    sigemptyset(&old_mask_);
    if (!workerMode() && !terminalForeground()) slot_ = reserveSlot();
    if (runHandlersInstalled()) {
        sigset_t block;
        sigemptyset(&block);
        for (int s : kSignals) sigaddset(&block, s);
        blocked_ = ::pthread_sigmask(SIG_BLOCK, &block, &old_mask_) == 0;
    }
}

Spawn::~Spawn() {
    // A reservation never filled (fork failed, or an exception before it).
    if (slot_ >= 0) {
        pid_t expected = -1;
        g_slots[slot_].compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
    }
    if (blocked_) ::pthread_sigmask(SIG_SETMASK, &old_mask_, nullptr);
}

void Spawn::inChild() const {
    if (slot_ >= 0) ::setpgid(0, 0);
    restoreStartupSignals();   // A277
    if (blocked_) {
        for (int i = 0; i < 3; ++i) {
            if (!g_ours[i]) continue;
            struct sigaction dfl {};
            dfl.sa_handler = SIG_DFL;
            sigemptyset(&dfl.sa_mask);
            ::sigaction(kSignals[i], &dfl, nullptr);
        }
        ::sigprocmask(SIG_SETMASK, &old_mask_, nullptr);
    }
}

void Spawn::inParent(pid_t pid) {
    if (slot_ >= 0) {
        ::setpgid(pid, pid);   // also in the child: whichever runs first wins
        g_slots[slot_].store(pid, std::memory_order_release);
        slot_ = -1;            // filled: the destructor leaves it
    }
    if (blocked_) {
        ::pthread_sigmask(SIG_SETMASK, &old_mask_, nullptr);
        blocked_ = false;
    }
}

int pollChild(pid_t pid, int* status) {
    siginfo_t info{};
    info.si_pid = 0;
    // WNOWAIT: look without reaping, so the group leaves the registry while
    // its number still belongs to it (decision 30).
    if (::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
        if (errno == EINTR) return 0;
        deregister(pid);
        return -1;
    }
    if (info.si_pid == 0) return 0;
    reap(pid, status);
    return 1;
}

void reap(pid_t pid, int* status) {
    deregister(pid);
    int st = 0;
    while (::waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (status) *status = st;
}

void signalChild(pid_t pid, bool own_group, int sig) {
    if (pid <= 0) return;
    ::kill(own_group ? -pid : pid, sig);
}

void killAndReap(pid_t pid, bool own_group, int* status) {
    if (pid <= 0) return;
    signalChild(pid, own_group, SIGKILL);
    reap(pid, status);
}

#endif  // !_WIN32

}  // namespace childgroups
}  // namespace naab
