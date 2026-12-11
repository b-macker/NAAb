// bypass_flags.h -- the command-line flags a refusal's text may never name.
//
// The engine's own refusal text never names them: tests/security/
// test_error_msg_leaks.sh fails on any in a string literal, because a refusal
// that says how to get past itself is a one-step recipe for the reader it
// refuses. Bundle 22 PR 3 made the engine choose project text to show beside a
// refusal (guidance it defaults from a project's instruction files), so the
// same rule applies to what it chooses: a defaulted section that names one of
// these is withheld and the next match is taken (A283, the owner's decision of
// 2026-12-10). Sections an operator lists as sources are not filtered here.
//
// This list is the leak test's "CLI bypass flags" group;
// tests/governance_v4/test_default_guidance.sh DG-09 fails when they differ.
#pragma once

#include <cctype>
#include <string>
#include <string_view>

namespace naab {
namespace governance {

inline constexpr std::string_view kBypassFlags[] = {
    "no-governance",
    "governance-override",
    "sandbox-level",
    "allow-network",
    "drift-baseline-save",
    "sign-governance",
    "sign-baseline",
    "keygen",
};

// True when `text` names a flag as written on a command line: "--flag", or the
// same after a renderer turned "--" into an en dash or an em dash. A longer
// word that starts with a flag's name ("--keygenerator") is not that flag.
inline bool namesBypassFlag(std::string_view text) {
    std::string low(text);
    for (auto& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    static constexpr std::string_view kEnDash = "\xe2\x80\x93";
    static constexpr std::string_view kEmDash = "\xe2\x80\x94";
    auto endsWith = [&](size_t end, std::string_view s) {
        return end >= s.size() && std::string_view(low).substr(end - s.size(), s.size()) == s;
    };
    for (const auto flag : kBypassFlags) {
        size_t pos = 0;
        while ((pos = low.find(flag, pos)) != std::string::npos) {
            const size_t after = pos + flag.size();
            const bool ends = after >= low.size() ||
                              !(std::isalnum(static_cast<unsigned char>(low[after])) || low[after] == '-' ||
                                low[after] == '_');
            const bool starts = endsWith(pos, "--") || endsWith(pos, kEnDash) || endsWith(pos, kEmDash);
            if (starts && ends) return true;
            pos = after;
        }
    }
    return false;
}

}  // namespace governance
}  // namespace naab
