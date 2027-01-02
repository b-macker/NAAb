#pragma once
//
// NAAb Platform Abstraction Layer (Phase 7.3 — Windows Portability)
//
// Platform detection macros — use these instead of raw _WIN32 / __linux__ etc.
//
#ifdef _WIN32
#  define NAAB_PLATFORM_WINDOWS 1
#else
#  define NAAB_PLATFORM_POSIX 1
#endif
//
// Provides a thin POSIX-to-Win32 bridge so higher-level code can call
// platform-neutral wrappers.  On Linux/macOS these forward directly to
// the POSIX APIs.  On Windows they delegate to Win32 equivalents.
//
// Usage:
//   #include "naab/platform.h"
//   naab::platform::setenv("FOO", "bar");
//   std::string val = naab::platform::getenv("FOO");
//   naab::platform::sleep_ms(50);
//

#include <string>
#include <cstdint>
#include <optional>
#include <memory>

namespace naab {
namespace platform {

// ============================================================================
// Environment variables
// ============================================================================

// Get environment variable.  Returns nullopt if not set.
std::optional<std::string> getenv(const std::string& name);

// Set environment variable.  Returns true on success.
bool setenv(const std::string& name, const std::string& value, bool overwrite = true);

// Unset environment variable.  Returns true on success.
bool unsetenv(const std::string& name);

// ============================================================================
// Process
// ============================================================================

// Get current process ID.
int getpid();

// Sleep for the given number of milliseconds.
void sleep_ms(uint32_t ms);

// ============================================================================
// Filesystem helpers
// ============================================================================

// Resolve a symlink / canonical path.  Returns empty string on error.
std::string realpath(const std::string& path);

// The one name the system has for the file `path` leads to, whether the file is
// there or not: absolute, links followed, with "/" on Windows. The rules compare
// these names and no others, so two ways of writing one file get one answer
// (A396). With follow_last = false a link is itself and not where it leads.
// "" for "". Throws when the system cannot say, or says it in letters a path in
// NAAb cannot hold.
std::string realName(const std::string& path, bool follow_last = true);

// While one is alive, realName() on this thread asks the disk once for each path.
// For work that holds a file, or many, against the same rules in one go: what it
// decides is then the state of the disk at one moment. Keep none over the opening of
// a file, which is judged again by where it led. (On Windows it does nothing.)
class NamesOnce {
public:
    NamesOnce();
    ~NamesOnce();
    NamesOnce(const NamesOnce&) = delete;
    NamesOnce& operator=(const NamesOnce&) = delete;

private:
    struct Answers;
    std::unique_ptr<Answers> answers_;
};

// `path` as it stands when it is a whole path, else as one that starts in
// `folder`. Windows' "\\?\C:\x" is whole, which GCC's std::filesystem does not see.
std::string pathFrom(const std::string& folder, const std::string& path);

// Get the path of the current executable.  Returns empty string on error.
std::string executablePath();

// That path without the "\\?\" Windows puts before one of over 260 letters, or
// one a program was started by. Windows opens a long path only with it;
// std::filesystem as GCC has it takes such a path for a relative one.
std::string plainPath(const std::string& path);

// Path separator character ('/' on POSIX, '\\' on Windows).
char pathSeparator();

// ============================================================================
// Terminal / ANSI
// ============================================================================

// Returns true if the given file descriptor is an interactive terminal.
bool isatty(int fd);

// Is another whole line already there to be read from this terminal, or there within
// `wait_ms`? So a program can tell lines that were pasted from lines that are typed.
// false for anything but a terminal (of a file or a pipe every line is there already),
// at the end of the input, and always on Windows.
bool lineWaiting(int fd, int wait_ms);

// Enable ANSI escape processing on Windows console (no-op on POSIX).
void enableAnsiConsole();

// ============================================================================
// Atomic file write
// ============================================================================

// Write content to path atomically (write to temp, rename).
// Returns true on success.  Throws std::runtime_error on failure.
bool atomicWrite(const std::string& path, const std::string& content);

} // namespace platform
} // namespace naab
