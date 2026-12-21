#pragma once
// A config entry naming a function or command, matched against code as
// literal text, case-insensitively: regex metacharacters are escaped, so
// "curl |" or "Function(" mean exactly that, and an entry with a space must
// end at whitespace, a shell or quoting delimiter (; & | ( ) < > ' " `) or the
// end of the code ("rm -rf /" refuses `rm -rf /;`, not "rm -rf /tmp/safe").
//
// One copy for the lists that name things this way:
// languages.per_language.<lang>.banned_functions and banned_commands
// (checkBannedFunctions) and restrictions.dangerous_calls.blocklist_extra
// (checkDangerousCall), so they cannot come to read one entry differently;
// banned_keywords, banned_globals and banned_namespaces use the same rule
// bounded at both ends (literalNameMatches, below). Throws std::regex_error only
// if the escaped entry still fails to compile.
//
// The language's reserved word (A184): case is ignored because PHP's function
// names are case-insensitive and an alias can be spelled in any case, but
// JavaScript and TypeScript are case-sensitive, and there "Function(" -- the
// constructor -- also matched the keyword in every anonymous function,
// `function (x) {...}`, so a project that banned the constructor refused
// ordinary code. A match whose leading word is spelled exactly `function` is
// the keyword and is skipped, and the search goes on past it -- A91's rule for
// restrictions.dangerous_calls, which kept a copy of its own. An entry that
// itself starts with the exact word `function` names the keyword, and is
// honoured as written.
//
// A name, not a fragment (the owner's decision of 2026-12-13, A306): an entry
// that starts with a letter, digit or `_` matches only where no letter, digit
// or `_` comes right before it, so "round(" refuses `round(`, `x.round(` and
// `math.round(` but not `surround(` (it refused that, observed). An entry that
// starts with anything else ("|", "$(") matches anywhere, as before.
#include <string>

#include "naab/language_descriptors.h"
#include "naab/rx.h"

namespace naab {
namespace governance {

namespace literal_entry_detail {
inline bool isNameChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}
// The identifier the text starts with ([A-Za-z0-9_$]*), as written.
inline std::string leadingWord(const std::string& s) {
    size_t n = 0;
    while (n < s.size()) {
        const char c = s[n];
        const bool word = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '_' || c == '$';
        if (!word) break;
        ++n;
    }
    return s.substr(0, n);
}
// The reserved word a case-insensitive match can be spelled as in `language`,
// or "" when case-insensitive matching is that language's own rule.
inline std::string reservedWordFor(const std::string& language) {
    const std::string lang = naab::lang::canonicalLanguage(language);
    if (lang == "javascript" || lang == "typescript") return "function";
    return "";
}
}  // namespace literal_entry_detail

namespace literal_entry_detail {
inline bool matchesImpl(const std::string& code, const std::string& entry,
                        const std::string& language, bool bound_end, bool icase = true);
}  // namespace literal_entry_detail

inline bool literalEntryMatches(const std::string& code, const std::string& entry,
                                const std::string& language) {
    return literal_entry_detail::matchesImpl(code, entry, language, /*bound_end=*/false);
}

// A config entry naming a keyword, a global or a namespace
// (languages.per_language.<lang>.banned_keywords / banned_globals /
// banned_namespaces; X14): matched as literalEntryMatches() matches, and an
// entry that ENDS with a letter, digit or `_` also ends a name -- "os" refuses
// `import os` and `os.sep` but not `osmosis`, "$SAFE" refuses `$SAFE` but not
// `$SAFE_X`, "System.Diagnostics.Process" refuses
// `System.Diagnostics.Process.Start(` but not `...ProcessStartInfo`. The end
// bound is not added to literalEntryMatches(): a banned_functions entry written
// without its parenthesis ("eval") refuses `evaluate` today, and bounding it
// would loosen every list that shares that matcher. Case is ignored, as there
// (a ban on `lambda` also refuses an identifier spelled `Lambda`: the
// direction that refuses more).
inline bool literalNameMatches(const std::string& code, const std::string& entry,
                               const std::string& language) {
    return literal_entry_detail::matchesImpl(code, entry, language, /*bound_end=*/true);
}

namespace literal_entry_detail {
inline bool matchesImpl(const std::string& code, const std::string& entry,
                        const std::string& language, bool bound_end, bool icase) {
    std::string escaped;
    for (char c : entry) {
        if (std::string("\\^$.|?*+()[]{}").find(c) != std::string::npos) escaped += '\\';
        escaped += c;
    }
    // An entry with a space ends where a word ends (3dad4a40's intent: "rm -rf /"
    // must not match "rm -rf /tmp/safe"): at whitespace, the end, or a shell or
    // quoting delimiter. Whitespace alone let `rm -rf /;` and `"rm -rf /"` past
    // `naab-lang init`'s own banned command (observed 2026-12-19).
    if (entry.find(' ') != std::string::npos) escaped += "(?:[\\s;&|()<>'\"`]|$)";
    else if (bound_end && !entry.empty() && literal_entry_detail::isNameChar(entry.back()))
        escaped += "(?:[^A-Za-z0-9_]|$)";
    // The entry is group 1; a name-like entry is preceded by the start or a
    // character that cannot continue a name (A306).
    const bool name_like = !entry.empty() && literal_entry_detail::isNameChar(entry[0]);
    const std::string pattern = name_like ? "(?:^|[^A-Za-z0-9_])(" + escaped + ")"
                                          : "(" + escaped + ")";
    naab::rx::regex re = icase ? naab::rx::regex(pattern, naab::rx::regex::icase)
                               : naab::rx::regex(pattern);
    const std::string keyword = literal_entry_detail::reservedWordFor(language);
    if (keyword.empty() || literal_entry_detail::leadingWord(entry) == keyword)
        return naab::rx::regex_search(code, re);
    for (naab::rx::sregex_iterator it(code.begin(), code.end(), re), end; it != end; ++it) {
        if (literal_entry_detail::leadingWord((*it)[1].str()) == keyword) continue;
        return true;
    }
    return false;
}
}  // namespace literal_entry_detail

// capabilities.shell.blocked_commands, in a shell block and in process.run's
// command line (A331, the owner's decision of 2026-12-21): a whole command, not
// a fragment. The entry is bounded at both ends as literalNameMatches() bounds
// a name -- no letter, digit or `_` right before a name-like start or right
// after a name-like end -- and an entry with a space ends at whitespace, a shell
// or quoting delimiter or the end (A326). It was a plain substring (F17), so
// "su" refused `pipeline_results`, `survived` and `supported` (observed,
// corpus_diff 2026-12-20). Embedded words are no longer refused, related
// commands included: "kill" does not refuse `pkill` or `killall`, "sh" does not
// refuse `bash`, "rm" does not refuse `rmdir`, "nc" does not refuse `ncat` --
// list each. A `.` or `-` ends the name, so "mkfs" still refuses `mkfs.ext4` and
// "curl" `curl.exe`. Case is kept, as the substring test kept it: command names
// are case-sensitive where these lists mostly run.
// An empty entry matches nothing here; the shell block check refuses every
// block for one, as its substring test did (checkPolyglotBlock()).
inline bool blockedCommandMatches(const std::string& code, const std::string& entry) {
    if (entry.empty()) return false;
    return literal_entry_detail::matchesImpl(code, entry, "shell", /*bound_end=*/true,
                                             /*icase=*/false);
}

}  // namespace governance
}  // namespace naab
