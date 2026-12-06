#pragma once
// Linux Landlock, the mechanism under OS confinement of the program's child
// processes (Bundle 24 PR 3, docs/plan-os-confinement.md). This header is the
// mechanics only: what the kernel supports, building a ruleset in the PARENT,
// and applying it in the CHILD between fork() and exec(). What the ruleset
// grants is decided by the governance engine (os_confinement.cpp), with the
// same decision function the standard library's path check uses.
//
// The constants are defined here, not taken from <linux/landlock.h>: a build
// machine's header can be older than the kernel it runs on (observed by the
// probe: a header without IOCTL_DEV on an ABI 7 kernel), and Android and
// non-Linux builds have none.

#include <cstdint>
#include <string>
#include <vector>

namespace naab {
namespace oscage {

// Filesystem access rights (include/uapi/linux/landlock.h).
namespace fs {
constexpr uint64_t EXECUTE     = 1ULL << 0;
constexpr uint64_t WRITE_FILE  = 1ULL << 1;
constexpr uint64_t READ_FILE   = 1ULL << 2;
constexpr uint64_t READ_DIR    = 1ULL << 3;
constexpr uint64_t REMOVE_DIR  = 1ULL << 4;
constexpr uint64_t REMOVE_FILE = 1ULL << 5;
constexpr uint64_t MAKE_CHAR   = 1ULL << 6;
constexpr uint64_t MAKE_DIR    = 1ULL << 7;
constexpr uint64_t MAKE_REG    = 1ULL << 8;
constexpr uint64_t MAKE_SOCK   = 1ULL << 9;
constexpr uint64_t MAKE_FIFO   = 1ULL << 10;
constexpr uint64_t MAKE_BLOCK  = 1ULL << 11;
constexpr uint64_t MAKE_SYM    = 1ULL << 12;
constexpr uint64_t REFER       = 1ULL << 13;  // ABI 2
constexpr uint64_t TRUNCATE    = 1ULL << 14;  // ABI 3
constexpr uint64_t IOCTL_DEV   = 1ULL << 15;  // ABI 5 (never handled: NAAb's policy says nothing about ioctls)
}  // namespace fs
namespace net {
constexpr uint64_t BIND_TCP    = 1ULL << 0;   // ABI 4
constexpr uint64_t CONNECT_TCP = 1ULL << 1;   // ABI 4
}  // namespace net

// The three classes of right the policy decides separately (os_confinement.cpp):
// reading a file or running it, listing a directory, and everything that
// changes the filesystem. A class is granted or refused as a whole, so the
// rights inside one never disagree.
constexpr uint64_t kReadClass  = fs::READ_FILE | fs::EXECUTE;
constexpr uint64_t kListClass  = fs::READ_DIR;
constexpr uint64_t kWriteClass = fs::WRITE_FILE | fs::REMOVE_DIR | fs::REMOVE_FILE |
                                 fs::MAKE_CHAR | fs::MAKE_DIR | fs::MAKE_REG | fs::MAKE_SOCK |
                                 fs::MAKE_FIFO | fs::MAKE_BLOCK | fs::MAKE_SYM | fs::REFER |
                                 fs::TRUNCATE;
// The rights a rule on something that is not a directory may carry; the kernel
// refuses a rule naming any other right on a file (EINVAL, probe L13).
constexpr uint64_t kFileRights = fs::EXECUTE | fs::WRITE_FILE | fs::READ_FILE | fs::TRUNCATE;

// What this kernel offers, read once per process. abi 0 = no Landlock, and
// `reason` says why: not Linux, no syscalls (ENOSYS), not enabled at boot
// (EOPNOTSUPP), or refused by a seccomp filter (EPERM).
struct Support {
    int abi = 0;
    std::string reason;
};
const Support& support();

// Every filesystem right the policy handles at `abi`: all the ABI knows, less
// IOCTL_DEV. REFER (ABI 2) is handled because a ruleset that does not handle
// it refuses every cross-directory rename and link anyway; handling it lets
// the rule grant it where writes are allowed.
uint64_t handledFsRights(int abi);

// A ruleset under construction, built in the PARENT (it opens files and
// allocates). Its descriptor is close-on-exec; the child applies it with
// applyInChild() and exec closes it.
class Ruleset {
public:
    Ruleset() = default;
    ~Ruleset();
    Ruleset(const Ruleset&) = delete;
    Ruleset& operator=(const Ruleset&) = delete;
    Ruleset(Ruleset&& o) noexcept;
    Ruleset& operator=(Ruleset&& o) noexcept;

    // false with `error` set when the kernel refuses.
    bool create(int abi, uint64_t handled_fs, uint64_t handled_net, std::string& error);
    // Grant `rights` beneath `path` (or on it, for a file). The path is opened
    // with O_PATH|O_NOFOLLOW: a symbolic link is skipped (true, nothing added),
    // because access through it lands on its target, whose own place in the
    // tree decides. Rights a file cannot carry are dropped. A path that does
    // not exist is skipped (true). false with `error` only when the kernel
    // refuses a rule it should take.
    bool addPath(const std::string& path, uint64_t rights, std::string& error);
    bool addPort(uint64_t port, uint64_t rights, std::string& error);
    int fd() const { return fd_; }
    uint64_t handledFs() const { return handled_fs_; }

private:
    int fd_ = -1;
    uint64_t handled_fs_ = 0;
};

// CHILD side, between fork() and exec(): async-signal-safe (prctl and raw
// syscalls only). Sets no_new_privs, drops CAP_SYS_ADMIN and CAP_PERFMON from
// the bounding set (measured: either one lets a confined ROOT child open its
// parent's /proc/<pid>/environ past Landlock's ptrace scope; plan-os-confinement
// M2e), then restricts the process with `ruleset_fd`. Returns 0, or the errno
// of the step that failed. A child that cannot be confined must not exec.
int applyInChild(int ruleset_fd);

// THREAD side (Bundle 24 PR 4): restrict the CALLING thread, and every thread
// it starts afterwards, with `ruleset_fd` -- the confined Python thread of
// decision 17. Sets no_new_privs on this thread first (a thread attribute, as
// the domain is). Unlike applyInChild it drops nothing from the bounding set:
// nothing is exec'd here, so the bounding set would change nothing. Returns 0
// or the errno of the step that failed; E2BIG means the thread already holds
// Landlock's 16 layers (decision 20).
int applyToThisThread(int ruleset_fd);

// Write "naab: <what> (errno N)" to fd 2 and _exit(126), async-signal-safe.
[[noreturn]] void exitUnconfined(int err);
// The same, after writing `err` (an int) to `status_fd`, a close-on-exec pipe
// the parent reads (decision 25): a child that could not be confined is told
// apart from one that exits 126 on its own, and the parent refuses it through
// enforce(). A negative fd writes nothing.
[[noreturn]] void exitUnconfined(int err, int status_fd);
// A close-on-exec pipe for that report (Linux only; elsewhere false, both -1).
bool openStatusPipe(int fds[2]);
// Why a restriction failed, in words, for the refusal (E2BIG: the 16-layer
// limit). The Python thread's refusal and the child's share it.
std::string restrictFailureReason(int err);

}  // namespace oscage
}  // namespace naab
