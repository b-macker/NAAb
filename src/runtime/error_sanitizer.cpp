// NAAb Error Sanitizer Implementation
// Week 5, Task 5.2: Error Message Scrubbing

#include "naab/error_sanitizer.h"
#include "naab/rx.h"
#include <fmt/core.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <vector>

namespace naab {
namespace error {

// Static member initialization
SanitizationMode ErrorSanitizer::mode_ = SanitizationMode::PRODUCTION;
std::string ErrorSanitizer::project_root_ = "";

const std::vector<naab::rx::regex> ErrorSanitizer::sensitive_patterns_ = {
    naab::rx::regex(patterns::API_KEY, naab::rx::regex::icase),
    naab::rx::regex(patterns::EMAIL),
    naab::rx::regex(patterns::CREDIT_CARD),
    naab::rx::regex(patterns::MEMORY_ADDRESS),
    // QUOTED_VALUE is a keyword pattern, not a secret's shape: redactValues()
    // applies it with the other generic value patterns (A39(a)).
    naab::rx::regex(patterns::IP_ADDRESS),  // V-ERR-001: was defined in header but never added
};

// ============================================================================
// Main Sanitization
// ============================================================================

std::string ErrorSanitizer::sanitize(
    const std::string& error_msg,
    SanitizationMode mode
) {
    if (mode == SanitizationMode::DEVELOPMENT) {
        // In development, show everything
        return error_msg;
    }

    std::string sanitized = error_msg;

    // Apply sanitization steps
    sanitized = sanitizeFilePaths(sanitized);
    sanitized = sanitizeAddresses(sanitized);

    if (mode == SanitizationMode::PRODUCTION) {
        sanitized = redactValues(sanitized, mode);
        sanitized = sanitizeTypeNames(sanitized);
    } else if (mode == SanitizationMode::MINIMAL) {
        sanitized = redactValues(sanitized, mode);
        sanitized = sanitizeTypeNames(sanitized);

        // In strict mode, also remove line numbers and column numbers
        // to prevent information leakage about code structure
        naab::rx::regex line_col_pattern(R"(:(\d+):(\d+))");
        sanitized = naab::rx::regex_replace(sanitized, line_col_pattern, ":<line>:<col>");
    }

    return sanitized;
}

// ============================================================================
// Stack Trace Sanitization
// ============================================================================

std::string ErrorSanitizer::sanitizeStackTrace(
    const std::string& stack_trace,
    SanitizationMode mode
) {
    if (mode == SanitizationMode::DEVELOPMENT) {
        return stack_trace;
    }

    std::string sanitized = stack_trace;

    // Remove absolute paths
    sanitized = sanitizeFilePaths(sanitized);

    // Remove memory addresses
    sanitized = sanitizeAddresses(sanitized);

    // Remove internal function names in strict mode
    if (mode == SanitizationMode::MINIMAL) {
        // Replace internal namespace prefixes
        naab::rx::regex internal_ns(R"(naab::(?:interpreter|parser|lexer|internal)::)");
        sanitized = naab::rx::regex_replace(sanitized, internal_ns, "");

        // Remove template parameters
        naab::rx::regex template_params(R"(<[^>]+>)");
        sanitized = naab::rx::regex_replace(sanitized, template_params, "<...>");
    }

    return sanitized;
}

// ============================================================================
// Value Redaction
// ============================================================================

std::string ErrorSanitizer::redactValues(
    const std::string& msg,
    SanitizationMode mode
) {
    if (mode == SanitizationMode::DEVELOPMENT) {
        return msg;
    }

    // A39(a): the engine's own help keeps its text. A value pattern
    // (`name = "value"`, `key: 'value'`) rewrote the fix an error message
    // teaches -- an example's `let msg = "Hello " + name` read
    // `let msg = <redacted> + name`, and a HARD block's rule read
    // `Rule: code_quality.no_placeholders = <redacted>`. The generic value
    // patterns are skipped in a "Help:" or "Example:" section (to the next
    // blank line) and on the "Rule:" line; the secret shapes
    // (sensitive_patterns_: API keys, emails, card numbers, addresses) still
    // apply to every line, so a program that writes "Help:" into its own
    // message cannot carry a key-shaped value past this.
    static const naab::rx::regex quoted_value(patterns::QUOTED_VALUE, naab::rx::regex::icase);
    // V-ERR-001: expanded keyword list to match sensitive key names; icase for Token/TOKEN/etc.
    static const naab::rx::regex value_pattern(
        R"((value|content|data|token|key|secret|pass|password|auth|authorization|bearer|apikey|api_key|credential|access_token|refresh_token)['"]?\s*[:=]\s*['"]([^'"]+)['"])",
        naab::rx::regex::icase);
    static const naab::rx::regex assignment_pattern(R"(([a-zA-Z_][a-zA-Z0-9_]*)\s*=\s*['"]([^'"]+)['"])");

    std::string redacted;
    redacted.reserve(msg.size());
    bool in_engine_section = false;
    size_t start = 0;
    while (start <= msg.size()) {
        size_t nl = msg.find('\n', start);
        const bool last = (nl == std::string::npos);
        std::string line = msg.substr(start, last ? std::string::npos : nl - start);
        const size_t a = line.find_first_not_of(" \t\r");
        const std::string trimmed = a == std::string::npos ? "" : line.substr(a);
        if (trimmed.empty()) in_engine_section = false;
        if (trimmed == "Help:" || trimmed == "Example:") in_engine_section = true;
        const bool engine_line = in_engine_section ||
            line.compare(0, 8, "  Rule: ") == 0;

        for (const auto& pattern : sensitive_patterns_) {
            line = redactPattern(line, pattern);
        }
        if (!engine_line) {
            line = redactPattern(line, quoted_value);
            line = naab::rx::regex_replace(line, value_pattern, "$1: <redacted>");
            line = naab::rx::regex_replace(line, assignment_pattern, "$1 = <redacted>");
        }
        redacted += line;
        if (last) break;
        redacted += '\n';
        start = nl + 1;
    }
    return redacted;
}

// ============================================================================
// File Path Sanitization
// ============================================================================

// A path that has one of these folders in it is shown as its last three parts, and
// the whole path is what is shortened, wherever in it the folder is (A408). Only the
// part from "/home/" on used to be, and what was left stood against what came before:
// "/tmp/X/home/ann/shop/a.naab" read "/tmp/Xann/shop/a.naab", a path that never was.
// No part is shown that was not shown then: what follows the folder is cut to the same
// three parts, and what precedes it can only go
// (tests/unit/path_shortening_test.cpp holds the two against each other).

namespace {

constexpr const char* kSpace = " \t\n\f\r";

bool isSpace(char c) { return std::strchr(kSpace, c) != nullptr && c != '\0'; }

constexpr const char* kWindowsFolders[] = {"C:\\Users\\", "C:\\Program Files\\"};
constexpr const char* kFolders[] = {"/home/", "/usr/", "/data/data/" /* Android */};

bool isSeparator(char c) {
#ifdef _WIN32
    if (c == '\\') return true;
#endif
    return c == '/';
}

// Where the path begins that has a home or system folder at `at`. Not before `floor`,
// where the last one ended. A web address begins after its host: `web` says so.
size_t beginOfPath(const std::string& text, size_t at, size_t floor, bool& web) {
    web = false;
    if (text[at] != '/') return at;   // C:\ is where one begins

    size_t word = at;
    while (word > floor && !isSpace(text[word - 1])) --word;
    for (size_t i = at; i > word; --i) {
        if (text.compare(i, 3, "://") != 0) continue;
        web = true;
        return text.find('/', i + 3);   // there is one: the folder ends with it
    }

    size_t token = at;
    while (token > word && text[token - 1] != ':') --token;
    // The latest place where it can begin: after a mark that text puts before a path,
    // when a path begins there. A folder's name can hold such a mark too.
    size_t begin = token;
    bool only_marks = true;
    for (size_t i = token; i < at; ++i) {
        if (!std::strchr("\"'`(<[{=,;|", text[i])) { only_marks = false; continue; }
        if (only_marks || std::strchr("/.~", text[i + 1])) begin = i + 1;
    }
    // D:/work/home/...
    if (begin == token && token >= word + 2 && isSeparator(text[token]) &&
        std::isalpha(static_cast<unsigned char>(text[token - 2])) &&
        (token - 2 == word || !std::isalnum(static_cast<unsigned char>(text[token - 3]))))
        begin = token - 2;
    return begin;
}

// Whether a path as Windows writes them, text[at..end), has another one against it:
// one of this system's, before or in it, or a second of Windows'. Nobody can say then
// where which begins, so nothing of them is shown.
bool isMixed(const std::string& text, size_t& at, size_t end, size_t floor) {
    size_t token = at;
    while (token > floor && !isSpace(text[token - 1]) && text[token - 1] != ':') --token;
    const std::string word = text.substr(token, end - token);
    size_t first = std::string::npos;
    for (const char* folder : kFolders) first = std::min(first, word.find(folder));
#ifdef _WIN32
    if (first > at - token) first = std::string::npos;   // C:\Users\ann\web/home/a.js is one path here
#endif
    for (const char* folder : kWindowsFolders) first = std::min(first, word.find(folder, at - token + 1));
    if (first == std::string::npos) return false;
    if (token + first < at) {
        bool web = false;
        at = beginOfPath(text, token + first, floor, web);
    }
    return true;
}

// The last three parts of a path, or all when it has fewer. The root is not one of
// them, and neither is a drive.
std::string lastParts(const std::string& path, size_t& count) {
    std::vector<std::string> parts;
    size_t from = path.size() > 1 && path[1] == ':' ? 2 : 0;
#ifndef _WIN32
    // "C:\Users\ann\x" is no path here: one name without a '/', which was never shown.
    if (from == 2 && path[2] == '\\') from = std::min(path.find('/'), path.size());
#endif
    std::string part;
    for (size_t i = from; i < path.size(); ++i) {
        if (!isSeparator(path[i])) { part += path[i]; continue; }
        if (!part.empty()) parts.push_back(std::move(part));
        part.clear();
        if (i + 1 == path.size()) parts.emplace_back();   // "a/b/" ends with an empty one
    }
    if (!part.empty()) parts.push_back(std::move(part));

    // Written as it was: on Windows a '/' in a program's own line stays one (A393).
    const char joint = path.find('\\') == std::string::npos ? '/' : isSeparator('\\') ? '\\' : '/';
    count = parts.size();
    std::string shown;
    const size_t first = count > 3 ? count - 3 : 0;
    for (size_t i = first; i < count; ++i) {
        if (i > first) shown += joint;
        shown += parts[i];
    }
    return shown;
}

// One time through the text, for the paths with one of these folders in them.
template <size_t N>
std::string shortenPaths(const std::string& text, const char* const (&folders)[N]) {
    std::string out;
    out.reserve(text.size());
    size_t done = 0;   // what of `text` is in `out`
    for (size_t at = 0; at < text.size(); ++at) {
        size_t folder = 0;
        for (const char* f : folders) {
            if (text[at] == f[0] && text.compare(at, std::strlen(f), f) == 0) folder = std::strlen(f);
        }
        if (folder == 0) continue;
        size_t end = at + folder;
        for (; end < text.size() && !isSpace(text[end]) && text[end] != ':'; ++end) {
            // Another one of Windows' in the same word ends neither.
            for (const char* f : kWindowsFolders)
                if (text[at] == 'C' && text.compare(end, std::strlen(f), f) == 0) end += std::strlen(f) - 1;
        }
        if (end == at + folder) continue;   // "/home/" alone

        bool web = false;
        size_t begin = beginOfPath(text, at, done, web);
        size_t parts = 0;
        std::string shown = lastParts(text.substr(begin, end - begin), parts);
        if (text[at] == 'C' && isMixed(text, begin, end, done)) shown = "...";
        out.append(text, done, begin - done);
        if (!web) out += shown;
        else out += parts > 3 ? "/.../" + shown : text.substr(begin, end - begin);
        done = end;
        at = end - 1;
    }
    out.append(text, done, std::string::npos);
    return out;
}

}  // namespace

std::string ErrorSanitizer::sanitizeFilePaths(const std::string& msg) {
    std::string text = msg;

    // If project root is set, make paths relative
    if (!project_root_.empty()) {
        size_t pos = 0;
        while ((pos = text.find(project_root_, pos)) != std::string::npos) {
            text.replace(pos, project_root_.length(), "");
            pos += 1;  // Move past the replacement
        }
    }

    // Until nothing changes: what is left can hold such a folder still when both ways
    // to write a path were mixed in one, and a text shortened twice has to stay the
    // same (a record's hash is that of the shortened text).
    for (;;) {
        std::string next = shortenPaths(text, kWindowsFolders);
        next = shortenPaths(next, kFolders);
        if (next == text) return text;
        text = std::move(next);
    }
}

// ============================================================================
// Address Sanitization
// ============================================================================

std::string ErrorSanitizer::sanitizeAddresses(const std::string& msg) {
    // Replace memory addresses (0x...) with <address>
    naab::rx::regex addr_pattern(R"(0x[0-9a-fA-F]{8,16})");
    return naab::rx::regex_replace(msg, addr_pattern, "<address>");
}

// ============================================================================
// Type Name Sanitization
// ============================================================================

std::string ErrorSanitizer::sanitizeTypeNames(const std::string& msg) {
    std::string sanitized = msg;

    // Remove std:: prefix
    naab::rx::regex std_prefix(R"(std::)");
    sanitized = naab::rx::regex_replace(sanitized, std_prefix, "");

    // Remove naab:: prefix
    naab::rx::regex naab_prefix(R"(naab::(?:interpreter|parser|lexer|runtime)::)");
    sanitized = naab::rx::regex_replace(sanitized, naab_prefix, "");

    // Simplify shared_ptr<T> to T
    naab::rx::regex shared_ptr_pattern(R"(shared_ptr<([^>]+)>)");
    sanitized = naab::rx::regex_replace(sanitized, shared_ptr_pattern, "$1");

    // Simplify vector<T> to [T]
    naab::rx::regex vector_pattern(R"(vector<([^>]+)>)");
    sanitized = naab::rx::regex_replace(sanitized, vector_pattern, "[$1]");

    // Remove template parameters for complex types
    naab::rx::regex complex_template(R"(([a-zA-Z_][a-zA-Z0-9_]*)<[^>]*<[^>]*>[^>]*>)");
    sanitized = naab::rx::regex_replace(sanitized, complex_template, "$1<...>");

    return sanitized;
}

// ============================================================================
// Sensitive Info Detection
// ============================================================================

std::vector<std::string> ErrorSanitizer::detectSensitiveInfo(const std::string& msg) {
    std::vector<std::string> findings;

    // Check for API keys/tokens
    naab::rx::regex api_key_pattern(patterns::API_KEY, naab::rx::regex::icase);
    if (naab::rx::regex_search(msg, api_key_pattern)) {
        findings.push_back("Potential API key or token");
    }

    // Check for email addresses
    naab::rx::regex email_pattern(patterns::EMAIL);
    if (naab::rx::regex_search(msg, email_pattern)) {
        findings.push_back("Email address");
    }

    // Check for credit card numbers
    naab::rx::regex cc_pattern(patterns::CREDIT_CARD);
    if (naab::rx::regex_search(msg, cc_pattern)) {
        findings.push_back("Potential credit card number");
    }

    // Check for IP addresses
    naab::rx::regex ip_pattern(patterns::IP_ADDRESS);
    if (naab::rx::regex_search(msg, ip_pattern)) {
        findings.push_back("IP address");
    }

    // Check for absolute paths
    naab::rx::regex path_pattern(patterns::ABSOLUTE_PATH);
    if (naab::rx::regex_search(msg, path_pattern)) {
        findings.push_back("Absolute file path");
    }

    // Check for memory addresses
    naab::rx::regex addr_pattern(patterns::MEMORY_ADDRESS);
    if (naab::rx::regex_search(msg, addr_pattern)) {
        findings.push_back("Memory address");
    }

    return findings;
}

// ============================================================================
// Mode Management
// ============================================================================

void ErrorSanitizer::setMode(SanitizationMode mode) {
    mode_ = mode;
}

SanitizationMode ErrorSanitizer::getMode() {
    return mode_;
}

void ErrorSanitizer::setProjectRoot(const std::string& root) {
    project_root_ = root;
}

// ============================================================================
// Helper Functions
// ============================================================================

std::string ErrorSanitizer::makePathRelative(const std::string& path) {
    if (project_root_.empty()) {
        return path;
    }

    if (path.find(project_root_) == 0) {
        return path.substr(project_root_.length());
    }

    return path;
}

std::string ErrorSanitizer::redactPattern(
    const std::string& text,
    const naab::rx::regex& pattern
) {
    return naab::rx::regex_replace(text, pattern, "<redacted>");
}

} // namespace error
} // namespace naab
