// Atomic, non-blocking, root-confined regular-file & directory I/O (WS3).
// See include/naab/safe_fs.h.

#include "naab/safe_fs.h"
#include "naab/governance.h"
#include "naab/platform.h"
#include "naab/project_files.h"
#include "naab/resource_limits.h"
#include "naab/sandbox.h"
#include "naab/terminal_sanitize.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>

#ifndef _WIN32
#  include <dirent.h>
#  include <fcntl.h>
#  include <poll.h>
#  include <sys/stat.h>
#  include <unistd.h>
#  ifdef __linux__
#    include <sys/syscall.h>
#    if defined(SYS_openat2) && __has_include(<linux/openat2.h>)
#      include <linux/openat2.h>
#      define NAAB_HAVE_OPENAT2 1
#    endif
#  endif
#else
#  include <windows.h>
#endif

namespace fs = std::filesystem;

namespace naab {
namespace security {
namespace safe_fs {

namespace {

#ifndef _WIN32

struct ScopedFd {
    int fd = -1;
    explicit ScopedFd(int f = -1) : fd(f) {}
    ~ScopedFd() { if (fd >= 0) ::close(fd); }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& o) noexcept : fd(o.fd) { o.fd = -1; }
    ScopedFd& operator=(ScopedFd&& o) noexcept {
        if (this != &o) {
            if (fd >= 0) ::close(fd);
            fd = o.fd;
            o.fd = -1;
        }
        return *this;
    }
    int release() { int r = fd; fd = -1; return r; }
};

std::string canonicalOrWeak(const std::string& p) {
    std::string r = naab::platform::realpath(p);
    if (!r.empty()) return r;
    std::error_code ec;
    fs::path fp(p);
    if (fp.is_relative()) {
        auto abs = fs::absolute(fp, ec);
        if (!ec) fp = abs;
        ec.clear();
    }
    auto wc = fs::weakly_canonical(fp, ec);
    if (!ec) return wc.string();
    return fp.lexically_normal().string();
}

// Compute a canonical root directory and relative path inside it WITHOUT calling
// realpath() on the target path itself (so intermediate symlinks are left for
// the kernel's openat2(RESOLVE_BENEATH) to validate atomically).
bool matchAllowedRoot(const std::string& path,
                      const std::vector<std::string>& allowed_roots,
                      std::string& out_root,
                      std::string& out_rel) {
    if (path.empty() || allowed_roots.empty()) return false;

    std::error_code ec;
    fs::path raw(path);
    fs::path target_lex;
    fs::path target_cwd_real;
    if (raw.is_absolute()) {
        target_lex = raw.lexically_normal();
        target_cwd_real = target_lex;
    } else {
        fs::path cwd = fs::current_path(ec);
        if (ec) return false;
        target_lex = (cwd / raw).lexically_normal();
        std::string cwd_real = naab::platform::realpath(cwd.string());
        target_cwd_real = cwd_real.empty()
            ? target_lex
            : (fs::path(cwd_real) / raw).lexically_normal();
    }

    auto tryBase = [&](const fs::path& candidate_target, const fs::path& base_dir,
                       const std::string& real_root) -> bool {
        if (base_dir.empty()) return false;
        fs::path rel = candidate_target.lexically_relative(base_dir);
        if (rel.empty()) return false;
        if (rel.is_absolute()) return false;
        auto it = rel.begin();
        if (it != rel.end() && *it == "..") return false;
        out_root = real_root;
        out_rel = rel.generic_string();
        if (out_rel.empty()) out_rel = ".";
        return true;
    };

    // "OPEN/a.txt" and "Open./a.txt" below the allowed folder "Open", on a disk where
    // they are one folder (most Macs, a USB stick). What is opened is looked up from
    // that folder either way.
    auto tryOtherName = [&](const fs::path& target, const fs::path& base, const std::string& real_root) -> bool {
        std::error_code err;
        fs::path front, rest;
        auto at = target.begin();
        for (const auto& part : base) {
            if (at == target.end()) return false;
            front /= *at;
            if (*at != part && fs::is_symlink(fs::symlink_status(front, err))) return false;
            ++at;
        }
        for (; at != target.end(); ++at) rest /= *at;
        if (!fs::equivalent(front, real_root, err) || err) return false;
        out_root = real_root;
        out_rel = rest.empty() ? "." : rest.generic_string();
        return true;
    };

    for (const auto& root : allowed_roots) {
        if (root.empty()) continue;
        const std::string root_real = canonicalOrWeak(root);
        if (tryBase(target_cwd_real, fs::path(root_real), root_real)) return true;
        if (tryBase(target_lex, fs::path(root_real), root_real)) return true;
        fs::path root_lex = fs::path(root).is_absolute()
            ? fs::path(root).lexically_normal()
            : (fs::current_path(ec) / root).lexically_normal();
        if (!ec && tryBase(target_lex, root_lex, root_real)) return true;
        if (tryOtherName(target_cwd_real, root_real, root_real) || tryOtherName(target_lex, root_real, root_real) ||
            tryOtherName(target_lex, root_lex, root_real)) return true;
    }
    return false;
}

// Fallback confined open for kernels without openat2 (Linux < 5.6 / macOS / BSD).
int openConfinedFallback(int root_fd,
                         const std::string& rel_in,
                         int final_flags,
                         bool allow_internal_symlinks,
                         int max_hops,
                         int& out_errno) {
    std::string rel = rel_in;
    for (int hop = 0; hop <= max_hops; ++hop) {
        if (rel.empty() || rel == ".") {
            int fd = ::openat(root_fd, ".", final_flags);
            out_errno = (fd < 0) ? errno : 0;
            return fd;
        }
        std::vector<std::string> parts;
        for (const auto& comp : fs::path(rel)) {
            std::string s = comp.string();
            if (s.empty() || s == ".") continue;
            if (s == "..") {
                if (parts.empty()) { out_errno = EXDEV; return -1; }
                parts.pop_back();
            } else {
                parts.push_back(std::move(s));
            }
        }
        if (parts.empty()) {
            int fd = ::openat(root_fd, ".", final_flags);
            out_errno = (fd < 0) ? errno : 0;
            return fd;
        }

        int cur_fd = root_fd;
        ScopedFd owned_dir;
        bool restarted = false;
        for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
            int next = ::openat(cur_fd, parts[i].c_str(),
                                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (next < 0) {
                if ((errno == ELOOP || errno == ENOTDIR) && allow_internal_symlinks) {
                    char linkbuf[PATH_MAX];
                    ssize_t n = ::readlinkat(cur_fd, parts[i].c_str(), linkbuf, sizeof(linkbuf) - 1);
                    if (n > 0) {
                        linkbuf[n] = '\0';
                        if (linkbuf[0] == '/') { out_errno = EXDEV; return -1; }
                        fs::path rebuilt;
                        for (std::size_t j = 0; j < i; ++j) rebuilt /= parts[j];
                        rebuilt /= std::string(linkbuf, static_cast<std::size_t>(n));
                        for (std::size_t j = i + 1; j < parts.size(); ++j) rebuilt /= parts[j];
                        rel = rebuilt.lexically_normal().generic_string();
                        restarted = true;
                        break;
                    }
                    out_errno = EXDEV;
                    return -1;
                }
                out_errno = errno;
                return -1;
            }
            owned_dir = ScopedFd(next);
            cur_fd = owned_dir.fd;
        }
        if (restarted) continue;

        const std::string& leaf = parts.back();
        int fd = ::openat(cur_fd, leaf.c_str(), final_flags | O_NOFOLLOW);
        if (fd >= 0) {
            out_errno = 0;
            return fd;
        }
        if (errno == ELOOP && allow_internal_symlinks) {
            char linkbuf[PATH_MAX];
            ssize_t n = ::readlinkat(cur_fd, leaf.c_str(), linkbuf, sizeof(linkbuf) - 1);
            if (n > 0) {
                linkbuf[n] = '\0';
                if (linkbuf[0] == '/') { out_errno = EXDEV; return -1; }
                fs::path rebuilt;
                for (std::size_t j = 0; j + 1 < parts.size(); ++j) rebuilt /= parts[j];
                rebuilt /= std::string(linkbuf, static_cast<std::size_t>(n));
                rel = rebuilt.lexically_normal().generic_string();
                continue;
            }
            out_errno = EXDEV;
            return -1;
        }
        out_errno = errno;
        return -1;
    }
    out_errno = ELOOP;
    return -1;
}

int openConfined(const std::string& root_dir,
                 const std::string& rel_path,
                 int flags,
                 bool allow_internal_symlinks,
                 int& out_errno) {
    ScopedFd root_fd(::open(root_dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (root_fd.fd < 0) {
        out_errno = errno;
        return -1;
    }

#ifdef NAAB_HAVE_OPENAT2
    struct open_how how {};
    how.flags = static_cast<uint64_t>(flags);
    how.mode = 0;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_MAGICLINKS;
    if (!allow_internal_symlinks) {
        how.resolve |= RESOLVE_NO_SYMLINKS;
    }
    long fd = ::syscall(SYS_openat2, root_fd.fd, rel_path.c_str(), &how, sizeof(how));
    if (fd >= 0) {
        out_errno = 0;
        return static_cast<int>(fd);
    }
    if (errno != ENOSYS && errno != EPERM) {
        out_errno = errno;
        return -1;
    }
    // ENOSYS / seccomp EPERM on openat2: fall back to dirfd component walk.
#endif
    return openConfinedFallback(root_fd.fd, rel_path, flags, allow_internal_symlinks, 8, out_errno);
}

// The path of the file behind `fd`. The kernel's own answer where /proc gives
// one; else `asked_for`, resolved now and accepted only when it names the same
// file. "" when neither says: the name led somewhere else by then.
std::string openedPath(int fd, const struct stat& st, const std::string& asked_for) {
#ifdef __linux__
    char proc_path[64];
    std::snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
    char resolved[PATH_MAX];
    const ssize_t n = ::readlink(proc_path, resolved, sizeof(resolved) - 1);
    if (n > 0 && resolved[0] == '/') {
        std::string p(resolved, static_cast<std::size_t>(n));
        static const std::string kGone = " (deleted)";   // removed since the open
        if (st.st_nlink == 0 && p.size() > kGone.size() &&
            p.compare(p.size() - kGone.size(), kGone.size(), kGone) == 0) {
            p.resize(p.size() - kGone.size());
        }
        return p;
    }
#endif
    (void)fd;
    const std::string p = naab::platform::realpath(asked_for);
    struct stat now {};
    if (p.empty() || ::stat(p.c_str(), &now) != 0) return "";
    return (now.st_dev == st.st_dev && now.st_ino == st.st_ino) ? p : "";
}

// The names of the program's own open files: `cmd | naab-lang p.naab` and
// `naab-lang p.naab <(cmd)` hand it text through one. Such a file may be a pipe
// or a terminal. A pipe with a name in a folder is still refused (A386).
bool isOwnOpenFile(const std::string& path) {
    return path == "/dev/stdin" || path.rfind("/dev/fd/", 0) == 0 || path.rfind("/proc/self/fd/", 0) == 0;
}

// A file with no name in any folder: there is no path for a rule to judge.
bool hasNoPath(int fd, const struct stat& st) {
    if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) return false;
#ifdef __linux__
    char proc_path[64], text[64];
    std::snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
    const ssize_t n = ::readlink(proc_path, text, sizeof(text));
    return n > 0 && text[0] != '/';
#else
    (void)fd;
    return S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode);
#endif
}

// Is the file (or directory) that was opened one the rules allow?
bool openedIsAllowed(int fd, const struct stat& st, const std::string& path,
                     const ReadOptions& opts, std::string& opened, std::string& error) {
    if (!opts.post_open_path_check || hasNoPath(fd, st)) return true;
    opened = openedPath(fd, st, path);
    if (opened.empty()) {
        error = "the name changed while it was being opened: " + path;
        return false;
    }
    error = opts.post_open_path_check(opened);
    return error.empty();
}

// Opens `path` as `opts` say and checks what was opened: a regular file, one
// name if hard links are rejected, a path the rules allow. On failure `res`
// says why and the descriptor is closed.
ScopedFd openRegular(const std::string& path, const ReadOptions& opts, struct stat& st, ReadResult& res);

// Hands the file's bytes to `sink` in pieces, asking the time limit between
// them. A sink that returns false stops the read; `res` is then its to fill.
template <typename Sink>
void streamFd(int fd, const std::string& path, ReadResult& res, Sink&& sink) {
    char buf[65536];
    for (;;) {
        if (naab::security::ResourceLimiter::isTimeoutTriggered()) {
            res.status = ReadStatus::Timeout;
            res.error = "Execution timeout while reading file: " + path;
            return;
        }
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            if (!sink(buf, static_cast<std::size_t>(n))) return;
        } else if (n == 0) {
            res.status = ReadStatus::Ok;
            return;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // Only a pipe or a terminal the person handed over gets here. Wait
            // for its text, and ask the time limit while waiting.
            struct pollfd p {fd, POLLIN, 0};
            ::poll(&p, 1, 100);
        } else {
            res.status = ReadStatus::IoError;
            res.error = "Failed to read file: " + path + " (" + std::strerror(errno) + ")";
            return;
        }
    }
}

ReadStatus errnoToStatus(int err, bool confined, bool allow_internal_symlinks) {
    if (err == ENOENT) return ReadStatus::NotFound;
    if (err == EACCES || err == EPERM) return ReadStatus::PermissionDenied;
    if (err == EXDEV) return ReadStatus::SymlinkEscape;
    if (err == ELOOP) {
        return (confined && allow_internal_symlinks)
            ? ReadStatus::SymlinkEscape
            : ReadStatus::SymlinkForbidden;
    }
    if (err == EISDIR) return ReadStatus::NotRegularFile;
    return ReadStatus::IoError;
}

ScopedFd openRegular(const std::string& path, const ReadOptions& opts, struct stat& st, ReadResult& res) {
    const bool confined = !opts.allowed_roots.empty();
    ScopedFd fd;
    int open_err = 0;

    if (confined) {
        std::string root_dir, rel_path;
        if (!matchAllowedRoot(path, opts.allowed_roots, root_dir, rel_path)) {
            res.status = ReadStatus::SymlinkEscape;
            res.error = "Security: path is outside allowed directories: " + path;
            return ScopedFd();
        }
        if (rel_path == ".") {
            // The rule names this very file, so it is looked up in the folder that holds
            // it (A403).
            const fs::path name = fs::path(path).lexically_normal();
            const std::string folder = naab::platform::realpath(name.has_parent_path() ? name.parent_path().string() : ".");
            if (!folder.empty() && name.has_filename()) {
                root_dir = folder;
                rel_path = name.filename().string();
            }
        }
        int flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
        if (!opts.allow_internal_symlinks) flags |= O_NOFOLLOW;
        fd = ScopedFd(openConfined(root_dir, rel_path, flags, opts.allow_internal_symlinks, open_err));
    } else {
        int flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
        if (opts.no_follow_unconfined) flags |= O_NOFOLLOW;
        const int raw = ::open(path.c_str(), flags);
        open_err = (raw < 0) ? errno : 0;
        fd = ScopedFd(raw);
    }

    if (fd.fd < 0) {
        res.status = errnoToStatus(open_err, confined, opts.allow_internal_symlinks);
        if (res.status == ReadStatus::SymlinkForbidden) {
            res.error = "Security: denied — path is a symlink: " + path;
        } else if (res.status == ReadStatus::SymlinkEscape) {
            res.error = "Security: symlink or path escape outside allowed directories: " + path;
        } else if (res.status == ReadStatus::PermissionDenied) {
            res.error = "Permission denied opening file: " + path;
        } else if (res.status == ReadStatus::NotFound) {
            res.error = "Failed to open file (not found): " + path;
        } else {
            res.error = "Failed to open file: " + path + " (" + std::strerror(open_err) + ")";
        }
        return ScopedFd();
    }

    if (::fstat(fd.fd, &st) != 0) {
        res.status = ReadStatus::IoError;
        res.error = "Failed to stat file: " + path + " (" + std::strerror(errno) + ")";
        return ScopedFd();
    }
    if (!S_ISREG(st.st_mode) && (S_ISDIR(st.st_mode) || !isOwnOpenFile(path))) {
        res.status = ReadStatus::NotRegularFile;
        res.error = "Refused to read non-regular file (FIFO, device, socket, or directory): " + path;
        return ScopedFd();
    }
    std::string denial;
    if (!openedIsAllowed(fd.fd, st, path, opts, res.opened_path, denial)) {
        res.status = ReadStatus::PolicyDenied;
        res.error = denial;
        return ScopedFd();
    }
    if (opts.reject_hardlinks && st.st_nlink > 1) {
        res.status = ReadStatus::HardLinkRejected;
        res.error = "the file has more than one name (a hard link): " + path;
        return ScopedFd();
    }
    return fd;
}

#else

// Windows opens by name, so the rules judge where the name leads right before.
// "" when that cannot be told. A link to a file that is not there is such a name:
// it has no name of its own to judge, and writing through it makes the file.
std::string leadsTo(const std::string& path) {
    std::error_code ec;
    if (fs::is_symlink(fs::symlink_status(path, ec)) && !fs::exists(path, ec)) return "";
    try { return naab::platform::realName(path); } catch (const std::exception&) { return ""; }
}

// Windows: the checks a path allows before the open.
bool checkRegular(const std::string& path, const ReadOptions& opts, ReadResult& res) {
    std::error_code ec;
    if (opts.refuse_links && fs::is_symlink(fs::symlink_status(path, ec))) {
        res.status = ReadStatus::SymlinkForbidden;
        res.error = "Security: denied — path is a symlink: " + path;
        return false;
    }
    const auto st = fs::status(path, ec);
    if (ec || !fs::exists(st)) {
        res.status = ReadStatus::NotFound;
        res.error = "Failed to open file: " + path;
        return false;
    }
    if (!fs::is_regular_file(st)) {
        res.status = ReadStatus::NotRegularFile;
        res.error = "Refused to read non-regular file: " + path;
        return false;
    }
    if (opts.reject_hardlinks && fs::hard_link_count(path, ec) > 1 && !ec) {
        res.status = ReadStatus::HardLinkRejected;
        res.error = "the file has more than one name (a hard link): " + path;
        return false;
    }
    if (opts.post_open_path_check) {
        res.opened_path = leadsTo(path);
        res.error = res.opened_path.empty() ? "it cannot be told where this name leads"
                                            : opts.post_open_path_check(res.opened_path);
        if (!res.error.empty()) {
            res.status = ReadStatus::PolicyDenied;
            return false;
        }
    }
    return true;
}

#endif // !_WIN32

ReadResult tooLarge(const std::string& path, std::size_t max_bytes) {
    ReadResult res;
    res.status = ReadStatus::TooLarge;
    res.error = "File exceeds maximum allowed read size (" + std::to_string(max_bytes) + " bytes): " + path;
    return res;
}

} // namespace

ReadResult readRegularFile(const std::string& path, const ReadOptions& opts) {
    ReadResult res;
    if (path.empty()) {
        res.status = ReadStatus::NotFound;
        res.error = "Empty file path";
        return res;
    }

#ifndef _WIN32
    struct stat st {};
    ScopedFd fd = openRegular(path, opts, st, res);
    if (fd.fd < 0) return res;
    const std::size_t size = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0;
    if (opts.max_bytes > 0 && !opts.truncate_at_max && size > opts.max_bytes) {
        return tooLarge(path, opts.max_bytes);
    }
    std::string out;
    out.reserve(std::min(opts.max_bytes > 0 ? std::min(size, opts.max_bytes) : size,
                         std::size_t{4ULL * 1024 * 1024}));
    bool over = false;
    streamFd(fd.fd, path, res, [&](const char* data, std::size_t n) {
        if (opts.max_bytes > 0 && out.size() + n > opts.max_bytes) {
            if (opts.truncate_at_max) {
                out.append(data, opts.max_bytes - out.size());
                res.status = ReadStatus::Ok;
            } else {
                over = true;
            }
            return false;
        }
        out.append(data, n);
        return true;
    });
    if (over) return tooLarge(path, opts.max_bytes);
    if (res.ok()) res.content = std::move(out);
    return res;
#else
    if (!checkRegular(path, opts, res)) return res;
    std::ifstream file(path, opts.text_mode ? std::ios::in : (std::ios::in | std::ios::binary));
    if (!file.is_open()) {
        res.status = ReadStatus::IoError;
        res.error = "Failed to open file: " + path;
        return res;
    }
    std::string out;
    char buf[65536];
    while (file.read(buf, sizeof(buf)) || file.gcount() > 0) {
        const std::size_t chunk = static_cast<std::size_t>(file.gcount());
        if (opts.max_bytes > 0 && out.size() + chunk > opts.max_bytes) {
            if (!opts.truncate_at_max) return tooLarge(path, opts.max_bytes);
            out.append(buf, opts.max_bytes - out.size());
            break;
        }
        out.append(buf, chunk);
    }
    res.status = ReadStatus::Ok;
    res.content = std::move(out);
    return res;
#endif
}

namespace {

naab::governance::GovernanceEngine* enforcingEngine() {
    auto* gov = naab::governance::GovernanceEngine::getCurrent();
    return gov && gov->isActive() &&
                   gov->getMode() == naab::governance::GovernanceMode::ENFORCE
               ? gov : nullptr;
}

// capabilities.filesystem.allow_symlinks, under enforce. A function that
// refuses links by itself does so whatever this says.
bool linksAllowed() {
    auto* gov = enforcingEngine();
    return !gov || gov->getRules().capabilities.filesystem.allow_symlinks;
}

// The run's rules and sandbox about the path that was opened.
std::string openedPathDenial(const std::string& opened, bool write) {
    if (auto* gov = enforcingEngine()) {
        std::string why = gov->pathPolicyDenial(opened, write, /*program_access=*/true);
        if (!why.empty()) return why;
    }
    auto* sb = naab::security::ScopedSandbox::getCurrent();
    if (sb && !(write ? sb->canWrite(opened) : sb->canRead(opened))) return "outside what the sandbox allows";
    return "";
}

// The rules refused the file that was opened. checkPathAccess() records it and,
// at HARD, throws; this throws where it returned.
[[noreturn]] void refuseOpened(const std::string& op_name, const std::string& path,
                               const std::string& opened, const std::string& why, bool write = false) {
    if (auto* gov = enforcingEngine(); gov && !opened.empty()) {
        // With "file.copy" the gate would take it for the file copied from.
        (void)gov->checkPathAccess(opened, write ? "write" : "read",
                                   write && op_name == "file.copy" ? std::string() : op_name);
    }
    throw std::runtime_error(
        "Security: " + op_name + "() denied — path escapes allowed directories\n\n"
        "  Path: " + naab::sanitizeTerminalText(path, /*escape_newlines=*/true) +
        "\n  Reason: " + naab::sanitizeTerminalText(why, /*escape_newlines=*/true) + "\n");
}

// Asks the rules about a write that lands on `opened`; "" is a name that
// changed while it was being opened.
void judgeWrite(const std::string& op_name, const std::string& path, const std::string& opened) {
    if (!enforcingEngine() && !naab::security::ScopedSandbox::getCurrent()) return;
    const std::string why = opened.empty() ? "it changed while it was being opened, or leads to nothing"
                                           : openedPathDenial(opened, /*write=*/true);
    if (!why.empty()) refuseOpened(op_name, path, opened, why, /*write=*/true);
}

#ifndef _WIN32

#ifdef O_PATH
constexpr int kFolderFlags = O_DIRECTORY | O_CLOEXEC | O_PATH;   // one that may be written to but not listed
#else
constexpr int kFolderFlags = O_DIRECTORY | O_CLOEXEC | O_RDONLY;
#endif

ScopedFd openFolder(const std::string& folder, struct stat& st) {
    ScopedFd fd(::open(folder.c_str(), kFolderFlags));
    if (fd.fd >= 0 && ::fstat(fd.fd, &st) != 0) return ScopedFd();
    return fd;
}

// Opens `path` for writing and asks the rules about the file that was opened,
// before a byte of it changes; it is not emptied here. A file that is not there
// is created in a folder that was opened and judged first, so nothing is made
// where nothing may be. Returns -1 with errno when it cannot be opened.
ScopedFd openToWrite(const std::string& path, const std::string& op_name, int extra_flags,
                     bool follow, mode_t mode, struct stat& st) {
    const int flags = O_WRONLY | O_CLOEXEC | extra_flags;
    std::string name = path;
    for (int hop = 0; hop < 16; ++hop) {
        ScopedFd fd(::open(name.c_str(), flags | (follow ? 0 : O_NOFOLLOW)));
        if (fd.fd >= 0) {
            if (::fstat(fd.fd, &st) != 0) return ScopedFd();
            if (!hasNoPath(fd.fd, st)) judgeWrite(op_name, path, openedPath(fd.fd, st, name));
            return fd;
        }
        if (errno != ENOENT) return ScopedFd();

        const fs::path p(name);
        const std::string leaf = p.filename().string();
        const std::string folder = p.has_parent_path() ? p.parent_path().string() : std::string(".");
        if (leaf.empty() || leaf == "." || leaf == "..") { errno = ENOENT; return ScopedFd(); }
        struct stat fst {};
        ScopedFd dir = openFolder(folder, fst);
        if (dir.fd < 0) return ScopedFd();
        const std::string where = openedPath(dir.fd, fst, folder);
        judgeWrite(op_name, path, where.empty() ? where : (fs::path(where) / leaf).string());
        ScopedFd made(::openat(dir.fd, leaf.c_str(), flags | O_CREAT | O_EXCL | O_NOFOLLOW, mode));
        if (made.fd >= 0) {
            if (::fstat(made.fd, &st) != 0) return ScopedFd();
            return made;
        }
        if (errno != EEXIST) return ScopedFd();
        // Made by somebody else meanwhile, or a link to a file that is not there.
        char to[PATH_MAX];
        const ssize_t n = ::readlinkat(dir.fd, leaf.c_str(), to, sizeof(to) - 1);
        if (n > 0) {
            if (!follow) { errno = ELOOP; return ScopedFd(); }
            const fs::path target(std::string(to, static_cast<std::size_t>(n)));
            name = target.is_absolute() ? target.string() : (fs::path(folder) / target).string();
        }
    }
    errno = ELOOP;
    return ScopedFd();
}

#endif // !_WIN32

// Copies src over dst, keeping src's permissions (as std::filesystem::copy()
// did for file.copy). The destination is not touched until the source has
// passed every check.
ReadResult copyRegularFile(const std::string& src, const std::string& dst,
                           const ReadOptions& opts, const std::string& op_name) {
    ReadResult res;
#ifndef _WIN32
    struct stat st {};
    ScopedFd in = openRegular(src, opts, st, res);
    if (in.fd < 0) return res;
    if (!S_ISREG(st.st_mode)) {
        res.status = ReadStatus::NotRegularFile;
        return res;
    }

    auto writeError = [&](const std::string& why) {
        res.status = ReadStatus::WriteError;
        res.error = why;
        return res;
    };
    struct stat ost {};
    ScopedFd out = openToWrite(dst, op_name, O_NONBLOCK, linksAllowed(), S_IRUSR | S_IWUSR, ost);
    if (out.fd < 0) return writeError(errno == ELOOP ? "the destination is a symlink" : std::strerror(errno));
    if (!S_ISREG(ost.st_mode)) return writeError("the destination is not a regular file");
    if (ost.st_dev == st.st_dev && ost.st_ino == st.st_ino) return writeError("source and destination are the same file");
    if (::ftruncate(out.fd, 0) != 0) return writeError(std::strerror(errno));

    streamFd(in.fd, src, res, [&](const char* data, std::size_t n) {
        while (n > 0) {
            const ssize_t w = ::write(out.fd, data, n);
            if (w < 0) {
                if (errno == EINTR) continue;
                writeError(std::strerror(errno));
                return false;
            }
            data += w;
            n -= static_cast<std::size_t>(w);
        }
        return true;
    });
    if (res.ok() && ::fchmod(out.fd, st.st_mode & 0777) != 0) return writeError(std::strerror(errno));
    return res;
#else
    if (!checkRegular(src, opts, res)) return res;
    judgeWrite(op_name, dst, leadsTo(dst));
    // What std::filesystem::copy_file() is with Microsoft's compiler. GCC's, on
    // Windows, refuses a destination that exists, overwrite_existing or not.
    res.status = ReadStatus::Ok;
    if (!::CopyFileW(fs::path(src).c_str(), fs::path(dst).c_str(), FALSE)) {
        res.status = ReadStatus::WriteError;
        res.error = std::system_category().message(static_cast<int>(::GetLastError()));
    }
    return res;
#endif
}

} // namespace

ReadResult readRegularFileNoFollow(const std::string& path,
                                   std::size_t max_bytes,
                                   bool truncate_at_max) {
    ReadOptions opts;
    opts.allow_internal_symlinks = false;
    opts.no_follow_unconfined = true;
    opts.reject_hardlinks = false;
    opts.max_bytes = max_bytes;
    opts.truncate_at_max = truncate_at_max;
    return readRegularFile(path, opts);
}

namespace {

// One of the app's own files, for a name packedData() answers for. The rules
// judge the name as they would the file of a folder run; the disk is not asked.
ReadResult readPacked(const project::PackedName& own, const ReadOptions& opts) {
    ReadResult res;
    if (opts.post_open_path_check) {
        res.error = opts.post_open_path_check(own.path);
        if (!res.error.empty()) {
            res.status = ReadStatus::PolicyDenied;
            res.opened_path = own.path;
            return res;
        }
    }
    if (own.is != project::PackedName::Is::File) {
        const bool folder = own.is == project::PackedName::Is::Folder;
        res.status = folder ? ReadStatus::NotRegularFile : ReadStatus::NotFound;
        res.error = (folder ? "Refused to read non-regular file: " : "Failed to open file: ") + own.path;
        return res;
    }
    if (opts.max_bytes > 0 && own.bytes->size() > opts.max_bytes && !opts.truncate_at_max)
        return tooLarge(own.path, opts.max_bytes);
    res.content = opts.max_bytes > 0 ? own.bytes->substr(0, opts.max_bytes) : *own.bytes;
    if (opts.text_mode) res.content = project::asText(std::move(res.content));
    res.status = ReadStatus::Ok;
    return res;
}

// Runs `attempt` under `opts` and settles what the rules say about the result.
template <typename Attempt>
ReadResult underRules(const std::string& path, const std::string& op_name, ReadOptions opts, Attempt&& attempt) {
    ReadResult res = attempt(opts);
    if (res.status == ReadStatus::HardLinkRejected) {
        // Throws at enforce, recorded. It returns in audit mode, which reports
        // and lets the read go on.
        if (auto* gov = naab::governance::GovernanceEngine::getCurrent()) {
            (void)gov->refuseHardLink(op_name, path);
        }
        opts.reject_hardlinks = false;
        res = attempt(opts);
    }
    if (res.status == ReadStatus::PolicyDenied) refuseOpened(op_name, path, res.opened_path, res.error);
    return res;
}

[[noreturn]] void throwReadFailure(const ReadResult& res, const std::string& path, const std::string& op_name) {
    const std::string safe_path = naab::sanitizeTerminalText(path, /*escape_newlines=*/true);
    const std::string safe_err = naab::sanitizeTerminalText(res.error, /*escape_newlines=*/true);
    switch (res.status) {
        case ReadStatus::SymlinkForbidden:
            throw std::runtime_error(
                "Security: " + op_name + "() denied — path is a symlink\n\n"
                "  Path: " + safe_path + "\n\n"
                "  Symlinks are not followed when the sandbox is active.\n"
                "  Use a direct (non-symlink) path instead.\n");
        case ReadStatus::SymlinkEscape:
            throw std::runtime_error(
                "Security: " + op_name + "() denied — path escapes allowed directories\n\n"
                "  Path: " + safe_path + "\n  Reason: " + safe_err + "\n");
        case ReadStatus::NotRegularFile:
            throw std::runtime_error(
                "Failed to read file (" + op_name + "): not a regular file (FIFO, device, socket, or directory): " +
                safe_path);
        case ReadStatus::TooLarge:
        case ReadStatus::Timeout:
            throw std::runtime_error(safe_err);
        default:
            throw std::runtime_error("Failed to open file: " + safe_path);
    }
}

} // namespace

ReadOptions optionsFromActivePolicy(Links links) {
    ReadOptions opts;
    opts.text_mode = true;
    auto* gov = naab::governance::GovernanceEngine::getCurrent();
    auto* sb = naab::security::ScopedSandbox::getCurrent();
    auto* enforcing = enforcingEngine();

    if (gov && gov->isActive()) {
        opts.reject_hardlinks = gov->getRules().capabilities.filesystem.reject_hardlinks;
    }
    // The gate before the call judged the name; this judges what it led to.
    if (enforcing || sb) opts.post_open_path_check = [](const std::string& p) { return openedPathDenial(p, false); };

    opts.refuse_links = !linksAllowed();
    if (links == Links::Follow && !opts.refuse_links) {
        opts.no_follow_unconfined = false;
        return opts;
    }
    if (enforcing) {
        const auto& fs_cfg = enforcing->getRules().capabilities.filesystem;
        for (const auto& p : fs_cfg.allowed_paths) {
            opts.allowed_roots.push_back(enforcing->resolvePolicyPath(p));
        }
        opts.allow_internal_symlinks = fs_cfg.allow_symlinks;
    }
    // Finding F (test_sandbox_symlink_f.sh): a link is refused while a sandbox
    // or governance is installed and no allowed_paths confine the open.
    opts.no_follow_unconfined = sb != nullptr || enforcing != nullptr;
    return opts;
}

ReadResult readGovernedFile(const std::string& path, const std::string& op_name, Links links) {
    return underRules(path, op_name, optionsFromActivePolicy(links),
                      [&](const ReadOptions& o) {
                          const auto own = project::packedData(path);
                          return own ? readPacked(*own, o) : readRegularFile(path, o);
                      });
}

std::string readGovernedFileOrThrow(const std::string& path, const std::string& op_name, Links links) {
    ReadResult res = readGovernedFile(path, op_name, links);
    if (!res.ok()) throwReadFailure(res, path, op_name);
    return std::move(res.content);
}

void copyGovernedFileOrThrow(const std::string& src, const std::string& dst,
                             const std::string& op_name) {
    makeFolderOf(dst, op_name);
    const ReadResult res = underRules(src, op_name, optionsFromActivePolicy(Links::Follow),
        [&](const ReadOptions& o) {
            const auto own = project::packedData(src);
            if (!own) return copyRegularFile(src, dst, o, op_name);
            ReadOptions bytes = o;
            bytes.text_mode = false;
            ReadResult read = readPacked(*own, bytes);
            if (!read.ok()) return read;
            GovernedWriter out(dst, op_name, GovernedWriter::How::ReplaceBytes, Links::Follow);
            out.write(read.content);
            out.flush();
            return read;
        });
    if (res.ok()) return;
    if (res.status == ReadStatus::WriteError) {
        throw std::runtime_error("Failed to copy file: " + naab::sanitizeTerminalText(src, true) + " -> " +
                                 naab::sanitizeTerminalText(dst, true) + "\n  Error: " + res.error);
    }
    throwReadFailure(res, src, op_name);
}

void makeFolderOf(const std::string& path, const std::string& op_name) {
    std::error_code ec;
    const std::string folder = fs::path(path).parent_path().string();
    if (folder.empty() || fs::exists(folder, ec) || project::packedData(path) || project::packedNamesIn(folder).empty()) return;
    createGovernedDirectory(folder, op_name, /*recursive=*/true);
}

struct GovernedWriter::Impl {
    std::string path;
#ifndef _WIN32
    ScopedFd fd;
    std::string waiting;
#else
    std::ofstream file;
#endif
};

GovernedWriter::GovernedWriter(const std::string& path, const std::string& op_name, How how, Links links,
                               const std::string& cannot_open)
    : impl_(std::make_unique<Impl>()) {
    impl_->path = path;
    makeFolderOf(path, op_name);
    const std::string shown = naab::sanitizeTerminalText(path, /*escape_newlines=*/true);
#ifndef _WIN32
    struct stat st {};
    impl_->fd = openToWrite(path, op_name, how == How::Append ? O_APPEND : 0,
                            links == Links::Follow && linksAllowed(), 0666, st);
    if (impl_->fd.fd < 0) {
        if (errno == ELOOP) {
            throw std::runtime_error(
                "Security: " + op_name + "() denied — path is a symlink\n\n"
                "  Path: " + shown + "\n\n"
                "  Symlinks are not followed here.\n"
                "  Use a direct (non-symlink) path instead.\n");
        }
        throw std::runtime_error(cannot_open + shown);
    }
    if (how != How::Append && S_ISREG(st.st_mode) && ::ftruncate(impl_->fd.fd, 0) != 0) {
        throw std::runtime_error(cannot_open + shown);
    }
#else
    (void)links;
    std::error_code ec;
    if (!linksAllowed() && fs::is_symlink(fs::symlink_status(path, ec))) {
        throw std::runtime_error("Security: " + op_name + "() denied — path is a symlink\n\n  Path: " + shown + "\n");
    }
    judgeWrite(op_name, path, leadsTo(path));
    impl_->file.open(path, how == How::Append ? std::ios::app
                           : how == How::ReplaceBytes ? std::ios::out | std::ios::binary : std::ios::out);
    if (!impl_->file.is_open()) throw std::runtime_error(cannot_open + shown);
#endif
}

GovernedWriter::~GovernedWriter() {
    try { flush(); } catch (const std::exception&) {}   // flush() first to hear of it
}

void GovernedWriter::write(std::string_view text) {
#ifndef _WIN32
    impl_->waiting.append(text);
    if (impl_->waiting.size() >= 65536) flush();
#else
    impl_->file.write(text.data(), static_cast<std::streamsize>(text.size()));
#endif
}

void GovernedWriter::flush() {
    bool ok = true;
#ifndef _WIN32
    const std::string out = std::exchange(impl_->waiting, std::string());
    for (std::size_t at = 0; ok && at < out.size();) {
        const ssize_t n = ::write(impl_->fd.fd, out.data() + at, out.size() - at);
        if (n >= 0) at += static_cast<std::size_t>(n);
        else ok = errno == EINTR;
    }
#else
    impl_->file.flush();
    ok = static_cast<bool>(impl_->file);
#endif
    if (!ok) {
        throw std::runtime_error("Failed to write file: " +
                                 naab::sanitizeTerminalText(impl_->path, /*escape_newlines=*/true));
    }
}

void createGovernedDirectory(const std::string& path, const std::string& op_name, bool recursive) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) return;
#ifndef _WIN32
    auto fail = [&](int err) {
        throw std::runtime_error("Failed to create directory: " +
                                 naab::sanitizeTerminalText(path, /*escape_newlines=*/true) +
                                 "\n  Error: " + std::strerror(err));
    };
    fs::path base(path);
    if (!base.has_filename()) base = base.parent_path();   // "a/b/"
    // The part that is not there yet, last name first.
    std::vector<std::string> missing;
    struct stat st {};
    ScopedFd dir;
    for (;;) {
        missing.push_back(base.filename().string());
        if (missing.back().empty() || missing.back() == "..") fail(ENOENT);
        base = base.has_parent_path() ? base.parent_path() : fs::path(".");
        dir = openFolder(base.string(), st);
        if (dir.fd >= 0) break;
        if (errno != ENOENT || !recursive) fail(errno);
    }
    std::string where = openedPath(dir.fd, st, base.string());
    while (!missing.empty()) {
        const std::string leaf = missing.back();
        missing.pop_back();
        if (leaf == ".") continue;
        if (!where.empty()) where = (fs::path(where) / leaf).string();
        judgeWrite(op_name, path, where);
        if (::mkdirat(dir.fd, leaf.c_str(), 0777) != 0 && errno != EEXIST) fail(errno);
        ScopedFd next(::openat(dir.fd, leaf.c_str(), kFolderFlags | O_NOFOLLOW));
        if (next.fd < 0) fail(errno == ELOOP ? ENOTDIR : errno);
        dir = std::move(next);
    }
#else
    judgeWrite(op_name, path, leadsTo(path));
    if (recursive) fs::create_directories(path); else fs::create_directory(path);
#endif
}

std::optional<Packed> packedAt(const std::string& path) {
    Packed f;
    if (const auto own = project::packedData(path)) {
        f.file = own->is == project::PackedName::Is::File;
        f.folder = own->is == project::PackedName::Is::Folder;
        f.path = own->path;
        if (f.file) f.size = own->bytes->size();
        return f;
    }
    std::error_code ec;
    // A folder of the person's holds some of the app's files. Without the
    // person's folder, or with something else of that name, it is still there.
    if (project::packedNamesIn(path).empty() || fs::is_directory(path, ec)) return std::nullopt;
    f.folder = true;
    f.path = fs::absolute(path, ec).lexically_normal().string();
    return f;
}

bool mayFollow(const std::string& path) {
    if (project::packedData(path)) return true;   // not a link
    std::error_code ec;
    if (!fs::is_symlink(fs::symlink_status(path, ec))) return true;
    // A link to nothing is no different from one to a forbidden place: answered
    // otherwise, a link out of the folder would tell whether a file is there.
    if (!linksAllowed() || !fs::exists(path, ec)) return false;
    try { return openedPathDenial(naab::platform::realName(path), /*write=*/false).empty(); }
    catch (const std::exception&) { return false; }
}

std::string withoutEndSlash(std::string path) {
    const auto slash = [](char c) {
#ifdef _WIN32
        if (c == '\\') return true;
#endif
        return c == '/';
    };
    // "/" is a folder, and "C:/" is not "C:".
    while (path.size() > 1 && slash(path.back()) && path[path.size() - 2] != ':') path.pop_back();
    return path;
}

std::string folderOf(const std::string& path) {
    const std::string name = withoutEndSlash(path);
    try {
        const auto own = project::packedData(name);
        return fs::path(own ? own->path : withoutEndSlash(naab::platform::realName(name, /*follow_last=*/false)))
            .parent_path().string();
    } catch (const std::exception&) {
        return "";
    }
}

bool mayRead(const std::string& asked) {
    const std::string path = withoutEndSlash(asked);
    if (const auto own = packedAt(path)) return openedPathDenial(own->path, /*write=*/false).empty();
    const ReadOptions opts = optionsFromActivePolicy();
    std::error_code ec;
    // As with mayFollow(), a link to nothing is no different from one to a forbidden place.
    if (fs::is_symlink(fs::symlink_status(path, ec)) &&
        (opts.refuse_links || (opts.no_follow_unconfined && opts.allowed_roots.empty()) || !fs::exists(path, ec)))
        return false;
    try {
        naab::platform::NamesOnce once;
        const std::string real = naab::platform::realName(path);
        if (!openedPathDenial(real, /*write=*/false).empty()) return false;
        // Where nothing is there, with a slash too: the gate says why.
        if (!fs::exists(path, ec) && !openedPathDenial(real + "/", /*write=*/false).empty()) return false;
    } catch (const std::exception&) {
        return false;
    }
    // Audit reports a second name and reads on. A folder always has several.
    if (!opts.reject_hardlinks || !enforcingEngine() || !fs::is_regular_file(path, ec)) return true;
    return fs::hard_link_count(path, ec) == 1;
}

static ListDirResult listDisk(const std::string& path, const std::string& op_name);

ListDirResult listGovernedDirectory(const std::string& path, const std::string& op_name) {
    if (const auto own = project::packedData(path)) {
        ListDirResult res;
        const std::string why = openedPathDenial(own->path, /*write=*/false);
        if (!why.empty()) refuseOpened(op_name, path, own->path, why);
        const bool folder = own->is == project::PackedName::Is::Folder;
        res.status = folder ? ReadStatus::Ok : ReadStatus::NotFound;
        if (folder) res.entries = own->names;
        else res.error = "Not a directory: " + path;
        return res;
    }
    const auto packed = project::packedNamesIn(path);
    if (packed.empty()) return listDisk(path, op_name);
    // The person's folder, or none at all, with some of the app's files in it.
    ListDirResult res;
    res.status = ReadStatus::Ok;
    std::error_code ec;
    if (fs::is_directory(path, ec)) res = listDisk(path, op_name);
    if (!res.ok()) return res;
    res.entries.insert(res.entries.end(), packed.begin(), packed.end());
    std::sort(res.entries.begin(), res.entries.end());
    res.entries.erase(std::unique(res.entries.begin(), res.entries.end()), res.entries.end());
    return res;
}

static ListDirResult listDisk(const std::string& path, const std::string& op_name) {
    ListDirResult res;
#ifndef _WIN32
    const ReadOptions opts = optionsFromActivePolicy(Links::Follow);
    ScopedFd fd(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NONBLOCK | O_CLOEXEC |
                                         (linksAllowed() ? 0 : O_NOFOLLOW)));
    if (fd.fd < 0) {
        const int err = errno;
        res.status = errnoToStatus(err, false, true);
        res.error = "Failed to open directory: " + path + " (" + std::strerror(err) + ")";
        return res;
    }
    struct stat st {};
    std::string denial;
    if (::fstat(fd.fd, &st) != 0 || !openedIsAllowed(fd.fd, st, path, opts, res.opened_path, denial)) {
        refuseOpened(op_name, path, res.opened_path, denial);
    }

    DIR* d = ::fdopendir(fd.fd);
    if (!d) {
        res.status = ReadStatus::IoError;
        res.error = "Failed to read directory: " + path;
        return res;
    }
    fd.release(); // owned by DIR* now

    errno = 0;
    while (struct dirent* ent = ::readdir(d)) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        res.entries.emplace_back(ent->d_name);
    }
    const int read_err = errno;
    ::closedir(d);
    if (read_err != 0) {
        res.status = ReadStatus::IoError;
        res.error = "Error reading directory: " + path + " (" + std::strerror(read_err) + ")";
        return res;
    }
    std::sort(res.entries.begin(), res.entries.end());   // the system's order differs from run to run
    res.status = ReadStatus::Ok;
    return res;
#else
    std::error_code ec;
    if (!fs::exists(path, ec) || !fs::is_directory(path, ec)) {
        res.status = ReadStatus::NotFound;
        res.error = "Not a directory: " + path;
        return res;
    }
    const ReadOptions opts = optionsFromActivePolicy(Links::Follow);
    if (opts.post_open_path_check) {
        const std::string real = leadsTo(path);
        const std::string why = real.empty() ? "it cannot be told where this name leads" : opts.post_open_path_check(real);
        if (!why.empty()) refuseOpened(op_name, path, real, why);
    }
    for (const auto& entry : fs::directory_iterator(path, ec)) {
        res.entries.push_back(entry.path().filename().string());
    }
    if (ec) {
        res.status = ReadStatus::PermissionDenied;
        res.error = ec.message();
        return res;
    }
    std::sort(res.entries.begin(), res.entries.end());
    res.status = ReadStatus::Ok;
    return res;
#endif
}

} // namespace safe_fs
} // namespace security
} // namespace naab
