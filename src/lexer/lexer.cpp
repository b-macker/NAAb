// NAAb Lexer - Token scanner
// Ported from Python implementation (naab/compiler/lexer.py)

#include "naab/lexer.h"
#include "naab/string_interpolation.h"
#include "naab/limits.h"  // Week 1, Task 1.2: Input size caps
#include <cctype>
#include <stdexcept>
#include <iostream>
#include <sstream>

namespace naab {
namespace lexer {

// Keywords mapping
const std::unordered_map<std::string, TokenType> Lexer::keywords_ = {
    {"use", TokenType::USE},
    {"as", TokenType::AS},
    {"fn", TokenType::FUNCTION},        // Primary keyword
    {"function", TokenType::FUNCTION},  // Alias (JS/TS style)
    {"func", TokenType::FUNCTION},      // Alias (Go/Swift style)
    {"def", TokenType::FUNCTION},       // Alias (Python style)
    {"async", TokenType::ASYNC},
    {"method", TokenType::METHOD},
    {"return", TokenType::RETURN},
    {"if", TokenType::IF},
    {"else", TokenType::ELSE},
    {"for", TokenType::FOR},
    {"in", TokenType::IN},
    {"while", TokenType::WHILE},
    {"break", TokenType::BREAK},
    {"continue", TokenType::CONTINUE},
    {"match", TokenType::MATCH},
    {"switch", TokenType::MATCH},  // U4: switch is an alias for match
    {"try", TokenType::TRY},       // Phase 4.1
    {"catch", TokenType::CATCH},   // Phase 4.1
    {"throw", TokenType::THROW},   // Phase 4.1
    {"finally", TokenType::FINALLY}, // Phase 4.1
    {"struct", TokenType::STRUCT},
    {"class", TokenType::CLASS},
    {"init", TokenType::INIT},
    {"module", TokenType::MODULE},
    {"export", TokenType::EXPORT},
    {"import", TokenType::IMPORT},
    {"from", TokenType::FROM},
    {"default", TokenType::DEFAULT},
    {"new", TokenType::NEW},
    {"config", TokenType::CONFIG},
    {"main", TokenType::MAIN},
    {"let", TokenType::LET},
    {"const", TokenType::CONST},
    {"await", TokenType::AWAIT},
    {"null", TokenType::NULL_LITERAL},
    {"ref", TokenType::REF},  // Phase 2.1: Reference types
    {"enum", TokenType::ENUM},  // Phase 2.4.3: Enum types
    {"interface", TokenType::INTERFACE},  // Phase 6: Interface declarations
    {"implements", TokenType::IMPLEMENTS}, // Phase 6: Struct implements interface
    {"yield", TokenType::YIELD},          // Phase 5: Generator yield
    {"runtime", TokenType::RUNTIME},  // Phase 12: Persistent sub-runtime contexts
    {"true", TokenType::BOOLEAN},
    {"false", TokenType::BOOLEAN},
    {"and", TokenType::AND},      // Python-style alias for &&
    {"or", TokenType::OR},        // Python-style alias for ||
    {"not", TokenType::NOT},      // Python-style alias for !
};

Lexer::Lexer(const std::string& source)
    : source_(source), pos_(0), line_(1), column_(1) {
    // Week 1, Task 1.2: Check input size to prevent DoS
    limits::checkStringSize(source.size(), "Source file");
}

std::optional<char> Lexer::currentChar() const {
    if (pos_ < source_.length()) {
        return source_[pos_];
    }
    return std::nullopt;
}

std::optional<char> Lexer::peekChar(int offset) const {
    size_t peek_pos = pos_ + offset;
    if (peek_pos < source_.length()) {
        return source_[peek_pos];
    }
    return std::nullopt;
}

void Lexer::advance() {
    if (pos_ < source_.length()) {
        if (source_[pos_] == '\n') {
            line_++;
            column_ = 1;
        } else {
            column_++;
        }
        pos_++;
    }
}

void Lexer::skipWhitespace() {
    while (currentChar() && (*currentChar() == ' ' || *currentChar() == '\t' || *currentChar() == '\r')) {
        advance();
    }
}

void Lexer::skipComment() {
    skipped_comment_lines_.push_back(line_);
    // Handle # style comments (Python)
    if (currentChar() && *currentChar() == '#') {
        while (currentChar() && *currentChar() != '\n') {
            advance();
        }
        return;
    }

    // Handle // style comments (C++/JavaScript)
    if (currentChar() && *currentChar() == '/' &&
        pos_ + 1 < source_.length() && source_[pos_ + 1] == '/') {
        advance();  // Skip first /
        advance();  // Skip second /
        while (currentChar() && *currentChar() != '\n') {
            advance();
        }
        return;
    }

    // Handle /* */ style block comments (C/C++/JavaScript)
    if (currentChar() && *currentChar() == '/' &&
        pos_ + 1 < source_.length() && source_[pos_ + 1] == '*') {
        advance();  // Skip /
        advance();  // Skip *
        while (currentChar()) {
            if (*currentChar() == '*' && pos_ + 1 < source_.length() && source_[pos_ + 1] == '/') {
                advance();  // Skip *
                advance();  // Skip /
                return;
            }
            advance();
        }
    }
}

std::string Lexer::readIdentifier() {
    size_t start = pos_;
    while (currentChar() && (std::isalnum(*currentChar()) || *currentChar() == '_')) {
        advance();
    }
    return source_.substr(start, pos_ - start);
}

std::string Lexer::readBlockId() {
    size_t start = pos_;

    // BLOCK
    while (currentChar() && std::isupper(*currentChar())) {
        advance();
    }

    // -
    if (currentChar() && *currentChar() == '-') {
        advance();
    }

    // LANG
    while (currentChar() && (std::isupper(*currentChar()) || *currentChar() == '+' || *currentChar() == '-')) {
        advance();
    }

    // -
    if (currentChar() && *currentChar() == '-') {
        advance();
    }

    // NUMBER
    while (currentChar() && std::isdigit(*currentChar())) {
        advance();
    }

    return source_.substr(start, pos_ - start);
}

std::string Lexer::readNumber() {
    size_t start = pos_;
    bool has_dot = false;

    // Handle leading dot (like .123)
    if (currentChar() && *currentChar() == '.') {
        has_dot = true;
        advance();
    }

    // Read digits and optional decimal point
    while (currentChar() && (std::isdigit(*currentChar()) || *currentChar() == '.')) {
        if (*currentChar() == '.') {
            // Check if this is the range operator (..)
            auto next = peekChar();
            if (next && *next == '.') {
                // This is .., not a decimal point - stop reading the number
                break;
            }
            if (has_dot) {
                // Already have a dot, stop here
                break;
            }
            has_dot = true;
        }
        advance();
    }

    std::string number = source_.substr(start, pos_ - start);

    // Handle trailing dot (like 123.) - treat as 123.0
    if (number.length() > 0 && number[number.length() - 1] == '.') {
        number += "0";
    }

    // Handle leading dot without digits after (just . followed by non-digit) - shouldn't happen due to check above
    if (number == ".") {
        // This shouldn't happen anymore, but handle gracefully
        number = "0.0";
    }

    return number;
}

std::string Lexer::readString(bool is_fstring) {
    char quote = *currentChar();
    advance();  // Skip opening quote

    std::string value;
    int interp_depth = 0;  // Track ${} nesting depth

    while (currentChar()) {
        char ch = *currentChar();

        // Inside ${...} interpolation block - track braces and skip nested strings
        if (interp_depth > 0) {
            if (ch == '{') {
                interp_depth++;
                value += ch;
                advance();
            } else if (ch == '}') {
                interp_depth--;
                value += ch;
                advance();
            } else if (ch == '"' || ch == '\'') {
                // Nested string inside interpolation - read through it completely
                char nested_quote = ch;
                value += ch;
                advance();
                while (currentChar() && *currentChar() != nested_quote) {
                    if (*currentChar() == '\\') {
                        value += *currentChar();
                        advance();
                        if (currentChar()) {
                            value += *currentChar();
                            advance();
                        }
                        continue;
                    }
                    value += *currentChar();
                    advance();
                }
                if (currentChar()) {
                    value += *currentChar();  // closing nested quote
                    advance();
                }
            } else {
                value += ch;
                advance();
            }
            continue;
        }

        // Not in interpolation - check for end of string
        if (ch == quote) {
            break;
        }

        if (ch == '\\') {
            advance();  // Skip backslash
            if (currentChar()) {
                char escaped = *currentChar();
                switch (escaped) {
                    case 'n':  value += '\n'; break;
                    case 't':  value += '\t'; break;
                    case 'r':  value += '\r'; break;
                    case '\\': value += '\\'; break;
                    case '"':  value += '"';  break;
                    case '\'': value += '\''; break;
                    case '0':  value += '\0'; break;
                    case 'e':  value += '\x1b'; break;  // ESC
                    case '$':
                        // \${ is a literal "${" (JS template literals, shell
                        // ${VAR}). Encoded so no interpolation scanner sees
                        // '$'; decoded by splitInterpolation(). A \$ not
                        // followed by '{' keeps its backslash, as before, so
                        // shell text like "echo \$HOME" is unchanged.
                        if (peekChar() && *peekChar() == '{') {
                            value += interp::kEscapedDollar;
                            value += '{';
                            advance();  // consume '{' so an f-string does not open on it
                        } else {
                            value += "\\$";
                        }
                        break;
                    case '{':
                    case '}':
                        // In an f-string a bare '{' interpolates; \{ and \} are
                        // literal (both accepted, so "\{x\}" reads naturally).
                        // Elsewhere keep the backslash (regex text like "a\{2\}").
                        if (is_fstring) {
                            value += escaped;
                        } else {
                            value += '\\';
                            value += escaped;
                        }
                        break;
                    case 'x': {
                        // \xNN hex escape (exactly 2 hex digits)
                        char hex[3] = {0, 0, 0};
                        for (int hi = 0; hi < 2; hi++) {
                            advance();
                            if (currentChar() && std::isxdigit(*currentChar())) {
                                hex[hi] = *currentChar();
                            } else {
                                // Not enough hex digits — emit literally
                                value += "\\x";
                                value += std::string(hex, hi);
                                if (currentChar()) { value += *currentChar(); }
                                goto after_escape;
                            }
                        }
                        value += static_cast<char>(std::strtol(hex, nullptr, 16));
                        break;
                    }
                    default:
                        value += '\\';
                        value += escaped;
                        break;
                }
                after_escape:
                advance();
            }
        } else if (ch == '$' && peekChar() && *peekChar() == '{') {
            // Start of ${...} interpolation
            value += ch;   // $
            advance();
            value += *currentChar();  // {
            advance();
            interp_depth = 1;
        } else if (is_fstring && ch == '{') {
            // f-string: bare { starts interpolation (equivalent to ${)
            value += '$';  // Insert $ so interpreter sees ${...}
            value += ch;   // {
            advance();
            interp_depth = 1;
        } else {
            value += ch;
            advance();
        }
    }

    if (currentChar() && *currentChar() == quote) {
        advance();  // Skip closing quote
    }

    return value;
}

std::string Lexer::readInlineCode() {
    // Called after we've seen "<<", should read until ">>"
    //
    // IMPORTANT: Only treat >> as closing delimiter when at line start
    // This allows >> to appear in code (bitwise shift, bash redirect, etc.)
    // without prematurely closing the polyglot block.
    //
    // Example that works correctly:
    //   <<python
    //   x = 8 >> 1  # Right shift (>> not at line start)
    //   >>          # Closes block (>> at line start)
    //

    size_t start = pos_;
    size_t start_line = line_;  // Save where the block started
    bool at_line_start = true;  // We start right after the newline following language name

    // Diagnostics for better error messages
    std::vector<size_t> misplaced_closers;  // Lines where >> appears NOT at line start
    std::vector<size_t> nested_openers;     // Lines where another << appears
    std::vector<std::pair<size_t, std::string>> naab_code_inside;  // NAAb keywords inside block
    std::string current_line_text;  // Track current line text for keyword detection

    while (currentChar()) {
        char ch = *currentChar();

        // Check if we're at line start and found closing >>
        if (at_line_start && ch == '>' && peekChar() && *peekChar() == '>') {
            // Found the closing >> at line start
            std::string code = source_.substr(start, pos_ - start);
            return code;
        }

        // Track mid-line >> occurrences
        if (!at_line_start && ch == '>' && peekChar() && *peekChar() == '>') {
            misplaced_closers.push_back(line_);
        }

        // Track nested << occurrences at line start
        if (at_line_start && ch == '<' && peekChar() && *peekChar() == '<') {
            nested_openers.push_back(line_);
        }

        // Update line start tracking
        if (ch == '\n') {
            // Check if the completed line starts with a NAAb keyword
            std::string trimmed = current_line_text;
            size_t first_non_space = trimmed.find_first_not_of(" \t");
            if (first_non_space != std::string::npos) {
                trimmed = trimmed.substr(first_non_space);
                static const std::vector<std::string> naab_keywords = {
                    "main ", "main{", "fn ", "function ", "let ", "use ", "import ", "export "
                };
                for (const auto& kw : naab_keywords) {
                    if (trimmed.size() >= kw.size() && trimmed.substr(0, kw.size()) == kw) {
                        naab_code_inside.push_back({line_, kw.substr(0, kw.size() - 1)});
                        break;
                    }
                }
            }
            current_line_text.clear();

            at_line_start = true;  // Next char will be at line start
            advance();
        } else if (ch == ' ' || ch == '\t' || ch == '\r') {
            if (!at_line_start) current_line_text += ch;
            // Whitespace doesn't change line start status
            advance();
        } else {
            current_line_text += ch;
            // Non-whitespace character - no longer at line start
            at_line_start = false;
            advance();
        }
    }

    // If we get here, we never found the closing >>
    std::ostringstream err;
    err << "Unterminated inline code block starting at line " << start_line
        << " (current position: line " << line_ << ")\n\n"
        << "  Help:\n"
        << "  - The >> closing delimiter MUST be at the START of a new line\n"
        << "  - It cannot appear at the end of a code line\n";

    if (!misplaced_closers.empty()) {
        err << "\n  Likely issue: Found >> on line " << misplaced_closers[0]
            << " but it's NOT at the start of the line.\n"
            << "  Move >> to its own line:\n\n"
            << "    \xE2\x9C\x97 Wrong:  code here >>\n"
            << "    \xE2\x9C\x93 Fix:    code here\n"
            << "             >>\n";
    }

    if (!nested_openers.empty()) {
        err << "\n  Warning: Another <<block>> appears to start at line " << nested_openers[0] << ".\n"
            << "  This block probably should have ended before line " << nested_openers[0] << ".\n";
    }

    if (!naab_code_inside.empty()) {
        err << "\n  Warning: NAAb code detected inside this block (line " << naab_code_inside[0].first
            << ": \"" << naab_code_inside[0].second << " ...\").\n"
            << "  The block likely consumed NAAb code because >> was misplaced.\n";
    }

    err << "\n  \xE2\x9C\x97 Wrong: code here >>\n"
        << "  \xE2\x9C\x93 Right: code here\n"
        << "  >>\n\n"
        << "  Note: >> inside code (bitwise shift, bash redirect) is fine\n"
        << "  as long as it's not at the start of a line.\n";

    throw std::runtime_error(err.str());
}

std::vector<Token> Lexer::tokenize() {
    tokens_.clear();
    skipped_comment_lines_.clear();

    while (currentChar()) {
        char ch = *currentChar();

        // Skip whitespace
        if (ch == ' ' || ch == '\t' || ch == '\r') {
            skipWhitespace();
            continue;
        }

        // Skip comments (#, //, /* */)
        if (ch == '#') {
            skipComment();
            continue;
        }
        if (ch == '/' && pos_ + 1 < source_.length() &&
            (source_[pos_ + 1] == '/' || source_[pos_ + 1] == '*')) {
            // Emit /// doc comments as COMMENT tokens (for @intent parsing)
            if (pos_ + 2 < source_.length() && source_[pos_ + 1] == '/' && source_[pos_ + 2] == '/') {
                int cline = line_, ccol = column_;
                advance(); advance(); advance();  // Skip ///
                // Skip optional leading space
                if (currentChar() && *currentChar() == ' ') advance();
                size_t start = pos_;
                while (currentChar() && *currentChar() != '\n') advance();
                std::string content = source_.substr(start, pos_ - start);
                tokens_.emplace_back(TokenType::COMMENT, content, cline, ccol);
                continue;
            }
            skipComment();
            continue;
        }

        // Newline
        if (ch == '\n') {
            tokens_.emplace_back(TokenType::NEWLINE, "\n", line_, column_);
            advance();
            continue;
        }

        // Block ID
        if (ch == 'B' && pos_ + 6 <= source_.length() &&
            source_.substr(pos_, 6) == "BLOCK-") {
            int line = line_, col = column_;
            std::string block_id = readBlockId();
            tokens_.emplace_back(TokenType::BLOCK_ID, block_id, line, col);
            continue;
        }

        // f-string: f"hello {name}" — shorthand for "hello ${name}"
        if (ch == 'f' && peekChar() && (*peekChar() == '"' || *peekChar() == '\'')) {
            int line = line_, col = column_;
            advance();  // skip 'f'
            std::string str = readString(true);  // is_fstring=true
            tokens_.emplace_back(TokenType::STRING, str, line, col);
            continue;
        }

        // Identifier or keyword
        if (std::isalpha(ch) || ch == '_') {
            int line = line_, col = column_;
            std::string identifier = readIdentifier();

            // Check if keyword
            auto it = keywords_.find(identifier);
            TokenType type = (it != keywords_.end()) ? it->second : TokenType::IDENTIFIER;
            tokens_.emplace_back(type, identifier, line, col);
            continue;
        }

        // Number (including leading decimal like .123)
        if (std::isdigit(ch)) {
            int line = line_, col = column_;
            std::string number = readNumber();
            tokens_.emplace_back(TokenType::NUMBER, number, line, col);
            continue;
        }

        // Leading decimal number (like .123)
        auto next_char = peekChar();
        if (ch == '.' && next_char && std::isdigit(*next_char)) {
            int line = line_, col = column_;
            std::string number = readNumber();
            tokens_.emplace_back(TokenType::NUMBER, number, line, col);
            continue;
        }

        // String
        if (ch == '"' || ch == '\'') {
            int line = line_, col = column_;
            std::string str = readString();
            tokens_.emplace_back(TokenType::STRING, str, line, col);
            continue;
        }

        // Two-character operators
        auto next = peekChar();
        int line = line_, col = column_;

        if (ch == '=' && next && *next == '=') {
            tokens_.emplace_back(TokenType::EQEQ, "==", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '!' && next && *next == '=') {
            tokens_.emplace_back(TokenType::NE, "!=", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '<' && next && *next == '<') {
            // Inline code block: <<language ... >>
            advance();  // Skip first <
            advance();  // Skip second <

            // Skip whitespace after <<
            while (currentChar() && (*currentChar() == ' ' || *currentChar() == '\t')) {
                advance();
            }

            // Read language name
            if (!currentChar() || !std::isalpha(*currentChar())) {
                throw std::runtime_error(
                    "Expected language name after '<<' at line " + std::to_string(line_) + "\n\n"
                    "  Help:\n"
                    "  - Polyglot blocks need a language name: <<python, <<javascript, etc.\n"
                    "  - Supported languages: python, javascript, typescript, rust, cpp, csharp,\n"
                    "    shell, php, ruby, go\n\n"
                    "  Example:\n"
                    "    let result = <<python\n"
                    "    x = 42\n"
                    "    x * 2\n"
                    "    >>\n"
                );
            }

            std::string language = readIdentifier();

            // Check for common mistake: parentheses instead of brackets for binding
            if (currentChar() && *currentChar() == '(') {
                throw std::runtime_error(
                    "Polyglot variable binding uses square brackets, not parentheses at line " + std::to_string(line_) + "\n\n"
                    "  \xE2\x9C\x97 Wrong: <<" + language + "(data)\n"
                    "  \xE2\x9C\x93 Right: <<" + language + "[data]\n\n"
                    "  Multiple variables:\n"
                    "    <<" + language + "[var1, var2] -> JSON\n"
                    "    # code using var1 and var2\n"
                    "    >>\n"
                );
            }

            // Phase 2.2: Check for optional variable binding list [var1, var2]
            std::string var_list;
            if (currentChar() && *currentChar() == '[') {
                advance();  // Skip [

                // Read everything until ]
                while (currentChar() && *currentChar() != ']') {
                    var_list += *currentChar();
                    advance();
                }

                if (!currentChar() || *currentChar() != ']') {
                    throw std::runtime_error("Expected ']' after variable list at line " + std::to_string(line_));
                }
                advance();  // Skip ]
            }

            // Phase 12: Check for optional return type: -> JSON
            std::string return_type;
            // Skip whitespace before ->
            while (currentChar() && (*currentChar() == ' ' || *currentChar() == '\t')) {
                advance();
            }
            if (currentChar() && *currentChar() == '-' && peekChar() && *peekChar() == '>') {
                advance();  // Skip -
                advance();  // Skip >
                // Skip whitespace after ->
                while (currentChar() && (*currentChar() == ' ' || *currentChar() == '\t')) {
                    advance();
                }
                // Read return type identifier
                if (currentChar() && std::isalpha(*currentChar())) {
                    return_type = readIdentifier();
                }
            }

            // Detect single-line block attempt: <<python "hello" >> all on one line
            // Check if >> appears on the same line before any newline
            {
                size_t peek_pos = pos_;
                std::string same_line_content;
                while (peek_pos < source_.size() && source_[peek_pos] != '\n') {
                    same_line_content += source_[peek_pos];
                    peek_pos++;
                }
                if (same_line_content.find(">>") != std::string::npos && same_line_content.size() < 200) {
                    throw std::runtime_error(
                        "Single-line polyglot blocks are not supported at line " + std::to_string(line_) + "\n\n"
                        "  Help: Polyglot blocks must span multiple lines.\n"
                        "  The >> closer must be on its own line.\n\n"
                        "  \xE2\x9C\x97 Wrong:\n"
                        "    let x = <<" + language + " \"hello\" >>\n\n"
                        "  \xE2\x9C\x93 Right:\n"
                        "    let x = <<" + language + "\n"
                        "    \"hello\"\n"
                        "    >>\n"
                    );
                }
            }

            // Skip only newlines after language name (or var list, or return type)
            // Don't skip spaces/tabs - they're part of the code's indentation.
            // advance() already counts the newline. This loop used to ALSO
            // do line_++, so every polyglot block added one phantom line and
            // every line number after it was off by one per block -- error
            // locations, and the line-keyed governance lookups
            // (extractFunctionWithDecl for intent validation, contracts),
            // which then read the WRONG function's body: a function after a
            // <<python>> block was reported as a "rubber stamp" with no
            // branches. Test: tests/parser/test_polyglot_line_numbers.sh
            while (currentChar() && (*currentChar() == '\n' || *currentChar() == '\r')) {
                advance();
            }

            // Read the inline code
            std::string code = readInlineCode();

            // Auto-dedent: strip common leading whitespace PREFIX from polyglot block.
            // Uses prefix-string comparison (not byte count) so mixed tabs/spaces
            // are handled correctly — a tab and a space are never considered equal.
            {
                std::vector<std::string> block_lines;
                std::istringstream stream(code);
                std::string ln;
                while (std::getline(stream, ln)) {
                    block_lines.push_back(ln);
                }

                // Find common whitespace prefix across all non-blank lines
                std::string common_prefix;
                bool prefix_initialized = false;
                for (const auto& bl : block_lines) {
                    if (bl.empty() || bl.find_first_not_of(" \t") == std::string::npos) continue;
                    std::string ws = bl.substr(0, bl.find_first_not_of(" \t"));
                    if (!prefix_initialized) {
                        common_prefix = ws;
                        prefix_initialized = true;
                    } else {
                        // Shrink to longest common prefix (character-exact)
                        size_t max_len = std::min(common_prefix.size(), ws.size());
                        size_t match_len = 0;
                        while (match_len < max_len && common_prefix[match_len] == ws[match_len]) {
                            match_len++;
                        }
                        common_prefix = common_prefix.substr(0, match_len);
                    }
                    if (common_prefix.empty()) break;  // No common prefix possible
                }

                if (!common_prefix.empty()) {
                    bool had_trailing_newline = !code.empty() && code.back() == '\n';
                    std::string dedented;
                    for (size_t i = 0; i < block_lines.size(); i++) {
                        const auto& bl = block_lines[i];
                        if (!bl.empty() && bl.find_first_not_of(" \t") != std::string::npos
                            && bl.size() >= common_prefix.size()
                            && bl.compare(0, common_prefix.size(), common_prefix) == 0) {
                            dedented += bl.substr(common_prefix.size());
                        } else {
                            dedented += bl;
                        }
                        if (i + 1 < block_lines.size()) dedented += '\n';
                    }
                    // Preserve trailing newline if original had one
                    if (had_trailing_newline && !dedented.empty() && dedented.back() != '\n') {
                        dedented += '\n';
                    }
                    code = dedented;
                }
            }

            // Skip the closing >>
            if (currentChar() && *currentChar() == '>' && peekChar() && *peekChar() == '>') {
                advance();  // Skip first >
                advance();  // Skip second >
            }

            // Phase 2.2/12: Create INLINE_CODE token with format:
            // "language[var1,var2]->TYPE:code" or "language->TYPE:code" or "language:code"
            std::string value;
            std::string rt_suffix = return_type.empty() ? "" : "->" + return_type;
            if (!var_list.empty()) {
                value = language + "[" + var_list + "]" + rt_suffix + ":" + code;
            } else {
                value = language + rt_suffix + ":" + code;
            }
            tokens_.emplace_back(TokenType::INLINE_CODE, value, line, col);
            continue;
        }

        if (ch == '<' && next && *next == '=') {
            tokens_.emplace_back(TokenType::LE, "<=", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '>' && next && *next == '>') {
            tokens_.emplace_back(TokenType::GT_GT, ">>", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '>' && next && *next == '=') {
            tokens_.emplace_back(TokenType::GE, ">=", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '-' && next && *next == '>') {
            tokens_.emplace_back(TokenType::ARROW, "->", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '=' && next && *next == '>') {
            tokens_.emplace_back(TokenType::FAT_ARROW, "=>", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '|' && next && *next == '>') {
            tokens_.emplace_back(TokenType::PIPELINE, "|>", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '|' && next && *next == '|') {
            tokens_.emplace_back(TokenType::OR, "||", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '&' && next && *next == '&') {
            tokens_.emplace_back(TokenType::AND, "&&", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == ':' && next && *next == ':') {
            tokens_.emplace_back(TokenType::DOUBLE_COLON, "::", line, col);
            advance();
            advance();
            continue;
        }

        if (ch == '.' && next && *next == '.') {
            auto third = peekChar(2);
            // Check for ... (spread/rest)
            if (third && *third == '.') {
                tokens_.emplace_back(TokenType::DOTDOTDOT, "...", line, col);
                advance(); advance(); advance();
                continue;
            }
            // Check for ..= (inclusive range)
            if (third && *third == '=') {
                tokens_.emplace_back(TokenType::DOTDOT_EQ, "..=", line, col);
                advance(); advance(); advance();
                continue;
            }
            // Otherwise it's .. (exclusive range)
            tokens_.emplace_back(TokenType::DOTDOT, "..", line, col);
            advance(); advance();
            continue;
        }

        // Compound assignment operators (+=, -=, *=, /=, %=)
        if (ch == '+' && next && *next == '=') {
            tokens_.emplace_back(TokenType::PLUS_EQ, "+=", line, col);
            advance(); advance(); continue;
        }
        if (ch == '-' && next && *next == '=') {
            tokens_.emplace_back(TokenType::MINUS_EQ, "-=", line, col);
            advance(); advance(); continue;
        }
        if (ch == '*' && next && *next == '=') {
            tokens_.emplace_back(TokenType::STAR_EQ, "*=", line, col);
            advance(); advance(); continue;
        }
        if (ch == '/' && next && *next == '=') {
            tokens_.emplace_back(TokenType::SLASH_EQ, "/=", line, col);
            advance(); advance(); continue;
        }
        if (ch == '%' && next && *next == '=') {
            tokens_.emplace_back(TokenType::PERCENT_EQ, "%=", line, col);
            advance(); advance(); continue;
        }

        // Single-character tokens
        switch (ch) {
            case '+': tokens_.emplace_back(TokenType::PLUS, "+", line, col); break;
            case '-': tokens_.emplace_back(TokenType::MINUS, "-", line, col); break;
            case '*': tokens_.emplace_back(TokenType::STAR, "*", line, col); break;
            case '/': tokens_.emplace_back(TokenType::SLASH, "/", line, col); break;
            case '%': tokens_.emplace_back(TokenType::PERCENT, "%", line, col); break;
            case '=': tokens_.emplace_back(TokenType::EQ, "=", line, col); break;
            case '<': tokens_.emplace_back(TokenType::LT, "<", line, col); break;
            case '>': tokens_.emplace_back(TokenType::GT, ">", line, col); break;
            case '|': tokens_.emplace_back(TokenType::PIPE, "|", line, col); break;
            case '&': tokens_.emplace_back(TokenType::AMPERSAND, "&", line, col); break;
            case '!': tokens_.emplace_back(TokenType::NOT, "!", line, col); break;
            case '.': tokens_.emplace_back(TokenType::DOT, ".", line, col); break;
            case '?':
                if (peekChar() && *peekChar() == '?') {
                    advance();
                    if (peekChar() && *peekChar() == '=') {
                        tokens_.emplace_back(TokenType::QUESTION_QUESTION_EQ, "??=", line, col);
                        advance();
                    } else {
                        tokens_.emplace_back(TokenType::QUESTION_QUESTION, "??", line, col);
                    }
                } else if (peekChar() && *peekChar() == '.') {
                    tokens_.emplace_back(TokenType::QUESTION_DOT, "?.", line, col);
                    advance();
                } else {
                    tokens_.emplace_back(TokenType::QUESTION, "?", line, col);
                }
                break;
            case ':': tokens_.emplace_back(TokenType::COLON, ":", line, col); break;
            case '(': tokens_.emplace_back(TokenType::LPAREN, "(", line, col); break;
            case ')': tokens_.emplace_back(TokenType::RPAREN, ")", line, col); break;
            case '{': tokens_.emplace_back(TokenType::LBRACE, "{", line, col); break;
            case '}': tokens_.emplace_back(TokenType::RBRACE, "}", line, col); break;
            case '[': tokens_.emplace_back(TokenType::LBRACKET, "[", line, col); break;
            case ']': tokens_.emplace_back(TokenType::RBRACKET, "]", line, col); break;
            case ',': tokens_.emplace_back(TokenType::COMMA, ",", line, col); break;
            case ';': tokens_.emplace_back(TokenType::SEMICOLON, ";", line, col); break;
            default: {
                unsigned char uc = static_cast<unsigned char>(ch);

                // FIX 27: Detect multi-byte UTF-8 characters and show helpful error
                if (uc >= 0x80) {
                    std::string utf8_seq(1, ch);
                    size_t expected_bytes = 0;
                    if ((uc & 0xE0) == 0xC0) expected_bytes = 1;       // 2-byte
                    else if ((uc & 0xF0) == 0xE0) expected_bytes = 2;  // 3-byte
                    else if ((uc & 0xF8) == 0xF0) expected_bytes = 3;  // 4-byte

                    for (size_t b = 0; b < expected_bytes && pos_ < source_.size(); b++) {
                        utf8_seq += source_[pos_];
                        advance();
                    }

                    throw std::runtime_error(
                        "Unexpected Unicode character '" + utf8_seq +
                        "' at line " + std::to_string(line_) +
                        ", column " + std::to_string(column_) + "\n\n"
                        "  Help:\n"
                        "  - NAAb source code should use ASCII characters\n"
                        "  - Unicode characters are allowed inside string literals: \"" + utf8_seq + "\"\n"
                        "  - If this is decorative text (box-drawing, emoji), wrap it in a string:\n"
                        "    io.write(\"" + utf8_seq + "\")\n\n"
                        "  - Common LLM pattern: Use ASCII art instead:\n"
                        "    Wrong: special Unicode characters outside strings\n"
                        "    Right: +-------+  (ASCII equivalent)\n"
                    );
                }

                // ASCII non-printable — show hex
                std::string char_display = (std::isprint(ch)) ?
                    std::string(1, ch) :
                    "\\x" + std::to_string(static_cast<int>(uc));

                throw std::runtime_error(
                    "Unexpected character '" + char_display +
                    "' at line " + std::to_string(line_) +
                    ", column " + std::to_string(column_) + "\n\n"
                    "  Help:\n"
                    "  - Check for typos or invalid characters\n"
                    "  - Special characters in strings must be quoted: \"" + char_display + "\"\n"
                );
            }
        }

        advance();
    }

    // Add EOF token
    tokens_.emplace_back(TokenType::END_OF_FILE, "", line_, column_);
    return tokens_;
}

} // namespace lexer
} // namespace naab
