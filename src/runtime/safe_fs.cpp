// Atomic, non-blocking, root-confined regular-file & directory I/O (WS3).
// See include/naab/safe_fs.h.

#include "naab/safe_fs.h"
#include "naab/governance.h"
#include "naab/platform.h"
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

#ifndef _WIN32
#  include <dirent.h>
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#  ifdef __linux__
#    include <sys/syscall.h>
#    if defined(SYS_openat2) && __has_include(<linux/openat2.h>)
#      include <linux/openat2.h>
#      define NAAB_HAVE_OPENAT2 1
#    endif
#  endif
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

    for (const auto& root : allowed_roots) {
        if (root.empty()) continue;
        const std::string root_real = canonicalOrWeak(root);
        if (tryBase(target_cwd_real, fs::path(root_real), root_real)) return true;
        if (tryBase(target_lex, fs::path(root_real), root_real)) return true;
        fs::path root_lex = fs::path(root).is_absolute()
            ? fs::path(root).lexically_normal()
            : (fs::current_path(ec) / root).lexically_normal();
        if (!ec && tryBase(target_lex, root_lex, root_real)) return true;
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

std::string fdCanonicalPath(int fd) {
#ifdef __linux__
    char proc_path[64];
    std::snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
    char resolved[PATH_MAX];
    ssize_t n = ::readlink(proc_path, resolved, sizeof(resolved) - 1);
    if (n > 0) {
        resolved[n] = '\0';
        return std::string(resolved, static_cast<std::size_t>(n));
    }
#endif
    (void)fd;
    return "";
}

ReadResult readFromOpenedFd(int fd, const std::string& display_path, const ReadOptions& opts) {
    ReadResult res;
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        res.status = ReadStatus::IoError;
        res.error = "Failed to stat file: " + display_path + " (" + std::strerror(errno) + ")";
        return res;
    }
    if (!S_ISREG(st.st_mode)) {
        res.status = ReadStatus::NotRegularFile;
        res.error = "Refused to read non-regular file (FIFO, device, socket, or directory): " + display_path;
        return res;
    }
    if (opts.reject_hardlinks && st.st_nlink > 1) {
        res.status = ReadStatus::HardLinkRejected;
        res.error = "Security: hard link rejected by governance policy "
                    "(capabilities.filesystem.reject_hardlinks): " + display_path;
        return res;
    }
    if (opts.post_open_path_check) {
        const std::string actual = fdCanonicalPath(fd);
        if (!actual.empty() && actual[0] == '/') {
            const std::string denial = opts.post_open_path_check(actual);
            if (!denial.empty()) {
                res.status = ReadStatus::SymlinkEscape;
                res.error = "Security: opened path denied by governance policy: " + denial;
                return res;
            }
        }
    }
    if (opts.max_bytes > 0 && !opts.truncate_at_max && st.st_size > 0 &&
        static_cast<std::size_t>(st.st_size) > opts.max_bytes) {
        res.status = ReadStatus::TooLarge;
        res.error = "File exceeds maximum allowed read size (" +
                    std::to_string(opts.max_bytes) + " bytes): " + display_path;
        return res;
    }

    std::string out;
    if (st.st_size > 0) {
        const std::size_t hint = opts.max_bytes > 0
            ? std::min(static_cast<std::size_t>(st.st_size), opts.max_bytes)
            : static_cast<std::size_t>(st.st_size);
        out.reserve(std::min(hint, std::size_t{4ULL * 1024 * 1024}));
    }

    char buf[65536];
    for (;;) {
        if (naab::security::ResourceLimiter::isTimeoutTriggered()) {
            res.status = ReadStatus::Timeout;
            res.error = "Execution timeout while reading file: " + display_path;
            return res;
        }
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            const std::size_t chunk = static_cast<std::size_t>(n);
            if (opts.max_bytes > 0 && out.size() + chunk > opts.max_bytes) {
                if (opts.truncate_at_max) {
                    out.append(buf, opts.max_bytes - out.size());
                    break;
                }
                res.status = ReadStatus::TooLarge;
                res.error = "File exceeds maximum allowed read size (" +
                            std::to_string(opts.max_bytes) + " bytes): " + display_path;
                return res;
            }
            out.append(buf, chunk);
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            // Regular files should not block; treat non-blocking stall as non-regular.
            res.status = ReadStatus::NotRegularFile;
            res.error = "File would block on read (non-regular): " + display_path;
            return res;
        } else {
            res.status = ReadStatus::IoError;
            res.error = "Failed to read file: " + display_path + " (" + std::strerror(errno) + ")";
            return res;
        }
    }

    res.status = ReadStatus::Ok;
    res.content = std::move(out);
    return res;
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

#endif // !_WIN32

} // namespace

ReadResult readRegularFile(const std::string& path, const ReadOptions& opts) {
    ReadResult res;
    if (path.empty()) {
        res.status = ReadStatus::NotFound;
        res.error = "Empty file path";
        return res;
    }

#ifndef _WIN32
    const bool confined = !opts.allowed_roots.empty();
    ScopedFd fd;
    int open_err = 0;

    if (confined) {
        std::string root_dir, rel_path;
        if (!matchAllowedRoot(path, opts.allowed_roots, root_dir, rel_path)) {
            res.status = ReadStatus::SymlinkEscape;
            res.error = "Security: path is outside allowed directories: " + path;
            return res;
        }
        int flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
        if (!opts.allow_internal_symlinks) flags |= O_NOFOLLOW;
        fd = ScopedFd(openConfined(root_dir, rel_path, flags, opts.allow_internal_symlinks, open_err));
    } else {
        int flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
        if (opts.no_follow_unconfined) flags |= O_NOFOLLOW;
        int raw = ::open(path.c_str(), flags);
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
        return res;
    }

    return readFromOpenedFd(fd.fd, path, opts);
#else
    // Windows fallback: reject non-regular files and cap bytes.
    std::error_code ec;
    auto st = fs::status(path, ec);
    if (ec) {
        res.status = ReadStatus::NotFound;
        res.error = "Failed to open file: " + path;
        return res;
    }
    if (!fs::is_regular_file(st)) {
        res.status = ReadStatus::NotRegularFile;
        res.error = "Refused to read non-regular file: " + path;
        return res;
    }
    if (opts.reject_hardlinks && fs::hard_link_count(path, ec) > 1 && !ec) {
        res.status = ReadStatus::HardLinkRejected;
        res.error = "Security: hard link rejected by governance policy: " + path;
        return res;
    }
    std::ifstream file(path, std::ios::binary);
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
            if (opts.truncate_at_max) {
                out.append(buf, opts.max_bytes - out.size());
                break;
            }
            res.status = ReadStatus::TooLarge;
            res.error = "File exceeds maximum allowed read size: " + path;
            return res;
        }
        out.append(buf, chunk);
    }
    res.status = ReadStatus::Ok;
    res.content = std::move(out);
    return res;
#endif
}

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

ReadOptions optionsFromActivePolicy(std::size_t max_bytes) {
    ReadOptions opts;
    opts.max_bytes = max_bytes;
    auto* gov = naab::governance::GovernanceEngine::getCurrent();
    auto* sb = naab::security::ScopedSandbox::getCurrent();

    if (gov && gov->isActive()) {
        const auto& fs_cfg = gov->getRules().capabilities.filesystem;
        for (const auto& p : fs_cfg.allowed_paths) {
            opts.allowed_roots.push_back(gov->resolvePolicyPath(p));
        }
        opts.allow_internal_symlinks = fs_cfg.allow_symlinks;
        opts.reject_hardlinks = fs_cfg.reject_hardlinks;
        if (fs_cfg.max_file_size > 0) {
            const std::size_t cfg_cap = static_cast<std::size_t>(fs_cfg.max_file_size);
            opts.max_bytes = (opts.max_bytes == 0) ? cfg_cap : std::min(opts.max_bytes, cfg_cap);
        }
        // Re-check opened inode's real path against blocked_paths / agent role / manifest
        // to close intra-root symlink-swap TOCTOU into a blocked subfolder.
        opts.post_open_path_check = [gov](const std::string& real_path) {
            return gov->pathPolicyDenial(real_path, /*write=*/false, /*program_access=*/true);
        };
    } else if (sb) {
        opts.allowed_roots = sb->getConfig().allowed_read_paths;
    }

    // Preserve Finding F (test_sandbox_symlink_f.sh): when no allowed_roots restrict
    // the open, keep O_NOFOLLOW active whenever a sandbox or governance is installed.
    opts.no_follow_unconfined = (sb != nullptr) || (gov && gov->isActive());
    return opts;
}

std::string readGovernedFileOrThrow(const std::string& path,
                                    const std::string& op_name,
                                    std::size_t max_bytes) {
    ReadOptions opts = optionsFromActivePolicy(max_bytes);
    ReadResult res = readRegularFile(path, opts);
    if (res.ok()) return std::move(res.content);

    const std::string safe_path = naab::sanitizeTerminalText(path, /*escape_newlines=*/true);
    const std::string safe_err = naab::sanitizeTerminalText(res.error, /*escape_newlines=*/true);

    if (res.status == ReadStatus::SymlinkForbidden) {
        throw std::runtime_error(
            "Security: " + op_name + "() denied — path is a symlink\n\n"
            "  Path: " + safe_path + "\n\n"
            "  Symlinks are not followed when the sandbox is active.\n"
            "  Use a direct (non-symlink) path instead.\n");
    }
    if (res.status == ReadStatus::SymlinkEscape) {
        throw std::runtime_error(
            "Security: " + op_name + "() denied — path escapes allowed directories\n\n"
            "  Path: " + safe_path + "\n  Reason: " + safe_err + "\n");
    }
    if (res.status == ReadStatus::HardLinkRejected) {
        throw naab::governance::GovernanceHardError(
            "Governance: " + op_name + "() refused — hard link rejected "
            "(capabilities.filesystem.reject_hardlinks)\n\n"
            "  Path: " + safe_path + "\n");
    }
    if (res.status == ReadStatus::NotRegularFile) {
        throw std::runtime_error(
            "Failed to read file (" + op_name + "): not a regular file (FIFO, device, socket, or directory): " + safe_path);
    }
    if (res.status == ReadStatus::TooLarge) {
        throw std::runtime_error(safe_err);
    }
    throw std::runtime_error("Failed to open file: " + safe_path);
}

ListDirResult listDirectory(const std::string& path,
                            const std::vector<std::string>& allowed_roots,
                            bool allow_internal_symlinks) {
    ListDirResult res;
#ifndef _WIN32
    const bool confined = !allowed_roots.empty();
    ScopedFd fd;
    int open_err = 0;

    if (confined) {
        std::string root_dir, rel_path;
        if (!matchAllowedRoot(path, allowed_roots, root_dir, rel_path)) {
            res.status = ReadStatus::SymlinkEscape;
            res.error = "Security: directory is outside allowed directories: " + path;
            return res;
        }
        int flags = O_RDONLY | O_DIRECTORY | O_NONBLOCK | O_CLOEXEC;
        if (!allow_internal_symlinks) flags |= O_NOFOLLOW;
        fd = ScopedFd(openConfined(root_dir, rel_path, flags, allow_internal_symlinks, open_err));
    } else {
        int raw = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NONBLOCK | O_CLOEXEC);
        open_err = (raw < 0) ? errno : 0;
        fd = ScopedFd(raw);
    }

    if (fd.fd < 0) {
        res.status = errnoToStatus(open_err, confined, allow_internal_symlinks);
        res.error = "Failed to open directory: " + path + " (" + std::strerror(open_err) + ")";
        return res;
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
    res.status = ReadStatus::Ok;
    return res;
#else
    (void)allowed_roots;
    (void)allow_internal_symlinks;
    std::error_code ec;
    if (!fs::exists(path, ec) || !fs::is_directory(path, ec)) {
        res.status = ReadStatus::NotFound;
        res.error = "Not a directory: " + path;
        return res;
    }
    for (const auto& entry : fs::directory_iterator(path, ec)) {
        res.entries.push_back(entry.path().filename().string());
    }
    if (ec) {
        res.status = ReadStatus::PermissionDenied;
        res.error = ec.message();
        return res;
    }
    res.status = ReadStatus::Ok;
    return res;
#endif
}

} // namespace safe_fs
} // namespace security
} // namespace naab
