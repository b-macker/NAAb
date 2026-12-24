#include "naab/generic_subprocess_executor.h"
#include "naab/interpreter.h" // For Value definition
#include "naab/subprocess_helpers.h" // For execute_subprocess_with_pipes
#include "naab/language_descriptors.h" // withPrelude(): php opener
#include "naab/governance.h"
#include "naab/paths.h"
#include <map>
#include "naab/scoped_temp_dir.h"   // For ScopedTempDir
#include "naab/sandbox.h" // For security sandbox
#include "naab/resource_limits.h" // Enterprise security: Resource limits
#include "naab/audit_logger.h" // For security audit logging
#include <climits>      // For INT_MIN, INT_MAX
#include <cstdio>       // For popen, pclose
#include <array>        // For std::array
#include <stdexcept>    // For std::runtime_error
#include <fmt/core.h>   // For fmt::print
#include <fstream>      // For temporary file I/O
#include <sstream>
#include <random>
#include <unordered_map>
#include <vector>
#include <nlohmann/json.hpp>
#include <string_view>  // For string_view
#include <filesystem>   // For std::filesystem::path and temp_directory_path

namespace {
// Bundle 24 PR 3: what a confined child of this executor needs beyond the
// policy: its script lives in the block's private directory, so it reads it
// there. (A child that cannot create files in its TMPDIR is given a private
// one by execute_subprocess_with_pipes() itself, for every executor.)
void confineBlockChild(naab::runtime::SubprocessContainment& c,
                       std::map<std::string, std::string>& env,
                       const std::string& block_dir) {
    (void)env;
    if (block_dir.empty() || !naab::runtime::childConfinementApplies()) return;
    c.confine_read.push_back(block_dir);
}
}  // namespace

namespace naab {
namespace runtime {

namespace {

// A221: is a TypeScript block's last line (comment, whitespace and a trailing
// `;` already stripped) a statement rather than an expression? The wrapper
// evaluates the last line as `(expr)`, so a block ending in `for (...) {...}`,
// a declaration or a closing `}` failed to compile. Such a block has the value
// null, as a JavaScript block ending in a statement does (A125). Lexical, by
// the statement's first word: TypeScript's own statement keywords, the
// declaration forms, and a lone `}` (which closes a block -- an expression
// spanning lines ends in `})` or `)`, not a bare brace).
bool tsLastLineIsStatement(const std::string& line) {
    if (line == "}") return true;
    static const char* const kStatementWords[] = {
        "for", "while", "do", "if", "else", "switch", "try", "catch", "finally",
        "function", "class", "abstract", "let", "const", "var", "return", "throw",
        "import", "export", "interface", "type", "enum", "declare", "namespace",
        "module", "break", "continue", "debugger", "async function",
    };
    for (const char* w : kStatementWords) {
        const std::string word(w);
        if (line.compare(0, word.size(), word) != 0) continue;
        if (line.size() == word.size()) return true;
        const char next = line[word.size()];
        // `type` as a statement is `type X = ...`; `typeof x` is an expression.
        if (next == ' ' || next == '\t' || next == '(' || next == '{' || next == ';')
            return true;
    }
    return false;
}

// The language's required file opener (php: "<?php"), from the language
// table, unless the code already contains it. Without it PHP prints the block
// as literal TEXT: `<<php echo 1 + 1; >>` "returned" the string
// "echo 1 + 1;" and file_put_contents() wrote nothing, under exit 0. The
// engines added the opener only when they injected bindings or naab_return.
// "Already contains" (not "starts with") keeps PHP templates -- text before a
// <?php tag -- working as written.
// A tsx child under a memory budget runs node without its JIT (D13). The
// budget sets an address-space ceiling (subprocess_helpers.cpp, L7: 4x the
// budget, at least 2 GB), and V8 reserves far more address space than it
// uses: each WebAssembly instance reserves an ~8 GB guard region, and tsx
// instantiates a WebAssembly lexer while transpiling, so every TypeScript
// block failed at `elevated` ("Cannot allocate Wasm memory"). Measured with
// prlimit on an uncached tsx run: 32-48 GB of address space needed as is,
// 16 GB with --disable-wasm-trap-handler, and under 2 GB with --jitless,
// which removes WebAssembly and executable-code reservations; TypeScript
// semantics are unchanged, it runs slower, and WebAssembly is unavailable to
// the block. The ceiling is not raised -- it is the backstop for shared
// memory RLIMIT_DATA does not count -- and the flag goes on the command line
// (tsx hands node flags to node), not into NODE_OPTIONS, so nothing the
// environment scrub withheld is put back. Windows bounds committed memory
// with a job object, which counts no reservation, so it is left as it is.
//
// Only --jitless, a flag every node since 12 accepts. --no-expose-wasm used to
// go with it, to keep node 22's "disabling flag --expose_wasm" warning out of
// every block's stderr, but node 24's V8 has no such flag and refuses it ("bad
// option", exit 9), so every TypeScript block under a budget failed there
// (A146, observed with node 24.22.2 and tsx 4.23.15). The warning is removed
// from the child's stderr instead (dropJitlessWasmNotice()). Returns whether
// the flag was added.
//
// tsx's own launcher is a plain `node` (its shebang), started without the
// flag, so it needs room for node's JIT: node 24 maps its ~512 MB code range
// writable, which RLIMIT_DATA counts, and does not start below a data budget
// of about 560-600 MB (A145). The default budget is 512 MB; a project that
// runs TypeScript on node 24 sets runtime.memory_limit.
bool fitToMemoryCeiling(const std::string& cmd, std::vector<std::string>& args,
                        const SubprocessContainment& containment) {
#ifndef _WIN32
    if (containment.max_memory_bytes == 0) return false;
    if (std::filesystem::path(cmd).filename() != "tsx") return false;
    args.insert(args.begin(), "--jitless");
    return true;
#else
    (void)cmd; (void)args; (void)containment;
    return false;
#endif
}

// The line node 22's V8 prints when --jitless turns WebAssembly off. It is
// removed only from the stderr of a child the engine itself started with
// --jitless, and only as a whole line, so nothing the block wrote is touched
// unless it wrote exactly this line.
void dropJitlessWasmNotice(std::string& err) {
    static const std::string kNotice =
        "Warning: disabling flag --expose_wasm due to conflicting flags";
    if (err.find(kNotice) == std::string::npos) return;
    std::string kept;
    kept.reserve(err.size());
    size_t pos = 0;
    while (pos < err.size()) {
        size_t nl = err.find('\n', pos);
        size_t end = (nl == std::string::npos) ? err.size() : nl;
        std::string_view line(err.data() + pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line != kNotice) {
            kept.append(err, pos, (nl == std::string::npos) ? end - pos : end - pos + 1);
        }
        pos = (nl == std::string::npos) ? err.size() : nl + 1;
    }
    err.swap(kept);
}

std::string withPrelude(const std::string& language, const std::string& code) {
    const auto* d = naab::lang::findLanguage(language);
    if (!d || d->prelude.empty()) return code;
    std::string marker = d->prelude;
    while (!marker.empty() && (marker.back() == '\n' || marker.back() == ' ')) marker.pop_back();
    if (marker.empty() || code.find(marker) != std::string::npos) return code;
    return d->prelude + code;
}

// How a Python block that runs as a separate process hands back its value
// (A365). Python's own parser finds the last statement; when it is an
// expression, the rest runs first and then the expression, once each, as the
// embedded executor does (splitStatementsAndLastExpr()). The value is written
// after a marker, as one line of JSON, by pyObjectToValue()'s rules: a whole
// number outside 32 bits is a float, a tuple is a list, any other object its
// text. JSON has no nan or infinity, so those travel as {marker: name}. A
// value of None writes nothing: what the block printed stands in for it.
//
// The block's code is in block.py unchanged, and __file__, sys.argv[0] and a
// traceback name that file, so its errors point at its own lines.
const char* const kPythonRunner = R"PY(def _naab_run(marker):
    import os, sys
    g = globals()
    del g["_naab_run"]
    runner = g["__file__"]
    path = os.path.join(os.path.dirname(os.path.abspath(runner)), "block.py")
    g["__file__"] = sys.argv[0] = path
    show = sys.excepthook

    def hook(kind, error, tb):
        while tb is not None and tb.tb_frame.f_code.co_filename == runner:
            tb = tb.tb_next
        show(kind, error.with_traceback(tb), tb)

    sys.excepthook = hook
    with open(path, "rb") as f:
        tree = compile(f.read(), path, "exec", 0x400, True)  # PyCF_ONLY_AST
    last = tree.body.pop() if tree.body and type(tree.body[-1]).__name__ == "Expr" else None
    exec(compile(tree, path, "exec", 0, True), g)
    if last is None:
        return
    expression = compile("0", path, "eval", 0x400, True)
    expression.body = last.value
    value = eval(compile(expression, path, "eval", 0, True), g)
    if value is None:
        return

    def plain(v, depth):
        if depth > 64:
            raise ValueError("a block's value cannot nest more than 64 deep, or contain itself")
        if v is None or v is True or v is False:
            return v
        if isinstance(v, int) and -2147483648 <= v <= 2147483647:
            return int(v)
        if isinstance(v, (int, float)):
            v = float(v)
            return v if v - v == 0 else {marker: repr(v)}
        if isinstance(v, str):
            return str.__str__(v).encode("utf-8", "replace").decode("utf-8")
        if isinstance(v, (list, tuple)):
            return [plain(x, depth + 1) for x in v]
        if isinstance(v, dict):
            if not all(isinstance(k, str) for k in v):
                raise TypeError("Dictionary keys must be strings")
            return {plain(k, depth): plain(x, depth + 1) for k, x in v.items()}
        return plain(str(v), depth)

    import json
    line = (marker + json.dumps(plain(value, 0)) + "\n").encode("ascii")
    sys.stdout.flush()
    if sys.__stdout__ is not None:
        sys.__stdout__.flush()
    while line:
        line = line[os.write(1, line):]


)PY";

interpreter::NaabVal fromPythonValue(const nlohmann::json& j, const std::string& marker) {
    using interpreter::NaabVal;
    if (j.is_boolean()) return NaabVal::makeBool(j.get<bool>());
    if (j.is_number_integer()) return NaabVal::makeInt(j.get<int>());
    if (j.is_number_float()) return NaabVal::makeDouble(j.get<double>());
    if (j.is_string()) return NaabVal::makeString(j.get<std::string>());
    if (j.is_array()) {
        std::vector<NaabVal> items;
        items.reserve(j.size());
        for (const auto& item : j) items.push_back(fromPythonValue(item, marker));
        return NaabVal::makeList(std::move(items));
    }
    if (j.is_object()) {
        if (j.size() == 1 && j.begin().key() == marker) {
            return NaabVal::makeDouble(std::stod(j.begin().value().get<std::string>()));
        }
        std::unordered_map<std::string, NaabVal> fields;
        for (auto it = j.begin(); it != j.end(); ++it) fields[it.key()] = fromPythonValue(it.value(), marker);
        return NaabVal::makeDict(std::move(fields));
    }
    return NaabVal::makeNull();
}

// A line no block can print by accident: the marker before a printed value.
std::string newValueMarker() {
    std::random_device rd;
    return fmt::format("__NAAB_VALUE_{:08x}{:08x}__", rd(), rd());
}

}  // namespace

// Helper to unescape string literals (e.g. convert "\\n" to actual newline)
std::string unescape_string_literal(const std::string& s) {
    std::string unescaped;
    for (size_t i = 0; i < s.length(); ++i) {
        if (s[i] == '\\' && i + 1 < s.length()) {
            switch (s[i+1]) {
                case 'n': unescaped += '\n'; ++i; break;
                case 't': unescaped += '\t'; ++i; break;
                case 'r': unescaped += '\r'; ++i; break;
                case '\\': unescaped += '\\'; ++i; break;
                case '"': unescaped += '"'; ++i; break;
                // Add other escape sequences as needed
                default: unescaped += s[i]; // Not a recognized escape, keep '\'
            }
        } else {
            unescaped += s[i];
        }
    }
    return unescaped;
}
// Helper to replace {} in command template with actual value
std::string format_command(const std::string& command_template, const std::string& value) {
    std::string command = command_template;
    // Replace ALL occurrences of {} with the value
    size_t pos = 0;
    while ((pos = command.find("{}", pos)) != std::string::npos) {
        command.replace(pos, 2, value);
        pos += value.length();
    }
    return command;
}

GenericSubprocessExecutor::GenericSubprocessExecutor(
    std::string language_id, std::string command_template, std::string file_extension)
    : language_id_(std::move(language_id)),
      command_template_(std::move(command_template)),
      file_extension_(std::move(file_extension)) {
    // GenericSubprocessExecutor initialized (silent)
}

GenericSubprocessExecutor::~GenericSubprocessExecutor() {
    // Cleanup any lingering temp files if necessary (though unlikely with proper usage)
}

bool naab::runtime::GenericSubprocessExecutor::execute(const std::string& code) {
    // Check sandbox permissions for command execution
    auto* sandbox = naab::security::ScopedSandbox::getCurrent();
    if (sandbox && !sandbox->getConfig().hasCapability(naab::security::Capability::BLOCK_CALL)) {
        fmt::print("[ERROR] Sandbox violation: {} execution denied\n", language_id_);
        sandbox->logViolation("execute" + language_id_, code, "BLOCK_CALL capability required");
        throw std::runtime_error(fmt::format("{} execution denied by sandbox", language_id_));
    }

    // Don't unescape for inline polyglot code - preserve raw text with escape sequences
    std::string processed_code = code;

    if (file_extension_.empty()) {
        // Run directly from code string (e.g., "ruby -e '{}'")
        std::string command_line = format_command(command_template_, processed_code);
        return runCommand(command_line);
    } else {
        // Write to temp file, then run (e.g., "go run {}")

        // A private directory per block, removed on every exit (scoped_temp_dir.h
        // says why a name in the shared temp directory is not enough).
        ScopedTempDir block_dir(std::filesystem::temp_directory_path(), "naab_sub_");
        if (!block_dir.valid()) {
            fmt::print("[ERROR] Failed to create a temp directory for {} execution\n", language_id_);
            return false;
        }
        std::filesystem::path temp_file_path = block_dir.path() / ("block" + file_extension_);

        // Write code to temp file
        std::ofstream ofs(temp_file_path);
        if (!ofs.is_open()) {
            fmt::print("[ERROR] Failed to create temp file for {} execution: '{}'\n", language_id_, temp_file_path.string());
            return false;
        }
        ofs << withPrelude(language_id_, processed_code);
        ofs.close();

        std::string command_line = format_command(command_template_, temp_file_path.string());
        return runCommand(command_line, block_dir.path().string());
    }
}

// Phase 2.3: Execute and return stdout as value
interpreter::NaabVal GenericSubprocessExecutor::executeWithReturn(
    const std::string& code) {

    // Enterprise Security: Install signal handlers for resource limits (once)
    if (!security::ResourceLimiter::isInitialized()) {
        security::ResourceLimiter::installSignalHandlers();
    }

    // Enterprise Security: Get timeout from sandbox config (if active)
    unsigned int timeout = 30;  // Default: 30 seconds
    auto* sandbox = security::ScopedSandbox::getCurrent();
    if (sandbox) {
        timeout = sandbox->getConfig().max_cpu_seconds;
    }

    // Enterprise Security: Apply timeout for subprocess execution
    security::ScopedTimeout scoped_timeout(timeout);

    std::string stdout_output;
    std::string stderr_output;
    int exit_code;
    // D18: when this executor itself prints the block's last expression (the
    // TypeScript console.log wrapper), a marker line precedes that print, so
    // the value is what follows it and only the block's own output before it
    // is forwarded. Before, the wrapper's line was the value AND was printed:
    // `print("TS=" + string(r))` printed "5TS=5".
    std::string value_marker;
    std::string python_marker;  // the same for Python's runner (kPythonRunner)

    if (file_extension_.empty()) {
        // Run directly from code string
        std::string command_line = format_command(command_template_, code);

        // Parse command for subprocess execution
        std::istringstream iss(command_line);
        std::string cmd;
        iss >> cmd;
        std::vector<std::string> args;
        std::string arg;
        while (iss >> arg) {
            args.push_back(arg);
        }

        auto containment = SubprocessContainment::fromCurrentSandbox(cmd);
        const bool jitless = fitToMemoryCeiling(cmd, args, containment);
        exit_code = execute_subprocess_with_pipes(
            cmd, args, stdout_output, stderr_output, nullptr, &containment);
        if (jitless) dropJitlessWasmNotice(stderr_output);

    } else {
        // Write to a file in a private directory per block and run it. The
        // directory is removed on every exit, exceptions included.
        ScopedTempDir block_dir(std::filesystem::temp_directory_path(), "naab_sub_");
        if (!block_dir.valid()) {
            throw std::runtime_error("Failed to create a temp directory for the block");
        }
        std::filesystem::path temp_file_path = block_dir.path() / ("block" + file_extension_);

        // Phase 2.3: Multi-line support - add language-specific wrapping
        std::string wrapped_code = code;

        // Go-specific wrapping: if no package main, wrap in it
        if (language_id_ == "go" && code.find("package main") == std::string::npos) {
            // Check if multi-line
            if (code.find('\n') != std::string::npos) {
                // Multi-line: wrap in main() and print last expression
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

                wrapped_code = "package main\nimport \"fmt\"\nfunc main() {\n";
                for (size_t i = 0; i < lines.size(); i++) {
                    if (static_cast<int>(i) == last_line_idx) {
                        // Last line: print it
                        std::string trimmed = lines[i];
                        size_t s = trimmed.find_first_not_of(" \t\r");
                        if (s != std::string::npos) {
                            trimmed = trimmed.substr(s);
                            wrapped_code += "\tfmt.Println(" + trimmed + ")\n";
                        }
                    } else {
                        wrapped_code += "\t" + lines[i] + "\n";
                    }
                }
                wrapped_code += "}\n";
            } else {
                // Single-line expression
                std::string expr = code;
                size_t s = expr.find_first_not_of(" \t\r");
                if (s != std::string::npos) {
                    expr = expr.substr(s);
                }
                wrapped_code = "package main\nimport \"fmt\"\nfunc main() {\n\tfmt.Println(" + expr + ")\n}\n";
            }
        }

        // TypeScript-specific wrapping: wrap expressions in console.log()
        if ((language_id_ == "typescript" || language_id_ == "ts")) {
            const std::string marker = newValueMarker();
            // The expression is evaluated BEFORE the marker is printed, so
            // anything it prints is the block's output, not the value. Set
            // only when the wrapper prints the value: a block whose last line
            // is its own console.log keeps its output as the value, as before.
            auto printValue = [&](const std::string& expr) {
                value_marker = marker;
                if (tsLastLineIsStatement(expr)) {
                    // A221: no value to print; the marker alone ends the
                    // block's output, so the value is null and what the block
                    // printed is forwarded as output.
                    return expr + ";\nconsole.log(\"" + value_marker + "\");\n";
                }
                const std::string tmp = value_marker + "v";
                return "const " + tmp + " = (" + expr + ");\nconsole.log(\"" + value_marker +
                       "\");\nconsole.log(" + tmp + ");\n";
            };
            // Check if multi-line
            if (code.find('\n') != std::string::npos) {
                // Multi-line: wrap last expression in console.log()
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

                wrapped_code = "";
                for (size_t i = 0; i < lines.size(); i++) {
                    if (static_cast<int>(i) == last_line_idx) {
                        // Last line: wrap in console.log() if not already a print statement
                        std::string trimmed = lines[i];
                        size_t s = trimmed.find_first_not_of(" \t\r");
                        if (s != std::string::npos) {
                            trimmed = trimmed.substr(s);
                            // Strip line comments (// ...) before processing
                            bool in_str = false;
                            char str_ch = 0;
                            for (size_t ci = 0; ci + 1 < trimmed.size(); ci++) {
                                if (!in_str && (trimmed[ci] == '"' || trimmed[ci] == '\'')) {
                                    in_str = true;
                                    str_ch = trimmed[ci];
                                } else if (in_str && trimmed[ci] == str_ch && (ci == 0 || trimmed[ci-1] != '\\')) {
                                    in_str = false;
                                } else if (!in_str && trimmed[ci] == '/' && trimmed[ci+1] == '/') {
                                    trimmed = trimmed.substr(0, ci);
                                    break;
                                }
                            }
                            // Trim trailing whitespace after comment removal
                            size_t last_nws = trimmed.find_last_not_of(" \t\r\n");
                            if (last_nws != std::string::npos) {
                                trimmed = trimmed.substr(0, last_nws + 1);
                            }
                            // Remove trailing semicolon if present
                            if (!trimmed.empty() && trimmed.back() == ';') {
                                trimmed.pop_back();
                            }
                            // Don't double-wrap if already a console.log/print statement
                            if (trimmed.find("console.log") == 0 || trimmed.find("console.error") == 0 ||
                                trimmed.find("process.stdout") == 0) {
                                wrapped_code += trimmed + ";\n";
                            } else {
                                wrapped_code += printValue(trimmed);
                            }
                        }
                    } else {
                        wrapped_code += lines[i] + "\n";
                    }
                }
            } else {
                // Single-line expression: wrap in console.log()
                std::string expr = code;
                size_t s = expr.find_first_not_of(" \t\r");
                if (s != std::string::npos) {
                    expr = expr.substr(s);
                }
                // Remove trailing semicolon if present
                if (!expr.empty() && expr.back() == ';') {
                    expr.pop_back();
                }
                wrapped_code = printValue(expr);
            }
        }

        std::ofstream ofs(temp_file_path);
        if (!ofs.is_open()) {
            throw std::runtime_error("Failed to create temp file");
        }
        ofs << withPrelude(language_id_, wrapped_code);
        ofs.close();

        if (language_id_ == "python") {
            python_marker = newValueMarker();
            temp_file_path = block_dir.path() / "naab_run.py";
            std::ofstream runner(temp_file_path);
            runner << kPythonRunner << "_naab_run(\"" << python_marker << "\")\n";
            if (!runner.flush()) throw std::runtime_error("Failed to create temp file");
        }

        std::string command_line = format_command(command_template_, temp_file_path.string());

        // Parse command for subprocess execution
        std::istringstream iss(command_line);
        std::string cmd;
        iss >> cmd;
        std::vector<std::string> args;
        std::string arg;
        while (iss >> arg) {
            args.push_back(arg);
        }

        auto containment = SubprocessContainment::fromCurrentSandbox(cmd);
        const bool jitless = fitToMemoryCeiling(cmd, args, containment);
        std::map<std::string, std::string> child_env;
        confineBlockChild(containment, child_env, block_dir.path().string());
        exit_code = execute_subprocess_with_pipes(
            cmd, args, stdout_output, stderr_output,
            child_env.empty() ? nullptr : &child_env, &containment);
        if (jitless) dropJitlessWasmNotice(stderr_output);
    }

    // D18: split the block's own output from the value this executor printed.
    std::string value_output = stdout_output;
    if (!value_marker.empty()) {
        const std::string line = value_marker + "\n";
        size_t at = stdout_output.rfind(line);
        if (at != std::string::npos && (at == 0 || stdout_output[at - 1] == '\n')) {
            value_output = stdout_output.substr(at + line.size());
            stdout_output.erase(at);
        } else {
            // No marker: the wrapper did not run to the value (an exception,
            // an early exit). Nothing printed is the value.
            value_output.clear();
        }
    }

    // A Python value is the one line after the marker. What comes later -- an
    // atexit handler, a thread still printing -- is the block's output too. The
    // first marker: the value holds it again where a number is nan or infinite.
    std::string python_value;
    if (!python_marker.empty()) {
        const size_t at = stdout_output.find(python_marker);
        const size_t end = at == std::string::npos ? at : stdout_output.find('\n', at);
        if (end != std::string::npos) {
            const size_t from = at + python_marker.size();
            python_value = stdout_output.substr(from, end - from);
            stdout_output.erase(at, end + 1 - at);
        }
    }

    // Buffer output for flushExecutorOutput (don't print raw)
    if (!stdout_output.empty()) {
        stdout_buffer_.append(stdout_output);
    }
    if (exit_code != 0) {  // its stderr is in the message
        std::string cmd = command_template_.substr(0, command_template_.find(' '));
        throwBlockFailure(language_id_, exit_code, stderr_output, cmd);
    }
    if (!stderr_output.empty()) {
        stderr_buffer_.append(stderr_output);
    }
    if (!python_value.empty()) {
        return fromPythonValue(nlohmann::json::parse(python_value), python_marker);
    }

    // Trim trailing whitespace/newlines
    std::string result = value_output;
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r' || result.back() == ' ' || result.back() == '\t')) {
        result.pop_back();
    }

    // Empty result → null
    if (result.empty()) {
        return naab::interpreter::NaabVal::makeNull();
    }

    // Null representations
    if (result == "null" || result == "NULL" || result == "None" ||
        result == "nil" || result == "Nil" || result == "<nil>" ||
        result == "nothing" || result == "undefined" || result == "()") {
        return naab::interpreter::NaabVal::makeNull();
    }

    // Boolean representations
    if (result == "true" || result == "True" || result == "TRUE") {
        return naab::interpreter::NaabVal::makeBool(true);
    }
    if (result == "false" || result == "False" || result == "FALSE") {
        return naab::interpreter::NaabVal::makeBool(false);
    }

    // Try to parse as number
    // Try double first to avoid int overflow for large numbers
    try {
        size_t pos;
        double d = std::stod(result, &pos);
        if (pos == result.size()) {
            // Check if it's actually an integer that fits in int range
            if (d == static_cast<int>(d) && d >= INT_MIN && d <= INT_MAX) {
                return naab::interpreter::NaabVal::makeInt(static_cast<int>(d));
            }
            // Return as double if too large or has decimal part
            return naab::interpreter::NaabVal::makeDouble(d);
        }
    } catch (...) {}

    // Return as string
    return naab::interpreter::NaabVal::makeString(result);
}

interpreter::NaabVal GenericSubprocessExecutor::callFunction(
    const std::string& function_name,
    const std::vector<interpreter::NaabVal>& args) {

    // This executor primarily supports the "exec" function for running code strings.
    // If other function names are needed, they would map to specific CLI calls.
    if (function_name == "exec" && !args.empty()) {
        if (args[0].isString()) {
            bool success = execute(args[0].asString());
            return interpreter::NaabVal::makeBool(success);
        }
        if (args[0].isInt()) {
            bool success = execute(std::to_string(args[0].asInt()));
            return interpreter::NaabVal::makeBool(success);
        }
        // Fallback for unsupported argument types
        throw std::runtime_error(fmt::format(
            "GenericSubprocessExecutor for {} only supports 'exec(string_code)' or 'exec(number)'",
            language_id_));
    }

    throw std::runtime_error(fmt::format(
        "GenericSubprocessExecutor for {} only supports 'exec(code_string)'",
        language_id_));
}

std::string naab::runtime::GenericSubprocessExecutor::getCapturedOutput() {
    std::string output = stdout_buffer_.getAndClear();
    std::string error_output = stderr_buffer_.getAndClear();
    if (!error_output.empty()) {
        output += "\n[" + language_id_ + " stderr]: " + error_output;
    }
    return output;
}

bool naab::runtime::GenericSubprocessExecutor::runCommand(const std::string& command_line,
                                                       const std::string& block_dir) {
    // Parse the command string into command and arguments
    std::istringstream iss(command_line);
    std::string cmd_path;
    iss >> cmd_path;
    std::vector<std::string> args;
    std::string arg;
    while (iss >> arg) {
        args.push_back(arg);
    }

    std::string stdout_buffer_local;
    std::string stderr_buffer_local;

    auto containment = SubprocessContainment::fromCurrentSandbox(cmd_path);
    const bool jitless = fitToMemoryCeiling(cmd_path, args, containment);
    std::map<std::string, std::string> child_env;
    confineBlockChild(containment, child_env, block_dir);
    int exit_code = execute_subprocess_with_pipes(
        cmd_path, args, stdout_buffer_local, stderr_buffer_local,
        child_env.empty() ? nullptr : &child_env, &containment
    );
    if (jitless) dropJitlessWasmNotice(stderr_buffer_local);

    // Append to internal buffers
    stdout_buffer_.append(stdout_buffer_local);
    stderr_buffer_.append(stderr_buffer_local);

    bool success = (exit_code == 0);

    if (success) {
        // Command executed (silent)
    } else {
        fmt::print("[ERROR] GenericSubprocessExecutor-{} command failed with code {} (captured stderr: \'{}\')\n", language_id_, exit_code, stderr_buffer_local);
    }
    return success;
}

std::string GenericSubprocessExecutor::getRuntimeVersion() const {
    return probeRuntimeVersion(command_template_.substr(0, command_template_.find(' ')), {"--version"});
}

} // namespace runtime
} // namespace naab
