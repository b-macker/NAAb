// NAAb Rust Executor Implementation
// Loads and executes Rust blocks via dlopen and FFI

#include "naab/interpreter.h"  // Phase 2.3: MUST be first for Value definition
#include "naab/rust_executor.h"
#include "naab/rust_ffi.h"
#include "naab/stack_tracer.h"  // Phase 4.2.4: Cross-language stack traces
#include "naab/subprocess_helpers.h"  // For execute_subprocess_with_pipes
#include "naab/scoped_temp_dir.h"
#include <dlfcn.h>
#include <fmt/core.h>
#include <stdexcept>
#include <regex>
#include "naab/rx.h"
#include <fstream>
#include <sstream>
#include <filesystem>
#include <thread>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

namespace naab {
namespace runtime {

// Initialize static temp file counter (kept for ABI compatibility; no longer used for naming)
std::atomic<int> RustExecutor::temp_file_counter_(0);

// Termux-aware temp directory (mirrors cpp_executor_adapter's getSafeTempDir)
static std::filesystem::path getRustSafeTempDir() {
    try {
        auto dir = std::filesystem::temp_directory_path();
        if (std::filesystem::is_directory(dir)) return dir;
    } catch (...) {}
    auto fallback = std::filesystem::path("/data/data/com.termux/files/home/.cache/naab");
    std::filesystem::create_directories(fallback);
    return fallback;
}

// V-RCE-005/V-RCE-006: pre-compilation scanner — reject dangerous Rust compile-time directives.
// V-RCE-006 adds raw-string bypass coverage (include_str!(r#"/etc/..."#)).
static bool isRustSourceSafe(const std::string& code, std::string& reason) {
    // V-RCE-009: Match include_str/include_bytes with optional spaces before !,
    // and any bracket type: (), {}, []. Also handles raw strings.
    // Double-quoted absolute path
    naab::rx::regex abs_include_dq(R"(include_(?:str|bytes)\s*!\s*[\(\{\[]\s*"/)");
    if (naab::rx::regex_search(code, abs_include_dq)) {
        reason = "include_str!/include_bytes! with absolute paths not permitted in polyglot Rust blocks";
        return false;
    }
    // Raw-string absolute path: r#"/etc/..."# or r"/etc/..."
    naab::rx::regex abs_include_raw(R"(include_(?:str|bytes)\s*!\s*[\(\{\[]\s*r#*"/)");
    if (naab::rx::regex_search(code, abs_include_raw)) {
        reason = "include_str!/include_bytes! with absolute paths (raw string) not permitted in polyglot Rust blocks";
        return false;
    }
    // V-RCE-014: Reject include_str!/include_bytes! with nested macro composition.
    // If the first token after the bracket is not a string literal (" or r#"),
    // it's a macro like concat!() — reject it.
    naab::rx::regex include_macro(R"(include_(?:str|bytes)\s*!\s*[\(\{\[]\s*[a-z_])");
    if (naab::rx::regex_search(code, include_macro)) {
        reason = "include_str!/include_bytes! with macro composition not permitted in polyglot Rust blocks";
        return false;
    }
    return true;
}

// Forward declarations for FFI conversion helpers
interpreter::NaabVal ffiToValue(NaabRustValue* ffi_val);
NaabRustValue* valueToFfi(const interpreter::NaabVal& val);

RustExecutor::RustExecutor() {
    // RustExecutor initialized (silent)
}

RustExecutor::~RustExecutor() {
    // Clean up loaded libraries
    for (const auto& [path, handle] : library_cache_) {
        if (handle) {
            dlclose(handle);
            // Unloaded Rust library (silent)
        }
    }
}

// Executor interface: execute code (store for later call)
bool RustExecutor::execute(const std::string& code) {
    // For inline Rust code, compile and execute immediately

    // V-RCE-005: pre-compilation source scanner
    std::string unsafe_reason;
    if (!isRustSourceSafe(code, unsafe_reason)) {
        throw std::runtime_error("[Security] Rust polyglot block rejected: " + unsafe_reason);
    }

    // V-RCE-004: mkdtemp for exclusive, unpredictable temp directory, removed on every
    // exit (this function has no try/catch, so a timeout used to leak it)
    ScopedTempDir compile_dir(getRustSafeTempDir(), "naab_rust_");
    if (!compile_dir.valid()) {
        fmt::print(stderr, "[ERROR] Failed to create secure temp directory\n");
        return false;
    }
    std::filesystem::path temp_rs = compile_dir.path() / "src.rs";
    std::filesystem::path temp_bin = compile_dir.path() / "bin";

    // Write code to temp file
    std::ofstream ofs(temp_rs);
    if (!ofs.is_open()) {
        fmt::print(stderr, "[ERROR] Failed to create temp Rust source file\n");
        return false;
    }
    ofs << code;
    ofs.close();

    std::string compile_stdout, compile_stderr;
    // Bundle 24 PR 3: confined like the block (decisions 7, 14).
    auto compile_step_116 = compileStepFor(temp_bin.parent_path().string(), "rust");
    int compile_exit = execute_subprocess_with_pipes(
        "rustc",
        {temp_rs.string(), "-o", temp_bin.string()},
        compile_stdout,
        compile_stderr,
        &compile_step_116.env, &compile_step_116.containment
    );

    if (compile_exit != 0) {
        fmt::print(stderr, "[ERROR] Rust compilation failed:\n{}\n", compile_stderr);
        return false;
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
    stdout_buffer_.append(exec_stdout);
    if (!exec_stderr.empty()) {
        stderr_buffer_.append(exec_stderr);
    }

    bool success = (exec_exit == 0);
    if (success) {
        // Rust program executed (silent)
    } else {
        fmt::print(stderr, "[ERROR] Rust program failed with code {}\n", exec_exit);
    }

    return success;
}

// Phase 2.3: Execute and return stdout as value
interpreter::NaabVal RustExecutor::executeWithReturn(
    const std::string& code) {

    // V-RCE-005: pre-compilation source scanner
    std::string unsafe_reason;
    if (!isRustSourceSafe(code, unsafe_reason)) {
        throw std::runtime_error("[Security] Rust polyglot block rejected: " + unsafe_reason);
    }

    // V-RCE-004: mkdtemp for exclusive, unpredictable temp directory, removed on every
    // exit (this function has no try/catch, so a timeout used to leak it)
    ScopedTempDir compile_dir(getRustSafeTempDir(), "naab_rust_");
    if (!compile_dir.valid()) {
        fmt::print(stderr, "[ERROR] Failed to create secure temp directory\n");
        return interpreter::NaabVal::makeNull();
    }
    std::filesystem::path temp_rs = compile_dir.path() / "src.rs";
    std::filesystem::path temp_bin = compile_dir.path() / "bin";

    // Phase 2.3: Multi-line support - check if code needs wrapping
    std::string rust_code = code;

    // If code contains main(), use as-is
    if (code.find("fn main()") == std::string::npos &&
        code.find("fn main (") == std::string::npos) {

        // No main() - need to wrap
        // Check if code already outputs (println!, print!, eprintln!)
        bool already_prints = (code.find("println!") != std::string::npos ||
                               code.find("print!") != std::string::npos ||
                               code.find("eprintln!") != std::string::npos ||
                               code.find("eprint!") != std::string::npos);

        // Check if multi-line
        if (code.find('\n') != std::string::npos) {
            // Multi-line: wrap in main()
            std::vector<std::string> lines;
            std::istringstream stream(code);
            std::string line;
            while (std::getline(stream, line)) {
                lines.push_back(line);
            }

            if (already_prints) {
                // Code already prints - just wrap in main() without println wrapping
                rust_code = "fn main() {\n";
                for (const auto& l : lines) {
                    rust_code += "    " + l + "\n";
                }
                rust_code += "}\n";
            } else {
                // Find last statement start by scanning backwards for balanced parens/braces
                // A statement boundary is a line ending with ';' at nesting depth 0
                int last_stmt_start = -1;
                int last_non_empty = -1;

                // Find last non-empty line
                for (int i = lines.size() - 1; i >= 0; i--) {
                    size_t s = lines[i].find_first_not_of(" \t\r");
                    if (s != std::string::npos) {
                        last_non_empty = i;
                        break;
                    }
                }

                if (last_non_empty >= 0) {
                    // Scan backwards from last non-empty line to find statement start
                    int depth = 0;
                    last_stmt_start = last_non_empty;
                    for (int i = last_non_empty; i >= 0; i--) {
                        for (int j = lines[i].size() - 1; j >= 0; j--) {
                            char c = lines[i][j];
                            if (c == ')' || c == '}' || c == ']') depth++;
                            else if (c == '(' || c == '{' || c == '[') depth--;
                        }
                        if (depth <= 0 && i > 0) {
                            std::string prev = lines[i - 1];
                            size_t ps = prev.find_last_not_of(" \t\r");
                            if (ps != std::string::npos && (prev[ps] == ';' || prev[ps] == '}')) {
                                last_stmt_start = i;
                                break;
                            }
                        }
                        if (depth <= 0 && i == 0) {
                            last_stmt_start = 0;
                        }
                    }
                }

                rust_code = "fn main() {\n";
                // Add all lines before the last statement as-is
                for (int i = 0; i < last_stmt_start; i++) {
                    rust_code += "    " + lines[i] + "\n";
                }
                // Collect the last statement (may be multi-line)
                if (last_stmt_start >= 0 && last_non_empty >= 0) {
                    std::string last_expr;
                    for (int i = last_stmt_start; i <= last_non_empty; i++) {
                        if (!last_expr.empty()) last_expr += "\n";
                        last_expr += lines[i];
                    }
                    // Trim
                    size_t s = last_expr.find_first_not_of(" \t\r\n");
                    if (s != std::string::npos) {
                        last_expr = last_expr.substr(s);
                    }
                    size_t e = last_expr.find_last_not_of(" \t\r\n;");
                    if (e != std::string::npos) {
                        last_expr = last_expr.substr(0, e + 1);
                    }
                    rust_code += "    println!(\"{}\", " + last_expr + ");\n";
                }
                rust_code += "}\n";
            }
        } else {
            // Single-line
            std::string expr = code;
            size_t s = expr.find_first_not_of(" \t\r");
            if (s != std::string::npos) {
                expr = expr.substr(s);
            }
            // Remove trailing semicolon
            if (!expr.empty() && expr.back() == ';') {
                expr.pop_back();
            }

            if (already_prints) {
                // Code already prints - just wrap in main()
                rust_code = "fn main() {\n    " + expr + ";\n}\n";
            } else {
                rust_code = "fn main() {\n    println!(\"{}\", " + expr + ");\n}\n";
            }
        }
    }

    std::ofstream ofs(temp_rs);
    if (!ofs.is_open()) {
        return interpreter::NaabVal::makeNull();
    }
    ofs << rust_code;
    ofs.close();

    // Compile
    std::string compile_stdout, compile_stderr;
    // Bundle 24 PR 3: confined like the block (decisions 7, 14).
    auto compile_step_302 = compileStepFor(temp_bin.parent_path().string(), "rust");
    int compile_exit = execute_subprocess_with_pipes(
        "rustc", {temp_rs.string(), "-o", temp_bin.string()},
        compile_stdout, compile_stderr, &compile_step_302.env, &compile_step_302.containment
    );

    if (compile_exit != 0) {
        std::string error_msg = compile_stderr;
        throw std::runtime_error(
            "Rust compilation failed:\n" + error_msg +
            "\n  Code preview:\n    " + rust_code.substr(0, std::min(rust_code.size(), size_t(200))));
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
        throwBlockFailure("rust", exec_exit, exec_stderr);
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
    while (!result.empty() && (result.back() == '\n' || result.back() == '\r' || result.back() == ' ' || result.back() == '\t')) {
        result.pop_back();
    }

    // Empty result → null
    if (result.empty()) {
        return interpreter::NaabVal::makeNull();
    }

    // Polyglot output is always a string — no implicit type coercion
    return interpreter::NaabVal::makeString(result);
}

// Executor interface: call a function
interpreter::NaabVal RustExecutor::callFunction(
    const std::string& function_name,
    const std::vector<interpreter::NaabVal>& args) {

    // For Rust, function_name should be the full URI
    // rust://path/to/lib.so::function_name
    return executeBlock(function_name, args);
}

// Executor interface: check if initialized
bool RustExecutor::isInitialized() const {
    return true;  // Rust executor is always ready
}

// Executor interface: get language name
std::string RustExecutor::getLanguage() const {
    return "rust";
}

// Direct execution method
interpreter::NaabVal RustExecutor::executeBlock(
    const std::string& code,
    const std::vector<interpreter::NaabVal>& args) {

    // Parse URI: rust://path/to/lib.so::function_name
    std::string lib_path, func_name;
    parseRustURI(code, lib_path, func_name);

    // Phase 4.2.4: Push stack frame for cross-language tracing
    error::ScopedStackFrame stack_frame("rust", func_name, "<rust>", 0);

    // Check function cache first
    std::string cache_key = lib_path + "::" + func_name;
    NaabRustBlockFn func = nullptr;

    auto cache_it = function_cache_.find(cache_key);
    if (cache_it != function_cache_.end()) {
        func = cache_it->second;
        fmt::print(stderr, "[INFO] Using cached Rust function: {}\n", cache_key);
    } else {
        // Load library and get function
        void* lib_handle = loadLibrary(lib_path);
        func = getFunction(lib_handle, func_name);

        // Cache for future calls
        function_cache_[cache_key] = func;
        fmt::print(stderr, "[INFO] Cached Rust function: {}\n", cache_key);
    }

    // Convert C++ arguments to FFI
    std::vector<NaabRustValue*> ffi_args;
    ffi_args.reserve(args.size());
    for (const auto& arg : args) {
        ffi_args.push_back(valueToFfi(arg));
    }

    // Call Rust function
    NaabRustValue* ffi_result = nullptr;
    try {
        ffi_result = func(ffi_args.data(), ffi_args.size());
    } catch (...) {
        // Clean up arguments on exception
        for (auto* ffi_arg : ffi_args) {
            naab_rust_value_free(ffi_arg);
        }
        throw;
    }

    // Clean up arguments
    for (auto* ffi_arg : ffi_args) {
        naab_rust_value_free(ffi_arg);
    }

    // Convert result back to C++ Value
    if (!ffi_result) {
        // Phase 4.2.4: Extract Rust error and add to unified trace
        extractRustError();

        // Re-throw with enriched stack trace
        throw std::runtime_error(fmt::format(
            "Rust function '{}' returned null (error occurred)\n{}",
            func_name, error::StackTracer::formatTrace()));
    }

    auto result = ffiToValue(ffi_result);
    naab_rust_value_free(ffi_result);

    return result;
}

void RustExecutor::parseRustURI(const std::string& uri,
                                std::string& lib_path,
                                std::string& func_name) {
    // Expected format: rust://path/to/lib.so::function_name
    // Example: rust://./libs/custom.so::process_data

    naab::rx::regex uri_regex(R"(^rust://([^:]+)::([^:]+)$)");
    naab::rx::smatch matches;

    if (!naab::rx::regex_match(uri, matches, uri_regex)) {
        throw std::runtime_error(
            "Invalid Rust block URI format. Expected: rust://path/to/lib.so::function_name. Got: " + uri
        );
    }

    lib_path = matches[1].str();
    func_name = matches[2].str();

    fmt::print(stderr, "[INFO] Parsed Rust URI: lib='{}', func='{}'\n", lib_path, func_name);
}

void* RustExecutor::loadLibrary(const std::string& lib_path) {
    // Check cache first
    auto cache_it = library_cache_.find(lib_path);
    if (cache_it != library_cache_.end()) {
        fmt::print(stderr, "[INFO] Using cached Rust library: {}\n", lib_path);
        return cache_it->second;
    }

    // Load with dlopen
    void* handle = dlopen(lib_path.c_str(), RTLD_LAZY | RTLD_LOCAL);
    if (!handle) {
        const char* error = dlerror();
        throw std::runtime_error(
            "Failed to load Rust library '" + lib_path + "': " +
            (error ? std::string(error) : "unknown error")
        );
    }

    // Cache the handle
    library_cache_[lib_path] = handle;
    fmt::print(stderr, "[INFO] Loaded Rust library: {}\n", lib_path);

    return handle;
}

NaabRustBlockFn RustExecutor::getFunction(void* lib_handle, const std::string& func_name) {
    if (!lib_handle) {
        throw std::runtime_error("Cannot get function from null library handle");
    }

    // Clear any existing error
    dlerror();

    // Get function pointer
    void* func_ptr = dlsym(lib_handle, func_name.c_str());

    // Check for errors
    const char* error = dlerror();
    if (error) {
        throw std::runtime_error(
            "Failed to get function '" + func_name + "': " + std::string(error)
        );
    }

    if (!func_ptr) {
        throw std::runtime_error(
            "Function '" + func_name + "' not found in library (dlsym returned null)"
        );
    }

    // Cast to function pointer type
    NaabRustBlockFn func = reinterpret_cast<NaabRustBlockFn>(func_ptr);
    fmt::print(stderr, "[INFO] Resolved Rust function: {}\n", func_name);

    return func;
}

// ============================================================================
// Phase 4.2.4: Rust Error Extraction
// ============================================================================

void RustExecutor::extractRustError() {
    try {
        // Get last error from Rust FFI
        NaabRustError* rust_error = naab_rust_get_last_error();

        if (!rust_error) {
            // No error information available
            return;
        }

        // Extract error details
        std::string error_message = rust_error->message ? rust_error->message : "Unknown Rust error";
        std::string error_file = rust_error->file ? rust_error->file : "<unknown>";
        uint32_t error_line = rust_error->line;

        // Add Rust frame to stack trace
        error::StackFrame rust_frame("rust", error_message, error_file, error_line);
        error::StackTracer::pushFrame(rust_frame);

        fmt::print(stderr, "[TRACE] Rust frame: {} ({}:{})\n",
            error_message, error_file, error_line);

        // Free error structure
        naab_rust_error_free(rust_error);

    } catch (const std::exception& ex) {
        fmt::print(stderr, "[WARN] Failed to extract Rust error: {}\n", ex.what());
    }
}

std::string RustExecutor::getCapturedOutput() {
    std::string output = stdout_buffer_.getAndClear();
    std::string errors = stderr_buffer_.getAndClear();
    if (!errors.empty()) {
        output += "\n[Rust stderr]: " + errors;
    }
    return output;
}

std::string RustExecutor::getRuntimeVersion() const {
    return probeRuntimeVersion("rustc", {"--version"});
}

} // namespace runtime
} // namespace naab
