// NAAb REPL with Readline Support - Enhanced editing with linenoise
// Arrow keys, Ctrl+R search, auto-completion, and full history support

#include "naab/config.h"
#include "naab/repl_gate.h"
#include "naab/lexer.h"
#include "naab/parser.h"
#include "naab/interpreter.h"
#include "naab/paths.h"
#include <fmt/core.h>
#include <string>
#include <sstream>
#include <vector>
#include <cstring>
#include <new>  // For placement new
#include <unordered_map>

// Linenoise for line editing
extern "C" {
#include "../../../external/linenoise.h"
}

namespace naab {
namespace repl {

// Global state for auto-completion
static interpreter::Interpreter* g_interpreter = nullptr;

static std::vector<std::string> g_keywords = {
    // Control flow
    "let", "const", "fn", "func", "function", "def", "return",
    "if", "else", "for", "while", "break", "continue", "in",
    "match", "async", "await",
    // Error handling
    "try", "catch", "throw", "finally",
    // Types & structures
    "struct", "enum", "class", "new",
    // Modules
    "use", "as", "import", "export", "from", "module",
    // Literals
    "true", "false", "null",
    // Other
    "main", "print", "runtime", "ref", "config", "init",
};

static std::vector<std::string> g_stdlib_modules = {
    "array", "string", "math", "time", "env", "file",
    "io", "json", "http", "debug", "csv", "regex", "crypto",
};

static std::unordered_map<std::string, std::vector<std::string>> g_stdlib_functions = {
    {"math", {"abs", "sqrt", "pow", "floor", "ceil", "round", "min", "max", "sin", "cos", "tan", "PI", "E", "pi", "e"}},
    {"string", {"length", "upper", "lower", "trim", "split", "contains", "replace", "starts_with", "ends_with", "char_at", "reverse", "repeat", "pad_left", "pad_right", "index_of", "substring"}},
    {"array", {"length", "push", "pop", "shift", "unshift", "first", "last", "map_fn", "filter_fn", "reduce_fn", "find", "slice", "slice_arr", "reverse", "sort", "contains", "join"}},
    {"time", {"now", "sleep", "format", "elapsed"}},
    {"env", {"get_var", "set_var", "args"}},
    {"file", {"read", "write", "exists", "delete", "list_dir", "mkdir"}},
    {"io", {"read_file", "write_file", "exists", "list_dir", "read_line", "at_end", "line_waiting", "write", "output"}},
    {"json", {"parse", "stringify", "is_valid", "pretty"}},
    {"http", {"get", "post", "put", "delete"}},
    {"debug", {"inspect", "type", "env"}},
    {"csv", {"parse", "stringify"}},
    {"regex", {"match", "replace", "split", "test"}},
    {"crypto", {"hash", "hmac", "random_bytes"}},
};

static std::vector<std::string> g_repl_commands = {
    ":help", ":exit", ":quit", ":clear", ":cls",
    ":history", ":blocks", ":reset", ":stats",
};

// Track user-defined symbols across REPL sessions
static std::vector<std::string> g_user_symbols;

// Extract symbol names from user input (let x, const y, fn foo, func bar)
static void extractUserSymbols(const std::string& input) {
    std::istringstream stream(input);
    std::string token;
    while (stream >> token) {
        if (token == "let" || token == "const") {
            std::string name;
            if (stream >> name) {
                // Remove trailing : or = if present
                size_t end = name.find_first_of(":=");
                if (end != std::string::npos) name = name.substr(0, end);
                if (!name.empty()) {
                    // Avoid duplicates
                    bool found = false;
                    for (const auto& s : g_user_symbols) {
                        if (s == name) { found = true; break; }
                    }
                    if (!found) g_user_symbols.push_back(name);
                }
            }
        } else if (token == "fn" || token == "func" || token == "function" || token == "def") {
            std::string name;
            if (stream >> name) {
                // Remove trailing ( if present
                size_t paren = name.find('(');
                if (paren != std::string::npos) name = name.substr(0, paren);
                if (!name.empty()) {
                    bool found = false;
                    for (const auto& s : g_user_symbols) {
                        if (s == name) { found = true; break; }
                    }
                    if (!found) g_user_symbols.push_back(name);
                }
            }
        }
    }
}

// Auto-completion callback
void completion(const char* buf, linenoiseCompletions* lc) {
    std::string input(buf);

    // Extract the last token being typed
    size_t last_delim = input.find_last_of(" \t\n(,=");
    std::string prefix = (last_delim == std::string::npos) ? input : input.substr(last_delim + 1);
    std::string before = (last_delim == std::string::npos) ? "" : input.substr(0, last_delim + 1);

    if (prefix.empty()) return;

    // REPL commands (when input starts with :)
    if (input[0] == ':') {
        for (const auto& cmd : g_repl_commands) {
            if (cmd.find(input) == 0) {
                linenoiseAddCompletion(lc, cmd.c_str());
            }
        }
        return;
    }

    // Dot notation: "module.func"
    size_t dot_pos = prefix.find('.');
    if (dot_pos != std::string::npos) {
        std::string module_name = prefix.substr(0, dot_pos);
        std::string func_prefix = prefix.substr(dot_pos + 1);
        auto it = g_stdlib_functions.find(module_name);
        if (it != g_stdlib_functions.end()) {
            for (const auto& func : it->second) {
                if (func.find(func_prefix) == 0) {
                    linenoiseAddCompletion(lc, (before + module_name + "." + func).c_str());
                }
            }
        }
        return;
    }

    // Keywords
    for (const auto& kw : g_keywords) {
        if (kw.find(prefix) == 0) {
            linenoiseAddCompletion(lc, (before + kw).c_str());
        }
    }

    // Stdlib module names
    for (const auto& mod : g_stdlib_modules) {
        if (mod.find(prefix) == 0) {
            linenoiseAddCompletion(lc, (before + mod).c_str());
        }
    }

    // User-defined symbols from REPL history
    for (const auto& sym : g_user_symbols) {
        if (sym.find(prefix) == 0) {
            linenoiseAddCompletion(lc, (before + sym).c_str());
        }
    }

    // User-defined symbols from interpreter environment
    if (g_interpreter) {
        auto env = g_interpreter->getGlobalEnv();
        if (env) {
            for (const auto& name : env->getAllNames()) {
                if (name.find(prefix) == 0) {
                    linenoiseAddCompletion(lc, (before + name).c_str());
                }
            }
        }
    }
}

// History hints callback — shows inline completion hint in dim text
char* hints(const char* buf, int* color, int* bold) {
    if (!buf || !*buf) return nullptr;

    // Find last token being typed
    std::string input(buf);
    size_t last_space = input.find_last_of(" \t({[,=");
    std::string prefix = (last_space != std::string::npos) ? input.substr(last_space + 1) : input;
    if (prefix.empty() || prefix.size() < 2) return nullptr;

    // Check keywords
    for (const auto& kw : g_keywords) {
        if (kw.find(prefix) == 0 && kw != prefix) {
            std::string hint = kw.substr(prefix.size());
            *color = 90;  // dim gray
            *bold = 0;
            return strdup(hint.c_str());
        }
    }

    // Check stdlib modules
    for (const auto& mod : g_stdlib_modules) {
        if (mod.find(prefix) == 0 && mod != prefix) {
            std::string hint = mod.substr(prefix.size());
            *color = 90;
            *bold = 0;
            return strdup(hint.c_str());
        }
    }

    return nullptr;
}

class ReadlineReplSession {
public:
    ReadlineReplSession()
        : interpreter_(),
          in_multiline_(false),
          statement_count_(0) {

        g_interpreter = &interpreter_;

        // Configure linenoise
        linenoiseSetMultiLine(1);  // Enable multi-line mode
        linenoiseSetCompletionCallback(completion);
        linenoiseSetHintsCallback(hints);

        // Load history
        linenoiseHistoryLoad(naab::paths::history_file().c_str());
        linenoiseHistorySetMaxLen(1000);
    }

    ~ReadlineReplSession() {
        // Save history
        linenoiseHistorySave(naab::paths::history_file().c_str());
        g_interpreter = nullptr;
    }

    void run() {
        printWelcome();

        std::string accumulated_input;
        char* line_ptr;

        while (true) {
            // Prompt
            const char* prompt = in_multiline_ ? "... " : ">>> ";

            // Read line with linenoise (supports arrow keys, Ctrl+R, etc.)
            line_ptr = linenoise(prompt);

            if (line_ptr == nullptr) {
                // EOF (Ctrl+D)
                printStats();
                fmt::print("\nGoodbye!\n");
                break;
            }

            std::string line(line_ptr);

            // Add to history (linenoise handles deduplication)
            if (!line.empty() && !in_multiline_) {
                linenoiseHistoryAdd(line.c_str());
            }

            // Free the line buffer
            linenoiseFree(line_ptr);

            // Check for REPL commands
            if (!in_multiline_ && !line.empty() && line[0] == ':') {
                handleCommand(line);
                continue;
            }

            // Check for exit
            if (!in_multiline_ && (line == "exit" || line == "quit")) {
                printStats();
                fmt::print("Goodbye!\n");
                break;
            }

            // Accumulate input
            if (in_multiline_) {
                accumulated_input += "\n" + line;
            } else {
                accumulated_input = line;
            }

            // Check if we need more lines (unbalanced braces)
            if (needsMoreInput(accumulated_input)) {
                in_multiline_ = true;
                continue;
            }

            // We have complete input - execute it
            in_multiline_ = false;

            if (!accumulated_input.empty()) {
                extractUserSymbols(accumulated_input);
                executeInputIncremental(accumulated_input);
            }

            accumulated_input.clear();
        }
    }

private:
    interpreter::Interpreter interpreter_;
    bool in_multiline_;
    size_t statement_count_;
    double total_exec_time_ms_;

    void printWelcome() {
        fmt::print("\n");
        fmt::print("\033[36m╔═══════════════════════════════════════════════════════╗\033[0m\n");
        fmt::print("\033[36m║\033[0m  \033[1mNAAb REPL\033[0m — Interactive Shell (linenoise)          \033[36m║\033[0m\n");
        fmt::print("\033[36m║\033[0m  Version {:<45}\033[36m║\033[0m\n", NAAB_VERSION_STRING);
        fmt::print("\033[36m╚═══════════════════════════════════════════════════════╝\033[0m\n");
        fmt::print("\n");
        fmt::print("Features:\n");
        fmt::print("  • Arrow keys for navigation and history\n");
        fmt::print("  • Ctrl+R for reverse search\n");
        fmt::print("  • Tab for auto-completion\n");
        fmt::print("  • Ctrl+A/E for line start/end\n");
        fmt::print("  • Ctrl+U to clear line\n");
        fmt::print("\n");
        fmt::print("Type :help for help, :exit to quit\n\n");
    }

    void handleCommand(const std::string& cmd) {
        if (cmd == ":help" || cmd == ":h") {
            printHelp();
        } else if (cmd == ":exit" || cmd == ":quit" || cmd == ":q") {
            printStats();
            fmt::print("Goodbye!\n");
            std::exit(0);
        } else if (cmd == ":clear" || cmd == ":cls") {
            // Clear screen
            linenoiseClearScreen();
            printWelcome();
        } else if (cmd == ":history") {
            printHistory();
        } else if (cmd == ":blocks") {
            fmt::print("Use 'use BLOCK-ID as Name' to load a block\n");
        } else if (cmd == ":reset") {
            fmt::print("Resetting interpreter state...\n");
            // Use placement new to reconstruct interpreter (copy assignment is deleted)
            interpreter_.~Interpreter();
            new (&interpreter_) interpreter::Interpreter();
            statement_count_ = 0;
            total_exec_time_ms_ = 0;
            g_user_symbols.clear();
            fmt::print("State reset complete\n");
        } else if (cmd == ":stats") {
            printStats();
        } else if (cmd.substr(0, 5) == ":type") {
            std::string expr = (cmd.size() > 6) ? cmd.substr(6) : "";
            if (expr.empty()) {
                fmt::print("  Usage: :type <expression>\n");
            } else {
                try {
                    std::string wrapped = "main { " + expr + " }";
                    lexer::Lexer lx(wrapped);
                    auto toks = lx.tokenize();
                    parser::Parser pr(toks);
                    auto prog = pr.parseProgram();
                    interpreter_.execute(*prog);
                    fmt::print("  \033[36m{}\033[0m\n", interpreter_.getResult().getTypeName());
                } catch (const std::exception& e) {
                    fmt::print("  \033[31mError:\033[0m {}\n", e.what());
                }
            }
        } else if (cmd == ":env") {
            auto vars = interpreter_.getCurrentScopeVariables();
            if (vars.empty()) {
                fmt::print("  (empty environment)\n");
            } else {
                for (const auto& [name, val] : vars) {
                    fmt::print("  {} : \033[36m{}\033[0m = \033[32m{}\033[0m\n", name, val.getTypeName(), val.toString());
                }
            }
        } else {
            fmt::print("Unknown command: {}\n", cmd);
            fmt::print("Type :help for available commands\n");
        }
    }

    void printHelp() {
        fmt::print("\n");
        fmt::print("REPL Commands:\n");
        fmt::print("  :help, :h        Show this help message\n");
        fmt::print("  :exit, :quit, :q Exit the REPL\n");
        fmt::print("  :clear, :cls     Clear the screen\n");
        fmt::print("  :history         Show command history\n");
        fmt::print("  :blocks          Show available blocks\n");
        fmt::print("  :reset           Reset interpreter state\n");
        fmt::print("  :stats           Show performance statistics\n");
        fmt::print("  :type <expr>     Show the type of an expression\n");
        fmt::print("  :env             Show all variables in current scope\n");
        fmt::print("\n");
        fmt::print("Keyboard Shortcuts:\n");
        fmt::print("  Up/Down          Navigate history\n");
        fmt::print("  Left/Right       Move cursor\n");
        fmt::print("  Ctrl+A           Move to line start\n");
        fmt::print("  Ctrl+E           Move to line end\n");
        fmt::print("  Ctrl+U           Clear line\n");
        fmt::print("  Ctrl+K           Delete to end of line\n");
        fmt::print("  Ctrl+W           Delete previous word\n");
        fmt::print("  Ctrl+R           Reverse search history\n");
        fmt::print("  Tab              Auto-completion\n");
        fmt::print("  Ctrl+D           Exit (EOF)\n");
        fmt::print("\n");
    }

    void printHistory() {
        // Linenoise doesn't expose history directly, so we note this
        fmt::print("\nHistory is stored in ~/.naab_history\n");
        fmt::print("Use Up/Down arrows to navigate history\n");
        fmt::print("Use Ctrl+R for reverse search\n\n");
    }

    void printStats() {
        fmt::print("\n");
        fmt::print("Session Statistics:\n");
        fmt::print("  Statements executed: {}\n", statement_count_);
        fmt::print("\n");
    }

    bool needsMoreInput(const std::string& input) {
        int brace_count = 0;
        int paren_count = 0;
        bool in_string = false;
        char string_delimiter = '\0';

        for (size_t i = 0; i < input.length(); ++i) {
            char c = input[i];

            // Handle strings
            if (c == '"' || c == '\'') {
                if (!in_string) {
                    in_string = true;
                    string_delimiter = c;
                } else if (c == string_delimiter && (i == 0 || input[i-1] != '\\')) {
                    in_string = false;
                }
                continue;
            }

            if (in_string) continue;

            // Count braces and parens
            if (c == '{') brace_count++;
            else if (c == '}') brace_count--;
            else if (c == '(') paren_count++;
            else if (c == ')') paren_count--;
        }

        return brace_count > 0 || paren_count > 0;
    }

    void executeInputIncremental(const std::string& input) {
        try {
            // Wrap in minimal context for parsing
            std::string wrapped = "main { " + input + " }";

            lexer::Lexer lexer(wrapped);
            auto tokens = lexer.tokenize();

            parser::Parser parser(tokens);
            auto program = parser.parseProgram();

            // Execute the program
            interpreter_.execute(*program);

            statement_count_++;

        } catch (const std::exception& e) {
            fmt::print("\033[31mError:\033[0m {}\n", e.what());
        }
    }
};

void run_repl_readline() {
    ReadlineReplSession session;
    session.run();
}

} // namespace repl
} // namespace naab

int main() {
    if (int rc = naab::repl::refuseBesideGovernance()) return rc;
    naab::repl::run_repl_readline();
    return 0;
}
