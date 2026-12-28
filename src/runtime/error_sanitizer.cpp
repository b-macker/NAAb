// NAAb Error Sanitizer Implementation
// Week 5, Task 5.2: Error Message Scrubbing

#include "naab/error_sanitizer.h"
#include "naab/rx.h"
#include <fmt/core.h>
#include <algorithm>
#include <filesystem>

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

std::string ErrorSanitizer::sanitizeFilePaths(const std::string& msg) {
    std::string sanitized = msg;

    // If project root is set, make paths relative
    if (!project_root_.empty()) {
        size_t pos = 0;
        while ((pos = sanitized.find(project_root_, pos)) != std::string::npos) {
            sanitized.replace(pos, project_root_.length(), "");
            pos += 1;  // Move past the replacement
        }
    }

    // Remove common absolute path prefixes
    std::vector<std::string> prefixes = {
        "/home/",
        "/usr/",
        "C:\\Users\\",
        "C:\\Program Files\\",
        "/data/data/",  // Android paths
    };

    // libc++ (Termux/Android) does not support the lambda overload of naab::rx::regex_replace
    // (that is a libstdc++ extension). Use a manual search-and-replace loop instead.
    // Also escape backslashes in the prefix literal before embedding it in a regex —
    // "C:\Users\" fed raw to naab::rx::regex produces \U and \P which are invalid ECMAScript
    // escapes and throw std::regex_error on libc++.
    auto escapeForRegex = [](const std::string& s) {
        std::string out;
        out.reserve(s.size() * 2);
        for (char c : s) {
            if (c == '\\' || c == '.' || c == '^' || c == '$' || c == '*' ||
                c == '+' || c == '?' || c == '(' || c == ')' || c == '[' ||
                c == ']' || c == '{' || c == '}' || c == '|') {
                out += '\\';
            }
            out += c;
        }
        return out;
    };

    for (const auto& prefix : prefixes) {
        naab::rx::regex prefix_pattern(escapeForRegex(prefix) + R"([^\s:]+)");
        std::string result;
        result.reserve(sanitized.size());
        auto it = sanitized.cbegin();
        naab::rx::smatch m;
        while (naab::rx::regex_search(it, sanitized.cend(), m, prefix_pattern)) {
            result.append(it, m[0].first);  // text before the match
            // Keep only the last 2-3 path components of the matched path
            std::filesystem::path fs_path(m[0].str());
            std::filesystem::path relative_path;
            int components = 0;
            for (auto pit = fs_path.end(); pit != fs_path.begin() && components < 3; --pit) {
                if (pit != fs_path.end()) {
                    // Nothing to join the last one to: "name" / "" is "name/".
                    relative_path = components == 0 ? *pit : *pit / relative_path;
                    components++;
                }
            }
            // Written as it was: on Windows string() would turn the '/' in a
            // program's own line into a backslash (A393).
            result += m[0].str().find('\\') == std::string::npos ? relative_path.generic_string()
                                                                  : relative_path.string();
            it = m[0].second;  // advance past the match
        }
        result.append(it, sanitized.cend());  // remaining text
        sanitized = std::move(result);
    }

    return sanitized;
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
