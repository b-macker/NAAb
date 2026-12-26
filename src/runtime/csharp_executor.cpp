#include "naab/interpreter.h"  // Phase 2.3: MUST be first for Value definition
#include "naab/csharp_executor.h"
#include "naab/governance.h"  // GovernanceHardError (decision 25)
#include "naab/subprocess_helpers.h"
#include "naab/scoped_temp_dir.h"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <fmt/core.h>
#include <unistd.h>

namespace naab {
namespace runtime {

// Initialize static temp file counter for thread-safe unique file names
std::atomic<int> CSharpExecutor::temp_file_counter_(0);

namespace {
// Mono starts a thread before the program's first line. Where the sandbox gives
// a block RLIMIT_NPROC 0, and the limit binds (every user but root), it can only
// crash -- and its crash handler then killed every process the user owned (A350,
// buildChildEnvironment() has the other half). So it is not started there.
void refuseWhereMonoCannotStart() {
    if (SubprocessContainment::fromCurrentSandbox("mono").block_fork && ::geteuid() != 0) {
        throw std::runtime_error(
            "Security: csharp execution denied by sandbox\n\n"
            "  C# runs on Mono, which starts threads, and this sandbox level does not\n"
            "  let a block start any.\n\n"
            "  The project owner can adjust the sandbox level in the project configuration.\n");
    }
}
}  // namespace

CSharpExecutor::CSharpExecutor() {
    // CSharpExecutor initialized (silent)
}

bool CSharpExecutor::execute(const std::string& code) {
    refuseWhereMonoCannotStart();
    // V-RCE-010: mkdtemp for exclusive, unpredictable temp directory, removed on every exit
    ScopedTempDir compile_dir(std::filesystem::temp_directory_path(), "naab_cs_");
    if (!compile_dir.valid()) {
        fmt::print(stderr, "[ERROR] Failed to create secure temp directory\n");
        return false;
    }
    std::filesystem::path temp_cs = compile_dir.path() / "src.cs";
    std::filesystem::path temp_exe = compile_dir.path() / "bin.exe";

    try {
        // Write code to temp file
        std::ofstream ofs(temp_cs);
        if (!ofs.is_open()) {
            fmt::print(stderr, "[ERROR] Failed to create temp C# file\n");
            return false;
        }
        ofs << code;
        ofs.close();

        // Compile with mcs
        std::string compile_stdout, compile_stderr;
        std::vector<std::string> compile_args = {
            temp_cs.string(),
            "-out:" + temp_exe.string()
        };

        // Bundle 24 PR 3: confined like the block (decisions 7, 14).
        auto compile_step_49 = compileStepFor(temp_exe.parent_path().string(), "csharp");
        int compile_exit = execute_subprocess_with_pipes(
            "mcs", compile_args, compile_stdout, compile_stderr, &compile_step_49.env, &compile_step_49.containment
        );

        if (compile_exit != 0) {
            fmt::print(stderr, "[ERROR] C# compilation failed (exit code {})\n", compile_exit);
            stderr_buffer_.append(compile_stderr);
            return false;
        }

        // Execute with mono
        std::string exec_stdout, exec_stderr;
        std::vector<std::string> exec_args = {temp_exe.string()};

        auto containment = SubprocessContainment::fromCurrentSandbox("mono");
        containment.confine_read.push_back(temp_exe.string());  // Bundle 24 PR 3
        int exec_exit = execute_subprocess_with_pipes(
            "mono", exec_args, exec_stdout, exec_stderr, nullptr, &containment
        );

        // Capture output
        stdout_buffer_.append(exec_stdout);
        if (!exec_stderr.empty()) {
            stderr_buffer_.append(exec_stderr);
        }

        if (exec_exit == 0) {
            // C# program executed (silent)
        } else {
            fmt::print(stderr, "[ERROR] C# program failed (exit code {})\n", exec_exit);
        }

        return (exec_exit == 0);

    } catch (const governance::GovernanceHardError&) {
        throw;  // decision 25: a HARD confinement refusal is not a failed block
    } catch (const std::exception& e) {
        fmt::print(stderr, "[ERROR] C# execution failed: {}\n", e.what());
        return false;
    }
}

// Phase 2.3: Execute and return stdout as value
interpreter::NaabVal CSharpExecutor::executeWithReturn(
    const std::string& code) {
    refuseWhereMonoCannotStart();

    // V-RCE-010: mkdtemp for exclusive, unpredictable temp directory, removed on every exit
    ScopedTempDir compile_dir(std::filesystem::temp_directory_path(), "naab_cs_");
    if (!compile_dir.valid()) {
        throw std::runtime_error("C# block failed: could not create a secure temp directory");
    }
    std::filesystem::path temp_cs = compile_dir.path() / "src.cs";
    std::filesystem::path temp_exe = compile_dir.path() / "bin.exe";

    try {
        // Phase 2.3: Multi-line support - wrap code if needed
        std::string csharp_code = code;

        // If no class definition, wrap in Main method
        if (code.find("class ") == std::string::npos &&
            code.find("static void Main") == std::string::npos) {

            // Check if multi-line
            if (code.find('\n') != std::string::npos) {
                // Multi-line: wrap in Main() and print last expression
                std::vector<std::string> lines;
                std::istringstream stream(code);
                std::string line;
                while (std::getline(stream, line)) {
                    lines.push_back(line);
                }

                // Find last non-empty line
                int last_line_idx = -1;
                for (int i = lines.size() - 1; i >= 0; i--) {
                    std::string trimmed = lines[i];
                    size_t s = trimmed.find_first_not_of(" \t\r");
                    if (s != std::string::npos) {
                        last_line_idx = i;
                        break;
                    }
                }

                csharp_code = "using System;\nclass Program {\n    static void Main() {\n";
                for (size_t i = 0; i < lines.size(); i++) {
                    if (static_cast<int>(i) == last_line_idx) {
                        // Last line: print it
                        std::string trimmed = lines[i];
                        size_t s = trimmed.find_first_not_of(" \t\r");
                        if (s != std::string::npos) {
                            trimmed = trimmed.substr(s);
                            // Remove trailing semicolon if present
                            if (!trimmed.empty() && trimmed.back() == ';') {
                                trimmed.pop_back();
                            }
                            csharp_code += "        Console.WriteLine(" + trimmed + ");\n";
                        }
                    } else {
                        csharp_code += "        " + lines[i] + "\n";
                    }
                }
                csharp_code += "    }\n}\n";
            } else {
                // Single-line expression
                std::string expr = code;
                size_t s = expr.find_first_not_of(" \t\r");
                if (s != std::string::npos) {
                    expr = expr.substr(s);
                }
                // Remove trailing semicolon
                if (!expr.empty() && expr.back() == ';') {
                    expr.pop_back();
                }
                csharp_code = "using System;\nclass Program {\n    static void Main() {\n        Console.WriteLine(" + expr + ");\n    }\n}\n";
            }
        }

        std::ofstream ofs(temp_cs);
        if (!ofs.is_open()) {
            throw std::runtime_error("C# block failed: could not write the temp source file");
        }
        ofs << csharp_code;
        ofs.close();

        // Compile
        std::string compile_stdout, compile_stderr;
        // Bundle 24 PR 3: confined like the block (decisions 7, 14).
        auto compile_step_172 = compileStepFor(temp_exe.parent_path().string(), "csharp");
        int compile_exit = execute_subprocess_with_pipes(
            "mcs", {temp_cs.string(), "-out:" + temp_exe.string()},
            compile_stdout, compile_stderr, &compile_step_172.env, &compile_step_172.containment
        );

        if (compile_exit == 127) {
            throw std::runtime_error("C# block failed: 'mcs' could not be run\n\n"
                                     "  Help:\n  - Install mcs (Mono) and make sure it is on PATH\n");
        }
        if (compile_exit != 0) {
            std::string error_msg = compile_stderr;
            throw std::runtime_error(
                "C# compilation failed:\n" + error_msg +
                "\n  Code preview:\n    " + csharp_code.substr(0, std::min(csharp_code.size(), size_t(200))));
        }

        // Execute
        std::string exec_stdout, exec_stderr;
        auto containment = SubprocessContainment::fromCurrentSandbox("mono");
        containment.confine_read.push_back(temp_exe.string());  // Bundle 24 PR 3
        int exec_exit = execute_subprocess_with_pipes(
            "mono", {temp_exe.string()},
            exec_stdout, exec_stderr, nullptr, &containment
        );

        // Buffer output for interpreter to handle (avoid double-printing)
        if (!exec_stdout.empty()) stdout_buffer_.append(exec_stdout);

        // The program's own failure fails the block (this was never checked).
        // Its stderr is in the message.
        if (exec_exit == 127) {
            throw std::runtime_error("C# block failed: 'mono' could not be run\n\n"
                                     "  Help:\n  - Install mono and make sure it is on PATH\n");
        }
        if (exec_exit != 0) {
            throw std::runtime_error("C# program failed (exit code " + std::to_string(exec_exit) +
                                     "):\n" + exec_stderr);
        }
        if (!exec_stderr.empty()) stderr_buffer_.append(exec_stderr);

        // Trim trailing whitespace/newlines
        std::string result = exec_stdout;
        while (!result.empty() && (result.back() == '\n' || result.back() == '\r' || result.back() == ' ' || result.back() == '\t')) {
            result.pop_back();
        }

        // Empty result → null
        if (result.empty()) {
            return interpreter::NaabVal::makeNull();
        }

        // Polyglot output is always a string — no implicit type coercion
        return interpreter::NaabVal::makeString(result);

    } catch (const std::exception&) {
        // Rethrow: this used to return null for EVERY exception -- the
        // compiler's own error, a timeout, and GovernanceHardError (which no
        // catch site may swallow). A failed block now fails the program.
        throw;
    }
}

interpreter::NaabVal CSharpExecutor::callFunction(
    const std::string& function_name,
    const std::vector<interpreter::NaabVal>& args) {

    if (function_name == "exec" && !args.empty() && args[0].isString()) {
        bool success = execute(args[0].asString());
        return interpreter::NaabVal::makeBool(success);
    }

    throw std::runtime_error("CSharpExecutor only supports 'exec(code_string)'");
}

std::string CSharpExecutor::getCapturedOutput() {
    std::string output = stdout_buffer_.getAndClear();
    std::string errors = stderr_buffer_.getAndClear();
    if (!errors.empty()) {
        output += "\n[C# stderr]: " + errors;
    }
    return output;
}

std::string CSharpExecutor::getRuntimeVersion() const {
    return probeRuntimeVersion("mcs", {"--version"});
}

} // namespace runtime
} // namespace naab
