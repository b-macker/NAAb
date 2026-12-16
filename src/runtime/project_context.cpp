// NAAb Project Context Awareness — Governance as a Living Partner
//
// Implements three-layer context extraction:
//   Layer 1: LLM instruction files (CLAUDE.md, .cursorrules, etc.)
//   Layer 2: Linter/formatter configs (.editorconfig, .eslintrc, etc.)
//   Layer 3: Package manifests (package.json, go.mod, etc.)
//
// govern.json always overrides. Project context supplements only.

#include "naab/project_context.h"
#include "naab/governance.h"
#include "naab/bounded_read.h"
#include "naab/language_descriptors.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <iterator>
#include <regex>
#include "naab/rx.h"
#include <algorithm>
#include <cctype>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

namespace naab {
namespace governance {

namespace fs = std::filesystem;

// A file written on Windows ends each line in CRLF, and std::getline keeps the
// CR. A directive whose last capture runs to the end of the line then holds it
// ("Prefer Go for concurrency" named the task "concurrency\r", which matches
// no task), so the directive was dropped without a word (A232, observed when
// build-windows checked the fixtures out with CRLF). Every line reader here
// drops it.
static void dropTrailingCR(std::string& line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
}

// ============================================================================
// Language Normalization
// ============================================================================

static const std::unordered_map<std::string, std::string> LANG_ALIASES = {
    {"python", "python"}, {"py", "python"}, {"python3", "python"},
    {"javascript", "javascript"}, {"js", "javascript"}, {"node", "javascript"}, {"nodejs", "javascript"},
    {"typescript", "typescript"}, {"ts", "typescript"},
    {"go", "go"}, {"golang", "go"},
    {"rust", "rust"}, {"rs", "rust"},
    {"c++", "cpp"}, {"cpp", "cpp"}, {"cxx", "cpp"},
    {"c#", "csharp"}, {"csharp", "csharp"}, {"cs", "csharp"},
    {"shell", "shell"}, {"bash", "shell"}, {"sh", "shell"}, {"zsh", "shell"},
    {"ruby", "ruby"}, {"rb", "ruby"},
    {"php", "php"},
    {"nim", "nim"},
    {"zig", "zig"},
    {"julia", "julia"}, {"jl", "julia"},
};

std::string ProjectContextLoader::normalizeLanguage(const std::string& name) {
    std::string lower;
    lower.reserve(name.size());
    for (char c : name) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto it = LANG_ALIASES.find(lower);
    return it != LANG_ALIASES.end() ? it->second : lower;
}

// ============================================================================
// Task Normalization
// ============================================================================

static const std::unordered_map<std::string, std::string> TASK_KEYWORDS = {
    {"concurrency", "concurrency"}, {"parallel", "concurrency"}, {"async", "concurrency"},
    {"goroutine", "concurrency"}, {"thread", "concurrency"},
    {"math", "numerical_operations"}, {"numerical", "numerical_operations"},
    {"computation", "numerical_operations"}, {"calculation", "numerical_operations"},
    {"algorithm", "numerical_operations"},
    {"string", "string_processing"}, {"text", "string_processing"},
    {"parsing", "string_processing"}, {"regex", "string_processing"}, {"format", "string_processing"},
    {"file", "file_operations"}, {"filesystem", "file_operations"}, {"io", "file_operations"},
    {"directory", "file_operations"}, {"path", "file_operations"},
    {"web", "web_apis"}, {"api", "web_apis"}, {"http", "web_apis"},
    {"rest", "web_apis"}, {"fetch", "web_apis"},
    {"json", "json_processing"}, {"data", "json_processing"},
    {"serialization", "json_processing"}, {"marshal", "json_processing"},
    {"cli", "cli_tools"}, {"command", "cli_tools"}, {"shell", "cli_tools"},
    {"script", "cli_tools"}, {"tool", "cli_tools"},
    {"system", "systems_operations"}, {"memory", "systems_operations"},
    {"performance", "systems_operations"}, {"low-level", "systems_operations"},
};

std::string ProjectContextLoader::normalizeTask(const std::string& task) {
    std::string lower;
    lower.reserve(task.size());
    for (char c : task) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    // Try direct match first
    auto it = TASK_KEYWORDS.find(lower);
    if (it != TASK_KEYWORDS.end()) return it->second;

    // Try each keyword as substring
    for (auto& [keyword, category] : TASK_KEYWORDS) {
        if (lower.find(keyword) != std::string::npos) return category;
    }
    return "";
}

// ============================================================================
// Function-to-Language Inference
// ============================================================================

std::string ProjectContextLoader::inferLanguageFromFunction(const std::string& func_name) {
    // Known function → language mappings
    if (func_name.find("os.system") != std::string::npos ||
        func_name.find("subprocess") != std::string::npos ||
        func_name.find("pickle") != std::string::npos ||
        func_name == "exec") return "python";
    if (func_name.find("console.log") != std::string::npos ||
        func_name.find("document.") != std::string::npos ||
        func_name == "require") return "javascript";
    if (func_name.find("fmt.Println") != std::string::npos) return "go";
    if (func_name.find("println!") != std::string::npos) return "rust";
    // eval() is ambiguous — applies to python + javascript
    if (func_name == "eval") return "";  // apply to all
    return "";
}

// ============================================================================
// Rule ID Generation
// ============================================================================

std::string ProjectContextLoader::generateRuleId(
    ContextLayer layer, const std::string& file,
    const std::string& category, const std::string& key) {
    std::string prefix;
    switch (layer) {
        case ContextLayer::LLM:      prefix = "ctx-llm"; break;
        case ContextLayer::LINTER:   prefix = "ctx-lint"; break;
        case ContextLayer::MANIFEST: prefix = "ctx-manifest"; break;
    }

    // Clean the key: lowercase, replace spaces with dashes
    std::string clean_key;
    for (char c : key) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') {
            clean_key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        } else if (c == ' ') {
            clean_key += '-';
        }
    }

    if (layer == ContextLayer::MANIFEST) {
        return fmt::format("{}-{}", prefix, clean_key);
    }

    // For LLM/LINTER, include a shortened file reference
    std::string short_file;
    for (char c : file) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            short_file += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    if (short_file.size() > 10) short_file = short_file.substr(0, 10);

    return fmt::format("{}-{}-{}", prefix, category, clean_key);
}

// ============================================================================
// Markdown Formatting Stripping
// ============================================================================

std::string ProjectContextLoader::stripMarkdownFormatting(const std::string& line) {
    std::string result = line;

    // Strip bold/italic markers
    // **text** or __text__
    static const naab::rx::regex bold_re(R"(\*\*([^*]+)\*\*)");
    result = naab::rx::regex_replace(result, bold_re, "$1");
    static const naab::rx::regex italic_re(R"(\*([^*]+)\*)");
    result = naab::rx::regex_replace(result, italic_re, "$1");

    // Strip leading bullet markers: "- ", "* ", "1. ", "2. "
    static const naab::rx::regex bullet_re(R"(^\s*[-*]\s+)");
    result = naab::rx::regex_replace(result, bullet_re, "");
    static const naab::rx::regex numbered_re(R"(^\s*\d+\.\s+)");
    result = naab::rx::regex_replace(result, numbered_re, "");

    return result;
}

// ============================================================================
// File Walking (Upward from start_dir)
// ============================================================================

std::vector<std::string> ProjectContextLoader::walkUpward(
    const std::string& start_dir,
    const std::vector<std::string>& filenames,
    const ProjectContextConfig& config) {

    std::vector<std::string> found;
    std::unordered_set<std::string> ignore_set(config.ignore_files.begin(),
                                                config.ignore_files.end());

    fs::path dir(start_dir);
    while (true) {
        for (auto& name : filenames) {
            // Handle paths with subdirectories (e.g., ".github/copilot-instructions.md")
            fs::path candidate = dir / name;
            try {
                if (fs::exists(candidate) && fs::is_regular_file(candidate)) {
                    std::string fname = fs::path(name).filename().string();
                    // For paths like ".github/copilot-instructions.md", use the filename
                    if (name.find('/') != std::string::npos) {
                        fname = name;  // keep relative path for identification
                    }
                    if (ignore_set.count(fname)) continue;

                    // Check file size
                    auto size_kb = static_cast<int>(fs::file_size(candidate) / 1024);
                    if (config.max_file_size_kb > 0 && size_kb > config.max_file_size_kb) {
                        // Will be reported as skipped
                        continue;
                    }

                    // A symbolic link is never read (parseMarkdownFile(),
                    // V-RT-014); skipping it here keeps it from standing in
                    // for the file it names below.
                    std::error_code lec;
                    if (fs::is_symlink(candidate, lec)) continue;
                    // One file under two names (gemini.md / GEMINI.md where
                    // case is ignored) is read once.
                    bool seen = false;
                    for (const auto& f : found) {
                        std::error_code eq;
                        if (fs::equivalent(f, candidate, eq) && !eq) { seen = true; break; }
                    }
                    if (seen) continue;
                    found.push_back(candidate.string());
                }
            } catch (const std::exception& e) {
                fprintf(stderr, "[project] Warning: directory scan failed: %s\n", e.what());
            } catch (...) {
                fprintf(stderr, "[project] Warning: directory scan failed: unknown error\n");
            }
        }

        fs::path parent = dir.parent_path();
        if (parent == dir) break;  // Reached root
        dir = parent;
    }

    return found;
}

// ============================================================================
// Layer 1: LLM Instruction Files
// ============================================================================

// A307: AGENTS.md and upper-case GEMINI.md were never read, though they were
// 48% of 140 published instruction files measured (A308's corpus). Where the
// filesystem ignores case, gemini.md and GEMINI.md are one file; walkUpward()
// reads each file once.
static const std::vector<std::string> LLM_FILES = {
    "CLAUDE.md",
    "AGENTS.md",
    ".cursorrules",
    ".github/copilot-instructions.md",
    "gemini.md",
    "GEMINI.md",
    ".claude/settings.json",
    ".gemini/settings.json",
    ".aider.conf.yml",
    ".continue/config.json",
};

std::vector<ContextExtraction> ProjectContextLoader::discoverAndParseLLMFiles(
    const std::string& dir, const ProjectContextConfig& config) {

    std::vector<ContextExtraction> all;
    if (!config.sources.llm) return all;

    // Combine standard files with watch_files
    std::vector<std::string> search_files = LLM_FILES;
    for (auto& wf : config.watch_files) {
        search_files.push_back(wf);
    }

    auto found = walkUpward(dir, search_files, config);

    for (auto& path : found) {
        std::string filename = fs::path(path).filename().string();
        try {
            auto extractions = parseMarkdownFile(path, filename);
            all.insert(all.end(), extractions.begin(), extractions.end());
        } catch (const std::exception& e) {
            fprintf(stderr, "[project] Warning: failed to parse %s: %s\n", path.c_str(), e.what());
        } catch (...) {
            fprintf(stderr, "[project] Warning: failed to parse %s: unknown error\n", path.c_str());
        }
    }

    return all;
}

std::vector<ContextExtraction> ProjectContextLoader::parseMarkdownFile(
    const std::string& path, const std::string& filename) {

    std::vector<ContextExtraction> results;

    // V-RT-014 (R24): size-cap + reject symlinks so a workspace cannot point
    // README.md at /dev/zero to OOM naab-gov during context scanning.
    auto buffered = naab::readFileBounded(path);
    if (!buffered) return results;
    std::istringstream ifs(*buffered);

    std::string line;
    int line_num = 0;
    bool in_code_block = false;
    std::string current_section;

    while (std::getline(ifs, line)) {
        dropTrailingCR(line);
        line_num++;

        // Track code blocks (``` fences)
        if (line.find("```") != std::string::npos) {
            // Count backticks at start
            size_t backtick_count = 0;
            size_t pos = line.find_first_not_of(" \t");
            if (pos != std::string::npos) {
                while (pos + backtick_count < line.size() && line[pos + backtick_count] == '`') {
                    backtick_count++;
                }
            }
            if (backtick_count >= 3) {
                in_code_block = !in_code_block;
                continue;
            }
        }

        // Skip code block contents
        if (in_code_block) continue;

        // Skip indented code blocks (4+ spaces)
        {
            size_t indent = 0;
            while (indent < line.size() && line[indent] == ' ') indent++;
            if (indent >= 4 && !line.empty()) continue;
        }

        // Track headings for section awareness
        if (line.size() > 2 && line[0] == '#') {
            // Extract heading text
            size_t i = 0;
            while (i < line.size() && line[i] == '#') i++;
            while (i < line.size() && line[i] == ' ') i++;
            current_section = line.substr(i);
            // Lowercase for matching
            std::transform(current_section.begin(), current_section.end(),
                          current_section.begin(),
                          [](unsigned char c) { return std::tolower(c); });
            continue;
        }

        // Skip empty lines
        if (line.find_first_not_of(" \t") == std::string::npos) continue;

        // Skip blockquotes (weaker signal)
        if (line.find_first_not_of(" \t") != std::string::npos &&
            line[line.find_first_not_of(" \t")] == '>') continue;

        // Extract directives from this line. A319: a line the reader fails on
        // loses only itself, and is listed. A throw here used to end the
        // whole file (the caller catches per file), so one line such as "Use
        // 99999999999 spaces" (std::stoi out of range) dropped every rule the
        // file's other lines wrote, with one warning (observed).
        try {
            extractFromLine(line, line_num, filename, path, current_section, results);
        } catch (const std::exception&) {
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LLM, filename, "req", std::to_string(line_num));
            ext.layer = ContextLayer::LLM;
            ext.source_file = filename;
            ext.source_path = path;
            ext.line_number = line_num;
            ext.category = "requirement";
            std::string text = stripMarkdownFormatting(line);
            const size_t first = text.find_first_not_of(" \t");
            text = first == std::string::npos ? std::string() : text.substr(first);
            if (text.size() > 160) text = text.substr(0, 157) + "...";
            ext.directive = text;
            ext.original_line = line;
            ext.status = "unrecognized";
            ext.skip_reason = "The reader failed on this line";
            ext.enforcement = "not_recognised";
            ext.enforcement_reason = "the reader failed on this line: no rule was taken from it";
            ext.confidence = 0;
            results.push_back(ext);
        }
    }

    return results;
}

// ---- Lists of names after "never use" / "never call" / "never import" ----
//
// "Never call round() or abs() in Python." kept only round (observed): the
// pattern read one name and stopped. And "Never use ruby." read `ruby.` as a
// name, so a ban on the text `ruby.` refused an unrelated `ruby.upper()`
// (observed). parseNameList() reads every item of a list -- separated by ",",
// "/", "or", "and", "nor" -- and a name never ends in a dot: dots join two
// parts of a name (`os.system`), and one that ends the sentence is the
// sentence's. `c++` and `c#` are names too (language names).
namespace {
// A308 (the owner's decision of 2026-12-13): an instruction file's line
// writes a ban only when it shows the name as code -- written as a call
// (`name(`), dotted (`os.getenv`), or in a code span (`` `name` ``). Measured
// on 140 published instruction files, 20 of the 22 bans the reader wrote
// banned an ordinary word from a sentence ("do NOT use the enum" banned
// `the`), and a ban refuses that word as a name in every language (A212).
// Such a line is listed as a requirement the reader did not recognise.
bool codeShapedName(const std::string& name, const std::string& line) {
    if (name.empty()) return false;
    return name.find('.') != std::string::npos ||
           line.find(name + "(") != std::string::npos ||
           line.find("`" + name) != std::string::npos;
}

// A316 (the owner's decision of 2026-12-14): a line writes a rule only when
// its "never / don't / do not ..." is an INSTRUCTION -- it opens its clause:
// the start of the line, or after . ! ? ; : ( , an em or en dash, a spaced
// hyphen or a joining word, with nothing before it but words that address
// the reader ("you must never", "we don't", "please don't"). "These sections never call
// `reset()`" describes code and writes nothing. Measured on 140 published
// instruction files (docs/requirement-status-measurement.md): every real
// instruction a shape matched opened its clause; 7 of 17 misreads did not.
bool isClauseBoundaryWord(const std::string& w) {
    static const char* const kWords[] = {"and", "but", "so", "then", "or", "also"};
    for (const char* k : kWords) if (w == k) return true;
    return false;
}
bool isAddressWord(const std::string& w) {
    // a personal subject states a norm ("we never use", "you must not"); a
    // noun subject ("these sections never call") describes code
    static const char* const kWords[] = {"you", "we", "please", "must", "should", "shall", "will",
                                         "just", "simply", "absolutely", "really", "always"};
    for (const char* k : kWords) if (w == k) return true;
    return false;
}
bool opensClause(const std::string& line, size_t pos) {
    size_t i = pos;
    while (i > 0) {
        const char c = line[i - 1];
        if (std::isspace(static_cast<unsigned char>(c))) { --i; continue; }
        if (c == '.' || c == '!' || c == '?' || c == ';' || c == ':' || c == '(' || c == ',')
            return true;
        if (static_cast<unsigned char>(c) >= 0x80) {
            // an em or en dash (U+2014, U+2013: E2 80 94 / E2 80 93)
            if (i >= 3 && static_cast<unsigned char>(line[i - 3]) == 0xE2 &&
                static_cast<unsigned char>(line[i - 2]) == 0x80 &&
                (static_cast<unsigned char>(c) == 0x94 || static_cast<unsigned char>(c) == 0x93))
                return true;
            return false;
        }
        if (c == '-') {
            // a list marker or a spaced dash: a boundary; part of a word: not
            const bool before = i < 2 || std::isspace(static_cast<unsigned char>(line[i - 2]));
            if (before) return true;
            return false;
        }
        if (std::isalpha(static_cast<unsigned char>(c))) {
            size_t e = i;
            while (i > 0 && (std::isalpha(static_cast<unsigned char>(line[i - 1])) || line[i - 1] == '\'')) --i;
            std::string w = line.substr(i, e - i);
            for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (isClauseBoundaryWord(w)) return true;
            if (!isAddressWord(w)) return false;
            continue;
        }
        --i;  // markup: * _ ` " ' # > digits
    }
    return true;  // the start of the line
}
// Whether the clause ends right after `pos` (only markup until punctuation or
// the end): "No `eval`." is a whole instruction, "(no `x` inheritance)" is not.
bool closesClause(const std::string& line, size_t pos) {
    size_t i = pos;
    while (i < line.size()) {
        const char c = line[i];
        if (c == '`' || c == '*' || c == '_' || c == '"' || c == '\'' || std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        return c == '.' || c == '!' || c == '?' || c == ';' || c == ',' || c == ':' ||
               static_cast<unsigned char>(c) == 0xE2;  // a dash
    }
    return true;
}

// A318 (the owner's decision of 2026-12-16: fix the bans A316 left misread).
// An instruction can be an instruction and still not be a rule for the whole
// project. Measured on 140 published instruction files, the 4 misread bans
// left after A316 were all of three shapes, reproduced here with paraphrased
// lines (test_requirement_status.sh RS-14):
//
// 1. A scope before it: "Cloudflare Workers: do NOT import `fs`" asks for
//    something in part of the project, and a ban refuses it everywhere.
//    The clause the instruction opens is scoped when the text before its
//    ':' / dash / ',' in the same sentence names a part of a project -- a
//    path or file name, or one of kScopeWords. A topic ("Security:",
//    "Important:", "For safety,") is not a part of a project, and a
//    condition on an activity ("When handling user input,") is not either:
//    both stay project-wide.
// 2. A command-line tool: "Never use `pip`; use `uv`" is about a command the
//    coding assistant runs, not a function a program calls. kToolNames is
//    package managers, version control and build tools only -- commands that
//    change the project; sudo, curl, rm and the like stay banned names.
// 3. A code span describing a kind of thing: "Never use `path`
//    dependencies", "Don't use `any` types" -- the span modifies the noun
//    after it. A span followed by a code noun ("`print` statements",
//    "`eval` calls") still names the thing to refuse.
//
// Each writes no rule; the line is listed as not recognised with the reason.
bool isScopeWord(const std::string& w) {
    static const char* const kScopeWords[] = {
        "worker", "workers", "runtime", "runtimes", "browser", "browsers", "frontend", "front-end",
        "backend", "back-end", "server", "servers", "server-side", "client", "clients", "client-side",
        "edge", "lambda", "lambdas", "test", "tests", "testing", "spec", "specs", "fixture",
        "fixtures", "script", "scripts", "example", "examples", "notebook", "notebooks", "migration",
        "migrations", "cli", "production", "staging", "development", "dev", "benchmark", "benchmarks",
        "demo", "demos", "template", "templates", "plugin", "plugins", "extension", "extensions",
        "docs", "documentation", "container", "containers", "ios", "android", "mobile", "wasm",
        "webassembly"};
    for (const char* k : kScopeWords) if (w == k) return true;
    return false;
}
bool isToolName(const std::string& lower_name) {
    static const char* const kToolNames[] = {
        "pip", "pip3", "pipx", "uv", "uvx", "poetry", "pipenv", "conda", "mamba", "virtualenv",
        "tox", "nox", "twine", "npm", "npx", "yarn", "pnpm", "bun", "bunx", "cargo", "rustup",
        "gem", "composer", "brew", "git", "gh", "make", "cmake", "docker", "kubectl", "helm",
        "terraform", "nvm", "pyenv"};
    for (const char* k : kToolNames) if (lower_name == k) return true;
    return false;
}
// The words a part of a project is named by: a path or file name, or a scope
// word. `text` is the clause's leading text, as written.
bool namesProjectPart(const std::string& text) {
    std::string w;
    auto judge = [&](const std::string& tok) -> bool {
        if (tok.empty()) return false;
        if (tok.find('/') != std::string::npos) return true;
        // a file name: letters, then a dot and a short extension
        const size_t dot = tok.rfind('.');
        if (dot != std::string::npos && dot > 0 && dot + 1 < tok.size() && tok.size() - dot - 1 <= 5) {
            bool ext_ok = true;
            for (size_t k = dot + 1; k < tok.size(); ++k)
                ext_ok = ext_ok && std::isalnum(static_cast<unsigned char>(tok[k]));
            if (ext_ok && std::isalpha(static_cast<unsigned char>(tok[0]))) return true;
        }
        std::string lw;
        for (char c : tok) lw += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        while (!lw.empty() && (lw.back() == '.' || lw.back() == '-')) lw.pop_back();
        return isScopeWord(lw);
    };
    for (char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '.' || c == '_' || c == '-') {
            w += c;
        } else {
            if (judge(w)) return true;
            w.clear();
        }
    }
    return judge(w);
}
// Whether the clause opened at `pos` is scoped to a part of the project by the
// text before it in the same sentence (shape 1 above). Only a clause after
// ':', a dash or ',' has leading text of its own; one after the start, a
// sentence end, ';' or a joining word stands alone.
bool scopedClause(const std::string& line, size_t pos) {
    size_t i = pos;
    size_t boundary = std::string::npos;
    while (i > 0) {
        const char c = line[i - 1];
        if (std::isspace(static_cast<unsigned char>(c))) { --i; continue; }
        if (c == ':' || c == ',') { boundary = i - 1; break; }
        if (c == '.' || c == '!' || c == '?' || c == ';' || c == '(') return false;
        if (static_cast<unsigned char>(c) >= 0x80) {
            if (i >= 3 && static_cast<unsigned char>(line[i - 3]) == 0xE2 &&
                static_cast<unsigned char>(line[i - 2]) == 0x80 &&
                (static_cast<unsigned char>(c) == 0x94 || static_cast<unsigned char>(c) == 0x93)) {
                boundary = i - 3;
                break;
            }
            return false;
        }
        if (c == '-') {
            if (i < 2 || std::isspace(static_cast<unsigned char>(line[i - 2]))) {
                if (i < 2) return false;   // a list marker: the start of the line
                boundary = i - 1;
                break;
            }
            return false;
        }
        if (std::isalpha(static_cast<unsigned char>(c))) {
            // an address word ("we never") is skipped as opensClause() skips
            // it; a joining word ends the search: the clause stands alone
            size_t e = i;
            while (i > 0 && (std::isalpha(static_cast<unsigned char>(line[i - 1])) || line[i - 1] == '\'')) --i;
            std::string w = line.substr(i, e - i);
            for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if (w == "and" || w == "but" || w == "so" || w == "then" || w == "or" || w == "also") return false;
            continue;
        }
        --i;
    }
    if (boundary == std::string::npos) return false;
    // The leading text: from the last sentence end before the boundary
    size_t start = 0;
    for (size_t k = boundary; k > 0; --k) {
        const char c = line[k - 1];
        if ((c == '.' || c == '!' || c == '?' || c == ';') &&
            (k >= line.size() || std::isspace(static_cast<unsigned char>(line[k])))) {
            start = k;
            break;
        }
    }
    return namesProjectPart(line.substr(start, boundary - start));
}
// Shape 3: a single name in a code span (no call, no dot) followed directly by
// a word that is neither a function word nor a code noun modifies that word.
bool spanModifiesNoun(const std::string& line, size_t end) {
    size_t p = end;
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
    size_t b = p;
    while (p < line.size() && (std::isalpha(static_cast<unsigned char>(line[p])) || line[p] == '-')) ++p;
    if (p == b) return false;
    std::string w = line.substr(b, p - b);
    for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    static const char* const kFunctionWords[] = {
        "in", "on", "at", "to", "for", "from", "with", "without", "within", "inside", "outside", "into",
        "onto", "by", "as", "or", "and", "nor", "but", "if", "when", "unless", "until", "while",
        "because", "since", "so", "then", "here", "there", "anywhere", "anymore", "ever", "again",
        "directly", "instead", "except", "over", "under", "during", "before", "after", "even", "unnecessarily",
        "manually", "explicitly", "either", "anyway", "is", "are", "unless", "where", "which", "that"};
    static const char* const kCodeNouns[] = {
        "statement", "statements", "call", "calls", "function", "functions", "method", "methods",
        "keyword", "keywords", "builtin", "builtins", "built-in", "built-ins", "operator", "operators",
        "expression", "expressions", "command", "commands"};
    for (const char* k : kFunctionWords) if (w == k) return false;
    for (const char* k : kCodeNouns) if (w == k) return false;
    return true;
}

struct ListedName {
    std::string name;   // as written, without "()"
    bool call = false;  // written with "()"
    bool span = false;  // written in a code span
};
bool nameStart(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool nameChar(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
// One name at `pos`, or "" (pos unchanged).
std::string readListedName(const std::string& s, size_t& pos, bool& call) {
    size_t p = pos;
    // A308: a name in a code span (`pickle`, `round()`) is read without its
    // backticks. The reader used to stop at the opening backtick, so a name
    // written as code was never read, and "never import from `x`" banned
    // the word "from".
    const bool span = p < s.size() && s[p] == '`';
    if (span) ++p;
    if (p >= s.size() || !nameStart(s[p])) return "";
    std::string out;
    while (true) {
        size_t b = p;
        while (p < s.size() && nameChar(s[p])) ++p;
        out += s.substr(b, p - b);
        if (p + 1 < s.size() && s[p] == '+' && s[p + 1] == '+') { out += "++"; p += 2; }
        else if (p < s.size() && s[p] == '#') { out += "#"; ++p; }
        if (p + 1 < s.size() && s[p] == '.' && nameStart(s[p + 1])) { out += '.'; ++p; continue; }
        break;
    }
    call = false;
    if (p + 1 < s.size() && s[p] == '(' && s[p + 1] == ')') { call = true; p += 2; }
    if (span) {
        if (p >= s.size() || s[p] != '`') return "";   // not a code span of one name
        ++p;
    }
    pos = p;
    return out;
}
void skipSpaces(const std::string& s, size_t& p) {
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
}
bool eatWord(const std::string& lower, size_t& p, const char* w) {
    const size_t n = std::strlen(w);
    if (lower.compare(p, n, w) != 0) return false;
    if (p + n < lower.size() && nameChar(lower[p + n])) return false;
    p += n;
    return true;
}
// Items from `pos`; `end` is where the list stopped.
std::vector<ListedName> parseNameList(const std::string& s, size_t pos, size_t& end) {
    std::string lower(s);
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    std::vector<ListedName> out;
    size_t p = pos;
    skipSpaces(s, p);
    ListedName first;
    first.span = p < s.size() && s[p] == '`';
    first.name = readListedName(s, p, first.call);
    if (first.name.empty()) { end = pos; return out; }
    out.push_back(first);
    end = p;
    while (true) {
        size_t q = end;
        skipSpaces(s, q);
        bool sep = false;
        if (q < s.size() && (s[q] == ',' || s[q] == '/')) { ++q; sep = true; skipSpaces(s, q); }
        if (eatWord(lower, q, "or") || eatWord(lower, q, "and") || eatWord(lower, q, "nor")) {
            sep = true; skipSpaces(s, q);
        }
        if (!sep) break;
        ListedName item;
        size_t r = q;
        item.span = r < s.size() && s[r] == '`';
        item.name = readListedName(s, r, item.call);
        if (item.name.empty()) break;
        out.push_back(item);
        end = r;
    }
    return out;
}
// True when text other than closing punctuation follows the list, before the
// sentence ends: "Never use ruby for scripts" is qualified, "Never use ruby."
// and "Never use ruby; use python." are not.
// Words that usually mark a written requirement (screened). Matched on the
// lower-cased line as whole words.
bool looksLikeRequirement(const std::string& lower) {
    static const naab::rx::regex re(
        R"((^|[^a-z])(never|must|mustn'?t|shall|always|don'?t|do not|avoid|required|forbidden|prohibited|only use|only allow|not allowed|not permitted)([^a-z]|$))");
    return naab::rx::regex_search(lower, re);
}
// A318 (a): weaker words that mark a requirement only in a line that reads
// as an instruction (ProjectContextLoader::readsAsInstruction()): "Tests
// should pass before merging", "Only read files in ./data", "Keep functions
// small", "Prefer `pathlib`". Alone they are common in descriptions ("this
// module only parses", "requires Python 3.10"), so the instruction test
// decides. Screened, like the words above.
bool looksLikeWeakRequirement(const std::string& lower) {
    static const naab::rx::regex re(
        R"((^|[^a-z])(should|shouldn'?t|needs?|require[sd]?|only|prefer|keep)([^a-z]|$))");
    return naab::rx::regex_search(lower, re);
}
bool qualifiedAfter(const std::string& s, size_t end) {
    size_t p = end;
    skipSpaces(s, p);
    if (p >= s.size()) return false;
    return std::string(".;:!").find(s[p]) == std::string::npos;
}
}  // namespace

void ProjectContextLoader::extractFromLine(
    const std::string& raw_line, int line_num,
    const std::string& source_file, const std::string& source_path,
    const std::string& section,
    std::vector<ContextExtraction>& out) {

    std::string line = stripMarkdownFormatting(raw_line);

    // Lowercase for pattern matching
    std::string lower;
    lower.reserve(line.size());
    for (char c : line) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    // Skip lines under sections that are primarily examples/code/setup
    // Only skip if the section NAME starts with these words (not just contains them)
    if (section.substr(0, 7) == "example" ||
        section.substr(0, 4) == "code" ||
        section.substr(0, 5) == "setup") {
        return;
    }
    const size_t before = out.size();
    // A318: why a rule this line asks for was not written, when one was not
    // (a scope, a tool, a span describing a kind of thing); listed below
    std::string not_written;

    // ---- Language Preference Patterns ----

    // "always use <lang>" / "only use <lang>" / "must use <lang>"
    {
        naab::rx::regex re(R"((?:always|only|must)\s+use\s+(\w+))", naab::rx::regex::icase);
        naab::rx::smatch m;
        if (naab::rx::regex_search(line, m, re)) {
            std::string lang = normalizeLanguage(m[1].str());
            if (!lang.empty() && LANG_ALIASES.count(lang)) {
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang", "prefer-" + lang);
                ext.layer = ContextLayer::LLM;
                ext.source_file = source_file;
                ext.source_path = source_path;
                ext.line_number = line_num;
                ext.category = "language";
                ext.directive = fmt::format("strong preference for {}", lang);
                ext.mapped_rule = "optimization: all tasks +" + std::to_string(10);
                ext.original_line = raw_line;
                ext.confidence = 80;
                ext.language = lang;
                ext.score_boost = 10;
                out.push_back(ext);
            }
        }
    }

    // "prefer <lang>" / "default to <lang>"
    {
        naab::rx::regex re(R"((?:prefer|default\s+to)\s+(\w+?)(?:\s+for\s+(.+?))?(?:\.|,|$))", naab::rx::regex::icase);
        naab::rx::smatch m;
        if (naab::rx::regex_search(line, m, re)) {
            std::string lang = normalizeLanguage(m[1].str());
            std::string task_str = m[2].matched ? m[2].str() : "";
            if (!lang.empty() && LANG_ALIASES.count(lang)) {
                ContextExtraction ext;
                ext.layer = ContextLayer::LLM;
                ext.source_file = source_file;
                ext.source_path = source_path;
                ext.line_number = line_num;
                ext.category = "language";
                ext.original_line = raw_line;
                ext.confidence = 80;
                ext.language = lang;

                if (!task_str.empty()) {
                    ext.task = normalizeTask(task_str);
                    if (!ext.task.empty()) {
                        ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang",
                                                "task-" + lang + "-" + ext.task);
                        ext.directive = fmt::format("prefer {} for {}", lang, ext.task);
                        ext.mapped_rule = fmt::format("optimization:{} +15", ext.task);
                        ext.score_boost = 15;
                    } else {
                        ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang", "prefer-" + lang);
                        ext.directive = fmt::format("prefer {}", lang);
                        ext.mapped_rule = "optimization: all tasks +10";
                        ext.score_boost = 10;
                    }
                } else {
                    ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang", "prefer-" + lang);
                    ext.directive = fmt::format("prefer {}", lang);
                    ext.mapped_rule = "optimization: all tasks +10";
                    ext.score_boost = 10;
                }
                out.push_back(ext);
            }
        }
    }

    // "use <lang> for <task>"
    {
        naab::rx::regex re(R"(use\s+(\w+)\s+(?:for|when)\s+(.+?)(?:\.|,|$))", naab::rx::regex::icase);
        naab::rx::smatch m;
        if (naab::rx::regex_search(line, m, re)) {
            std::string lang = normalizeLanguage(m[1].str());
            std::string task_str = m[2].str();
            if (!lang.empty() && LANG_ALIASES.count(lang)) {
                std::string task = normalizeTask(task_str);
                if (!task.empty()) {
                    ContextExtraction ext;
                    ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang",
                                            "task-" + lang + "-" + task);
                    ext.layer = ContextLayer::LLM;
                    ext.source_file = source_file;
                    ext.source_path = source_path;
                    ext.line_number = line_num;
                    ext.category = "language";
                    ext.directive = fmt::format("use {} for {}", lang, task);
                    ext.mapped_rule = fmt::format("optimization:{} +15", task);
                    ext.original_line = raw_line;
                    ext.confidence = 80;
                    ext.language = lang;
                    ext.task = task;
                    ext.score_boost = 15;
                    out.push_back(ext);
                }
            }
        }
    }

    // "never use <lang>" / "don't use <lang>" / "avoid <lang>", and
    // "never use <func>()" / "don't call <func>" -- every item of a list
    // (parseNameList()), and every such phrase on the line.
    //
    // A language: "never use X" and "don't/do not use X", with nothing after
    // the list but the end of the sentence, BLOCK the language (the owner's
    // decision of 2026-12-13: it used to change a preference score only, and
    // was labelled APPLIED while Ruby still ran -- observed). "avoid X", and a
    // qualified sentence ("never use X for scripts"), stay a preference.
    // Anything else named is banned as before (A212: a ban whose language
    // NAAb cannot infer is added to every language).
    {
        static const naab::rx::regex re(R"((never|don'?t|do\s+not|avoid)\s+(use|using|call|calling)\s+)", naab::rx::regex::icase);
        auto begin = naab::rx::sregex_iterator(line.begin(), line.end(), re);
        for (auto it = begin; it != naab::rx::sregex_iterator(); ++it) {
            if (!opensClause(line, static_cast<size_t>((*it).position(0)))) continue;   // A316
            const std::string verb = [&] {
                std::string v = (*it)[1].str();
                for (auto& c : v) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return v;
            }();
            std::string verb_form = (*it)[2].str();
            for (auto& c : verb_form) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const bool is_use = verb_form == "use" || verb_form == "using";
            // "using"/"calling" are read for languages ("avoid using ruby")
            // and for names written as a call only: measured (A308), "AVOID
            // using predicates" would otherwise ban the word `predicates`.
            const bool gerund = verb_form == "using" || verb_form == "calling";
            const size_t list_at = static_cast<size_t>((*it).position(0) + (*it).length(0));
            size_t list_end = list_at;
            const auto items = parseNameList(line, list_at, list_end);
            const bool qualified = qualifiedAfter(line, list_end);
            const bool forbids = verb != "avoid";
            // A318: a scoped instruction writes no refusing rule, and a code
            // span that modifies the noun after it names no function
            const bool scoped = scopedClause(line, static_cast<size_t>((*it).position(0)));
            // the noun follows the list's last item, which must be the span
            const bool modifier = !items.empty() && items.back().span && !items.back().call &&
                                  items.back().name.find('.') == std::string::npos &&
                                  spanModifiesNoun(line, list_end);
            // A list the sentence runs on past ("never use borrowed, virtual or
            // made-up identities") is usually prose: its later items are read
            // only when written as a call ("round() or abs() in Python").
            // Measured on 140 published instruction files (A308): reading every
            // item of such a list banned ordinary words. The first item is read
            // as it always was.
            for (size_t n = 0; n < items.size(); ++n) {
                const auto& item = items[n];
                if (n > 0 && qualified && !item.call) break;
                std::string lower_name = item.name;
                for (auto& c : lower_name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                const std::string lang = item.call ? std::string() : normalizeLanguage(item.name);
                if (!lang.empty() && LANG_ALIASES.count(lower_name)) {
                    ContextExtraction ext;
                    ext.layer = ContextLayer::LLM;
                    ext.source_file = source_file;
                    ext.source_path = source_path;
                    ext.line_number = line_num;
                    ext.category = "language";
                    ext.original_line = raw_line;
                    ext.confidence = 80;
                    ext.language = lang;
                    if (forbids && is_use && !qualified && !scoped) {
                        ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang", "block-" + lang);
                        ext.directive = fmt::format("block {}", lang);
                        ext.mapped_rule = "languages.blocked";
                        ext.block_language = true;
                    } else {
                        ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang", "avoid-" + lang);
                        ext.directive = fmt::format("avoid {}", lang);
                        ext.mapped_rule = "language preference";
                        ext.score_boost = -10;
                    }
                    out.push_back(ext);
                    continue;
                }
                if (gerund && !item.call) continue;
                if (!codeShapedName(item.name, raw_line)) continue;   // A308
                const bool bare = !item.call && item.name.find('.') == std::string::npos;
                if (scoped) {   // A318 shape 1
                    not_written = "scoped to part of the project: NAAb writes no rule for part of a project";
                    continue;
                }
                if (bare && isToolName(lower_name)) {   // A318 shape 2
                    not_written = "names a command-line tool, not a function a program calls";
                    continue;
                }
                if (bare && item.span && modifier) {   // A318 shape 3
                    not_written = "the code span describes a kind of thing (the word after it), not a function to refuse";
                    continue;
                }
                std::string inferred_lang = inferLanguageFromFunction(item.name);
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LLM, source_file, "ban", lower_name);
                ext.layer = ContextLayer::LLM;
                ext.source_file = source_file;
                ext.source_path = source_path;
                ext.line_number = line_num;
                ext.category = "banned";
                ext.directive = fmt::format("ban {}", item.name);
                ext.mapped_rule = inferred_lang.empty()
                    ? "*.banned_functions"
                    : fmt::format("{}.banned_functions", inferred_lang);
                ext.original_line = raw_line;
                ext.confidence = 80;
                ext.language = inferred_lang;
                out.push_back(ext);
            }
        }
    }

    // "Avoid ruby" (no verb): a language named this way is a preference, as
    // "avoid using ruby" is. Nothing else named after a bare "avoid" is
    // banned -- "Avoid commit secrets" names no function.
    {
        static const naab::rx::regex re(R"((^|[^A-Za-z])avoid\s+)", naab::rx::regex::icase);
        for (auto it = naab::rx::sregex_iterator(line.begin(), line.end(), re);
             it != naab::rx::sregex_iterator(); ++it) {
            const size_t at = static_cast<size_t>((*it).position(0) + (*it).length(0));
            std::string next = lower.substr(at, 8);
            if (next.rfind("use ", 0) == 0 || next.rfind("using ", 0) == 0 ||
                next.rfind("call ", 0) == 0 || next.rfind("calling ", 0) == 0) continue;
            size_t list_end = at;
            for (const auto& item : parseNameList(line, at, list_end)) {
                std::string lower_name = item.name;
                for (auto& c : lower_name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (item.call || !LANG_ALIASES.count(lower_name)) continue;
                const std::string lang = normalizeLanguage(item.name);
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LLM, source_file, "lang", "avoid-" + lang);
                ext.layer = ContextLayer::LLM;
                ext.source_file = source_file;
                ext.source_path = source_path;
                ext.line_number = line_num;
                ext.category = "language";
                ext.directive = fmt::format("avoid {}", lang);
                ext.mapped_rule = "language preference";
                ext.original_line = raw_line;
                ext.confidence = 80;
                ext.language = lang;
                ext.score_boost = -10;
                out.push_back(ext);
            }
        }
    }

    // ---- Banned Pattern Patterns ----

    // "no <module>" / "ban <module>" / "forbid <module>"
    {
        naab::rx::regex re(R"((?:no|ban|forbid|prohibit)\s+)", naab::rx::regex::icase);
        naab::rx::smatch m;
        // The name is read by readListedName(), so a dot that ends the
        // sentence is not part of it: "No cron." used to be the dotted name
        // `cron.` and banned as an import (A304, measured: A308).
        bool call_unused = false;
        size_t name_at = 0;
        std::string mod;
        if (naab::rx::regex_search(line, m, re) &&
            opensClause(line, static_cast<size_t>(m.position(0)))) {   // A316
            name_at = static_cast<size_t>(m.position(0) + m.length(0));
            size_t end_at = name_at;
            mod = readListedName(line, end_at, call_unused);
            // "No `x`." is an instruction; "(no `x` inheritance)" names x in
            // a description (A316)
            if (!mod.empty() && !closesClause(line, end_at)) mod.clear();
            // A318 shape 1: "Tests: no `time.sleep`." is scoped
            if (!mod.empty() && mod.find('.') != std::string::npos &&
                scopedClause(line, static_cast<size_t>(m.position(0)))) {
                not_written = "scoped to part of the project: NAAb writes no rule for part of a project";
                mod.clear();
            }
        }
        if (!mod.empty()) {
            std::string mod_lower = mod;
            std::transform(mod_lower.begin(), mod_lower.end(), mod_lower.begin(),
                          [](unsigned char c) { return std::tolower(c); });
            // Skip if it's a known language name (handled by language patterns)
            if (LANG_ALIASES.find(mod_lower) == LANG_ALIASES.end() &&
                mod_lower != "console" && mod_lower.find('.') != std::string::npos) {
                std::string inferred_lang = inferLanguageFromFunction(mod);
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LLM, source_file, "ban", mod_lower);
                ext.layer = ContextLayer::LLM;
                ext.source_file = source_file;
                ext.source_path = source_path;
                ext.line_number = line_num;
                ext.category = "banned";
                ext.directive = fmt::format("ban import {}", mod);
                ext.mapped_rule = inferred_lang.empty()
                    ? "*.banned_imports"
                    : fmt::format("{}.banned_imports", inferred_lang);
                ext.original_line = raw_line;
                ext.confidence = 80;
                ext.language = inferred_lang;
                out.push_back(ext);
            }
        }
    }

    // "never import <module>" -- every item of a list ("never import os,
    // sys or pickle"), and every such phrase on the line.
    {
        // "never import from `x`" names the module after "from" (A308: the
        // word itself was banned)
        static const naab::rx::regex re(R"((?:never|don'?t|do\s+not)\s+import\s+(?:from\s+)?)", naab::rx::regex::icase);
        for (auto it = naab::rx::sregex_iterator(line.begin(), line.end(), re);
             it != naab::rx::sregex_iterator(); ++it) {
            if (!opensClause(line, static_cast<size_t>((*it).position(0)))) continue;   // A316
            size_t list_end = 0;
            const size_t list_at = static_cast<size_t>((*it).position(0) + (*it).length(0));
            const auto items = parseNameList(line, list_at, list_end);
            const bool scoped = scopedClause(line, static_cast<size_t>((*it).position(0)));   // A318
            const bool modifier = !items.empty() && items.back().span && !items.back().call &&
                                  items.back().name.find('.') == std::string::npos &&
                                  spanModifiesNoun(line, list_end);
            for (const auto& item : items) {
                const std::string& mod = item.name;
                if (!codeShapedName(mod, raw_line)) continue;   // A308
                if (scoped) {   // A318 shape 1
                    not_written = "scoped to part of the project: NAAb writes no rule for part of a project";
                    continue;
                }
                if (item.span && !item.call && mod.find('.') == std::string::npos && modifier) {   // A318 shape 3
                    not_written = "the code span describes a kind of thing (the word after it), not a module to refuse";
                    continue;
                }
                std::string mod_lower = mod;
                std::transform(mod_lower.begin(), mod_lower.end(), mod_lower.begin(),
                              [](unsigned char c) { return std::tolower(c); });
                std::string inferred_lang = inferLanguageFromFunction(mod);
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LLM, source_file, "ban", "import-" + mod_lower);
                ext.layer = ContextLayer::LLM;
                ext.source_file = source_file;
                ext.source_path = source_path;
                ext.line_number = line_num;
                ext.category = "banned";
                ext.directive = fmt::format("ban import {}", mod);
                ext.mapped_rule = inferred_lang.empty()
                    ? "*.banned_imports"
                    : fmt::format("{}.banned_imports", inferred_lang);
                ext.original_line = raw_line;
                ext.confidence = 80;
                ext.language = inferred_lang;
                out.push_back(ext);
            }
        }
    }

    // ---- Style Patterns ----

    // "use N spaces"
    {
        naab::rx::regex re(R"(use\s+(\d{1,6})\s+spaces?(?:\s+(?:for\s+)?indent)?)", naab::rx::regex::icase);
        naab::rx::smatch m;
        if (naab::rx::regex_search(line, m, re)) {
            int n = std::stoi(m[1].str());
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LLM, source_file, "style", fmt::format("indent-{}", n));
            ext.layer = ContextLayer::LLM;
            ext.source_file = source_file;
            ext.source_path = source_path;
            ext.line_number = line_num;
            ext.category = "style";
            ext.directive = fmt::format("indent_size={}, indent_style=spaces", n);
            ext.mapped_rule = fmt::format("indent_size={}", n);
            ext.original_line = raw_line;
            ext.confidence = 80;
            out.push_back(ext);
        }
    }

    // "use tabs"
    {
        naab::rx::regex re(R"((?:use|prefer)\s+tabs?\s*(?:for\s+indent)?)", naab::rx::regex::icase);
        naab::rx::smatch m;
        if (naab::rx::regex_search(line, m, re)) {
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LLM, source_file, "style", "tabs");
            ext.layer = ContextLayer::LLM;
            ext.source_file = source_file;
            ext.source_path = source_path;
            ext.line_number = line_num;
            ext.category = "style";
            ext.directive = "indent_style=tabs";
            ext.mapped_rule = "indent_style=tabs";
            ext.original_line = raw_line;
            ext.confidence = 80;
            out.push_back(ext);
        }
    }

    // "no console.log"
    {
        if (lower.find("no console.log") != std::string::npos ||
            lower.find("remove console.log") != std::string::npos ||
            lower.find("ban console.log") != std::string::npos) {
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LLM, source_file, "style", "no-console-log");
            ext.layer = ContextLayer::LLM;
            ext.source_file = source_file;
            ext.source_path = source_path;
            ext.line_number = line_num;
            ext.category = "style";
            ext.directive = "no_console_log=true";
            ext.mapped_rule = "javascript.no_console_log";
            ext.original_line = raw_line;
            ext.confidence = 80;
            ext.language = "javascript";
            out.push_back(ext);
        }
    }

    // "use strict mode"
    {
        naab::rx::regex re(R"((?:use|require|enable)\s+strict\s+mode)", naab::rx::regex::icase);
        naab::rx::smatch m;
        if (naab::rx::regex_search(line, m, re)) {
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LLM, source_file, "style", "strict-mode");
            ext.layer = ContextLayer::LLM;
            ext.source_file = source_file;
            ext.source_path = source_path;
            ext.line_number = line_num;
            ext.category = "style";
            ext.directive = "strict_mode=true";
            ext.mapped_rule = "javascript.strict_mode";
            ext.original_line = raw_line;
            ext.confidence = 80;
            ext.language = "javascript";
            out.push_back(ext);
        }
    }

    // "max N lines per function", and (A318 (c)) the wordings instruction
    // files use for the same limit: "Keep functions under 40 lines",
    // "Functions should be no longer than 50 lines", "methods: 30 lines or
    // fewer". Read as the same style setting, which no check reads.
    {
        static const naab::rx::regex re(R"((?:max(?:imum)?|limit)\s+(\d{1,6})\s+lines?\s+(?:per|in)\s+(?:function|method))", naab::rx::regex::icase);
        static const naab::rx::regex re_under(
            R"(\b(?:functions?|methods?)\b[^.;]{0,40}?\b(?:under|below|less than|fewer than|at most|no (?:more|longer) than|shorter than|max(?:imum)?(?:\s+of)?|up to|within)\s+(\d{1,6})\s+lines?\b)",
            naab::rx::regex::icase);
        static const naab::rx::regex re_orless(
            R"(\b(?:functions?|methods?)\b[^.;]{0,40}?\b(\d{1,6})\s+lines?\s+(?:or\s+(?:fewer|less)|max(?:imum)?)\b)",
            naab::rx::regex::icase);
        naab::rx::smatch m;
        if (naab::rx::regex_search(line, m, re) || naab::rx::regex_search(line, m, re_under) ||
            naab::rx::regex_search(line, m, re_orless)) {
            int n = std::stoi(m[1].str());
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LLM, source_file, "style", fmt::format("max-func-lines-{}", n));
            ext.layer = ContextLayer::LLM;
            ext.source_file = source_file;
            ext.source_path = source_path;
            ext.line_number = line_num;
            ext.category = "style";
            ext.directive = fmt::format("max_function_length={}", n);
            ext.mapped_rule = fmt::format("complexity.max_lines_per_block={}", n);
            ext.original_line = raw_line;
            ext.confidence = 80;
            out.push_back(ext);
        }
    }

    // A318 (c): a line-length limit, as linter files state it
    // (max_line_length): "Keep lines under 100 characters", "max line length
    // 120", "lines at most 88 columns". A style setting no check reads.
    {
        static const naab::rx::regex re_len(
            R"(\bline[- ]length\b[^.;\d]{0,20}?(\d{2,3})\b)", naab::rx::regex::icase);
        static const naab::rx::regex re_under(
            R"(\blines?\b[^.;]{0,30}?\b(?:under|below|less than|fewer than|at most|no (?:more|longer) than|shorter than|max(?:imum)?(?:\s+of)?|up to|within)\s+(\d{2,3})\s+(?:characters?|chars?|columns?|cols?)\b)",
            naab::rx::regex::icase);
        // a commit subject's or a title's length is not the code's (measured:
        // "Keep the subject line under 72 characters"); "pre-commit" is not a
        // commit
        static const naab::rx::regex not_code(
            R"(\b(subject|commit (messages?|subjects?|titles?)|titles?|headings?|summary|messages?|pr titles?|pull requests?|changelog)\b)",
            naab::rx::regex::icase);
        naab::rx::smatch m;
        if ((naab::rx::regex_search(line, m, re_len) || naab::rx::regex_search(line, m, re_under)) &&
            !naab::rx::regex_search(line, not_code)) {
            const int n = std::stoi(m[1].str());
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LLM, source_file, "style", fmt::format("max-line-length-{}", n));
            ext.layer = ContextLayer::LLM;
            ext.source_file = source_file;
            ext.source_path = source_path;
            ext.line_number = line_num;
            ext.category = "style";
            ext.directive = fmt::format("max_line_length={}", n);
            ext.mapped_rule = fmt::format("complexity.max_line_length={}", n);
            ext.original_line = raw_line;
            ext.confidence = 80;
            out.push_back(ext);
        }
    }

    // A line that reads like a requirement and that no pattern above turned
    // into anything: recorded, so a written requirement NAAb does nothing with
    // is listed as such instead of vanishing (status "not_recognised"). The
    // test is screened -- words that usually mark a requirement -- so a count
    // of these is a lead, not a verdict on the document.
    if (out.size() == before &&
        (looksLikeRequirement(lower) || !not_written.empty() ||
         (looksLikeWeakRequirement(lower) && readsAsInstruction(line)))) {
        ContextExtraction ext;
        ext.id = generateRuleId(ContextLayer::LLM, source_file, "req", std::to_string(line_num));
        ext.layer = ContextLayer::LLM;
        ext.source_file = source_file;
        ext.source_path = source_path;
        ext.line_number = line_num;
        ext.category = "requirement";
        std::string text = line;
        const size_t first = text.find_first_not_of(" \t");
        text = first == std::string::npos ? std::string() : text.substr(first);
        if (text.size() > 160) text = text.substr(0, 157) + "...";
        ext.directive = text;
        ext.original_line = raw_line;
        ext.status = "unrecognized";
        ext.skip_reason = not_written.empty() ? "No pattern NAAb reads matched this line"
                                              : "No rule written: " + not_written;
        ext.enforcement = "not_recognised";
        ext.enforcement_reason = not_written.empty() ? "NAAb found no rule in this line"
                                                     : "no rule written: " + not_written;
        ext.confidence = 0;
        out.push_back(ext);
    }
}

// ============================================================================
// Layer 2: Linter/Formatter Configs
// ============================================================================

static const std::vector<std::string> LINTER_FILES = {
    ".editorconfig",
    ".eslintrc.json",
    ".eslintrc.yml",
    ".eslintrc",
    ".prettierrc",
    ".prettierrc.json",
    ".clang-format",
    "rustfmt.toml",
    ".rubocop.yml",
    "biome.json",
};

std::vector<ContextExtraction> ProjectContextLoader::discoverAndParseLinterConfigs(
    const std::string& dir, const ProjectContextConfig& config) {

    std::vector<ContextExtraction> all;
    if (!config.sources.linters) return all;

    auto found = walkUpward(dir, LINTER_FILES, config);

    for (auto& path : found) {
        std::string filename = fs::path(path).filename().string();
        try {
            if (filename == ".editorconfig") {
                auto exts = parseEditorConfig(path);
                all.insert(all.end(), exts.begin(), exts.end());
            } else if (filename.find(".eslintrc") != std::string::npos ||
                       filename == ".prettierrc" || filename == ".prettierrc.json" ||
                       filename == "biome.json") {
                auto exts = parseJsonConfig(path, filename);
                all.insert(all.end(), exts.begin(), exts.end());
            }
            // .clang-format, rustfmt.toml, .rubocop.yml would need YAML/TOML parsers
            // For now, only parse structured JSON and INI-like (.editorconfig) files
        } catch (const std::exception& e) {
            fprintf(stderr, "[project] Warning: failed to parse config file: %s\n", e.what());
        } catch (...) {
            fprintf(stderr, "[project] Warning: failed to parse config file: unknown error\n");
        }
    }

    return all;
}

std::vector<ContextExtraction> ProjectContextLoader::parseEditorConfig(const std::string& path) {
    std::vector<ContextExtraction> results;
    std::string filename = ".editorconfig";

    std::ifstream ifs(path);
    if (!ifs.is_open()) return results;

    std::string line;
    while (std::getline(ifs, line)) {
        dropTrailingCR(line);
        // Trim whitespace
        size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) continue;
        line = line.substr(start);

        // Skip comments and sections
        if (line[0] == '#' || line[0] == ';' || line[0] == '[') continue;

        // Parse key=value
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);

        // Trim
        while (!key.empty() && (key.back() == ' ' || key.back() == '\t')) key.pop_back();
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val = val.substr(1);

        // Lowercase key
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char c) { return std::tolower(c); });

        ContextExtraction ext;
        ext.layer = ContextLayer::LINTER;
        ext.source_file = filename;
        ext.source_path = path;
        ext.confidence = 100;

        if (key == "indent_style") {
            ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "indent-style");
            ext.category = "style";
            ext.directive = fmt::format("indent_style={}", val == "tab" ? "tabs" : "spaces");
            ext.mapped_rule = fmt::format("indent_style={}", val == "tab" ? "tabs" : "spaces");
            ext.original_line = line;
            results.push_back(ext);
        } else if (key == "indent_size") {
            ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "indent-size");
            ext.category = "style";
            ext.directive = fmt::format("indent_size={}", val);
            ext.mapped_rule = fmt::format("indent_size={}", val);
            ext.original_line = line;
            results.push_back(ext);
        } else if (key == "max_line_length") {
            ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "max-line-length");
            ext.category = "style";
            ext.directive = fmt::format("max_line_length={}", val);
            ext.mapped_rule = fmt::format("complexity.max_line_length={}", val);
            ext.original_line = line;
            results.push_back(ext);
        }
    }

    return results;
}

// V-GOV-011: guard against stack overflow via deeply nested project config JSON.
// A malicious repo can place a deeply nested .eslintrc.json / package.json that
// crashes the scanner via C++ stack overflow inside nlohmann::json::parse.
static bool checkJsonDepth(const std::string& s, int max_depth = 128) {
    int depth = 0;
    bool in_string = false;
    bool escape_next = false;
    for (unsigned char c : s) {
        if (escape_next) { escape_next = false; continue; }
        if (c == '\\' && in_string) { escape_next = true; continue; }
        if (c == '"') { in_string = !in_string; continue; }
        if (!in_string) {
            if (c == '{' || c == '[') { if (++depth > max_depth) return false; }
            else if (c == '}' || c == ']') { if (depth > 0) --depth; }
        }
    }
    return true;
}

std::vector<ContextExtraction> ProjectContextLoader::parseJsonConfig(
    const std::string& path, const std::string& filename) {

    std::vector<ContextExtraction> results;

    // V-RT-014 (R24): size-cap + reject symlinks. V-GOV-011 still applies:
    // depth-check before parsing.
    auto raw_opt = naab::readFileBounded(path);
    if (!raw_opt) return results;
    std::string raw = std::move(*raw_opt);
    if (!checkJsonDepth(raw)) {
        return results;  // Reject maliciously nested config — skip silently
    }

    nlohmann::json j;
    try {
        j = nlohmann::json::parse(raw);
    } catch (const std::exception& e) {
        fprintf(stderr, "[project] Warning: malformed JSON in %s: %s\n", filename.c_str(), e.what());
        return results;
    } catch (...) {
        fprintf(stderr, "[project] Warning: malformed JSON in %s: unknown error\n", filename.c_str());
        return results;
    }

    // ESLint
    if (filename.find("eslintrc") != std::string::npos) {
        if (j.contains("rules") && j["rules"].is_object()) {
            auto& rules = j["rules"];
            if (rules.contains("no-eval")) {
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LINTER, filename, "ban", "no-eval");
                ext.layer = ContextLayer::LINTER;
                ext.source_file = filename;
                ext.source_path = path;
                ext.category = "banned";
                ext.directive = "ban eval()";
                ext.mapped_rule = "javascript.banned_functions: [eval]";
                ext.original_line = "no-eval";
                ext.confidence = 100;
                ext.language = "javascript";
                results.push_back(ext);
            }
            if (rules.contains("no-console")) {
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "no-console");
                ext.layer = ContextLayer::LINTER;
                ext.source_file = filename;
                ext.source_path = path;
                ext.category = "style";
                ext.directive = "no_console_log=true";
                ext.mapped_rule = "javascript.no_console_log";
                ext.original_line = "no-console";
                ext.confidence = 100;
                ext.language = "javascript";
                results.push_back(ext);
            }
            if (rules.contains("strict")) {
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "strict");
                ext.layer = ContextLayer::LINTER;
                ext.source_file = filename;
                ext.source_path = path;
                ext.category = "style";
                ext.directive = "strict_mode=true";
                ext.mapped_rule = "javascript.strict_mode";
                ext.original_line = "strict";
                ext.confidence = 100;
                ext.language = "javascript";
                results.push_back(ext);
            }
        }
    }

    // Prettier
    if (filename.find("prettierrc") != std::string::npos) {
        if (j.contains("tabWidth") && j["tabWidth"].is_number_integer()) {   // A319
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "tabwidth");
            ext.layer = ContextLayer::LINTER;
            ext.source_file = filename;
            ext.source_path = path;
            ext.category = "style";
            int tw = j["tabWidth"].get<int>();
            ext.directive = fmt::format("indent_size={}", tw);
            ext.mapped_rule = fmt::format("indent_size={}", tw);
            ext.original_line = fmt::format("tabWidth: {}", tw);
            ext.confidence = 100;
            results.push_back(ext);
        }
        if (j.contains("useTabs")) {
            ContextExtraction ext;
            ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "usetabs");
            ext.layer = ContextLayer::LINTER;
            ext.source_file = filename;
            ext.source_path = path;
            ext.category = "style";
            bool tabs = j["useTabs"].get<bool>();
            ext.directive = fmt::format("indent_style={}", tabs ? "tabs" : "spaces");
            ext.mapped_rule = fmt::format("indent_style={}", tabs ? "tabs" : "spaces");
            ext.original_line = fmt::format("useTabs: {}", tabs ? "true" : "false");
            ext.confidence = 100;
            results.push_back(ext);
        }
    }

    // Biome
    if (filename == "biome.json") {
        if (j.contains("formatter") && j["formatter"].is_object()) {
            auto& fmt_cfg = j["formatter"];
            if (fmt_cfg.contains("indentWidth") && fmt_cfg["indentWidth"].is_number_integer()) {   // A319
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "indent-width");
                ext.layer = ContextLayer::LINTER;
                ext.source_file = filename;
                ext.source_path = path;
                ext.category = "style";
                int iw = fmt_cfg["indentWidth"].get<int>();
                ext.directive = fmt::format("indent_size={}", iw);
                ext.mapped_rule = fmt::format("indent_size={}", iw);
                ext.original_line = fmt::format("indentWidth: {}", iw);
                ext.confidence = 100;
                results.push_back(ext);
            }
            if (fmt_cfg.contains("indentStyle") && fmt_cfg["indentStyle"].is_string()) {
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::LINTER, filename, "style", "indent-style-biome");
                ext.layer = ContextLayer::LINTER;
                ext.source_file = filename;
                ext.source_path = path;
                ext.category = "style";
                std::string style = fmt_cfg["indentStyle"].get<std::string>();
                ext.directive = fmt::format("indent_style={}", style);
                ext.mapped_rule = fmt::format("indent_style={}", style);
                ext.original_line = fmt::format("indentStyle: {}", style);
                ext.confidence = 100;
                results.push_back(ext);
            }
        }
    }

    return results;
}

// ============================================================================
// Layer 3: Package Manifests
// ============================================================================

struct ManifestSpec {
    std::string filename;
    std::string language;
};

static const std::vector<ManifestSpec> MANIFEST_FILES = {
    {"package.json", "javascript"},
    {"go.mod", "go"},
    {"Cargo.toml", "rust"},
    {"pyproject.toml", "python"},
    {"Gemfile", "ruby"},
    {"composer.json", "php"},
    {"mix.exs", "elixir"},
    {"Project.toml", "julia"},
};

std::vector<ContextExtraction> ProjectContextLoader::discoverAndParseManifests(
    const std::string& dir, const ProjectContextConfig& config) {

    std::vector<ContextExtraction> all;
    if (!config.sources.manifests) return all;

    std::vector<std::string> filenames;
    for (auto& spec : MANIFEST_FILES) {
        filenames.push_back(spec.filename);
    }

    auto found = walkUpward(dir, filenames, config);

    for (auto& path : found) {
        std::string filename = fs::path(path).filename().string();
        // Find language for this manifest
        std::string lang;
        for (auto& spec : MANIFEST_FILES) {
            if (spec.filename == filename) {
                lang = spec.language;
                break;
            }
        }
        if (!lang.empty()) {
            auto exts = parseManifestFile(path, filename, lang);
            all.insert(all.end(), exts.begin(), exts.end());
        }
    }

    // Also check for .nimble files
    try {
        fs::path nimble_dir(dir);
        for (auto& entry : fs::directory_iterator(nimble_dir)) {
            if (entry.path().extension() == ".nimble") {
                ContextExtraction ext;
                ext.id = generateRuleId(ContextLayer::MANIFEST, "", "manifest", "nim");
                ext.layer = ContextLayer::MANIFEST;
                ext.source_file = entry.path().filename().string();
                ext.source_path = entry.path().string();
                ext.category = "manifest";
                ext.directive = "Nim detected";
                ext.mapped_rule = "optimization: nim +5";
                ext.confidence = 60;
                ext.language = "nim";
                ext.score_boost = 5;
                all.push_back(ext);
                break;
            }
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "[project] Warning: directory iteration failed: %s\n", e.what());
    } catch (...) {
        fprintf(stderr, "[project] Warning: directory iteration failed: unknown error\n");
    }

    return all;
}

std::vector<ContextExtraction> ProjectContextLoader::parseManifestFile(
    const std::string& path, const std::string& filename,
    const std::string& language) {

    std::vector<ContextExtraction> results;

    ContextExtraction ext;
    ext.id = generateRuleId(ContextLayer::MANIFEST, "", "manifest", language);
    ext.layer = ContextLayer::MANIFEST;
    ext.source_file = filename;
    ext.source_path = path;
    ext.category = "manifest";
    ext.confidence = 60;
    ext.language = language;
    ext.score_boost = 5;

    // Try to extract version info
    std::string version_info;
    if (filename == "package.json") {
        try {
            std::ifstream ifs(path);
            auto j = nlohmann::json::parse(ifs);
            if (j.contains("engines") && j["engines"].is_object() &&
                j["engines"].contains("node") && j["engines"]["node"].is_string()) {
                version_info = fmt::format("node {}", j["engines"]["node"].get<std::string>());
            }
        } catch (const std::exception& e) {
            fprintf(stderr, "[project] Warning: failed to read package.json: %s\n", e.what());
        } catch (...) {
            fprintf(stderr, "[project] Warning: failed to read package.json: unknown error\n");
        }
    } else if (filename == "go.mod") {
        try {
            std::ifstream ifs(path);
            std::string line;
            while (std::getline(ifs, line)) {
                dropTrailingCR(line);
                if (line.substr(0, 3) == "go ") {
                    version_info = fmt::format("Go {}", line.substr(3));
                    break;
                }
            }
        } catch (const std::exception& e) {
            fprintf(stderr, "[project] Warning: failed to read go.mod: %s\n", e.what());
        } catch (...) {
            fprintf(stderr, "[project] Warning: failed to read go.mod: unknown error\n");
        }
    }

    // Create the detection extraction
    ext.directive = fmt::format("{} detected{}", language,
                                version_info.empty() ? "" : fmt::format(" ({})", version_info));
    ext.mapped_rule = fmt::format("optimization: {} +5", language);
    results.push_back(ext);

    // If version info available, add version metadata extraction
    if (!version_info.empty()) {
        ContextExtraction ver_ext;
        ver_ext.id = generateRuleId(ContextLayer::MANIFEST, "", "manifest", language + "-version");
        ver_ext.layer = ContextLayer::MANIFEST;
        ver_ext.source_file = filename;
        ver_ext.source_path = path;
        ver_ext.category = "manifest";
        ver_ext.directive = fmt::format("{} version: {}", language, version_info);
        ver_ext.mapped_rule = "informational";
        ver_ext.confidence = 60;
        ver_ext.language = language;
        results.push_back(ver_ext);
    }

    return results;
}

// ============================================================================
// Conflict Resolution
// ============================================================================

void ProjectContextLoader::resolveConflicts(
    std::vector<ContextExtraction>& extractions,
    const ProjectContextConfig& config) {

    // Track seen rule IDs to detect conflicts
    std::unordered_map<std::string, size_t> seen_ids;  // id -> index

    for (size_t i = 0; i < extractions.size(); i++) {
        auto& ext = extractions[i];

        // Check suppress_rules
        for (auto& suppressed : config.suppress_rules) {
            if (ext.id == suppressed) {
                ext.status = "skipped:suppressed";
                ext.skip_reason = fmt::format("Suppressed by suppress_rules: {}", suppressed);
                break;
            }
        }
        if (!ext.status.empty()) continue;

        // Deduplicate by rule ID — if same ID already seen, mark as redundant
        {
            auto id_it = seen_ids.find("id:" + ext.id);
            if (id_it != seen_ids.end()) {
                ext.status = "redundant";
                ext.skip_reason = fmt::format("Duplicate of {} ({}:{})",
                    extractions[id_it->second].source_file,
                    extractions[id_it->second].source_file,
                    extractions[id_it->second].line_number);
                continue;
            }
            seen_ids["id:" + ext.id] = i;
        }

        // For language preferences with the same language but from different files
        // (conflict detection within same category)
        std::string conflict_key;
        if (ext.category == "language" && !ext.language.empty()) {
            conflict_key = "lang-" + ext.language;
            if (!ext.task.empty()) conflict_key += "-" + ext.task;
        } else if (ext.category == "style") {
            // Use mapped_rule as conflict key for style rules
            auto eq = ext.mapped_rule.find('=');
            if (eq != std::string::npos) {
                conflict_key = "style-" + ext.mapped_rule.substr(0, eq);
            }
        } else if (ext.category == "banned") {
            // Deduplicate bans with same directive across files
            conflict_key = "ban-" + ext.directive;
        }

        if (!conflict_key.empty()) {
            auto it = seen_ids.find(conflict_key);
            if (it != seen_ids.end()) {
                auto& existing = extractions[it->second];
                // Determine winner
                bool existing_wins = true;
                if (!config.priority_source.empty()) {
                    // priority_source wins
                    if (ext.source_file == config.priority_source &&
                        existing.source_file != config.priority_source) {
                        existing_wins = false;
                    }
                } else {
                    // Layer priority: LINTER > LLM > MANIFEST
                    if (ext.layer < existing.layer) {
                        existing_wins = false;
                    }
                    // Within same layer, first-file-wins (existing was found first)
                }

                if (existing_wins) {
                    ext.status = "skipped:conflict";
                    ext.skip_reason = fmt::format("Conflicts with {} ({}:{})",
                        existing.source_file, existing.source_file, existing.line_number);
                } else {
                    existing.status = "skipped:conflict";
                    existing.skip_reason = fmt::format("Overridden by {} (priority_source)",
                        ext.source_file);
                    seen_ids[conflict_key] = i;
                }
            } else {
                seen_ids[conflict_key] = i;
            }
        }
    }
}

// ============================================================================
// Main Entry Point
// ============================================================================

std::vector<ContextExtraction> ProjectContextLoader::loadContext(
    const std::string& project_dir,
    const ProjectContextConfig& config) {

    std::vector<ContextExtraction> all;

    if (!config.enabled) return all;

    // Layer 1: LLM files
    auto llm = discoverAndParseLLMFiles(project_dir, config);

    // Filter by extract categories
    // A kind switched off is kept, marked, so the status report still lists
    // the line (it used to vanish, which reads as "nothing written there").
    for (auto& ext : llm) {
        if ((ext.category == "language" && !config.extract_language_prefs) ||
            (ext.category == "banned" && !config.extract_banned_patterns) ||
            (ext.category == "style" && !config.extract_style_rules) ||
            (ext.category == "custom" && !config.extract_custom_directives)) {
            ext.status = "skipped:off";
            ext.skip_reason = "Reading this kind of directive is switched off";
        }
        all.push_back(std::move(ext));
    }

    // Layer 2: Linter configs
    auto linter = discoverAndParseLinterConfigs(project_dir, config);
    for (auto& ext : linter) {
        if (ext.category == "style" && !config.extract_style_rules) continue;
        if (ext.category == "banned" && !config.extract_banned_patterns) continue;
        all.push_back(std::move(ext));
    }

    // Layer 3: Manifests
    auto manifest = discoverAndParseManifests(project_dir, config);
    all.insert(all.end(), manifest.begin(), manifest.end());

    // Resolve conflicts
    resolveConflicts(all, config);

    return all;
}

// ============================================================================
// Apply to Rules
// ============================================================================

void ProjectContextLoader::applyToRules(
    GovernanceRules& rules,
    std::vector<ContextExtraction>& extractions,
    EnforcementLevel /*level*/) {

    for (auto& ext : extractions) {
        // Skip already-handled extractions
        if (!ext.status.empty()) continue;

        // Informational extractions (manifest version info)
        if (ext.mapped_rule == "informational") {
            ext.status = "applied";
            continue;
        }

        // "Never use X": block the language (the owner's decision of
        // 2026-12-13). A block only refuses more, so govern.json's own
        // language lists never skip it; already blocked is redundant.
        if (ext.category == "language" && ext.block_language) {
            if (naab::lang::languageListBlocks(rules.blocked_languages, ext.language)) {
                ext.status = "redundant";
                ext.skip_reason = "Already in govern.json";
            } else {
                rules.blocked_languages.insert(ext.language);
                rules.languages.blocked.insert(ext.language);
                rules.languages.allowed.erase(ext.language);
                ext.status = "applied";
                ext.wrote_rule = true;
            }
            continue;
        }

        // Check govern.json overrides
        if (ext.category == "language") {
            // If govern.json explicitly sets allowed_languages, skip LLM preferences
            if (!rules.allowed_languages.empty() || !rules.languages.allowed.empty()) {
                if (ext.score_boost > 0) {
                    // Check if this language is even allowed
                    bool is_allowed = rules.allowed_languages.empty() && rules.languages.allowed.empty();
                    if (!is_allowed) {
                        is_allowed = rules.allowed_languages.count(ext.language) > 0 ||
                                     rules.languages.allowed.count(ext.language) > 0;
                    }
                    if (!is_allowed) {
                        ext.status = "skipped:govern";
                        ext.skip_reason = "govern.json restricts languages";
                        continue;
                    }
                }
            }
            // Negative preference (avoid) — advisory only, don't block
            ext.status = "applied";
            continue;
        }

        if (ext.category == "banned") {
            // Additive — always safe to apply
            // Check if already in govern.json
            std::string func_lower = ext.directive;
            if (func_lower.substr(0, 4) == "ban ") func_lower = func_lower.substr(4);

            // A212: a ban NAAb cannot tie to one language ("Never use
            // eval()" -- eval exists in several) used to be labelled APPLIED
            // and written to no rule. It is added to the banned list of every
            // language a block can be written in: a ban only ever refuses
            // more, so the wider reading is the safe one.
            if (ext.language.empty()) {
                bool added = false;
                for (const auto& d : naab::lang::allLanguages()) {
                    if (d.governance_only) continue;
                    auto& list = rules.languages.per_language[d.canonical].banned_functions;
                    if (std::find(list.begin(), list.end(), func_lower) == list.end()) {
                        list.push_back(func_lower);
                        added = true;
                    }
                }
                if (added) {
                    ext.status = "applied";
                    ext.wrote_rule = true;
                } else {
                    ext.status = "redundant";
                    ext.skip_reason = "Already in govern.json";
                }
                continue;
            }

            bool already_banned = false;
            // Check per-language banned lists
            if (!ext.language.empty()) {
                auto it = rules.languages.per_language.find(ext.language);
                if (it != rules.languages.per_language.end()) {
                    for (auto& bf : it->second.banned_functions) {
                        if (bf == func_lower) { already_banned = true; break; }
                    }
                    if (!already_banned) {
                        for (auto& bi : it->second.banned_imports) {
                            if (bi == func_lower) { already_banned = true; break; }
                        }
                    }
                }
            }

            if (already_banned) {
                ext.status = "redundant";
                ext.skip_reason = "Already in govern.json";
            } else {
                // Apply: add to per-language banned list
                if (!ext.language.empty()) {
                    if (ext.mapped_rule.find("banned_imports") != std::string::npos) {
                        rules.languages.per_language[ext.language].banned_imports.push_back(func_lower);
                    } else {
                        rules.languages.per_language[ext.language].banned_functions.push_back(func_lower);
                    }
                }
                ext.status = "applied";
                ext.wrote_rule = true;
            }
            continue;
        }

        if (ext.category == "style") {
            // Override-sensitive — check if govern.json already set it
            if (ext.mapped_rule.find("indent_size=") != std::string::npos) {
                // Check if any per-language config already sets indent_size
                bool gov_set = false;
                for (auto& [lang, cfg] : rules.languages.per_language) {
                    if (cfg.indent_size > 0) { gov_set = true; break; }
                }
                if (gov_set) {
                    ext.status = "skipped:govern";
                    ext.skip_reason = "govern.json sets indent_size";
                    continue;
                }
            }
            if (ext.mapped_rule.find("indent_style=") != std::string::npos) {
                bool gov_set = false;
                for (auto& [lang, cfg] : rules.languages.per_language) {
                    if (!cfg.indent_style.empty()) { gov_set = true; break; }
                }
                if (gov_set) {
                    ext.status = "skipped:govern";
                    ext.skip_reason = "govern.json sets indent_style";
                    continue;
                }
            }
            bool wrote = false;
            if (ext.mapped_rule.find("no_console_log") != std::string::npos) {
                auto it = rules.languages.per_language.find("javascript");
                if (it != rules.languages.per_language.end() && it->second.no_console_log) {
                    ext.status = "redundant";
                    ext.skip_reason = "Already in govern.json";
                    continue;
                }
                rules.languages.per_language["javascript"].no_console_log = true;
                wrote = true;
            }
            if (ext.mapped_rule.find("strict_mode") != std::string::npos) {
                auto it = rules.languages.per_language.find("javascript");
                if (it != rules.languages.per_language.end() && it->second.strict_mode) {
                    ext.status = "redundant";
                    ext.skip_reason = "Already in govern.json";
                    continue;
                }
                rules.languages.per_language["javascript"].strict_mode = true;
                wrote = true;
            }
            // A212: every other style extraction -- indent_size, indent_style,
            // max_line_length, max_lines_per_block -- is written to no rule.
            // It used to be labelled APPLIED; it is reported as not enforced.
            if (wrote) {
                ext.status = "applied";
                ext.wrote_rule = true;
            } else {
                ext.status = "unenforced";
                ext.skip_reason = "NAAb does not check this setting";
            }
            continue;
        }

        if (ext.category == "manifest") {
            // Manifests are always ADVISORY — just mark as applied for reporting
            ext.status = "applied";
            continue;
        }

        // Default: apply
        ext.status = "applied";
    }
    classifyEnforcement(rules, extractions);
}

namespace {
// Where the first instruction word of a line opens its clause (the modal
// verbs anywhere, or a verb kInstructionVerbs names), or npos.
const char* const kInstructionVerbs[] = {
        "never", "don't", "dont", "do", "avoid", "use", "prefer", "keep", "make", "ensure", "run",
        "start", "write", "add", "put", "set", "follow", "check", "read", "always", "only", "commit",
        "push", "create", "update", "remove", "delete", "call", "import", "return", "throw", "log",
        "document", "include", "exclude", "place", "name", "wrap", "pass", "handle", "verify",
        "validate", "test", "stop", "refuse", "report", "ask", "tell", "cite", "surface", "preserve"};
}  // namespace

bool ProjectContextLoader::readsAsScoped(const std::string& raw) {
    const std::string line = ProjectContextLoader().stripMarkdownFormatting(raw);
    static const naab::rx::regex word(R"(\b([A-Za-z']+)\b)");
    for (auto it = naab::rx::sregex_iterator(line.begin(), line.end(), word); it != naab::rx::sregex_iterator(); ++it) {
        std::string w = (*it)[1].str();
        for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        bool verb = w == "must" || w == "should" || w == "shall";
        for (const char* v : kInstructionVerbs) verb = verb || w == v;
        const size_t pos = static_cast<size_t>((*it).position(1));
        if (verb && opensClause(line, pos)) return scopedClause(line, pos);
    }
    return false;
}

bool ProjectContextLoader::readsAsInstruction(const std::string& line) {
    static const naab::rx::regex modal(R"(\b(must|should|shall|needs? to|required to)\b)", naab::rx::regex::icase);
    if (naab::rx::regex_search(line, modal)) return true;
    static const naab::rx::regex word(R"(\b([A-Za-z']+)\b)");
    static const char* const kVerbs[] = {
        "never", "don't", "dont", "do", "avoid", "use", "prefer", "keep", "make", "ensure", "run",
        "start", "write", "add", "put", "set", "follow", "check", "read", "always", "only", "commit",
        "push", "create", "update", "remove", "delete", "call", "import", "return", "throw", "log",
        "document", "include", "exclude", "place", "name", "wrap", "pass", "handle", "verify",
        "validate", "test", "stop", "refuse", "report", "ask", "tell", "cite", "surface", "preserve"};
    for (auto it = naab::rx::sregex_iterator(line.begin(), line.end(), word); it != naab::rx::sregex_iterator(); ++it) {
        std::string w = (*it)[1].str();
        for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        bool verb = false;
        for (const char* v : kVerbs) verb = verb || w == v;
        if (verb && opensClause(line, static_cast<size_t>((*it).position(1)))) return true;
    }
    return false;
}

void ProjectContextLoader::classifyEnforcement(const GovernanceRules& rules,
                                               std::vector<ContextExtraction>& extractions) {
    auto set = [](ContextExtraction& e, const char* verdict, std::string why) {
        e.enforcement = verdict;
        e.enforcement_reason = std::move(why);
    };
    for (auto& ext : extractions) {
        if (ext.category == "requirement") continue;  // set when read
        const std::string& st = ext.status;
        if (st == "skipped:suppressed") { set(ext, "not_enforced", "suppressed by project_context.suppress_rules"); continue; }
        if (st == "skipped:conflict")   { set(ext, "not_enforced", "another directive for the same thing was taken instead"); continue; }
        if (st == "skipped:govern")     { set(ext, "not_enforced", "govern.json decides this"); continue; }
        if (st == "skipped:off")        { set(ext, "not_enforced", "reading this kind of directive is switched off"); continue; }
        if (st == "dry_run")            { set(ext, "not_enforced", "project_context.dry_run: nothing was applied"); continue; }
        if (st == "unenforced")         { set(ext, "not_enforced", "NAAb does not check this setting"); continue; }
        if (st != "applied" && st != "redundant") { set(ext, "not_enforced", "nothing was applied"); continue; }

        // What was written (or was already there), and what reads it.
        std::string verdict, why;
        if (ext.category == "language" && ext.block_language) {
            if (rules.shell_allowed) {
                verdict = "partial";
                why = "blocks of this language are refused, but with shell enabled a shell block or process.run can still start it";
            } else {
                verdict = "enforced";
                why = "blocks of this language are refused, and shell is disabled";
            }
        } else if (ext.category == "language" || ext.category == "manifest") {
            verdict = "advisory";
            why = "a preference: it changes the language-choice score and refuses nothing by itself";
        } else if (ext.category == "banned") {
            const bool import = ext.directive.rfind("ban import ", 0) == 0;
            const bool listed_import = ext.mapped_rule.find("banned_imports") != std::string::npos &&
                                       !ext.language.empty();
            if (listed_import && rules.restrictions.imports.enabled &&
                rules.restrictions.imports.level == EnforcementLevel::ADVISORY) {
                verdict = "advisory";
                why = "the import check warns only (restrictions.imports level)";
            } else {
                verdict = "partial";
                why = import ? "refuses the import as written in code, not one built at run time"
                             : "refuses the name as written in code, not a call assembled at run time";
            }
        } else if (ext.category == "style") {
            verdict = "not_enforced";
            why = "NAAb does not check this setting";
        } else {
            verdict = "not_enforced";
            why = "NAAb has no check for this";
        }

        // The mode decides whether anything refuses at all.
        if (verdict == "enforced" || verdict == "partial") {
            if (rules.mode == GovernanceMode::AUDIT) {
                verdict = "advisory";
                why = "governance runs in audit mode: refusals are reported, not enforced";
            } else if (rules.mode == GovernanceMode::OFF) {
                verdict = "not_enforced";
                why = "governance is off";
            }
        }
        set(ext, verdict.c_str(), why);
    }
}

// ============================================================================
// Optimization Hints
// ============================================================================

void ProjectContextLoader::applyOptimizationHints(
    PolyglotOptimizationConfig& opt_config,
    const std::vector<ContextExtraction>& extractions) {

    for (auto& ext : extractions) {
        if (ext.status != "applied") continue;
        if (ext.score_boost == 0) continue;
        if (ext.language.empty()) continue;

        // A213: recorded apart from the configured table, which the
        // language-choice check reads both without and with these, so a
        // project file can add a refusal but never lift one.
        if (!ext.task.empty()) {
            // Task-specific boost
            opt_config.project_preferences.push_back({ext.task, ext.language, ext.score_boost});
        } else {
            // All-task boost
            static const std::vector<std::string> all_tasks = {
                "numerical_operations", "string_processing", "file_operations",
                "systems_operations", "web_apis", "concurrency",
                "json_processing", "cli_tools"
            };
            for (auto& task : all_tasks) {
                opt_config.project_preferences.push_back({task, ext.language, ext.score_boost});
            }
        }
    }
}

// ============================================================================
// Report Formatting
// ============================================================================

std::string ProjectContextLoader::formatReport(
    const std::vector<ContextExtraction>& extractions,
    bool verbose) {

    if (extractions.empty()) return "";

    std::string out;
    bool is_dry_run = false;

    // Check if any extraction is dry_run
    for (auto& ext : extractions) {
        if (ext.status == "dry_run") { is_dry_run = true; break; }
    }

    if (is_dry_run) {
        out += "[project-context] DRY RUN - previewing extractions (no rules applied)\n";
    }

    // Group by layer
    std::vector<const ContextExtraction*> llm_exts, linter_exts, manifest_exts;
    for (auto& ext : extractions) {
        switch (ext.layer) {
            case ContextLayer::LLM:      llm_exts.push_back(&ext); break;
            case ContextLayer::LINTER:   linter_exts.push_back(&ext); break;
            case ContextLayer::MANIFEST: manifest_exts.push_back(&ext); break;
        }
    }

    auto format_status = [](const std::string& status) -> std::string {
        if (status == "applied") return "[APPLIED]";
        if (status == "skipped:conflict") return "[SKIPPED: conflict]";
        if (status == "skipped:govern") return "[SKIPPED: govern.json]";
        if (status == "skipped:suppressed") return "[SKIPPED: suppressed]";
        if (status == "skipped:off") return "[SKIPPED: switched off]";
        if (status == "redundant") return "[REDUNDANT]";
        if (status == "dry_run") return "[DRY RUN]";
        if (status == "unenforced") return "[NOT ENFORCED]";
        return "[" + status + "]";
    };

    // What the line became (classifyEnforcement()), after the action label.
    auto format_verdict = [](const ContextExtraction& e) -> std::string {
        if (e.enforcement.empty()) return "";
        std::string v = e.enforcement;
        for (auto& c : v) c = (c == '_') ? ' ' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return " = " + v + (e.enforcement_reason.empty() ? "" : " (" + e.enforcement_reason + ")");
    };

    auto format_category = [](const std::string& cat) -> std::string {
        if (cat == "language") return "Language";
        if (cat == "banned") return "Banned";
        if (cat == "style") return "Style";
        if (cat == "manifest") return "Manifest";
        if (cat == "custom") return "Custom";
        return cat;
    };

    // Layer 1
    if (!llm_exts.empty()) {
        out += "[project-context] Layer 1: LLM Instruction Files\n";
        // Group by source file
        std::string current_file;
        int file_count = 0;
        int max_display = verbose ? 1000 : 10;

        for (auto* ext : llm_exts) {
            // A line no pattern matched is counted in the summary; its text is
            // listed by `naab-gov context file:NAME`, not at every run.
            if (ext->category == "requirement") continue;
            if (ext->source_file != current_file) {
                current_file = ext->source_file;
                file_count = 0;
                // Count directives for this file
                int total = 0;
                for (auto* e : llm_exts) {
                    if (e->source_file == current_file && e->category != "requirement") total++;
                }
                out += fmt::format("  {} ({} directives)\n", current_file, total);
            }
            file_count++;
            if (file_count <= max_display) {
                out += fmt::format("  {}{} {:8s} \"{}\" {} {}{}\n",
                    file_count == 1 ? "\xe2\x94\x9c\xe2\x94\x80 " : "\xe2\x94\x9c\xe2\x94\x80 ",  // ├─
                    "",
                    format_category(ext->category) + ":",
                    ext->directive,
                    ext->mapped_rule.empty() ? "" : "\xe2\x86\x92 " + ext->mapped_rule,  // →
                    format_status(ext->status),
                    format_verdict(*ext));
            }
        }
        if (!verbose && file_count > max_display) {
            out += fmt::format("  ... and {} more (use --verbose for full list)\n",
                               file_count - max_display);
        }
    }

    // Layer 2
    if (!linter_exts.empty()) {
        out += "[project-context] Layer 2: Linter/Formatter Configs\n";
        std::string current_file;
        for (auto* ext : linter_exts) {
            if (ext->source_file != current_file) {
                current_file = ext->source_file;
                int total = 0;
                for (auto* e : linter_exts) {
                    if (e->source_file == current_file) total++;
                }
                out += fmt::format("  {} ({} rules)\n", current_file, total);
            }
            out += fmt::format("  \xe2\x94\x9c\xe2\x94\x80 {:8s} {} {} {}{}\n",
                format_category(ext->category) + ":",
                ext->directive,
                ext->mapped_rule.empty() ? "" : "\xe2\x86\x92 " + ext->mapped_rule,
                format_status(ext->status),
                format_verdict(*ext));
        }
    }

    // Layer 3
    if (!manifest_exts.empty()) {
        out += "[project-context] Layer 3: Package Manifests\n";
        for (auto* ext : manifest_exts) {
            if (ext->category == "manifest" && ext->mapped_rule != "informational") {
                out += fmt::format("  {} \xe2\x86\x92 {} [optimization +{}]\n",
                    ext->source_file, ext->directive, ext->score_boost);
            }
        }
    }

    // Summary
    int applied = 0, skipped = 0, suppressed = 0, redundant = 0, unenforced = 0;
    for (auto& ext : extractions) {
        if (ext.status == "applied") applied++;
        else if (ext.status.find("skipped") != std::string::npos) skipped++;
        else if (ext.status == "redundant") redundant++;
        else if (ext.status == "unenforced") unenforced++;
    }
    // Count suppressed separately from other skips
    for (auto& ext : extractions) {
        if (ext.status == "skipped:suppressed") { suppressed++; skipped--; }
    }

    // Written requirements by what they became (classifyEnforcement()).
    int v_enf = 0, v_part = 0, v_adv = 0, v_not = 0, v_unrec = 0;
    size_t directives = 0;
    for (auto& ext : extractions) {
        if (ext.category != "requirement") directives++;
        if (ext.enforcement == "enforced") v_enf++;
        else if (ext.enforcement == "partial") v_part++;
        else if (ext.enforcement == "advisory") v_adv++;
        else if (ext.enforcement == "not_enforced") v_not++;
        else if (ext.enforcement == "not_recognised") v_unrec++;
    }
    out += fmt::format("[project-context] Summary: {} extracted, {} applied, {} skipped, {} suppressed, {} redundant{}\n",
        directives, applied, skipped, suppressed, redundant,
        unenforced > 0 ? fmt::format(", {} not enforced", unenforced) : std::string());
    out += fmt::format("[project-context] Requirements: {} enforced, {} partial, {} advisory, {} not enforced, "
                       "{} not recognised{}\n",
        v_enf, v_part, v_adv, v_not, v_unrec,
        v_unrec > 0 ? " (naab-gov context file:NAME lists each line)" : "");

    if (is_dry_run) {
        out += "[project-context] DRY RUN COMPLETE - set \"dry_run\": false to apply\n";
    }

    return out;
}

} // namespace governance
} // namespace naab
