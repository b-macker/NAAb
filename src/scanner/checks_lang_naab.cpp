// NAAb Scanner — NAAb Language Checks (16 checks)
// Port from naab-q/src/checks/lang_naab.naab

#include "naab/scanner.h"
#include "naab/error_helpers.h"
#include <regex>
#include "naab/rx.h"
#include <algorithm>
#include <fstream>
#include <unordered_set>
#include <fmt/core.h>
#include <nlohmann/json.hpp>

namespace naab {
namespace scanner {

static inline std::string nb_trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t");
    return s.substr(start, end - start + 1);
}

void ScannerEngine::checkLangNaab(const std::string& filepath,
                                   const std::vector<std::string>& lines,
                                   const std::vector<std::string>& orig_lines,
                                   const std::string& content,
                                   std::vector<Issue>& issues) const {
    const std::string CAT = "lang_naab";
    bool is_module = content.find("main {") == std::string::npos &&
                     content.find("main{") == std::string::npos;

    // 1. value_semantics_bug
    if (isEnabled(CAT, "value_semantics_bug")) {
        static const naab::rx::regex get_pat(R"(^let\s+(\w+)\s*=\s*(\w+)\.get\s*\()");
        // Fix D: Also detect bracket access copies: let x = dict["key"]
        static const naab::rx::regex bracket_copy_pat(R"(^let\s+(\w+)\s*=\s*(\w+)\[")");
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            naab::rx::smatch m;
            bool is_copy = naab::rx::regex_search(s, m, get_pat);
            if (!is_copy) {
                is_copy = naab::rx::regex_search(s, m, bracket_copy_pat);
            }
            if (is_copy) {
                std::string var_name = m[1].str();
                std::string dict_name = m[2].str();

                // Scan to end of enclosing scope (brace-depth tracking)
                // instead of fixed 10-line window — catches mutations at any distance
                // within the same function/block
                std::string remaining;
                int brace_depth = 0;
                int vs_window = static_cast<int>(getNumOption(CAT, "value_semantics_bug", "max_scan_lines", 50));
                size_t max_scan = std::min(i + static_cast<size_t>(vs_window), lines.size());
                for (size_t j = i + 1; j < max_scan; ++j) {
                    std::string line_j = nb_trim(lines[j]);
                    for (char c : line_j) {
                        if (c == '{') brace_depth++;
                        if (c == '}') brace_depth--;
                    }
                    // Stop if we've left the enclosing scope
                    if (brace_depth < 0) break;
                    // Stop at next function definition
                    if (line_j.size() >= 3 &&
                        (line_j.find("fn ") == 0 || line_j.find("export fn ") == 0)) break;
                    remaining += lines[j] + "\n";
                }

                // Mutation patterns: dot-method calls OR bracket assignment
                naab::rx::regex dot_mutate_pat("\\b" + var_name + "\\.(push|set|pop|remove|insert)\\s*\\(");
                naab::rx::regex bracket_mutate_pat("\\b" + var_name + "\\[[^\\]]*\\]\\s*=");

                // Set-back patterns: parent dict updated via .set() or bracket assignment
                naab::rx::regex setback_dot_pat(dict_name + "\\.set\\s*\\(");
                naab::rx::regex setback_bracket_pat(dict_name + "\\[");

                bool has_mutation = naab::rx::regex_search(remaining, dot_mutate_pat) ||
                                    naab::rx::regex_search(remaining, bracket_mutate_pat);
                bool has_setback = naab::rx::regex_search(remaining, setback_dot_pat) ||
                                   naab::rx::regex_search(remaining, setback_bracket_pat);

                if (has_mutation && !has_setback) {
                    addIssue(issues, filepath, i + 1, "value_semantics_bug", CAT,
                             fmt::format("Value semantics: modifying '{}' without re-assigning to '{}'", var_name, dict_name),
                             s, fmt::format("Re-assign: {}[key] = {} or {}.set(key, {})", dict_name, var_name, dict_name, var_name));
                }
            }
        }
    }

    // 2. missing_null_check
    if (isEnabled(CAT, "missing_null_check")) {
        static const naab::rx::regex get_pat(R"(^let\s+\w+\s*=\s*\w+\.get\s*\([^)]+\)\s*$)");
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            if (naab::rx::regex_match(s, get_pat) && s.find("??") == std::string::npos) {
                // Check context for null handling
                std::string ctx;
                size_t start = (i >= 2) ? i - 2 : 0;
                for (size_t j = start; j < std::min(i + 3, lines.size()); ++j) {
                    ctx += lines[j] + "\n";
                }
                if (ctx.find("null") == std::string::npos) {
                    addIssue(issues, filepath, i + 1, "missing_null_check", CAT,
                             ".get() without ?? fallback", s, "Add ?? default_value");
                }
            }
        }

        // Fix E: Check for chained .get() calls — dangerous null chain
        static const naab::rx::regex chained_get(R"(\.get\s*\([^)]+\)\s*\.\s*(?:get|keys|values|push|pop|length|size)\s*\()");
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            if (naab::rx::regex_search(s, chained_get) && s.find("??") == std::string::npos) {
                std::string ctx;
                size_t start = (i >= 2) ? i - 2 : 0;
                for (size_t j = start; j < std::min(i + 3, lines.size()); ++j) {
                    ctx += lines[j] + "\n";
                }
                if (ctx.find("null") == std::string::npos) {
                    addIssue(issues, filepath, i + 1, "missing_null_check", CAT,
                             "Chained .get() — first .get() may return null, crashing the chain", s,
                             "Split into separate let + null check, or use ?? fallback");
                }
            }
        }
    }

    // 3. polyglot_no_binding
    if (isEnabled(CAT, "polyglot_no_binding")) {
        static const naab::rx::regex pat(R"(^<<\w+\s*$)");
        for (size_t i = 0; i < orig_lines.size(); ++i) {
            std::string s = nb_trim(orig_lines[i]);
            if (naab::rx::regex_match(s, pat) && s.find('[') == std::string::npos) {
                addIssue(issues, filepath, i + 1, "polyglot_no_binding", CAT,
                         "Polyglot block without variable binding", s,
                         "Add: <<python[var1, var2]");
            }
        }
    }

    // 4. throw_raw_string
    if (isEnabled(CAT, "throw_raw_string")) {
        static const naab::rx::regex pat(R"(^throw\s+['"])");
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            if (naab::rx::regex_search(s, pat)) {
                addIssue(issues, filepath, i + 1, "throw_raw_string", CAT,
                         "Throwing raw string", s,
                         "Use structured error: throw { \"code\": ..., \"message\": ... }");
            }
        }
    }

    // 5. oversized_polyglot
    if (isEnabled(CAT, "oversized_polyglot")) {
        int max_poly = static_cast<int>(getNumOption(CAT, "oversized_polyglot", "max_lines", 100));
        static const naab::rx::regex poly_open(R"(<<\w+)");
        static const naab::rx::regex poly_close(R"(^>>)");
        bool in_block = false;
        size_t block_start = 0;

        for (size_t i = 0; i < orig_lines.size(); ++i) {
            std::string s = nb_trim(orig_lines[i]);
            if (!in_block && s.find("<<") != std::string::npos && naab::rx::regex_search(s, poly_open)) {
                in_block = true;
                block_start = i;
            } else if (in_block && naab::rx::regex_match(orig_lines[i], poly_close)) {
                int block_len = static_cast<int>(i - block_start);
                if (block_len > max_poly) {
                    addIssue(issues, filepath, block_start + 1, "oversized_polyglot", CAT,
                             fmt::format("Polyglot block is {} lines (max {})", block_len, max_poly),
                             nb_trim(orig_lines[block_start]),
                             "Split into smaller blocks");
                }
                in_block = false;
            }
        }
    }

    // 6. top_level_let
    if (isEnabled(CAT, "top_level_let")) {
        static const naab::rx::regex pat(R"(^let\s+\w+)");
        for (size_t i = 0; i < lines.size(); ++i) {
            if (naab::rx::regex_search(lines[i], pat)) {
                addIssue(issues, filepath, i + 1, "top_level_let", CAT,
                         "top-level let", nb_trim(lines[i]),
                         "Move inside main {} or function");
            }
        }
    }

    // 7. arrow_lambda
    if (isEnabled(CAT, "arrow_lambda")) {
        static const naab::rx::regex pat1(R"(\(\w+\)\s*=>)");
        static const naab::rx::regex pat2(R"(=>\s*\{)");
        for (size_t i = 0; i < lines.size(); ++i) {
            if (naab::rx::regex_search(lines[i], pat1) || naab::rx::regex_search(lines[i], pat2)) {
                addIssue(issues, filepath, i + 1, "arrow_lambda", CAT,
                         "Arrow function syntax not supported", nb_trim(lines[i]),
                         "Use: fn(x) { return x * 2 }");
            }
        }
    }

    // 8. missing_export
    if (isEnabled(CAT, "missing_export") && is_module) {
        static const naab::rx::regex fn_pat(R"(^fn\s+\w+)");
        static const naab::rx::regex export_pat(R"(^export\s+)");
        for (size_t i = 0; i < lines.size(); ++i) {
            if (naab::rx::regex_search(lines[i], fn_pat) && !naab::rx::regex_search(lines[i], export_pat)) {
                addIssue(issues, filepath, i + 1, "missing_export", CAT,
                         "Function without export", nb_trim(lines[i]),
                         "Add export: export fn name()");
            }
        }
    }

    // 9. dict_bracket_access
    if (isEnabled(CAT, "dict_bracket_access")) {
        static const naab::rx::regex pat1(R"(\w+\["[^"]+"\])");           // dict["key"]
        static const naab::rx::regex pat2(R"(\w+\['[^']+'\])");           // dict['key']
        // Variable-key access: container[var_name] where var_name is 3+ chars
        // Excludes common loop indices (i, j, k, idx, index) to avoid array false positives
        static const naab::rx::regex pat3(
            R"(\b[a-z_]\w+\[\s*(?!idx\b|index\b|i\b|j\b|k\b|n\b)[a-z_]\w+\s*\])");
        static const naab::rx::regex assign_pat(R"(\w+\[[^\]]+\]\s*=\s)");  // any bracket assign

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            if (naab::rx::regex_search(s, pat1) || naab::rx::regex_search(s, pat2) || naab::rx::regex_search(s, pat3)) {
                if (naab::rx::regex_search(s, assign_pat)) continue;
                addIssue(issues, filepath, i + 1, "dict_bracket_access", CAT,
                         "Dict bracket access throws on missing key", s,
                         "Use .get(key) with ?? fallback");
            }
        }
    }

    // 10. python_return_in_block
    if (isEnabled(CAT, "python_return_in_block")) {
        static const naab::rx::regex py_open(R"(<<python)");
        static const naab::rx::regex py_close(R"(^>>)");
        static const naab::rx::regex return_pat(R"(^return\s+)");
        static const naab::rx::regex def_pat(R"(^(def|class)\s+\w+)");
        bool in_python = false;
        int py_func_depth = 0;
        int py_func_indent = -1;

        for (size_t i = 0; i < orig_lines.size(); ++i) {
            std::string s = nb_trim(orig_lines[i]);
            if (!in_python && naab::rx::regex_search(s, py_open)) {
                in_python = true;
                py_func_depth = 0;
                py_func_indent = -1;
            } else if (in_python && naab::rx::regex_match(orig_lines[i], py_close)) {
                in_python = false;
                py_func_depth = 0;
            } else if (in_python) {
                // Calculate leading whitespace (Python indentation)
                int indent = 0;
                for (size_t ci = 0; ci < orig_lines[i].size(); ++ci) {
                    if (orig_lines[i][ci] == ' ') indent++;
                    else if (orig_lines[i][ci] == '\t') indent += 4;
                    else break;
                }

                // Check if we've dedented back out of a def/class
                if (py_func_depth > 0 && !s.empty() && indent <= py_func_indent) {
                    py_func_depth = 0;
                    py_func_indent = -1;
                }

                // Entering a new def/class?
                if (naab::rx::regex_search(s, def_pat)) {
                    py_func_depth++;
                    py_func_indent = indent;
                }

                // Only flag return at TOP LEVEL of the polyglot block
                if (py_func_depth == 0 && naab::rx::regex_search(s, return_pat)) {
                    addIssue(issues, filepath, i + 1, "python_return_in_block", CAT,
                             "return in Python polyglot (SyntaxError)", s,
                             "Use print() or assign to bound variable");
                }
            }
        }
    }

    // 11. dict_key_schema_check — pre-flight verification of dict.get() keys against actual JSON files
    if (isEnabled(CAT, "dict_key_schema_check")) {
        // Phase 1: Find json.parse(file.read("path")) patterns and map var → JSON keys
        static const naab::rx::regex parse_read_pat(
            R"!!(let\s+(\w+)\s*=\s*json\.parse\s*\(\s*file\.read\s*\(\s*"([^"]+)"\s*\))!!");
        std::map<std::string, std::vector<std::string>> var_keys; // var name -> available keys

        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            naab::rx::smatch m;
            if (naab::rx::regex_search(s, m, parse_read_pat)) {
                std::string var_name = m[1].str();
                std::string json_path = m[2].str();

                // Resolve relative path from the scanned file's directory
                std::string dir;
                auto last_slash = filepath.rfind('/');
                if (last_slash != std::string::npos) dir = filepath.substr(0, last_slash + 1);
                std::string abs_path = (json_path[0] == '/') ? json_path : dir + json_path;

                // Read and parse the JSON file
                std::ifstream ifs(abs_path);
                if (ifs.good()) {
                    try {
                        nlohmann::json j = nlohmann::json::parse(ifs);
                        if (j.is_object()) {
                            std::vector<std::string> keys;
                            for (auto it = j.begin(); it != j.end(); ++it) {
                                keys.push_back(it.key());
                            }
                            var_keys[var_name] = keys;
                        }
                    } catch (...) { /* malformed JSON — skip */ }
                }
            }
        }

        // Phase 2: Find var.get("key") calls and cross-reference against known keys
        if (!var_keys.empty()) {
            static const naab::rx::regex get_key_pat(R"!!((\w+)\.get\s*\(\s*"([^"]+)"\s*\))!!");
            for (size_t i = 0; i < lines.size(); ++i) {
                std::string s = nb_trim(lines[i]);
                naab::rx::smatch m;
                std::string::const_iterator search_start = s.cbegin();
                while (naab::rx::regex_search(search_start, s.cend(), m, get_key_pat)) {
                    std::string var_name = m[1].str();
                    std::string req_key = m[2].str();
                    auto it = var_keys.find(var_name);
                    if (it != var_keys.end()) {
                        const auto& keys = it->second;
                        if (std::find(keys.begin(), keys.end(), req_key) == keys.end()) {
                            // Key not found — suggest closest match
                            auto similar = naab::error::findSimilarStrings(req_key, keys, 3);
                            std::string hint = similar.empty()
                                ? fmt::format("key \"{}\" not found in JSON", req_key)
                                : fmt::format("key \"{}\" not in JSON — did you mean \"{}\"?", req_key, similar[0]);
                            std::string avail;
                            for (size_t k = 0; k < keys.size() && k < 8; ++k) {
                                if (!avail.empty()) avail += ", ";
                                avail += "\"" + keys[k] + "\"";
                            }
                            addIssue(issues, filepath, i + 1, "dict_key_schema_check", CAT,
                                     hint, s, "Available keys: " + avail);
                        }
                    }
                    search_start = m.suffix().first;
                }
            }
        }
    }

    // 11. unsafe_args_access — args[N] without length guard or null-coalesce
    if (isEnabled(CAT, "unsafe_args_access")) {
        static const naab::rx::regex args_access_pat(R"(args\[(\d+)\])");
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            naab::rx::smatch m;
            if (naab::rx::regex_search(s, m, args_access_pat)) {
                // Safe if line contains ?? (null-coalesce)
                if (s.find("??") != std::string::npos) continue;

                // Check preceding 15 lines for a length guard
                bool has_guard = false;
                for (int j = std::max(0, static_cast<int>(i) - 15); j < static_cast<int>(i); ++j) {
                    std::string prev = nb_trim(lines[j]);
                    if (prev.find("len(args)") != std::string::npos) {
                        has_guard = true;
                        break;
                    }
                }
                if (!has_guard) {
                    addIssue(issues, filepath, static_cast<int>(i + 1),
                             "unsafe_args_access", CAT,
                             fmt::format("args[{}] accessed without length check or ?? fallback", m[1].str()),
                             s,
                             "Guard with `if len(args) > N` or use `args[N] ?? default`", levelOr(CAT, "unsafe_args_access", "advisory"));
                }
            }
        }
    }

    // 12. json_double_encode — json.dumps()/JSON.stringify() inside -> JSON blocks
    if (isEnabled(CAT, "json_double_encode")) {
        static const naab::rx::regex json_pipe_open(R"(<<\w+.*->\s*JSON)");
        static const naab::rx::regex py_close(R"(^>>)");
        static const naab::rx::regex py_dumps(R"(json\.dumps\s*\()");
        static const naab::rx::regex js_stringify(R"(JSON\.stringify\s*\()");
        bool in_json_block = false;

        for (size_t i = 0; i < orig_lines.size(); ++i) {
            std::string s = nb_trim(orig_lines[i]);
            if (!in_json_block && naab::rx::regex_search(s, json_pipe_open)) {
                in_json_block = true;
            } else if (in_json_block && naab::rx::regex_match(orig_lines[i], py_close)) {
                in_json_block = false;
            } else if (in_json_block) {
                if (naab::rx::regex_search(s, py_dumps)) {
                    addIssue(issues, filepath, i + 1, "json_double_encode", CAT,
                             "json.dumps() inside '-> JSON' block causes double-encoding",
                             s,
                             "Remove json.dumps() — the -> JSON pipe handles serialization. "
                             "Use the bare dict/list as the last expression.", levelOr(CAT, "json_double_encode", "advisory"));
                }
                if (naab::rx::regex_search(s, js_stringify)) {
                    addIssue(issues, filepath, i + 1, "json_double_encode", CAT,
                             "JSON.stringify() inside '-> JSON' block causes double-encoding",
                             s,
                             "Remove JSON.stringify() — the -> JSON pipe handles serialization. "
                             "Use the bare object as the last expression.", levelOr(CAT, "json_double_encode", "advisory"));
                }
            }
        }
    }

    // 13. hardcoded_return_value — return dict with literal 0 or "" for named keys
    if (isEnabled(CAT, "hardcoded_return_value")) {
        static const naab::rx::regex return_dict_pat(R"(return\s*\{)");
        // Match "key": <literal> where literal is 0, "", [], {}, true, false, null
        static const naab::rx::regex hardcoded_key_pat(
            "\"(\\w+)\"\\s*:\\s*(?:0|\"\"|true|false|null|\\[\\]|\\{\\})\\s*[,}]");
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            if (!naab::rx::regex_search(s, return_dict_pat)) continue;

            // Find enclosing function name — walk backward to fn declaration
            std::string func_name;
            static const naab::rx::regex fn_name_pat(R"((?:fn|function|def|func)\s+(\w+))");
            for (int k = static_cast<int>(i); k >= 0; --k) {
                naab::rx::smatch fnm;
                std::string ln = lines[k];
                if (naab::rx::regex_search(ln, fnm, fn_name_pat)) {
                    func_name = fnm[1].str();
                    break;
                }
            }

            // Skip functions that exist to return defaults/constants/fallbacks
            if (func_name.find("default") != std::string::npos ||
                func_name.find("fallback") != std::string::npos ||
                func_name.find("initial") != std::string::npos ||
                func_name.find("template") != std::string::npos ||
                func_name.find("empty") != std::string::npos) continue;

            // Collect the full return statement (may span multiple lines)
            std::string return_block = s;
            int brace_depth = 0;
            for (char c : s) {
                if (c == '{') brace_depth++;
                if (c == '}') brace_depth--;
            }
            for (size_t j = i + 1; j < lines.size() && brace_depth > 0; ++j) {
                std::string line_j = lines[j];
                return_block += " " + line_j;
                for (char c : line_j) {
                    if (c == '{') brace_depth++;
                    if (c == '}') brace_depth--;
                }
            }

            // Find hardcoded keys
            auto begin = naab::rx::sregex_iterator(return_block.begin(), return_block.end(), hardcoded_key_pat);
            auto end = naab::rx::sregex_iterator();
            for (auto it = begin; it != end; ++it) {
                std::string key = (*it)[1].str();
                // Skip common legitimately-hardcoded keys
                if (key == "success" || key == "ok" || key == "error" ||
                    key == "solved" || key == "has_cycle" || key == "validated" ||
                    key == "retry" || key == "status" || key == "enabled" ||
                    key == "version" || key == "type") continue;
                addIssue(issues, filepath, static_cast<int>(i + 1),
                         "hardcoded_return_value", CAT,
                         fmt::format("Return key \"{}\" has a hardcoded literal value — ensure it is computed from input", key),
                         s,
                         "Compute the value from input data instead of using a constant", levelOr(CAT, "hardcoded_return_value", "advisory"));
            }
        }
    }

    // 14. polyglot_magic_numbers — detect magic numbers inside polyglot blocks
    // (renumbered: was 14, still 14 — new agent checks are 15-16)
    if (isEnabled(CAT, "polyglot_magic_numbers")) {
        std::unordered_set<double> allowed = {0, 1, -1, 2, 10, 100, 1000};
        auto cfg_allowed = getNumListOption("code_quality", "magic_numbers");
        if (!cfg_allowed.empty()) {
            allowed.clear();
            for (double v : cfg_allowed) allowed.insert(v);
        }

        static const naab::rx::regex poly_open_pat(R"(<<(\w+))");
        static const naab::rx::regex poly_close_pat(R"(^\s*>>)");
        static const naab::rx::regex num_pat(R"((-?\d+\.?\d*))");
        static const naab::rx::regex py_const_def(R"(^\s*[A-Z][A-Z0-9_]*\s*=)");

        bool in_poly = false;
        std::string poly_lang;

        for (size_t i = 0; i < orig_lines.size(); ++i) {
            std::string trimmed = nb_trim(orig_lines[i]);
            naab::rx::smatch lang_match;

            if (!in_poly && naab::rx::regex_search(trimmed, lang_match, poly_open_pat)) {
                in_poly = true;
                poly_lang = lang_match[1].str();
                continue;
            }
            if (in_poly && naab::rx::regex_match(trimmed, poly_close_pat)) {
                in_poly = false;
                continue;
            }
            if (!in_poly) continue;

            if (trimmed.empty() || trimmed[0] == '#' || trimmed.rfind("//", 0) == 0) continue;
            if (trimmed.rfind("import ", 0) == 0 || trimmed.rfind("from ", 0) == 0) continue;
            if (naab::rx::regex_search(orig_lines[i], py_const_def)) continue;

            naab::rx::sregex_iterator it(orig_lines[i].begin(), orig_lines[i].end(), num_pat);
            naab::rx::sregex_iterator end;
            for (; it != end; ++it) {
                auto pos = (*it).position();
                if (pos > 0) {
                    char before = orig_lines[i][pos - 1];
                    if (std::isalnum(before) || before == '_' || before == '.') continue;
                }
                auto end_pos = pos + (*it).length();
                if (end_pos < static_cast<long>(orig_lines[i].size())) {
                    char after = orig_lines[i][end_pos];
                    if (std::isalnum(after) || after == '_' || after == '.') continue;
                }
                try {
                    double val = std::stod((*it)[1].str());
                    if (allowed.count(val) == 0 && std::abs(val) >= 3) {
                        addIssue(issues, filepath, static_cast<int>(i + 1),
                                 "polyglot_magic_numbers", CAT,
                                 fmt::format("Magic number {} in {} polyglot block",
                                             (*it)[1].str(), poly_lang),
                                 trimmed,
                                 "Extract to named constant or compute from input data");
                        break;
                    }
                } catch (...) {}
            }
        }
    }

    // 15. agent_unchecked_send — agent.send() result not checked for success or try/catch
    if (isEnabled(CAT, "agent_unchecked_send")) {
        static const naab::rx::regex send_pat(R"(=\s*agent\.send\s*\()");
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            if (!naab::rx::regex_search(s, send_pat)) continue;

            // Check if inside try block (scan backwards for unmatched try {)
            bool in_try = false;
            int brace_depth = 0;
            for (int k = static_cast<int>(i); k >= 0; --k) {
                std::string ln = nb_trim(lines[k]);
                for (auto it = ln.rbegin(); it != ln.rend(); ++it) {
                    if (*it == '}') brace_depth++;
                    else if (*it == '{') brace_depth--;
                }
                if (brace_depth < 0 && ln.find("try") != std::string::npos) {
                    in_try = true;
                    break;
                }
            }
            if (in_try) continue;

            // Check next 3 lines for .get("success") or .success check
            bool has_check = false;
            for (size_t j = i; j < std::min(i + 4, lines.size()); ++j) {
                std::string check_ln = nb_trim(lines[j]);
                if (check_ln.find(".get(\"success\")") != std::string::npos ||
                    check_ln.find(".success") != std::string::npos ||
                    check_ln.find("catch") != std::string::npos) {
                    has_check = true;
                    break;
                }
            }
            if (!has_check) {
                addIssue(issues, filepath, static_cast<int>(i + 1),
                         "agent_unchecked_send", CAT,
                         "agent.send() result not checked for success or wrapped in try/catch",
                         s, "Wrap in try/catch or check result.get(\"success\")", levelOr(CAT, "agent_unchecked_send", "advisory"));
            }
        }
    }

    // 16. agent_prompt_from_file — file.read() data sent to agent.send() without sanitization
    if (isEnabled(CAT, "agent_prompt_from_file")) {
        static const naab::rx::regex file_read_pat(R"(let\s+(\w+)\s*=\s*file\.read\s*\()");
        static const naab::rx::regex agent_send_pat(R"(agent\.send\s*\(\s*\w+\s*,\s*(\w+))");
        static const naab::rx::regex sanitize_pat(R"(sanitize_|validate_)");
        std::unordered_set<std::string> file_read_vars;
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string s = nb_trim(lines[i]);
            naab::rx::smatch m;
            if (naab::rx::regex_search(s, m, file_read_pat)) {
                file_read_vars.insert(m[1].str());
            }
            if (naab::rx::regex_search(s, m, agent_send_pat)) {
                std::string prompt_var = m[1].str();
                if (file_read_vars.count(prompt_var)) {
                    // Check if sanitized between file.read and agent.send
                    bool sanitized = false;
                    for (size_t k = 0; k < i; ++k) {
                        std::string ln = nb_trim(lines[k]);
                        if (ln.find(prompt_var) != std::string::npos &&
                            naab::rx::regex_search(ln, sanitize_pat)) {
                            sanitized = true;
                            break;
                        }
                    }
                    if (!sanitized) {
                        addIssue(issues, filepath, static_cast<int>(i + 1),
                                 "agent_prompt_from_file", CAT,
                                 "file.read() data sent to agent.send() without sanitization",
                                 s, "Sanitize file data before sending to external LLM API", levelOr(CAT, "agent_prompt_from_file", "advisory"));
                    }
                }
            }
        }
    }
}

} // namespace scanner
} // namespace naab
