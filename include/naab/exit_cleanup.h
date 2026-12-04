#pragma once
// Directories removed when a CLI leaves through naab::exitProcess().
//
// The CLIs end every run with _exit() (process_exit.h), which runs no
// destructors, so a directory owned by an object that lives until the end of
// the process -- a persistent executor's ScopedTempDir -- was never removed.
// The one such directory today is a confined persistent child's private
// TMPDIR (naab_ctmp_, Bundle 24 PR 3): its executor serves every block of
// the run, so it is destroyed only at exit, and every run left one behind
// (tests/security/test_os_confinement.sh OC-T found it). Its owner registers
// the path here when it makes it and forgets it when it removes it itself;
// exitProcess() removes what is still registered, just before _exit().
//
// Header-only: the state lives in inline functions' static locals, so there
// is one copy per binary whichever library registers. Not for a forked child
// before exec (it shares the parent's list by copy and must not remove it).
// A process killed by a signal removes nothing (as A252 records for its
// children).

#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <system_error>

namespace naab {
namespace exit_cleanup_detail {
inline std::mutex& dirsMutex() { static std::mutex m; return m; }
inline std::set<std::string>& dirs() { static std::set<std::string> s; return s; }
}  // namespace exit_cleanup_detail

// Remove PATH (recursively) when the process leaves through exitProcess().
inline void removeDirAtExit(const std::string& path) {
    if (path.empty()) return;
    std::lock_guard<std::mutex> lock(exit_cleanup_detail::dirsMutex());
    exit_cleanup_detail::dirs().insert(path);
}

// The owner removed PATH itself (or kept it on purpose): drop it from the list.
inline void forgetDirAtExit(const std::string& path) {
    if (path.empty()) return;
    std::lock_guard<std::mutex> lock(exit_cleanup_detail::dirsMutex());
    exit_cleanup_detail::dirs().erase(path);
}

// Called by exitProcess(). Never throws: a directory that cannot be removed
// is left, and the exit goes on.
inline void removeDirsRegisteredForExit() noexcept {
    try {
        std::lock_guard<std::mutex> lock(exit_cleanup_detail::dirsMutex());
        for (const auto& p : exit_cleanup_detail::dirs()) {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
        exit_cleanup_detail::dirs().clear();
    } catch (...) {
    }
}

}  // namespace naab
