#include "naab/interpreter.h"
#include "naab/governance.h"  // GovernanceHardError (decision 25)
#include "naab/nim_executor.h"
#include "naab/subprocess_helpers.h"
#include "naab/scoped_temp_dir.h"
#include "naab/sandbox.h"
#include "naab/audit_logger.h"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <regex>
#include "naab/rx.h"
#include <fmt/core.h>
#include <unistd.h>

namespace naab {
namespace runtime {

std::atomic<int> NimExecutor::temp_file_counter_(0);

// V-RCE-011: Nim compile-time escape scanner.
// Nim's staticExec/gorge/gorgeEx run shell commands at compile time;
// slurp/staticRead read files at compile time.
static bool isNimSourceSafe(const std::string& code, std::string& reason) {
    // V-RCE-012: Match without requiring parentheses — Nim allows
    // parenthesis-less invocation (command syntax): slurp "/etc/passwd"
    naab::rx::regex compile_exec(R"(\b(?:staticExec|gorge|gorgeEx)\b)");
    if (naab::rx::regex_search(code, compile_exec)) {
        reason = "staticExec/gorge/gorgeEx not permitted in polyglot Nim blocks (compile-time shell execution)";
        return false;
    }
    naab::rx::regex compile_read(R"(\b(?:slurp|staticRead)\b)");
    if (naab::rx::regex_search(code, compile_read)) {
        reason = "slurp/staticRead not permitted in polyglot Nim blocks (compile-time file read)";
        return false;
    }
    return true;
}

NimExecutor::NimExecutor() {}

// The last line is the block's value: printed when it can be, run as it is
// when it cannot. Nim decides that at compile time with compiles(), so a call
// that returns nothing -- writeFile(...) -- runs instead of failing to compile
// as `echo writeFile(...)` (D12). The line sits on its own in a template, so
// a trailing comment cannot swallow the parenthesis, and it is evaluated once:
// only one branch of the `when` is compiled.
static std::string printOrRunLastLine(const std::string& indent, const std::string& line) {
    return indent + "template naabLastLine(): untyped =\n" +
           indent + "  " + line + "\n" +
           indent + "when compiles(echo(naabLastLine())): echo(naabLastLine())\n" +
           indent + "else: naabLastLine()\n";
}

// The compiler's arguments, one copy for both compile sites. The cache
// directory is the block's own (A356): without --nimcache every block of a
// user, all named src.nim, compiled into ~/.cache/nim/src_d, and two compiled
// at the same moment linked each other's program.
static std::vector<std::string> nimCompileArgs(const std::filesystem::path& dir,
                                               const std::filesystem::path& source,
                                               const std::filesystem::path& binary) {
    return {"c", "--hints:off", "--nimcache:" + (dir / "nimcache").string(),
            "-o:" + binary.string(), source.string()};
}

std::string NimExecutor::wrapNimCode(const std::string& code, bool for_return) {
    std::vector<std::string> lines;
    std::istringstream stream(code);
    std::string line;
    while (std::getline(stream, line)) {
        lines.push_back(line);
    }

    if (!for_return) {
        // For execute(): return code as-is (Nim doesn't need wrapper for side effects)
        return code;
    }

    // For executeWithReturn(): need to ensure last expression is echoed

    // Check if code already has echo statements
    bool already_echoes = (code.find("echo ") != std::string::npos ||
                          code.find("echo(") != std::string::npos);

    // Find last non-empty line
    int last_line_idx = -1;
    for (int i = static_cast<int>(lines.size()) - 1; i >= 0; i--) {
        std::string trimmed = lines[i];
        size_t s = trimmed.find_first_not_of(" \t\r");
        if (s != std::string::npos) {
            last_line_idx = i;
            break;
        }
    }

    if (lines.size() <= 1) {
        // Single-line expression
        std::string expr = code;
        size_t s = expr.find_first_not_of(" \t\r");
        if (s != std::string::npos) {
            expr = expr.substr(s);
        }

        if (already_echoes) {
            return expr;
        }
        return printOrRunLastLine("", expr);
    }

    // Multi-line: wrap last expression with echo if needed
    if (last_line_idx >= 0 && !already_echoes) {
        std::string wrapped;
        for (size_t i = 0; i < lines.size(); i++) {
            if (static_cast<int>(i) == last_line_idx) {
                std::string trimmed = lines[i];
                size_t s = trimmed.find_first_not_of(" \t\r");
                if (s != std::string::npos) {
                    trimmed = trimmed.substr(s);
                    // Check if it's a statement (not an expression)
                    if (trimmed.find("var ") == 0 || trimmed.find("let ") == 0 ||
                        trimmed.find("const ") == 0 || trimmed.find("proc ") == 0 ||
                        trimmed.find("func ") == 0 || trimmed.find("if ") == 0 ||
                        trimmed.find("for ") == 0 || trimmed.find("while ") == 0 ||
                        trimmed.find("import ") == 0 || trimmed.find("echo ") == 0) {
                        // It's a statement, don't wrap
                        wrapped += lines[i] + "\n";
                    } else {
                        // Its value is printed, or it runs if it has none
                        wrapped += printOrRunLastLine(lines[i].substr(0, s), trimmed);
                    }
                } else {
                    wrapped += lines[i] + "\n";
                }
            } else {
                wrapped += lines[i] + "\n";
            }
        }
        return wrapped;
    }

    return code;
}

bool NimExecutor::execute(const std::string& code) {
    // Check sandbox permissions
    auto* sandbox = naab::security::ScopedSandbox::getCurrent();
    if (sandbox && !sandbox->getConfig().hasCapability(naab::security::Capability::BLOCK_CALL)) {
        fmt::print(stderr, "[ERROR] Sandbox violation: Nim execution denied\n");
        sandbox->logViolation("execute_nim", code, "BLOCK_CALL capability required");
        throw std::runtime_error("Nim execution denied by sandbox");
    }

    // V-RCE-011: Source safety check
    std::string unsafe_reason;
    if (!isNimSourceSafe(code, unsafe_reason)) {
        fmt::print(stderr, "[ERROR] Nim source rejected: {}\n", unsafe_reason);
        return false;
    }

    // V-RCE-010: mkdtemp for secure temp directory, removed on every exit
    ScopedTempDir compile_dir(std::filesystem::temp_directory_path(), "naab_nim_");
    if (!compile_dir.valid()) {
        fmt::print(stderr, "[ERROR] Failed to create secure temp directory\n");
        return false;
    }
    std::filesystem::path temp_nim = compile_dir.path() / "src.nim";
    std::filesystem::path temp_bin = compile_dir.path() / "bin";

    try {
        std::string nim_code = wrapNimCode(code, false);

        std::ofstream ofs(temp_nim);
        if (!ofs.is_open()) {
            fmt::print(stderr, "[ERROR] Failed to create temp Nim file\n");
            return false;
        }
        ofs << nim_code;
        ofs.close();

        // Compile with nim c
        std::string compile_stdout, compile_stderr;
        const std::vector<std::string> compile_args =
            nimCompileArgs(compile_dir.path(), temp_nim, temp_bin);

        // Bundle 24 PR 3: confined like the block (decisions 7, 14).
        auto compile_step_175 = compileStepFor(temp_bin.parent_path().string(), "nim");
        int compile_exit = execute_subprocess_with_pipes(
            "nim", compile_args, compile_stdout, compile_stderr, &compile_step_175.env, &compile_step_175.containment
        );

        if (compile_exit != 0) {
            fmt::print(stderr, "[ERROR] Nim compilation failed (exit code {})\n", compile_exit);
            stderr_buffer_.append(compile_stderr);
            return false;
        }

        // Execute binary
        std::string exec_stdout, exec_stderr;
        std::vector<std::string> exec_args = {};

        auto containment = SubprocessContainment::fromCurrentSandbox(temp_bin.string());
        containment.confine_read.push_back(temp_bin.string());  // Bundle 24 PR 3
        int exec_exit = execute_subprocess_with_pipes(
            temp_bin.string(), exec_args, exec_stdout, exec_stderr, nullptr, &containment
        );

        stdout_buffer_.append(exec_stdout);
        if (!exec_stderr.empty()) {
            stderr_buffer_.append(exec_stderr);
        }

        if (exec_exit != 0) {
            fmt::print(stderr, "[ERROR] Nim program failed (exit code {})\n", exec_exit);
        }

        return (exec_exit == 0);

    } catch (const governance::GovernanceHardError&) {
        throw;  // decision 25: a HARD confinement refusal is not a failed block
    } catch (const std::exception& e) {
        fmt::print(stderr, "[ERROR] Nim execution failed: {}\n", e.what());
        return false;
    }
}

interpreter::NaabVal NimExecutor::executeWithReturn(
    const std::string& code) {

    // Check sandbox permissions
    auto* sandbox = naab::security::ScopedSandbox::getCurrent();
    if (sandbox && !sandbox->getConfig().hasCapability(naab::security::Capability::BLOCK_CALL)) {
        fmt::print(stderr, "[ERROR] Sandbox violation: Nim execution denied\n");
        sandbox->logViolation("execute_nim_return", code, "BLOCK_CALL capability required");
        throw std::runtime_error("Nim execution denied by sandbox");
    }

    // V-RCE-011: Source safety check
    std::string unsafe_reason2;
    if (!isNimSourceSafe(code, unsafe_reason2)) {
        return interpreter::NaabVal::makeString("Error: " + unsafe_reason2);
    }

    // V-RCE-010: mkdtemp for secure temp directory, removed on every exit
    ScopedTempDir compile_dir(std::filesystem::temp_directory_path(), "naab_nim_");
    if (!compile_dir.valid()) {
        return interpreter::NaabVal::makeString("Error: Failed to create secure temp directory");
    }
    std::filesystem::path temp_nim = compile_dir.path() / "src.nim";
    std::filesystem::path temp_bin = compile_dir.path() / "bin";

    try {
        std::string nim_code = wrapNimCode(code, true);

        std::ofstream ofs(temp_nim);
        if (!ofs.is_open()) {
            return interpreter::NaabVal::makeNull();
        }
        ofs << nim_code;
        ofs.close();

        // Compile
        std::string compile_stdout, compile_stderr;
        // Bundle 24 PR 3: confined like the block (decisions 7, 14).
        auto compile_step_248 = compileStepFor(temp_bin.parent_path().string(), "nim");
        int compile_exit = execute_subprocess_with_pipes(
            "nim", nimCompileArgs(compile_dir.path(), temp_nim, temp_bin),
            compile_stdout, compile_stderr, &compile_step_248.env, &compile_step_248.containment
        );

        if (compile_exit != 0) {
            std::string error_msg = compile_stderr;

            // Add helpful hints for common Nim compilation errors
            if (error_msg.find("undeclared identifier") != std::string::npos ||
                (error_msg.find("'") != std::string::npos && error_msg.find("' is undeclared") != std::string::npos)) {
                fmt::print(stderr, "\n  Hint: Nim variable or identifier not defined.\n"
                           "  - Check spelling and imports\n"
                           "  - Nim is case-sensitive\n"
                           "  - Use 'var' for mutable variables, 'let' for immutable, 'const' for compile-time\n"
                           "  - Ensure the module is imported if using stdlib functions\n\n");
            } else if (error_msg.find("type mismatch") != std::string::npos) {
                fmt::print(stderr, "\n  Hint: Nim type error.\n"
                           "  - Nim has strict static typing\n"
                           "  - Use explicit type conversions: int(), float(), $\n"
                           "  - Example: let x: int = 5\n"
                           "  - Use $ operator to convert to string: echo $myInt\n\n");
            } else if (error_msg.find("could not import") != std::string::npos ||
                       error_msg.find("cannot open") != std::string::npos) {
                fmt::print(stderr, "\n  Hint: Nim module not found.\n"
                           "  - Standard library modules: strutils, sequtils, os, math, etc.\n"
                           "  - Install packages: nimble install <package>\n"
                           "  - Check module name spelling (case-sensitive)\n"
                           "  - List stdlib modules: https://nim-lang.org/docs/lib.html\n\n");
            } else if (error_msg.find("expression expected") != std::string::npos ||
                       error_msg.find("invalid indentation") != std::string::npos) {
                fmt::print(stderr, "\n  Hint: Nim syntax error.\n"
                           "  - Nim uses significant indentation (like Python)\n"
                           "  - Use 2 or 4 spaces consistently (not tabs)\n"
                           "  - Blocks must be indented under proc/if/for/etc\n"
                           "  - Check for missing colons after proc/if statements\n\n");
            } else if (error_msg.find("undeclared field") != std::string::npos) {
                fmt::print(stderr, "\n  Hint: Nim object field not found.\n"
                           "  - Check field name spelling\n"
                           "  - Fields are case-sensitive\n"
                           "  - Use object.field syntax\n\n");
            }

            throw std::runtime_error(
                "Nim compilation failed:\n" + error_msg +
                "\n  Code preview:\n    " + nim_code.substr(0, std::min(nim_code.size(), size_t(200))));
        }

        // Execute
        std::string exec_stdout, exec_stderr;
        auto containment = SubprocessContainment::fromCurrentSandbox(temp_bin.string());
        containment.confine_read.push_back(temp_bin.string());  // Bundle 24 PR 3
        int exec_exit = execute_subprocess_with_pipes(
            temp_bin.string(), {},
            exec_stdout, exec_stderr, nullptr, &containment
        );

        // A348(a): a program that failed has no value. Its exit status was ignored,
        // so a panic gave null, or the last line it had printed as the value.
        if (exec_exit != 0) {
            stdout_buffer_.append(exec_stdout);
            throwBlockFailure("nim", exec_exit, exec_stderr);
        }

        // Buffer only log output (strip last line = return value)
        if (!exec_stdout.empty()) {
            auto last_nl = exec_stdout.rfind('\n', exec_stdout.size() - 2);
            if (last_nl != std::string::npos) {
                stdout_buffer_.append(exec_stdout.substr(0, last_nl + 1));
            }
        }
        if (!exec_stderr.empty()) stderr_buffer_.append(exec_stderr);

        // Trim trailing whitespace/newlines
        std::string result = exec_stdout;
        while (!result.empty() && (result.back() == '\n' || result.back() == '\r' ||
                                    result.back() == ' ' || result.back() == '\t')) {
            result.pop_back();
        }

        // Empty result → null
        if (result.empty()) {
            return interpreter::NaabVal::makeNull();
        }

        // Polyglot output is always a string — no implicit type coercion
        return interpreter::NaabVal::makeString(result);

    } catch (const std::exception&) {
        throw;  // compile_dir's destructor removes the directory during unwinding
    }
}

interpreter::NaabVal NimExecutor::callFunction(
    const std::string& function_name,
    const std::vector<interpreter::NaabVal>& args) {

    if (function_name == "exec" && !args.empty()) {
        if (args[0].isString()) {
            bool success = execute(args[0].asString());
            return interpreter::NaabVal::makeBool(success);
        }
    }

    throw std::runtime_error("NimExecutor only supports 'exec(code_string)'");
}

std::string NimExecutor::getCapturedOutput() {
    std::string output = stdout_buffer_.getAndClear();
    std::string errors = stderr_buffer_.getAndClear();
    if (!errors.empty()) {
        output += "\n[Nim stderr]: " + errors;
    }
    return output;
}

std::string NimExecutor::getRuntimeVersion() const {
    return probeRuntimeVersion("nim", {"--version"});
}

} // namespace runtime
} // namespace naab
