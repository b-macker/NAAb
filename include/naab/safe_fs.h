#pragma once

// Atomic, non-blocking, root-confined regular-file & directory I/O (WS3).
//
// Closes:
// - Finding 1 / D3: optional hard-link rejection (st_nlink > 1) on the opened fd
// - Finding 2: intermediate directory-swap TOCTOU via Linux openat2(RESOLVE_BENEATH)
//              (with dirfd O_NOFOLLOW component-walk fallback on older POSIX kernels)
// - Finding 9 / A386: FIFO / special-device hang across all file readers via
//              O_NONBLOCK + fstat(S_ISREG)
// - Finding 10d: permits safe internal symlinks inside allowed_roots while
//              atomically rejecting any symlink escaping allowed_roots
// - Bounded chunked reading with timeout checks to prevent sparse-file OOM.

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace naab {
namespace security {
namespace safe_fs {

inline constexpr std::size_t kDefaultMaxReadBytes = 64ULL * 1024 * 1024;

enum class ReadStatus {
    Ok,
    NotFound,
    PermissionDenied,
    SymlinkEscape,
    SymlinkForbidden,
    HardLinkRejected,
    NotRegularFile,
    TooLarge,
    Timeout,
    IoError
};

struct ReadOptions {
    // Resolved allowed root directories. When non-empty, opens are confined
    // beneath one of these roots (openat2 RESOLVE_BENEATH). When empty,
    // no root confinement is applied (O_NOFOLLOW applies if no_follow_unconfined is true).
    std::vector<std::string> allowed_roots;
    // Allow internal symlinks that remain strictly beneath allowed_roots.
    // Ignored (treated as false) when allowed_roots is empty and no_follow_unconfined is true.
    bool allow_internal_symlinks = true;
    // When allowed_roots is empty, refuse final-component symlinks (O_NOFOLLOW)
    // to preserve Finding F (test_sandbox_symlink_f.sh).
    bool no_follow_unconfined = true;
    // Reject files with st_nlink > 1 (D3 / capabilities.filesystem.reject_hardlinks).
    bool reject_hardlinks = false;
    // Maximum bytes to read (0 = unlimited).
    std::size_t max_bytes = kDefaultMaxReadBytes;
    // If true, silently truncate at max_bytes instead of returning TooLarge.
    bool truncate_at_max = false;
    // Optional post-open check on the opened fd's canonical path (e.g., blocked_paths).
    // Returns non-empty denial message if blocked.
    std::function<std::string(const std::string&)> post_open_path_check;
};

struct ReadResult {
    ReadStatus status = ReadStatus::IoError;
    std::string content;
    std::string error;

    bool ok() const { return status == ReadStatus::Ok; }
};

struct ListDirResult {
    ReadStatus status = ReadStatus::IoError;
    std::vector<std::string> entries;
    std::string error;

    bool ok() const { return status == ReadStatus::Ok; }
};

// Core atomic regular-file reader (never follows outside symlinks, never blocks on FIFOs).
ReadResult readRegularFile(const std::string& path, const ReadOptions& opts);

// Convenience helper for internal engine files (bounded_read, cache metadata, API keys):
// O_RDONLY | O_NOFOLLOW | O_NONBLOCK + fstat(S_ISREG) + max_bytes cap.
ReadResult readRegularFileNoFollow(const std::string& path,
                                   std::size_t max_bytes,
                                   bool truncate_at_max = false);

// Build ReadOptions from the active GovernanceEngine and ScopedSandbox policies.
ReadOptions optionsFromActivePolicy(std::size_t max_bytes = kDefaultMaxReadBytes);

// Read a regular file enforcing the active governance/sandbox policy; throws
// std::runtime_error (or GovernanceHardError for hard policy blocks) on failure.
std::string readGovernedFileOrThrow(const std::string& path,
                                    const std::string& op_name,
                                    std::size_t max_bytes = kDefaultMaxReadBytes);

// List a directory safely (confined via openat2 RESOLVE_BENEATH when allowed_roots non-empty).
ListDirResult listDirectory(const std::string& path,
                            const std::vector<std::string>& allowed_roots,
                            bool allow_internal_symlinks = true);

} // namespace safe_fs
} // namespace security
} // namespace naab
