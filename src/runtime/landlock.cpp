// Linux Landlock mechanics (Bundle 24 PR 3). See include/naab/landlock.h.
#include "naab/landlock.h"

#include <cstdlib>

#if defined(__linux__) && !defined(__ANDROID__)
#define NAAB_HAVE_LANDLOCK 1
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace naab {
namespace oscage {

#ifdef NAAB_HAVE_LANDLOCK
namespace {
// The syscall numbers are the same on every architecture (444-446).
constexpr long kCreateRuleset = 444;
constexpr long kAddRule = 445;
constexpr long kRestrictSelf = 446;
constexpr unsigned kCreateRulesetVersion = 1U << 0;
constexpr int kRulePathBeneath = 1;
constexpr int kRuleNetPort = 2;
constexpr int kCapSysAdmin = 21;
constexpr int kCapPerfmon = 38;

struct RulesetAttr {
    uint64_t handled_access_fs;
    uint64_t handled_access_net;
};
// Packed in the kernel ABI: u64 then s32, 12 bytes.
struct __attribute__((packed)) PathBeneathAttr {
    uint64_t allowed_access;
    int32_t parent_fd;
};
struct NetPortAttr {
    uint64_t allowed_access;
    uint64_t port;
};

std::string errnoText(const char* what, int e) {
    return std::string(what) + ": " + std::strerror(e);
}
}  // namespace
#endif

const Support& support() {
    static const Support s = [] {
        Support out;
#ifdef NAAB_HAVE_LANDLOCK
        errno = 0;
        const long r = ::syscall(kCreateRuleset, nullptr, 0, kCreateRulesetVersion);
        if (r >= 1) {
            out.abi = static_cast<int>(r);
            out.reason = "ABI " + std::to_string(r);
        } else if (errno == ENOSYS) {
            out.reason = "the kernel has no Landlock (ENOSYS)";
        } else if (errno == EOPNOTSUPP) {
            out.reason = "Landlock is not enabled at boot (EOPNOTSUPP)";
        } else if (errno == EPERM) {
            out.reason = "Landlock is refused by a seccomp filter (EPERM)";
        } else {
            out.reason = errnoText("Landlock answered", errno);
        }
#elif defined(__ANDROID__)
        out.reason = "not available on Android";
#elif defined(__linux__)
        out.reason = "not built for this Linux";
#else
        out.reason = "Landlock is Linux-only";
#endif
        return out;
    }();
    return s;
}

uint64_t handledFsRights(int abi) {
    uint64_t m = (1ULL << 13) - 1;  // ABI 1: EXECUTE .. MAKE_SYM
    if (abi >= 2) m |= fs::REFER;
    if (abi >= 3) m |= fs::TRUNCATE;
    return m;  // IOCTL_DEV is never handled
}

Ruleset::~Ruleset() {
#ifdef NAAB_HAVE_LANDLOCK
    if (fd_ >= 0) ::close(fd_);
#endif
}

Ruleset::Ruleset(Ruleset&& o) noexcept : fd_(o.fd_), handled_fs_(o.handled_fs_) { o.fd_ = -1; }

Ruleset& Ruleset::operator=(Ruleset&& o) noexcept {
    if (this != &o) {
#ifdef NAAB_HAVE_LANDLOCK
        if (fd_ >= 0) ::close(fd_);
#endif
        fd_ = o.fd_;
        handled_fs_ = o.handled_fs_;
        o.fd_ = -1;
    }
    return *this;
}

bool Ruleset::create(int abi, uint64_t handled_fs, uint64_t handled_net, std::string& error) {
#ifdef NAAB_HAVE_LANDLOCK
    if (abi < 1) {
        error = "no Landlock";
        return false;
    }
    RulesetAttr attr{handled_fs & handledFsRights(abi), abi >= 4 ? handled_net : 0};
    // A kernel before ABI 4 does not know the net field; give it the size it knows.
    const size_t size = attr.handled_access_net ? sizeof(attr) : sizeof(uint64_t);
    const long r = ::syscall(kCreateRuleset, &attr, size, 0);
    if (r < 0) {
        error = errnoText("landlock_create_ruleset", errno);
        return false;
    }
    fd_ = static_cast<int>(r);
    // The kernel's descriptor is close-on-exec already; make sure.
    ::fcntl(fd_, F_SETFD, FD_CLOEXEC);
    handled_fs_ = attr.handled_access_fs;
    return true;
#else
    (void)abi; (void)handled_fs; (void)handled_net;
    error = support().reason;
    return false;
#endif
}

bool Ruleset::addPath(const std::string& path, uint64_t rights, std::string& error) {
#ifdef NAAB_HAVE_LANDLOCK
    if (fd_ < 0) {
        error = "no ruleset";
        return false;
    }
    const int pfd = ::open(path.c_str(), O_PATH | O_CLOEXEC | O_NOFOLLOW);
    if (pfd < 0) {
        if (errno == ENOENT || errno == ENOTDIR || errno == EACCES) return true;
        error = errnoText(("open " + path).c_str(), errno);
        return false;
    }
    struct stat st {};
    if (::fstat(pfd, &st) != 0) {
        const int e = errno;
        ::close(pfd);
        error = errnoText(("stat " + path).c_str(), e);
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        ::close(pfd);
        return true;
    }
    uint64_t r = rights & handled_fs_;
    if (!S_ISDIR(st.st_mode)) r &= kFileRights;
    if (!r) {
        ::close(pfd);
        return true;
    }
    PathBeneathAttr attr{r, pfd};
    const long rc = ::syscall(kAddRule, fd_, kRulePathBeneath, &attr, 0);
    const int e = errno;
    ::close(pfd);
    if (rc < 0) {
        error = errnoText(("landlock_add_rule " + path).c_str(), e);
        return false;
    }
    return true;
#else
    (void)path; (void)rights;
    error = support().reason;
    return false;
#endif
}

bool Ruleset::addPort(uint64_t port, uint64_t rights, std::string& error) {
#ifdef NAAB_HAVE_LANDLOCK
    if (fd_ < 0) {
        error = "no ruleset";
        return false;
    }
    NetPortAttr attr{rights, port};
    if (::syscall(kAddRule, fd_, kRuleNetPort, &attr, 0) < 0) {
        error = errnoText(("landlock_add_rule port " + std::to_string(port)).c_str(), errno);
        return false;
    }
    return true;
#else
    (void)port; (void)rights;
    error = support().reason;
    return false;
#endif
}

int applyInChild(int ruleset_fd) {
#ifdef NAAB_HAVE_LANDLOCK
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return errno;
    // Drop the two capabilities that let a root child past Landlock's ptrace
    // scope. Without CAP_SETPCAP (any non-root child) this fails with EPERM,
    // and such a child holds neither capability; a kernel that does not know
    // CAP_PERFMON (before 5.8) answers EINVAL. Neither is a reason not to run.
    (void)::prctl(PR_CAPBSET_DROP, kCapSysAdmin, 0, 0, 0);
    (void)::prctl(PR_CAPBSET_DROP, kCapPerfmon, 0, 0, 0);
    if (::syscall(kRestrictSelf, ruleset_fd, 0) != 0) return errno;
    return 0;
#else
    (void)ruleset_fd;
    return 38;  // ENOSYS
#endif
}

int applyToThisThread(int ruleset_fd) {
#ifdef NAAB_HAVE_LANDLOCK
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return errno;
    if (::syscall(kRestrictSelf, ruleset_fd, 0) != 0) return errno;
    return 0;
#else
    (void)ruleset_fd;
    return 38;  // ENOSYS
#endif
}

void exitUnconfined(int err) {
#ifdef NAAB_HAVE_LANDLOCK
    static const char kMsg[] =
        "naab: this process could not be confined (Landlock), so it was not started; errno ";
    (void)!::write(2, kMsg, sizeof(kMsg) - 1);
    char digits[12];
    int n = 0;
    unsigned v = err < 0 ? 0U : static_cast<unsigned>(err);
    do {
        digits[n++] = static_cast<char>('0' + v % 10);
        v /= 10;
    } while (v && n < 11);
    char out[13];
    for (int i = 0; i < n; ++i) out[i] = digits[n - 1 - i];
    out[n] = '\n';
    (void)!::write(2, out, n + 1);
    ::_exit(126);
#else
    (void)err;
    std::_Exit(126);
#endif
}

void exitUnconfined(int err, int status_fd) {
#ifdef NAAB_HAVE_LANDLOCK
    if (status_fd >= 0) {
        // One write of an int to a pipe is atomic (below PIPE_BUF); a short
        // write is read by the parent as "no report", and the 126 still stands.
        (void)!::write(status_fd, &err, sizeof(err));
    }
#else
    (void)status_fd;
#endif
    exitUnconfined(err);
}

bool openStatusPipe(int fds[2]) {
#ifdef NAAB_HAVE_LANDLOCK
    if (::pipe2(fds, O_CLOEXEC) == 0) return true;
#endif
    fds[0] = fds[1] = -1;
    return false;
}

std::string restrictFailureReason(int err) {
#ifdef NAAB_HAVE_LANDLOCK
    if (err == E2BIG)
        return "this thread already holds the operating system's limit of 16 "
               "confinement layers";
#endif
    return "Landlock refused the restriction, errno " + std::to_string(err);
}

}  // namespace oscage
}  // namespace naab
