#pragma once
// The project path policy's decision, shared by the filesystem gate
// (GovernanceEngine::checkPathAccessImpl, governance_engine.cpp) and the
// mid-run reload ratchet (checkRatchetViolation, governance_config.cpp). The
// ratchet asks THIS function whether a reload widens access, so it cannot
// judge a path list by a different rule than the gate that enforces it.
//
// Pure: no engine state. Entries are resolved by the caller's `resolve`
// (relative entries are project-relative; see checkPathAccessImpl).

#include <cctype>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace naab {
namespace governance {

// A path in the rules is a name, compared as written. "*.key" covers nothing but
// a file called that, "~" is a folder called that (A414, A416).
inline bool startsAtHome(const std::string& path) {
    return path == "~" || path.rfind("~/", 0) == 0 || path.rfind("~\\", 0) == 0;
}
inline bool isPathPattern(const std::string& path) {
    return startsAtHome(path) || path.find_first_of("*?") != std::string::npos;
}

// The folders a pattern names before its first '*' or '?': "src/*.py" is in
// "src/". "" when it starts with one, or in the home folder, which has no name here.
inline std::string folderBefore(const std::string& pattern) {
    if (startsAtHome(pattern)) return "";
    std::string f = pattern.substr(0, pattern.find_first_of("*?"));
    f.resize(f.find_last_of("/\\") + 1);   // npos + 1 is 0
    for (char& c : f) if (c == '\\') c = '/';
    return f;
}

// The name that says what the pattern means: "secrets/*" and "secrets/**" are
// "secrets/", "*" is ".". "" when no name does ("*.key", "src/*.py").
inline std::string folderMeant(const std::string& pattern) {
    const size_t star = pattern.find_first_of("*?");
    if (startsAtHome(pattern) || star == std::string::npos ||
        pattern.find_first_not_of("*/\\", star) != std::string::npos) return "";
    if (star == 0) return ".";
    const std::string f = folderBefore(pattern);
    return f.size() == star ? f : "";
}

// A32: does this resolved path name a process's own environment block?
// /proc/<id>/environ (and the task-level /proc/<pid>/task/<tid>/environ) hands
// a program the full environment as file bytes, past env_vars.blocked_read and
// env_vars.read:false, which gate env.get() only. The filesystem gate consults
// this so the stdlib readers and embedded Python's open() cannot use the file
// as an env-read bypass when an env-read restriction is in force; subprocess
// languages do not reach that gate (CONTRA-013). Pure string logic on a path
// that uses forward slashes (checkPathAccessImpl normalises separators first).
// Matched narrowly to the `environ` file under a /proc pid identity, so an
// ordinary file named "environ" elsewhere is not caught.
// /proc/<id>/<file>, or the task-level /proc/<pid>/task/<tid>/<file>: `p`
// names that file of some process. Pure string logic on '/' separators.
inline bool isProcessFilePath(const std::string& p, const char* file) {
    std::vector<std::string> comp;
    std::string cur;
    for (char c : p) {
        if (c == '/') { if (!cur.empty()) comp.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    if (!cur.empty()) comp.push_back(cur);
    if (comp.size() < 3 || comp.back() != file) return false;
    // The directory holding the file must be a pid identity: self,
    // thread-self, or all-digits (a numeric pid or tid).
    const std::string& parent = comp[comp.size() - 2];
    bool parent_is_id = (parent == "self" || parent == "thread-self");
    if (!parent_is_id) {
        parent_is_id = !parent.empty();
        for (char c : parent) if (!std::isdigit(static_cast<unsigned char>(c))) parent_is_id = false;
    }
    if (!parent_is_id) return false;
    // ...and a "proc" component must appear earlier in the path, so a file at
    // /data/1234/environ (digit parent, no proc) is not a false positive.
    for (size_t i = 0; i + 1 < comp.size(); ++i) if (comp[i] == "proc") return true;
    return false;
}

inline bool isProcessEnvironPath(const std::string& p) { return isProcessFilePath(p, "environ"); }

// A269: a process's memory file. Opened by a thread of the SAME process it
// passes the kernel's ptrace check (same thread group), so embedded Python
// read a blocked_read value out of NAAb's initial environment block through
// /proc/self/mem. Embedded Python's hook refuses it by path; the confined
// Python thread is granted nothing under /proc (decision 21).
inline bool isProcessMemPath(const std::string& p) { return isProcessFilePath(p, "mem"); }

// ---------------------------------------------------------------------------
// Path policy precedence, decided in one place.
//
// An allowed entry and a blocked entry can both match the same path, and which
// one wins used to be answered twice in this file with two different answers.
// The capabilities layer let ANY allowed entry cancel EVERY blocked entry; the
// agent-role overlay applied its blocked list first and unconditionally.
//
// The capabilities answer was the wrong one. Its comment read "specific allow
// beats broad deny", but nothing compared specificity, so allowed_paths ["."]
// cancelled a blocked entry naming a single file. That silently voided
// addGovernanceProtectedPaths(), the mechanism that stops a NAAb program from
// rewriting its own govern.json: measured, a project allowing "." could read
// its govern.json, and the same config with allowed_paths empty could not.
//
// The rule is now longest matching prefix wins, and a tie denies. A blocked
// entry naming a file beats an allowed entry naming its directory, while the
// documented "allowed ./data beats blocked /" pattern still works because
// ./data resolves to the longer prefix.
//
// The agent-role overlay keeps deny-first, which is strictly stricter than
// longest-prefix. That asymmetry is deliberate: a role narrows the project
// policy and must never widen it. It is expressed here as a mode rather than
// left to the order in which two loops happen to be written.
// ---------------------------------------------------------------------------

enum class PathPrecedence {
    LongestPrefixWins,  // capabilities.filesystem
    DenyWins,           // agents.<name> overlay
};

struct PathMatch {
    bool matched = false;
    std::string rule;        // the configured entry that matched
    std::size_t specificity = 0;  // length of that entry once resolved
};

struct PathVerdict {
    enum class Result { Allow, NotAllowlisted, Blocked };
    Result result = Result::Allow;
    std::string rule;  // the blocked entry, when result is Blocked
};

// V-GOV-022: prefix match with a directory boundary, so /data/safe does not
// match /data/safe_malicious.
inline bool pathPrefixMatch(const std::string& path, const std::string& prefix) {
    // An empty entry names no path, so it matches nothing.
    //
    // This guard is not hypothetical: weakly_canonical("") resolves to "" here,
    // so a `""` in either list reached prefix.back() below, which is undefined
    // on an empty string. Measured on this platform the UB read as "matches
    // everything" -- allowed_paths [""] granted every path and blocked_paths
    // [""] denied every path. Defining it costs one direction: blocked_paths
    // [""] no longer blocks everything. That was never a specified behaviour to
    // rely on, and no reader of a config writes an empty string meaning "all".
    if (prefix.empty()) return false;
    if (path.find(prefix) != 0) return false;
    return path.size() == prefix.size() ||
           prefix.back() == '/' ||
           path[prefix.size()] == '/';
}

inline PathMatch longestPathMatch(const std::string& canonical_path,
                           const std::vector<std::string>& list,
                           const std::function<std::string(const std::string&)>& resolve) {
    PathMatch best;
    for (const auto& entry : list) {
        const std::string resolved = resolve(entry);
        if (!pathPrefixMatch(canonical_path, resolved)) continue;
        if (best.matched && resolved.size() <= best.specificity) continue;
        best.matched = true;
        best.rule = entry;
        best.specificity = resolved.size();
    }
    return best;
}

inline PathVerdict decidePathAccess(const std::string& canonical_path,
                             const std::vector<std::string>& allowed,
                             const std::vector<std::string>& blocked,
                             PathPrecedence precedence,
                             const std::function<std::string(const std::string&)>& resolve) {
    const PathMatch allow_match = longestPathMatch(canonical_path, allowed, resolve);
    const PathMatch block_match = longestPathMatch(canonical_path, blocked, resolve);

    if (precedence == PathPrecedence::DenyWins) {
        if (block_match.matched) return {PathVerdict::Result::Blocked, block_match.rule};
        if (!allowed.empty() && !allow_match.matched)
            return {PathVerdict::Result::NotAllowlisted, ""};
        return {PathVerdict::Result::Allow, ""};
    }

    // A non-empty allowed list is an allowlist: no match is a denial whatever
    // the blocked list says.
    if (!allowed.empty() && !allow_match.matched)
        return {PathVerdict::Result::NotAllowlisted, ""};

    // >= so that an equally specific blocked entry wins. Ties deny.
    if (block_match.matched &&
        (!allow_match.matched || block_match.specificity >= allow_match.specificity))
        return {PathVerdict::Result::Blocked, block_match.rule};

    return {PathVerdict::Result::Allow, ""};
}


}  // namespace governance
}  // namespace naab
