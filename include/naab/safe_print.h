#pragma once

// Non-throwing formatted diagnostic printing (WS2 / F-NEW-04).
//
// fmt::print(stderr, ...) throws std::system_error on EBADF (closed fd 2),
// ENOSPC (/dev/full), or EPIPE (broken stderr pipe when SIGPIPE is ignored).
// On a diagnostic or fatal-error path (especially inside main()'s catch blocks,
// where own_output is stderr in bundled-app mode), that second exception leaves
// main() uncaught and terminates the process with SIGABRT (exit 134).
//
// naab::safePrint() formats into a std::string and writes via std::fwrite(),
// ignoring I/O write failures so diagnostic output never throws or aborts.

#include <cstdio>
#include <fmt/core.h>
#include <fmt/format.h>
#include <string>
#include <utility>

namespace naab {

template <typename... Args>
inline void safePrint(FILE* stream, fmt::format_string<Args...> fmt_str, Args&&... args) noexcept {
    if (!stream) return;
    try {
        const std::string formatted = fmt::format(fmt_str, std::forward<Args>(args)...);
        if (!formatted.empty()) {
            (void)std::fwrite(formatted.data(), 1, formatted.size(), stream);
        }
    } catch (...) {
        // Diagnostic writes must never throw.
    }
}

inline void safePrintStr(FILE* stream, const std::string& text) noexcept {
    if (!stream || text.empty()) return;
    (void)std::fwrite(text.data(), 1, text.size(), stream);
}

} // namespace naab
