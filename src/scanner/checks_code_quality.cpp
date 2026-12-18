// NAAb Scanner — Code Quality Checks (18 checks)
// Port from naab-q/src/checks/code_quality.naab

#include "naab/scanner.h"
#include <regex>
#include "naab/rx.h"
#include <sstream>
#include <functional>
#include <unordered_set>
#include <unordered_map>
#include <algorithm>
#include <fmt/core.h>
#include <cmath>

namespace naab {
namespace scanner {

static inline std::string cq_trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r");
    return s.substr(start, end - start + 1);
}

static inline int cq_indent(const std::string& s) {
    size_t first = s.find_first_not_of(" \t");
    return (first != std::string::npos) ? static_cast<int>(first) : 0;
}

static inline bool cq_startsWith(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

// Detect NAAb main{} lines
static std::unordered_set<size_t> detectMainLines(const std::vector<std::string>& lines,
                                                    const std::string& language) {
    std::unordered_set<size_t> main_lines;
    if (language != "naab") return main_lines;

    bool in_main = false;
    int main_depth = 0;
    static const naab::rx::regex main_pat(R"(^main\s*\{)");

    for (size_t i = 0; i < lines.size(); ++i) {
        std::string sl = cq_trim(lines[i]);
        if (!in_main) {
            if (naab::rx::regex_search(sl, main_pat) ||
                (sl == "main" && i + 1 < lines.size() && cq_trim(lines[i + 1])[0] == '{')) {
                in_main = true;
                int opens = 0, closes = 0;
                for (char c : sl) { if (c == '{') opens++; if (c == '}') closes++; }
                main_depth = opens - closes;
            }
        } else {
            int opens = 0, closes = 0;
            for (char c : sl) { if (c == '{') opens++; if (c == '}') closes++; }
            main_depth += opens - closes;
            main_lines.insert(i);
            if (main_depth <= 0) in_main = false;
        }
    }
    return main_lines;
}

void ScannerEngine::checkCodeQuality(const std::string& filepath,
                                      const std::vector<std::string>& lines,
                                      const std::string& language,
                                      std::vector<Issue>& issues) const {
    const std::string CAT = "code_quality";
    auto main_lines = detectMainLines(lines, language);
    auto test_lines = ScannerEngine::detectTestFuncLines(lines, language);

    // 1. empty_catch
    if (isEnabled(CAT, "empty_catch")) {
        static const naab::rx::regex except_pass(R"(^except\s*.*:\s*pass\s*$)");
        static const naab::rx::regex except_bare(R"(^except\s*.*:\s*$)");
        static const naab::rx::regex catch_empty(R"(^(?:\}\s*)?catch\s*\([^)]*\)\s*\{\s*\}\s*$)");

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            if (naab::rx::regex_match(s, except_pass)) {
                addIssue(issues, filepath, i + 1, "empty_catch", CAT,
                         "Empty except block swallows exception", s, "Handle the error or log it");
            } else if (naab::rx::regex_match(s, except_bare) && i + 1 < lines.size()) {
                std::string nxt = cq_trim(lines[i + 1]);
                if (nxt == "pass") {
                    bool has_more = false;
                    if (i + 2 < lines.size()) {
                        std::string nxt2 = lines[i + 2];
                        int indent_except = cq_indent(lines[i]);
                        int indent_nxt2 = cq_indent(nxt2);
                        if (cq_trim(nxt2).size() > 0 && indent_nxt2 > indent_except) {
                            has_more = true;
                        }
                    }
                    if (!has_more) {
                        addIssue(issues, filepath, i + 1, "empty_catch", CAT,
                                 "Empty except block swallows exception", s, "Handle the error or log it");
                    }
                }
            }
            if (naab::rx::regex_match(s, catch_empty)) {
                addIssue(issues, filepath, i + 1, "empty_catch", CAT,
                         "Empty catch block swallows exception", s, "Handle the error or log it");
            }
        }

        // Fix B: Multi-line catch with trivial/no-op body
        {
            static const naab::rx::regex catch_open(R"((?:^|\}\s*)catch\s*\([^)]*\)\s*\{)");
            static const naab::rx::regex trivial_assign(R"(^let\s+\w+\s*=\s*\w+\s*;?\s*$)");

            for (size_t i = 0; i + 1 < lines.size(); ++i) {
                std::string s = cq_trim(lines[i]);
                if (!naab::rx::regex_search(s, catch_open)) continue;
                if (s.empty() || s.back() != '{') continue;  // Must end with { (multi-line body)

                // Scan the catch body
                bool only_trivial = true;
                bool has_any_code = false;
                for (size_t j = i + 1; j < std::min(i + 10, lines.size()); ++j) {
                    std::string body = cq_trim(lines[j]);
                    if (body == "}") break;
                    if (body.empty()) continue;
                    if (cq_startsWith(body, "//") || cq_startsWith(body, "#") || cq_startsWith(body, "/*")) continue;
                    has_any_code = true;
                    if (naab::rx::regex_match(body, trivial_assign) || body == "pass" || body == "pass;" || body == ";") {
                        continue;
                    }
                    only_trivial = false;
                    break;
                }
                if (only_trivial) {
                    addIssue(issues, filepath, i + 1, "empty_catch", CAT,
                             "Catch block swallows exception" + std::string(has_any_code ? " with trivial body" : ""),
                             s, "Handle the error: log it, re-throw, or recover");
                }
            }
        }
    }

    // 2. catch_and_ignore
    if (isEnabled(CAT, "catch_and_ignore")) {
        static const naab::rx::regex except_typed(R"(^except\s+\w+.*:)");
        static const naab::rx::regex log_pat(R"(^(print|log|logger\.\w+|logging\.\w+|console\.(log|warn|error))\()");

        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            if (naab::rx::regex_search(s, except_typed)) {
                std::string nxt = cq_trim(lines[i + 1]);
                if (naab::rx::regex_search(nxt, log_pat)) {
                    if (i + 2 < lines.size()) {
                        std::string nxt2 = cq_trim(lines[i + 2]);
                        if (!cq_startsWith(nxt2, "raise") && !cq_startsWith(nxt2, "return") &&
                            !cq_startsWith(nxt2, "throw")) {
                            addIssue(issues, filepath, i + 1, "catch_and_ignore", CAT,
                                     "Exception caught but only logged", s,
                                     "Handle or re-raise after logging");
                        }
                    }
                }
            }
        }
    }

    // 3. magic_numbers
    if (isEnabled(CAT, "magic_numbers")) {
        std::unordered_set<double> allowed = {0, 1, -1, 2, 10, 100, 1000};
        auto cfg_allowed = getNumListOption(CAT, "magic_numbers");
        if (!cfg_allowed.empty()) {
            allowed.clear();
            for (double v : cfg_allowed) allowed.insert(v);
        }

        // No lookbehind in ECMAScript — use simpler pattern + manual boundary check
        static const naab::rx::regex num_pat(R"((-?\d+\.?\d*))");
        static const naab::rx::regex const_line(R"(^\s*(const|#define|final|CONST|let\s+[A-Z_]+))");

        for (size_t i = 0; i < lines.size(); ++i) {
            bool skip_main = getNumOption(CAT, "magic_numbers", "skip_main", 1) > 0;
            if (skip_main && main_lines.count(i)) continue;
            if (test_lines.count(i)) continue;
            std::string s = cq_trim(lines[i]);
            if (cq_startsWith(s, "#") || cq_startsWith(s, "//") || cq_startsWith(s, "/*") ||
                cq_startsWith(s, "*") || s.find("import") != std::string::npos ||
                s.find("include") != std::string::npos) continue;
            if (naab::rx::regex_search(lines[i], const_line)) continue;

            naab::rx::sregex_iterator it(lines[i].begin(), lines[i].end(), num_pat);
            naab::rx::sregex_iterator end;
            for (; it != end; ++it) {
                // Manual boundary check: char before match must not be word/dot
                auto pos = (*it).position();
                if (pos > 0) {
                    char before = lines[i][pos - 1];
                    if (std::isalnum(before) || before == '_' || before == '.') continue;
                }
                // Char after match must not be word/dot
                auto end_pos = pos + (*it).length();
                if (end_pos < static_cast<long>(lines[i].size())) {
                    char after = lines[i][end_pos];
                    if (std::isalnum(after) || after == '_' || after == '.') continue;
                }
                try {
                    double val = std::stod((*it)[1].str());
                    if (allowed.count(val) == 0 && std::abs(val) >= 3) {
                        addIssue(issues, filepath, i + 1, "magic_numbers", CAT,
                                 fmt::format("Magic number {}", (*it)[1].str()), s,
                                 "Extract to named constant");
                        break;
                    }
                } catch (...) {}
            }
        }
    }

    // 4. magic_strings
    if (isEnabled(CAT, "magic_strings")) {
        int min_len = static_cast<int>(getNumOption(CAT, "magic_strings", "min_length", 5));
        int min_occ = static_cast<int>(getNumOption(CAT, "magic_strings", "min_occurrences", 3));
        // Separate patterns for single and double quotes (no backreference in lookahead)
        static const naab::rx::regex str_pat_sq(R"('([^']+?)')");
        static const naab::rx::regex str_pat_dq(R"RE("([^"]+?)")RE");
        static const naab::rx::regex junk_pat(R"(^[\s\d:,{}\[\]()=<>+\-*/&|!.;]+$)");

        std::unordered_map<std::string, std::vector<int>> str_counts;
        for (size_t i = 0; i < lines.size(); ++i) {
            // Check both quote types
            for (const auto& pat : {std::cref(str_pat_sq), std::cref(str_pat_dq)}) {
                naab::rx::sregex_iterator it(lines[i].begin(), lines[i].end(), pat.get());
                naab::rx::sregex_iterator end_it;
                for (; it != end_it; ++it) {
                    std::string sv = (*it)[1].str();
                    if (static_cast<int>(sv.size()) >= min_len) {
                        str_counts[sv].push_back(i + 1);
                    }
                }
            }
        }
        for (const auto& [sv, locs] : str_counts) {
            if (static_cast<int>(locs.size()) >= min_occ) {
                std::string trimmed = cq_trim(sv);
                if (static_cast<int>(trimmed.size()) < min_len) continue;
                if (naab::rx::regex_match(sv, junk_pat)) continue;
                std::string locs_str;
                for (size_t j = 0; j < std::min(locs.size(), size_t(5)); ++j) {
                    if (!locs_str.empty()) locs_str += ", ";
                    locs_str += std::to_string(locs[j]);
                }
                addIssue(issues, filepath, locs[0], "magic_strings", CAT,
                         fmt::format("String '{}' repeated {} times", sv, locs.size()),
                         locs_str, "Extract to constant");
            }
        }
    }

    // 5. dead_code_after_return
    if (isEnabled(CAT, "dead_code_after_return")) {
        static const naab::rx::regex term_pat(R"(^\s*(return\b|throw\b|break\b|continue\b|exit\(|sys\.exit|os\.exit|process\.exit))");
        static const std::unordered_set<std::string> allowed_next = {
            "}", ")", "]", "else:", "else {", "elif", "except", "catch", "finally", "case"
        };

        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            if (naab::rx::regex_search(lines[i], term_pat)) {
                std::string s_end = lines[i];
                // Trim trailing whitespace
                while (!s_end.empty() && (s_end.back() == ' ' || s_end.back() == '\t')) s_end.pop_back();
                if (!s_end.empty() && (s_end.back() == '{' || s_end.back() == '[' ||
                    s_end.back() == '(' || s_end.back() == ',')) continue;

                std::string nxt = cq_trim(lines[i + 1]);
                if (nxt.empty()) continue;
                if (allowed_next.count(nxt)) continue;

                int indent_cur = cq_indent(lines[i]);
                int indent_nxt = cq_indent(lines[i + 1]);
                if (indent_nxt >= indent_cur && !cq_startsWith(nxt, "#") &&
                    !cq_startsWith(nxt, "//") && !cq_startsWith(nxt, "/*")) {
                    addIssue(issues, filepath, i + 2, "dead_code_after_return", CAT,
                             "Unreachable code after return/throw/break", nxt, "Remove dead code");
                }
            }
        }
    }

    // 6. dead_conditional
    if (isEnabled(CAT, "dead_conditional")) {
        struct DeadPat { naab::rx::regex pat; std::string desc; };
        static const std::vector<std::pair<std::string, std::string>> dead_pats = {
            // Python-style
            {R"(^if\s+True\s*:)", "if True"}, {R"(^if\s+False\s*:)", "if False"},
            {R"(^if\s+1\s*:)", "if 1"}, {R"(^if\s+0\s*:)", "if 0"},
            // C-style with parens
            {R"(^if\s*\(\s*true\s*\))", "if (true)"}, {R"(^if\s*\(\s*false\s*\))", "if (false)"},
            // NAAb-style (no parens, { brace)
            {R"(^if\s+true\s*\{)", "if true"}, {R"(^if\s+false\s*\{)", "if false"},
            // Identity comparisons (always true/false)
            {R"(^if\s+1\s*==\s*1)", "if 1 == 1"},
            {R"(^if\s+0\s*==\s*0)", "if 0 == 0"},
            {R"(^if\s+null\s*==\s*null)", "if null == null"},
            {R"(^if\s+null\s*!=\s*null)", "if null != null"},
            // C-style identity comparisons
            {R"(^if\s*\(\s*1\s*==\s*1\s*\))", "if (1 == 1)"},
            {R"(^if\s*\(\s*0\s*==\s*0\s*\))", "if (0 == 0)"},
            {R"(^if\s*\(\s*null\s*!=\s*null\s*\))", "if (null != null)"},
        };
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            bool found = false;
            for (const auto& [pat_str, desc] : dead_pats) {
                naab::rx::regex pat(pat_str);
                if (naab::rx::regex_search(s, pat)) {
                    addIssue(issues, filepath, i + 1, "dead_conditional", CAT,
                             fmt::format("Condition always {}", desc), s,
                             "Remove or fix the condition");
                    found = true;
                    break;
                }
            }
            // Manual string equality detection: if "a" == "a" {
            if (!found) {
                static const naab::rx::regex string_cmp(R"RE(^if\s+"([^"]+)"\s*==\s*"([^"]+)"\s*[\{:])RE");
                naab::rx::smatch sm;
                if (naab::rx::regex_search(s, sm, string_cmp) && sm[1].str() == sm[2].str()) {
                    addIssue(issues, filepath, i + 1, "dead_conditional", CAT,
                             "Condition always true: identical string comparison", s,
                             "Remove or fix the condition");
                    found = true;
                }
            }

            // Enhanced: len(x) comparisons — len() never returns negative
            if (!found) {
                // len(x) < 0 or len(x) <= -1 → always false
                static const naab::rx::regex len_lt_zero(R"(len\s*\([^)]+\)\s*<\s*0\b)");
                static const naab::rx::regex len_le_neg(R"(len\s*\([^)]+\)\s*<=\s*-\d+)");
                if (naab::rx::regex_search(s, len_lt_zero) || naab::rx::regex_search(s, len_le_neg)) {
                    addIssue(issues, filepath, i + 1, "dead_conditional", CAT,
                             "Condition always false: len() never returns negative", s,
                             "Remove or fix the condition");
                    found = true;
                }
            }
            if (!found) {
                // len(x) >= 0 → always true
                static const naab::rx::regex len_ge_zero(R"(len\s*\([^)]+\)\s*>=\s*0\b)");
                if (naab::rx::regex_search(s, len_ge_zero)) {
                    addIssue(issues, filepath, i + 1, "dead_conditional", CAT,
                             "Condition always true: len() is always >= 0", s,
                             "Remove or fix the condition");
                    found = true;
                }
            }

            // Enhanced: contradictory comparisons — x > N and x < N
            if (!found) {
                static const naab::rx::regex contra_gt_lt(R"((\w+)\s*>\s*(\d+)\s+and\s+\1\s*<\s*(\d+))");
                naab::rx::smatch cm;
                if (naab::rx::regex_search(s, cm, contra_gt_lt)) {
                    int lo = std::stoi(cm[2].str());
                    int hi = std::stoi(cm[3].str());
                    if (lo >= hi) {
                        addIssue(issues, filepath, i + 1, "dead_conditional", CAT,
                                 fmt::format("Condition always false: {} > {} and {} < {} is impossible",
                                             cm[1].str(), lo, cm[1].str(), hi), s,
                                 "Remove or fix the condition");
                        found = true;
                    }
                }
            }

            // Enhanced: null access — x == null and x.method()
            if (!found) {
                static const naab::rx::regex null_and_access(R"((\w+)\s*==\s*null\s+and\s+\1\s*\.)");
                if (naab::rx::regex_search(s, null_and_access)) {
                    addIssue(issues, filepath, i + 1, "dead_conditional", CAT,
                             "Dead code: if x == null then x has no methods", s,
                             "Use x != null to guard method access");
                    found = true;
                }
            }

            // Enhanced: contradictory type checks — type(x) == "A" and type(x) == "B"
            if (!found) {
                static const naab::rx::regex contra_type(
                    R"RE(type\s*\(\s*(\w+)\s*\)\s*==\s*"(\w+)"\s+and\s+type\s*\(\s*\1\s*\)\s*==\s*"(\w+)")RE");
                naab::rx::smatch tm;
                if (naab::rx::regex_search(s, tm, contra_type) && tm[2].str() != tm[3].str()) {
                    addIssue(issues, filepath, i + 1, "dead_conditional", CAT,
                             fmt::format("Condition always false: {} can't be both \"{}\" and \"{}\"",
                                         tm[1].str(), tm[2].str(), tm[3].str()), s,
                             "Remove or fix the condition");
                    found = true;
                }
            }
        }
    }

    // 6b. dead_conditional_dataflow — range tracking from clamp/max/min/for
    if (isEnabled(CAT, "dead_conditional_dataflow")) {
        // Track variable ranges within each function scope
        static const naab::rx::regex func_start_df(R"(^(?:export\s+)?fn\s+\w+)");
        static const naab::rx::regex main_start_df(R"(^main\s*\{)");

        // Range extraction patterns
        static const naab::rx::regex max_pat(R"(^let\s+(\w+)\s*=\s*math\.max\s*\(\s*(-?\d+(?:\.\d+)?)\s*,)");
        static const naab::rx::regex min_pat(R"(^let\s+(\w+)\s*=\s*math\.min\s*\(\s*(-?\d+(?:\.\d+)?)\s*,)");
        static const naab::rx::regex clamp_pat(R"(^let\s+(\w+)\s*=\s*(?:math\.)?clamp\s*\([^,]+,\s*(-?\d+(?:\.\d+)?)\s*,\s*(-?\d+(?:\.\d+)?)\s*\))");
        // math.max(lo, math.min(hi, expr)) → range [lo, hi]
        static const naab::rx::regex max_min_pat(R"(^let\s+(\w+)\s*=\s*math\.max\s*\(\s*(-?\d+(?:\.\d+)?)\s*,\s*math\.min\s*\(\s*(-?\d+(?:\.\d+)?)\s*,)");
        // for i in lo..hi
        static const naab::rx::regex for_range_pat(R"(^for\s+(\w+)\s+in\s+(-?\d+)\s*\.\.\s*(-?\d+))");

        // Comparison patterns in if conditions
        static const naab::rx::regex if_var_lt(R"(^if\s+(\w+)\s*<\s*(-?\d+(?:\.\d+)?))");
        static const naab::rx::regex if_var_gt(R"(^if\s+(\w+)\s*>\s*(-?\d+(?:\.\d+)?))");
        static const naab::rx::regex if_var_le(R"(^if\s+(\w+)\s*<=\s*(-?\d+(?:\.\d+)?))");
        static const naab::rx::regex if_var_ge(R"(^if\s+(\w+)\s*>=\s*(-?\d+(?:\.\d+)?))");

        struct Range { double lo; double hi; };
        std::unordered_map<std::string, Range> range_map;
        constexpr double INF = 1e18;

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            naab::rx::smatch m;

            // Reset range map at function/main boundaries
            if (naab::rx::regex_search(s, func_start_df) || naab::rx::regex_search(s, main_start_df)) {
                range_map.clear();
            }

            // Extract ranges from assignments
            if (naab::rx::regex_search(s, m, max_min_pat)) {
                // math.max(lo, math.min(hi, expr)) → [lo, hi]
                range_map[m[1].str()] = {std::stod(m[2].str()), std::stod(m[3].str())};
            } else if (naab::rx::regex_search(s, m, clamp_pat)) {
                // clamp(expr, lo, hi) → [lo, hi]
                range_map[m[1].str()] = {std::stod(m[2].str()), std::stod(m[3].str())};
            } else if (naab::rx::regex_search(s, m, max_pat)) {
                // math.max(N, expr) → [N, +inf]
                range_map[m[1].str()] = {std::stod(m[2].str()), INF};
            } else if (naab::rx::regex_search(s, m, min_pat)) {
                // math.min(N, expr) → [-inf, N]
                range_map[m[1].str()] = {-INF, std::stod(m[2].str())};
            } else if (naab::rx::regex_search(s, m, for_range_pat)) {
                // for i in lo..hi → [lo, hi-1]
                range_map[m[1].str()] = {std::stod(m[2].str()), std::stod(m[3].str()) - 1};
            }

            // Check if conditions against known ranges
            if (naab::rx::regex_search(s, m, if_var_lt)) {
                auto it = range_map.find(m[1].str());
                if (it != range_map.end()) {
                    double cmp_val = std::stod(m[2].str());
                    if (it->second.lo >= cmp_val) {
                        addIssue(issues, filepath, i + 1, "dead_conditional_dataflow", CAT,
                                 fmt::format("Condition always false: '{}' has minimum {} (from clamp/max), can't be < {}",
                                             m[1].str(), it->second.lo, cmp_val), s,
                                 "Remove dead conditional or fix the range");
                    }
                }
            } else if (naab::rx::regex_search(s, m, if_var_gt)) {
                auto it = range_map.find(m[1].str());
                if (it != range_map.end()) {
                    double cmp_val = std::stod(m[2].str());
                    if (it->second.hi <= cmp_val) {
                        addIssue(issues, filepath, i + 1, "dead_conditional_dataflow", CAT,
                                 fmt::format("Condition always false: '{}' has maximum {} (from clamp/min), can't be > {}",
                                             m[1].str(), it->second.hi, cmp_val), s,
                                 "Remove dead conditional or fix the range");
                    }
                }
            } else if (naab::rx::regex_search(s, m, if_var_le)) {
                auto it = range_map.find(m[1].str());
                if (it != range_map.end()) {
                    double cmp_val = std::stod(m[2].str());
                    if (it->second.lo > cmp_val) {
                        addIssue(issues, filepath, i + 1, "dead_conditional_dataflow", CAT,
                                 fmt::format("Condition always false: '{}' has minimum {} (from clamp/max), can't be <= {}",
                                             m[1].str(), it->second.lo, cmp_val), s,
                                 "Remove dead conditional or fix the range");
                    }
                }
            } else if (naab::rx::regex_search(s, m, if_var_ge)) {
                auto it = range_map.find(m[1].str());
                if (it != range_map.end()) {
                    double cmp_val = std::stod(m[2].str());
                    if (it->second.hi < cmp_val) {
                        addIssue(issues, filepath, i + 1, "dead_conditional_dataflow", CAT,
                                 fmt::format("Condition always false: '{}' has maximum {} (from clamp/min), can't be >= {}",
                                             m[1].str(), it->second.hi, cmp_val), s,
                                 "Remove dead conditional or fix the range");
                    }
                    // Also detect always-true: if x >= lo when x.lo >= lo
                    if (it->second.lo >= cmp_val) {
                        addIssue(issues, filepath, i + 1, "dead_conditional_dataflow", CAT,
                                 fmt::format("Condition always true: '{}' has minimum {} (from clamp/max), always >= {}",
                                             m[1].str(), it->second.lo, cmp_val), s,
                                 "Remove dead conditional or fix the range");
                    }
                }
            }
        }
    }

    // 7. god_functions
    if (isEnabled(CAT, "god_functions")) {
        int max_lines_f = static_cast<int>(getNumOption(CAT, "god_functions", "max_lines", 80));
        static const naab::rx::regex func_start(R"(^(\s*)(?:def|function|fn|func|export\s+fn|pub\s+fn)\s+(\w+))");

        struct FuncInfo { size_t line; int indent; std::string name; };
        std::vector<FuncInfo> funcs;
        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, func_start)) {
                funcs.push_back({i, static_cast<int>(m[1].length()), m[2].str()});
            }
        }

        for (size_t idx = 0; idx < funcs.size(); ++idx) {
            size_t end = findFuncEnd(lines, funcs[idx].line, funcs[idx].indent, language);
            int length = static_cast<int>(end - funcs[idx].line);
            if (length > max_lines_f) {
                addIssue(issues, filepath, funcs[idx].line + 1, "god_functions", CAT,
                         fmt::format("Function '{}' is {} lines (max {})", funcs[idx].name, length, max_lines_f),
                         cq_trim(lines[funcs[idx].line]), "Break into smaller functions");
            }
        }
    }

    // 8. god_classes
    if (isEnabled(CAT, "god_classes")) {
        int max_cls_lines = static_cast<int>(getNumOption(CAT, "god_classes", "max_lines", 300));
        int max_cls_methods = static_cast<int>(getNumOption(CAT, "god_classes", "max_methods", 20));
        static const naab::rx::regex cls_pat(R"(^(\s*)class\s+(\w+))");
        static const naab::rx::regex meth_pat(R"(\s+def\s+\w+)");

        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch mc;
            if (naab::rx::regex_search(lines[i], mc, cls_pat)) {
                std::string cls_name = mc[2].str();
                int cls_indent = static_cast<int>(mc[1].length());
                int cls_methods = 0;
                size_t cls_end = i + 1;
                while (cls_end < lines.size()) {
                    std::string el = lines[cls_end];
                    if (cq_trim(el).empty()) { cls_end++; continue; }
                    if (cq_indent(el) <= cls_indent && !cq_trim(el).empty()) break;
                    if (naab::rx::regex_search(el, meth_pat)) cls_methods++;
                    cls_end++;
                }
                int cls_length = static_cast<int>(cls_end - i);
                if (cls_length > max_cls_lines) {
                    addIssue(issues, filepath, i + 1, "god_classes", CAT,
                             fmt::format("Class '{}' is {} lines (max {})", cls_name, cls_length, max_cls_lines),
                             cq_trim(lines[i]), "Break into smaller classes");
                } else if (cls_methods > max_cls_methods) {
                    addIssue(issues, filepath, i + 1, "god_classes", CAT,
                             fmt::format("Class '{}' has {} methods (max {})", cls_name, cls_methods, max_cls_methods),
                             cq_trim(lines[i]), "Extract into mixins or helper classes");
                }
            }
        }
    }

    // 9. deep_nesting
    if (isEnabled(CAT, "deep_nesting")) {
        int max_depth = static_cast<int>(getNumOption(CAT, "deep_nesting", "max_depth", 4));
        static const naab::rx::regex nest_pat(R"(^\s*(if|for|while|try|match|switch|with)\b)");

        // Auto-detect indent unit
        int indent_unit = 4;
        for (const auto& il : lines) {
            if (!il.empty() && il[0] == ' ' && !cq_trim(il).empty()) {
                int sp = cq_indent(il);
                if (sp > 0 && sp <= 8) { indent_unit = sp; break; }
            }
        }

        for (size_t i = 0; i < lines.size(); ++i) {
            if (naab::rx::regex_search(lines[i], nest_pat)) {
                int indent = cq_indent(lines[i]);
                int depth = indent / indent_unit + 1;
                if (depth > max_depth) {
                    addIssue(issues, filepath, i + 1, "deep_nesting", CAT,
                             fmt::format("Nesting depth {} exceeds max {}", depth, max_depth),
                             cq_trim(lines[i]), "Extract nested logic");
                }
            }
        }
    }

    // 10. long_parameter_list
    if (isEnabled(CAT, "long_parameter_list")) {
        int max_params = static_cast<int>(getNumOption(CAT, "long_parameter_list", "max_params", 5));
        static const naab::rx::regex sig_pat(R"((?:def|function|fn|func)\s+\w+\s*\(([^)]*)\))");

        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, sig_pat)) {
                std::string params_str = m[1].str();
                // Split by comma and count non-self/cls/this params
                std::vector<std::string> params;
                std::istringstream ss(params_str);
                std::string param;
                while (std::getline(ss, param, ',')) {
                    std::string p = cq_trim(param);
                    if (!p.empty() && p != "self" && p != "cls" && p != "this") {
                        params.push_back(p);
                    }
                }
                if (static_cast<int>(params.size()) > max_params) {
                    addIssue(issues, filepath, i + 1, "long_parameter_list", CAT,
                             fmt::format("Function has {} params (max {})", params.size(), max_params),
                             cq_trim(lines[i]), "Use parameter object or split function");
                }
            }
        }
    }

    // 11. complex_boolean_expr
    if (isEnabled(CAT, "complex_boolean_expr")) {
        int max_cond = static_cast<int>(getNumOption(CAT, "complex_boolean_expr", "max_conditions", 3));
        static const naab::rx::regex bool_op(R"(\b(and|or)\b|&&|\|\|)");

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            if (cq_startsWith(s, "if") || cq_startsWith(s, "while") || cq_startsWith(s, "elif")) {
                int count = 0;
                naab::rx::sregex_iterator it(s.begin(), s.end(), bool_op);
                naab::rx::sregex_iterator end;
                for (; it != end; ++it) count++;
                if (count > max_cond) {
                    addIssue(issues, filepath, i + 1, "complex_boolean_expr", CAT,
                             fmt::format("Boolean expression has {} operators (max {})", count, max_cond),
                             s, "Extract into named booleans");
                }
            }
        }
    }

    // 12. mutable_global_state (Python only)
    if (isEnabled(CAT, "mutable_global_state") && language == "python") {
        static const naab::rx::regex lowercase_assign(R"(^[a-z_]\w*\s*=\s*)");
        static const naab::rx::regex uppercase_assign(R"(^[A-Z_]+\s*=)");
        static const naab::rx::regex import_or_keyword(R"(^(import|from|class|def|if|for|while|try|with))");
        static const naab::rx::regex logger_assign(R"(^[a-z_]\w*\s*=\s*logging\.getLogger)");

        for (size_t i = 0; i < lines.size(); ++i) {
            const auto& line = lines[i];
            if (line.empty()) continue;
            if (line[0] == ' ' || line[0] == '\t' || line[0] == '#') continue;
            if (naab::rx::regex_search(line, lowercase_assign) && !naab::rx::regex_search(line, uppercase_assign)) {
                std::string s = cq_trim(line);
                if (!naab::rx::regex_search(s, import_or_keyword)) {
                    if (naab::rx::regex_search(line, logger_assign)) continue;
                    addIssue(issues, filepath, i + 1, "mutable_global_state", CAT,
                             "Mutable global state", s,
                             "Use UPPER_CASE for constants or move into function");
                }
            }
        }
    }

    // 13. boolean_function_returns
    if (isEnabled(CAT, "boolean_function_returns")) {
        static const naab::rx::regex if_cond(R"(^if\s+.+:)");
        for (size_t i = 0; i + 3 < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            if (naab::rx::regex_match(s, if_cond)) {
                if (cq_trim(lines[i + 1]) == "return True" &&
                    cq_trim(lines[i + 2]) == "else:" &&
                    cq_trim(lines[i + 3]) == "return False") {
                    addIssue(issues, filepath, i + 1, "boolean_function_returns", CAT,
                             "if/else returning True/False", s,
                             "Replace with: return <condition>");
                }
            }
        }
    }

    // 14. string_concat_in_loop
    if (isEnabled(CAT, "string_concat_in_loop")) {
        static const naab::rx::regex loop_pat(R"(^(for|while)\b)");
        static const naab::rx::regex concat_pat(R"(\+=\s*['"])");
        int loop_indent = -1;

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            int cur_indent = s.empty() ? -1 : cq_indent(lines[i]);

            if (naab::rx::regex_search(s, loop_pat)) {
                loop_indent = cur_indent;
            } else if (loop_indent >= 0 && cur_indent >= 0 && cur_indent <= loop_indent && !s.empty()) {
                loop_indent = -1;
            }
            if (loop_indent >= 0 && naab::rx::regex_search(s, concat_pat)) {
                addIssue(issues, filepath, i + 1, "string_concat_in_loop", CAT,
                         "String concatenation in loop", s, "Use list+join()");
            }
        }
    }

    // 16. null_coalesce_non_nullable — flag ?? where LHS can never be null
    if (isEnabled(CAT, "null_coalesce_non_nullable")) {
        // Pattern: comparison_op + simple_value + ?? (comparison result is bool, never null)
        // Uses [\w.]+ for RHS to avoid matching parens (which indicate the ?? is inside a subexpr)
        static const naab::rx::regex cmp_then_nc(
            R"((?:>=|<=|!=|==|>(?!>)|<(?!<))\s*[\w.]+\s*\?\?)");
        // Pattern: true ?? or false ??
        static const naab::rx::regex bool_then_nc(R"(\b(?:true|false)\s*\?\?)");

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = cq_trim(lines[i]);
            if (s.empty() || cq_startsWith(s, "//") || cq_startsWith(s, "#")) continue;
            if (s.find("??") == std::string::npos) continue;

            bool flagged = false;
            std::string reason;
            if (naab::rx::regex_search(s, cmp_then_nc)) {
                flagged = true;
                reason = "Comparison returns bool, never null";
            } else if (naab::rx::regex_search(s, bool_then_nc)) {
                flagged = true;
                reason = "Boolean literal is never null";
            }

            if (flagged) {
                addIssue(issues, filepath, i + 1, "null_coalesce_non_nullable", CAT,
                         "Null coalesce '??' on expression that can never be null — " + reason,
                         s, "Use ?? only with nullable expressions (dict.get, function calls that may return null)");
            }
        }
    }

    // 15. recursive_no_base_case
    if (isEnabled(CAT, "recursive_no_base_case")) {
        static const naab::rx::regex func_pat(R"(^(\s*)(?:def|function|fn|func|export\s+fn|pub\s+fn)\s+(\w+))");
        static const naab::rx::regex guard_pat(R"(\b(visited|seen|depth|max_depth|limit|memo|cache)\b)", naab::rx::regex::icase);

        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, func_pat)) {
                std::string fname = m[2].str();
                int base_ind = static_cast<int>(m[1].length());
                size_t end = findFuncEnd(lines, i, base_ind, language);

                // Build body
                std::string body;
                for (size_t j = i + 1; j < end; ++j) {
                    body += lines[j] + "\n";
                }

                // Check if self-calling
                naab::rx::regex self_call("\\b" + fname + "\\s*\\(");
                if (naab::rx::regex_search(body, self_call)) {
                    // Fix J: Validate guard variables are actually USED as guards
                    bool has_effective_guard = false;
                    naab::rx::smatch gm;
                    std::string body_copy = body;
                    while (naab::rx::regex_search(body_copy, gm, guard_pat)) {
                        std::string guard_word = gm[1].str();
                        // Verify the guard word is used in a conditional or modified
                        naab::rx::regex guard_in_cond("(?:if|while)\\s+[^{]*\\b" + guard_word + "\\b");
                        naab::rx::regex guard_compared("\\b" + guard_word + "\\s*(?:==|!=|>=|<=|>|<)");
                        naab::rx::regex guard_modified("\\b" + guard_word + "\\s*(?:[-+]=)");
                        naab::rx::regex guard_len("(?:len|size|length)\\s*\\(\\s*" + guard_word + "\\s*\\)");

                        if (naab::rx::regex_search(body, guard_in_cond) ||
                            naab::rx::regex_search(body, guard_compared) ||
                            naab::rx::regex_search(body, guard_modified) ||
                            naab::rx::regex_search(body, guard_len)) {
                            has_effective_guard = true;
                            break;
                        }
                        body_copy = gm.suffix().str();
                    }
                    if (!has_effective_guard) {
                        addIssue(issues, filepath, i + 1, "recursive_no_base_case", CAT,
                                 fmt::format("Recursive function '{}' without effective depth/visited guard", fname),
                                 cq_trim(lines[i]),
                                 "Add depth limit or visited set and CHECK it in a conditional", levelOr(CAT, "recursive_no_base_case", "advisory"));
                    }
                }
            }
        }
    }

    // 17. assigned_never_read — variable assigned via let but never referenced
    if (isEnabled(CAT, "assigned_never_read")) {
        static const naab::rx::regex func_pat(R"(^(\s*)(?:def|function|fn|func|export\s+fn|pub\s+fn)\s+(\w+))");
        static const naab::rx::regex let_pat(R"(^\s*let\s+(\w+)\s*=\s*(.*))");
        static const naab::rx::regex for_pat(R"(^\s*for\s+(\w+)\s+in\b)");

        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch fm;
            if (!naab::rx::regex_search(lines[i], fm, func_pat)) continue;
            int base_ind = static_cast<int>(fm[1].length());
            size_t func_end = findFuncEnd(lines, i, base_ind, language);

            // Collect let declarations within this function
            struct VarDecl {
                std::string name;
                std::string rhs;
                size_t line;
            };
            std::vector<VarDecl> decls;

            // Also collect loop variable names to exclude
            std::unordered_set<std::string> loop_vars;

            // Track nested function regions to skip their declarations
            std::vector<std::pair<size_t, size_t>> nested_funcs;
            for (size_t j = i + 1; j < func_end; ++j) {
                naab::rx::smatch nfm;
                if (naab::rx::regex_search(lines[j], nfm, func_pat)) {
                    int nind = static_cast<int>(nfm[1].length());
                    if (nind > base_ind) {
                        size_t nend = findFuncEnd(lines, j, nind, language);
                        nested_funcs.push_back({j, nend});
                    }
                }
            }

            auto inNestedFunc = [&](size_t line) {
                for (auto& [start, end] : nested_funcs)
                    if (line >= start && line < end) return true;
                return false;
            };

            for (size_t j = i + 1; j < func_end; ++j) {
                if (inNestedFunc(j)) continue;
                std::string s = cq_trim(lines[j]);
                if (s.empty() || cq_startsWith(s, "//") || cq_startsWith(s, "#")) continue;

                naab::rx::smatch lm;
                if (naab::rx::regex_search(lines[j], lm, let_pat)) {
                    decls.push_back({lm[1].str(), lm[2].str(), j});
                }
                naab::rx::smatch fvm;
                if (naab::rx::regex_search(lines[j], fvm, for_pat)) {
                    loop_vars.insert(fvm[1].str());
                }
            }

            // For each declaration, check if the variable is referenced after its declaration
            for (auto& d : decls) {
                if (loop_vars.count(d.name)) continue;
                // Skip common patterns: _ prefix (intentionally unused)
                if (!d.name.empty() && d.name[0] == '_') continue;

                bool read = false;
                naab::rx::regex var_ref("\\b" + d.name + "\\b");
                for (size_t j = d.line + 1; j < func_end; ++j) {
                    if (inNestedFunc(j)) continue;
                    std::string s = cq_trim(lines[j]);
                    if (s.empty() || cq_startsWith(s, "//") || cq_startsWith(s, "#")) continue;

                    // Skip lines that are just re-declaring the same variable
                    naab::rx::smatch rm;
                    if (naab::rx::regex_search(lines[j], rm, let_pat) && rm[1].str() == d.name) continue;

                    if (naab::rx::regex_search(s, var_ref)) {
                        read = true;
                        break;
                    }
                }

                if (!read) {
                    std::string msg = fmt::format("Variable '{}' is assigned but never read", d.name);
                    std::string fix = "Remove the unused variable or use the result";

                    // Special hint for array.sort()
                    if (d.rhs.find("sort(") != std::string::npos ||
                        d.rhs.find("sort (") != std::string::npos) {
                        fix = "array.sort() mutates in place — the result variable is redundant, or use array.sorted() for a non-mutating copy";
                    }

                    addIssue(issues, filepath, d.line + 1, "assigned_never_read", CAT,
                             msg, cq_trim(lines[d.line]), fix, levelOr(CAT, "assigned_never_read", "advisory"));
                }
            }

            // Skip to end of this function to avoid re-scanning nested content
            i = func_end > 0 ? func_end - 1 : i;
        }
    }

    // 18. hash_sanitize_mismatch — crypto hash and sanitize on same variable
    if (isEnabled(CAT, "hash_sanitize_mismatch")) {
        static const naab::rx::regex func_pat(R"(^(\s*)(?:def|function|fn|func|export\s+fn|pub\s+fn)\s+(\w+))");
        static const naab::rx::regex hash_call_pat(R"(\bcrypto\.(?:sha256|sha512|md5|sha1|hash)\s*\(\s*(\w+)\s*\))");
        static const naab::rx::regex let_assign(R"(^\s*let\s+(\w+)\s*=\s*(.*))");
        // Match sanitize/validate calls with optional module prefix (e.g., val.sanitize_string)
        static const naab::rx::regex sanitize_call(R"(\b(?:\w+\.)?(?:sanitize|validate)_\w+\s*\(\s*(\w+))");
        static const naab::rx::regex word_pat(R"(\b([a-zA-Z_]\w*)\b)");

        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch fm;
            if (!naab::rx::regex_search(lines[i], fm, func_pat)) continue;
            int base_ind = static_cast<int>(fm[1].length());
            std::string fname = fm[2].str();
            size_t func_end = findFuncEnd(lines, i, base_ind, language);

            // Step 1: Find crypto.sha256(X) calls and trace what variables flow into X
            std::unordered_set<std::string> hash_input_vars;
            std::unordered_map<std::string, std::string> let_rhs;  // var -> rhs text
            size_t hash_line = 0;

            for (size_t j = i + 1; j < func_end; ++j) {
                std::string s = cq_trim(lines[j]);
                if (s.empty() || cq_startsWith(s, "//") || cq_startsWith(s, "#")) continue;

                // Collect let assignments for one-level tracing
                naab::rx::smatch lm;
                if (naab::rx::regex_search(lines[j], lm, let_assign)) {
                    let_rhs[lm[1].str()] = lm[2].str();
                }

                // Find crypto.sha256(var)
                naab::rx::smatch hm;
                if (naab::rx::regex_search(lines[j], hm, hash_call_pat)) {
                    std::string hash_arg = hm[1].str();
                    hash_line = j;
                    hash_input_vars.insert(hash_arg);
                    // Trace one level: if hash_arg was assigned via let, extract vars from its RHS
                    auto rit = let_rhs.find(hash_arg);
                    if (rit != let_rhs.end()) {
                        std::string rhs_copy = rit->second;
                        naab::rx::smatch wm;
                        while (naab::rx::regex_search(rhs_copy, wm, word_pat)) {
                            std::string w = wm[1].str();
                            // Skip keywords and common builtins
                            if (w != "string" && w != "let" && w != "const" && w != "int" && w != "float") {
                                hash_input_vars.insert(w);
                            }
                            rhs_copy = wm.suffix().str();
                        }
                    }
                }
            }

            if (hash_input_vars.empty()) {
                i = func_end > 0 ? func_end - 1 : i;
                continue;
            }

            // Step 2: Find sanitize_*(var) calls and check overlap with hash inputs
            for (size_t j = i + 1; j < func_end; ++j) {
                std::string s = cq_trim(lines[j]);
                if (s.empty() || cq_startsWith(s, "//") || cq_startsWith(s, "#")) continue;

                naab::rx::smatch sm;
                std::string line_copy = lines[j];
                while (naab::rx::regex_search(line_copy, sm, sanitize_call)) {
                    std::string sanitized_var = sm[1].str();
                    if (hash_input_vars.count(sanitized_var)) {
                        addIssue(issues, filepath, hash_line + 1, "hash_sanitize_mismatch", CAT,
                                 fmt::format("Variable '{}' is both hashed and sanitized in '{}' — hash was computed on raw data but sanitized data will differ", sanitized_var, fname),
                                 cq_trim(lines[hash_line]),
                                 "Hash the sanitized value: hash(sanitize(x)), or store raw data alongside its hash");
                        goto next_func;
                    }
                    line_copy = sm.suffix().str();
                }
            }
            next_func:
            i = func_end > 0 ? func_end - 1 : i;
        }
    }
}

} // namespace scanner
} // namespace naab
