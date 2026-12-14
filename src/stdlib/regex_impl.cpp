//
// NAAb Standard Library - Regex Module
// Complete implementation with 12 regex functions
// Now with ReDoS protection via SafeRegex
//

#include "naab/stdlib_new_modules.h"
#include "naab/interpreter.h"
#include "naab/utils/string_utils.h"
#include "naab/safe_regex.h"
#include <regex>
#include "naab/rx.h"
#include <string>
#include <vector>
#include <sstream>
#include <unordered_set>

namespace naab {
namespace stdlib {

// Forward declarations
static std::string getString(const interpreter::NaabVal& val);
static interpreter::NaabVal makeString(const std::string& s);
static interpreter::NaabVal makeBool(bool b);
static interpreter::NaabVal makeArray(const std::vector<interpreter::NaabVal>& arr);
static interpreter::NaabVal makeStringArray(const std::vector<std::string>& arr);
static interpreter::NaabVal makeNull();

bool RegexModule::hasFunction(const std::string& name) const {
    static const std::unordered_set<std::string> functions = {
        "matches", "search", "find", "find_all", "replace", "replace_first",
        "split", "groups", "find_groups", "escape", "is_valid", "compile_pattern"
    };
    return functions.count(name) > 0;
}

interpreter::NaabVal RegexModule::call(
    const std::string& function_name,
    std::vector<interpreter::NaabVal>& args) {

    // Function 1: matches - Full string match
    // Renamed from "match" to avoid keyword conflict
    // Now with ReDoS protection
    if (function_name == "matches") {
        if (args.size() != 2) {
            throw std::runtime_error("matches() takes exactly 2 arguments (text, pattern)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);

        auto& safe_regex = regex_safety::getGlobalSafeRegex();
        bool result = safe_regex.safeMatch(text, pattern);
        return makeBool(result);
    }

    // Function 2: search - Partial match
    // Now with ReDoS protection
    if (function_name == "search") {
        if (args.size() != 2) {
            throw std::runtime_error("search() takes exactly 2 arguments (text, pattern)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);

        auto& safe_regex = regex_safety::getGlobalSafeRegex();
        bool result = safe_regex.safeSearch(text, pattern);
        return makeBool(result);
    }

    // Function 3: find - Find first match
    // Now with ReDoS protection
    if (function_name == "find") {
        if (args.size() != 2) {
            throw std::runtime_error("find() takes exactly 2 arguments (text, pattern)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);

        auto& safe_regex = regex_safety::getGlobalSafeRegex();
        naab::rx::smatch match;
        bool found = safe_regex.safeSearch(text, pattern, match);
        if (found) {
            return makeString(match.str(0));
        }
        return makeNull();
    }

    // Function 4: find_all - Find all matches
    // Now with ReDoS protection and match limit
    if (function_name == "find_all") {
        if (args.size() != 2) {
            throw std::runtime_error("find_all() takes exactly 2 arguments (text, pattern)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);

        auto& safe_regex = regex_safety::getGlobalSafeRegex();
        std::vector<std::string> matches = safe_regex.safeFindAll(text, pattern);
        return makeStringArray(matches);
    }

    // Function 5: replace - Replace all matches
    // Now with ReDoS protection
    if (function_name == "replace") {
        if (args.size() != 3) {
            throw std::runtime_error("replace() takes exactly 3 arguments (text, pattern, replacement)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);
        std::string replacement = getString(args[2]);

        auto& safe_regex = regex_safety::getGlobalSafeRegex();
        std::string result = safe_regex.safeReplace(text, pattern, replacement,
                                                     std::chrono::milliseconds(0), true);
        return makeString(result);
    }

    // Function 6: replace_first - Replace first match
    // Now with ReDoS protection
    if (function_name == "replace_first") {
        if (args.size() != 3) {
            throw std::runtime_error("replace_first() takes exactly 3 arguments (text, pattern, replacement)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);
        std::string replacement = getString(args[2]);

        auto& safe_regex = regex_safety::getGlobalSafeRegex();
        std::string result = safe_regex.safeReplace(text, pattern, replacement,
                                                     std::chrono::milliseconds(0), false);
        return makeString(result);
    }

    // Function 7: split - Split by regex
    if (function_name == "split") {
        if (args.size() != 2) {
            throw std::runtime_error("split() takes exactly 2 arguments (text, pattern)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);

        // V-DOS-012: Use SafeRegex for ReDoS protection
        try {
            auto& safe_regex = regex_safety::getGlobalSafeRegex();
            std::vector<std::string> parts;
            std::string remaining = text;
            naab::rx::smatch match;
            while (safe_regex.safeSearch(remaining, pattern, match)) {
                parts.push_back(match.prefix().str());
                remaining = match.suffix().str();
                if (match[0].length() == 0) {
                    // Zero-length match: take one char to avoid infinite loop
                    if (!remaining.empty()) {
                        parts.push_back(remaining.substr(0, 1));
                        remaining = remaining.substr(1);
                    } else {
                        break;
                    }
                }
            }
            parts.push_back(remaining);
            return makeStringArray(parts);
        } catch (const std::regex_error& e) {
            throw std::runtime_error("Invalid regex pattern: " + std::string(e.what()));
        }
    }

    // Function 8: groups - Get capture groups from first match
    if (function_name == "groups") {
        if (args.size() != 2) {
            throw std::runtime_error("groups() takes exactly 2 arguments (text, pattern)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);

        // V-DOS-012: Use SafeRegex for ReDoS protection
        try {
            auto& safe_regex = regex_safety::getGlobalSafeRegex();
            naab::rx::smatch match;
            if (safe_regex.safeSearch(text, pattern, match)) {
                std::vector<std::string> groups;
                for (size_t i = 0; i < match.size(); ++i) {
                    groups.push_back(match[i].str());
                }
                return makeStringArray(groups);
            }
            return makeStringArray({});
        } catch (const std::regex_error& e) {
            throw std::runtime_error("Invalid regex pattern: " + std::string(e.what()));
        }
    }

    // Function 9: find_groups - Get capture groups from all matches
    if (function_name == "find_groups") {
        if (args.size() != 2) {
            throw std::runtime_error("find_groups() takes exactly 2 arguments (text, pattern)");
        }
        std::string text = getString(args[0]);
        std::string pattern = getString(args[1]);

        // V-DOS-012: Use SafeRegex for ReDoS protection
        try {
            auto& safe_regex = regex_safety::getGlobalSafeRegex();
            std::vector<interpreter::NaabVal> all_groups;
            std::string remaining = text;
            naab::rx::smatch match;
            while (safe_regex.safeSearch(remaining, pattern, match)) {
                std::vector<std::string> groups;
                for (size_t j = 0; j < match.size(); ++j) {
                    groups.push_back(match[j].str());
                }
                all_groups.push_back(makeStringArray(groups));
                if (match[0].length() == 0) {
                    if (!remaining.empty()) remaining = remaining.substr(1);
                    else break;
                } else {
                    remaining = match.suffix().str();
                }
            }
            return makeArray(all_groups);
        } catch (const std::regex_error& e) {
            throw std::runtime_error("Invalid regex pattern: " + std::string(e.what()));
        }
    }

    // Function 10: escape - Escape regex special characters
    if (function_name == "escape") {
        if (args.size() != 1) {
            throw std::runtime_error("escape() takes exactly 1 argument");
        }
        std::string text = getString(args[0]);
        std::string escaped;

        static const std::string special_chars = R"(\.^$*+?{}[]()|\)";
        for (char c : text) {
            if (special_chars.find(c) != std::string::npos) {
                escaped += '\\';
            }
            escaped += c;
        }

        return makeString(escaped);
    }

    // Function 11: is_valid - Check if regex pattern is valid
    if (function_name == "is_valid") {
        if (args.size() != 1) {
            throw std::runtime_error("is_valid() takes exactly 1 argument");
        }
        std::string pattern = getString(args[0]);

        // V-DOS-012: Use SafeRegex analyzePattern for ReDoS check + syntax validation
        try {
            auto& safe_regex = regex_safety::getGlobalSafeRegex();
            safe_regex.analyzePattern(pattern);
            naab::rx::regex re(pattern);  // Validate syntax
            (void)re;
            return makeBool(true);
        } catch (const naab::rx::resource_error&) {
            throw;  // a scan that did not finish decided nothing (A89)
        } catch (...) {
            return makeBool(false);
        }
    }

    // Function 12: compile_pattern - Validate and return pattern (no-op in C++)
    if (function_name == "compile_pattern") {
        if (args.size() != 1) {
            throw std::runtime_error("compile_pattern() takes exactly 1 argument");
        }
        std::string pattern = getString(args[0]);

        // V-DOS-012: Use SafeRegex analyzePattern for ReDoS protection, then
        // compile it as is_valid() does. It used to analyze only and catch
        // std::regex_error, which the engine's matcher (naab::rx, A89) does not
        // throw, so an invalid pattern came back as valid (A312).
        try {
            auto& safe_regex = regex_safety::getGlobalSafeRegex();
            safe_regex.analyzePattern(pattern);
            naab::rx::regex re(pattern);
            (void)re;
            return makeString(pattern);
        } catch (const naab::rx::resource_error&) {
            throw;  // a scan that did not finish decided nothing (A89)
        } catch (const std::exception& e) {
            throw std::runtime_error("Invalid regex pattern: " + std::string(e.what()));
        }
    }

    // Common LLM mistakes
    if (function_name == "match") {
        throw std::runtime_error(
            "Unknown regex function: " + function_name + "\n\n"
            "  Did you mean: regex.matches() (full match) or regex.search() (partial match)?\n\n"
            "  regex.matches(str, pattern) — true only if ENTIRE string matches\n"
            "  regex.search(str, pattern)  — true if pattern found anywhere\n"
        );
    }
    if (function_name == "test") {
        throw std::runtime_error(
            "Unknown regex function: " + function_name + "\n\n"
            "  Did you mean: regex.matches() or regex.search()?\n"
            "  NAAb uses 'matches' (full) or 'search' (partial), not 'test'.\n"
        );
    }
    if (function_name == "findAll" || function_name == "find_all_matches" || function_name == "match_all") {
        throw std::runtime_error(
            "Unknown regex function: " + function_name + "\n\n"
            "  Did you mean: regex.find_all()? NAAb uses snake_case.\n"
        );
    }
    if (function_name == "replaceAll" || function_name == "replace_all") {
        throw std::runtime_error(
            "Unknown regex function: " + function_name + "\n\n"
            "  Did you mean: regex.replace()? It replaces all matches by default.\n"
        );
    }

    // Fuzzy matching for typos
    static const std::vector<std::string> FUNCTIONS = {
        "matches", "search", "find", "find_all", "replace", "replace_first",
        "split", "groups", "find_groups", "escape", "is_valid", "compile_pattern"
    };
    auto similar = naab::utils::findSimilar(function_name, FUNCTIONS);
    std::string suggestion = naab::utils::formatSuggestions(function_name, similar);

    std::ostringstream oss;
    oss << "Unknown regex function: " << function_name << suggestion
        << "\n\n  Available: ";
    for (size_t i = 0; i < FUNCTIONS.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << FUNCTIONS[i];
    }
    throw std::runtime_error(oss.str());
}

// Helper functions
static std::string getString(const interpreter::NaabVal& val) {
    if (!val.isString()) throw std::runtime_error("Expected string value");
    return val.asString();
}

static interpreter::NaabVal makeString(const std::string& s) {
    return interpreter::NaabVal::makeString(s);
}

static interpreter::NaabVal makeBool(bool b) {
    return interpreter::NaabVal::makeBool(b);
}

static interpreter::NaabVal makeArray(const std::vector<interpreter::NaabVal>& arr) {
    return interpreter::NaabVal::makeList(arr);
}

static interpreter::NaabVal makeStringArray(const std::vector<std::string>& arr) {
    std::vector<interpreter::NaabVal> elements;
    for (const auto& s : arr) {
        elements.push_back(interpreter::NaabVal::makeString(s));
    }
    return interpreter::NaabVal::makeList(std::move(elements));
}

static interpreter::NaabVal makeNull() {
    return interpreter::NaabVal::makeNull();
}

} // namespace stdlib
} // namespace naab
