// language_descriptors.cpp -- the language table. See language_descriptors.h.
#include "naab/language_descriptors.h"

#include <algorithm>
#include <cctype>

namespace naab {
namespace lang {

namespace {

std::string lower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

const BlockComment kCBlock{"/*", "*/", false};

// Parse-only checks run through python3, which every supported platform's
// test environment has. SQL is checked by Python's sqlite3 module -- SQLite,
// the same engine NAAb's own SQL executor embeds.
const char* const kPyParse =
    "import ast,sys; ast.parse(open(sys.argv[1], encoding='utf-8').read())";
const char* const kPySqlite =
    "import sqlite3,sys; sqlite3.connect(':memory:').executescript("
    "open(sys.argv[1], encoding='utf-8').read())";

std::vector<LanguageDescriptor> buildRows();

// String escape rules (language_descriptors.h, RawString): set after the
// positional rows so each row keeps its columns. Only what each language's own
// definition says; a language not listed keeps the stripper's historical rule
// (a backslash escapes in every string, a triple-quoted string has no escapes).
void addStringRules(std::vector<LanguageDescriptor>& t) {
    for (auto& d : t) {
        if (d.canonical == "python") {
            // No raw string here in the stripper's sense: in r"..." the
            // backslash stays in the string but still stops a quote from
            // closing it (r"a\"b" is a\"b), so where the string ENDS is the
            // same as without the r.
            d.raw_prefix_keeps_quote_escape = true;
            d.string_prefixes = {"r", "u", "b", "f", "rb", "br", "rf", "fr"};
            d.triple_quoted_escapes = true;
        } else if (d.canonical == "rust") {
            d.raw_strings = {{"\"", "r", ""}};  // r"..." (r#"..."# is not modelled)
        } else if (d.canonical == "shell") {
            // '...' takes no escapes; $'...' (ANSI-C quoting) does.
            d.raw_strings = {{"'", "", "$"}};
        } else if (d.canonical == "go") {
            d.raw_strings = {{"`", "", ""}};    // raw string literal
        } else if (d.canonical == "csharp") {
            // @"..." verbatim, and $@"..." / @$"..." verbatim interpolated.
            d.raw_strings = {{"\"", "@", ""}};
            d.string_prefixes = {"$", "@", "$@", "@$"};
        }
    }
}

std::vector<LanguageDescriptor> buildTable() {
    std::vector<LanguageDescriptor> t = buildRows();
    addStringRules(t);
    return t;
}

std::vector<LanguageDescriptor> buildRows() {
    // Every executor registered in src/cli/main.cpp (registerExecutor) must
    // resolve here, under its canonical name or an alias.
    return {
        // canonical     aliases        line comments  block comments            gov-only
        //   extension  prelude   syntax checks (parse only, never run)  runtime variants
        //   string interpolations {quote, prefix, open, close[, keep]}   backtick runs a command
        {"python",     {"py"},              {"#"},             {},                        false,
         ".py",   "",        {{"python3", "-c", kPyParse, "{file}"}}, {}, {{"\"", "f", "{", "}"}, {"'", "f", "{", "}"}}, false},
        {"javascript", {"js", "node"},      {"//"},            {kCBlock},                 false,
         ".js",   "",        {{"node", "--check", "{file}"}}, {"node"}, {{"`", "", "${", "}"}}, false},
        {"typescript", {"ts"},              {"//"},            {kCBlock},                 false,
         ".ts",   "",        {{"tsc", "--noEmit", "--skipLibCheck", "{file}"}}, {}, {{"`", "", "${", "}"}}, false},
        {"shell",      {"sh", "bash"},      {{"#", true}},     {},                        false,
         ".sh",   "",        {{"bash", "-n", "{file}"}}, {}, {{"\"", "", "$(", ")"}, {"\"", "", "`", "`"}, {"\"", "", "${", "}"}}, true},
        {"ruby",       {"rb"},              {{"#", true}},    {{"=begin", "=end", true}}, false,
         ".rb",   "",        {{"ruby", "-c", "{file}"}}, {}, {{"\"", "", "#{", "}"}, {"\"", "", "#$", "", "$"}, {"\"", "", "#@@", "", "@@"}, {"\"", "", "#@", "", "@"}}, true},
        {"go",         {"golang"},          {"//"},            {kCBlock},                 false,
         ".go",   "package main\n", {{"gofmt", "-e", "{file}"}}, {}, {}, false},
        {"cpp",        {"c++", "cxx"},      {"//"},            {kCBlock},                 false,
         ".cpp",  "",        {{"g++", "-fsyntax-only", "-x", "c++", "{file}"},
                              {"clang++", "-fsyntax-only", "-x", "c++", "{file}"}}, {}, {}, false},
        {"csharp",     {"cs", "c#"},        {"//"},            {kCBlock},                 false,
         ".cs",   "",        {}, {}, {{"\"", "$", "{", "}"}}, false},
        {"rust",       {},                  {"//"},            {kCBlock},                 false,
         ".rs",   "",        {{"rustc", "--crate-type=lib", "--emit=metadata", "--out-dir", "{dir}", "{file}"}}, {}, {}, false},
        {"nim",        {},                  {"#"},             {{"#[", "]#", false}},     false,
         ".nim",  "",        {{"nim", "check", "--hints:off", "{file}"}}, {}, {}, false},
        {"php",        {},                  {"//", {"#", false, {"["}}}, {kCBlock},        false,
         ".php",  "<?php\n", {{"php", "-l", "{file}"}}, {}, {{"\"", "", "{$", "}"}, {"\"", "", "${", "}"}, {"\"", "", "$", "", "$"}}, true},
        {"julia",      {},                  {"#"},             {{"#=", "=#", false}},     false,
         ".jl",   "",        {{"julia", "--startup-file=no", "{file}"}}, {}, {{"\"", "", "$(", ")"}, {"\"", "", "$", "", ""}}, false},
        {"zig",        {},                  {"//"},            {},                        false,
         ".zig",  "",        {{"zig", "ast-check", "{file}"}}, {}, {}, false},
        {"sql",        {"sqlite"},          {"--"},            {kCBlock},                 false,
         ".sql",  "",        {{"python3", "-c", kPySqlite, "{file}"}}, {}, {}, false},
        // NAAb itself: the host language, not a polyglot block, so it is
        // governance-only here. Its text-level checks (checkNaabFunctionBody)
        // read this entry; its parse-tree checks (taint, contracts, function
        // capabilities) never read the table at all. Comment forms are the
        // lexer's (Lexer::skipComment): #, // and /* */. naab-lang is its own
        // judge in langconform verify.
        {"naab",       {},                  {"#", "//"},       {kCBlock},                 true,
         ".naab", "",        {{"naab-lang", "{file}", "--no-governance"}}, {}, {}, false},
        // Known to governance (naab-gov check, the C API) with no executor.
        {"lua",        {},                  {"--"},            {{"--[[", "]]", false}},   true,
         ".lua",  "",        {{"luac", "-p", "{file}"}}, {}, {}, false},
        {"haskell",    {},                  {"--"},            {{"{-", "-}", false}},     true,
         ".hs",   "main = return ()\n", {{"ghc", "-fno-code", "{file}"}}, {}, {}, false},
        {"ada",        {},                  {"--"},            {},                        true,
         ".adb",  "",        {}, {}, {}, false},
    };
}

bool atLineStart(const std::string& code, size_t i) {
    while (i > 0) {
        char c = code[i - 1];
        if (c == '\n') return true;
        if (c != ' ' && c != '\t') return false;
        --i;
    }
    return true;
}

}  // namespace

const std::vector<LanguageDescriptor>& allLanguages() {
    static const std::vector<LanguageDescriptor> table = buildTable();
    return table;
}

const LanguageDescriptor* findLanguage(const std::string& name) {
    const std::string n = lower(name);
    for (const auto& d : allLanguages()) {
        if (d.canonical == n) return &d;
        if (std::find(d.aliases.begin(), d.aliases.end(), n) != d.aliases.end()) return &d;
    }
    return nullptr;
}

std::string canonicalLanguage(const std::string& name) {
    const LanguageDescriptor* d = findLanguage(name);
    return d ? d->canonical : lower(name);
}

std::string runtimeLanguage(const std::string& name) {
    const LanguageDescriptor* d = findLanguage(name);
    if (!d) return lower(name);
    const std::string l = lower(name);
    for (const auto& v : d->runtime_variants)
        if (v == l) return l;
    return d->canonical;
}

bool isRawString(const LanguageDescriptor* d, char quote, const std::string& prefix) {
    if (!d) return false;
    for (const auto& r : d->raw_strings) {
        if (r.quote.size() != 1 || r.quote[0] != quote) continue;
        if (!r.prefix.empty() && prefix.find(r.prefix) == std::string::npos) continue;
        if (!r.unless_prefix.empty() && prefix.find(r.unless_prefix) != std::string::npos) continue;
        return true;
    }
    return false;
}

bool lineCommentBegins(const std::string& code, size_t i, const LineComment& lc) {
    if (code.compare(i, lc.marker.size(), lc.marker) != 0) return false;
    if (lc.require_token_boundary && i > 0) {
        // start-of-input needs nothing; otherwise the char before must be
        // whitespace/newline or a shell word separator.
        static const std::string kBoundary = " \t\r\n;&|()<>`";
        if (kBoundary.find(code[i - 1]) == std::string::npos) return false;
    }
    if (lc.not_after_question && i > 0 && code[i - 1] == '?') return false;
    for (const auto& f : lc.not_if_followed_by) {
        if (code.compare(i + lc.marker.size(), f.size(), f) == 0) return false;
    }
    return true;
}

std::string stripComments(const std::string& code, const std::string& language) {
    const LanguageDescriptor* d = findLanguage(language);
    if (!d || (d->line_comments.empty() && d->block_comments.empty())) return code;

    std::string result;
    result.reserve(code.size());
    for (size_t i = 0; i < code.size(); ++i) {
        bool handled = false;

        // Block comments first: replaced with spaces through the closer,
        // newlines kept so line numbers in later findings stay right. An
        // unterminated block runs to the end of the code.
        for (const auto& b : d->block_comments) {
            if (code.compare(i, b.open.size(), b.open) != 0) continue;
            if (b.line_start_only && !atLineStart(code, i)) continue;
            result.append(b.open.size(), ' ');
            i += b.open.size();
            while (i < code.size()) {
                if (code.compare(i, b.close.size(), b.close) == 0) {
                    result.append(b.close.size(), ' ');
                    i += b.close.size() - 1;  // the outer loop does +1
                    break;
                }
                result += (code[i] == '\n') ? '\n' : ' ';
                ++i;
            }
            handled = true;
            break;
        }
        if (handled) continue;

        // Line comments: the rest of the line becomes spaces.
        for (const auto& m : d->line_comments) {
            if (!lineCommentBegins(code, i, m)) continue;
            while (i < code.size() && code[i] != '\n') {
                result += ' ';
                ++i;
            }
            if (i < code.size()) result += '\n';
            handled = true;
            break;
        }
        if (handled) continue;

        result += code[i];
    }
    return result;
}

namespace {
bool patternsReadOpener(const std::string& open) {
    return open == "#" || open == "//" || open == "/*";
}
}  // namespace

std::string markCommentsForScan(const std::string& code, const std::string& language) {
    const LanguageDescriptor* d = findLanguage(language);
    if (!d) return code;
    bool needed = false;
    for (const auto& m : d->line_comments) needed = needed || !patternsReadOpener(m.marker);
    for (const auto& b : d->block_comments) needed = needed || !patternsReadOpener(b.open);
    if (!needed) return code;

    std::string result;
    result.reserve(code.size() + 16);
    for (size_t i = 0; i < code.size(); ++i) {
        bool handled = false;
        for (const auto& b : d->block_comments) {
            if (code.compare(i, b.open.size(), b.open) != 0) continue;
            if (b.line_start_only && !atLineStart(code, i)) continue;
            const bool rewrite = !patternsReadOpener(b.open);
            // A block the patterns already read (/* */) is copied unchanged;
            // a rewritten one gets `#` + padding for its opener, `# ` at the
            // start of every further line, and spaces for its closer.
            if (rewrite) {
                result += '#';
                result.append(b.open.size() - 1, ' ');
            } else {
                result += b.open;
            }
            i += b.open.size();
            while (i < code.size()) {
                if (code.compare(i, b.close.size(), b.close) == 0) {
                    if (rewrite) result.append(b.close.size(), ' ');
                    else result += b.close;
                    i += b.close.size() - 1;
                    break;
                }
                result += code[i];
                if (rewrite && code[i] == '\n') result += "# ";
                ++i;
            }
            handled = true;
            break;
        }
        if (handled) continue;
        for (const auto& m : d->line_comments) {
            if (!lineCommentBegins(code, i, m)) continue;
            if (patternsReadOpener(m.marker)) {
                result += m.marker;
            } else {
                result += '#';
                result.append(m.marker.size() - 1, ' ');
            }
            i += m.marker.size();
            while (i < code.size() && code[i] != '\n') result += code[i++];
            if (i < code.size()) result += '\n';
            handled = true;
            break;
        }
        if (handled) continue;
        result += code[i];
    }
    return result;
}

}  // namespace lang
}  // namespace naab
