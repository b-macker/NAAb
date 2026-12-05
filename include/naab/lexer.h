#pragma once

// NAAb Block Assembly Language - Lexer
// Ported from Python implementation (naab/compiler/lexer.py)

#include <string>
#include <vector>
#include <unordered_map>
#include <optional>

// Windows SDK headers define macros that clash with NAAb token names:
//   IN        -> empty (SAL annotation in <winnt.h>)
//   CONST     -> const  (in <winnt.h>)
//   INTERFACE -> struct (in <objbase.h>)
// Undefine them here so the enum compiles correctly on Windows.
#ifdef _WIN32
#  ifdef IN
#    undef IN
#  endif
#  ifdef CONST
#    undef CONST
#  endif
#  ifdef INTERFACE
#    undef INTERFACE
#  endif
#endif

namespace naab {
namespace lexer {

// Token types for .naab language
enum class TokenType {
    // Keywords
    USE, AS, FUNCTION, ASYNC, METHOD, RETURN,
    IF, ELSE, FOR, IN, WHILE, BREAK, CONTINUE,
    MATCH, TRY, CATCH, THROW, FINALLY,  // Phase 4.1: Exception handling
    STRUCT, CLASS, INIT, MODULE, EXPORT, IMPORT, FROM, DEFAULT, NEW,
    CONFIG, MAIN, LET, CONST, AWAIT, NULL_LITERAL,
    REF,  // Phase 2.1: Reference types
    ENUM,  // Phase 2.4.3: Enum types
    INTERFACE,  // Phase 6: Interface declarations
    IMPLEMENTS, // Phase 6: Struct implements interface
    YIELD,      // Phase 5: Generator yield
    RUNTIME,  // Phase 12: Persistent sub-runtime contexts

    // Literals
    IDENTIFIER,
    BLOCK_ID,      // BLOCK-CPP-00123
    NUMBER,
    STRING,
    BOOLEAN,
    INLINE_CODE,   // Raw code inside << ... >>

    // Operators
    PLUS,          // +
    MINUS,         // -
    STAR,          // *
    SLASH,         // /
    PERCENT,       // %
    EQ,            // =
    PLUS_EQ,       // +=
    MINUS_EQ,      // -=
    STAR_EQ,       // *=
    SLASH_EQ,      // /=
    PERCENT_EQ,    // %=
    EQEQ,          // ==
    NE,            // !=
    LT,            // <
    LE,            // <=
    GT,            // >
    GE,            // >=
    LT_LT,         // << (inline code start)
    GT_GT,         // >> (inline code end)
    PIPE,          // |
    PIPELINE,      // |>
    AMPERSAND,     // &
    AND,           // &&
    OR,            // ||
    NOT,           // !
    DOT,           // .
    DOTDOT,        // .. (range operator - exclusive)
    DOTDOTDOT,     // ... (spread/rest operator)
    DOTDOT_EQ,     // ..= (range operator - inclusive)
    ARROW,         // ->
    FAT_ARROW,     // =>
    QUESTION,      // ?
    QUESTION_DOT,  // ?.
    QUESTION_QUESTION, // ??
    QUESTION_QUESTION_EQ, // ??=
    COLON,         // :
    DOUBLE_COLON,  // ::

    // Delimiters
    LPAREN,        // (
    RPAREN,        // )
    LBRACE,        // {
    RBRACE,        // }
    LBRACKET,      // [
    RBRACKET,      // ]
    COMMA,         // ,
    SEMICOLON,     // ;

    // Special
    NEWLINE,
    END_OF_FILE,
    COMMENT,
};

// A lexical token
struct Token {
    TokenType type;
    std::string value;
    int line;
    int column;

    Token(TokenType t, std::string v, int l, int c)
        : type(t), value(std::move(v)), line(l), column(c) {}
};

// Lexer for .naab language
class Lexer {
public:
    explicit Lexer(const std::string& source);

    // Tokenize the source code
    std::vector<Token> tokenize();

    // Get current position
    int getLine() const { return line_; }
    int getColumn() const { return column_; }

    // The line of each ordinary comment (#, //, /* */) tokenize() skipped, in
    // order. /// doc comments are tokens (COMMENT) and are not listed here.
    // The formatter compares these before it rewrites a file (A247).
    const std::vector<int>& skippedCommentLines() const { return skipped_comment_lines_; }

private:
    std::string source_;
    size_t pos_;
    int line_;
    int column_;
    std::vector<Token> tokens_;
    std::vector<int> skipped_comment_lines_;

    // Character navigation
    std::optional<char> currentChar() const;
    std::optional<char> peekChar(int offset = 1) const;
    void advance();

    // Whitespace and comments
    void skipWhitespace();
    void skipComment();

    // Token readers
    std::string readIdentifier();
    std::string readBlockId();
    std::string readNumber();
    std::string readString(bool is_fstring = false);
    std::string readInlineCode();  // Read code between << and >>

    // Keywords map
    static const std::unordered_map<std::string, TokenType> keywords_;
};

} // namespace lexer
} // namespace naab

