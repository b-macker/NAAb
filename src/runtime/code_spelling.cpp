// See naab/code_spelling.h.
#include "naab/code_spelling.h"

#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <vector>

#include "naab/language_descriptors.h"

namespace naab {
namespace spelling {

namespace {

bool nameChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}
bool blank(char c) { return c == ' ' || c == '\t'; }
bool space(char c) { return blank(c) || c == '\n' || c == '\r'; }

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Up to `max` hex digits at `i` (moved past them); -1 when there is none.
long readHex(const std::string& s, size_t& i, size_t max) {
    long v = 0;
    size_t n = 0;
    while (n < max && i < s.size() && hexValue(s[i]) >= 0) { v = v * 16 + hexValue(s[i]); ++i; ++n; }
    return n ? v : -1;
}

// The C-style escape whose backslash is at `i`: its character appended to
// `out`, `i` left on its last character. One naming no ASCII character is kept.
void decodeEscape(const std::string& s, size_t& i, std::string& out) {
    if (i + 1 >= s.size()) { out += s[i]; return; }
    const char c = s[i + 1];
    size_t j = i + 2;
    long v = -1;
    if (c == 'n' || c == 'r') v = '\n';
    else if (c == 't' || c == 'v' || c == 'f') v = ' ';
    else if (c == 'x') v = readHex(s, j, 2);
    else if (c == 'u' && j < s.size() && s[j] == '{') { ++j; v = readHex(s, j, 6); if (j < s.size() && s[j] == '}') ++j; }
    else if (c == 'u') v = readHex(s, j, 4);
    else if (c == 'U') v = readHex(s, j, 8);
    else if (c >= '0' && c <= '7') {
        v = c - '0';
        for (int n = 0; n < 2 && j < s.size() && s[j] >= '0' && s[j] <= '7'; ++n, ++j) v = v * 8 + (s[j] - '0');
    } else { out += c; i += 1; return; }   // \\ \" \' and any other: the character
    if (v <= 0 || v > 126) { out += s[i]; return; }
    out += static_cast<char>(v);
    i = j - 1;
}

}  // namespace

const char* nfkcAscii(uint32_t code_point) {
    struct Fold { uint32_t cp; const char* to; };
    static const Fold table[] = {
#include "nfkc_ascii.inc"
    };
    const Fold* end = table + sizeof(table) / sizeof(table[0]);
    const Fold* it = std::lower_bound(table, end, code_point,
                                      [](const Fold& f, uint32_t cp) { return f.cp < cp; });
    return it != end && it->cp == code_point ? it->to : nullptr;
}

std::string decodeIdentifierEscapes(const std::string& code, const std::string& lang) {
    if (lang != "javascript" && lang != "typescript" && lang != "csharp") return code;
    if (code.find("\\u") == std::string::npos) return code;
    std::string out;
    out.reserve(code.size());
    for (size_t i = 0; i < code.size(); ++i) {
        if (code[i] != '\\' || i + 1 >= code.size()) { out += code[i]; continue; }
        if (code[i + 1] != 'u') {             // another escape: both characters, so that
            out += code[i];                   // the `u` of `\\u0041` stays text
            out += code[++i];
            continue;
        }
        size_t j = i + 2;
        long v = -1;
        if (j < code.size() && code[j] == '{') {
            ++j;
            v = readHex(code, j, 6);
            if (j < code.size() && code[j] == '}') ++j; else v = -1;
        } else {
            const size_t from = j;
            v = readHex(code, j, 4);
            if (j - from != 4) v = -1;
        }
        if (v > 0 && v < 128 && (nameChar(static_cast<char>(v)) || v == '$')) {
            out += static_cast<char>(v);
            i = j - 1;
        } else {
            out += code[i];
        }
    }
    return out;
}

std::string plainNames(const std::string& code, const std::string& lang) {
    static const std::vector<std::string> kScoped = {"cpp", "rust", "ruby", "php", "csharp"};
    const bool scoped = std::find(kScoped.begin(), kScoped.end(), lang) != kScoped.end();
    // A joined line first: `os\` and `.path` are one name.
    std::string joined;
    joined.reserve(code.size());
    for (size_t i = 0; i < code.size(); ++i) {
        if (code[i] == '\\' && code.compare(i + 1, 1, "\n") == 0) { i += 1; continue; }
        if (code[i] == '\\' && code.compare(i + 1, 2, "\r\n") == 0) { i += 2; continue; }
        joined += code[i];
    }
    const std::string text = naab::lang::stripComments(joined, lang);
    std::string out;
    out.reserve(text.size());
    auto dropSpaceBefore = [&out] { while (!out.empty() && space(out.back())) out.pop_back(); };
    for (size_t i = 0; i < text.size(); ++i) {
        const bool scope = scoped && text.compare(i, 2, "::") == 0;
        if (text[i] == '.' || scope) {
            dropSpaceBefore();
            out += scope ? "::" : ".";
            if (scope) ++i;
            while (i + 1 < text.size() && space(text[i + 1])) ++i;
            continue;
        }
        if (text[i] == '(') {
            size_t k = out.size();
            while (k > 0 && space(out[k - 1])) --k;
            if (k > 0 && nameChar(out[k - 1])) out.resize(k);
        }
        out += text[i];
    }
    return out;
}

std::string plainCommands(const std::string& code, const std::string& lang) {
    std::string text;
    if (lang == "shell") {
        text = code;
    } else {
        text.reserve(code.size());
        for (size_t i = 0; i < code.size(); ++i) {
            if (code[i] == '\\') decodeEscape(code, i, text);
            else text += code[i];
        }
    }
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c == '$' && i + 1 < text.size() && (text[i + 1] == '\'' || text[i + 1] == '"')) {
            if (text[i + 1] == '"') continue;                       // $"..." is "..."
            for (i += 2; i < text.size() && text[i] != '\''; ++i) { // $'...' has escapes
                if (text[i] == '\\') decodeEscape(text, i, out);
                else out += text[i];
            }
            continue;
        }
        if (c == '\'' || c == '"') continue;
        if (c == '\\') {
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;    // a joined line
            continue;                                               // else: the next, as it is
        }
        if (c == '\t') c = ' ';
        if (c == ' ' && !out.empty() && out.back() == ' ') continue;
        // {rm,-rf,/} is `rm -rf /`: a brace word with commas, nothing nested.
        if (c == '{' && (out.empty() || space(out.back()) || std::string(";&|(").find(out.back()) != std::string::npos)) {
            const size_t end = text.find_first_of("{}\n \t", i + 1);
            if (end != std::string::npos && text[end] == '}' && text.find(',', i) < end) {
                for (size_t k = i + 1; k < end; ++k) out += text[k] == ',' ? ' ' : text[k];
                i = end;
                continue;
            }
        }
        out += c;
    }
    return out;
}

std::string plainShellNames(const std::string& code) {
    static const std::vector<std::string> kLeadWords = {
        "if", "then", "else", "elif", "do", "while", "until", "!", "{", "time", "exec", "command", "builtin"};
    std::string out;
    bool at_command = true, after_redirect = false;
    size_t i = 0;
    while (i < code.size()) {
        const char c = code[i];
        if (blank(c) || c == '\r') { out += ' '; ++i; continue; }
        if (c == '\\' && i + 1 < code.size() && code[i + 1] == '\n') { i += 2; continue; }
        if (c == '#') {                          // at a word's start: a comment
            while (i < code.size() && code[i] != '\n') ++i;
            continue;
        }
        if (c == '\n' || c == ';' || c == '&' || c == '|' || c == '(' || c == ')' || c == '`') {
            out += c; ++i; at_command = true; after_redirect = false; continue;
        }
        if (c == '<' || c == '>') { out += c; ++i; after_redirect = true; continue; }
        // One word, its quotes and backslashes resolved.
        std::string word, variables;
        bool quoted = false;
        while (i < code.size() && !space(code[i]) && std::string(";&|()<>`").find(code[i]) == std::string::npos) {
            if (code[i] == '\\') {
                if (i + 1 < code.size() && code[i + 1] != '\n') word += code[i + 1];
                i += 2;
            } else if (code[i] == '$' && i + 1 < code.size() && code[i + 1] == '\'') {
                quoted = true;
                for (i += 2; i < code.size() && code[i] != '\''; ++i) {
                    if (code[i] == '\\') decodeEscape(code, i, word);
                    else word += code[i];
                }
                ++i;
            } else if (code[i] == '\'') {
                quoted = true;
                for (++i; i < code.size() && code[i] != '\''; ++i) word += code[i];
                ++i;
            } else if (code[i] == '"') {
                quoted = true;
                for (++i; i < code.size() && code[i] != '"'; ++i) {
                    if (code[i] == '\\' && i + 1 < code.size()) {
                        word += code[++i];
                        continue;
                    }
                    if (code[i] == '$') {
                        size_t j = i + 1;
                        if (j < code.size() && code[j] == '{') ++j;
                        const size_t from = j;
                        while (j < code.size() && nameChar(code[j])) ++j;
                        if (j > from) variables += "$" + code.substr(from, j - from) + " ";
                    }
                    word += code[i];
                }
                ++i;
            } else {
                word += code[i++];
            }
        }
        const size_t eq = word.find('=');
        const bool assignment = eq != std::string::npos && eq > 0 &&
            std::all_of(word.begin(), word.begin() + static_cast<long>(eq), nameChar);
        if (at_command && !after_redirect && assignment && quoted) {
            out += word.substr(0, eq + 1) + variables;   // X='text' holds text
        } else if (at_command && !after_redirect) {
            out += word;
            if (!assignment && std::find(kLeadWords.begin(), kLeadWords.end(), word) == kLeadWords.end())
                at_command = false;
        } else {
            out += quoted ? variables : word;
        }
        after_redirect = false;
    }
    return out;
}

}  // namespace spelling
}  // namespace naab
