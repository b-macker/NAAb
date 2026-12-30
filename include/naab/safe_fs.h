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
// - Chunked reading that asks the run's time limit between chunks.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace naab {
namespace security {
namespace safe_fs {

enum class ReadStatus {
    Ok,
    NotFound,
    PermissionDenied,
    SymlinkEscape,
    SymlinkForbidden,
    PolicyDenied,       // the file opened is not one the rules allow
    HardLinkRejected,
    NotRegularFile,
    TooLarge,
    Timeout,
    WriteError,         // copyRegularFile(): the destination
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
    // allow_symlinks: false under enforce, for a platform whose open cannot say so.
    bool refuse_links = false;
    // Reject files with st_nlink > 1 (D3 / capabilities.filesystem.reject_hardlinks).
    bool reject_hardlinks = false;
    // Maximum bytes to read (0 = unlimited). A program's own reads have no
    // limit, as they never had; the engine's own files pass one.
    std::size_t max_bytes = 0;
    // If true, silently truncate at max_bytes instead of returning TooLarge.
    bool truncate_at_max = false;
    // Windows only: turn CR LF into LF, as a text stream does. Every reader a
    // program calls does this there; a write puts the CR in.
    bool text_mode = false;
    // Optional check on the path of the file actually OPENED, whatever the
    // name that was asked for led to by then (e.g., blocked_paths).
    // Returns non-empty denial message if blocked.
    std::function<std::string(const std::string&)> post_open_path_check;
};

struct ReadResult {
    ReadStatus status = ReadStatus::IoError;
    std::string content;
    std::string error;
    std::string opened_path;   // set with PolicyDenied

    bool ok() const { return status == ReadStatus::Ok; }
};

// Do the rules let the program read what `path` leads to? For file.can_follow():
// nothing is opened, refused or recorded, and reading asks again. False too for
// a link that leads nowhere; true for a path that is not a link.
bool mayFollow(const std::string& path);

// Would file.read() be let read `path`, or file.list_dir() list it? For
// file.can_read(): the rules and the sandbox about what the name leads to, links as
// file.read() takes them, and a second name where the rules refuse one. Nothing is
// opened, refused or recorded, and reading asks again. True for a name they allow
// that is not there: it asks the rules, not the disk.
bool mayRead(const std::string& path);

// The folder a name is in: a link's own, and an app's own file's. "" when the system
// cannot say. "vault/" is a name in the folder around it, whether it is there or not.
std::string folderOf(const std::string& path);
std::string withoutEndSlash(std::string path);

// What an app itself has at a name, for a function that asks about a file and
// opens none; nullopt when the disk is to answer. Every such function asks this
// before the disk: one that does not would answer for a file of the person's
// that the app's own stands in front of.
struct Packed {
    bool file = false, folder = false;   // neither: the name is the app's, and nothing is there
    std::string path;                    // absolute
    std::uintmax_t size = 0;             // of a file
};
std::optional<Packed> packedAt(const std::string& path);

// The file functions that ask about a link itself, so the gate judges where the
// link IS, not where it leads.
inline bool judgesLinkItself(const std::string& module, const std::string& method) {
    return module == "file" && (method == "is_symlink" || method == "can_follow");
}

struct ListDirResult {
    ReadStatus status = ReadStatus::IoError;
    std::vector<std::string> entries;
    std::string error;
    std::string opened_path;

    bool ok() const { return status == ReadStatus::Ok; }
};

// Core atomic regular-file reader (never follows outside symlinks, never blocks on FIFOs).
ReadResult readRegularFile(const std::string& path, const ReadOptions& opts);

// Convenience helper for internal engine files (bounded_read, cache metadata, API keys):
// O_RDONLY | O_NOFOLLOW | O_NONBLOCK + fstat(S_ISREG) + max_bytes cap.
ReadResult readRegularFileNoFollow(const std::string& path,
                                   std::size_t max_bytes,
                                   bool truncate_at_max = false);

// What a function does with a name that is a symbolic link. Readers: file.read
// and file.read_lines refuse one while a sandbox is active (Finding F), except
// inside allowed_paths; every other reader follows it. Writers: file.write,
// file.append and file.write_lines refuse one; the others follow it. All judge
// the file the name led to: the check runs on what was opened, so a name that
// changes between the check and the open gains nothing. `allow_symlinks: false`
// under enforce makes Follow mean Refuse, for all of them.
enum class Links { Refuse, Follow };

// ReadOptions for a program's read under the run's rules and sandbox. Only
// `mode: enforce` confines or refuses here: audit reports (the gate before the
// call has, and reject_hardlinks does below) and the read goes on.
ReadOptions optionsFromActivePolicy(Links links = Links::Refuse);

// Read a file as `op_name` under the active rules. A refusal by the rules goes
// through the engine, so it is recorded, and at HARD it throws
// GovernanceHardError; every other failure is returned.
ReadResult readGovernedFile(const std::string& path, const std::string& op_name,
                            Links links = Links::Refuse);

// The same, throwing std::runtime_error for every other failure too.
std::string readGovernedFileOrThrow(const std::string& path, const std::string& op_name,
                                    Links links = Links::Refuse);

// Copy a regular file under the active rules: the source is read as above
// (links followed), the destination is opened as GovernedWriter opens it and
// keeps the source's permissions. Nothing is held in memory. Throws as
// readGovernedFileOrThrow() does.
void copyGovernedFileOrThrow(const std::string& src, const std::string& dst,
                             const std::string& op_name);

// The one way a program's text reaches a file: open, check the file that was
// opened, and only then empty it or add to it. A std::ofstream empties the file
// in its constructor, after a check of the name alone. A refusal by the rules
// is recorded and at HARD throws GovernanceHardError; every other failure
// throws std::runtime_error (`cannot_open` + the path when it is the open).
class GovernedWriter {
public:
    enum class How { Replace, ReplaceBytes, Append };   // ReplaceBytes: Windows adds no CR
    GovernedWriter(const std::string& path, const std::string& op_name, How how, Links links,
                   const std::string& cannot_open = "Failed to open file for writing: ");
    ~GovernedWriter();
    GovernedWriter(const GovernedWriter&) = delete;
    GovernedWriter& operator=(const GovernedWriter&) = delete;

    void write(std::string_view text);
    void flush();   // throws when the text cannot be written

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Create a directory as `op_name` under the active rules; `recursive` creates
// its parents too. One that is there already is no error. The rules are asked
// about the folder it lands in, not the one its name led to a moment before.
void createGovernedDirectory(const std::string& path, const std::string& op_name, bool recursive);

// An app says a folder is there when it has files of its own in it; the person's
// may not have that folder. Makes it, for a file the program puts beside them.
void makeFolderOf(const std::string& path, const std::string& op_name);

// List a directory as `op_name` under the active rules (links followed).
ListDirResult listGovernedDirectory(const std::string& path, const std::string& op_name);

} // namespace safe_fs
} // namespace security
} // namespace naab
