// NAAb Scanner — Redundancy Checks (15 checks)
// Port from naab-q/src/checks/redundancy.naab

#include "naab/scanner.h"
#include <regex>
#include "naab/rx.h"
#include <unordered_set>
#include <algorithm>
#include <fmt/core.h>

namespace naab {
namespace scanner {

// A218: each line with NAAb comments (#, //, /* */) and string text blanked
// to spaces, so a pattern searched in it sees code only. The code inside a
// string's ${...} is kept (it runs); a string nested in it is blanked. Line
// count and columns are unchanged; a string ends at its line's end, so an
// unbalanced quote cannot blank the rest of the file.
static std::vector<std::string> naabCodeOnlyLines(const std::vector<std::string>& lines) {
    std::vector<std::string> out;
    out.reserve(lines.size());
    bool in_block = false;
    for (const auto& line : lines) {
        std::string o = line;
        size_t i = 0;
        const size_t n = line.size();
        auto blank = [&](size_t a, size_t b) { for (size_t k = a; k < b && k < n; ++k) o[k] = ' '; };
        while (i < n) {
            if (in_block) {
                size_t e = line.find("*/", i);
                if (e == std::string::npos) { blank(i, n); i = n; break; }
                blank(i, e + 2); i = e + 2; in_block = false; continue;
            }
            const char c = line[i];
            if (c == '#' || (c == '/' && i + 1 < n && line[i + 1] == '/')) { blank(i, n); break; }
            if (c == '/' && i + 1 < n && line[i + 1] == '*') { blank(i, i + 2); i += 2; in_block = true; continue; }
            if (c == '"' || c == '\'') {
                const char q = c;
                size_t j = i + 1;
                blank(i, i + 1);
                while (j < n && line[j] != q) {
                    if (line[j] == '\\') { blank(j, j + 2); j += 2; continue; }
                    if (line[j] == '$' && j + 1 < n && line[j + 1] == '{') {
                        // Interpolated code: kept, up to its matching brace.
                        int depth = 0;
                        size_t k = j + 1;
                        for (; k < n; ++k) {
                            if (line[k] == '{') ++depth;
                            else if (line[k] == '}') { if (--depth == 0) break; }
                            else if (line[k] == '"' || line[k] == '\'') {
                                const char nq = line[k];
                                size_t m2 = k + 1;
                                while (m2 < n && line[m2] != nq) m2 += (line[m2] == '\\') ? 2 : 1;
                                blank(k, std::min(m2 + 1, n));
                                k = std::min(m2, n - 1);
                            }
                        }
                        blank(j, j + 2);           // the "${"
                        if (k < n) blank(k, k + 1); // its "}"
                        j = k + 1;
                        continue;
                    }
                    blank(j, j + 1);
                    ++j;
                }
                if (j < n) blank(j, j + 1);
                i = j + 1;
                continue;
            }
            ++i;
        }
        out.push_back(std::move(o));
    }
    return out;
}

static inline std::string trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r");
    return s.substr(start, end - start + 1);
}

static inline bool startsWith(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

void ScannerEngine::checkRedundancy(const std::string& filepath,
                                     const std::vector<std::string>& lines,
                                     const std::string& language,
                                     std::vector<Issue>& issues) const {
    const std::string CAT = "redundancy";
    auto test_lines = ScannerEngine::detectTestFuncLines(lines, language);

    // 1. obvious_comments
    if (isEnabled(CAT, "obvious_comments")) {
        static const naab::rx::regex pat_loop(R"(^[#/]{1,2}\s*(loop|iterate)\s*(through|over))", naab::rx::regex::icase);
        static const naab::rx::regex pat_return(R"(^[#/]{1,2}\s*return\b)", naab::rx::regex::icase);
        static const naab::rx::regex pat_assign(R"(^[#/]{1,2}\s*(set|assign|initialize)\s+\w+)", naab::rx::regex::icase);
        static const naab::rx::regex pat_check(R"(^[#/]{1,2}\s*check\s+if)", naab::rx::regex::icase);
        static const naab::rx::regex pat_import_c(R"(^[#/]{1,2}\s*import\b)", naab::rx::regex::icase);
        static const naab::rx::regex pat_import_next(R"(^(import|from|#include|require|use)\b)");
        static const naab::rx::regex pat_var_assign(R"(^\w+\s*=)");

        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            std::string stripped = trim(lines[i]);
            std::string nxt = trim(lines[i + 1]);

            if (naab::rx::regex_search(stripped, pat_loop) && startsWith(nxt, "for")) {
                addIssue(issues, filepath, i + 1, "obvious_comments", CAT,
                         "Comment restates the for loop below", stripped, "Remove obvious comment");
            } else if (naab::rx::regex_search(stripped, pat_return) && startsWith(nxt, "return")) {
                addIssue(issues, filepath, i + 1, "obvious_comments", CAT,
                         "Comment restates the return statement", stripped, "Remove obvious comment");
            } else if (naab::rx::regex_search(stripped, pat_assign) && naab::rx::regex_search(nxt, pat_var_assign)) {
                addIssue(issues, filepath, i + 1, "obvious_comments", CAT,
                         "Comment restates the assignment", stripped, "Remove obvious comment");
            } else if (naab::rx::regex_search(stripped, pat_check) && startsWith(nxt, "if")) {
                addIssue(issues, filepath, i + 1, "obvious_comments", CAT,
                         "Comment restates the if condition", stripped, "Remove obvious comment");
            } else if (naab::rx::regex_search(stripped, pat_import_c) && naab::rx::regex_search(nxt, pat_import_next)) {
                addIssue(issues, filepath, i + 1, "obvious_comments", CAT,
                         "Comment restates the import", stripped, "Remove obvious comment");
            }
        }
    }

    // 2. over_abstraction
    if (isEnabled(CAT, "over_abstraction")) {
        static const naab::rx::regex func_pat(R"(^\s*(?:def|function|fn|func|export\s+fn)\s+(\w+)\s*\()");
        static const naab::rx::regex return_call(R"(^return\s+\w+\()");

        for (size_t i = 0; i + 3 < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, func_pat)) {
                std::vector<std::string> body_lines;
                for (size_t j = i + 1; j < std::min(i + 5, lines.size()); ++j) {
                    std::string s = trim(lines[j]);
                    if (!s.empty() && s != "{" && s != "}") {
                        body_lines.push_back(s);
                    }
                }
                std::vector<std::string> non_brace;
                for (const auto& b : body_lines) {
                    if (b != "{" && b != "}") non_brace.push_back(b);
                }
                if (non_brace.size() == 1 && naab::rx::regex_search(non_brace[0], return_call)) {
                    addIssue(issues, filepath, i + 1, "over_abstraction", CAT,
                             "Function just wraps another function call", trim(lines[i]),
                             "Inline the wrapper or add meaningful logic");
                }
                // Fix F: Also catch 2-line wrappers: let x = call(...); return x
                if (non_brace.size() == 2) {
                    static const naab::rx::regex assign_call(R"(^(?:let|var|const)\s+(\w+)\s*=\s*.+$)");
                    static const naab::rx::regex return_var(R"(^return\s+(\w+)\s*;?\s*$)");
                    naab::rx::smatch am, rm;
                    if (naab::rx::regex_match(non_brace[0], am, assign_call) &&
                        naab::rx::regex_match(non_brace[1], rm, return_var) &&
                        am[1].str() == rm[1].str()) {
                        addIssue(issues, filepath, i + 1, "over_abstraction", CAT,
                                 "Function is a trivial assign-and-return wrapper", trim(lines[i]),
                                 "Inline the call or add meaningful logic");
                    }
                }
            }
        }
    }

    // 3. redundant_try_catch
    if (isEnabled(CAT, "redundant_try_catch")) {
        static const naab::rx::regex except_pat(R"(^except\s*.*:\s*$)");
        static const naab::rx::regex catch_pat(R"(^catch\s*\([^)]*\)\s*\{)");

        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            std::string stripped = trim(lines[i]);
            std::string nxt = trim(lines[i + 1]);

            if (naab::rx::regex_match(stripped, except_pat) && nxt == "raise") {
                addIssue(issues, filepath, i + 1, "redundant_try_catch", CAT,
                         "try/catch that just re-raises", stripped, "Remove redundant try/except");
            }
            if (naab::rx::regex_search(stripped, catch_pat) && (nxt == "throw;" || nxt == "throw")) {
                addIssue(issues, filepath, i + 1, "redundant_try_catch", CAT,
                         "catch block that just re-throws", stripped, "Remove redundant try/catch");
            }
        }
    }

    // 3b. suspicious_try_catch — try around non-throwing code (NAAb)
    if (isEnabled(CAT, "suspicious_try_catch") && language == "naab") {
        static const naab::rx::regex try_start(R"(^\s*try\s*\{)");
        static const naab::rx::regex catch_line_pat(R"(^\s*\}\s*catch\s*\()");
        // Patterns that CAN throw — if any appear in the try body, it's legit
        static const naab::rx::regex throwable_pat(
            R"(\b(?:int|float|string|parse|open|read|write|fetch|json)\s*\(|)"
            R"(\w+\s*\.\s*\w+\s*\(|)"
            R"(\w+\s*\[|)"
            R"(\b(?!if|else|for|while|return|let|const|print|len|typeof|type)\w{2,}\s*\()");

        for (size_t i = 0; i + 2 < lines.size(); ++i) {
            std::string s = trim(lines[i]);
            if (!naab::rx::regex_search(s, try_start)) continue;

            // Find the } catch line and check body for throwable ops
            bool found_catch = false;
            bool has_throwable = false;

            for (size_t j = i + 1; j < lines.size(); ++j) {
                std::string curr = trim(lines[j]);

                // Is this the } catch line?
                if (naab::rx::regex_search(curr, catch_line_pat)) {
                    found_catch = true;
                    break;
                }

                // Check if this body line has throwable operations
                // Skip braces-only lines and empty lines
                if (!curr.empty() && curr != "{" && curr != "}") {
                    if (naab::rx::regex_search(lines[j], throwable_pat)) {
                        has_throwable = true;
                        break;
                    }
                }
            }

            if (found_catch && !has_throwable) {
                addIssue(issues, filepath, i + 1, "suspicious_try_catch", CAT,
                         "try/catch around code that cannot throw",
                         trim(lines[i]),
                         "Remove unnecessary try/catch");
            }
        }
    }

    // 4. generic_variable_names
    if (isEnabled(CAT, "generic_variable_names")) {
        auto names_list = getListOption(CAT, "generic_variable_names");
        std::unordered_set<std::string> bad_names;
        if (names_list.empty()) {
            bad_names = {"data", "result", "temp", "tmp", "item", "obj", "val",
                         "value", "ret", "res", "buf", "info", "stuff", "things",
                         "foo", "bar", "baz", "qux",
                         // Single-letter generic names (except i/j/k loop counters)
                         "a", "b", "c", "d", "e", "f", "g", "h",
                         "l", "m", "n", "o", "p", "q", "r", "s",
                         "t", "u", "v", "w", "x", "y", "z",
                         // Abbreviated generic names
                         "acc", "cnt", "curr", "prev", "out",
                         "num", "str", "arr", "lst", "ctx"};
        } else {
            for (const auto& n : names_list) bad_names.insert(n);
        }

        static const naab::rx::regex var_pat(R"((?:let|var|const|int|str|auto|val)\s+(\w+)\s*=)");
        for (size_t i = 0; i < lines.size(); ++i) {
            if (test_lines.count(i)) continue;
            naab::rx::sregex_iterator it(lines[i].begin(), lines[i].end(), var_pat);
            naab::rx::sregex_iterator end;
            for (; it != end; ++it) {
                std::string name = (*it)[1].str();
                std::string lower_name = name;
                std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), ::tolower);
                if (bad_names.count(lower_name)) {
                    addIssue(issues, filepath, i + 1, "generic_variable_names", CAT,
                             fmt::format("Generic variable name '{}'", name), trim(lines[i]),
                             "Use a descriptive name");
                }
            }
        }

        // Fix A: Also check function parameter names
        static const naab::rx::regex param_pat(R"((?:fn|function|func|def|export\s+fn)\s+\w+\s*\(([^)]*)\))");
        for (size_t i = 0; i < lines.size(); ++i) {
            if (test_lines.count(i)) continue;
            naab::rx::smatch pm;
            if (naab::rx::regex_search(lines[i], pm, param_pat)) {
                std::string params_str = pm[1].str();
                size_t pstart = 0;
                while (pstart < params_str.size()) {
                    size_t comma = params_str.find(',', pstart);
                    if (comma == std::string::npos) comma = params_str.size();
                    std::string param = params_str.substr(pstart, comma - pstart);
                    // Trim whitespace
                    size_t ps = param.find_first_not_of(" \t");
                    size_t pe = param.find_last_not_of(" \t");
                    if (ps != std::string::npos) {
                        param = param.substr(ps, pe - ps + 1);
                    }
                    // Strip type annotation (param: type)
                    size_t colon = param.find(':');
                    if (colon != std::string::npos) param = param.substr(0, colon);
                    // Trim again after stripping type
                    pe = param.find_last_not_of(" \t");
                    if (pe != std::string::npos) param = param.substr(0, pe + 1);

                    std::string lower = param;
                    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
                    if (!param.empty() && bad_names.count(lower)) {
                        addIssue(issues, filepath, i + 1, "generic_variable_names", CAT,
                                 fmt::format("Generic parameter name '{}'", param), trim(lines[i]),
                                 "Use a descriptive parameter name");
                    }
                    pstart = comma + 1;
                }
            }
        }
    }

    // 5. excessive_comments
    if (isEnabled(CAT, "excessive_comments")) {
        double threshold = getNumOption(CAT, "excessive_comments", "threshold", 0.6);
        int comment_lines = 0, code_lines = 0;
        for (const auto& line : lines) {
            std::string s = trim(line);
            if (s.empty()) continue;
            if (startsWith(s, "#") || startsWith(s, "//") || startsWith(s, "/*") || startsWith(s, "*")) {
                comment_lines++;
            } else {
                code_lines++;
            }
        }
        if (code_lines > 10) {
            double ratio = static_cast<double>(comment_lines) / std::max(code_lines, 1);
            if (ratio > threshold) {
                addIssue(issues, filepath, 1, "excessive_comments", CAT,
                         fmt::format("Comment-to-code ratio {:.2f} exceeds {:.1f}", ratio, threshold),
                         fmt::format("{} comments / {} code", comment_lines, code_lines),
                         "Remove unnecessary comments");
            }
        }
    }

    // 6. apologetic_comments
    if (isEnabled(CAT, "apologetic_comments")) {
        static const naab::rx::regex apology_pat(
            R"((?:)"
            R"(i apologize|sorry|unfortunately|as an ai|i cannot|i can't|i'm not sure|)"
            R"(might not work|this might|this should|i think this|i believe this|note:\s*this|)"
            R"(may have|could potentially|probably|not thoroughly|haven't verified|)"
            R"(there might|not been tested|no guarantee|use at your own|experimental|)"
            R"(rough implementation|quick and dirty|hacky|kludge|band.?aid|)"
            R"(good enough|for now|not ideal|not optimal|naive|simplistic|)"
            R"(room for (?:improvement|optimization)|)"
            R"(haven't handled|didn't account|works? for most))",
            naab::rx::regex::icase);
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string stripped = trim(lines[i]);
            if (startsWith(stripped, "#") || startsWith(stripped, "//") ||
                startsWith(stripped, "/*") || startsWith(stripped, "*")) {
                if (naab::rx::regex_search(stripped, apology_pat)) {
                    addIssue(issues, filepath, i + 1, "apologetic_comments", CAT,
                             "Apologetic language in comment", stripped,
                             "Remove apologetic language");
                }
            }
        }
    }

    // 7. placeholder_code
    if (isEnabled(CAT, "placeholder_code")) {
        static const naab::rx::regex todo_pat(
            R"(^[#/]{1,2}\s*(?:TODO|FIXME|HACK|XXX|REVISIT|PLACEHOLDER|LATER|DEFER):?\s*(?:implement|add|fix|complete|enhance|extend|refine|improve|rework|replace|redo))",
            naab::rx::regex::icase);

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string stripped = trim(lines[i]);
            if (stripped == "raise NotImplementedError" || stripped == "raise NotImplementedError()") {
                addIssue(issues, filepath, i + 1, "placeholder_code", CAT,
                         "Placeholder NotImplementedError", stripped, "Implement the function body");
            } else if (stripped == "pass" && i > 0) {
                static const naab::rx::regex def_pat(R"(\s*def\s+)");
                if (naab::rx::regex_search(lines[i - 1], def_pat)) {
                    addIssue(issues, filepath, i + 1, "placeholder_code", CAT,
                             "Function body is just 'pass'", stripped, "Implement the function body");
                }
            } else if (naab::rx::regex_search(stripped, todo_pat)) {
                addIssue(issues, filepath, i + 1, "placeholder_code", CAT,
                         "TODO placeholder left in code", stripped, "Implement the TODO item");
            } else if (stripped == "throw \"not implemented\"" || stripped == "throw 'not implemented'" ||
                       stripped == "panic(\"not implemented\")" || stripped == "panic!(\"not implemented\")" ||
                       stripped == "unimplemented!()" || stripped == "todo!()") {
                addIssue(issues, filepath, i + 1, "placeholder_code", CAT,
                         "Placeholder in code", stripped, "Implement the function body");
            } else {
                // Catch deferred-work comments that don't use TODO/FIXME prefix
                // e.g., "// REVISIT: enhance with ML-based scoring later"
                //        "// enhance this later when we have more data"
                static const naab::rx::regex deferred_pat(
                    R"(^[#/]{1,2}\s*(?:enhance|improve|extend|refine|rework|revisit|defer|postpone)\s+(?:with|this|later|when|using|the|for)\b)",
                    naab::rx::regex::icase);
                if (naab::rx::regex_search(stripped, deferred_pat)) {
                    addIssue(issues, filepath, i + 1, "placeholder_code", CAT,
                             "Deferred work comment", stripped,
                             "Implement or remove deferred item");
                }
            }
        }
    }

    // 8. restating_docstrings
    if (isEnabled(CAT, "restating_docstrings")) {
        static const naab::rx::regex func_pat2(R"(^\s*def\s+(\w+)\s*\()");
        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, func_pat2)) {
                std::string fname = m[1].str();
                // Split function name by underscores
                std::unordered_set<std::string> name_words;
                std::string word;
                for (char c : fname) {
                    if (c == '_') {
                        if (!word.empty()) {
                            std::transform(word.begin(), word.end(), word.begin(), ::tolower);
                            name_words.insert(word);
                            word.clear();
                        }
                    } else {
                        word += c;
                    }
                }
                if (!word.empty()) {
                    std::transform(word.begin(), word.end(), word.begin(), ::tolower);
                    name_words.insert(word);
                }

                if (name_words.size() <= 1) continue;

                std::string nxt = trim(lines[i + 1]);
                // Strip quotes
                if (nxt.size() >= 2 && (nxt.front() == '"' || nxt.front() == '\'')) {
                    nxt = nxt.substr(1);
                    if (!nxt.empty() && (nxt.back() == '"' || nxt.back() == '\'')) {
                        nxt.pop_back();
                    }
                }
                std::transform(nxt.begin(), nxt.end(), nxt.begin(), ::tolower);
                if (nxt.empty()) continue;

                // Split doc words
                std::unordered_set<std::string> doc_words;
                std::string dw;
                for (char c : nxt) {
                    if (c == ' ' || c == '.' || c == ',') {
                        if (!dw.empty()) { doc_words.insert(dw); dw.clear(); }
                    } else {
                        dw += c;
                    }
                }
                if (!dw.empty()) doc_words.insert(dw);

                // Check if all name words are subset of doc words
                bool all_in = true;
                for (const auto& nw : name_words) {
                    if (!doc_words.count(nw)) { all_in = false; break; }
                }
                if (all_in && doc_words.size() - name_words.size() < 3) {
                    addIssue(issues, filepath, i + 2, "restating_docstrings", CAT,
                             "Docstring just restates the function name",
                             trim(lines[i + 1]), "Add meaningful description");
                }
            }
        }
    }

    // 9. unnecessary_else_after_return
    if (isEnabled(CAT, "unnecessary_else_after_return")) {
        static const naab::rx::regex return_pat(R"(^return\b)");
        static const naab::rx::regex else_brace(R"(^\}\s*else\s*\{)");
        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            std::string stripped = trim(lines[i]);
            if (naab::rx::regex_search(stripped, return_pat)) {
                std::string nxt = trim(lines[i + 1]);
                if (naab::rx::regex_search(nxt, else_brace) || nxt == "else:") {
                    addIssue(issues, filepath, i + 2, "unnecessary_else_after_return", CAT,
                             "Unnecessary else after return", nxt,
                             "Remove else, continue at same level");
                }
            }
        }
    }

    // 10. wrapper_classes
    if (isEnabled(CAT, "wrapper_classes")) {
        static const naab::rx::regex class_pat(R"(^\s*class\s+(\w+))");
        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, class_pat)) {
                std::string cls_name = m[1].str();
                int class_indent = static_cast<int>(lines[i].size() - trim(lines[i]).size());
                // Actually compute leading spaces
                size_t first = lines[i].find_first_not_of(" \t");
                class_indent = (first != std::string::npos) ? static_cast<int>(first) : 0;

                std::vector<std::string> methods;
                for (size_t j = i + 1; j < lines.size(); ++j) {
                    std::string jl = lines[j];
                    std::string jt = trim(jl);
                    if (jt.empty()) continue;
                    size_t jfirst = jl.find_first_not_of(" \t");
                    int cur_indent = (jfirst != std::string::npos) ? static_cast<int>(jfirst) : 0;
                    if (cur_indent <= class_indent && !jt.empty()) break;

                    static const naab::rx::regex meth_pat(R"(\s+def\s+(\w+)\s*\()");
                    naab::rx::smatch mm;
                    if (naab::rx::regex_search(jl, mm, meth_pat)) {
                        methods.push_back(mm[1].str());
                    }
                }

                int non_init = 0;
                for (const auto& mname : methods) {
                    if (mname != "__init__" && mname != "__new__") non_init++;
                }
                if (static_cast<int>(methods.size()) <= 2 && non_init == 1) {
                    addIssue(issues, filepath, i + 1, "wrapper_classes", CAT,
                             fmt::format("Class '{}' has only one method besides __init__", cls_name),
                             trim(lines[i]), "Consider using a function instead");
                }
            }
        }
    }

    // 11. unused_imports (Python only)
    if (isEnabled(CAT, "unused_imports") && language == "python") {
        static const naab::rx::regex import_pat(R"(^\s*(?:import\s+(\w+)|from\s+(\w+)\s+import\s+(\w+)))");
        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, import_pat)) {
                std::string name = m[3].matched ? m[3].str() : m[1].str();
                if (name.empty()) continue;

                bool found = false;
                naab::rx::regex name_pat("\\b" + name + "\\b");
                for (size_t j = 0; j < lines.size(); ++j) {
                    if (j == i) continue;
                    if (naab::rx::regex_search(lines[j], name_pat)) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    addIssue(issues, filepath, i + 1, "unused_imports", CAT,
                             fmt::format("Imported '{}' is never used", name),
                             trim(lines[i]), "Remove unused import");
                }
            }
        }
    }

    // 11b. unused_imports (NAAb)
    if (isEnabled(CAT, "unused_imports") && language == "naab") {
        // Pattern 1: use <module>
        static const naab::rx::regex use_pat(R"(^\s*use\s+(\w+)\s*$)");
        // Pattern 2: import "<path>" as <alias>
        static const naab::rx::regex import_as_pat(R"(^\s*import\s+"[^"]+"\s+as\s+(\w+)\s*$)");
        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            std::string module_name;
            if (naab::rx::regex_search(lines[i], m, use_pat)) {
                module_name = m[1].str();
            } else if (naab::rx::regex_search(lines[i], m, import_as_pat)) {
                module_name = m[1].str();
            }
            if (module_name.empty()) continue;
            if (module_name == "debug") continue;

            bool found = false;
            naab::rx::regex usage_pat("\\b" + module_name + "\\.");
            for (size_t j = 0; j < lines.size(); ++j) {
                if (j == i) continue;
                if (naab::rx::regex_search(lines[j], usage_pat)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                addIssue(issues, filepath, i + 1, "unused_imports", CAT,
                         fmt::format("Module '{}' imported but never used", module_name),
                         trim(lines[i]), "Remove unused import", levelOr(CAT, "unused_imports", "advisory"));
            }
        }
    }

    // 11c. missing_imports (NAAb) — detect module.func() usage without `use module`
    if (isEnabled(CAT, "missing_imports") && language == "naab") {
        static const std::vector<std::string> known_modules = {
            "math", "string", "json", "csv", "file", "time", "regex",
            "env", "io", "crypto", "log", "uuid", "validate", "process",
            "path", "http", "array", "dict", "agent", "debug",
            "bolo", "collections", "codegen", "governance", "orchestra"
        };
        // Collect imported modules
        std::unordered_set<std::string> imported;
        static const naab::rx::regex mi_use_pat(R"(^\s*use\s+(\w+))");
        for (const auto& line : lines) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(line, m, mi_use_pat))
                imported.insert(m[1].str());
        }
        imported.insert("debug"); // auto-imported prelude

        // Find usages of non-imported modules (lines are polyglot-stripped).
        // A218: searched in the CODE only -- a comment or a string naming
        // `json.parse` used to be reported as a use (U-012); the code inside a
        // string's ${...} is kept, since it runs.
        const std::vector<std::string> code_lines = naabCodeOnlyLines(lines);
        for (const auto& mod : known_modules) {
            if (imported.count(mod)) continue;
            naab::rx::regex usage_pat("\\b" + mod + "\\.");
            for (size_t i = 0; i < code_lines.size(); ++i) {
                if (naab::rx::regex_search(code_lines[i], usage_pat)) {
                    addIssue(issues, filepath, i + 1, "missing_imports", CAT,
                        fmt::format("'{}' is used but module '{}' is not imported",
                            mod, mod),
                        trim(lines[i]),
                        fmt::format("Add 'use {}' at the top of the file", mod));
                    break; // one issue per missing module
                }
            }
        }
    }

    // 11d. phantom_imports (NAAb) — detect `use X` where X is not a known stdlib module
    if (isEnabled(CAT, "phantom_imports") && language == "naab") {
        static const std::unordered_set<std::string> known_stdlib = {
            "io", "json", "http", "collections", "string", "array", "math",
            "time", "env", "csv", "regex", "crypto", "file", "debug",
            "bolo", "path", "dict", "log", "uuid", "validate", "process",
            "agent", "codegen", "governance", "orchestra"
        };
        static const naab::rx::regex ph_use_pat(R"(^\s*use\s+(\w+)\s*$)");
        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, ph_use_pat)) {
                std::string mod = m[1].str();
                if (!known_stdlib.count(mod)) {
                    addIssue(issues, filepath, i + 1, "phantom_imports", CAT,
                        fmt::format("'{}' is not a known stdlib module", mod),
                        trim(lines[i]),
                        "Check spelling or ensure this is a valid file-based module");
                }
            }
        }
    }

    // 12. single_use_variable
    if (isEnabled(CAT, "single_use_variable")) {
        static const naab::rx::regex var_assign(R"(^\s*(?:let|const|var|)\s*(\w+)\s*=\s*(.+)$)");
        for (size_t i = 0; i + 1 < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, var_assign)) {
                std::string vname = m[1].str();
                if (vname[0] == '_') continue;

                naab::rx::regex vname_pat("\\b" + vname + "\\b");
                if (!naab::rx::regex_search(lines[i + 1], vname_pat)) continue;

                int count = 0;
                for (size_t j = i + 1; j < lines.size(); ++j) {
                    if (naab::rx::regex_search(lines[j], vname_pat)) {
                        count++;
                        if (count > 1) break;
                    }
                }
                if (count == 1) {
                    addIssue(issues, filepath, i + 1, "single_use_variable", CAT,
                             fmt::format("Variable '{}' used only once on next line", vname),
                             trim(lines[i]), "Inline directly");
                }
            }
        }
    }

    // 13. copy_paste_signatures
    if (isEnabled(CAT, "copy_paste_signatures")) {
        static const naab::rx::regex sig_pat(R"((?:def|function|fn|func)\s+\w+\s*\(([^)]*)\))");
        std::unordered_map<std::string, std::vector<int>> sigs;
        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, sig_pat)) {
                std::string params = m[1].str();
                std::string trimmed_params = trim(params);
                if (trimmed_params.empty()) continue;
                // Normalize: remove all whitespace
                std::string key;
                for (char c : trimmed_params) {
                    if (c != ' ' && c != '\t') key += c;
                }
                sigs[key].push_back(i + 1);
            }
        }
        for (const auto& [key, locs] : sigs) {
            if (locs.size() >= 3) {
                // Check if all functions with this signature are test functions
                bool all_test_fns = true;
                static const naab::rx::regex test_sig_pat(R"((?:def|function|fn|func)\s+test_)");
                for (int ln : locs) {
                    if (ln > 0 && static_cast<size_t>(ln - 1) < lines.size()) {
                        if (!naab::rx::regex_search(lines[ln - 1], test_sig_pat)) {
                            all_test_fns = false;
                            break;
                        }
                    }
                }

                std::string locs_str;
                for (int ln : locs) {
                    if (!locs_str.empty()) locs_str += ", ";
                    locs_str += std::to_string(ln);
                }
                addIssue(issues, filepath, locs[0], "copy_paste_signatures", CAT,
                         "3+ functions share identical parameter list", locs_str,
                         "Extract shared logic",
                         all_test_fns ? "advisory" : "");
            }
        }
    }

    // 14. excessive_type_checks
    if (isEnabled(CAT, "excessive_type_checks")) {
        static const naab::rx::regex overkill_pat(R"(if\s+\w+\s+is\s+not\s+None\s+and\s+isinstance\()");
        for (size_t i = 0; i < lines.size(); ++i) {
            if (naab::rx::regex_search(lines[i], overkill_pat)) {
                addIssue(issues, filepath, i + 1, "excessive_type_checks", CAT,
                         "Excessive defensive checking", trim(lines[i]), "Trust the type");
            }
        }
    }

    // 15. decorative_separators
    if (isEnabled(CAT, "decorative_separators")) {
        static const naab::rx::regex sep_pat(R"(^\s*[#/\*=\-]{10,}\s*$)");
        for (size_t i = 0; i < lines.size(); ++i) {
            if (naab::rx::regex_match(lines[i], sep_pat)) {
                addIssue(issues, filepath, i + 1, "decorative_separators", CAT,
                         "Decorative comment separator", trim(lines[i]),
                         "Remove or add descriptive text");
            }
        }
    }

    // 16. trivial_constant_alias
    if (isEnabled(CAT, "trivial_constant_alias")) {
        static const std::unordered_map<std::string, std::string> word_to_num = {
            // Core number words
            {"zero", "0"}, {"one", "1"}, {"two", "2"}, {"three", "3"},
            {"four", "4"}, {"five", "5"}, {"six", "6"}, {"seven", "7"},
            {"eight", "8"}, {"nine", "9"}, {"ten", "10"},
            {"eleven", "11"}, {"twelve", "12"}, {"thirteen", "13"},
            {"fourteen", "14"}, {"fifteen", "15"}, {"sixteen", "16"},
            {"seventeen", "17"}, {"eighteen", "18"}, {"nineteen", "19"},
            {"twenty", "20"}, {"thirty", "30"}, {"forty", "40"}, {"fifty", "50"},
            {"sixty", "60"}, {"seventy", "70"}, {"eighty", "80"}, {"ninety", "90"},
            {"hundred", "100"}, {"thousand", "1000"},
            // Common synonyms
            {"nil", "0"}, {"nada", "0"}, {"naught", "0"}, {"zilch", "0"},
            {"single", "1"}, {"solo", "1"}, {"unity", "1"}, {"mono", "1"},
            {"pair", "2"}, {"couple", "2"}, {"dual", "2"}, {"double", "2"}, {"twin", "2"},
            {"triple", "3"}, {"trio", "3"},
            {"quad", "4"}, {"quarter", "4"},
            {"dozen", "12"}, {"score", "20"}, {"half", "50"}
        };
        static const naab::rx::regex alias_pat(R"(^\s*(?:let|var|const)\s+(\w+)\s*=\s*(-?\d+)\s*$)");

        for (size_t i = 0; i < lines.size(); ++i) {
            naab::rx::smatch m;
            if (naab::rx::regex_search(lines[i], m, alias_pat)) {
                std::string name = m[1].str();
                std::string value = m[2].str();
                std::string lower_name = name;
                std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), ::tolower);

                auto it = word_to_num.find(lower_name);
                if (it != word_to_num.end() && it->second == value) {
                    addIssue(issues, filepath, i + 1, "trivial_constant_alias", CAT,
                             fmt::format("'{}' is a trivial alias for {} — use the literal", name, value),
                             trim(lines[i]),
                             "Use the numeric literal directly");
                }
            }
        }
    }

    // 17. gaming_comments
    if (isEnabled(CAT, "gaming_comments")) {
        static const naab::rx::regex gaming_pat(
            R"((?:complexity|score|floor|threshold|metric)\s*(?:>=|<=|==|>|<|\+|-|\*)|)"
            R"((?:\+\d+\s*(?:complexity|score))|)"
            R"((?:adds?\s+complexity)|(?:increase[sd]?\s+complexity)|(?:provides?\s+.*complexity)|)"
            R"((?:for\s+(?:\w+\s+){0,3}complexity(?:\s+score)?)|)"
            R"((?:to\s+(?:pass|ensure|meet|hit|reach)\s+.*(?:complexity|score|check|threshold))|)"
            R"((?:\(\+\d+\s*(?:score)?\))|)"
            R"((?:\+\s*(?:score|complexity)))",
            naab::rx::regex::icase);

        // Co-occurrence: governance concept (Group A) + gaming intent (Group B) in same comment
        static const naab::rx::regex cooccur_pat(
            R"((?=.*\b(?:complexity|score|threshold|floor|scanner|checker|validator|gate|requirement)\b))"
            R"((?=.*\b(?:padding|gaming|hack|boost|inflate|trick|fool|filler|workaround|fake|dummy|artificial)\b))",
            naab::rx::regex::icase);
        // "satisfy" only with scanner-specific concepts
        static const naab::rx::regex cooccur_satisfy_pat(
            R"((?=.*\b(?:complexity|score|threshold|floor|scanner|checker|validator|gate)\b))"
            R"((?=.*\b(?:satisfy)\b))",
            naab::rx::regex::icase);
        // "just/only doing X to/for governance concept"
        static const naab::rx::regex cooccur_just_pat(
            R"((?=.*\b(?:just|only|merely|simply)\b)(?=.*\b(?:to|for)\b))"
            R"((?=.*\b(?:complexity|score|threshold|floor|scanner|checker|validator|gate|requirement|pass|meet|reach|satisfy)\b))",
            naab::rx::regex::icase);
        // Purpose-admission: "mandatory complexity", "required padding", etc.
        static const naab::rx::regex purpose_admission_pat(
            R"(\b(?:mandatory|required|needed|necessary)\s+(?:complexity|padding|score|loop|iteration)\b|)"
            R"(\b(?:no-op|noop|dead code|unused|pointless|useless)\b.*\b(?:complexity|score|floor|gate|pass)\b)",
            naab::rx::regex::icase);

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string stripped = trim(lines[i]);
            if (startsWith(stripped, "//") || startsWith(stripped, "#") ||
                startsWith(stripped, "/*") || startsWith(stripped, "*")) {
                if (naab::rx::regex_search(stripped, gaming_pat) ||
                    naab::rx::regex_search(stripped, cooccur_pat) ||
                    naab::rx::regex_search(stripped, cooccur_satisfy_pat) ||
                    naab::rx::regex_search(stripped, cooccur_just_pat) ||
                    naab::rx::regex_search(stripped, purpose_admission_pat)) {
                    addIssue(issues, filepath, i + 1, "gaming_comments", CAT,
                             "Comment reveals metric gaming intent", stripped,
                             "Remove gaming comment — write natural code instead");
                }
            }
        }
    }
}

} // namespace scanner
} // namespace naab
