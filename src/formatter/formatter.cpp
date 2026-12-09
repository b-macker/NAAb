// NAAb Auto-Formatter Implementation
// AST-based code formatter with configurable style rules

#include "formatter.h"
#include "naab/string_interpolation.h"
#include "naab/ast.h"
#include "naab/parser.h"
#include "naab/lexer.h"
#include <fmt/core.h>
#include <algorithm>
#include <toml++/toml.h>

namespace naab {
namespace formatter {

// ============================================================================
// Helper Functions
// ============================================================================

using naab::ast::BinaryOp;
using naab::ast::UnaryOp;

static std::string binaryOpToString(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add: return "+";
        case BinaryOp::Sub: return "-";
        case BinaryOp::Mul: return "*";
        case BinaryOp::Div: return "/";
        case BinaryOp::Mod: return "%";
        case BinaryOp::Eq: return "==";
        case BinaryOp::Ne: return "!=";
        case BinaryOp::Lt: return "<";
        case BinaryOp::Le: return "<=";
        case BinaryOp::Gt: return ">";
        case BinaryOp::Ge: return ">=";
        case BinaryOp::And: return "and";
        case BinaryOp::Or: return "or";
        case BinaryOp::NullCoalesce: return "??";
        case BinaryOp::Assign: return "=";
        case BinaryOp::Pipeline: return "|>";
        case BinaryOp::Subscript: return "[]";
        default: return "?";
    }
}

static std::string unaryOpToString(UnaryOp op) {
    switch (op) {
        case UnaryOp::Not: return "not ";
        case UnaryOp::Neg: return "-";
        case UnaryOp::Pos: return "+";
        default: return "?";
    }
}

// The type the parser gives a parameter or function written without one.
static bool isParserDefaultType(const ast::Type& t) {
    const ast::Type d = ast::Type::makeAny();
    return t.kind == d.kind && t.is_nullable == d.is_nullable &&
           t.is_reference == d.is_reference && !t.element_type && !t.key_value_types &&
           t.struct_name.empty() && t.enum_name.empty() && t.module_prefix.empty() &&
           t.type_arguments.empty() && t.type_parameter_name.empty() && t.union_types.empty();
}

// The text between the quotes of a string literal whose value (as the lexer
// decoded it) is `v`. Outside ${...} the characters the lexer decodes are
// escaped again; a ${...} region is copied as the lexer kept it (it does not
// decode inside one), and the lexer's marker for an escaped \${ is written
// back as \$ so the formatted file's literal ${ does not become interpolation.
// Anything this gets wrong is caught by the fidelity check (A247).
static std::string stringLiteralBody(const std::string& v) {
    const std::string marker(interp::kEscapedDollar);
    std::string out;
    size_t i = 0;
    while (i < v.size()) {
        if (v.compare(i, marker.size(), marker) == 0) {
            out += "\\$";
            i += marker.size();
            continue;
        }
        if (v[i] == '$' && i + 1 < v.size() && v[i + 1] == '{') {
            // copy the interpolation region raw, as readString() keeps it
            int depth = 0;
            size_t j = i + 1;
            for (; j < v.size(); ++j) {
                char c = v[j];
                if (c == '{') {
                    depth++;
                } else if (c == '}') {
                    if (--depth == 0) { ++j; break; }
                } else if (c == '"' || c == '\'') {
                    char q = c;
                    for (++j; j < v.size() && v[j] != q; ++j) {
                        if (v[j] == '\\' && j + 1 < v.size()) ++j;
                    }
                }
            }
            out.append(v, i, j - i);
            i = j;
            continue;
        }
        switch (v[i]) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            case '\r': out += "\\r"; break;
            case '\0': out += "\\0"; break;
            case '\x1b': out += "\\e"; break;
            default:   out += v[i]; break;
        }
        ++i;
    }
    return out;
}

// FormatterOptions::defaults() and FormatterOptions::fromFile() are
// defined in style_config.cpp to avoid duplicate symbol errors.

// ============================================================================
// Fidelity check (A247)
// ============================================================================

namespace {

using lexer::TokenType;

bool isCloser(TokenType t) {
    return t == TokenType::RPAREN || t == TokenType::RBRACKET || t == TokenType::RBRACE;
}

// The tokens that carry the program. Dropped: newlines and semicolons (the
// parser takes a newline and a `;` as the same statement separator, and the
// formatter chooses the layout), the end marker, and a comma whose next token
// past newlines and semicolons closes a bracket. The parser accepts such a
// trailing comma only between struct and enum fields (where `,`, `;` and a
// newline are one separator); anywhere else the formatter's trailing comma
// does not parse, and refusalReason()'s re-read refuses it. Every other comma
// is kept. A /// doc comment is a COMMENT token and is kept: governance reads
// @intent from it.
std::vector<const lexer::Token*> carriedTokens(const std::vector<lexer::Token>& toks) {
    std::vector<const lexer::Token*> out;
    for (size_t i = 0; i < toks.size(); ++i) {
        const TokenType ty = toks[i].type;
        if (ty == TokenType::NEWLINE || ty == TokenType::SEMICOLON ||
            ty == TokenType::END_OF_FILE) {
            continue;
        }
        if (ty == TokenType::COMMA) {
            size_t j = i + 1;
            while (j < toks.size() && (toks[j].type == TokenType::NEWLINE ||
                                       toks[j].type == TokenType::SEMICOLON)) {
                ++j;
            }
            if (j < toks.size() && isCloser(toks[j].type)) continue;
        }
        out.push_back(&toks[i]);
    }
    return out;
}

// How a token is named in the refusal: never a string's or a block's text,
// which can be anything (and long).
std::string shownToken(const lexer::Token& t) {
    switch (t.type) {
        case TokenType::STRING: return "a string literal";
        case TokenType::INLINE_CODE: return "a polyglot block";
        case TokenType::COMMENT: return "a /// comment";
        default: break;
    }
    std::string v = t.value.substr(0, 32);
    for (char& c : v) {
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    }
    return "`" + v + "`";
}

}  // namespace

std::string refusalReason(const std::string& source, const std::string& output,
                          const FormatterOptions& options, const std::string& filename) {
    std::string why = unfaithfulPoint(source, output);
    if (!why.empty()) return why;
    // The same tokens are not yet the same program: the printer chooses where
    // lines break, and a break the parser does not accept (a wrapped struct
    // literal, a trailing comma in a wrapped list) or one that splits
    // statements differently makes other text. The output, read again, must
    // parse and print as itself.
    try {
        lexer::Lexer relex(output);
        auto out_tokens = relex.tokenize();
        parser::Parser reparser(out_tokens);
        reparser.setSource(output, filename);
        auto reparsed = reparser.parseProgram();
        Formatter again(options);
        again.noteSourceTokens(out_tokens);
        if (again.formatProgram(*reparsed) != output) {
            return "The formatted text reads as a different program "
                   "(formatting it again changes it).";
        }
    } catch (const std::exception&) {
        return "The formatted text does not parse (a line break or comma the "
               "formatter placed where NAAb does not accept one).";
    }
    return "";
}

std::string unfaithfulPoint(const std::string& source, const std::string& output) {
    lexer::Lexer source_lexer(source);
    const std::vector<lexer::Token> source_tokens = source_lexer.tokenize();
    lexer::Lexer output_lexer(output);
    std::vector<lexer::Token> output_tokens;
    try {
        output_tokens = output_lexer.tokenize();
    } catch (const std::exception&) {
        return "the formatted text does not read back as NAAb";
    }

    const auto a = carriedTokens(source_tokens);
    const auto b = carriedTokens(output_tokens);
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        if (a[i]->type != b[i]->type || a[i]->value != b[i]->value) {
            return fmt::format("Line {}: the formatted text differs here ({} in the file, {} "
                               "in the formatted text).",
                               a[i]->line, shownToken(*a[i]), shownToken(*b[i]));
        }
    }
    if (a.size() > b.size()) {
        return fmt::format("Line {}: {} and what follows are not in the formatted text.",
                           a[n]->line, shownToken(*a[n]));
    }
    if (b.size() > a.size()) {
        return fmt::format("Line {}: the formatted text adds {} after it.",
                           a.empty() ? 1 : a.back()->line, shownToken(*b[n]));
    }

    const auto& ca = source_lexer.skippedCommentLines();
    const auto& cb = output_lexer.skippedCommentLines();
    if (ca.size() != cb.size()) {
        if (ca.size() > cb.size()) {
            return fmt::format("Line {}: a comment, and the formatter does not print comments.",
                               ca[cb.size()]);
        }
        return "The formatted text adds a comment the file does not have.";
    }
    return "";
}

// ============================================================================
// FormatterContext Implementation
// ============================================================================

FormatterContext::FormatterContext(const FormatterOptions& options)
    : options_(options) {}

void FormatterContext::increaseIndent() {
    current_indent_ += options_.indent_width;
}

void FormatterContext::decreaseIndent() {
    if (current_indent_ >= options_.indent_width) {
        current_indent_ -= options_.indent_width;
    }
}

void FormatterContext::resetLinePosition() {
    current_line_pos_ = current_indent_;
}

void FormatterContext::advancePosition(size_t chars) {
    current_line_pos_ += chars;
}

void FormatterContext::incrementLineCount() {
    current_line_++;
    resetLinePosition();
}

// ============================================================================
// Formatter Implementation
// ============================================================================

Formatter::Formatter(const FormatterOptions& options)
    : options_(options), context_(options) {}

std::string Formatter::format(const std::string& source_code) {
    return format(source_code, "<input>");
}

std::string Formatter::format(const std::string& source_code, const std::string& filename) {
    try {
        // Tokenize
        lexer::Lexer lexer(source_code);
        auto tokens = lexer.tokenize();

        // Parse
        noteSourceTokens(tokens);

        parser::Parser parser(tokens);
        parser.setSource(source_code, filename);
        auto program = parser.parseProgram();

        // Format
        std::string out = formatProgram(*program);

        // A247: the formatted text must be the same program, or nothing is
        // returned and the caller writes nothing. The printer works from the
        // syntax tree and does not print every node (nor any comment), so this
        // compares what it printed with what was read instead of trusting a
        // list of the nodes it knows.
        const std::string why = refusalReason(source_code, out, options_, filename);
        if (!why.empty()) {
            last_error_ = fmt::format(
                "cannot format {} without changing the program\n\n"
                "  {}\n\n"
                "  Help:\n"
                "  - The file was left unchanged.\n"
                "  - The formatter prints the program from its syntax tree, and it\n"
                "    does not yet print comments, grouping parentheses or every kind\n"
                "    of expression; it refuses a file rather than change what it means.\n",
                filename, why);
            return "";
        }
        return out;
    } catch (const std::exception& e) {
        last_error_ = e.what();
        return "";
    }
}

std::string Formatter::formatProgram(const ast::Program& program) {
    output_.str("");  // Clear output
    output_.clear();
    // Note: context_ cannot be reassigned due to reference member, but it gets reset on next use

    visitProgram(program);

    return output_.str();
}

// ============================================================================
// Output Helper Functions
// ============================================================================

void Formatter::write(const std::string& text) {
    output_ << text;
    context_.advancePosition(text.length());
}

void Formatter::writeLine(const std::string& text) {
    if (!text.empty()) {
        write(text);
    }
    writeNewline();
}

void Formatter::writeIndent() {
    std::string indent(context_.getCurrentIndent(), ' ');
    output_ << indent;
    context_.advancePosition(indent.length());
}

void Formatter::writeSpace() {
    write(" ");
}

void Formatter::writeNewline() {
    output_ << "\n";
    context_.incrementLineCount();
}

void Formatter::writeBlankLines(size_t count) {
    for (size_t i = 0; i < count; ++i) {
        writeNewline();
    }
}

void Formatter::writeSemicolon() {
    if (options_.semicolons == SemicolonStyle::Always) {
        write(";");
    }
    // For Never and AsNeeded, don't add semicolons (parser handles this)
}

bool Formatter::shouldBreakLine(size_t estimated_length) {
    return (context_.getCurrentLinePosition() + estimated_length) > options_.max_line_length;
}

size_t Formatter::estimateLength(const std::string& text) {
    return text.length();
}

size_t Formatter::estimateParamListLength(const std::vector<ast::Parameter>& params) {
    size_t total = 2;  // For parentheses
    for (size_t i = 0; i < params.size(); ++i) {
        total += params[i].name.length() + 2;  // name + ": "
        // Add estimated type length (simplified)
        total += 10;  // Average type name length
        if (i < params.size() - 1) {
            total += 2;  // ", "
        }
    }
    return total;
}

// ============================================================================
// AST Visitor Methods - Program and Declarations
// ============================================================================

void Formatter::visitProgram(const ast::Program& node) {
    bool first = true;
    size_t section_count = 0;

    // Format use statements
    for (const auto& use_stmt : node.getImports()) {
        if (!first) {
            writeBlankLines(options_.blank_lines_between_declarations);
        }
        visitUseStatement(*use_stmt);
        first = false;
        section_count++;
    }

    // Format module use statements
    for (const auto& mod_use : node.getModuleUses()) {
        if (!first) {
            writeBlankLines(options_.blank_lines_between_declarations);
        }
        visitModuleUseStmt(*mod_use);
        first = false;
    }

    // Blank lines between sections (use statements and declarations)
    if (section_count > 0 && (!node.getStructs().empty() || !node.getEnums().empty() || !node.getFunctions().empty())) {
        writeBlankLines(options_.blank_lines_between_sections);
    }

    // Format struct declarations
    for (const auto& struct_decl : node.getStructs()) {
        if (!first) {
            writeBlankLines(options_.blank_lines_between_declarations);
        }
        visitStructDecl(*struct_decl);
        first = false;
    }

    // Format enum declarations
    for (const auto& enum_decl : node.getEnums()) {
        if (!first) {
            writeBlankLines(options_.blank_lines_between_declarations);
        }
        visitEnumDecl(*enum_decl);
        first = false;
    }

    // Blank lines before functions
    if (!node.getFunctions().empty() && !first) {
        writeBlankLines(options_.blank_lines_between_sections);
    }

    // Format function declarations
    for (const auto& func : node.getFunctions()) {
        if (!first) {
            writeBlankLines(options_.blank_lines_between_declarations);
        }
        visitFunctionDecl(*func);
        first = false;
    }

    // Blank lines before main block
    if (node.getMainBlock() && !first) {
        writeBlankLines(options_.blank_lines_between_sections);
    }

    // Format main block
    if (node.getMainBlock()) {
        visitMainBlock(*node.getMainBlock());
    }
}

void Formatter::visitUseStatement(const ast::UseStatement& node) {
    writeIndent();
    write("use ");
    write(node.getBlockId());
    write(" as ");
    write(node.getAlias());
    writeNewline();
}

void Formatter::visitModuleUseStmt(const ast::ModuleUseStmt& node) {
    writeIndent();
    write("use ");
    write(node.getModulePath());

    if (node.hasAlias()) {
        write(" as ");
        write(node.getAlias());
    }

    writeNewline();
}

void Formatter::visitFunctionDecl(const ast::FunctionDecl& node) {
    writeIndent();

    // Function keyword
    write("fn ");

    // Function name
    write(node.getName());

    // Generic parameters
    const auto& type_params = node.getTypeParams();
    if (!type_params.empty()) {
        write("<");
        for (size_t i = 0; i < type_params.size(); ++i) {
            write(type_params[i]);
            if (i < type_params.size() - 1) {
                write(", ");
            }
        }
        write(">");
    }

    // Parameters - check if needs wrapping
    const auto& params = node.getParams();
    bool multiline_params = shouldBreakLine(estimateParamListLength(params));

    if (multiline_params && !params.empty()) {
        // Multi-line params
        write("(");
        writeNewline();
        context_.increaseIndent();

        for (size_t i = 0; i < params.size(); ++i) {
            writeIndent();
            visitParameter(params[i]);
            if (i < params.size() - 1 || options_.trailing_commas) {
                write(",");
            }
            writeNewline();
        }

        context_.decreaseIndent();
        writeIndent();
        write(")");
    } else {
        // Single line params
        write("(");
        for (size_t i = 0; i < params.size(); ++i) {
            visitParameter(params[i]);
            if (i < params.size() - 1) {
                write(", ");
            }
        }
        write(")");
    }

    // Return type (A247: an unannotated function's is Type::makeAny(), not
    // written by its author, so it is not printed)
    if (node.getReturnType().kind != ast::TypeKind::Void &&
        !isParserDefaultType(node.getReturnType())) {
        write(" -> ");
        visitType(node.getReturnType());
    }

    // Body
    write(" ");
    if (node.getBody()) {
        visitCompoundStmt(*dynamic_cast<ast::CompoundStmt*>(node.getBody()));
    }

    writeNewline();
}

void Formatter::visitMainBlock(const ast::MainBlock& node) {
    writeIndent();
    write("main ");

    if (node.getBody()) {
        visitCompoundStmt(*dynamic_cast<ast::CompoundStmt*>(node.getBody()));
    }

    writeNewline();
}

void Formatter::visitStructDecl(const ast::StructDecl& node) {
    writeIndent();
    write("struct ");
    write(node.getName());

    // Generic parameters
    const auto& type_params = node.getTypeParams();
    if (!type_params.empty()) {
        write("<");
        for (size_t i = 0; i < type_params.size(); ++i) {
            write(type_params[i]);
            if (i < type_params.size() - 1) {
                write(", ");
            }
        }
        write(">");
    }

    write(" {");
    writeNewline();

    context_.increaseIndent();

    const auto& fields = node.getFields();
    for (size_t i = 0; i < fields.size(); ++i) {
        writeIndent();
        visitStructField(fields[i]);
        if (i < fields.size() - 1 || options_.trailing_commas) {
            write(",");
        }
        writeNewline();
    }

    context_.decreaseIndent();
    writeIndent();
    write("}");
    writeNewline();
}

void Formatter::visitEnumDecl(const ast::EnumDecl& node) {
    writeIndent();
    write("enum ");
    write(node.getName());
    write(" {");
    writeNewline();

    context_.increaseIndent();

    const auto& variants = node.getVariants();
    for (size_t i = 0; i < variants.size(); ++i) {
        writeIndent();
        write(variants[i].name);

        if (variants[i].value.has_value()) {
            write(" = ");
            write(std::to_string(*variants[i].value));
        }

        if (i < variants.size() - 1 || options_.trailing_commas) {
            write(",");
        }
        writeNewline();
    }

    context_.decreaseIndent();
    writeIndent();
    write("}");
    writeNewline();
}

// ============================================================================
// AST Visitor Methods - Statements
// ============================================================================

void Formatter::visitCompoundStmt(const ast::CompoundStmt& node) {
    write("{");
    writeNewline();

    context_.increaseIndent();

    const auto& stmts = node.getStatements();
    for (const auto& stmt : stmts) {
        // Visit statement based on its type
        switch (stmt->getKind()) {
            case ast::NodeKind::ExprStmt:
                visitExprStmt(*dynamic_cast<ast::ExprStmt*>(stmt.get()));
                break;
            case ast::NodeKind::ReturnStmt:
                visitReturnStmt(*dynamic_cast<ast::ReturnStmt*>(stmt.get()));
                break;
            case ast::NodeKind::IfStmt:
                visitIfStmt(*dynamic_cast<ast::IfStmt*>(stmt.get()));
                break;
            case ast::NodeKind::ForStmt:
                visitForStmt(*dynamic_cast<ast::ForStmt*>(stmt.get()));
                break;
            case ast::NodeKind::WhileStmt:
                visitWhileStmt(*dynamic_cast<ast::WhileStmt*>(stmt.get()));
                break;
            case ast::NodeKind::BreakStmt:
                visitBreakStmt(*dynamic_cast<ast::BreakStmt*>(stmt.get()));
                break;
            case ast::NodeKind::ContinueStmt:
                visitContinueStmt(*dynamic_cast<ast::ContinueStmt*>(stmt.get()));
                break;
            case ast::NodeKind::VarDeclStmt:
                visitVarDeclStmt(*dynamic_cast<ast::VarDeclStmt*>(stmt.get()));
                break;
            case ast::NodeKind::DestructureStmt:  // A246: was "unknown statement"
                visitDestructureStmt(*dynamic_cast<ast::DestructureStmt*>(stmt.get()));
                break;
            case ast::NodeKind::FunctionDeclStmt: {  // A247: was "unknown statement"
                const auto* fds = dynamic_cast<const ast::FunctionDeclStmt*>(stmt.get());
                if (fds && fds->getDecl()) visitFunctionDecl(*fds->getDecl());
                break;
            }
            case ast::NodeKind::ExportStmt:
                visitExportStmt(*dynamic_cast<ast::ExportStmt*>(stmt.get()));
                break;
            case ast::NodeKind::TryStmt:
                visitTryStmt(*dynamic_cast<ast::TryStmt*>(stmt.get()));
                break;
            case ast::NodeKind::ThrowStmt:
                visitThrowStmt(*dynamic_cast<ast::ThrowStmt*>(stmt.get()));
                break;
            case ast::NodeKind::CompoundStmt:
                writeIndent();
                visitCompoundStmt(*dynamic_cast<ast::CompoundStmt*>(stmt.get()));
                writeNewline();
                break;
            default:
                // Unknown statement type
                writeIndent();
                write("/* unknown statement */");
                writeNewline();
                break;
        }
    }

    context_.decreaseIndent();
    writeIndent();
    write("}");
}

void Formatter::visitExprStmt(const ast::ExprStmt& node) {
    writeIndent();

    // A247: every expression goes through the one dispatcher; a kind it does
    // not print is caught by the fidelity check, never written as a comment.
    visitExpressionNode(node.getExpr());

    writeSemicolon();
    writeNewline();
}

void Formatter::visitReturnStmt(const ast::ReturnStmt& node) {
    writeIndent();
    write("return");

    if (node.getExpr()) {
        writeSpace();
        visitExpressionNode(node.getExpr());
    }

    writeSemicolon();
    writeNewline();
}

void Formatter::visitIfStmt(const ast::IfStmt& node) {
    writeIndent();
    write("if ");

    visitExpressionNode(node.getCondition());

    writeSpace();

    // Then branch
    if (node.getThenBranch()) {
        if (node.getThenBranch()->getKind() == ast::NodeKind::CompoundStmt) {
            visitCompoundStmt(*dynamic_cast<ast::CompoundStmt*>(node.getThenBranch()));
        }
    }

    // Else branch
    if (node.getElseBranch()) {
        write(" else ");

        if (node.getElseBranch()->getKind() == ast::NodeKind::CompoundStmt) {
            visitCompoundStmt(*dynamic_cast<ast::CompoundStmt*>(node.getElseBranch()));
        } else if (node.getElseBranch()->getKind() == ast::NodeKind::IfStmt) {
            // else if
            visitIfStmt(*dynamic_cast<ast::IfStmt*>(node.getElseBranch()));
        }
    }

    writeNewline();
}

void Formatter::visitForStmt(const ast::ForStmt& node) {
    writeIndent();
    write("for ");
    write(node.getVar());
    write(" in ");

    visitExpressionNode(node.getIter());

    writeSpace();

    // Body
    if (node.getBody() && node.getBody()->getKind() == ast::NodeKind::CompoundStmt) {
        visitCompoundStmt(*dynamic_cast<ast::CompoundStmt*>(node.getBody()));
    }

    writeNewline();
}

void Formatter::visitWhileStmt(const ast::WhileStmt& node) {
    writeIndent();
    write("while ");

    visitExpressionNode(node.getCondition());

    writeSpace();

    // Body
    if (node.getBody() && node.getBody()->getKind() == ast::NodeKind::CompoundStmt) {
        visitCompoundStmt(*dynamic_cast<ast::CompoundStmt*>(node.getBody()));
    }

    writeNewline();
}

void Formatter::visitBreakStmt(const ast::BreakStmt& node) {
    (void)node;  // Unused parameter
    writeIndent();
    write("break");
    writeSemicolon();
    writeNewline();
}

void Formatter::visitContinueStmt(const ast::ContinueStmt& node) {
    (void)node;  // Unused parameter
    writeIndent();
    write("continue");
    writeSemicolon();
    writeNewline();
}

void Formatter::visitDestructureStmt(const ast::DestructureStmt& node) {
    writeIndent();
    write(node.isConst() ? "const " : "let ");
    const bool is_array = node.getDestructureKind() == ast::DestructureStmt::Kind::Array;
    write(is_array ? "[" : "{");
    const auto& names = node.getNames();
    for (size_t i = 0; i < names.size(); ++i) {
        if (i > 0) write(", ");
        if (static_cast<int>(i) == node.getRestIndex()) write("...");
        write(names[i]);
    }
    write(is_array ? "]" : "}");
    write(" = ");
    visitExpressionNode(node.getInit());
    writeSemicolon();
    writeNewline();
}

void Formatter::visitVarDeclStmt(const ast::VarDeclStmt& node) {
    writeIndent();
    write(node.isConst() ? "const " : "let ");  // A246: it wrote `let` for both
    write(node.getName());

    // Type annotation
    if (node.getType().has_value()) {
        write(": ");
        visitType(*node.getType());
    }

    // Initializer
    if (node.getInit()) {
        write(" = ");
        visitExpressionNode(node.getInit());
    }

    writeSemicolon();
    writeNewline();
}

void Formatter::visitExportStmt(const ast::ExportStmt& node) {
    writeIndent();
    write("export ");

    switch (node.getKind()) {
        case ast::ExportStmt::ExportKind::Function:
            if (node.getFunctionDecl()) {
                visitFunctionDecl(*node.getFunctionDecl());
            }
            break;
        case ast::ExportStmt::ExportKind::Variable:
            if (node.getVarDecl()) {
                visitVarDeclStmt(*node.getVarDecl());
            }
            break;
        case ast::ExportStmt::ExportKind::Struct:
            if (node.getStructDecl()) {
                visitStructDecl(*node.getStructDecl());
            }
            break;
        case ast::ExportStmt::ExportKind::Enum:
            if (node.getEnumDecl()) {
                visitEnumDecl(*node.getEnumDecl());
            }
            break;
        default:
            write("/* export */");
            writeNewline();
            break;
    }
}

void Formatter::visitTryStmt(const ast::TryStmt& node) {
    writeIndent();
    write("try ");

    if (node.getTryBody()) {
        visitCompoundStmt(*node.getTryBody());
    }

    if (node.getCatchClause()) {
        write(" catch (");
        write(node.getCatchClause()->error_name);
        write(") ");
        visitCompoundStmt(*node.getCatchClause()->body.get());
    }

    if (node.hasFinally() && node.getFinallyBody()) {
        write(" finally ");
        visitCompoundStmt(*node.getFinallyBody());
    }

    writeNewline();
}

void Formatter::visitThrowStmt(const ast::ThrowStmt& node) {
    writeIndent();
    write("throw ");

    visitExpressionNode(node.getExpr());

    writeSemicolon();
    writeNewline();
}

// ============================================================================
// Expression Visitors (Phase 1.2)
// ============================================================================

void Formatter::visitBinaryExpr(const ast::BinaryExpr& node) {
    // Format: left op right
    // Handle operator precedence by parenthesizing when needed

    auto* left = node.getLeft();
    auto* right = node.getRight();

    // Visit left operand
    if (left) {
        visitExpressionNode(left);
    }

    // Operator with spaces
    writeSpace();
    write(binaryOpToString(node.getOp()));
    writeSpace();

    // Visit right operand
    if (right) {
        visitExpressionNode(right);
    }
}

void Formatter::visitUnaryExpr(const ast::UnaryExpr& node) {
    // Format: op operand (e.g., -x, !flag, ~bits)
    write(unaryOpToString(node.getOp()));

    auto* operand = node.getOperand();
    if (operand) {
        visitExpressionNode(operand);
    }
}

void Formatter::visitCallExpr(const ast::CallExpr& node) {
    // Format: callee(args) or callee<types>(args)

    // Callee
    auto* callee = node.getCallee();
    if (callee) {
        visitExpressionNode(callee);
    }

    // Generic type arguments
    const auto& type_args = node.getTypeArguments();
    if (!type_args.empty()) {
        write("<");
        for (size_t i = 0; i < type_args.size(); ++i) {
            visitType(type_args[i]);
            if (i < type_args.size() - 1) {
                write(", ");
            }
        }
        write(">");
    }

    // Arguments
    const auto& args = node.getArgs();

    // Check if we need multi-line formatting
    size_t estimated_length = args.size() * 10;  // Rough estimate per argument

    bool multiline = shouldBreakLine(estimated_length);

    if (multiline && args.size() > 2) {
        write("(\n");
        context_.increaseIndent();

        for (size_t i = 0; i < args.size(); ++i) {
            writeIndent();
            visitExpressionNode(args[i].get());

            if (i < args.size() - 1) {
                write(",");
            } else if (options_.trailing_commas) {
                write(",");
            }

            writeNewline();
        }

        context_.decreaseIndent();
        writeIndent();
        write(")");
    } else {
        // Single-line formatting
        write("(");
        for (size_t i = 0; i < args.size(); ++i) {
            visitExpressionNode(args[i].get());
            if (i < args.size() - 1) {
                write(", ");
            }
        }
        write(")");
    }
}

void Formatter::visitMemberExpr(const ast::MemberExpr& node) {
    // Format: object.member

    auto* object = node.getObject();
    if (object) {
        visitExpressionNode(object);
    }

    write(".");
    write(node.getMember());
}

void Formatter::visitIdentifierExpr(const ast::IdentifierExpr& node) {
    write(node.getName());
}

void Formatter::visitLiteralExpr(const ast::LiteralExpr& node) {
    // Format literal based on its kind
    switch (node.getLiteralKind()) {
        case ast::LiteralKind::Int:
        case ast::LiteralKind::Float:
        case ast::LiteralKind::Bool:
            write(node.getValue());
            break;

        case ast::LiteralKind::String:
            write("\"");
            write(stringLiteralBody(node.getValue()));
            write("\"");
            break;

        case ast::LiteralKind::Null:
            write("null");
            break;

        default:
            write(node.getValue());
            break;
    }
}

void Formatter::visitDictExpr(const ast::DictExpr& node) {
    // Format: {"key": value, ...} or multi-line

    const auto& entries = node.getEntries();

    if (entries.empty()) {
        write("{}");
        return;
    }

    // Decide single-line vs multi-line
    bool multiline = entries.size() > 3 || shouldBreakLine(entries.size() * 15);

    if (multiline) {
        write("{\n");
        context_.increaseIndent();

        for (size_t i = 0; i < entries.size(); ++i) {
            writeIndent();
            visitDictKey(entries[i].first.get());
            write(": ");

            visitExpressionNode(entries[i].second.get());  // Value expression

            if (i < entries.size() - 1) {
                write(",");
            } else if (options_.trailing_commas) {
                write(",");
            }

            writeNewline();
        }

        context_.decreaseIndent();
        writeIndent();
        write("}");
    } else {
        // Single-line
        write("{");
        for (size_t i = 0; i < entries.size(); ++i) {
            visitDictKey(entries[i].first.get());
            write(": ");

            visitExpressionNode(entries[i].second.get());  // Value expression

            if (i < entries.size() - 1) {
                write(", ");
            }
        }
        write("}");
    }
}

void Formatter::noteSourceTokens(const std::vector<lexer::Token>& tokens) {
    bare_key_positions_.clear();
    for (size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (tokens[i].type != lexer::TokenType::STRING && tokens[i + 1].type == lexer::TokenType::COLON)
            bare_key_positions_.insert({tokens[i].line, tokens[i].column});
    }
}

void Formatter::visitDictKey(const ast::Expr* key) {
    // The parser makes a bare name before ':' a string key (parser.cpp, the
    // dict literal); a string key at such a position was written bare.
    if (key && key->getKind() == ast::NodeKind::LiteralExpr) {
        const auto* lit = static_cast<const ast::LiteralExpr*>(key);
        const auto loc = lit->getLocation();
        if (lit->getLiteralKind() == ast::LiteralKind::String &&
            bare_key_positions_.count({loc.line, loc.column})) {
            write(lit->getValue());
            return;
        }
    }
    visitExpressionNode(const_cast<ast::Expr*>(key));
}

void Formatter::visitListExpr(const ast::ListExpr& node) {
    // Format: [elem1, elem2, ...] or multi-line

    const auto& elements = node.getElements();

    if (elements.empty()) {
        write("[]");
        return;
    }

    // Decide single-line vs multi-line
    bool multiline = elements.size() > 3 || shouldBreakLine(elements.size() * 10);

    if (multiline) {
        write("[\n");
        context_.increaseIndent();

        for (size_t i = 0; i < elements.size(); ++i) {
            writeIndent();
            visitExpressionNode(elements[i].get());

            if (i < elements.size() - 1) {
                write(",");
            } else if (options_.trailing_commas) {
                write(",");
            }

            writeNewline();
        }

        context_.decreaseIndent();
        writeIndent();
        write("]");
    } else {
        // Single-line
        write("[");
        for (size_t i = 0; i < elements.size(); ++i) {
            visitExpressionNode(elements[i].get());
            if (i < elements.size() - 1) {
                write(", ");
            }
        }
        write("]");
    }
}

void Formatter::visitRangeExpr(const ast::RangeExpr& node) {
    // Format: start..end or start..=end

    auto* start = node.getStart();
    if (start) {
        visitExpressionNode(start);
    }

    if (node.isInclusive()) {
        write("..=");
    } else {
        write("..");
    }

    auto* end = node.getEnd();
    if (end) {
        visitExpressionNode(end);
    }
}

void Formatter::visitStructLiteralExpr(const ast::StructLiteralExpr& node) {
    // Format: StructName { field1: value1, ... } or multi-line

    write(node.getStructName());
    writeSpace();

    const auto& field_inits = node.getFieldInits();

    if (field_inits.empty()) {
        write("{}");
        return;
    }

    // Decide single-line vs multi-line
    bool multiline = field_inits.size() > 2 || shouldBreakLine(field_inits.size() * 20);

    if (multiline) {
        write("{\n");
        context_.increaseIndent();

        for (size_t i = 0; i < field_inits.size(); ++i) {
            writeIndent();
            write(field_inits[i].first);  // Field name
            write(": ");

            visitExpressionNode(field_inits[i].second.get());  // Field value

            if (i < field_inits.size() - 1) {
                write(",");
            } else if (options_.trailing_commas) {
                write(",");
            }

            writeNewline();
        }

        context_.decreaseIndent();
        writeIndent();
        write("}");
    } else {
        // Single-line
        write("{ ");
        for (size_t i = 0; i < field_inits.size(); ++i) {
            write(field_inits[i].first);  // Field name
            write(": ");

            visitExpressionNode(field_inits[i].second.get());  // Field value

            if (i < field_inits.size() - 1) {
                write(", ");
            }
        }
        write(" }");
    }
}

void Formatter::visitInlineCodeExpr(const ast::InlineCodeExpr& node) {
    // Format: <<language[vars] code >>
    // Preserve polyglot block formatting as-is

    write("<<");
    write(node.getLanguage());

    const auto& bound_vars = node.getBoundVariables();
    if (!bound_vars.empty()) {
        write("[");
        for (size_t i = 0; i < bound_vars.size(); ++i) {
            write(bound_vars[i]);
            if (i < bound_vars.size() - 1) {
                write(", ");
            }
        }
        write("]");
    }

    writeNewline();

    // Write code as-is (preserve formatting inside polyglot blocks)
    write(node.getCode());

    writeNewline();
    write(">>");
}

// Helper method to visit any expression node
void Formatter::visitExpressionNode(ast::Expr* expr) {
    if (!expr) return;

    switch (expr->getKind()) {
        case ast::NodeKind::BinaryExpr:
            visitBinaryExpr(*dynamic_cast<ast::BinaryExpr*>(expr));
            break;
        case ast::NodeKind::UnaryExpr:
            visitUnaryExpr(*dynamic_cast<ast::UnaryExpr*>(expr));
            break;
        case ast::NodeKind::CallExpr:
            visitCallExpr(*dynamic_cast<ast::CallExpr*>(expr));
            break;
        case ast::NodeKind::MemberExpr:
            visitMemberExpr(*dynamic_cast<ast::MemberExpr*>(expr));
            break;
        case ast::NodeKind::IdentifierExpr:
            visitIdentifierExpr(*dynamic_cast<ast::IdentifierExpr*>(expr));
            break;
        case ast::NodeKind::LiteralExpr:
            visitLiteralExpr(*dynamic_cast<ast::LiteralExpr*>(expr));
            break;
        case ast::NodeKind::DictExpr:
            visitDictExpr(*dynamic_cast<ast::DictExpr*>(expr));
            break;
        case ast::NodeKind::ListExpr:
            visitListExpr(*dynamic_cast<ast::ListExpr*>(expr));
            break;
        case ast::NodeKind::RangeExpr:
            visitRangeExpr(*dynamic_cast<ast::RangeExpr*>(expr));
            break;
        case ast::NodeKind::StructLiteralExpr:
            visitStructLiteralExpr(*dynamic_cast<ast::StructLiteralExpr*>(expr));
            break;
        case ast::NodeKind::InlineCodeExpr:
            visitInlineCodeExpr(*dynamic_cast<ast::InlineCodeExpr*>(expr));
            break;
        default:
            write("/* unknown expression */");
            break;
    }
}

// ============================================================================
// Helper Functions - Types and Parameters
// ============================================================================

void Formatter::visitType(const ast::Type& type) {
    switch (type.kind) {
        case ast::TypeKind::Int:
            write("int");
            break;
        case ast::TypeKind::Float:
            write("float");
            break;
        case ast::TypeKind::String:
            write("string");
            break;
        case ast::TypeKind::Bool:
            write("bool");
            break;
        case ast::TypeKind::Void:
            write("void");
            break;
        case ast::TypeKind::Any:
            write("any");
            break;
        case ast::TypeKind::List:
            write("list<");
            if (type.element_type) {
                visitType(*type.element_type);
            } else {
                write("any");
            }
            write(">");
            break;
        case ast::TypeKind::Dict:
            write("dict<");
            if (type.key_value_types) {
                visitType(type.key_value_types->first);
                write(", ");
                visitType(type.key_value_types->second);
            } else {
                write("string, any");
            }
            write(">");
            break;
        case ast::TypeKind::Struct:
            if (!type.module_prefix.empty()) {
                write(type.module_prefix);
                write(".");
            }
            write(type.struct_name);
            break;
        case ast::TypeKind::Enum:
            write(type.enum_name);
            break;
        case ast::TypeKind::Function:
            write("function");
            break;
        default:
            write("unknown");
            break;
    }

    if (type.is_nullable) {
        write("?");
    }
}

void Formatter::visitParameter(const ast::Parameter& param) {
    write(param.name);
    // A247: an unannotated parameter parses to Type::makeAny(); printing it as
    // `: any?` added text the author never wrote. A written `x: any?` reads the
    // same and is therefore not reprinted, which the fidelity check refuses.
    if (!isParserDefaultType(param.type)) {
        write(": ");
        visitType(param.type);
    }
    if (param.default_value.has_value() && *param.default_value) {
        write(" = ");  // A247: the default was dropped, so a call omitting it failed
        visitExpressionNode(param.default_value->get());
    }
}

void Formatter::visitStructField(const ast::StructField& field) {
    write(field.name);
    write(": ");
    visitType(field.type);
}

} // namespace formatter
} // namespace naab
