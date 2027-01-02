// NAAb Standard Library Implementation
// Built-in modules for common operations

#include "naab/stdlib.h"
#include "naab/stdlib_new_modules.h"
#include "naab/interpreter.h"
#include "naab/sandbox.h"
#include "naab/safe_fs.h"
#include "naab/project_files.h"
#include "naab/platform.h"
#include <fmt/core.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <sstream>
#include <iostream>
#include <filesystem>
#include <stdexcept>

namespace fs = std::filesystem;

namespace naab {
namespace stdlib {

// Global pipe mode flag: when true, io.write() redirects to stderr
// so stdout remains clean for machine-readable output (io.output())
static bool g_pipe_mode = false;

void setPipeMode(bool enabled) {
    g_pipe_mode = enabled;
}

bool getPipeMode() {
    return g_pipe_mode;
}

// V-DOS-002: thread-local output capture for REST API per-request isolation.
// When set, io.write/print/log/output write here instead of std::cout/cerr.
// Zero-cost (null check) on the common path; each REST request sets its own
// ostringstream, eliminating the need for a global rdbuf redirect + mutex.
static thread_local std::ostream* tl_capture_stream = nullptr;

void setIoCaptureStream(std::ostream* stream) {
    tl_capture_stream = stream;
}

std::ostream& ioOutputStream() {
    return tl_capture_stream ? *tl_capture_stream : std::cout;
}

// ============================================================================
// IO Module Implementation
// ============================================================================

// Has a read found that the input has ended? read_line() and input() answer ""
// both for an empty line and at the end, so a program that reads until the end
// asks io.at_end() after an empty answer.
static std::atomic<bool> s_input_ended{false};

static interpreter::NaabVal readInputLine() {
    std::string line;
    if (!std::getline(std::cin, line)) s_input_ended = true;
    return interpreter::NaabVal::makeString(line);
}

bool IOModule::hasFunction(const std::string& name) const {
    return name == "read_file" || name == "write_file" ||
           name == "exists" || name == "list_dir" ||
           name == "write" || name == "write_error" || name == "read_line" ||
           name == "output" ||
           name == "print" || name == "println" || name == "log" ||
           name == "input" || name == "at_end" || name == "line_waiting";
}

interpreter::NaabVal IOModule::call(
    const std::string& function_name,
    std::vector<interpreter::NaabVal>& args) {

    // File I/O functions
    if (function_name == "read_file") {
        return read_file(args);
    } else if (function_name == "write_file") {
        return write_file(args);
    } else if (function_name == "exists") {
        return exists(args);
    } else if (function_name == "list_dir") {
        return list_dir(args);
    }

    // Console I/O functions
    else if (function_name == "write") {
        // Write to stdout (or stderr in --pipe mode)
        if (args.empty()) {
            throw std::runtime_error("write() requires at least one argument");
        }
        // V-DOS-002: use per-request capture stream when set (REST API path)
        std::ostream& out = tl_capture_stream ? *tl_capture_stream
                                              : (g_pipe_mode ? std::cerr : std::cout);
        for (const auto& arg : args) {
            out << arg.toString();
        }
        out.flush();
        return interpreter::NaabVal::makeNull();
    }
    else if (function_name == "output") {
        // Write to stdout ALWAYS (even in --pipe mode)
        // Use this for machine-readable output (JSON results, etc.)
        if (args.empty()) {
            throw std::runtime_error("output() requires at least one argument");
        }
        // V-DOS-002: capture stream also covers io.output in REST context
        std::ostream& out = tl_capture_stream ? *tl_capture_stream : std::cout;
        for (const auto& arg : args) {
            out << arg.toString();
        }
        out.flush();
        return interpreter::NaabVal::makeNull();
    }
    else if (function_name == "write_error") {
        // Write to stderr
        if (args.empty()) {
            throw std::runtime_error("write_error() requires at least one argument");
        }
        for (const auto& arg : args) {
            std::cerr << arg.toString();
        }
        std::cerr.flush();
        return interpreter::NaabVal::makeNull();
    }
    else if (function_name == "read_line") {
        return readInputLine();
    }

    else if (function_name == "at_end") {
        return interpreter::NaabVal::makeBool(s_input_ended);
    }

    else if (function_name == "line_waiting") {
        constexpr int kLongest = 1000;   // it holds the program up
        if (args.size() > 1 || (args.size() == 1 && (!args[0].isInt() || args[0].asInt() < 0 || args[0].asInt() > kLongest))) {
            throw std::runtime_error(
                "IO error: io.line_waiting() takes how long to wait, in milliseconds\n\n"
                "  Got: " + (args.size() > 1 ? std::to_string(args.size()) + " arguments" : args[0].toString()) + "\n"
                "  Expected: nothing, or a whole number from 0 to " + std::to_string(kLongest) + "\n\n"
                "  Example:\n    v Right: if io.line_waiting(100) { lines.push(io.read_line()) }\n");
        }
        // After the end of the input read_line() reads no more, whatever is typed.
        return interpreter::NaabVal::makeBool(
            !s_input_ended && platform::lineWaiting(0, args.empty() ? 0 : static_cast<int>(args[0].asInt())));
    }

    else if (function_name == "input") {
        // Read line from stdin with optional prompt
        if (!args.empty()) {
            std::ostream& out = tl_capture_stream ? *tl_capture_stream
                                                  : (g_pipe_mode ? std::cerr : std::cout);
            out << args[0].toString();
            out.flush();
        }
        return readInputLine();
    }

    // Aliases: io.print(), io.println(), io.log() → same as io.write()
    if (function_name == "print" || function_name == "println" || function_name == "log") {
        // V-DOS-002: capture stream for REST API path
        std::ostream& out = tl_capture_stream ? *tl_capture_stream
                                              : (g_pipe_mode ? std::cerr : std::cout);
        if (args.empty()) {
            if (function_name == "println") {
                out << "\n";
                out.flush();
            }
            return interpreter::NaabVal::makeNull();
        }
        for (const auto& arg : args) {
            out << arg.toString();
        }
        if (function_name == "println") {
            out << "\n";
        }
        out.flush();
        return interpreter::NaabVal::makeNull();
    }
    throw std::runtime_error(
        "Unknown io function: " + function_name + "\n\n"
        "  Available: write, read, output\n"
    );
}

interpreter::NaabVal IOModule::read_file(
    std::vector<interpreter::NaabVal>& args) {

    if (args.empty()) {
        throw std::runtime_error("read_file requires filename argument");
    }

    std::string filename = args[0].toString();

    // Security: check sandbox before file read
    auto* sb_r = security::ScopedSandbox::getCurrent();
    if (sb_r && !sb_r->canRead(filename)) {
        sb_r->logViolation("io.read_file", filename, "FS_READ capability required");
        throw std::runtime_error(
            "Security: io.read_file() denied by sandbox\n\n"
            "  Path: " + filename + "\n\n"
            "  The current sandbox level does not permit this file operation.\n" +
            security::whoSetsTheSandbox()
        );
    }

    return interpreter::NaabVal::makeString(
        security::safe_fs::readGovernedFileOrThrow(filename, "io.read_file", security::safe_fs::Links::Follow));
}

interpreter::NaabVal IOModule::write_file(
    std::vector<interpreter::NaabVal>& args) {

    if (args.size() < 2) {
        throw std::runtime_error("write_file requires filename and content arguments");
    }

    std::string filename = args[0].toString();
    std::string content = args[1].toString();

    // Security: check sandbox before file write
    auto* sb_w = security::ScopedSandbox::getCurrent();
    if (sb_w && !sb_w->canWrite(filename)) {
        sb_w->logViolation("io.write_file", filename, "FS_WRITE capability required");
        throw std::runtime_error(
            "Security: io.write_file() denied by sandbox\n\n"
            "  Path: " + filename + "\n\n"
            "  The current sandbox level does not permit this file operation.\n" +
            security::whoSetsTheSandbox()
        );
    }

    using security::safe_fs::GovernedWriter;
    GovernedWriter file(filename, "io.write_file", GovernedWriter::How::Replace, security::safe_fs::Links::Follow);
    file.write(content);
    file.flush();

    return interpreter::NaabVal::makeBool(true);
}

interpreter::NaabVal IOModule::exists(
    std::vector<interpreter::NaabVal>& args) {

    if (args.empty()) {
        throw std::runtime_error("exists requires filename argument");
    }

    std::string filename = args[0].toString();

    // Security: check sandbox before filesystem probe
    auto* sb_e = security::ScopedSandbox::getCurrent();
    if (sb_e && !sb_e->canRead(filename)) {
        sb_e->logViolation("io.exists", filename, "FS_READ capability required");
        throw std::runtime_error(
            "Security: io.exists() denied by sandbox\n\n"
            "  Path: " + filename + "\n\n"
            "  The current sandbox level does not permit this file operation.\n" +
            security::whoSetsTheSandbox()
        );
    }

    const auto own = security::safe_fs::packedAt(filename);
    bool file_exists = own ? own->file || own->folder : fs::exists(filename);

    return interpreter::NaabVal::makeBool(file_exists);
}

interpreter::NaabVal IOModule::list_dir(
    std::vector<interpreter::NaabVal>& args) {

    if (args.empty()) {
        throw std::runtime_error("list_dir requires directory path argument");
    }

    std::string dir_path = args[0].toString();

    // Security: check sandbox before directory listing
    auto* sb_l = security::ScopedSandbox::getCurrent();
    if (sb_l && !sb_l->canRead(dir_path)) {
        sb_l->logViolation("io.list_dir", dir_path, "FS_READ capability required");
        throw std::runtime_error(
            "Security: io.list_dir() denied by sandbox\n\n"
            "  Path: " + dir_path + "\n\n"
            "  The current sandbox level does not permit this file operation.\n" +
            security::whoSetsTheSandbox()
        );
    }

    std::vector<interpreter::NaabVal> entries;

    std::vector<std::string> names;
    if (project::packedData(dir_path) || !project::packedNamesIn(dir_path).empty()) {
        // An app has files of its own there.
        auto listed = security::safe_fs::listGovernedDirectory(dir_path, "io.list_dir");
        if (!listed.ok()) throw std::runtime_error("Not a directory: " + dir_path);
        for (auto& name : listed.entries) entries.push_back(interpreter::NaabVal::makeString(std::move(name)));
        return interpreter::NaabVal::makeList(std::move(entries));
    }
    if (!fs::exists(dir_path) || !fs::is_directory(dir_path)) {
        throw std::runtime_error("Not a directory: " + dir_path);
    }
    for (const auto& entry : fs::directory_iterator(dir_path)) names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());   // as file.list_dir()
    for (auto& name : names) entries.push_back(interpreter::NaabVal::makeString(std::move(name)));

    return interpreter::NaabVal::makeList(std::move(entries));
}

// ============================================================================
// Collections Module Implementation
// ============================================================================

bool CollectionsModule::hasFunction(const std::string& name) const {
    return name == "Set" || name == "set_add" || name == "set_contains" ||
           name == "set_remove" || name == "set_size";
}

interpreter::NaabVal CollectionsModule::call(
    const std::string& function_name,
    std::vector<interpreter::NaabVal>& args) {

    if (function_name == "Set") {
        return set_create(args);
    } else if (function_name == "set_add") {
        return set_add(args);
    } else if (function_name == "set_contains") {
        return set_contains(args);
    } else if (function_name == "set_remove") {
        return set_remove(args);
    } else if (function_name == "set_size") {
        return set_size(args);
    }

    throw std::runtime_error("Unknown collections function: " + function_name);
}

interpreter::NaabVal CollectionsModule::set_create(
    std::vector<interpreter::NaabVal>& args) {
    (void)args; // Intentionally unused - creates empty set

    // Create empty set (represented as list for now)
    std::vector<interpreter::NaabVal> set_data;

    return interpreter::NaabVal::makeList(std::move(set_data));
}

interpreter::NaabVal CollectionsModule::set_add(
    std::vector<interpreter::NaabVal>& args) {

    if (args.size() < 2) {
        throw std::runtime_error("set_add requires set and value arguments");
    }

    // Get the set (represented as vector)
    const auto& set_value = args[0];
    const auto& new_value = args[1];

    if (!set_value.isList()) {
        throw std::runtime_error("set_add: first argument must be a set");
    }
    const auto& vec = set_value.asListConst();

    // Check if value already exists (type-aware uniqueness: int 1 != string "1")
    std::string new_key = new_value.getTypeName() + ":" + new_value.toString();
    for (const auto& item : vec) {
        if (item.getTypeName() + ":" + item.toString() == new_key) {
            return set_value;
        }
    }

    // Create new set with the additional value
    std::vector<interpreter::NaabVal> new_set = vec;
    new_set.push_back(new_value);

    return interpreter::NaabVal::makeList(std::move(new_set));
}

interpreter::NaabVal CollectionsModule::set_contains(
    std::vector<interpreter::NaabVal>& args) {

    if (args.size() < 2) {
        throw std::runtime_error("set_contains requires set and value arguments");
    }

    const auto& set_value = args[0];
    const auto& search_value = args[1];

    if (!set_value.isList()) {
        throw std::runtime_error("set_contains: first argument must be a set");
    }

    std::string search_key = search_value.getTypeName() + ":" + search_value.toString();
    for (const auto& item : set_value.asListConst()) {
        if (item.getTypeName() + ":" + item.toString() == search_key) {
            return interpreter::NaabVal::makeBool(true);
        }
    }

    return interpreter::NaabVal::makeBool(false);
}

interpreter::NaabVal CollectionsModule::set_remove(
    std::vector<interpreter::NaabVal>& args) {

    if (args.size() < 2) {
        throw std::runtime_error("set_remove requires set and value arguments");
    }

    const auto& set_value = args[0];
    const auto& remove_value = args[1];

    if (!set_value.isList()) {
        throw std::runtime_error("set_remove: first argument must be a set");
    }

    std::vector<interpreter::NaabVal> new_set;
    std::string remove_key = remove_value.getTypeName() + ":" + remove_value.toString();

    for (const auto& item : set_value.asListConst()) {
        if (item.getTypeName() + ":" + item.toString() != remove_key) {
            new_set.push_back(item);
        }
    }

    return interpreter::NaabVal::makeList(std::move(new_set));
}

interpreter::NaabVal CollectionsModule::set_size(
    std::vector<interpreter::NaabVal>& args) {

    if (args.size() < 1) {
        throw std::runtime_error("set_size requires set argument");
    }

    const auto& set_value = args[0];

    if (!set_value.isList()) {
        throw std::runtime_error("set_size: argument must be a set");
    }

    return interpreter::NaabVal::makeInt(static_cast<int>(set_value.asListConst().size()));
}

// ============================================================================
// Standard Library Manager
// ============================================================================

StdLib::StdLib() {
    registerModules();
}

void StdLib::registerModules() {
    // Existing modules
    modules_["io"] = std::make_shared<IOModule>();
    modules_["json"] = std::make_shared<JSONModule>();
    modules_["http"] = std::make_shared<HTTPModule>();
    modules_["collections"] = std::make_shared<CollectionsModule>();

    // New stdlib modules
    modules_["string"] = std::make_shared<StringModule>();
    modules_["array"] = std::make_shared<ArrayModule>();
    modules_["math"] = std::make_shared<MathModule>();
    modules_["time"] = std::make_shared<TimeModule>();
    modules_["env"] = std::make_shared<EnvModule>();
    modules_["csv"] = std::make_shared<CsvModule>();
    modules_["regex"] = std::make_shared<RegexModule>();
    modules_["crypto"] = std::make_shared<CryptoModule>();
    modules_["file"] = std::make_shared<FileModule>();
    modules_["debug"] = std::make_shared<DebugModule>();
    modules_["bolo"] = std::make_shared<BoloModule>();
    modules_["path"] = std::make_shared<PathModule>();
    modules_["dict"]     = std::make_shared<DictModule>();
    modules_["log"]      = std::make_shared<LogModule>();
    modules_["uuid"]     = std::make_shared<UuidModule>();
    modules_["validate"] = std::make_shared<ValidateModule>();
    modules_["process"]  = std::make_shared<ProcessModule>();
    modules_["agent"]    = std::make_shared<AgentModule>();
    modules_["codegen"]  = std::make_shared<CodegenModule>();
    modules_["governance"] = std::make_shared<GovernanceModule>();
    modules_["orchestra"] = std::make_shared<OrchestraModule>();
}

std::shared_ptr<Module> StdLib::getModule(const std::string& name) const {
    auto it = modules_.find(name);
    if (it != modules_.end()) {
        return it->second;
    }
    return nullptr;
}

bool StdLib::hasModule(const std::string& name) const {
    return modules_.find(name) != modules_.end();
}

std::vector<std::string> StdLib::listModules() const {
    std::vector<std::string> names;
    for (const auto& [name, _] : modules_) {
        names.push_back(name);
    }
    return names;
}

} // namespace stdlib
} // namespace naab
