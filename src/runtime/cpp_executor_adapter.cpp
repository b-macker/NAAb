// NAAb C++ Executor Adapter Implementation
// Adapts CppExecutor to the Executor interface

#include "naab/interpreter.h"  // Phase 2.3: MUST be first for Value definition
#include "naab/cpp_executor_adapter.h"
#include "naab/block_enricher.h"
#include "naab/subprocess_helpers.h"
#include "naab/scoped_temp_dir.h"
#include <fmt/core.h>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <optional>
#include <thread>
#include <regex>
#include "naab/rx.h"
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

namespace naab {
namespace runtime {

// Helper: Get temp directory with Termux fallback
static std::filesystem::path getSafeTempDir() {
    try {
        auto dir = std::filesystem::temp_directory_path();
        if (std::filesystem::is_directory(dir)) return dir;
    } catch (...) {}
    // Termux fallback
    auto fallback = std::filesystem::path("/data/data/com.termux/files/home/.cache/naab");
    std::filesystem::create_directories(fallback);
    return fallback;
}

// Helper: Add hints for common C++ polyglot compilation errors
// Truncate C++ compiler output to show only error lines (not verbose notes)
static std::string truncateCppErrors(const std::string& stderr_output, size_t max_lines = 20) {
    std::string result;
    std::istringstream stream(stderr_output);
    std::string line;
    size_t error_lines = 0;
    size_t total_lines = 0;
    bool in_note = false;

    while (std::getline(stream, line)) {
        total_lines++;
        // Show error and warning lines, skip verbose "note:" lines
        if (line.find("error:") != std::string::npos ||
            line.find("warning:") != std::string::npos) {
            in_note = false;
            if (error_lines < max_lines) {
                result += line + "\n";
                error_lines++;
            }
        } else if (line.find("note:") != std::string::npos) {
            in_note = true;
            // Skip notes - they're too verbose
        } else if (!in_note && error_lines < max_lines) {
            // Show context lines (source code snippets) but not note context
            result += line + "\n";
            error_lines++;
        }
    }

    if (total_lines > error_lines + 5) {
        result += fmt::format("  ({} lines of compiler notes hidden)\n", total_lines - error_lines);
    }

    return result;
}

static std::string addCppCompileHints(const std::string& stderr_output) {
    std::string hints;

    // Detect quote/escaping issues
    if (stderr_output.find("expected expression") != std::string::npos &&
        (stderr_output.find("\\\"") != std::string::npos || stderr_output.find("<<") != std::string::npos)) {
        hints += "\n  Hint: Quote escaping issue in C++ polyglot block.\n"
                 "  Escaped quotes (\\\" ) can get mangled inside <<cpp ... >> blocks.\n"
                 "  Workarounds:\n"
                 "    1. Use C++ raw strings:  R\"(\"key\": \"value\")\" \n"
                 "    2. Use a quote variable:  std::string q = \"\\\"\"; then q + \"key\" + q\n"
                 "    3. Build JSON with char:  char q = '\"'; ss << q << \"key\" << q;\n";
    }

    // Detect return type mismatch (common: returning string from int function)
    if (stderr_output.find("no viable conversion") != std::string::npos &&
        stderr_output.find("return type") != std::string::npos) {
        hints += "\n  Hint: Don't use 'return' in <<cpp>> blocks.\n"
                 "  The last expression is automatically the return value.\n"
                 "  Instead of:  return result;\n"
                 "  Just write:  result\n";
    }

    // Detect return statement issues (polyglot blocks use last expression, not return)
    if (stderr_output.find("return") != std::string::npos &&
        stderr_output.find("void function") != std::string::npos) {
        hints += "\n  Hint: Don't use 'return' in <<cpp>> blocks.\n"
                 "  The last expression is automatically the return value.\n"
                 "  Instead of:  return result;\n"
                 "  Just write:  result\n";
    }

    // Detect lambda capture issues
    if (stderr_output.find("cannot be implicitly captured") != std::string::npos ||
        stderr_output.find("capture-default") != std::string::npos) {
        hints += "\n  Hint: Lambda needs to capture outer variables.\n"
                 "  Change [] to [&] for capture-by-reference:\n"
                 "    auto fn = [&](args) { ... };  // captures all outer vars\n";
    }

    return hints;
}

// Initialize static temp file counter (kept for ABI compatibility; no longer used for naming)
std::atomic<int> CppExecutorAdapter::temp_file_counter_(0);

// V-RCE-005/V-RCE-006: pre-compilation scanner — reject dangerous compile-time directives.
// V-RCE-006 hardens the original scanner to catch angle-bracket includes and line-splice
// obfuscation that bypassed the R16 regex.
static bool isCppSourceSafe(const std::string& code, std::string& reason) {
    // V-RCE-008: Strip CRLF (\r) so line-splicing works for Windows line endings,
    // then collapse line continuations, then strip C-style block comments.
    std::string processed;
    processed.reserve(code.size());
    // Step 1: strip \r (CRLF → LF)
    for (char c : code) {
        if (c != '\r') processed += c;
    }
    // Step 2: collapse line continuations (\<newline>)
    std::string spliced;
    spliced.reserve(processed.size());
    for (size_t i = 0; i < processed.size(); i++) {
        if (processed[i] == '\\' && i + 1 < processed.size() && processed[i + 1] == '\n') {
            i++;  // drop both the backslash and the newline
        } else {
            spliced += processed[i];
        }
    }
    // Step 3: strip C-style block comments (/* ... */)
    processed.clear();
    for (size_t i = 0; i < spliced.size(); i++) {
        if (i + 1 < spliced.size() && spliced[i] == '/' && spliced[i + 1] == '*') {
            i += 2;
            while (i + 1 < spliced.size() && !(spliced[i] == '*' && spliced[i + 1] == '/')) i++;
            if (i + 1 < spliced.size()) i++;  // skip closing */
        } else {
            processed += spliced[i];
        }
    }

    // Reject absolute-path double-quote #include (e.g. #include "/etc/shadow")
    naab::rx::regex abs_include_dq(R"(#\s*include\s*"/)");
    if (naab::rx::regex_search(processed, abs_include_dq)) {
        reason = "absolute-path #include (double-quote) is not permitted in polyglot C++ blocks";
        return false;
    }
    // V-RCE-006: also reject angle-bracket absolute #include (e.g. #include </etc/shadow>)
    naab::rx::regex abs_include_ab(R"(#\s*include\s*</)");
    if (naab::rx::regex_search(processed, abs_include_ab)) {
        reason = "absolute-path #include (angle-bracket) is not permitted in polyglot C++ blocks";
        return false;
    }
    // V-RCE-014: Reject relative path traversal in #include (e.g. #include "../../../etc/shadow")
    // Blocks ".." anywhere in double-quote or angle-bracket include paths.
    // g++ runs without containment, so traversal from mkdtemp dir leaks file contents
    // via compiler errors or successful compilation.
    naab::rx::regex traversal_include_dq(R"(#\s*include\s*"[^"]*\.\.)");
    if (naab::rx::regex_search(processed, traversal_include_dq)) {
        reason = "path traversal in #include is not permitted in polyglot C++ blocks";
        return false;
    }
    naab::rx::regex traversal_include_ab(R"(#\s*include\s*<[^>]*\.\.)");
    if (naab::rx::regex_search(processed, traversal_include_ab)) {
        reason = "path traversal in #include is not permitted in polyglot C++ blocks";
        return false;
    }
    // Reject #pragma GCC plugin — executes a native shared library at compile time
    naab::rx::regex plugin_pragma(R"(#\s*pragma\s+GCC\s+plugin)");
    if (naab::rx::regex_search(processed, plugin_pragma)) {
        reason = "#pragma GCC plugin is not permitted in polyglot C++ blocks";
        return false;
    }
    // V-RCE-013: Reject macro-based #include evasion.
    // Block #include with a macro identifier (not a string/angle literal).
    naab::rx::regex macro_include(R"(#\s*include\s+[A-Za-z_][A-Za-z_0-9]*)");
    if (naab::rx::regex_search(processed, macro_include)) {
        reason = "#include with macro expansion is not permitted in polyglot C++ blocks";
        return false;
    }
    // Block #define whose value contains a path-like include target (absolute or traversal)
    naab::rx::regex define_path(R"(#\s*define\s+\w+\s+[<"]/)");
    if (naab::rx::regex_search(processed, define_path)) {
        reason = "#define with absolute path value is not permitted in polyglot C++ blocks";
        return false;
    }
    naab::rx::regex define_traversal(R"(#\s*define\s+\w+\s+[<"][^>"]*\.\.)");
    if (naab::rx::regex_search(processed, define_traversal)) {
        reason = "#define with path traversal value is not permitted in polyglot C++ blocks";
        return false;
    }
    return true;
}

CppExecutorAdapter::CppExecutorAdapter()
    : block_counter_(0) {
    // C++ executor adapter initialized (silent)
}

bool CppExecutorAdapter::execute(const std::string& code) {
    // Default to INLINE_CODE for backwards compatibility
    return execute(code, CppExecutionMode::INLINE_CODE);
}

// One failure path for execute(): block-library callers (modules) test the
// bool and print, as they always have; the inline statement path sets
// throw_on_failure_ so a failed block stops the program instead.
bool CppExecutorAdapter::fail(const std::string& msg) {
    if (throw_on_failure_) {
        captured_output_.clear();  // execute() has printed it
        throw std::runtime_error(msg);
    }
    fmt::print(stderr, "[ERROR] {}\n", msg);
    return false;
}

bool CppExecutorAdapter::execute(const std::string& code, CppExecutionMode mode) {
    // V-RCE-005: pre-compilation source scanner — applied to all compilation modes
    std::string unsafe_reason;
    if (!isCppSourceSafe(code, unsafe_reason)) {
        throw std::runtime_error("[Security] C++ polyglot block rejected: " + unsafe_reason);
    }

    // For BLOCK_LIBRARY mode, compile to shared library
    if (mode == CppExecutionMode::BLOCK_LIBRARY) {
        // Generate unique block ID based on code hash (so each block gets its own cache)
        size_t code_hash = std::hash<std::string>{}(code);
        std::string block_id = "BLOCK_LIB_" + std::to_string(code_hash);
        current_block_id_ = block_id;

        // Compile to shared library (no wrapping)
        bool compiled = executor_.compileBlock(block_id, code);
        if (!compiled) {
            return fail("Failed to compile C++ block library");
        }

        // Block compiled successfully
        return true;
    }

    // INLINE_CODE mode: use wrapping logic below
    // Check if code has main() function - if so, compile and execute as program
    if (code.find("int main(") != std::string::npos ||
        code.find("int main (") != std::string::npos) {

        // Detected main() - compiling as executable (silent)

        // V-RCE-004: mkdtemp creates an exclusive, unpredictable temp directory.
        // Predictable /tmp names allow symlink pre-creation attacks; mkdtemp eliminates this.
        // Removed on every exit, including a timeout thrown mid-compile.
        ScopedTempDir compile_dir1(getSafeTempDir(), "naab_cpp_");
        if (!compile_dir1.valid()) {
            return fail("Failed to create secure temp directory");
        }
        std::filesystem::path temp_cpp = compile_dir1.path() / "src.cpp";
        std::filesystem::path temp_bin = compile_dir1.path() / "bin";

        // Write code to temp file
        std::ofstream ofs(temp_cpp);
        if (!ofs.is_open()) {
            return fail("Failed to create temp C++ source file");
        }
        ofs << code;
        ofs.close();

        // Compile as executable
        std::string compile_stdout, compile_stderr;
        // Bundle 24 PR 3: confined like the block (decisions 7, 14).
        auto compile_step_276 = compileStepFor(temp_bin.parent_path().string(), "cpp");
        int compile_exit = execute_subprocess_with_pipes(
            "g++",
            {temp_cpp.string(), "-o", temp_bin.string(), "-std=c++17"},
            compile_stdout,
            compile_stderr,
            &compile_step_276.env, &compile_step_276.containment
        );

        if (compile_exit != 0) {
            return fail(fmt::format("C++ compilation failed:\n{}{}", truncateCppErrors(compile_stderr), addCppCompileHints(compile_stderr)));
        }

        // Execute the binary
        std::string exec_stdout, exec_stderr;
        auto containment = SubprocessContainment::fromCurrentSandbox(temp_bin.string());
        containment.confine_read.push_back(temp_bin.string());  // Bundle 24 PR 3
        int exec_exit = execute_subprocess_with_pipes(
            temp_bin.string(),
            {},
            exec_stdout,
            exec_stderr,
            nullptr,
            &containment
        );

        // Store output in buffer
        captured_output_ = exec_stdout;
        if (!exec_stderr.empty()) {
            captured_output_ += "\n[C++ stderr]: " + exec_stderr;
        }

        if (exec_exit != 0) {
            return fail(fmt::format("C++ program failed with code {}", exec_exit));
        }
        return true;
    }

    // Otherwise, wrap in main() with headers and execute
    // Wrapping C++ code for execution (silent)

    // Phase 2.3: Ensure statements have semicolons
    std::string processed_code = code;

    // Split into lines and add semicolons if needed
    std::vector<std::string> lines;
    std::istringstream stream(processed_code);
    std::string line;
    while (std::getline(stream, line)) {
        // Trim whitespace
        size_t start = line.find_first_not_of(" \t\r");
        size_t end = line.find_last_not_of(" \t\r");
        if (start != std::string::npos && end != std::string::npos) {
            std::string trimmed = line.substr(start, end - start + 1);
            // Add semicolon if line doesn't have one and isn't empty
            if (!trimmed.empty() && trimmed.back() != ';' && trimmed.back() != '{' && trimmed.back() != '}') {
                lines.push_back("    " + trimmed + ";");
            } else {
                lines.push_back("    " + trimmed);
            }
        } else if (!line.empty()) {
            lines.push_back(line);
        }
    }

    std::string code_with_semicolons;
    for (const auto& l : lines) {
        code_with_semicolons += l + "\n";
    }

    // Wrap code in main() function with common headers
    std::string wrapped_code =
        "#include <iostream>\n"
        "#include <string>\n"
        "#include <vector>\n"
        "#include <map>\n"
        "#include <set>\n"
        "#include <algorithm>\n"
        "int main() {\n"
        + code_with_semicolons +
        "    return 0;\n"
        "}\n";

    // V-RCE-004: mkdtemp for exclusive, unpredictable temp directory (wrapped code path),
    // removed on every exit
    ScopedTempDir compile_dir2(getSafeTempDir(), "naab_cpp_");
    if (!compile_dir2.valid()) {
        return fail("Failed to create secure temp directory");
    }
    std::filesystem::path temp_cpp = compile_dir2.path() / "src.cpp";
    std::filesystem::path temp_bin = compile_dir2.path() / "bin";

    // Write wrapped code to temp file
    std::ofstream ofs(temp_cpp);
    if (!ofs.is_open()) {
        return fail("Failed to create temp C++ source file");
    }
    ofs << wrapped_code;
    ofs.close();

    // Compile as executable
    std::string compile_stdout, compile_stderr;
    // Bundle 24 PR 3: confined like the block (decisions 7, 14).
    auto compile_step_376 = compileStepFor(temp_bin.parent_path().string(), "cpp");
    int compile_exit = execute_subprocess_with_pipes(
        "g++",
        {temp_cpp.string(), "-o", temp_bin.string(), "-std=c++17"},
        compile_stdout,
        compile_stderr,
        &compile_step_376.env, &compile_step_376.containment
    );

    if (compile_exit != 0) {
        return fail(fmt::format("C++ compilation failed:\n{}{}", truncateCppErrors(compile_stderr), addCppCompileHints(compile_stderr)));
    }

    // Execute the binary
    std::string exec_stdout, exec_stderr;
    auto containment = SubprocessContainment::fromCurrentSandbox(temp_bin.string());
    containment.confine_read.push_back(temp_bin.string());  // Bundle 24 PR 3
    int exec_exit = execute_subprocess_with_pipes(
        temp_bin.string(),
        {},
        exec_stdout,
        exec_stderr,
        nullptr,
        &containment
    );

    // Print output immediately
    if (!exec_stdout.empty()) fmt::print(stderr, "{}", exec_stdout);
    if (!exec_stderr.empty()) fmt::print(stderr, "[C++ stderr]: {}", exec_stderr);

    // Store output in buffer
    captured_output_ = exec_stdout;
    if (!exec_stderr.empty()) {
        captured_output_ += "\n[C++ stderr]: " + exec_stderr;
    }

    if (exec_exit != 0) {
        return fail(fmt::format("C++ execution failed with code {}", exec_exit));
    }
    return true;
}

// Phase 2.3: Execute code and return the result value
interpreter::NaabVal CppExecutorAdapter::executeWithReturn(
    const std::string& code) {

    // V-RCE-005: pre-compilation source scanner
    std::string unsafe_reason_r;
    if (!isCppSourceSafe(code, unsafe_reason_r)) {
        throw std::runtime_error("[Security] C++ polyglot block rejected: " + unsafe_reason_r);
    }

    // For C++ with main(), compile and execute
    if (code.find("int main(") != std::string::npos ||
        code.find("int main (") != std::string::npos) {

        // Compiling C++ with return value capture (silent)

        // Phase 3.3.1: Check cache
        std::string cached_binary_main = cache_.getCachedBinary("cpp", code);
        std::filesystem::path temp_bin_main;
        // Declared here, not in the miss branch: the binary inside it runs below.
        std::optional<ScopedTempDir> compile_dir3;

        if (!cached_binary_main.empty()) {
            // Cache hit
            // Using cached binary (silent)
            temp_bin_main = cached_binary_main;
        } else {
            // Cache miss - compile
            // Compiling (cache miss) (silent)

            // V-RCE-004: mkdtemp for exclusive, unpredictable temp directory, removed on every exit
            compile_dir3.emplace(getSafeTempDir(), "naab_cpp_");
            if (!compile_dir3->valid()) {
                throw std::runtime_error("C++ block failed: Failed to create secure temp directory");
            }
            std::filesystem::path temp_cpp = compile_dir3->path() / "src.cpp";
            temp_bin_main = compile_dir3->path() / "bin";

            std::ofstream ofs(temp_cpp);
            if (!ofs.is_open()) {
                throw std::runtime_error("C++ block failed: Failed to create temp C++ file");
            }
            ofs << code;
            ofs.close();

            // Compile
            std::string compile_stdout, compile_stderr;
            // Bundle 24 PR 3: confined like the block (decisions 7, 14).
            auto compile_step_463 = compileStepFor(temp_bin_main.parent_path().string(), "cpp");
            int compile_exit = execute_subprocess_with_pipes(
                "g++",
                {temp_cpp.string(), "-o", temp_bin_main.string(), "-std=c++17"},
                compile_stdout, compile_stderr, &compile_step_463.env, &compile_step_463.containment
            );

            if (compile_exit != 0) {
                throw std::runtime_error(fmt::format("C++ compilation failed:\n{}{}", truncateCppErrors(compile_stderr), addCppCompileHints(compile_stderr)));
            }

            // The cache stores its own copy, so nothing outlives compile_dir3.
            cache_.storeBinary("cpp", code, temp_bin_main.string(), temp_cpp.string());
        }

        // Execute
        std::string exec_stdout, exec_stderr;
        auto containment = SubprocessContainment::fromCurrentSandbox(temp_bin_main.string());
        containment.confine_read.push_back(temp_bin_main.string());  // Bundle 24 PR 3
        int exec_exit = execute_subprocess_with_pipes(
            temp_bin_main.string(), {}, exec_stdout, exec_stderr, nullptr, &containment
        );

        if (exec_exit != 0) {
            std::string error_msg = "C++ code execution failed with exit code " + std::to_string(exec_exit);
            if (!exec_stderr.empty()) error_msg += "\n  stderr: " + exec_stderr;
            captured_output_ = exec_stdout;
            throw std::runtime_error(error_msg);
        }

        // Buffer only log output (strip last line = return value)
        if (!exec_stdout.empty()) {
            auto last_nl = exec_stdout.rfind('\n', exec_stdout.size() - 2);
            if (last_nl != std::string::npos) {
                captured_output_ += exec_stdout.substr(0, last_nl + 1);
            }
        }
        if (!exec_stderr.empty()) fmt::print(stderr, "[C++ stderr]: {}", exec_stderr);

        // Trim trailing whitespace/newlines (C++ often adds trailing newlines via endl)
        std::string result = exec_stdout;
        while (!result.empty() && (result.back() == '\n' || result.back() == '\r' || result.back() == ' ' || result.back() == '\t')) {
            result.pop_back();
        }

        // Try to parse as number
        if (!result.empty()) {
            try {
                size_t pos;
                int i = std::stoi(result, &pos);
                if (pos == result.size()) return interpreter::NaabVal::makeInt(i);
            } catch (...) {}

            try {
                size_t pos;
                double d = std::stod(result, &pos);
                if (pos == result.size()) return interpreter::NaabVal::makeDouble(d);
            } catch (...) {}
        }

        // Return as string
        return interpreter::NaabVal::makeString(result);
    }

    // For expression blocks (no main), check if it's a statement or expression
    std::string trimmed = code;
    size_t start = trimmed.find_first_not_of(" \t\n\r");
    size_t end = trimmed.find_last_not_of(" \t\n\r;");
    if (start != std::string::npos && end != std::string::npos) {
        trimmed = trimmed.substr(start, end - start + 1);
    }

    // Phase 2.3: For multi-line code, check if LAST line is an expression
    // Don't reject entire block just because earlier lines have assignments
    bool is_multiline = (trimmed.find('\n') != std::string::npos);
    std::string check_for_statement = trimmed;

    if (is_multiline) {
        // Extract last non-empty line for checking
        auto lines_vec = std::vector<std::string>{};
        std::istringstream ss(trimmed);
        std::string line;
        while (std::getline(ss, line)) {
            size_t s = line.find_first_not_of(" \t\r");
            if (s != std::string::npos) {
                lines_vec.push_back(line);
            }
        }
        if (!lines_vec.empty()) {
            check_for_statement = lines_vec.back();
        }
    }

    // Check if this is a statement (not an expression that returns a value)
    // Statements: std::cout, assignments, declarations, etc.
    bool is_statement = (check_for_statement.find("std::cout") != std::string::npos ||
                         check_for_statement.find("std::cerr") != std::string::npos ||
                         check_for_statement.find("printf") != std::string::npos ||
                         check_for_statement.find("=") != std::string::npos ||  // Assignment
                         check_for_statement.find("for") == 0 ||
                         check_for_statement.find("while") == 0 ||
                         check_for_statement.find("if") == 0);

    // If it's a statement, execute it without trying to capture return value
    if (is_statement && check_for_statement.find("return") != 0) {
        // Detected statement (not expression), executing without return (silent)
        // A failed statement block fails the program, like an expression
        // block (it used to be reported on stdout and then ignored).
        ScopedFlag throwing(throw_on_failure_);
        execute(code);
        // execute() has already printed the program's output, byte for byte.
        // Left in the capture buffer, the engine flushed it a SECOND time
        // (through the polyglot output parser, which also drops the trailing
        // newline): every line of a C++ statement block appeared twice.
        captured_output_.clear();
        return interpreter::NaabVal::makeNull();  // Return null/void
    }

    // Wrapping C++ expression for return value (silent)

    // Strip leading/trailing whitespace and "return" keyword if present
    std::string expr = code;
    // Trim whitespace
    start = expr.find_first_not_of(" \t\n\r");
    end = expr.find_last_not_of(" \t\n\r;");
    if (start != std::string::npos && end != std::string::npos) {
        expr = expr.substr(start, end - start + 1);
    }

    // Remove "return" keyword if present
    if (expr.substr(0, 6) == "return") {
        expr = expr.substr(6);
        // Trim whitespace after "return"
        start = expr.find_first_not_of(" \t\n\r");
        if (start != std::string::npos) {
            expr = expr.substr(start);
        }
    }

    // Remove trailing semicolon if present
    if (!expr.empty() && expr.back() == ';') {
        expr.pop_back();
    }

    // Phase 2.3: Multi-line code support
    // Check if expression contains newlines (multi-statement code)
    std::string wrapped_code;
    if (expr.find('\n') != std::string::npos) {
        // Multi-line code: wrap in main() and print last statement
        // Find the last non-empty line
        std::vector<std::string> lines;
        std::istringstream stream(expr);
        std::string line;
        while (std::getline(stream, line)) {
            lines.push_back(line);
        }

        // Extract #include and using directives to top-level
        std::vector<std::string> includes;
        std::vector<std::string> code_lines;

        for (const auto& line : lines) {
            std::string trimmed = line;
            size_t trim_start = trimmed.find_first_not_of(" \t\r");
            if (trim_start != std::string::npos) {
                trimmed = trimmed.substr(trim_start);
            }

            // Check if line is #include or using directive
            if (trimmed.find("#include") == 0 || trimmed.find("using namespace") == 0) {
                includes.push_back(line);
            } else {
                code_lines.push_back(line);
            }
        }

        // Start with default includes + extracted includes
        wrapped_code =
            "#include <iostream>\n"
            "#include <string>\n"
            "#include <vector>\n"
            "#include <map>\n";

        // Add user's extracted includes
        for (const auto& inc : includes) {
            wrapped_code += inc + "\n";
        }

        wrapped_code += "int main() {\n";

        // Find last non-empty code line
        int last_code_idx = -1;
        for (int i = static_cast<int>(code_lines.size()) - 1; i >= 0; i--) {
            size_t idx = static_cast<size_t>(i);
            std::string trimmed = code_lines[idx];
            size_t s = trimmed.find_first_not_of(" \t\r");
            if (s != std::string::npos) {
                last_code_idx = i;
                break;
            }
        }

        // Add all code lines
        for (size_t i = 0; i < code_lines.size(); i++) {
            if (static_cast<int>(i) == last_code_idx) {
                // Check if last line is a statement (has semicolon) or expression
                std::string trimmed_last = code_lines[i];
                size_t trim_start = trimmed_last.find_first_not_of(" \t\r");
                if (trim_start != std::string::npos) {
                    trimmed_last = trimmed_last.substr(trim_start);
                }

                // If last line has semicolon or starts with statement keyword, treat as statement
                bool is_statement = (trimmed_last.find(';') != std::string::npos) ||
                                   (trimmed_last.find("std::cout") == 0) ||
                                   (trimmed_last.find("std::cerr") == 0) ||
                                   (trimmed_last.find("printf") == 0) ||
                                   (trimmed_last.find("return") == 0) ||
                                   (trimmed_last.find("if") == 0) ||
                                   (trimmed_last.find("for") == 0) ||
                                   (trimmed_last.find("while") == 0);

                if (is_statement) {
                    // Last line is a statement - add it with semicolon if needed
                    std::string stmt_line = code_lines[i];
                    size_t stmt_end = stmt_line.find_last_not_of(" \t\r");
                    if (stmt_end != std::string::npos && stmt_line[stmt_end] != ';' &&
                        stmt_line[stmt_end] != '{' && stmt_line[stmt_end] != '}') {
                        stmt_line += ";";
                    }
                    wrapped_code += "    " + stmt_line + "\n";
                } else {
                    // Last line is an expression - print it
                    wrapped_code += "    std::cout << (" + code_lines[i] + ");\n";
                }
            } else {
                wrapped_code += "    " + code_lines[i] + "\n";
            }
        }

        wrapped_code +=
            "    return 0;\n"
            "}\n";
    } else {
        // Single-line expression: wrap and print
        wrapped_code =
            "#include <iostream>\n"
            "#include <string>\n"
            "#include <vector>\n"
            "#include <map>\n"
            "int main() {\n"
            "    auto result = (" + expr + ");\n"
            "    std::cout << result;\n"
            "    return 0;\n"
            "}\n";
    }

    // Phase 3.3.1: Check cache before compiling
    std::string cached_binary = cache_.getCachedBinary("cpp", wrapped_code);
    std::filesystem::path temp_bin;
    // Declared here, not in the miss branch: the binary inside it runs below.
    std::optional<ScopedTempDir> compile_dir4;

    if (!cached_binary.empty()) {
        // Cache hit - use cached binary
        // Using cached binary (silent)
        temp_bin = cached_binary;
    } else {
        // Cache miss - compile and cache
        // Compiling C++ code (cache miss) (silent)

        // V-RCE-004: mkdtemp for exclusive, unpredictable temp directory (expression path),
        // removed on every exit
        compile_dir4.emplace(getSafeTempDir(), "naab_cpp_");
        if (!compile_dir4->valid()) {
            throw std::runtime_error("C++ block failed: Failed to create secure temp directory");
        }
        std::filesystem::path temp_cpp = compile_dir4->path() / "src.cpp";
        temp_bin = compile_dir4->path() / "bin";

        std::ofstream ofs(temp_cpp);
        if (!ofs.is_open()) {
            throw std::runtime_error("C++ block failed: Failed to create temp C++ file");
        }
        ofs << wrapped_code;
        ofs.close();

        // Compile
        std::string compile_stdout, compile_stderr;
        // Bundle 24 PR 3: confined like the block (decisions 7, 14).
        auto compile_step_749 = compileStepFor(temp_bin.parent_path().string(), "cpp");
        int compile_exit = execute_subprocess_with_pipes(
            "g++",
            {temp_cpp.string(), "-o", temp_bin.string(), "-std=c++17"},
            compile_stdout, compile_stderr, &compile_step_749.env, &compile_step_749.containment
        );

        if (compile_exit != 0) {
            throw std::runtime_error(fmt::format("C++ compilation failed:\n{}{}", truncateCppErrors(compile_stderr), addCppCompileHints(compile_stderr)));
        }

        // The cache stores its own copy, so nothing outlives compile_dir4.
        cache_.storeBinary("cpp", wrapped_code, temp_bin.string(), temp_cpp.string());
    }

    // Execute
    std::string exec_stdout, exec_stderr;
    auto containment = SubprocessContainment::fromCurrentSandbox(temp_bin.string());
    containment.confine_read.push_back(temp_bin.string());  // Bundle 24 PR 3
    int exec_exit = execute_subprocess_with_pipes(
        temp_bin.string(), {}, exec_stdout, exec_stderr, nullptr, &containment
    );

    if (exec_exit != 0) {
        std::string error_msg = "C++ code execution failed with exit code " + std::to_string(exec_exit);
        if (!exec_stderr.empty()) error_msg += "\n  stderr: " + exec_stderr;
        throw std::runtime_error(error_msg);
    }

    // Trim trailing whitespace/newlines (C++ often adds trailing newlines via endl)
    std::string result = exec_stdout;
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r' || result.back() == ' ' || result.back() == '\t')) {
        result.pop_back();
    }

    // Try to parse as number
    if (!result.empty()) {
        try {
            size_t pos;
            int i = std::stoi(result, &pos);
            if (pos == result.size()) return interpreter::NaabVal::makeInt(i);
        } catch (...) {}

        try {
            size_t pos;
            double d = std::stod(result, &pos);
            if (pos == result.size()) return interpreter::NaabVal::makeDouble(d);
        } catch (...) {}
    }

    // Return as string
    return interpreter::NaabVal::makeString(result);
}

interpreter::NaabVal CppExecutorAdapter::callFunction(
    const std::string& function_name,
    const std::vector<interpreter::NaabVal>& args) {

    if (current_block_id_.empty()) {
        throw std::runtime_error("No C++ block loaded. Call execute() first.");
    }

    // Calling function (silent)

    // Call function in the current block
    return executor_.callFunction(current_block_id_, function_name, args);
}

bool CppExecutorAdapter::isInitialized() const {
    // C++ executor is always initialized (no runtime needed)
    return true;
}

std::string CppExecutorAdapter::getCapturedOutput() {
    // Return captured output from inline main() execution
    std::string output = captured_output_;
    captured_output_.clear();  // Clear after retrieval
    return output;
}

std::string CppExecutorAdapter::getRuntimeVersion() const {
    return probeRuntimeVersion("g++", {"--version"});
}

} // namespace runtime
} // namespace naab
