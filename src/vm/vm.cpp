#include "naab/declared_type.h"
#include "naab/block_time_limit.h"
#include "naab/sql_executor.h"
#include "naab/polyglot_literal.h"
#include "naab/vm.h"
#include "naab/function_rebind.h"
#include "naab/stdlib_prelude.h"
#include "naab/value_equality.h"
#include "naab/string_interpolation.h"
#include "naab/taint_rule.h"
#include "naab/compiler.h"
#include "naab/debugger.h"
#include "naab/governance.h"
#include "naab/bsd_stdlib_events.h"
#include "naab/bsd_stdlib_call.h"
#include "naab/interpreter.h"
#include "../interpreter/cycle_detector.h"  // V-RT-008: GC for VM
#include "naab/profiler.h"
#include "naab/json_result_parser.h"
#include "naab/language_registry.h"
#include "naab/module_resolver.h"
#include "naab/stdlib.h"
#include "naab/string_ops.h"
#include "naab/stdlib_new_modules.h"
#include "naab/sandbox.h"
#include "naab/error_helpers.h"
#ifndef _WIN32
#include "naab/js_executor_adapter.h"
#include "naab/cpp_executor_adapter.h"
#endif
#include "naab/resource_limits.h"
#include "naab/limits.h"
#include "naab/array_growth.h"
#include <cerrno>
#include <climits>
#include <cmath>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <chrono>
#include <unordered_set>
#include <utility>
#include <naab/safe_math.h>
#include "naab/thread_vm.h"
#include "naab/safe_fs.h"
#include "naab/contract_expr.h"
#include <nlohmann/json.hpp>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace naab {
namespace vm {

// A215: the float branch of + - * / used to need only ONE double operand and
// read the other with asInt(), which on a string, list, dict or null is the
// value's handle, not a number: "a" * 2.5 was 20 and [1] - 1.5 was 33.5, exit
// 0. Both operands must be numbers (a bool is already an int by then); any
// other pair falls through to the type error the int path raises.
static inline bool bothNumbers(const interpreter::NaabVal& a, const interpreter::NaabVal& b) {
    return (a.isInt() || a.isDouble()) && (b.isInt() || b.isDouble());
}

// A39(a): the hint goes under the message convention's "Help:" heading, so
// the display sanitizer reads it as the engine's own text and leaves its
// example code alone (it printed `let msg = <redacted> + name + "!"`).
static std::string withHelpHeading(const std::string& hint) {
    const size_t a = hint.find_first_not_of('\n');
    if (a == std::string::npos) return "";
    return "\n  Help:\n" + hint.substr(a);
}

// ============================================================================
// Chunk
// ============================================================================

int Chunk::addConstant(interpreter::NaabVal value) {
    constants.push_back(std::move(value));
    return static_cast<int>(constants.size()) - 1;
}

void Chunk::emit(uint32_t instruction, int line) {
    code.push_back(instruction);
    // Run-length encode line info: only add if line changed
    if (lines.empty() || lines.back().line != line) {
        lines.push_back({static_cast<int>(code.size()) - 1, line});
    }
}

int Chunk::emitJump(OpCode op, int line) {
    // Emit jump with placeholder arg (will be patched)
    emit(encodeWide(op, 0xFFFFFF), line);
    return static_cast<int>(code.size()) - 1;
}

void Chunk::patchJump(int offset) {
    // Calculate jump distance: from instruction AFTER the jump to current position
    int jump = static_cast<int>(code.size()) - offset - 1;
    if (jump > 0xFFFFFF) {
        // This shouldn't happen for reasonable programs
        throw std::runtime_error("Jump offset too large");
    }
    // Preserve opcode, replace arg
    uint32_t op_bits = code[static_cast<size_t>(offset)] & 0xFF000000;
    code[static_cast<size_t>(offset)] = op_bits | (static_cast<uint32_t>(jump) & 0x00FFFFFF);
}

int Chunk::getLine(int offset) const {
    // Binary search through run-length encoded lines
    int result = 0;
    for (const auto& info : lines) {
        if (info.offset <= offset) {
            result = info.line;
        } else {
            break;
        }
    }
    return result;
}

// ============================================================================
// Behavioural sequence detection for one stdlib call
// ============================================================================
//
// Every VM route that calls a stdlib function -- OP_CALL_METHOD and the
// zero-argument member route in OP_GET_MEMBER -- runs these two, so the
// pre-execution check and the record after the call read ONE classification
// (include/naab/bsd_stdlib_events.h). They were two hand-written name lists in
// OP_CALL_METHOD that disagreed, and the member route had neither.

namespace {

// Sets a flag for the length of one call and puts the outer value back on the
// way out, thrown or returned: a callback can make its own stdlib call, and a
// NAAb catch can take a throw from inside one (A120(a)).
struct CallbackArgTaintScope {
    bool& slot;
    bool saved;
    CallbackArgTaintScope(bool& s, bool v) : slot(s), saved(s) { slot = v; }
    ~CallbackArgTaintScope() { slot = saved; }
    CallbackArgTaintScope(const CallbackArgTaintScope&) = delete;
    CallbackArgTaintScope& operator=(const CallbackArgTaintScope&) = delete;
};

// The classification is shared with the tree-walker:
// include/naab/bsd_stdlib_call.h (B11).
bool bsdEnabled(governance::GovernanceEngine* gov) {
    return governance::bsdStdlibEnabled(gov);
}
std::string bsdPreCheck(governance::GovernanceEngine* gov, const std::string& mod,
                        const std::string& method, const std::string& first_arg,
                        const std::string& file, int line) {
    if (!governance::bsdStdlibEnabled(gov)) return "";
    auto ev = governance::bsdStdlibPreCheckEvent(mod, method, first_arg);
    if (!ev) return "";
    return gov->checkPreExecution(ev->type, ev->detail, file, line);
}
void bsdRecord(governance::GovernanceEngine* gov, const std::string& mod,
               const std::string& method, const std::string& first_arg,
               const std::string& file, int line) {
    if (!governance::bsdStdlibEnabled(gov)) return;
    auto ev = governance::bsdStdlibRecordEvent(mod, method, first_arg);
    if (!ev) return;
    gov->emitEvent(ev->type, ev->detail, file, line);
}

// A value foreign code returned, through checkForeignResult(): the output cap
// (limits.data.output_size, per-language max_output_size) and the format
// (restrictions.polyglot_output). "" or the refusal (a HARD one throws from
// enforce()). Both used to exist in the tree-walker only, so on the VM they
// did nothing (A18, A52).
std::string foreignResultError(governance::GovernanceEngine* gov, const std::string& language,
                               const interpreter::NaabVal& result, int line = 0) {
    if (!gov || !gov->isActive()) return "";
    return gov->checkForeignResult(language, result, line);
}

}  // namespace

// ============================================================================
// VM
// ============================================================================

VM::VM()
    : stack_(std::make_unique<interpreter::NaabVal[]>(STACK_MAX))
    , stack_top_(stack_.get())
    , taint_stack_(std::make_unique<bool[]>(STACK_MAX))
    , taint_top_(taint_stack_.get())
    , frames_(std::make_unique<CallFrame[]>(FRAMES_MAX))
    , gc_detector_(std::make_unique<interpreter::CycleDetector>())  // V-RT-008
{
    // F46: debug.env/stack/snapshot/trace read the VM running on their thread
    // (stdlib cannot name the class). Registered ONCE per process: a VM is
    // built on every async fn's worker thread, and writing the hooks from
    // each constructor raced with those threads' own reads (ThreadSanitizer,
    // CI on b7c18a91). The pointers are atomics as well (debug_impl.cpp).
    static const bool debug_hooks_registered = [] {
        stdlib::DebugModule::setVMDebugHooks(
            [](void* vm) { return static_cast<VM*>(vm)->debugStack(); },
            [](void* vm) { return static_cast<VM*>(vm)->debugScope(); });
        // Bundle 23 PR 2: agent.run_shape's clause and fn: actor calls.
        naab::shape::setVMHooks(
            [](void* vm, const std::string& shape_name, const std::string& text,
               const std::map<std::string, std::string>& scope) {
                return static_cast<VM*>(vm)->evalShapeClause(shape_name, text, scope);
            },
            [](void* vm, const std::string& name, const std::string& arg_json, bool arg_tainted) {
                return static_cast<VM*>(vm)->callShapeFunction(name, arg_json, arg_tainted);
            },
            [](void* vm) { return static_cast<VM*>(vm)->entry_function_ != nullptr; },
            [](void* vm) { return static_cast<VM*>(vm)->callback_args_tainted_; });
        return true;
    }();
    (void)debug_hooks_registered;
    std::memset(taint_stack_.get(), 0, STACK_MAX * sizeof(bool));
}

VM::~VM() {
    // shared_ptr handles cleanup — just break the linked list to avoid deep recursion
    open_upvalues_.reset();
}

interpreter::NaabVal VM::execute(CompiledFunction* main_fn) {
    // Set up the initial call frame
    frame_count_ = 0;
    stack_top_ = stack_.get();
    taint_top_ = taint_stack_.get();
    run_depth_ = 0;

    // Wrap main function in a closure for uniform handling
    main_closure_ = std::make_shared<VMClosure>(main_fn, std::vector<std::shared_ptr<ObjUpvalue>>{});
    // Bundle 23 PR 2: the entry program, which a shape's clauses and fn:
    // actors were compiled with (a module's VM runs "<module>").
    entry_function_ = (main_fn && main_fn->name == "<script>") ? main_fn : nullptr;

    // Push the main function as first stack slot
    push(interpreter::NaabVal::makeNull());  // Placeholder for function slot

    CallFrame* frame = &frames_[frame_count_++];
    frame->function = main_fn;
    frame->names = globals_.get();
    frame->closure = main_closure_.get();
    frame->ip = main_fn->chunk.code.data();
    frame->slots = stack_.get();
    frame->handler_count = 0;
    frame->source_file = main_fn->source_file;

    // Register built-in functions as globals
    static const char* builtins[] = {
        "print", "println", "len", "type", "typeof", "range",
        "int", "float", "string", "bool", "gc_collect", "__slice"
    };
    for (auto name : builtins) {
        setGlobal(name, interpreter::NaabVal::makeString(
            std::string("__builtin__:") + name));
    }

    // Register stdlib prelude modules (same as tree-walker's auto-import)
    // Skip names that conflict with builtins (string is both a module and a function)
    for (auto mod : naab::stdlib::kVmPreludeModules) {   // naab/stdlib_prelude.h
        // Don't overwrite block imports injected via setGlobal()
        auto it = globals_->find(mod);
        if (it != globals_->end() && it->second->value.isBlock()) continue;
        setGlobal(mod, interpreter::NaabVal::makeString(
            std::string("__stdlib_module__:") + mod));
    }

    // Wire up function evaluator for array.map_fn/filter_fn/reduce_fn callbacks
    wireArrayEvaluator();

    // Pre-execution governance: fire pre_check hook, validate scope patterns, require main block
    if (governance_ && governance_->isActive() && module_loading_depth_ == 0) {
        governance_->fireHook(governance_->getRules().hooks.pre_check, {
            {"file", current_file_}
        });

        // Collect function names from globals for scope validation
        std::vector<std::string> func_names;
        for (auto& [gname, slot] : *globals_) {
            if (slot->value.isVMClosure()) {
                func_names.push_back(gname);
            }
        }
        governance_->validateScopePatterns(func_names);

        // requirements.main_block. The compiler records whether the source had
        // a main {} block; the old test here (main chunk <= 1 instruction) was
        // never true, so the requirement did nothing on the default engine.
        governance_->checkMainBlockRequired(main_fn->has_main_block);
    }

    auto result = run();

    // --contract-search: the definitions ran (main was not compiled); now the
    // cases call the program's functions (Bundle 11).
    if (contract_search_ && module_loading_depth_ == 0) {
        runContractSearchCases();
    }

    // Post-execution governance: flush advisories, print summary, write reports
    if (governance_ && governance_->isActive() && module_loading_depth_ == 0) {
        governance_->flushGroupedAdvisories();
        governance_->runGovernanceVoice();

        if (governance_verbose_) {
            std::string summary = governance_->formatSummary();
            if (!summary.empty()) {
                fprintf(stderr, "\n%s\n", summary.c_str());
            }
        } else {
            std::string oneline = governance_->formatSummaryOneLine();
            if (!oneline.empty()) {
                fprintf(stderr, "\n%s\n", oneline.c_str());
            }
        }
        governance_->writeReports();

        // Fire post_check and on_complete hooks (only reachable on clean completion)
        governance_->fireHook(governance_->getRules().hooks.post_check, {
            {"file", current_file_},
            {"status", governance::g_governance_hard_block ? "blocked" : "passed"}
        });
        governance_->fireHook(governance_->getRules().hooks.on_complete, {
            {"file", current_file_},
            {"status", "passed"}
        });
    }

    return result;
}

interpreter::NaabVal VM::callBuiltinFunction(const std::string& name, int argc,
                                             interpreter::NaabVal* args) {
    if (name == "print" || name == "println") {
        std::ostream& out = stdlib::ioOutputStream();
        for (int i = 0; i < argc; i++) {
            if (i > 0) out << " ";
            out << args[i].toString();
        }
        out << std::endl;
        return interpreter::NaabVal::makeNull();
    }
    if (name == "len") {
        if (argc != 1) runtimeError("len() requires exactly 1 argument");
        if (args[0].isString())
            return interpreter::NaabVal::makeInt(static_cast<int>(args[0].asString().length()));
        if (args[0].isList())
            return interpreter::NaabVal::makeInt(static_cast<int>(args[0].asList().size()));
        if (args[0].isDict())
            return interpreter::NaabVal::makeInt(static_cast<int>(args[0].asDict().size()));
        return interpreter::NaabVal::makeInt(0);
    }
    if (name == "type") {
        if (argc != 1) runtimeError("type() requires exactly 1 argument");
        return interpreter::NaabVal::makeString(args[0].getTypeName());
    }
    if (name == "typeof") {
        if (argc != 1) runtimeError("typeof() requires exactly 1 argument");
        return interpreter::NaabVal::makeString(args[0].getTypeName());
    }
    if (name == "int") {
        if (argc != 1) runtimeError("int() takes exactly 1 argument");
        if (args[0].isString()) {
            try {
                double d = std::stod(args[0].asString());
                if (std::isnan(d)) return interpreter::NaabVal::makeInt(0);
                if (d >= static_cast<double>(INT_MAX)) return interpreter::NaabVal::makeInt(INT_MAX);
                if (d <= static_cast<double>(INT_MIN)) return interpreter::NaabVal::makeInt(INT_MIN);
                return interpreter::NaabVal::makeInt(static_cast<int>(d));
            } catch (const governance::GovernanceHardError&) {
                throw;
            } catch (const std::exception&) {
                runtimeError("int() cannot convert \"%s\" to int", args[0].asString().c_str());
            }
        }
        return interpreter::NaabVal::makeInt(args[0].toInt());
    }
    if (name == "float") {
        if (argc != 1) runtimeError("float() takes exactly 1 argument");
        if (args[0].isString()) {
            try {
                return interpreter::NaabVal::makeDouble(std::stod(args[0].asString()));
            } catch (const governance::GovernanceHardError&) {
                throw;
            } catch (const std::exception&) {
                runtimeError("float() cannot convert \"%s\" to float", args[0].asString().c_str());
            }
        }
        return interpreter::NaabVal::makeDouble(args[0].toFloat());
    }
    if (name == "string") {
        if (argc != 1) runtimeError("string() takes exactly 1 argument");
        return interpreter::NaabVal::makeString(args[0].toString());
    }
    if (name == "bool") {
        if (argc != 1) runtimeError("bool() takes exactly 1 argument");
        return interpreter::NaabVal::makeBool(args[0].toBool());
    }
    if (name == "range") {
        if (argc < 1 || argc > 3) runtimeError("range() takes 1-3 arguments");
        int start = 0, end = 0, step = 1;
        if (argc == 1) {
            end = args[0].isInt() ? args[0].asInt() : naab::math::safeDoubleToInt(args[0].asDouble());
        } else {
            start = args[0].isInt() ? args[0].asInt() : naab::math::safeDoubleToInt(args[0].asDouble());
            end = args[1].isInt() ? args[1].asInt() : naab::math::safeDoubleToInt(args[1].asDouble());
        }
        if (argc == 3) {
            step = args[2].isInt() ? args[2].asInt() : naab::math::safeDoubleToInt(args[2].asDouble());
        }
        if (step == 0) runtimeError("range() step cannot be zero");
        // Count first, in 64 bits, and check the size before building the list
        // (D10): range() used to build it before any check, and `i += step` in
        // int could overflow past INT_MAX.
        int64_t count = 0;
        if (step > 0 && end > start)
            count = (static_cast<int64_t>(end) - start + step - 1) / step;
        else if (step < 0 && end < start)
            count = (static_cast<int64_t>(start) - end - static_cast<int64_t>(step) - 1)
                    / -static_cast<int64_t>(step);
        {
            std::string gerr = naab::checkArrayGrowth(governance_, static_cast<size_t>(count));
            if (!gerr.empty()) runtimeError("%s", gerr.c_str());
        }
        std::vector<interpreter::NaabVal> result;
        result.reserve(static_cast<size_t>(count));
        for (int64_t k = 0; k < count; k++)
            result.push_back(interpreter::NaabVal::makeInt(static_cast<int>(start + k * step)));
        return interpreter::NaabVal::makeList(std::move(result));
    }
    if (name == "__slice") {
        if (argc != 3) runtimeError("__slice() takes exactly 3 arguments");
        int start = args[1].isInt() ? args[1].asInt() : naab::math::safeDoubleToInt(args[1].asDouble());
        int end_val = args[2].isInt() ? args[2].asInt() : naab::math::safeDoubleToInt(args[2].asDouble());
        if (args[0].isList()) {
            auto& list = args[0].asList();
            int len = static_cast<int>(list.size());
            if (start < 0) start += len;
            if (end_val < 0) end_val += len;
            if (start < 0) start = 0;
            if (end_val > len) end_val = len;
            std::vector<interpreter::NaabVal> result;
            for (int i = start; i < end_val; i++)
                result.push_back(list[i]);
            return interpreter::NaabVal::makeList(std::move(result));
        }
        if (args[0].isString()) {
            const std::string& s = args[0].asString();
            int len = static_cast<int>(s.size());
            if (start < 0) start += len;
            if (end_val < 0) end_val += len;
            if (start < 0) start = 0;
            if (end_val > len) end_val = len;
            if (end_val < start) end_val = start;
            return interpreter::NaabVal::makeString(s.substr(start, end_val - start));
        }
        runtimeError("__slice() requires a list or string");
    }
    if (name == "gc_collect") {
        // V-RT-008: collect VM stack values and globals as GC roots
        if (gc_detector_ && gc_threshold_ > 0) {
            gc_detector_->detectAndCollect(nullptr, gcRoots(), {});
        }
        return interpreter::NaabVal::makeNull();
    }
    // Targeted hints for commonly misused function names
    if (name == "parseInt" || name == "parseFloat" || name == "Number") {
        runtimeError("Unknown function '%s'\n\n"
                     "  Use NAAb type conversion functions:\n"
                     "    int(\"42\")     // instead of parseInt(\"42\")\n"
                     "    float(\"3.14\") // instead of parseFloat(\"3.14\")\n", name.c_str());
    }
    if (name == "toString" || name == "str") {
        runtimeError("Unknown function '%s'\n\n"
                     "  Use NAAb type conversion:\n"
                     "    string(42)    // instead of toString(42)\n", name.c_str());
    }
    if (name == "sleep") {
        runtimeError("Unknown function 'sleep'\n\n"
                     "  'sleep' is in the time module, not a global function:\n"
                     "    import time\n"
                     "    time.sleep(1.0)  // sleep for 1 second\n");
    }
    if (name == "exit") {
        runtimeError("Unknown function 'exit'\n\n"
                     "  NAAb has no exit() function.\n"
                     "  To stop: return from functions, or let main block end.\n");
    }
    if (name == "error") {
        runtimeError("Unknown function 'error'\n\n"
                     "  To print errors: print(\"ERROR: something went wrong\")\n"
                     "  To throw an error: throw \"something went wrong\"\n");
    }
    if (name == "keys" || name == "values") {
        runtimeError("Unknown function '%s'\n\n"
                     "  '%s' is a method on dicts, not a global function:\n"
                     "    myDict.%s()  // correct\n", name.c_str(), name.c_str(), name.c_str());
    }
    if (name == "push" || name == "append" || name == "pop") {
        runtimeError("Unknown function '%s'\n\n"
                     "  '%s' is a method on arrays, not a global function:\n"
                     "    myArray.%s(item)  // correct\n", name.c_str(), name.c_str(), name.c_str());
    }
    if (name == "forEach") {
        runtimeError("Unknown function 'forEach'\n\n"
                     "  NAAb uses for-in loops instead of forEach:\n"
                     "    for item in myArray { print(item) }\n");
    }
    if (name == "map" || name == "filter" || name == "reduce") {
        runtimeError("Unknown function '%s'\n\n"
                     "  NAAb has array.%s_fn (NOT a global function):\n"
                     "    array.map_fn(arr, fn(x) { return x * 2 })\n"
                     "    array.filter_fn(arr, fn(x) { return x > 5 })\n"
                     "    array.reduce_fn(arr, fn(acc, x) { return acc + x }, 0)\n", name.c_str(), name.c_str());
    }
    runtimeError("Unknown built-in function '%s'\n\n"
                 "  Common builtins: print, len, type, typeof, int, float, string, bool\n"
                 "  For stdlib functions, use module.function() (e.g., array.push())\n", name.c_str());
}

// ============================================================================
// Polyglot Helpers (standalone — no Interpreter dependency)
// ============================================================================

static std::string buildVarDeclarations(const std::string& language,
    const std::vector<std::string>& var_names,
    const std::vector<interpreter::NaabVal>& var_vals) {
    std::string decls;
    for (size_t i = 0; i < var_names.size() && i < var_vals.size(); i++) {
        const std::string serialized = naab::poly::literal(var_vals[i], language);
        if (language == "python") {
            decls += var_names[i] + " = " + serialized + "\n";
        } else if (language == "shell" || language == "sh" || language == "bash") {
            decls += "export " + var_names[i] + "=" + serialized + "\n";
        } else if (language == "javascript" || language == "js") {
            decls += "const " + var_names[i] + " = " + serialized + ";\n";
        } else if (language == "go") {
            bool is_complex = var_vals[i].isList() || var_vals[i].isDict();
            decls += (is_complex ? "var " : "const ") + var_names[i] + " = " + serialized + "\n";
        } else if (language == "rust") {
            decls += "let " + var_names[i] + " = " + serialized + ";\n";
        } else if (language == "nim") {
            decls += "var " + var_names[i] + " = " + serialized + "\n";
        } else if (language == "cpp" || language == "c++") {
            decls += "const auto " + var_names[i] + " = " + serialized + ";\n";
        } else if (language == "ruby") {
            decls += var_names[i] + " = " + serialized + "\n";
        } else if (language == "php") {
            // A PHP variable is written with its sigil (A128); the opener is
            // placed by naab::poly::injectPhpBindings().
            decls += "$" + var_names[i] + " = " + serialized + ";\n";
        } else {
            decls += "let " + var_names[i] + " = " + serialized + ";\n";
        }
    }
    return decls;
}

static std::string stripCommonIndent(const std::string& raw_code) {
    std::vector<std::string> lines;
    std::istringstream stream(raw_code);
    std::string line;
    while (std::getline(stream, line)) lines.push_back(line);

    size_t min_indent = std::string::npos;
    for (auto& l : lines) {
        if (l.empty() || l.find_first_not_of(" \t") == std::string::npos) continue;
        size_t indent = l.find_first_not_of(" \t");
        if (indent < min_indent) min_indent = indent;
    }

    std::string result;
    for (auto& l : lines) {
        if (l.empty() || l.find_first_not_of(" \t") == std::string::npos)
            result += "\n";
        else if (min_indent != std::string::npos && l.length() > min_indent)
            result += l.substr(min_indent) + "\n";
        else
            result += l + "\n";
    }
    return result;
}

static std::string injectAfterHeaders(const std::string& decls, const std::string& code,
                                       const std::string& language) {
    if (language == "php") return naab::poly::injectPhpBindings(decls, code);
    if (language == "go") {
        // Go: inject after import block or package line
        auto pos = code.find("import");
        if (pos != std::string::npos) {
            // Find end of import block
            auto paren = code.find('(', pos);
            if (paren != std::string::npos) {
                auto close = code.find(')', paren);
                if (close != std::string::npos) {
                    auto nl = code.find('\n', close);
                    if (nl != std::string::npos) {
                        return code.substr(0, nl + 1) + decls + code.substr(nl + 1);
                    }
                }
            }
            auto nl = code.find('\n', pos);
            if (nl != std::string::npos)
                return code.substr(0, nl + 1) + decls + code.substr(nl + 1);
        }
        auto pkg = code.find("package ");
        if (pkg != std::string::npos) {
            auto nl = code.find('\n', pkg);
            if (nl != std::string::npos)
                return code.substr(0, nl + 1) + decls + code.substr(nl + 1);
        }
    }
    return decls + code;
}

size_t VM::gcCollectionsRun() const {
    return gc_detector_ ? gc_detector_->getCollectionsRun() : 0;
}
size_t VM::gcCollectionsDeferred() const {
    return gc_detector_ ? gc_detector_->getCollectionsDeferred() : 0;
}
size_t VM::gcValuesCollected() const {
    return gc_detector_ ? gc_detector_->getTotalCollected() : 0;
}

void VM::wireArrayEvaluator() {
    if (!stdlib_) return;
    auto array_module = stdlib_->getModule("array");
    if (!array_module) return;
    auto* array_mod = dynamic_cast<stdlib::ArrayModule*>(array_module.get());
    if (!array_mod) return;
    array_mod->setFunctionEvaluator(
        [this](interpreter::NaabVal fn,
               const std::vector<interpreter::NaabVal>& args) -> interpreter::NaabVal {
            return this->callNaabFunction(fn, args, callback_args_tainted_);
        }
    );
}

bool VM::currentCheckLocation(const void* self, std::string& file, int& line,
                              std::string& function) {
    const VM* vm = static_cast<const VM*>(self);
    if (vm->frame_count_ <= 0) return false;
    const CallFrame& f = vm->frames_[vm->frame_count_ - 1];
    if (!f.function || !f.ip) return false;
    // The frame's ip has already moved past the instruction being executed;
    // an instruction is one 32-bit word.
    long off = static_cast<long>(f.ip - f.function->chunk.code.data()) - 1;
    if (off < 0) return false;
    line = f.function->chunk.getLine(static_cast<int>(off));
    if (line <= 0) return false;
    file = f.source_file.empty() ? vm->current_file_ : f.source_file;
    function = (f.function->name == "<script>") ? std::string() : f.function->name;
    return true;
}

interpreter::NaabVal VM::run() {
    // A92: this VM is executing on this thread until run() returns or throws,
    // so no other engine's collector may sweep while it holds values (a
    // re-entered run() for a callback on the same thread changes nothing).
    interpreter::EngineActivation gc_activation(gc_detector_.get());
    // A93: NAAb code on this thread runs on this VM until run() returns, so a
    // tool an agent call here starts runs nested on it (naab/thread_vm.h).
    runtime::RunningVMScope running_vm(this);
    // A171: a check with no explicit location is located at this VM's current
    // instruction while it runs here; a nested run() stacks and restores.
    governance::ScopedCheckLocationProvider check_location(this, &VM::currentCheckLocation);
    CallFrame* frame = &frames_[frame_count_ - 1];
    // Handlers below this index belong to frames outside this invocation:
    // when run() is re-entered for a callback, the native caller sits on the
    // C++ stack between them and us, so only handlers pushed here may catch
    // here (A41). The top-level run() starts at 0 and sees every handler.
    const size_t handler_floor = exception_handlers_.size();

#define READ_INSTR() (*frame->ip++)
#define CURRENT_CHUNK() (frame->function->chunk)
#define READ_CONSTANT(idx) \
    (static_cast<size_t>(idx) < CURRENT_CHUNK().constants.size() \
        ? CURRENT_CHUNK().constants[idx] \
        : (runtimeError("Invalid constant index %d (pool size %d)", \
            static_cast<int>(idx), static_cast<int>(CURRENT_CHUNK().constants.size())), \
           interpreter::NaabVal::makeNull()))

// V-VM-002: Defense-in-depth guard for constant-pool string reads.
// Compiler always stores strings via identifierConstant() → makeString(),
// but this catches constant pool corruption or future compiler bugs.
#define READ_CONSTANT_STRING(idx) \
    ([&]() -> const std::string& { \
        const auto& _rc_val = READ_CONSTANT(idx); \
        if (!_rc_val.isString()) { \
            runtimeError("Internal error: Expected string constant at index %d, got %s", \
                static_cast<int>(idx), _rc_val.getTypeName().c_str()); \
        } \
        return _rc_val.asString(); \
    }())

    // Debugger check — extracted to lambda so computed goto DISPATCH macro stays small
    auto debugCheck = [&]() {
        if (debugger_ && debugger_->isActive()) {
            int ip_offset = static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1;
            int line = CURRENT_CHUNK().getLine(ip_offset);
            if (line != last_debug_line_) {
                last_debug_line_ = line;
                std::string loc = (frame->source_file.empty() ? current_file_ : frame->source_file)
                    + ":" + std::to_string(line);
                debugger_->shouldBreak(loc);
            }
        }
    };

// Computed goto dispatch for GCC/Clang — eliminates branch prediction overhead
#if defined(__GNUC__) || defined(__clang__)
#define USE_COMPUTED_GOTO
#endif

#ifdef USE_COMPUTED_GOTO
    // Dispatch table: 81 entries, one per opcode. Unimplemented opcodes → vm_default.
    static void* dispatch_table[] = {
        &&vm_OP_CONST, &&vm_OP_NULL, &&vm_OP_TRUE, &&vm_OP_FALSE,        // 0-3
        &&vm_OP_POP, &&vm_OP_POPN, &&vm_OP_DUP, &&vm_OP_SWAP,           // 4-7
        &&vm_OP_ADD, &&vm_OP_SUB, &&vm_OP_MUL, &&vm_OP_DIV,             // 8-11
        &&vm_OP_MOD, &&vm_OP_NEG, &&vm_OP_NOT, &&vm_OP_EQ,              // 12-15
        &&vm_OP_NE, &&vm_OP_LT, &&vm_OP_LE, &&vm_OP_GT,                // 16-19
        &&vm_OP_GE, &&vm_OP_IN,                                          // 20-21
        &&vm_OP_GET_LOCAL, &&vm_OP_SET_LOCAL,                             // 22-23
        &&vm_OP_GET_UPVALUE, &&vm_OP_SET_UPVALUE,                        // 24-25
        &&vm_OP_GET_GLOBAL, &&vm_OP_SET_GLOBAL,                          // 26-27
        &&vm_OP_DEFINE_GLOBAL, &&vm_default,                              // 28-29 (29=GET_QUALIFIED stub)
        &&vm_OP_JUMP, &&vm_OP_JUMP_BACK,                                 // 30-31
        &&vm_OP_JUMP_IF_FALSE, &&vm_OP_JUMP_IF_TRUE, &&vm_OP_JUMP_IF_NULL, // 32-34
        &&vm_OP_CALL, &&vm_OP_CALL_METHOD,                               // 35-36
        &&vm_OP_RETURN, &&vm_OP_RETURN_NULL,                              // 37-38
        &&vm_OP_CLOSURE, &&vm_OP_CLOSE_UPVALUE,                          // 39-40
        &&vm_OP_LIST, &&vm_OP_DICT,                                       // 41-42
        &&vm_OP_GET_INDEX, &&vm_OP_SET_INDEX,                             // 43-44
        &&vm_OP_GET_MEMBER, &&vm_OP_SET_MEMBER,                           // 45-46
        &&vm_OP_RANGE,                                                     // 47
        &&vm_OP_STRUCT_NEW, &&vm_OP_STRUCT_INIT_FIELD, &&vm_OP_COPY_VALUE, // 48-50
        &&vm_OP_GET_ITER, &&vm_OP_ITER_NEXT,                              // 51-52
        &&vm_STUB_NOP, &&vm_STUB_NOP,                                      // 53-54 (DESTRUCTURE — compiler uses GET_INDEX)
        &&vm_OP_IMPORT, &&vm_OP_IMPORT_NAME,                              // 55-56
        &&vm_OP_IMPORT_WILDCARD, &&vm_OP_EXPORT_NAME,                     // 57-58
        &&vm_OP_TRY_BEGIN, &&vm_OP_TRY_END, &&vm_OP_THROW,               // 59-61
        &&vm_STUB_NOP, &&vm_OP_FINALLY_BEGIN, &&vm_OP_FINALLY_END,        // 62-64 (CATCH_BEGIN — compiler inlines)
        &&vm_OP_POLYGLOT,                                                  // 65
        &&vm_STUB_NOP, &&vm_OP_GOV_TAINT_MARK, &&vm_OP_GOV_TAINT_CLEAR, &&vm_OP_GOV_TAINT_CHECK_ASSIGN, // 66-69: GOV_CHECK_FUNC(stub/TODO), TAINT_MARK, TAINT_CLEAR, TAINT_CHECK_ASSIGN
        &&vm_STUB_NOP, &&vm_STUB_NOP, &&vm_STUB_NOP, &&vm_STUB_NOP,      // 70-73 (GOV — handled at AST level)
        &&vm_OP_YIELD, &&vm_OP_AWAIT,                                     // 74-75
        &&vm_STUB_NOP, &&vm_STUB_NOP,                                     // 76-77 (MAKE_GEN/ASYNC — reserved)
        &&vm_OP_RUNTIME_START, &&vm_STUB_NOP,                              // 78-79 (RUNTIME_START, EXEC via CALL_METHOD)
        &&vm_OP_ARG_PASSED,                                                // 80
        &&vm_OP_CONTRACT_ENTRY,                                            // 81
        &&vm_OP_COND_TAINT,                                                // 82
        &&vm_OP_TAINT_OF,                                                  // 83
        &&vm_OP_RANGE_ITER, &&vm_OP_RANGE_NEXT,                           // 84-85 (A66)
        &&vm_OP_CHECK_TYPE,                                                // 86 (A310)
        &&vm_OP_TRUNCATE, &&vm_OP_CHECK_RETURN,                            // 87-88 (A351)
    };

    #define VM_CASE(opcode) vm_##opcode
    #define VM_NEXT() do { \
        if (naab::security::ResourceLimiter::isTimeoutTriggered()) { \
            runtimeError("Execution timeout: script exceeded the configured time limit"); \
        } \
        instruction = READ_INSTR(); \
        op = decodeOp(instruction); \
        arg = decodeArg(instruction); \
        debugCheck(); \
        goto *dispatch_table[static_cast<uint8_t>(op)]; \
    } while(0)
    #define VM_DEFAULT vm_default
#else
    #define VM_CASE(opcode) case OpCode::opcode
    #define VM_NEXT() break
    #define VM_DEFAULT default
#endif

    uint32_t instruction;
    OpCode op;
    uint32_t arg;

    for (;;) {
      try {
#ifdef USE_COMPUTED_GOTO
        VM_NEXT();  // Initial dispatch (and re-dispatch after exception handling)
#else
        if (naab::security::ResourceLimiter::isTimeoutTriggered()) {
            runtimeError("Execution timeout: script exceeded the configured time limit");
        }
        instruction = READ_INSTR();
        op = decodeOp(instruction);
        arg = decodeArg(instruction);
        debugCheck();

        switch (op) {
#endif
            VM_CASE(OP_CONST): {
                push(READ_CONSTANT(arg));
            }
                VM_NEXT();

            VM_CASE(OP_NULL): {
                push(interpreter::NaabVal::makeNull());
            }
                VM_NEXT();

            VM_CASE(OP_TRUE): {
                push(interpreter::NaabVal::makeBool(true));
            }
                VM_NEXT();

            VM_CASE(OP_ARG_PASSED): {
                // Did this call pass parameter `arg`? A function's prologue asks
                // before filling a missing parameter with its default.
                push(interpreter::NaabVal::makeBool(frame->argc > static_cast<int>(arg)));
            }
                VM_NEXT();

            VM_CASE(OP_COND_TAINT): {
                // Conditions count (Bundle 12, the owner's decision): the value
                // of an if or a match is tainted when what decided it was.
                // The compiler's walk sees a condition whose taint it can name;
                // this carries one only the runtime knows (a callback's result).
                if (arg == 0) {
                    cond_taint_.push_back(governance_ && peekTaint(0) ? 1 : 0);
                } else if (arg == 1) {
                    if (!cond_taint_.empty() && governance_ && peekTaint(0)) cond_taint_.back() = 1;
                } else {
                    bool c = false;
                    if (!cond_taint_.empty()) { c = cond_taint_.back() != 0; cond_taint_.pop_back(); }
                    if (c && governance_) peekTaint(0) = true;
                }
            }
                VM_NEXT();

            VM_CASE(OP_TAINT_OF): {
                // debug.is_tainted("x") for a local or upvalue (F35): the
                // value's own taint, the one every sink check reads.
                const bool t = governance_ && peekTaint(0);
                pop();
                push(interpreter::NaabVal::makeBool(t));
            }
                VM_NEXT();

            VM_CASE(OP_CONTRACT_ENTRY): {
                // contracts.<fn>.requires / ensures (Bundle 11). The compiler
                // emits this after the default prologue of a function with a
                // clause, so the arguments are the ones the body will see.
                if (governance_ && governance_->isActive()) {
                    CompiledFunction* cfn = frame->function;
                    const int fi = frame_count_ - 1;
                    std::vector<interpreter::NaabVal> entry_args(
                        frame->slots + 1, frame->slots + 1 + cfn->max_arity);
                    if (!cfn->contract_requires.empty()) {
                        int cline = CURRENT_CHUNK().getLine(
                            static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                        evalContractClauses(cfn, false, entry_args, nullptr, cline,
                            frame->source_file.empty() ? current_file_ : frame->source_file, fi);
                        frame = &frames_[frame_count_ - 1];
                    }
                    if (!cfn->contract_ensures.empty()) {
                        // ensures reads the arguments as they were on entry:
                        // the body may reassign a parameter or change a list.
                        for (auto& a : entry_args) {
                            if (a.isList() || a.isDict()) a = a.deepCopy();
                        }
                        frame->contract_args =
                            std::make_shared<std::vector<interpreter::NaabVal>>(std::move(entry_args));
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_FALSE): {
                push(interpreter::NaabVal::makeBool(false));
            }
                VM_NEXT();

            VM_CASE(OP_POP): {
                pop();
                // V13-S7 fix: Consume stale lastReturnWasTainted flag when discarding
                // expression result. Without this, builtin taint source calls as ExprStmt
                // (e.g., env.get("SECRET")) leak the flag to the next OP_CALL_METHOD
                // via the else-if at line 1844.
                if (governance_ && governance_->isActive()) {
                    governance_->setLastReturnTainted(false);
                }
            }
                VM_NEXT();

            VM_CASE(OP_POPN): {
                uint8_t n = decodeA(instruction);
                // Release each value properly (prevents handle leaks)
                for (uint8_t i = 0; i < n; i++) {
                    pop();
                }
            }
                VM_NEXT();

            VM_CASE(OP_DUP): {
                bool t = peekTaint(0);
                push(peek(0));
                peekTaint(0) = t;
            }
                VM_NEXT();

            VM_CASE(OP_SWAP): {
                bool ta = peekTaint(0), tb = peekTaint(1);
                interpreter::NaabVal a = pop();
                interpreter::NaabVal b = pop();
                push(std::move(a));
                push(std::move(b));
                peekTaint(0) = tb;
                peekTaint(1) = ta;
            }
                VM_NEXT();

            VM_CASE(OP_COPY_VALUE): {
                // Deep copy TOS if it's a list or dict (value semantics)
                interpreter::NaabVal& top = peek(0);
                if (top.isList() || top.isDict()) {
                    top = top.deepCopy();
                }
                // Other types: no-op (ints, strings, bools are value types)
            }
                VM_NEXT();

            // Arithmetic
            VM_CASE(OP_ADD): {
                // Fast path: int + int — direct bits_ manipulation, no pop/push overhead
                interpreter::NaabVal& b_ref = *(stack_top_ - 1);
                interpreter::NaabVal& a_ref = *(stack_top_ - 2);
                if ((a_ref.bits_ & interpreter::NaabVal::TAG_MASK) == interpreter::NaabVal::TAG_INT &&
                    (b_ref.bits_ & interpreter::NaabVal::TAG_MASK) == interpreter::NaabVal::TAG_INT) {
                    int32_t ai = static_cast<int32_t>(static_cast<uint32_t>(a_ref.bits_));
                    int32_t bi = static_cast<int32_t>(static_cast<uint32_t>(b_ref.bits_));
                    // Overflow check
                    if ((bi > 0 && ai > INT32_MAX - bi) || (bi < 0 && ai < INT32_MIN - bi)) {
                        runtimeError("Math error: Integer overflow in addition\n\n"
                            "  Expression: %d + %d\n"
                            "  INT_MAX: %d, INT_MIN: %d\n\n"
                            "  Help:\n"
                            "  - Use float for larger numbers: %d.0 + %d.0\n",
                            ai, bi, INT32_MAX, INT32_MIN, ai, bi);
                    }
                    uint32_t ru; int32_t ri = ai + bi;
                    std::memcpy(&ru, &ri, sizeof(ru));
                    bool ta_f = *(taint_top_ - 2), tb_f = *(taint_top_ - 1);
                    bool combined_t = ta_f || tb_f;
                    // Lineage: inherit from tainted operand to result slot
                    if (combined_t && !taint_lineage_map_.empty()) {
                        size_t a_off = static_cast<size_t>((stack_top_ - 2) - stack_.get());
                        size_t b_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        auto lit = taint_lineage_map_.find(ta_f ? a_off : b_off);
                        if (lit == taint_lineage_map_.end()) lit = taint_lineage_map_.find(tb_f ? b_off : a_off);
                        if (lit != taint_lineage_map_.end()) taint_lineage_map_[a_off] = lit->second;
                        taint_lineage_map_.erase(b_off);
                    }
                    a_ref.bits_ = interpreter::NaabVal::TAG_INT | static_cast<uint64_t>(ru);
                    stack_top_--;
                    taint_top_--;
                    *(taint_top_ - 1) = combined_t;
                } else {
                bool tb = peekTaint(0), ta = peekTaint(1);
                // Capture offsets before pop for lineage propagation
                size_t a_off_slow = static_cast<size_t>((stack_top_ - 2) - stack_.get());
                size_t b_off_slow = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in arithmetic, matching the
                // tree-walker; string concat still formats bools as text
                if (!a.isString() && !b.isString()) {
                    if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                    if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                }
                if ((a.isString() || b.isString()) && (a.isFuture() || b.isFuture())) {
                    // An un-awaited async fn call: its display text is not its
                    // value. `-`, `*` and `/` already refuse a future; `+`
                    // formatted it into the string and went on (A230).
                    runtimeError("Type error: Cannot add a future to a string\n\n"
                        "  A call to an async fn returns a future; its value is\n"
                        "  available after await.\n\n"
                        "  Help:\n"
                        "  - Await the call before using its value\n\n"
                        "  Example:\n"
                        "    x Wrong: \"A=\" + f()\n"
                        "    v Right: \"A=\" + await f()\n");
                }
                if (a.isString() || b.isString()) {
                    // String concatenation with auto-coercion (must be before double check)
                    // The same MAX_STRING_LENGTH cap that guards string REPETITION
                    // twelve lines below applies here. It did not, so `s = s + s`
                    // in a loop grew without bound: a 38MB path built that way took
                    // a governance check ~17 minutes to decide (linear, ~26us/byte
                    // -- slow, not superlinear), which is a verdict nobody waits for.
                    // Fixed cap, deliberately NOT the configurable
                    // limits.data.string_length: that key is intentionally inert and
                    // test_inert_limits.sh LD-01 asserts it warns as unenforced.
                    size_t cat_total = a.toString().size() + b.toString().size();
                    if (cat_total > naab::limits::MAX_STRING_LENGTH)
                        runtimeError("String concatenation too large: %zu bytes exceeds limit", cat_total);
                    push(interpreter::NaabVal::makeString(a.toString() + b.toString()));
                    allocation_count_++;
                } else if (a.isInt() && b.isInt()) {
                    int32_t av = static_cast<int32_t>(a.asInt()), bv = static_cast<int32_t>(b.asInt());
                    // Overflow check
                    if ((bv > 0 && av > INT32_MAX - bv) ||
                        (bv < 0 && av < INT32_MIN - bv)) {
                        runtimeError("Math error: Integer overflow in addition\n\n"
                            "  Expression: %d + %d\n"
                            "  Help: Use float for larger numbers: %d.0 + %d.0\n",
                            av, bv, av, bv);
                    }
                    push(interpreter::NaabVal::makeInt(av + bv));
                } else if ((a.isDouble() || b.isDouble()) && bothNumbers(a, b)) {   // A215
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    push(interpreter::NaabVal::makeDouble(av + bv));
                } else if (a.isList() && b.isList()) {
                    auto result = a.asListConst();
                    auto& blist = b.asListConst();
                    // limits.array_size applies here too. It was wired into list
                    // literals, ranges and spreads but NOT concatenation, so
                    // `a = a + a` in a loop grew without bound: measured with the
                    // limit set to 1000, a literal of 1500 blocked (exit 3) while
                    // doubling to ~33M elements ran until bad_alloc. Both engines
                    // had the same gap, so differential testing could not see it.
                    size_t combined = result.size() + blist.size();
                    {
                        // limits.data.array_size (list concatenation); the
                        // helper skips the configured limit for `mode: "off"`.
                        std::string gerr = naab::checkArrayGrowth(governance_, combined);
                        if (!gerr.empty()) runtimeError("%s", gerr.c_str());
                    }
                    result.insert(result.end(), blist.begin(), blist.end());
                    push(interpreter::NaabVal::makeList(std::move(result)));
                } else {
                    runtimeError("Type error: Cannot add %s and %s",
                                 a.getTypeName().c_str(), b.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
                // Lineage: inherit from tainted operand to result
                if ((ta || tb) && !taint_lineage_map_.empty()) {
                    size_t res_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(ta ? a_off_slow : b_off_slow);
                    if (lit == taint_lineage_map_.end()) lit = taint_lineage_map_.find(tb ? b_off_slow : a_off_slow);
                    if (lit != taint_lineage_map_.end()) taint_lineage_map_[res_off] = lit->second;
                    taint_lineage_map_.erase(b_off_slow);
                    if (a_off_slow != res_off) taint_lineage_map_.erase(a_off_slow);
                }
                } // end slow path else
            }
                VM_NEXT();

            VM_CASE(OP_SUB): {
                // Fast path: int - int
                interpreter::NaabVal& b_ref = *(stack_top_ - 1);
                interpreter::NaabVal& a_ref = *(stack_top_ - 2);
                if ((a_ref.bits_ & interpreter::NaabVal::TAG_MASK) == interpreter::NaabVal::TAG_INT &&
                    (b_ref.bits_ & interpreter::NaabVal::TAG_MASK) == interpreter::NaabVal::TAG_INT) {
                    int32_t ai = static_cast<int32_t>(static_cast<uint32_t>(a_ref.bits_));
                    int32_t bi = static_cast<int32_t>(static_cast<uint32_t>(b_ref.bits_));
                    // Overflow check
                    if ((bi < 0 && ai > INT32_MAX + bi) || (bi > 0 && ai < INT32_MIN + bi)) {
                        runtimeError("Math error: Integer overflow in subtraction\n\n"
                            "  Expression: %d - %d\n"
                            "  Help: Use float for larger numbers: %d.0 - %d.0\n",
                            ai, bi, ai, bi);
                    }
                    uint32_t ru; int32_t ri = ai - bi;
                    std::memcpy(&ru, &ri, sizeof(ru));
                    bool ta_f = *(taint_top_ - 2), tb_f = *(taint_top_ - 1);
                    bool combined_t = ta_f || tb_f;
                    a_ref.bits_ = interpreter::NaabVal::TAG_INT | static_cast<uint64_t>(ru);
                    stack_top_--;
                    taint_top_--;
                    *(taint_top_ - 1) = combined_t;
                    // Lineage propagation (fast path)
                    if (combined_t && !taint_lineage_map_.empty()) {
                        size_t a_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        size_t b_off = a_off + 1;
                        auto lit = taint_lineage_map_.find(ta_f ? a_off : b_off);
                        if (lit == taint_lineage_map_.end()) lit = taint_lineage_map_.find(tb_f ? b_off : a_off);
                        if (lit != taint_lineage_map_.end()) taint_lineage_map_[a_off] = lit->second;
                        taint_lineage_map_.erase(b_off);
                    }
                } else {
                bool tb = peekTaint(0), ta = peekTaint(1);
                size_t b_off_slow = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                size_t a_off_slow = static_cast<size_t>((stack_top_ - 2) - stack_.get());
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in arithmetic, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                if (a.isInt() && b.isInt()) {
                    int32_t av = static_cast<int32_t>(a.asInt()), bv = static_cast<int32_t>(b.asInt());
                    if ((bv < 0 && av > INT32_MAX + bv) || (bv > 0 && av < INT32_MIN + bv)) {
                        runtimeError("Math error: Integer overflow in subtraction\n\n"
                            "  Expression: %d - %d\n"
                            "  Help: Use float for larger numbers: %d.0 - %d.0\n",
                            av, bv, av, bv);
                    }
                    push(interpreter::NaabVal::makeInt(av - bv));
                } else if ((a.isDouble() || b.isDouble()) && bothNumbers(a, b)) {   // A215
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    push(interpreter::NaabVal::makeDouble(av - bv));
                } else {
                    runtimeError("Type error: Cannot subtract %s from %s",
                                 b.getTypeName().c_str(), a.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
                // Lineage propagation (slow path)
                if ((ta || tb) && !taint_lineage_map_.empty()) {
                    size_t res_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(ta ? a_off_slow : b_off_slow);
                    if (lit == taint_lineage_map_.end()) lit = taint_lineage_map_.find(tb ? b_off_slow : a_off_slow);
                    if (lit != taint_lineage_map_.end()) taint_lineage_map_[res_off] = lit->second;
                    taint_lineage_map_.erase(b_off_slow);
                    if (a_off_slow != res_off) taint_lineage_map_.erase(a_off_slow);
                }
                } // end slow path
            }
                VM_NEXT();

            VM_CASE(OP_MUL): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                size_t b_off_mul = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                size_t a_off_mul = static_cast<size_t>((stack_top_ - 2) - stack_.get());
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in arithmetic, matching the
                // tree-walker; string repetition counts stay int-only
                if (!a.isString() && !b.isString()) {
                    if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                    if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                }
                if (a.isInt() && b.isInt()) {
                    int32_t av = static_cast<int32_t>(a.asInt()), bv = static_cast<int32_t>(b.asInt());
                    // Overflow check using 64-bit multiplication
                    int64_t result64 = static_cast<int64_t>(av) * static_cast<int64_t>(bv);
                    if (result64 > INT32_MAX || result64 < INT32_MIN) {
                        runtimeError("Math error: Integer overflow in multiplication\n\n"
                            "  Expression: %d * %d\n"
                            "  Help: Use float for larger numbers: %d.0 * %d.0\n",
                            av, bv, av, bv);
                    }
                    push(interpreter::NaabVal::makeInt(static_cast<int32_t>(result64)));
                } else if ((a.isDouble() || b.isDouble()) && bothNumbers(a, b)) {   // A215
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    push(interpreter::NaabVal::makeDouble(av * bv));
                } else if (a.isString() && b.isInt()) {
                    // String repetition: "abc" * 3 -> "abcabcabc"
                    std::string result;
                    int64_t count = b.asInt();
                    if (count > 0) {
                        const std::string& s = a.asString();
                        size_t total = s.size() * static_cast<size_t>(count);
                        if (total > naab::limits::MAX_STRING_LENGTH)
                            runtimeError("String repetition too large: %zu bytes exceeds limit", total);
                        result.reserve(total);
                        for (int64_t i = 0; i < count; i++) result += s;
                    }
                    push(interpreter::NaabVal::makeString(std::move(result)));
                } else if (a.isInt() && b.isString()) {
                    // 3 * "abc" -> "abcabcabc"
                    std::string result;
                    int64_t count = a.asInt();
                    if (count > 0) {
                        const std::string& s = b.asString();
                        size_t total = s.size() * static_cast<size_t>(count);
                        if (total > naab::limits::MAX_STRING_LENGTH)
                            runtimeError("String repetition too large: %zu bytes exceeds limit", total);
                        result.reserve(total);
                        for (int64_t i = 0; i < count; i++) result += s;
                    }
                    push(interpreter::NaabVal::makeString(std::move(result)));
                } else {
                    runtimeError("Type error: Cannot multiply %s and %s",
                                 a.getTypeName().c_str(), b.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
                if ((ta || tb) && !taint_lineage_map_.empty()) {
                    size_t res_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(ta ? a_off_mul : b_off_mul);
                    if (lit == taint_lineage_map_.end()) lit = taint_lineage_map_.find(tb ? b_off_mul : a_off_mul);
                    if (lit != taint_lineage_map_.end()) taint_lineage_map_[res_off] = lit->second;
                    taint_lineage_map_.erase(b_off_mul);
                    if (a_off_mul != res_off) taint_lineage_map_.erase(a_off_mul);
                }
            }
                VM_NEXT();

            VM_CASE(OP_DIV): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                size_t b_off_div = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                size_t a_off_div = static_cast<size_t>((stack_top_ - 2) - stack_.get());
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in arithmetic, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                if (a.isInt() && b.isInt()) {
                    if (b.asInt() == 0) runtimeError("Division by zero");
                    // Division always produces a double, matching the tree-walker
                    push(interpreter::NaabVal::makeDouble(
                        static_cast<double>(a.asInt()) / static_cast<double>(b.asInt())));
                } else if ((a.isDouble() || b.isDouble()) && bothNumbers(a, b)) {   // A215
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    if (bv == 0.0) runtimeError("Division by zero");
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    push(interpreter::NaabVal::makeDouble(av / bv));
                } else {
                    runtimeError("Type error: Cannot divide %s by %s",
                                 a.getTypeName().c_str(), b.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
                if ((ta || tb) && !taint_lineage_map_.empty()) {
                    size_t res_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(ta ? a_off_div : b_off_div);
                    if (lit == taint_lineage_map_.end()) lit = taint_lineage_map_.find(tb ? b_off_div : a_off_div);
                    if (lit != taint_lineage_map_.end()) taint_lineage_map_[res_off] = lit->second;
                    taint_lineage_map_.erase(b_off_div);
                    if (a_off_div != res_off) taint_lineage_map_.erase(a_off_div);
                }
            }
                VM_NEXT();

            VM_CASE(OP_MOD): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                size_t b_off_mod = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                size_t a_off_mod = static_cast<size_t>((stack_top_ - 2) - stack_.get());
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in arithmetic, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                if (a.isInt() && b.isInt()) {
                    if (b.asInt() == 0) runtimeError("Modulo by zero");
                    int64_t ma = a.asInt(), mb = b.asInt();
                    // INT_MIN % -1 is UB in C++; the truncated-mod result is 0
                    push(interpreter::NaabVal::makeInt(
                        (mb == -1) ? 0 : (ma % mb)));
                } else {
                    runtimeError("Type error: Modulo requires integers");
                }
                peekTaint(0) = ta || tb;
                if ((ta || tb) && !taint_lineage_map_.empty()) {
                    size_t res_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(ta ? a_off_mod : b_off_mod);
                    if (lit == taint_lineage_map_.end()) lit = taint_lineage_map_.find(tb ? b_off_mod : a_off_mod);
                    if (lit != taint_lineage_map_.end()) taint_lineage_map_[res_off] = lit->second;
                    taint_lineage_map_.erase(b_off_mod);
                    if (a_off_mod != res_off) taint_lineage_map_.erase(a_off_mod);
                }
            }
                VM_NEXT();

            VM_CASE(OP_NEG): {
                bool t = peekTaint(0);
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in arithmetic, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (a.isInt()) {
                    int32_t av = static_cast<int32_t>(a.asInt());
                    if (av == INT32_MIN) {
                        runtimeError("Math error: Integer overflow in negation\n\n"
                            "  Expression: -(%d)\n"
                            "  -INT_MIN cannot be represented as a 32-bit integer\n"
                            "  Help: Use float: -(%d.0)\n",
                            av, av);
                    }
                    push(interpreter::NaabVal::makeInt(-av));
                } else if (a.isDouble()) {
                    push(interpreter::NaabVal::makeDouble(-a.asDouble()));
                } else {
                    runtimeError("Type error: Cannot negate %s", a.getTypeName().c_str());
                }
                peekTaint(0) = t;
            }
                VM_NEXT();

            VM_CASE(OP_NOT): {
                bool t = peekTaint(0);
                interpreter::NaabVal a = pop();
                push(interpreter::NaabVal::makeBool(!a.toBool()));
                peekTaint(0) = t;
            }
                VM_NEXT();

            // Comparison
            VM_CASE(OP_EQ): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                bool eq = interpreter::valuesEqual(a, b);  // naab/value_equality.h (A72)
                push(interpreter::NaabVal::makeBool(eq));
                peekTaint(0) = ta || tb;
            }
                VM_NEXT();

            VM_CASE(OP_NE): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                bool eq = interpreter::valuesEqual(a, b);  // naab/value_equality.h (A72)
                push(interpreter::NaabVal::makeBool(!eq));
                peekTaint(0) = ta || tb;
            }
                VM_NEXT();

            VM_CASE(OP_LT): {
                // Fast path: int < int
                interpreter::NaabVal& b_ref = *(stack_top_ - 1);
                interpreter::NaabVal& a_ref = *(stack_top_ - 2);
                if ((a_ref.bits_ & interpreter::NaabVal::TAG_MASK) == interpreter::NaabVal::TAG_INT &&
                    (b_ref.bits_ & interpreter::NaabVal::TAG_MASK) == interpreter::NaabVal::TAG_INT) {
                    int32_t ai = static_cast<int32_t>(static_cast<uint32_t>(a_ref.bits_));
                    int32_t bi = static_cast<int32_t>(static_cast<uint32_t>(b_ref.bits_));
                    bool combined_t = *(taint_top_ - 2) || *(taint_top_ - 1);
                    a_ref.bits_ = interpreter::NaabVal::TAG_BOOL | (ai < bi ? 1ULL : 0ULL);
                    stack_top_--;
                    taint_top_--;
                    *(taint_top_ - 1) = combined_t;
                } else {
                bool tb = peekTaint(0), ta = peekTaint(1);
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in ordering comparisons, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                if (a.isInt() && b.isInt()) {
                    push(interpreter::NaabVal::makeBool(a.asInt() < b.asInt()));
                } else if ((a.isInt() || a.isDouble()) && (b.isInt() || b.isDouble())) {
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    push(interpreter::NaabVal::makeBool(av < bv));
                } else if (a.isString() && b.isString()) {
                    push(interpreter::NaabVal::makeBool(a.asString() < b.asString()));
                } else {
                    runtimeError("Type error: Cannot compare %s < %s",
                                 a.getTypeName().c_str(), b.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
                } // end slow path
            }
                VM_NEXT();

            VM_CASE(OP_LE): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in ordering comparisons, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                if (a.isInt() && b.isInt()) {
                    push(interpreter::NaabVal::makeBool(a.asInt() <= b.asInt()));
                } else if ((a.isInt() || a.isDouble()) && (b.isInt() || b.isDouble())) {
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    push(interpreter::NaabVal::makeBool(av <= bv));
                } else if (a.isString() && b.isString()) {
                    push(interpreter::NaabVal::makeBool(a.asString() <= b.asString()));
                } else {
                    runtimeError("Type error: Cannot compare %s <= %s",
                                 a.getTypeName().c_str(), b.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
            }
                VM_NEXT();

            VM_CASE(OP_GT): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in ordering comparisons, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                if (a.isInt() && b.isInt()) {
                    push(interpreter::NaabVal::makeBool(a.asInt() > b.asInt()));
                } else if ((a.isInt() || a.isDouble()) && (b.isInt() || b.isDouble())) {
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    push(interpreter::NaabVal::makeBool(av > bv));
                } else if (a.isString() && b.isString()) {
                    push(interpreter::NaabVal::makeBool(a.asString() > b.asString()));
                } else {
                    runtimeError("Type error: Cannot compare %s > %s",
                                 a.getTypeName().c_str(), b.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
            }
                VM_NEXT();

            VM_CASE(OP_GE): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                interpreter::NaabVal b = pop();
                interpreter::NaabVal a = pop();
                // Bool is numeric (1/0) in ordering comparisons, matching the tree-walker
                if (a.isBool()) a = interpreter::NaabVal::makeInt(a.asBool() ? 1 : 0);
                if (b.isBool()) b = interpreter::NaabVal::makeInt(b.asBool() ? 1 : 0);
                if (a.isInt() && b.isInt()) {
                    push(interpreter::NaabVal::makeBool(a.asInt() >= b.asInt()));
                } else if ((a.isInt() || a.isDouble()) && (b.isInt() || b.isDouble())) {
                    double av = a.isDouble() ? a.asDouble() : static_cast<double>(a.asInt());
                    double bv = b.isDouble() ? b.asDouble() : static_cast<double>(b.asInt());
                    push(interpreter::NaabVal::makeBool(av >= bv));
                } else if (a.isString() && b.isString()) {
                    push(interpreter::NaabVal::makeBool(a.asString() >= b.asString()));
                } else {
                    runtimeError("Type error: Cannot compare %s >= %s",
                                 a.getTypeName().c_str(), b.getTypeName().c_str());
                }
                peekTaint(0) = ta || tb;
            }
                VM_NEXT();

            VM_CASE(OP_IN): {
                bool tb = peekTaint(0), ta = peekTaint(1);
                interpreter::NaabVal container = pop();
                interpreter::NaabVal item = pop();
                if (container.isList()) {
                    bool found = false;
                    for (auto& elem : container.asList()) {
                        // Type-aware equality matching OP_EQ semantics
                        bool eq = false;
                        if (elem.isNull() && item.isNull()) {
                            eq = true;
                        } else if (elem.isNull() || item.isNull()) {
                            eq = false;
                        } else if (elem.isBool() && item.isBool()) {
                            eq = elem.toBool() == item.toBool();
                        } else if ((elem.isInt() || elem.isDouble()) && (item.isInt() || item.isDouble())) {
                            eq = elem.toFloat() == item.toFloat();
                        } else if (elem.isString() && item.isString()) {
                            eq = elem.toString() == item.toString();
                        }
                        if (eq) { found = true; break; }
                    }
                    push(interpreter::NaabVal::makeBool(found));
                } else if (container.isDict()) {
                    push(interpreter::NaabVal::makeBool(container.asDict().count(item.toString()) > 0));
                } else if (container.isString()) {
                    push(interpreter::NaabVal::makeBool(
                        container.asString().find(item.toString()) != std::string::npos));
                } else {
                    runtimeError("Type error: 'in' requires a list, dict, or string on the right side");
                }
                peekTaint(0) = ta || tb;
            }
                VM_NEXT();

            // Variable access
            VM_CASE(OP_GET_LOCAL): {
                // Local's taint is at the same offset in the taint stack
                size_t slot_offset = static_cast<size_t>(frame->slots - stack_.get()) + arg;
                push(frame->slots[arg]);
                peekTaint(0) = taint_stack_[slot_offset] || containerTainted(frame->slots[arg]);
                // Lineage: copy from local slot to TOS
                if (peekTaint(0) && !taint_lineage_map_.empty()) {
                    auto lit = taint_lineage_map_.find(slot_offset);
                    if (lit != taint_lineage_map_.end()) {
                        size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        taint_lineage_map_[tos] = lit->second;
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_SET_LOCAL): {
                frame->slots[arg] = peek(0);
                // Copy taint to local's position
                size_t slot_offset = static_cast<size_t>(frame->slots - stack_.get()) + arg;
                taint_stack_[slot_offset] = peekTaint(0);
                // Copy lineage from TOS to local slot
                if (peekTaint(0) && !taint_lineage_map_.empty()) {
                    size_t tos_offset = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(tos_offset);
                    if (lit != taint_lineage_map_.end()) {
                        taint_lineage_map_[slot_offset] = lit->second;
                    }
                } else {
                    taint_lineage_map_.erase(slot_offset);
                }
            }
                VM_NEXT();

            VM_CASE(OP_GET_UPVALUE): {
                auto& upvalue = frame->closure->upvalues[arg];
                if (upvalue->is_open) {
                    push(*upvalue->location);
                    // Get taint from the upvalue's stack position
                    size_t uv_offset = static_cast<size_t>(upvalue->location - stack_.get());
                    peekTaint(0) = taint_stack_[uv_offset] || containerTainted(*upvalue->location);
                    // Copy lineage from upvalue's stack slot to TOS
                    if (peekTaint(0) && !taint_lineage_map_.empty()) {
                        auto lit = taint_lineage_map_.find(uv_offset);
                        if (lit != taint_lineage_map_.end()) {
                            size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                            taint_lineage_map_[tos] = lit->second;
                        }
                    }
                } else {
                    push(upvalue->closed);
                    peekTaint(0) = upvalue->tainted;
                    // Copy lineage from closed upvalue to TOS
                    if (upvalue->tainted && !upvalue->lineage_func.empty()) {
                        size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        taint_lineage_map_[tos] = {upvalue->lineage_func, upvalue->lineage_arg, "", 0};
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_SET_UPVALUE): {
                auto& upvalue = frame->closure->upvalues[arg];
                if (upvalue->is_open) {
                    *upvalue->location = peek(0);
                    size_t uv_offset = static_cast<size_t>(upvalue->location - stack_.get());
                    taint_stack_[uv_offset] = peekTaint(0);
                    // Copy lineage from TOS to upvalue's stack slot
                    if (peekTaint(0) && !taint_lineage_map_.empty()) {
                        size_t tos_offset = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        auto lit = taint_lineage_map_.find(tos_offset);
                        if (lit != taint_lineage_map_.end()) {
                            taint_lineage_map_[uv_offset] = lit->second;
                        }
                    } else {
                        taint_lineage_map_.erase(uv_offset);
                    }
                } else {
                    upvalue->closed = peek(0);
                    upvalue->tainted = peekTaint(0);
                    // Store lineage in closed upvalue
                    if (peekTaint(0) && !taint_lineage_map_.empty()) {
                        size_t tos_offset = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        auto lit = taint_lineage_map_.find(tos_offset);
                        if (lit != taint_lineage_map_.end()) {
                            upvalue->lineage_func = lit->second.source_func;
                            upvalue->lineage_arg = lit->second.source_arg;
                        }
                    } else {
                        upvalue->lineage_func.clear();
                        upvalue->lineage_arg.clear();
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_GET_GLOBAL): {
                const std::string& name = READ_CONSTANT_STRING(arg);
                GlobalSlot* slot = findGlobal(frame, name);
                if (!slot) {
                    std::string helper = withHelpHeading(getVariableHelper(name));
                    if (helper.empty()) {
                        runtimeError("Undefined variable '%s'", name.c_str());
                    } else {
                        runtimeError("Undefined variable '%s'\n%s", name.c_str(), helper.c_str());
                    }
                }
                if (!module_private_functions_.empty()) {
                    refusePrivateModuleRead(name, slot->value, frame);  // A216
                }
                push(slot->value);
                if (governance_ && governance_->isActive()) {
                    bool tainted = slot->tainted || containerTainted(slot->value);
                    peekTaint(0) = tainted;
                    // Restore lineage from governance engine's per-variable metadata
                    if (tainted && governance_->getRules().taint_tracking.lineage) {
                        auto meta = governance_->getTaintLineage(name);
                        if (meta) {
                            size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                            taint_lineage_map_[tos] = {meta->origin_function, meta->origin_argument,
                                meta->source_file, meta->source_line};
                        }
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_SET_GLOBAL): {
                const std::string& name = READ_CONSTANT_STRING(arg);
                GlobalSlot* slot = findGlobal(frame, name);
                if (!slot) {
                    std::string helper = withHelpHeading(getVariableHelper(name));
                    if (helper.empty()) {
                        runtimeError("Undefined variable '%s'", name.c_str());
                    } else {
                        runtimeError("Undefined variable '%s'\n%s", name.c_str(), helper.c_str());
                    }
                }
                // A244: a global holding the declared function of the same
                // name is that declaration; replacing it would route every
                // later call of the name to other code. The compiler refuses
                // the assignments it can see; this is the rest -- a module's
                // function merged in by name, an async VM's copied globals.
                if (slot->value.isVMClosure()) {
                    const auto& held = slot->value.asVMClosureConst();
                    if (held && held->function &&
                        naab::lang::holdsDeclarationOf(held->function->name, name)) {
                        runtimeError("%s", naab::lang::functionRebindError(name).c_str());
                    }
                }
                // A246: a constant -- a module's `export const` -- is bound
                // once; an importer's assignment by name reached the module's
                // own (they share the slot), so the module read the new value.
                if (slot->is_const) {
                    runtimeError("%s", naab::lang::constRebindError(name).c_str());
                }
                slot->value = peek(0);
                slot->tainted = peekTaint(0);
                if (governance_ && governance_->isActive()) {
                    if (peekTaint(0)) {
                        int gov_line = CURRENT_CHUNK().getLine(
                            static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                        std::string origin_func = governance_->lastTaintSource();
                        std::string origin_arg;
                        // Prefer lineage map (more precise) over lastTaintSource
                        if (!taint_lineage_map_.empty()) {
                            size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                            auto lit = taint_lineage_map_.find(tos);
                            if (lit != taint_lineage_map_.end()) {
                                origin_func = lit->second.source_func;
                                origin_arg = lit->second.source_arg;
                            }
                        }
                        governance_->markTainted(name, origin_func, origin_arg,
                            current_file_, gov_line);
                    } else {
                        governance_->clearTaint(name);
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_DEFINE_GLOBAL): {
                const std::string& name = READ_CONSTANT_STRING(arg);
                bool t = peekTaint(0);
                // Capture lineage before pop destroys the stack slot
                std::string origin_func_dg;
                std::string origin_arg_dg;
                if (t && !taint_lineage_map_.empty()) {
                    size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(tos);
                    if (lit != taint_lineage_map_.end()) {
                        origin_func_dg = lit->second.source_func;
                        origin_arg_dg = lit->second.source_arg;
                    }
                }
                interpreter::NaabVal defined = pop();
                own_names_.insert(name);
                GlobalSlot* slot = nullptr;
                if (last_import_ && imported_name_ == name) {
                    // `import {name} from ...`: the module's own slot, so a
                    // change the module makes to it is seen here.
                    auto from = last_import_->names->find(name);
                    if (from != last_import_->names->end()) {
                        (*frame->names)[name] = from->second;
                        slot = from->second.get();
                        slot->tainted = slot->tainted || t;
                    }
                }
                imported_name_.clear();
                if (!slot) {
                    slot = &bindGlobal(*frame->names, name, std::move(defined));
                    slot->tainted = t;
                }
                if (frame->function->const_globals.count(name)) slot->is_const = true;  // A246
                if (governance_ && governance_->isActive()) {
                    if (t) {
                        int gov_line = CURRENT_CHUNK().getLine(
                            static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                        if (origin_func_dg.empty()) origin_func_dg = governance_->lastTaintSource();
                        governance_->markTainted(name, origin_func_dg, origin_arg_dg,
                            current_file_, gov_line);
                    } else {
                        governance_->clearTaint(name);
                    }
                }
            }
                VM_NEXT();

            // Control flow
            VM_CASE(OP_JUMP): {
                frame->ip += arg;
            }
                VM_NEXT();

            VM_CASE(OP_JUMP_BACK): {
                frame->ip -= arg;
                // Governance: check loop iteration limits
                if (governance_ && governance_->isActive()) {
                    uint32_t* target = frame->ip;
                    int& count = loop_iter_counts_[target];
                    count++;
                    std::string err = governance_->checkLoopIterations(static_cast<size_t>(count));
                    if (!err.empty()) runtimeError("%s", err.c_str());
                }
                // V-RT-008: periodic GC at loop back-edges to reclaim cycle garbage
                if (gc_detector_ && gc_threshold_ > 0 &&
                    ++gc_instruction_count_ >= gc_threshold_) {
                    gc_instruction_count_ = 0;
                    gc_detector_->detectAndCollect(nullptr, gcRoots(), {});
                }
            }
                VM_NEXT();

            VM_CASE(OP_JUMP_IF_FALSE): {
                // Peek — does NOT pop. Caller must emit OP_POP if needed.
                if (!peek(0).toBool()) {
                    frame->ip += arg;
                }
            }
                VM_NEXT();

            VM_CASE(OP_JUMP_IF_TRUE): {
                // Peek — does NOT pop. Caller must emit OP_POP if needed.
                if (peek(0).toBool()) {
                    frame->ip += arg;
                }
            }
                VM_NEXT();

            VM_CASE(OP_JUMP_IF_NULL): {
                bool t = peekTaint(0);
                interpreter::NaabVal val = pop();
                if (val.isNull()) {
                    frame->ip += arg;
                } else {
                    // Not null — push it back (it was consumed for the check)
                    push(std::move(val));
                    peekTaint(0) = t;
                }
            }
                VM_NEXT();

            VM_CASE(OP_RETURN): {
                // A310: the declared return type, the rule the tree-walker
                // applies (naab/declared_type.h). A generator's return ends it.
                if (frame->function->declared_types && !frame->function->is_generator) {
                    std::string terr = ::naab::types::returnTypeError(
                        peek(0), frame->function->return_type, frame->function->name);
                    if (!terr.empty()) runtimeError("%s", terr.c_str());
                }
                // Debugger/Profiler: end of function
                if (debugger_ && debugger_->isActive()) debugger_->popFrame();
                if (profile_) {
                    profiling::Profiler::instance().endFunction(
                        frame->function->name.empty() ? "<anonymous>" : frame->function->name);
                }

                // Governance: track return taint + check function contract.
                // A call's result is tainted when an argument was (the rule
                // both static walks apply); a configured sanitizer's is not.
                bool return_tainted = peekTaint(0) || (governance_ && frame->args_tainted);
                if (return_tainted && governance_ && governance_->isActive()) {
                    const std::string& fn_name = frame->function->name;
                    if (!fn_name.empty() && governance_->isSanitizer(fn_name)) return_tainted = false;
                }
                if (governance_ && governance_->isActive()) {
                    // The output contract and ensures, through the helper
                    // OP_RETURN_NULL shares (A114). Before the taint flag: an
                    // ensures clause is NAAb code, and its own return would
                    // overwrite this return's flag.
                    if (!frame->function->name.empty()) {
                        int line = CURRENT_CHUNK().getLine(
                            static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                        interpreter::NaabVal returned = peek(0);
                        checkReturnContracts(frame, returned, line, /*explicit_value=*/true);
                        frame = &frames_[frame_count_ - 1];
                    }
                    governance_->setLastReturnTainted(return_tainted);
                }

                interpreter::NaabVal result = pop();
                closeUpvalues(frame->slots);
                // Pop exception handlers belonging to this frame (e.g., return inside try block)
                {
                    int fi = frame_count_ - 1;
                    while (!exception_handlers_.empty() &&
                           exception_handlers_.back().frame_index == fi) {
                        exception_handlers_.pop_back();
                    }
                }
                frame_count_--;
                if (frame_count_ <= stop_frame_count_) {
                    // Capture return value lineage before eviction
                    VmTaintOrigin saved_lineage;
                    bool has_saved_lineage = false;
                    if (return_tainted && !taint_lineage_map_.empty()) {
                        size_t ret_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        auto lit = taint_lineage_map_.find(ret_off);
                        if (lit != taint_lineage_map_.end()) {
                            saved_lineage = lit->second;
                            has_saved_lineage = true;
                        }
                    }
                    // Clear stale slots to release handles
                    interpreter::NaabVal* old_top = stack_top_;
                    stack_top_ = frame->slots;
                    for (auto* p = stack_top_; p < old_top; p++)
                        *p = interpreter::NaabVal();
                    // Evict stale lineage entries for reclaimed stack slots
                    if (!taint_lineage_map_.empty()) {
                        size_t new_top = static_cast<size_t>(stack_top_ - stack_.get());
                        for (auto it = taint_lineage_map_.begin(); it != taint_lineage_map_.end(); ) {
                            if (it->first >= new_top) it = taint_lineage_map_.erase(it);
                            else ++it;
                        }
                    }
                    syncTaintTop();
                    push(result);
                    // Sanitizer functions clear taint on their return value
                    if (return_tainted && governance_ && governance_->isActive()) {
                        const std::string& fn_name = frame->function->name;
                        if (!fn_name.empty() && governance_->isSanitizer(fn_name)) {
                            return_tainted = false;
                        }
                    }
                    peekTaint(0) = return_tainted;
                    // Restore lineage to the return value's new position
                    if (return_tainted && governance_) {
                        size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        if (has_saved_lineage) {
                            taint_lineage_map_[tos] = saved_lineage;
                        } else if (!governance_->lastTaintSource().empty()) {
                            taint_lineage_map_[tos] = {governance_->lastTaintSource(), "",
                                current_file_, 0};
                        }
                    }
                    return result;
                }
                // Capture return value lineage before eviction
                VmTaintOrigin saved_lineage;
                bool has_saved_lineage = false;
                if (return_tainted && !taint_lineage_map_.empty()) {
                    size_t ret_off = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    auto lit = taint_lineage_map_.find(ret_off);
                    if (lit != taint_lineage_map_.end()) {
                        saved_lineage = lit->second;
                        has_saved_lineage = true;
                    }
                }
                {
                    // Clear stale slots to release handles
                    interpreter::NaabVal* old_top = stack_top_;
                    stack_top_ = frame->slots;
                    for (auto* p = stack_top_; p < old_top; p++)
                        *p = interpreter::NaabVal();
                    // Evict stale lineage entries for reclaimed stack slots
                    if (!taint_lineage_map_.empty()) {
                        size_t new_top = static_cast<size_t>(stack_top_ - stack_.get());
                        for (auto it = taint_lineage_map_.begin(); it != taint_lineage_map_.end(); ) {
                            if (it->first >= new_top) it = taint_lineage_map_.erase(it);
                            else ++it;
                        }
                    }
                }
                syncTaintTop();
                push(std::move(result));
                peekTaint(0) = return_tainted;
                // Restore lineage to the return value's new position
                if (return_tainted && governance_) {
                    size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                    if (has_saved_lineage) {
                        taint_lineage_map_[tos] = saved_lineage;
                    } else if (!governance_->lastTaintSource().empty()) {
                        taint_lineage_map_[tos] = {governance_->lastTaintSource(), "",
                            current_file_, 0};
                    }
                }
                frame = &frames_[frame_count_ - 1];
            }
                VM_NEXT();

            VM_CASE(OP_RETURN_NULL): {
                // A310: a bare `return` or falling off the end returns null,
                // which a non-nullable declared return type refuses.
                if (frame->function->declared_types && !frame->function->is_generator) {
                    std::string terr = ::naab::types::returnTypeError(
                        interpreter::NaabVal::makeNull(), frame->function->return_type,
                        frame->function->name);
                    if (!terr.empty()) runtimeError("%s", terr.c_str());
                }
                // Debugger/Profiler: end of function
                if (debugger_ && debugger_->isActive()) debugger_->popFrame();
                if (profile_) {
                    profiling::Profiler::instance().endFunction(
                        frame->function->name.empty() ? "<anonymous>" : frame->function->name);
                }

                // Governance: the output contract and ensures for a null
                // return -- a bare `return` or falling off the end. Only the
                // explicit return checked them, so return_not_null and the
                // rest never saw these (A114). Then clear the return taint.
                // A null returned from a call given tainted arguments is
                // tainted as any other result is (see OP_RETURN).
                bool null_tainted = false;
                if (governance_ && governance_->isActive()) {
                    if (!frame->function->name.empty()) {
                        int line = CURRENT_CHUNK().getLine(
                            static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                        checkReturnContracts(frame, interpreter::NaabVal::makeNull(), line,
                                             /*explicit_value=*/false);
                        frame = &frames_[frame_count_ - 1];
                    }
                    null_tainted = frame->args_tainted &&
                        !(!frame->function->name.empty() && governance_->isSanitizer(frame->function->name));
                    governance_->setLastReturnTainted(null_tainted);
                }

                closeUpvalues(frame->slots);
                // Pop exception handlers belonging to this frame (e.g., return inside try block)
                {
                    int fi = frame_count_ - 1;
                    while (!exception_handlers_.empty() &&
                           exception_handlers_.back().frame_index == fi) {
                        exception_handlers_.pop_back();
                    }
                }
                frame_count_--;
                if (frame_count_ <= stop_frame_count_) {
                    interpreter::NaabVal* old_top = stack_top_;
                    stack_top_ = frame->slots;
                    for (auto* p = stack_top_; p < old_top; p++)
                        *p = interpreter::NaabVal();
                    syncTaintTop();
                    push(interpreter::NaabVal::makeNull());
                    if (null_tainted) peekTaint(0) = true;
                    return interpreter::NaabVal::makeNull();
                }
                {
                    interpreter::NaabVal* old_top = stack_top_;
                    stack_top_ = frame->slots;
                    for (auto* p = stack_top_; p < old_top; p++)
                        *p = interpreter::NaabVal();
                }
                syncTaintTop();
                push(interpreter::NaabVal::makeNull());
                if (null_tainted) peekTaint(0) = true;
                frame = &frames_[frame_count_ - 1];
            }
                VM_NEXT();

            VM_CASE(OP_CALL): {
                uint8_t argc = decodeA(instruction);
                interpreter::NaabVal& callee = peek(argc);
                if (callee.isVMClosure()) {
                    checkNaabFunctionSink(CURRENT_CHUNK(),
                        static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1, argc);
                }
                if (!callValue(callee, argc)) {
                    runtimeError("Value is not callable");
                }
                frame = &frames_[frame_count_ - 1];
            }
                VM_NEXT();

            VM_CASE(OP_CALL_METHOD): {
                if (contract_eval_depth_ > 0) refuseInContractClause("call a method");
                // Packed: [name_idx:16][argc:8] in the 24-bit arg
                uint32_t name_idx = (arg >> 8) & 0xFFFF;
                uint8_t argc = static_cast<uint8_t>(arg & 0xFF);
                const std::string& method = READ_CONSTANT_STRING(name_idx);

                // Object is below the args on the stack
                interpreter::NaabVal& obj = peek(argc);

                // Build full method name for governance checks (mod.method)
                std::string full_method_name;

                // Check for stdlib module marker
                if (obj.isString()) {
                    const std::string& sv = obj.asString();
                    if (sv.size() >= 18 && sv.substr(0, 18) == "__stdlib_module__:") {
                        std::string mod = sv.substr(18);
                        full_method_name = mod + "." + method;

                        // Governance: check module-level permissions
                        if (governance_) {
                            // Function attribution (FAS). The VM DERIVES the stack
                            // from frames_ rather than mirroring it with push/pop:
                            // frame_count_ is decremented at six sites plus the
                            // exception unwind, and a parallel stack leaks at
                            // whichever one someone forgets -- the same failure
                            // shape as the try-handler cleanup. frames_ is
                            // authoritative by construction, so a rebuild cannot
                            // drift. Off the hot path: only runs when attribution
                            // is enabled and a governed stdlib call is being made.
                            if (governance_->functionAttributionEnabled()) {
                                governance_->syncFunctionStack(
                                    [this](size_t i) -> const std::string& {
                                        return frames_[i].function->name;
                                    }, frame_count_);
                            }
                            stdlibCallGates(mod, method, static_cast<int>(argc), stack_top_ - argc,
                                CURRENT_CHUNK().getLine(
                                    static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1));
                        }

                        // Governance: check if this is a taint sink (e.g., env.set_var)
                        // If any argument is tainted, temporarily mark it and call checkTaintedSink
                        bool any_arg_tainted_vm = false;
                        if (governance_ && governance_->isActive()) {
                            for (int ai = 0; ai < static_cast<int>(argc); ai++) {
                                ptrdiff_t arg_offset = (stack_top_ - argc + ai) - stack_.get();
                                if (taint_stack_[arg_offset]) {
                                    any_arg_tainted_vm = true;
                                    std::string arg_label = "argument " + std::to_string(ai) + " of '" + full_method_name + "()'";
                                    int gov_line = CURRENT_CHUNK().getLine(
                                        static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                                    // taint_stack_ says this argument is tainted; say so to the
                                    // engine directly. Marking the label in the SHARED taint set
                                    // raced: async fns share the engine and the label.
                                    std::string terr = governance_->checkTaintedValueAtSink(
                                        arg_label, full_method_name, current_file_, gov_line);
                                    if (!terr.empty()) runtimeError("%s", terr.c_str());
                                }
                            }
                        }

                        interpreter::NaabVal* args_ptr = stack_top_ - argc;
                        // Capture first argument for lineage and/or BSD event detail before call
                        std::string first_arg_str;
                        if (argc > 0 && governance_ &&
                            (governance_->getRules().taint_tracking.lineage ||
                             governance_->getRules().behavioral_sequences.enabled)) {
                            first_arg_str = args_ptr[0].toString();
                        }
                        // BSD pre-execution: block if this action would complete a dangerous
                        // sequence. agent.send's first argument is the HANDLE DICT, which
                        // carries __nonce, so its detail never includes it (the table's
                        // arg_in_detail); every other pre-checked call takes a path, URL or
                        // variable name as arg 0, which is what the detail wants.
                        if (bsdEnabled(governance_)) {
                            int pre_line = CURRENT_CHUNK().getLine(
                                static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                            std::string block_msg = bsdPreCheck(governance_, mod, method,
                                first_arg_str, current_file_, pre_line);
                            if (!block_msg.empty()) runtimeError("%s", block_msg.c_str());
                        }

                        // Codegen taint plumbing: pass arg[1] taint state to codegen module
                        if (mod == "codegen" && (method == "run" || method == "run_with_args" || method == "run_strict") && argc >= 2) {
                            ptrdiff_t arg1_offset = (args_ptr + 1) - stack_.get();
                            stdlib::setCodegenArgTainted(taint_stack_[arg1_offset]);
                        }

                        // A pre-check that consumed this call's record ends with the call,
                        // returned or thrown (GovernanceEngine::endPreExecutionScope).
                        interpreter::NaabVal result;
                        // The return flag read below must say what a NAAb callback
                        // returned DURING this call (array.map_fn's function). Left
                        // as it was, it carried a taint source's or an earlier
                        // call's mark into the first later stdlib call, whose
                        // clean result -- string.upper("c") -- then read as
                        // tainted: the VM twin of the declaration leak fixed on
                        // the tree-walker (campaign finding 14). Bundle 12.
                        if (governance_ && governance_->isActive())
                            governance_->setLastReturnTainted(false);
                        const bool outer_callback_taint = callback_returned_tainted_;
                        callback_returned_tainted_ = false;
                        try {
                            CallbackArgTaintScope arg_taint_scope(callback_args_tainted_, any_arg_tainted_vm);
                            result = callStdlibMethod(mod, method, argc, args_ptr);
                        } catch (...) {
                            callback_returned_tainted_ = outer_callback_taint;
                            if (governance_) governance_->endPreExecutionScope();
                            throw;
                        }
                        const bool callback_taint = callback_returned_tainted_;
                        callback_returned_tainted_ = outer_callback_taint;
                        // Clear stale slots before adjusting stack pointer
                        for (int si = 0; si < argc + 1; si++)
                            *(stack_top_ - 1 - si) = interpreter::NaabVal();
                        stack_top_ -= (argc + 1);
                        syncTaintTop();
                        push(std::move(result));
                        // Governance: check taint source/sanitizer
                        if (governance_ && governance_->isActive()) {
                            if (governance_->isTaintSource(full_method_name)) {
                                peekTaint(0) = true;
                                governance_->setLastReturnTainted(true, full_method_name);
                                // VM lineage: record origin at the result's stack offset
                                if (governance_->getRules().taint_tracking.lineage) {
                                    size_t result_offset = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                                    int src_line = CURRENT_CHUNK().getLine(
                                        static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                                    taint_lineage_map_[result_offset] = {full_method_name, first_arg_str, current_file_, src_line};
                                }
                            } else if (governance_->isSanitizer(full_method_name)) {
                                peekTaint(0) = false;
                            } else if (callback_taint || governance_->lastReturnWasTainted()) {
                                // A callback this call ran returned tainted data.
                                peekTaint(0) = true;
                                governance_->setLastReturnTainted(false);
                            } else if (any_arg_tainted_vm) {
                                // Taint propagation: if any input argument was tainted,
                                // the return value inherits taint. Closes the gap where
                                // array.map_fn/filter_fn/reduce_fn could launder tainted data.
                                peekTaint(0) = true;
                                governance_->setLastReturnTainted(true,
                                    full_method_name + ":input_propagated");
                            }
                            // Behavioral sequence event emission
                            if (bsdEnabled(governance_)) {
                                int ev_line = CURRENT_CHUNK().getLine(
                                    static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                                bsdRecord(governance_, mod, method, first_arg_str, current_file_, ev_line);
                            }
                        }
                        if (governance_) governance_->endPreExecutionScope();
                        goto done_call_method;
                    }
                    // Also handle __builtin__:X where X is a stdlib module name
                    // (e.g., "string" is both a builtin function and stdlib module)
                    if (sv.size() >= 12 && sv.substr(0, 12) == "__builtin__:") {
                        std::string mod = sv.substr(12);
                        if (stdlib_ && stdlib_->hasModule(mod)) {
                            full_method_name = mod + "." + method;
                            interpreter::NaabVal* args_ptr = stack_top_ - argc;
                            interpreter::NaabVal result = callStdlibMethod(mod, method, argc, args_ptr);
                            for (int si = 0; si < argc + 1; si++)
                                *(stack_top_ - 1 - si) = interpreter::NaabVal();
                            stack_top_ -= (argc + 1);
                            syncTaintTop();
                            push(std::move(result));
                            if (governance_ && governance_->isActive()) {
                                if (governance_->isTaintSource(full_method_name)) {
                                    peekTaint(0) = true;
                                } else if (governance_->isSanitizer(full_method_name)) {
                                    peekTaint(0) = false;
                                }
                            }
                            goto done_call_method;
                        }
                    }
                    // Phase 12: Persistent runtime .exec() dispatch
                    if (sv.size() >= 17 && sv.substr(0, 17) == "__NAAB_RUNTIME__:" && method == "exec") {
                        std::string runtime_name = sv.substr(17);
                        auto rit = named_runtimes_.find(runtime_name);
                        if (rit == named_runtimes_.end()) {
                            runtimeError("Runtime error: Runtime '%s' not found", runtime_name.c_str());
                        }
                        if (argc < 1) {
                            runtimeError("Runtime error: %s.exec() requires a code argument.\n\n"
                                "  Example: %s.exec(<<python\n    your code here\n  >>)\n",
                                runtime_name.c_str(), runtime_name.c_str());
                        }

                        // Get code argument (string)
                        interpreter::NaabVal code_val = peek(0);
                        std::string code;
                        if (code_val.isString()) {
                            code = code_val.asString();
                        } else {
                            // Result of an already-executed polyglot block — use directly,
                            // with the mark it carries (A358).
                            const bool code_tainted = peekTaint(0);
                            for (int si = 0; si < argc + 1; si++)
                                *(stack_top_ - 1 - si) = interpreter::NaabVal();
                            stack_top_ -= (argc + 1);
                            syncTaintTop();
                            push(std::move(code_val));
                            peekTaint(0) = code_tainted;
                            goto done_call_method;
                        }

                        auto& rt = rit->second;

                        // A358: this route makes the calls the inline route
                        // (OP_POLYGLOT_CALL) makes, in its order. First the mid-run
                        // reload, so a tightened govern.json holds for this text.
                        if (governance_) governance_->reloadIfChanged();

                        // Governance checks
                        if (governance_ && governance_->isActive()) {
                            // Function attribution: the VM DERIVES the stack from
                            // frames_ at each governed site rather than maintaining it.
                            // Without a sync here the stack is whatever the last governed
                            // STDLIB call left behind, so a polyglot block is attributed
                            // to an unrelated function -- measured: a <<shell>> block in
                            // bravo() reported as 'alpha' on the VM while the tree-walker
                            // (RAII, continuously maintained) correctly said 'bravo'.
                            if (governance_->functionAttributionEnabled()) {
                                governance_->syncFunctionStack(
                                    [this](size_t i) -> const std::string& {
                                        return frames_[i].function->name;
                                    }, frame_count_);
                            }
                            // One code element per instruction, so ip - 1 is this
                            // call. It read ip - 4, three instructions back: the
                            // previous statement for js.exec("..."), as the audit
                            // entry showed against the tree-walker's line.
                            int gov_line = CURRENT_CHUNK().getLine(
                                static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                            std::string gov_err = governance_->checkPolyglotBlock(
                                rt.language, code, current_file_, gov_line, 0);
                            if (!gov_err.empty()) runtimeError("%s", gov_err.c_str());
                            // limits.execution.polyglot_blocks and the audit entry, as
                            // the tree-walker's .exec() route has always done. The VM
                            // counted inline blocks only, so .exec() walked past the
                            // limit on the default engine.
                            std::string count_err = governance_->incrementAndCheckPolyglotBlockCount(
                                rt.language, code, gov_line);
                            if (!count_err.empty()) runtimeError("%s", count_err.c_str());
                            std::string rate_err = governance_->checkPolyglotRate();
                            if (!rate_err.empty()) runtimeError("%s", rate_err.c_str());
                            // The text is what an inline block binds: untrusted data
                            // that reaches the language runs as its code.
                            if (peekTaint(0)) {
                                std::string origin_func, origin_arg;
                                auto lit = taint_lineage_map_.find(
                                    static_cast<size_t>(stack_top_ - 1 - stack_.get()));
                                if (lit != taint_lineage_map_.end()) {
                                    origin_func = lit->second.source_func;
                                    origin_arg = lit->second.source_arg;
                                }
                                std::string terr = governance_->checkTaintedValueAtSink(
                                    "the code given to '" + runtime_name + ".exec()'",
                                    taint::polyglotSinkType(rt.language), current_file_, gov_line,
                                    origin_func, origin_arg);
                                if (!terr.empty()) runtimeError("%s", terr.c_str());
                            }
                            std::string bsd_block = governance_->emitPolyglotEvent(
                                rt.language, current_file_, gov_line);
                            if (!bsd_block.empty()) runtimeError("%s", bsd_block.c_str());
                            // The language gate again: the executor was looked up when
                            // the runtime started, and a reload can refuse the language
                            // since (shell switched off). It throws when it refuses.
                            runtime::LanguageRegistry::instance().getExecutor(rt.language);
                            governance_->logPolyglotExecution(rt.language, {}, 0, current_file_,
                                                              gov_line,
                                                              rt.executor ? rt.executor->getRuntimeVersion()
                                                                          : std::string());
                        }

                        // For subprocess-based languages, accumulate code
                        bool is_embedded = (rt.language == "python" || rt.language == "javascript" ||
                                           rt.language == "js");
                        if (!is_embedded) {
                            rt.code_buffer += code + "\n";
                            code = rt.code_buffer;
                        }

                        // Detect if code is a statement (no return value)
                        std::string trimmed_code = code;
                        size_t fc = trimmed_code.find_first_not_of(" \t\n\r");
                        if (fc != std::string::npos) trimmed_code = trimmed_code.substr(fc);
                        bool is_statement = (
                            trimmed_code.find("var ") == 0 ||
                            trimmed_code.find("let ") == 0 ||
                            trimmed_code.find("const ") == 0 ||
                            trimmed_code.find("function ") == 0 ||
                            trimmed_code.find("import ") == 0 ||
                            trimmed_code.find("class ") == 0 ||
                            trimmed_code.find("def ") == 0 ||
                            trimmed_code.find("from ") == 0 ||
                            trimmed_code.find("for ") == 0 ||
                            trimmed_code.find("while ") == 0 ||
                            trimmed_code.find("if ") == 0);

                        // Execute on the persistent executor
                        try {
                            interpreter::NaabVal result;
                            governance::underBlockTimeLimit(governance_, rt.language, 0, [&] {
                            bool is_js = (rt.language == "javascript" || rt.language == "js");
                            if (is_js) {
#ifndef _WIN32
                                auto* js_adapter = dynamic_cast<runtime::JsExecutorAdapter*>(rt.executor);
                                if (js_adapter) {
                                    if (is_statement) {
                                        // A276: a failed statement raises, as an expression does
                                        if (!js_adapter->execute(code, runtime::JsExecutionMode::BLOCK_LIBRARY))
                                            throw std::runtime_error(runtime::statementExecFailure(*js_adapter));
                                        result = interpreter::NaabVal::makeNull();
                                    } else {
                                        result = js_adapter->executeWithReturn(code);
                                    }
                                } else {
                                    result = rt.executor->executeWithReturn(code);
                                }
#else
                                result = rt.executor->executeWithReturn(code);
#endif
                            } else if (is_statement) {
                                // A276: a failed statement raises, as an expression does
                                if (!rt.executor->execute(code))
                                    throw std::runtime_error(runtime::statementExecFailure(*rt.executor));
                                result = interpreter::NaabVal::makeNull();
                            } else {
                                result = rt.executor->executeWithReturn(code);
                            }
                            });
                            {
                                std::string size_err = foreignResultError(governance_, rt.language, result);
                                if (!size_err.empty()) throw std::runtime_error(size_err);
                            }
                            for (int si = 0; si < argc + 1; si++)
                                *(stack_top_ - 1 - si) = interpreter::NaabVal();
                            stack_top_ -= (argc + 1);
                            syncTaintTop();
                            push(std::move(result));
                            // What foreign code hands back is untrusted, as an inline
                            // block's result is (V-GOV-006).
                            if (governance_ && governance_->isActive()) peekTaint(0) = true;
                        } catch (const governance::GovernanceHardError&) {
                            throw;  // uncatchable — propagate to main
                        } catch (const std::exception& e) {
                            runtimeError("Persistent runtime '%s' error: %s",
                                runtime_name.c_str(), e.what());
                        }
                        goto done_call_method;
                    }
                }

                // Check if dict has a callable value at this key
                if (obj.isDict()) {
                    auto& dict = obj.asDict();
                    auto it = dict.find(method);
                    if (it != dict.end() && it->second.isVMClosure()) {
                        checkNaabFunctionSink(CURRENT_CHUNK(),
                            static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1, argc);
                        // Replace obj on stack with the function, then call
                        peek(argc) = it->second;
                        if (!callValue(it->second, argc)) {
                            runtimeError("Dict value '%s' is not callable", method.c_str());
                        }
                        frame = &frames_[frame_count_ - 1];
                        goto done_call_method;
                    }
                    // Struct method lookup: "StructName.method" in globals
                    auto sn_it = dict.find("__struct_name__");
                    if (sn_it != dict.end() && sn_it->second.isString()) {
                        std::string qualified = sn_it->second.asString() + "." + method;
                        const GlobalSlot* held = findGlobal(frame, qualified);
                        if (held && held->value.isVMClosure()) {
                            checkNaabFunctionSink(CURRENT_CHUNK(),
                                static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1, argc,
                                qualified);
                            const interpreter::NaabVal struct_method = held->value;
                            peek(argc) = struct_method;
                            if (!callValue(struct_method, argc)) {
                                runtimeError("Struct method '%s' is not callable", qualified.c_str());
                            }
                            frame = &frames_[frame_count_ - 1];
                            goto done_call_method;
                        }
                    }
                }

                // Block method calls: obj is a BlockValue, dispatch to executor
                if (obj.isBlock()) {
                    auto& block = obj.asBlock();
                    auto* executor = block->getExecutor();
                    if (executor) {
#ifndef _WIN32
                        // Restore C++ block ID for multi-block executor sharing
                        if (!block->cpp_block_id.empty()) {
                            auto* cpp_exec = dynamic_cast<runtime::CppExecutorAdapter*>(executor);
                            if (cpp_exec) cpp_exec->setCurrentBlockId(block->cpp_block_id);
                        }
#endif
                        std::vector<interpreter::NaabVal> arg_vec;
                        interpreter::NaabVal* args_ptr = stack_top_ - argc;
                        for (int i = 0; i < static_cast<int>(argc); i++) {
                            arg_vec.push_back(args_ptr[i]);
                        }
                        interpreter::NaabVal result = executor->callFunction(method, arg_vec);
                        {
                            std::string size_err = foreignResultError(governance_,
                                block->metadata.language, result);
                            if (!size_err.empty()) runtimeError("%s", size_err.c_str());
                        }
                        for (int si = 0; si < argc + 1; si++)
                            *(stack_top_ - 1 - si) = interpreter::NaabVal();
                        stack_top_ -= (argc + 1);
                        syncTaintTop();
                        push(std::move(result));
                        goto done_call_method;
                    }
                }

                // Built-in methods on arrays, dicts, strings
                {
                    bool obj_tainted = peekTaint(argc);

                    // V-VM-003: capture taint for dict/list mutation methods BEFORE pop.
                    // dict.put(key, val): argc=2, val is args_ptr[1] = peekTaint(0)
                    // list.push(val):     argc=1, val is args_ptr[0] = peekTaint(0)
                    // list.insert(i,val): argc=2, val is args_ptr[1] = peekTaint(0)
                    // list.set(i,val):    argc=2, val is args_ptr[1] = peekTaint(0)
                    bool val_arg_tainted = false;
                    if (governance_ && (obj.isDict() || obj.isList())) {
                        // For single-arg mutations (push/append/add) the value IS the arg
                        // For two-arg mutations (put/insert/set) the value is the last arg
                        if (argc >= 1) {
                            val_arg_tainted = peekTaint(0);  // last arg = TOS = val
                        }
                    }

                    interpreter::NaabVal* args_ptr = stack_top_ - argc;
                    // A callback a method runs (sort's comparator, find's
                    // predicate) is given the receiver's and arguments' data.
                    bool method_data_tainted = false;
                    // A217: the result takes its arguments' taint as well as
                    // its receiver's, as the static rule has always judged a
                    // call (taint_rule.h) and every other VM call route does:
                    // d.merge({"x": t}) returned a clean dict when t's taint
                    // lived only in the run (a callback's result).
                    bool method_args_tainted = false;
                    if (governance_) {
                        for (int ai = 0; ai < argc && !method_args_tainted; ai++)
                            method_args_tainted = peekTaint(argc - 1 - ai) ||
                                                  containerTainted(args_ptr[ai]);
                        method_data_tainted = obj_tainted || containerTainted(obj) || method_args_tainted;
                    }
                    interpreter::NaabVal result;
                    {
                        CallbackArgTaintScope arg_taint_scope(callback_args_tainted_, method_data_tainted);
                        result = callBuiltinMethod(obj, method, argc, args_ptr);
                    }
                    // `obj` is a REFERENCE into the stack (peek(argc)), and the loop
                    // below nulls that slot -- so the V-VM-003 bookkeeping after it
                    // read a null and never recorded a tainted container: held.push(x)
                    // with x tainted left held clean (measured: a pushed agent
                    // response reached javascript_exec and file.write). Hold the
                    // container before the slots are cleared.
                    const interpreter::NaabVal obj_held = obj;
                    // Clear stale slots, then pop args + object
                    for (int si = 0; si < argc + 1; si++)
                        *(stack_top_ - 1 - si) = interpreter::NaabVal();
                    stack_top_ -= (argc + 1);
                    syncTaintTop();
                    push(std::move(result));

                    // V-VM-003: propagate container-level taint for mutation methods.
                    if (governance_) {
                        bool is_mutation = (method == "put" || method == "push" ||
                                            method == "append" || method == "add" ||
                                            method == "insert" || method == "set");
                        bool is_read = (method == "get");
                        if (is_mutation && val_arg_tainted && (obj_held.isList() || obj_held.isDict())) {
                            tainted_containers_.insert_or_assign(obj_held.toLegacy().get(), obj_held);
                        }
                        if (is_read && containerTainted(obj_held)) {
                            peekTaint(0) = true;
                        } else {
                            // Built-in methods propagate taint from the object
                            // and from their arguments (A217)
                            peekTaint(0) = obj_tainted || containerTainted(obj_held) ||
                                           method_args_tainted;
                        }
                    }
                }
            }
            done_call_method:
                VM_NEXT();

            VM_CASE(OP_CLOSURE): {
                interpreter::NaabVal closure_val = READ_CONSTANT(arg);
                // V-VM-005: Guard closure constant type
                if (!closure_val.isVMClosure()) {
                    runtimeError("Internal error: Expected closure constant at index %d, got %s",
                                 static_cast<int>(arg), closure_val.getTypeName().c_str());
                }
                auto& closure = closure_val.asVMClosure();
                CompiledFunction* fn = closure->function;

                // Create a new closure with captured upvalues
                auto new_closure = std::make_shared<VMClosure>();
                new_closure->function = fn;
                new_closure->upvalues.resize(fn->upvalues.size());
                if (frame->closure) new_closure->function_owner = frame->closure->function_owner;

                // Read upvalue descriptors following the OP_CLOSURE instruction
                for (size_t i = 0; i < fn->upvalues.size(); i++) {
                    uint32_t desc = READ_INSTR();
                    bool is_local = (desc >> 24) != 0;
                    uint8_t index = static_cast<uint8_t>(desc & 0xFF);

                    if (is_local) {
                        new_closure->upvalues[i] = captureUpvalue(frame->slots + index);
                    } else {
                        // Get from enclosing closure's upvalues
                        new_closure->upvalues[i] = frame->closure->upvalues[index];
                    }
                }

                push(interpreter::NaabVal::makeVMClosure(std::move(new_closure)));
                allocation_count_++;
            }
                VM_NEXT();

            VM_CASE(OP_CLOSE_UPVALUE): {
                closeUpvalues(stack_top_ - 1);
                pop();
            }
                VM_NEXT();

            // ====== Collections ======

            VM_CASE(OP_LIST): {
                int count = static_cast<int>(arg);
                // V-GOV-023: Enforce governance array size limit on literal lists
                {
                    std::string gerr = naab::checkArrayGrowth(governance_, static_cast<size_t>(count));
                    if (!gerr.empty()) runtimeError("%s", gerr.c_str());
                }
                // Taint: list is tainted if ANY element is tainted
                bool list_taint = false;
                if (governance_) {
                    for (int i = count; i > 0; i--) {
                        if (peekTaint(i - 1)) { list_taint = true; break; }
                    }
                }
                std::vector<interpreter::NaabVal> elems;
                elems.reserve(count);
                for (int i = count; i > 0; i--) {
                    elems.push_back(peek(i - 1));
                }
                for (int i = 0; i < count; i++) pop();
                push(interpreter::NaabVal::makeList(std::move(elems)));
                allocation_count_++;
                if (governance_) peekTaint(0) = list_taint;
            }
                VM_NEXT();

            VM_CASE(OP_DICT): {
                int count = static_cast<int>(arg);
                // V-GOV-023: Enforce governance array size limit on literal dicts
                naab::limits::checkArraySize(count);
                if (governance_ && governance_->isActive()) {
                    std::string gerr = governance_->checkArraySize(count);
                    if (!gerr.empty()) runtimeError("%s", gerr.c_str());
                    // limits.data.dict_size, in ADDITION to the array limit above.
                    // checkDictSize() was written, correct and never called, so an
                    // operator could set a HARD dict limit, watch it survive
                    // validation, and get no enforcement. Additive on purpose:
                    // replacing the array check would LOOSEN every config that
                    // sets only array_size, which today bounds dicts as well.
                    // Default is 0 (`max > 0` guard), so nothing changes for a
                    // config that does not set it.
                    std::string derr = governance_->checkDictSize(static_cast<size_t>(count));
                    if (!derr.empty()) runtimeError("%s", derr.c_str());
                }
                // Taint: a dict is tainted if ANY key or value is (a computed
                // key carries its taint too, Bundle 12)
                bool dict_taint = false;
                if (governance_) {
                    for (int i = 0; i < count * 2; i++) {
                        if (peekTaint(i)) { dict_taint = true; break; }
                    }
                }
                std::unordered_map<std::string, interpreter::NaabVal> entries;
                for (int i = count - 1; i >= 0; i--) {
                    interpreter::NaabVal val = peek(i * 2);
                    interpreter::NaabVal key = peek(i * 2 + 1);
                    entries[key.toString()] = val;
                }
                for (int i = 0; i < count * 2; i++) pop();
                push(interpreter::NaabVal::makeDict(std::move(entries)));
                allocation_count_++;
                if (governance_) peekTaint(0) = dict_taint;
            }
                VM_NEXT();

            VM_CASE(OP_GET_INDEX): {
                // Taint: result inherits taint from container or index
                bool idx_taint = peekTaint(0);
                bool obj_taint = peekTaint(1);
                interpreter::NaabVal index = pop();
                interpreter::NaabVal obj = pop();
                if (obj.isList()) {
                    auto& list = obj.asList();
                    if (!index.isInt()) {
                        runtimeError("List index must be an integer, got %s",
                                     index.getTypeName().c_str());
                    }
                    int idx = static_cast<int>(index.asInt());
                    int size = static_cast<int>(list.size());
                    if (idx < 0) idx += size;
                    if (idx < 0 || idx >= size) {
                        runtimeError("Index %d out of bounds for list of size %d", idx, size);
                    }
                    push(list[idx]);
                } else if (obj.isDict()) {
                    auto& dict = obj.asDict();
                    std::string key = index.toString();
                    auto it = dict.find(key);
                    if (it == dict.end()) {
                        std::ostringstream oss;
                        oss << "Key error: Dictionary key not found\n\n";
                        oss << "  Key: \"" << key << "\"\n";
                        if (dict.empty()) {
                            oss << "  Dictionary is empty\n";
                        } else {
                            oss << "  Available keys: ";
                            size_t count = 0;
                            for (const auto& pair : dict) {
                                if (count > 0) oss << ", ";
                                oss << "\"" << pair.first << "\"";
                                if (++count >= 10) { oss << "..."; break; }
                            }
                            oss << "\n";
                        }
                        oss << "\n  Help:\n";
                        oss << "  - Use dict.get(\"" << key << "\") for safe access (returns null if missing)\n";
                        oss << "  - Use dict.get(\"" << key << "\", default_value) to provide a default\n";
                        oss << "  - Use dict.has(\"" << key << "\") to check before accessing\n\n";
                        oss << "  Example:\n";
                        oss << "    \xE2\x9C\x97 Throws: d[\"" << key << "\"]\n";
                        oss << "    \xE2\x9C\x93 Safe:   d.get(\"" << key << "\", \"default\")\n";
                        runtimeError("%s", oss.str().c_str());
                    }
                    push(it->second);
                } else if (obj.isString()) {
                    auto& str = obj.asString();
                    // Allow string["message"] → returns self.
                    // This enables e["message"] when a plain string is thrown and caught.
                    if (index.isString() && index.asString() == "message") {
                        push(obj);
                    } else {
                        if (!index.isInt()) {
                            runtimeError("String index must be an integer");
                        }
                        int idx = static_cast<int>(index.asInt());
                        int size = static_cast<int>(str.size());
                        if (idx < 0) idx += size;
                        if (idx < 0 || idx >= size) {
                            runtimeError("Index %d out of bounds for string of length %d", idx, size);
                        }
                        push(interpreter::NaabVal::makeString(std::string(1, str[idx])));
                    }
                } else {
                    runtimeError("Cannot index into %s", obj.getTypeName().c_str());
                }
                if (governance_) {
                    // V-VM-003: also check side-table for containers that had
                    // tainted values stored into them via OP_SET_INDEX or dict.put.
                    bool container_tainted = tainted_containers_.count(obj.toLegacy().get()) > 0;
                    peekTaint(0) = obj_taint || idx_taint || container_tainted;

                }
            }
                VM_NEXT();

            VM_CASE(OP_SET_INDEX): {
                // Stack order from compiler: [val, obj, index] (top = index)
                bool val_taint_si = governance_ ? peekTaint(2) : false;
                interpreter::NaabVal index = pop();
                interpreter::NaabVal obj = pop();
                interpreter::NaabVal val = pop();
                if (obj.isList()) {
                    auto& list = obj.asList();
                    if (!index.isInt()) {
                        runtimeError("List index must be an integer");
                    }
                    int idx = static_cast<int>(index.asInt());
                    int size = static_cast<int>(list.size());
                    if (idx < 0) idx += size;
                    if (idx < 0 || idx >= size) {
                        runtimeError("Index %d out of bounds for list of size %d", idx, size);
                    }
                    list[idx] = val;
                } else if (obj.isDict()) {
                    auto& dict = obj.asDict();
                    dict[index.toString()] = val;
                } else {
                    runtimeError("Cannot set index on %s", obj.getTypeName().c_str());
                }
                // V-VM-003: if the stored value is tainted, record the container as
                // tainted in the side-table so future reads from it propagate taint.
                if (governance_ && val_taint_si && (obj.isList() || obj.isDict())) {
                    tainted_containers_.insert_or_assign(obj.toLegacy().get(), obj);
                }
                push(val);
                if (governance_) peekTaint(0) = val_taint_si;
            }
                VM_NEXT();

            VM_CASE(OP_RANGE): {
                bool inclusive = (arg != 0);
                bool range_taint = governance_ ? (peekTaint(0) || peekTaint(1)) : false;
                interpreter::NaabVal end_val = pop();
                interpreter::NaabVal start_val = pop();
                if (!start_val.isInt() || !end_val.isInt()) {
                    runtimeError("Range bounds must be integers");
                }
                int64_t start = start_val.asInt();
                int64_t end = end_val.asInt();
                if (inclusive) end++;
                std::vector<interpreter::NaabVal> range_list;
                if (start <= end) {
                    // C10 fix: enforce governance array size limit (matching OP_LIST)
                    int64_t range_size = end - start;
                    {
                        std::string gerr = naab::checkArrayGrowth(governance_, static_cast<size_t>(range_size));
                        if (!gerr.empty()) runtimeError("%s", gerr.c_str());
                    }
                    range_list.reserve(range_size);
                    for (int64_t i = start; i < end; i++) {
                        range_list.push_back(interpreter::NaabVal::makeInt(i));
                    }
                }
                push(interpreter::NaabVal::makeList(std::move(range_list)));
                if (governance_) peekTaint(0) = range_taint;
            }
                VM_NEXT();

            // A66: the counted form of OP_RANGE + OP_GET_ITER + OP_ITER_NEXT for
            // `for x in a..b`. The same bounds check and taint (the loop
            // variable carries the bounds' taint, as each element of the list
            // did); no list, so no limits.array_size check.
            VM_CASE(OP_RANGE_ITER): {
                bool range_taint = governance_ ? (peekTaint(0) || peekTaint(1)) : false;
                interpreter::NaabVal end_val = pop();
                interpreter::NaabVal start_val = pop();
                if (!start_val.isInt() || !end_val.isInt()) {
                    runtimeError("Range bounds must be integers");
                }
                push(end_val);                                    // the bound
                if (governance_) peekTaint(0) = range_taint;
                push(start_val);                                  // the counter
                if (governance_) peekTaint(0) = range_taint;
            }
                VM_NEXT();

            VM_CASE(OP_RANGE_NEXT): {
                const bool inclusive = (arg >> 23) & 1u;
                const int jump_offset = static_cast<int>(arg & 0x7FFFFFu);
                bool range_taint = governance_ ? peekTaint(1) : false;
                interpreter::NaabVal bound_val = peek(1);
                interpreter::NaabVal counter_val = peek(0);
                // The bound is null once an inclusive range has yielded its
                // last value, which cannot be counted past (INT32_MAX).
                if (bound_val.isNull()) {
                    frame->ip += jump_offset;
                } else {
                    if (!bound_val.isInt() || !counter_val.isInt()) {
                        runtimeError("Iterator corruption: range bounds must be integers");
                    }
                    const int64_t end = bound_val.asInt();
                    const int64_t counter = counter_val.asInt();
                    if (inclusive ? counter > end : counter >= end) {
                        frame->ip += jump_offset;
                    } else {
                        if (inclusive && counter == end) {
                            *(stack_top_ - 2) = interpreter::NaabVal::makeNull();
                        } else {
                            *(stack_top_ - 1) = interpreter::NaabVal::makeInt(counter + 1);
                        }
                        push(interpreter::NaabVal::makeInt(counter));
                        if (governance_) peekTaint(0) = range_taint;
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_GET_ITER): {
                bool iter_taint = governance_ ? peekTaint(0) : false;
                interpreter::NaabVal iterable = pop();
                if (iterable.isList()) {
                    push(iterable);
                    push(interpreter::NaabVal::makeInt(0));
                } else if (iterable.isDict()) {
                    // for (k, v) in dict is not supported in VM — use [k, v] instead
                    if (arg & 0x800000u) {
                        runtimeError("for (k, v) in dict is not supported — use for [k, v] in dict instead.\n\n"
                                     "  The bracket form [k, v] correctly binds key and value:\n"
                                     "    for [k, v] in my_dict {\n"
                                     "        print(k + \" = \" + string(v))\n"
                                     "    }");
                    }
                    uint32_t dict_arg = arg & 0x7FFFFFu;  // strip flag bit, keep lower 23 bits
                    auto& dict = iterable.asDictConst();
                    // Check for generator wrapper dict
                    auto gen_it = dict.find("__is_generator__");
                    if (gen_it != dict.end() && gen_it->second.isBool() && gen_it->second.asBool()) {
                        // Eagerly run generator function, collect yielded values
                        auto fn_it = dict.find("__generator__");
                        auto args_it = dict.find("__args__");
                        if (fn_it != dict.end() && fn_it->second.isVMClosure()) {
                            std::vector<interpreter::NaabVal> empty_args;
                            const auto& gen_args = (args_it != dict.end() && args_it->second.isList())
                                ? args_it->second.asListConst() : empty_args;
                            // Save and set generator collection target
                            auto* saved_gen = generator_values_;
                            const bool saved_yield_taint = generator_yield_tainted_;
                            generator_yield_tainted_ = false;
                            std::vector<interpreter::NaabVal> collected;
                            generator_values_ = &collected;
                            try {
                                callNaabFunction(fn_it->second, gen_args);
                            } catch (...) {
                                generator_values_ = saved_gen;
                                generator_yield_tainted_ = saved_yield_taint;
                                throw;
                            }
                            generator_values_ = saved_gen;
                            // What it yielded is tainted when any yielded value
                            // was, or the generator was called with tainted data.
                            const bool yielded_taint = generator_yield_tainted_;
                            generator_yield_tainted_ = saved_yield_taint;
                            // Now iterate over collected values
                            push(interpreter::NaabVal::makeList(std::move(collected)));
                            push(interpreter::NaabVal::makeInt(0));
                            if (governance_) peekTaint(1) = iter_taint || yielded_taint;
                            goto done_get_iter;
                        }
                    }
                    // Regular dict iteration
                    // dict_arg > 0 means destructuring: produce [key, value] pairs
                    if (dict_arg > 0) {
                        std::vector<interpreter::NaabVal> pairs;
                        pairs.reserve(dict.size());
                        for (auto& kv : dict) {
                            std::vector<interpreter::NaabVal> pair;
                            pair.push_back(interpreter::NaabVal::makeString(kv.first));
                            pair.push_back(kv.second);
                            pairs.push_back(interpreter::NaabVal::makeList(std::move(pair)));
                        }
                        push(interpreter::NaabVal::makeList(std::move(pairs)));
                    } else {
                        std::vector<interpreter::NaabVal> keys;
                        keys.reserve(dict.size());
                        for (auto& kv : dict) {
                            keys.push_back(interpreter::NaabVal::makeString(kv.first));
                        }
                        push(interpreter::NaabVal::makeList(std::move(keys)));
                    }
                    push(interpreter::NaabVal::makeInt(0));
                } else if (iterable.isString()) {
                    auto& str = iterable.asString();
                    std::vector<interpreter::NaabVal> chars;
                    chars.reserve(str.size());
                    for (char c : str) {
                        chars.push_back(interpreter::NaabVal::makeString(std::string(1, c)));
                    }
                    push(interpreter::NaabVal::makeList(std::move(chars)));
                    push(interpreter::NaabVal::makeInt(0));
                } else {
                    runtimeError("Cannot iterate over %s", iterable.getTypeName().c_str());
                }
                // Taint: propagate iterable taint to the list on stack
                if (governance_) peekTaint(1) = iter_taint;
            }
            done_get_iter:
                VM_NEXT();

            VM_CASE(OP_ITER_NEXT): {
                int vars = (arg >> 16) & 0xFF;
                int jump_offset = arg & 0xFFFF;

                // Taint: iterable's taint propagates to extracted elements
                bool iterable_taint = governance_ ? peekTaint(1) : false;

                interpreter::NaabVal idx_val = peek(0);
                interpreter::NaabVal list = peek(1);
                // V-VM-003: Guard iterator index — stack corruption or bytecode
                // tampering could place a non-int here, causing garbage bits via asInt()
                if (!idx_val.isInt()) {
                    runtimeError("Type error: Iterator index must be an integer, got %s",
                                 idx_val.getTypeName().c_str());
                }
                int64_t idx = idx_val.asInt();
                if (!list.isList()) {
                    runtimeError("Iterator corruption: expected list, got %s",
                                 list.getTypeName().c_str());
                }
                auto& elems = list.asListConst();

                if (idx >= static_cast<int64_t>(elems.size())) {
                    frame->ip += jump_offset;
                } else {
                    *(stack_top_ - 1) = interpreter::NaabVal::makeInt(idx + 1);
                    if (vars == 0) {
                        push(elems[idx]);
                        if (governance_) peekTaint(0) = iterable_taint;
                    } else {
                        interpreter::NaabVal elem = elems[idx];
                        if (elem.isList()) {
                            auto& sub = elem.asListConst();
                            for (int v = 0; v < vars; v++) {
                                if (v < static_cast<int>(sub.size())) {
                                    push(sub[v]);
                                } else {
                                    push(interpreter::NaabVal::makeNull());
                                }
                                if (governance_) peekTaint(0) = iterable_taint;
                            }
                        } else {
                            push(elem);
                            if (governance_) peekTaint(0) = iterable_taint;
                            for (int v = 1; v < vars; v++) {
                                push(interpreter::NaabVal::makeNull());
                            }
                        }
                    }
                }
            }
                VM_NEXT();

            VM_CASE(OP_GET_MEMBER): {
                bool member_obj_taint = governance_ ? peekTaint(0) : false;
                bool sanitizer_applied = false;
                interpreter::NaabVal obj = pop();
                std::string name = READ_CONSTANT(arg).toString();
                if (obj.isDict()) {
                    auto& dict = obj.asDict();
                    auto it = dict.find(name);
                    if (it != dict.end()) {
                        push(it->second);
                    } else {
                        // Struct method lookup: "StructName.method" in globals
                        auto sn_it = dict.find("__struct_name__");
                        if (sn_it != dict.end() && sn_it->second.isString()) {
                            std::string qualified = sn_it->second.asString() + "." + name;
                            if (const GlobalSlot* held = findGlobal(frame, qualified)) {
                                push(held->value);
                            } else {
                                // Field not a method — suggest .get() for dict access
                                runtimeError("Dict has no method '%s'\n\n"
                                             "  This dict was originally a '%s' struct, but after JSON\n"
                                             "  serialization it became a plain dict.\n\n"
                                             "  Use .get() for field access on dicts:\n"
                                             "    ✗ Wrong: obj.%s\n"
                                             "    ✓ Right: obj.get(\"%s\")\n",
                                             name.c_str(), sn_it->second.asString().c_str(),
                                             name.c_str(), name.c_str());
                            }
                        } else {
                            runtimeError("Key '%s' not found in dict\n\n"
                                         "  Dicts use .get() for field access:\n"
                                         "    ✗ Wrong: obj.%s\n"
                                         "    ✓ Right: obj.get(\"%s\")\n"
                                         "    ✓ Also:  obj.get(\"%s\", default_value)\n",
                                         name.c_str(), name.c_str(), name.c_str(), name.c_str());
                        }
                    }
                } else if (obj.isString()) {
                    // A clause reads dict members only: on a module or builtin
                    // name this route CALLS a function (env.get_all).
                    if (contract_eval_depth_ > 0) {
                        refuseInContractClause("read a member of a module or builtin");
                    }
                    const std::string& sv = obj.asString();
                    // Stdlib module constant access: math.PI, math.E, etc.
                    if (sv.size() >= 18 && sv.substr(0, 18) == "__stdlib_module__:") {
                        std::string mod = sv.substr(18);
                        interpreter::NaabVal* no_args = nullptr;
                        // This route CALLS the member with no arguments (`env.get_all`
                        // without parentheses returns the environment), so it gets the
                        // call-site governance a zero-argument call can reach: function
                        // attribution, which the checks inside the call read (without
                        // it, a function granted nothing read the whole environment),
                        // and behavioural sequence detection.
                        //
                        // It also gets the module gates OP_CALL_METHOD runs, through the
                        // same helper: the filesystem MODE gate needs no argument, and
                        // `env.load_dotenv` without parentheses reads `.env` -- under
                        // `filesystem.mode: "none"` it was refused only by the sandbox,
                        // as an error a NAAb try/catch could catch, where
                        // `env.load_dotenv()` is a HARD block (A51 correction).
                        int member_line = 0;
                        if (governance_) {
                            if (governance_->functionAttributionEnabled()) {
                                governance_->syncFunctionStack(
                                    [this](size_t i) -> const std::string& {
                                        return frames_[i].function->name;
                                    }, frame_count_);
                            }
                            member_line = CURRENT_CHUNK().getLine(
                                static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                            stdlibCallGates(mod, name, 0, nullptr, member_line);
                            if (bsdEnabled(governance_)) {
                                std::string block_msg = bsdPreCheck(governance_, mod, name, "",
                                    current_file_, member_line);
                                if (!block_msg.empty()) runtimeError("%s", block_msg.c_str());
                            }
                        }
                        interpreter::NaabVal member_result;
                        // As route A: the flag says what THIS call read (F46).
                        if (governance_ && governance_->isActive())
                            governance_->setLastReturnTainted(false);
                        try {
                            member_result = callStdlibMethod(mod, name, 0, no_args);
                        } catch (...) {
                            if (governance_) governance_->endPreExecutionScope();
                            throw;
                        }
                        push(std::move(member_result));
                        // Finding D fix: apply taint source/sanitizer for zero-arg member access
                        if (governance_ && governance_->isActive()) {
                            std::string full_name = mod + "." + name;
                            if (governance_->isTaintSource(full_name)) {
                                peekTaint(0) = true;
                            } else if (governance_->isSanitizer(full_name)) {
                                peekTaint(0) = false;
                                sanitizer_applied = true;
                            } else if (governance_->lastReturnWasTainted()) {
                                // The call read tainted data (debug.env, F46).
                                peekTaint(0) = true;
                                governance_->setLastReturnTainted(false);
                            }
                        }
                        if (governance_) {
                            bsdRecord(governance_, mod, name, "", current_file_, member_line);
                            governance_->endPreExecutionScope();
                        }
                    } else if (sv.size() >= 12 && sv.substr(0, 12) == "__builtin__:") {
                        std::string mod = sv.substr(12);
                        if (stdlib_ && stdlib_->hasModule(mod)) {
                            interpreter::NaabVal* no_args = nullptr;
                            push(callStdlibMethod(mod, name, 0, no_args));
                            // Finding D fix: apply taint source/sanitizer for zero-arg member access
                            if (governance_ && governance_->isActive()) {
                                std::string full_name = mod + "." + name;
                                if (governance_->isTaintSource(full_name)) {
                                    peekTaint(0) = true;
                                } else if (governance_->isSanitizer(full_name)) {
                                    peekTaint(0) = false;
                                    sanitizer_applied = true;
                                }
                            }
                        } else {
                            runtimeError("Cannot access member '%s' on %s",
                                         name.c_str(), obj.getTypeName().c_str());
                        }
                    } else {
                        runtimeError("Cannot access member '%s' on %s",
                                     name.c_str(), obj.getTypeName().c_str());
                    }
                } else if (obj.isBlock()) {
                    if (contract_eval_depth_ > 0) refuseInContractClause("read a member of a block");
                    // Block member access: create sub-BlockValue with member_path
                    auto& block = obj.asBlock();
                    auto sub_block = std::make_shared<interpreter::BlockValue>(
                        block->metadata, block->code, block->getExecutor());
                    sub_block->member_path = name;
                    push(interpreter::NaabVal::makeBlock(sub_block));
                } else {
                    // DX: suggest function call form for common property-style access
                    if (name == "length" || name == "size") {
                        runtimeError("Cannot access member '%s' on %s\n\n"
                                     "  Help: Use %s() as a method call instead:\n"
                                     "    let n = my_value.length()\n",
                                     name.c_str(), obj.getTypeName().c_str(), name.c_str());
                    }
                    runtimeError("Cannot access member '%s' on %s",
                                 name.c_str(), obj.getTypeName().c_str());
                }
                // Finding D fix: propagate object taint only if not already set by taint source/sanitizer check
                if (governance_ && member_obj_taint && !peekTaint(0) && !sanitizer_applied) {
                    peekTaint(0) = true;
                }
            }
                VM_NEXT();

            VM_CASE(OP_SET_MEMBER): {
                bool val_taint_sm = governance_ ? peekTaint(1) : false;
                interpreter::NaabVal obj = pop();
                interpreter::NaabVal val = pop();
                std::string name = READ_CONSTANT(arg).toString();
                if (obj.isDict()) {
                    obj.asDict()[name] = val;
                } else {
                    runtimeError("Cannot set member '%s' on %s",
                                 name.c_str(), obj.getTypeName().c_str());
                }
                // A120(b): a struct is a dict on the VM, and a field store is a
                // store into it, so it marks the container as OP_SET_INDEX does.
                // It used to mark nothing: `s.a = t` left `s` clean, and `s`
                // reached a sink unflagged (the tree-walker's FIX-4, 8b5b47c4,
                // never reached this opcode).
                if (governance_ && val_taint_sm && obj.isDict()) {
                    tainted_containers_.insert_or_assign(obj.toLegacy().get(), obj);
                }
                push(val);
                if (governance_) peekTaint(0) = val_taint_sm;
            }
                VM_NEXT();

            // ====== Exception Handling ======

            VM_CASE(OP_TRY_BEGIN): {
                // Push exception handler; arg = offset to catch block
                ExceptionHandler handler;
                handler.frame_index = frame_count_ - 1;
                handler.catch_ip = frame->ip + arg; // arg is relative offset from next instruction
                handler.stack_base = stack_top_;
                handler.cond_taint_depth = cond_taint_.size();
                handler.pending_depth = pending_errors_.size();
                exception_handlers_.push_back(handler);
            }
                VM_NEXT();

            VM_CASE(OP_FINALLY_BEGIN): {
                // A351: guards a catch block whose try has a finally block.
                ExceptionHandler handler;
                handler.frame_index = frame_count_ - 1;
                handler.catch_ip = frame->ip + arg;
                handler.stack_base = stack_top_;
                handler.cond_taint_depth = cond_taint_.size();
                handler.pending_depth = pending_errors_.size();
                handler.guards_catch = true;
                exception_handlers_.push_back(handler);
            }
                VM_NEXT();

            VM_CASE(OP_FINALLY_END): {
                // The finally block has run: the error goes on as it was.
                if (pending_errors_.empty()) runtimeError("Internal error: no error is pending");
                PendingError pending = std::move(pending_errors_.back());
                pending_errors_.pop_back();
                carried_trace_ = std::move(pending.trace);
                std::rethrow_exception(pending.error);
            }
                VM_NEXT();

            VM_CASE(OP_TRUNCATE): {
                interpreter::NaabVal* keep = frame->slots + arg;
                closeUpvalues(keep);
                while (stack_top_ > keep) pop();
            }
                VM_NEXT();

            VM_CASE(OP_CHECK_RETURN): {
                if (frame->function->declared_types && !frame->function->is_generator) {
                    std::string terr = ::naab::types::returnTypeError(
                        arg == 0 ? peek(0) : interpreter::NaabVal::makeNull(),
                        frame->function->return_type, frame->function->name);
                    if (!terr.empty()) runtimeError("%s", terr.c_str());
                }
            }
                VM_NEXT();

            VM_CASE(OP_TRY_END): {
                if (!exception_handlers_.empty()) {
                    exception_handlers_.pop_back();
                }
            }
                VM_NEXT();

            VM_CASE(OP_THROW): {
                // V-TAINT-THROW: preserve taint across throw/catch to prevent laundering
                bool was_tainted = governance_ ? peekTaint(0) : false;
                interpreter::NaabVal exception = pop();
                // Unwind to nearest exception handler -- one this invocation
                // pushed. With none, leave run() carrying the value: a nested
                // run()'s caller restores the VM and the run() that owns the
                // handler delivers it (A41). One that guards a catch block
                // keeps the error itself, so it is raised as one (A351).
                if (exception_handlers_.size() <= handler_floor ||
                    exception_handlers_.back().guards_catch) {
                    throw VMThrownValue("Uncaught exception: " + exception.toString() +
                                        stackTraceText(), exception, was_tainted);
                }
                frame = deliverToHandler(exception, was_tainted, nullptr, "");
            }
                VM_NEXT();

            // ====== Structs ======

            VM_CASE(OP_STRUCT_NEW): {
                // TOS = struct definition dict; clone it as a new instance
                interpreter::NaabVal def = pop();
                if (!def.isDict()) {
                    runtimeError("OP_STRUCT_NEW: expected struct definition dict");
                }
                auto& src = def.asDictConst();
                // V-GOV-023: Enforce governance array size limit on struct creation
                naab::limits::checkArraySize(src.size());
                if (governance_ && governance_->isActive()) {
                    std::string gerr = governance_->checkArraySize(src.size());
                    if (!gerr.empty()) runtimeError("%s", gerr.c_str());
                }
                std::unordered_map<std::string, interpreter::NaabVal> instance(src.begin(), src.end());
                push(interpreter::NaabVal::makeDict(std::move(instance)));
            }
                VM_NEXT();

            VM_CASE(OP_CHECK_TYPE): {
                // A310: `let x: T` or a struct literal's field; TOS stays.
                const auto& sites = frame->function->type_sites;
                if (arg < sites.size()) {
                    const auto& site = sites[arg];
                    std::string terr = site.is_field
                        ? ::naab::types::fieldTypeError(peek(0), site.type, site.name, site.owner)
                        : ::naab::types::variableTypeError(peek(0), site.type, site.name);
                    if (!terr.empty()) runtimeError("%s", terr.c_str());
                }
            }
                VM_NEXT();

            VM_CASE(OP_STRUCT_INIT_FIELD): {
                // Pop value, set field on TOS struct instance
                // Taint: if value is tainted, struct instance becomes tainted
                bool field_taint = governance_ ? peekTaint(0) : false;
                interpreter::NaabVal val = pop();
                std::string name = READ_CONSTANT(arg).toString();
                interpreter::NaabVal& instance = peek(0);
                if (!instance.isDict()) {
                    runtimeError("OP_STRUCT_INIT_FIELD: expected struct instance");
                }
                instance.asDict()[name] = val;
                if (governance_ && field_taint) peekTaint(0) = true;
            }
                VM_NEXT();

            // ====== Polyglot ======

            VM_CASE(OP_POLYGLOT): {
                // arg: [info_idx:16][num_vars:8]
                int info_idx = (arg >> 8) & 0xFFFF;
                int num_vars = arg & 0xFF;
                interpreter::NaabVal block_info = READ_CONSTANT(info_idx);
                // Collect bound variable values and taint from stack
                std::vector<interpreter::NaabVal> bound_vals;
                std::vector<bool> bound_taints;
                for (int i = num_vars - 1; i >= 0; i--) {
                    bound_vals.push_back(peek(i));
                    bound_taints.push_back(governance_ ? peekTaint(i) : false);
                }
                auto* pre_pop_stack_top = stack_top_;
                for (int i = 0; i < num_vars; i++) pop();

                // V-VM-001/V-VM-004: Guard polyglot info dict access
                if (!block_info.isDict()) {
                    runtimeError("Internal error: Expected dict constant for polyglot block info, got %s",
                                 block_info.getTypeName().c_str());
                }
                auto& info = block_info.asDictConst();
                auto lang_it = info.find("language");
                auto code_it = info.find("code");
                if (lang_it == info.end() || code_it == info.end()) {
                    runtimeError("Internal error: malformed polyglot block info");
                }
                // A301: a short tag with no executor of its own (`py`, `js`)
                // becomes the name its executor is registered under, so every
                // step below -- bound variables, result handling -- sees it.
                std::string language = runtime::LanguageRegistry::instance().resolveTag(
                    lang_it->second.toString());
                std::string raw_code = code_it->second.toString();
                std::string return_type;
                auto rt_it = info.find("return_type");
                if (rt_it != info.end()) return_type = rt_it->second.toString();

                // Get bound variable names
                std::vector<std::string> bound_var_names;
                auto bv_it = info.find("bound_vars");
                if (bv_it != info.end() && bv_it->second.isList()) {
                    for (auto& v : bv_it->second.asListConst()) {
                        bound_var_names.push_back(v.toString());
                    }
                }

                // Governance: check polyglot block
                auto line_it = info.find("__line__");
                int polyglot_gov_line = (line_it != info.end() && line_it->second.isInt())
                    ? static_cast<int>(line_it->second.asInt())
                    : CURRENT_CHUNK().getLine(
                          static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                if (governance_) {
                    governance_->reloadIfChanged();
                    // Function attribution: the VM DERIVES the stack from
                    // frames_ at each governed site rather than maintaining it.
                    // Without a sync here the stack is whatever the last governed
                    // STDLIB call left behind, so a polyglot block is attributed
                    // to an unrelated function -- measured: a <<shell>> block in
                    // bravo() reported as 'alpha' on the VM while the tree-walker
                    // (RAII, continuously maintained) correctly said 'bravo'.
                    if (governance_->functionAttributionEnabled()) {
                        governance_->syncFunctionStack(
                            [this](size_t i) -> const std::string& {
                                return frames_[i].function->name;
                            }, frame_count_);
                    }
                    int gov_line = polyglot_gov_line;
                    // No location is set here (A171): checkPolyglotBlock() scopes
                    // the block's own for its checks, and every check after it --
                    // the block count, the output cap, the audit trail -- takes
                    // this instruction's from VM::run()'s location provider.
                    // Gates: languages.allowed / languages.blocked and the
                    // per-language rules. reloadIfChanged() above deliberately
                    // stays OUTSIDE this gate -- it maintains engine state
                    // rather than render a verdict.
                    std::string err = governance_->isActive()
                        ? governance_->checkPolyglotBlock(language, raw_code, current_file_,
                                                          gov_line, bound_var_names.size())
                        : std::string();
                    if (!err.empty()) runtimeError("%s", err.c_str());
                    // Gates: limits.execution.polyglot_blocks. Named with a verb my
                    // ->check* sweep did not match, so it was missed on the first pass.
                    std::string count_err = governance_->isActive()
                        ? governance_->incrementAndCheckPolyglotBlockCount(language, raw_code, gov_line)
                        : std::string();
                    if (!count_err.empty()) runtimeError("%s", count_err.c_str());

                    // Rate limiting for polyglot execution
                    // Gates: limits.rate.max_polyglot_per_second.
                    if (governance_->isActive()) {
                        std::string rate_err = governance_->checkPolyglotRate();
                        if (!rate_err.empty()) runtimeError("%s", rate_err.c_str());
                    }

                    // Taint sink check: block tainted variables from reaching polyglot blocks.
                    // Judged by each bound VALUE's own taint, which every read route sets
                    // (OP_GET_LOCAL and OP_GET_UPVALUE from the slot, OP_GET_GLOBAL from the
                    // global's name at read time). It also looked the variable's NAME up in
                    // the engine's run-wide set and wrote it there when it flagged one,
                    // never clearing it (f6e5f3b8, "temporarily"), so after one refused and
                    // caught binding every later variable of that name was flagged, a clean
                    // local included (A121(b); the owner's decision 2026-11-08).
                    if (governance_->isActive()) {
                        const std::string sink_type = taint::polyglotSinkType(language);
                        for (size_t bi = 0; bi < bound_var_names.size(); bi++) {
                            bool is_tainted = bi < bound_taints.size() && bound_taints[bi];
                            if (is_tainted) {
                                // Look up lineage from the bound variable's stack offset
                                std::string origin_func;
                                std::string origin_arg;
                                if (!taint_lineage_map_.empty()) {
                                    // Guard: num_vars must not exceed stack depth
                                    ptrdiff_t stack_depth = stack_top_ - stack_.get();
                                    if (stack_depth < num_vars) {
                                        runtimeError("Internal error: stack underflow in polyglot bound variable lookup");
                                    }
                                    // bound vars were at stack positions before pop: pre_pop_stack_top - num_vars + bi
                                    size_t var_offset = static_cast<size_t>(
                                        (pre_pop_stack_top - num_vars + static_cast<int>(bi)) - stack_.get());
                                    auto lit = taint_lineage_map_.find(var_offset);
                                    if (lit != taint_lineage_map_.end()) {
                                        origin_func = lit->second.source_func;
                                        origin_arg = lit->second.source_arg;
                                    }
                                }
                                std::string terr = governance_->checkTaintedValueAtSink(
                                    bound_var_names[bi], sink_type, current_file_, gov_line,
                                    origin_func, origin_arg);
                                if (!terr.empty()) runtimeError("%s", terr.c_str());
                            }
                        }
                    }
                }

                // Behavioral sequence: emit shell/polyglot exec event
                // Check return: if BSD fires here the action must abort before the shell runs
                if (governance_) {
                    std::string bsd_block = governance_->emitPolyglotEvent(
                        language, current_file_, polyglot_gov_line);
                    if (!bsd_block.empty()) runtimeError("%s", bsd_block.c_str());
                }

                // Enterprise Security: Activate sandbox for polyglot execution
                auto& sandbox_manager = security::SandboxManager::instance();
                security::SandboxConfig sandbox_config = security::ScopedSandbox::effectiveConfig();
                if (governance_ && governance_->getTimeoutSeconds() > 0) {
                    sandbox_config.max_cpu_seconds = governance_->getTimeoutSeconds();
                }
                security::ScopedSandbox scoped_sandbox(sandbox_config);

                // Get executor from LanguageRegistry
                auto& registry = runtime::LanguageRegistry::instance();
                auto* executor = registry.getExecutor(language);
                if (!executor) {
                    std::string msg = "No executor found for language: " + language + "\n\n";
                    if (language == "python") msg += "  Ensure python3 is in PATH\n";
                    else if (language == "go") msg += "  Install: pkg install golang\n";
                    else if (language == "javascript" || language == "js") msg += "  Ensure node is in PATH\n";
                    else if (language == "nim") msg += "  Install: pkg install nim\n";
                    msg += "  Verify: which " + language + "\n";
                    runtimeError("%s", msg.c_str());
                }

                // Build variable declarations. SQL is the exception: its bound
                // variables become SQLite parameters, never text spliced into the
                // SQL (injection by construction) -- handed over at the call below.
                const bool is_sql = (language == "sql" || language == "sqlite");
                std::string var_declarations = is_sql ? std::string() : buildVarDeclarations(
                    language, bound_var_names, bound_vals);

                // Strip common indentation from code
                std::string code = stripCommonIndent(raw_code);

                // PHP's naab_return() is a binding like the variables: it goes
                // after the block's opener, which injectPhpBindings() places.
                // Prepended before a block's own opener it would be printed as
                // text (traced; A128).
                const bool php_naab_return = language == "php" &&
                    raw_code.find("naab_return") != std::string::npos;
                if (php_naab_return) {
                    var_declarations = "function naab_return($data) { echo \"__NAAB_RETURN__:\" . "
                        "json_encode($data) . \"\\n\"; }\n" + var_declarations;
                }

                // Inject declarations (header-aware for Go/PHP)
                std::string final_code;
                if (!var_declarations.empty() &&
                    (language == "go" || language == "php")) {
                    final_code = injectAfterHeaders(var_declarations, code, language);
                } else {
                    final_code = var_declarations + code;
                }

                // Phase 12: Inject naab_return() helper function per language
                // (mirrors polyglot.cpp:251-292)
                bool code_uses_naab_return = (raw_code.find("naab_return") != std::string::npos);
                if (code_uses_naab_return) {
                    std::string helper;
                    if (language == "python") {
                        if (!return_type.empty()) {
                            helper = "def naab_return(data):\n    import json as __nrj\n    print(__nrj.dumps(data) if not isinstance(data, str) else data)\n";
                        } else {
                            helper = "def naab_return(data):\n    return data\n";
                        }
                    } else if (language == "javascript" || language == "js") {
                        helper = "function naab_return(data) { return data; }\n";
                    } else if (language == "typescript" || language == "ts") {
                        helper = "function naab_return(data) { return data; }\n";
                    } else if (language == "shell" || language == "sh" || language == "bash") {
                        helper = "naab_return() { echo \"__NAAB_RETURN__:$1\"; }\n";
                    } else if (language == "ruby") {
                        helper = "require 'json'\ndef naab_return(data); puts \"__NAAB_RETURN__:\" + data.to_json; end\n";
                    } else if (language == "php") {
                        helper = "";  // placed with the bindings, above
                    } else if (language == "rust") {
                        helper = "macro_rules! naab_return { ($val:expr) => { println!(\"__NAAB_RETURN__:{}\", $val); }; }\n";
                    } else if (language == "cpp" || language == "c++") {
                        helper = "#include <sstream>\n#define naab_return(val) do { std::ostringstream __os; __os << \"__NAAB_RETURN__:\" << (val); std::cout << __os.str() << std::endl; } while(0)\n";
                    }
                    if (!helper.empty()) {
                        final_code = helper + final_code;
                    }
                }

                // Handle -> JSON return type for Python
                if (!return_type.empty() && language == "python") {
                    // Auto-wrap last bare expression in print()
                    // Supports multi-line expressions (e.g., print(json.dumps({\n...\n})))
                    auto bracketDepth = [](const std::string& s) -> int {
                        int depth = 0;
                        bool in_string = false;
                        char string_char = 0;
                        for (size_t j = 0; j < s.size(); ++j) {
                            char c = s[j];
                            if (in_string) {
                                if (c == '\\' && j + 1 < s.size()) { ++j; continue; }
                                if (c == string_char) in_string = false;
                                continue;
                            }
                            if (c == '"' || c == '\'') { in_string = true; string_char = c; continue; }
                            if (c == '#') break;
                            if (c == '(' || c == '[' || c == '{') ++depth;
                            else if (c == ')' || c == ']' || c == '}') --depth;
                        }
                        return depth;
                    };

                    std::istringstream iss(final_code);
                    std::string line;
                    std::vector<std::string> fc_lines;
                    while (std::getline(iss, line)) fc_lines.push_back(line);
                    for (int li = static_cast<int>(fc_lines.size()) - 1; li >= 0; --li) {
                        std::string trimmed = fc_lines[li];
                        size_t start = trimmed.find_first_not_of(" \t");
                        if (start == std::string::npos) continue;
                        trimmed = trimmed.substr(start);
                        if (trimmed[0] == '#') continue;
                        if (trimmed.substr(0, 7) == "import " || trimmed.substr(0, 5) == "from ") continue;
                        if (trimmed.substr(0, 6) == "print(" || trimmed.substr(0, 7) == "print (") break;
                        if (trimmed.find('=') != std::string::npos && trimmed.find("==") == std::string::npos
                            && trimmed.find("!=") == std::string::npos && trimmed.find(">=") == std::string::npos
                            && trimmed.find("<=") == std::string::npos) break;
                        if (trimmed.substr(0, 3) == "if " || trimmed.substr(0, 4) == "for "
                            || trimmed.substr(0, 6) == "while " || trimmed.substr(0, 4) == "def "
                            || trimmed.substr(0, 6) == "class " || trimmed.substr(0, 4) == "try:"
                            || trimmed.substr(0, 7) == "except:" || trimmed.substr(0, 7) == "except "
                            || trimmed.substr(0, 4) == "with ") break;

                        int end_depth = bracketDepth(trimmed);
                        if (end_depth < 0) {
                            // Multi-line expression — walk backwards to find start
                            int cumulative_depth = end_depth;
                            int expr_start = li;
                            for (int j = li - 1; j >= 0 && cumulative_depth < 0; --j) {
                                std::string jtrimmed = fc_lines[j];
                                size_t jstart = jtrimmed.find_first_not_of(" \t");
                                if (jstart == std::string::npos) continue;
                                cumulative_depth += bracketDepth(jtrimmed.substr(jstart));
                                expr_start = j;
                            }
                            // Check if expr_start already has print()
                            std::string es_trimmed = fc_lines[expr_start];
                            size_t es_start = es_trimmed.find_first_not_of(" \t");
                            if (es_start != std::string::npos) es_trimmed = es_trimmed.substr(es_start);
                            if (es_trimmed.substr(0, 6) != "print(" && es_trimmed.substr(0, 7) != "print (") {
                                size_t sstart = fc_lines[expr_start].find_first_not_of(" \t");
                                std::string leading = (sstart != std::string::npos)
                                    ? fc_lines[expr_start].substr(0, sstart) : "";
                                std::string strimmed = (sstart != std::string::npos)
                                    ? fc_lines[expr_start].substr(sstart) : fc_lines[expr_start];
                                bool is_structured = (!strimmed.empty() && (strimmed[0] == '{' || strimmed[0] == '['));
                                if (is_structured) {
                                    fc_lines[expr_start] = leading + "print(__import__('json').dumps(" + strimmed;
                                    fc_lines[li] = fc_lines[li] + "))";
                                } else {
                                    fc_lines[expr_start] = leading + "print(" + strimmed;
                                    fc_lines[li] = fc_lines[li] + ")";
                                }
                            }
                        } else {
                            std::string leading = fc_lines[li].substr(0, start);
                            bool is_structured = (!trimmed.empty() && (trimmed[0] == '{' || trimmed[0] == '['));
                            if (is_structured) {
                                fc_lines[li] = leading + "print(__import__('json').dumps(" + trimmed + "))";
                            } else {
                                fc_lines[li] = leading + "print(" + trimmed + ")";
                            }
                        }
                        break;
                    }
                    final_code.clear();
                    for (size_t li = 0; li < fc_lines.size(); ++li) {
                        if (li > 0) final_code += "\n";
                        final_code += fc_lines[li];
                    }
                    final_code += "\n";

                    // Python inside this process: redirect stdout to buffer, parse JSON, return via C API
                    if (naabPythonLoad()) {
                        std::string preamble =
                            "import sys as __naab_sys, io as __naab_io, json as __naab_json\n"
                            "__naab_buf = __naab_io.StringIO()\n"
                            "__naab_orig = __naab_sys.stdout\n"
                            "__naab_sys.stdout = __naab_buf\n";
                        std::string postamble =
                            "\n__naab_sys.stdout = __naab_orig\n"
                            "__naab_captured = __naab_buf.getvalue().strip().split('\\n')\n"
                            "__naab_result = None\n"
                            "for __naab_l in reversed(__naab_captured):\n"
                            "    __naab_l = __naab_l.strip()\n"
                            "    if not __naab_l:\n"
                            "        continue\n"
                            "    try:\n"
                            "        __naab_result = __naab_json.loads(__naab_l)\n"
                            "        break\n"
                            "    except:\n"
                            "        __naab_sys.stdout.write(__naab_l + '\\n')\n"
                            "__naab_result\n";
                        final_code = preamble + final_code + postamble;
                    }
                    // Through python3: the auto-wrap above added print() to last expression,
                    // which writes directly to subprocess stdout. No preamble/postamble needed.
                }

                // Execute via language executor
                auto polyglot_exec_start = std::chrono::steady_clock::now();
                try {
                    if (is_sql) {
                        runtime::SqlBindings sql_bindings;
                        for (size_t bi = 0; bi < bound_var_names.size() && bi < bound_vals.size(); bi++)
                            sql_bindings.emplace_back(bound_var_names[bi], bound_vals[bi]);
                        runtime::setPendingSqlBindings(std::move(sql_bindings));
                    }
                    interpreter::NaabVal result;
                    governance::underBlockTimeLimit(governance_, language,
                        CURRENT_CHUNK().getLine(static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1),
                        [&] { result = executor->executeWithReturn(final_code); });
                    // ShellResult: unwrap to stdout, or throw on a failed command.
                    // The VM never did -- only the tree-walker checked it.
                    runtime::unwrapShellResult(result);

                    // Post-execution: parse JSON output for -> JSON blocks
                    // Strategy 1: Check captured output buffer
                    std::string captured = executor->getCapturedOutput();
                    bool json_parsed = false;
                    if (!captured.empty()) {
                        auto polyglot_result = runtime::parsePolyglotOutput(captured, return_type);
                        if (!polyglot_result.return_value.isNull()) {
                            result = polyglot_result.return_value;
                            json_parsed = true;
                        }
                        if (!polyglot_result.log_output.empty()) {
                            std::cout << polyglot_result.log_output << std::flush;
                        }
                    }

                    // Strategy 2: If result is a string, check for sentinel or try JSON parse
                    if (!json_parsed && !result.isNull() && result.isString()) {
                        const auto& str_val = result.asString();
                        if (str_val.find("__NAAB_RETURN__:") != std::string::npos) {
                            auto polyglot_result = runtime::parsePolyglotOutput(str_val, return_type);
                            if (!polyglot_result.return_value.isNull()) {
                                result = polyglot_result.return_value;
                                json_parsed = true;
                            }
                            // What the block printed beside its value, as the
                            // tree-walker prints it: the VM dropped it, so a
                            // shell block that echoed a line and returned
                            // through the sentinel lost the line (A226(b)).
                            // The executor trimmed the value's last newline, so
                            // the last line is ended here.
                            if (!polyglot_result.log_output.empty()) {
                                std::cout << runtime::endedLines(polyglot_result.log_output) << std::flush;
                            }
                        } else if (!return_type.empty()) {
                            auto polyglot_result = runtime::parsePolyglotOutput(str_val, return_type);
                            if (!polyglot_result.return_value.isNull()) {
                                result = polyglot_result.return_value;
                                json_parsed = true;
                            }
                        }
                    }

                    // The block's text is its value: a statement shows it, an
                    // expression only hands it over (A364).
                    if (const std::string text = executor->takeTextGivenAsValue();
                        !text.empty() && !json_parsed &&
                        decodeOp(*frame->ip) == OpCode::OP_POP) {
                        std::cout << runtime::endedLines(text) << std::flush;
                    }

                    // Phase 12: Contract violation — -> JSON declared but no JSON produced
                    if (!return_type.empty() && return_type == "JSON") {
                        bool has_valid_result = json_parsed || (!result.isNull() && !result.isString());
                        if (!has_valid_result) {
                            std::string err = "Block contract violation: <<" + language +
                                " -> JSON>> expected a JSON return value, "
                                "but no valid JSON was found in stdout.\n\n"
                                "  The '-> JSON' header means the block MUST output valid JSON.\n"
                                "  The last printed line must be a JSON string.\n\n"
                                "  Common fixes:\n"
                                "  - Use naab_return({key: value}) for structured data\n"
                                "  - Use print(json.dumps(data)) for Python\n"
                                "  - Use JSON.stringify(data) for JavaScript\n";
                            runtimeError("%s", err.c_str());
                        }
                    }

                    {
                        std::string size_err = foreignResultError(governance_, language, result,
                                                               polyglot_gov_line);
                        if (!size_err.empty()) runtimeError("%s", size_err.c_str());
                    }
                    // Output baselines: the tree-walker's check, which the VM
                    // never ran (A56).
                    if (governance_) {
                        // Keyed by the values bound into the block too (A143).
                        std::vector<std::pair<std::string, interpreter::NaabVal>> bl_inputs;
                        for (size_t bi = 0; bi < bound_var_names.size() && bi < bound_vals.size(); bi++)
                            bl_inputs.emplace_back(bound_var_names[bi], bound_vals[bi]);
                        std::string bl_err = governance_->checkOutputBaseline(
                            language, raw_code, result, polyglot_gov_line, bl_inputs);
                        if (!bl_err.empty()) runtimeError("%s", bl_err.c_str());
                    }

                    push(result);
                    // V-GOV-006: All polyglot block outputs are unconditionally tainted when
                    // governance is active. Foreign-language data is untrusted by definition —
                    // the marshalling layer (JSON/subprocess) cannot preserve taint metadata,
                    // so we conservatively taint all cross-language return values.
                    if (governance_ && governance_->isActive()) {
                        peekTaint(0) = true;

                        // Pass 2: Record polyglot execution for post-execution audit
                        auto polyglot_exec_end = std::chrono::steady_clock::now();
                        int64_t duration_us = std::chrono::duration_cast<std::chrono::microseconds>(
                            polyglot_exec_end - polyglot_exec_start).count();
                        governance::PolyglotExecutionRecord rec;
                        rec.language = language;
                        rec.runtime_version = executor->getRuntimeVersion();
                        rec.source_line = polyglot_gov_line;
                        rec.duration_us = duration_us;
                        rec.file = current_file_;
                        rec.bound_vars = bound_var_names;
                        rec.bound_tainted = bound_taints;
                        rec.captured_output = captured;
                        rec.final_code = final_code;
                        rec.contract_verified = json_parsed;
                        rec.exit_code = executor->getLastExitCode();
                        governance_->addPolyglotExecution(rec);
                        // The audit trail's entry (audit.log_events.polyglot_executed
                        // / polyglot_timing). Only the tree-walker wrote it, so an
                        // enforce run -- VM only -- recorded no polyglot execution.
                        governance_->logPolyglotExecution(language, bound_var_names, duration_us,
                                                          current_file_, polyglot_gov_line,
                                                          rec.runtime_version);
                    }
                } catch (const governance::GovernanceHardError&) {
                    throw;  // uncatchable — propagate to main
                } catch (const std::exception& e) {
                    // What the block printed before it failed is printed now:
                    // left in the buffer, it came out with the next block of
                    // the language, or not at all (A348(a)).
                    std::cout << runtime::endedLines(executor->takeOutputOfFailedBlock()) << std::flush;
                    runtimeError("Polyglot %s error: %s", language.c_str(), e.what());
                }
            }
                VM_NEXT();

            VM_CASE(OP_RUNTIME_START): {
                // Phase 12: Persistent runtime declaration
                // Packed: name_idx in upper 12 bits, lang_idx in lower 12 bits
                uint32_t name_idx = (arg >> 12) & 0xFFF;
                uint32_t lang_idx = arg & 0xFFF;
                const std::string& name = READ_CONSTANT_STRING(name_idx);
                const std::string language = runtime::LanguageRegistry::instance().resolveTag(
                    READ_CONSTANT_STRING(lang_idx));

                if (named_runtimes_.count(name)) {
                    runtimeError("Runtime error: Runtime '%s' already exists.\n\n"
                        "  Each runtime name must be unique. Use a different name:\n"
                        "    runtime %s2 = %s.start()\n",
                        name.c_str(), name.c_str(), language.c_str());
                }

                auto& registry = runtime::LanguageRegistry::instance();
                auto* executor = registry.getExecutor(language);
                if (!executor) {
                    runtimeError("Runtime error: Unknown language '%s' for persistent runtime.\n\n"
                        "  Supported languages: python, javascript, js, shell, bash, sh,\n"
                        "    rust, go, cpp, csharp, cs, ruby, php, typescript, ts\n\n"
                        "  Example: runtime py = python.start()\n", language.c_str());
                }

                PersistentRuntime rt;
                rt.language = language;
                rt.executor = executor;
                rt.code_buffer = "";
                named_runtimes_[name] = std::move(rt);

                // Define as global string marker for .exec() dispatch
                bindGlobal(*frame->names, name,
                           interpreter::NaabVal::makeString("__NAAB_RUNTIME__:" + name));
            }
                VM_NEXT();

            VM_CASE(OP_IMPORT): {
                // arg = constant index of module path string
                std::string module_path = READ_CONSTANT_STRING(arg);

                last_import_.reset();
                imported_name_.clear();

                // Loaded already?
                auto loaded_it = modules_.find(module_path);
                if (loaded_it != modules_.end()) {
                    bindModule(loaded_it->second);
                    goto done_import;
                }

                // Try stdlib fallback
                std::string bare_name = module_path;
                if (bare_name.size() > 5 && bare_name.substr(bare_name.size() - 5) == ".naab") {
                    bare_name = bare_name.substr(0, bare_name.size() - 5);
                }
                auto last_slash = bare_name.rfind('/');
                if (last_slash != std::string::npos) {
                    bare_name = bare_name.substr(last_slash + 1);
                }
                if (stdlib_ && stdlib_->hasModule(bare_name)) {
                    // Push stdlib marker as module
                    push(interpreter::NaabVal::makeString("__stdlib_module__:" + bare_name));
                    goto done_import;
                }

                // Resolve file path
                if (!module_resolver_) {
                    runtimeError("Module imports require a module resolver (use setModuleResolver())");
                }

                std::filesystem::path current_dir;
                if (!current_file_.empty()) {
                    current_dir = std::filesystem::path(current_file_).parent_path();
                } else {
                    current_dir = std::filesystem::current_path();
                }

                auto resolved = module_resolver_->resolve(module_path, current_dir);
                if (!resolved) {
                    // Check common aliases from other languages
                    static const std::unordered_map<std::string, std::string> module_aliases = {
                        {"fs", "file"}, {"os", "env"}, {"re", "regex"},
                        {"console", "io"}, {"sys", "env"}, {"system", "process"},
                        {"random", "math"}, {"datetime", "time"}, {"net", "http"},
                    };
                    auto alias_it = module_aliases.find(bare_name);
                    if (alias_it != module_aliases.end()) {
                        runtimeError("Module not found: %s\n\n  Did you mean: use %s\n"
                            "  NAAb's '%s' module provides this functionality.",
                            module_path.c_str(), alias_it->second.c_str(), alias_it->second.c_str());
                    }
                    runtimeError("Module not found: %s", module_path.c_str());
                }

                // naab-29 D-10: Symlink escape protection — check BEFORE canonicalization
                if (governance_ && governance_->isActive() &&
                    !governance_->getRules().capabilities.filesystem.allow_symlinks) {
                    std::error_code ec;
                    if (std::filesystem::is_symlink(*resolved, ec)) {
                        auto target = std::filesystem::read_symlink(*resolved, ec);
                        runtimeError("Import error: symlink imports are blocked by governance policy\n\n"
                                     "  Path: %s\n"
                                     "  Target: %s\n",
                                     resolved->c_str(), target.string().c_str());
                    }
                }

                std::string canonical = modules::ModuleResolver::canonicalizePath(*resolved);

                // Load, compile, and execute the module, unless another spelling
                // of its path already did; remember it under this one too.
                auto loaded = importModule(canonical);
                modules_[module_path] = loaded;

                // Re-register function evaluator — module VM may have overwritten it
                // (module VM shares stdlib_ and its execute() sets the evaluator to
                //  capture module VM's 'this', which becomes dangling after module VM dies)
                wireArrayEvaluator();

                bindModule(loaded);
            }
            done_import:
                VM_NEXT();

            VM_CASE(OP_IMPORT_NAME): {
                // arg = constant index of name to extract
                // Module dict stays on stack — we push the extracted value on top
                std::string name = READ_CONSTANT_STRING(arg);
                auto& module_val = peek(0);  // Module is on top of stack

                if (module_val.isDict()) {
                    auto& dict = module_val.asDict();
                    auto it = dict.find(name);
                    if (it != dict.end()) {
                        // A224: a named import is decided per name -- the
                        // module's own export, not the whole module dict.
                        bool export_tainted = importedExportTainted(module_val, name);
                        // Push extracted value on top (module stays below)
                        push(it->second);
                        if (export_tainted) peekTaint(0) = true;
                        imported_name_ = name;  // for the OP_DEFINE_GLOBAL that follows
                    } else {
                        runtimeError("Module does not export '%s'", name.c_str());
                    }
                } else if (module_val.isString()) {
                    std::string marker = module_val.asString();
                    if (marker.substr(0, 18) == "__stdlib_module__:") {
                        push(interpreter::NaabVal::makeString(marker + "." + name));
                    } else {
                        runtimeError("Cannot extract '%s' from non-module value", name.c_str());
                    }
                } else {
                    runtimeError("Cannot extract '%s' from non-module value", name.c_str());
                }
            }
                VM_NEXT();

            VM_CASE(OP_IMPORT_WILDCARD): {
                // arg = constant index (unused for now, could be alias)
                auto module_val = pop();
                if (module_val.isDict()) {
                    auto& dict = module_val.asDict();
                    for (auto& [name, val] : dict) {
                        // Skip internal metadata keys
                        if (name.substr(0, 2) == "__") continue;
                        own_names_.insert(name);
                        bindGlobal(*frame->names, name, val).tainted =
                            importedExportTainted(module_val, name);
                        // A224: each name this binds carries its export's taint,
                        // by name, as OP_DEFINE_GLOBAL records a global's. A
                        // precaution: the compiler emits this opcode only for
                        // `import *` without an alias, which the parser refuses.
                        if (importedExportTainted(module_val, name))
                            governance_->markTainted(name, "module export", "", current_file_, 0);
                    }
                } else {
                    runtimeError("Wildcard import requires a module dict");
                }
            }
                VM_NEXT();

            VM_CASE(OP_EXPORT_NAME): {
                // No-op for now — all globals are accessible
            }
                VM_NEXT();

            VM_CASE(OP_AWAIT): {
                interpreter::NaabVal val = pop();
                if (val.isFuture()) {
                    auto& future_val = val.asFuture();
                    try {
                        // Deep-copy result so main VM owns all handles
                        // (async VM's handles may be freed after it exits)
                        push(future_val->future.get().deepCopy());
                        // The async fn's return taint (its worker sets it).
                        if (governance_ && future_val->return_tainted &&
                            future_val->return_tainted->load()) peekTaint(0) = true;
                    } catch (const governance::GovernanceHardError&) {
                        throw;  // uncatchable — propagate to main
                    } catch (const VMThrownValue& t) {
                        // The async fn threw a value it did not catch. It used
                        // to become an "Await error" message dict like any other
                        // error; run() now delivers it to this frame's catch as
                        // the value itself, copied to this thread, with its taint
                        // -- as the tree-walker does (A59(a)). Uncaught, the
                        // message keeps the await site.
                        throw VMThrownValue(
                            "Await error: " + future_val->description + " failed\n  Cause: " +
                                t.what() + stackTraceText(),
                            t.value.deepCopy(), t.tainted);
                    } catch (const std::exception& e) {
                        runtimeError("Await error: %s failed\n  Cause: %s",
                                     future_val->description.c_str(), e.what());
                    }
                } else {
                    // await on non-future = identity (pass through)
                    push(val);
                }
            }
                VM_NEXT();

            VM_CASE(OP_YIELD): {
                if (governance_ && peekTaint(0)) generator_yield_tainted_ = true;
                interpreter::NaabVal val = pop();
                if (generator_values_) {
                    generator_values_->push_back(val);
                } else {
                    runtimeError("'yield' used outside of a generator function");
                }
                // yield is an expression — push null as its result value
                // (ExprStmt will OP_POP this)
                push(interpreter::NaabVal::makeNull());
            }
                VM_NEXT();

            // Pre-flight taint mark: compiler detected static taint in RHS expression
            vm_OP_GOV_TAINT_MARK:
            {
                // Mark TOS as tainted on the shadow taint stack
                if (governance_) peekTaint(0) = true;
            }
                VM_NEXT();

            // Clear taint on TOS after sanitizer call — mirrors tree-walker's clearTaint()
            vm_OP_GOV_TAINT_CLEAR:
            {
                if (governance_) peekTaint(0) = false;
            }
                VM_NEXT();

            // Finding G: Check if tainted TOS value reaches a sink at assignment point
            vm_OP_GOV_TAINT_CHECK_ASSIGN:
            {
                if (governance_ && governance_->isActive() && peekTaint(0)) {
                    std::string var_name = READ_CONSTANT(arg).toString();
                    int gov_line = CURRENT_CHUNK().getLine(
                        static_cast<int>(frame->ip - CURRENT_CHUNK().code.data()) - 1);
                    // A65: the value is tainted (peekTaint above), so decide on that.
                    // checkTaintedSink() looked the TARGET name up in the engine's
                    // shared taint set, which the VM writes only for a global and
                    // only after this check: a local's first tainted assignment
                    // passed the sink (observed), and another thread's clear of
                    // the same name could land between mark and lookup.
                    std::string origin_func = governance_->lastTaintSource(), origin_arg;
                    if (!taint_lineage_map_.empty()) {
                        size_t tos = static_cast<size_t>((stack_top_ - 1) - stack_.get());
                        auto lit = taint_lineage_map_.find(tos);
                        if (lit != taint_lineage_map_.end()) {
                            origin_func = lit->second.source_func;
                            origin_arg = lit->second.source_arg;
                        }
                    }
                    std::string terr = governance_->checkTaintedValueAtSink(
                        var_name, "variable.assign", current_file_, gov_line, origin_func, origin_arg);
                    if (!terr.empty()) runtimeError("%s", terr.c_str());
                }
            }
                VM_NEXT();

            // Reserved opcodes — no-op (compiler doesn't emit these).
            // OP_GOV_CHECK_FUNC: reserved for future per-function governance
            // policy (e.g. govern.json "function_rules"). Not emitted by compiler.
            // VM already enforces function contracts via checkFunctionContract()
            // and checkFunctionInputContract() at call sites. Post-v1.0.
            vm_STUB_NOP:
                VM_NEXT();

            // Truly unimplemented opcodes
            VM_DEFAULT: {
                runtimeError("Unimplemented opcode: %d", static_cast<int>(op));
            }
#ifndef USE_COMPUTED_GOTO
        }  // end switch
#endif
      } catch (const governance::GovernanceHardError&) {
        throw;  // uncatchable — bypass NAAb exception handlers entirely
      } catch (const VMThrownValue& t) {
        carried_trace_.clear();
        // A NAAb throw carried out of a callback's run() (OP_THROW): the
        // catch gets the thrown value itself, as for a direct throw.
        if (exception_handlers_.size() > handler_floor) {
            // V-TAINT-THROW across the callback
            frame = deliverToHandler(t.value, t.tainted, std::current_exception(), "");
        } else {
            throw;
        }
      } catch (const VMException& e) {
        carried_trace_.clear();
        // Route VM runtime errors through the exception handler system
        if (exception_handlers_.size() > handler_floor) {
            // The error as a dict with "message" key (matching tree-walker)
            std::unordered_map<std::string, interpreter::NaabVal> err;
            err["message"] = interpreter::NaabVal::makeString(e.what());
            frame = deliverToHandler(interpreter::NaabVal::makeDict(std::move(err)), false,
                                     std::current_exception(), "");
        } else {
            throw;  // keep the type: an outer run() routes it without a second trace
        }
      } catch (const std::runtime_error& e) {
        // Route C++ exceptions (from stdlib, polyglot, etc.) through exception handlers
        // Build stack trace so caught errors include file/line context
        std::string trace = std::exchange(carried_trace_, std::string());
        if (trace.empty()) trace = stackTraceText();
        if (exception_handlers_.size() > handler_floor) {
            // The error as a dict with "message" key (matching tree-walker)
            std::unordered_map<std::string, interpreter::NaabVal> err;
            err["message"] = interpreter::NaabVal::makeString(std::string(e.what()) + trace);
            frame = deliverToHandler(interpreter::NaabVal::makeDict(std::move(err)), false,
                                     std::current_exception(), trace);
        } else {
            throw;  // Re-throw if no handler
        }
      }
    }

#undef READ_INSTR
#undef CURRENT_CHUNK
#undef VM_CASE
#undef VM_NEXT
#undef VM_DEFAULT
#ifdef USE_COMPUTED_GOTO
#undef USE_COMPUTED_GOTO
#endif
}

// ============================================================================
// Async thread isolation: deep-copy CompiledFunction tree
// ============================================================================

// Recursively deep-copies a CompiledFunction and all nested functions
// referenced by VMClosure constants. This ensures the async thread has
// its own handles for all constants, preventing cross-thread handle sharing.
static void deepCopyFunctionTree(
    CompiledFunction* src,
    std::unordered_map<CompiledFunction*, CompiledFunction*>& cache,
    std::vector<std::unique_ptr<CompiledFunction>>& owned)
{
    if (cache.count(src)) return;
    auto copy = std::make_unique<CompiledFunction>();
    CompiledFunction* copy_ptr = copy.get();
    cache[src] = copy_ptr;

    // Copy plain data fields
    copy->name = src->name;
    copy->arity = src->arity;
    copy->max_arity = src->max_arity;
    copy->local_count = src->local_count;
    copy->upvalues = src->upvalues;  // UpvalueDesc is plain data
    copy->param_types = src->param_types;
    copy->param_names = src->param_names;
    copy->return_type = src->return_type;
    copy->declared_types = src->declared_types;
    copy->type_sites = src->type_sites;
    copy->is_generator = src->is_generator;
    copy->is_async = src->is_async;
    copy->source_file = src->source_file;
    copy->source_line = src->source_line;
    copy->module_id = src->module_id;  // the async VM has its own copy of that table
    copy->local_names = src->local_names;
    copy->local_ranges = src->local_ranges;
    copy->has_main_block = src->has_main_block;

    // requires / ensures: each clause's check function is a function tree of
    // its own (its constants hold this thread's handles too).
    auto copyClauses = [&](const std::vector<ContractClause>& from, std::vector<ContractClause>& to) {
        for (const auto& c : from) {
            CompiledFunction* check = nullptr;
            if (c.check) {
                deepCopyFunctionTree(c.check, cache, owned);
                check = cache[c.check];
            }
            to.push_back(ContractClause{c.text, check});
        }
    };
    copyClauses(src->contract_requires, copy->contract_requires);
    copyClauses(src->contract_ensures, copy->contract_ensures);

    // Copy chunk: opcodes and line info are plain data
    copy->chunk.code = src->chunk.code;
    copy->chunk.lines = src->chunk.lines;
    copy->chunk.source_file = src->chunk.source_file;

    // Deep-copy default parameter chunks (constants need deep copy)
    copy->default_chunks.reserve(src->default_chunks.size());
    for (const auto& dc : src->default_chunks) {
        if (dc.has_value()) {
            Chunk dc_copy;
            dc_copy.code = dc->code;
            dc_copy.lines = dc->lines;
            dc_copy.source_file = dc->source_file;
            dc_copy.constants.reserve(dc->constants.size());
            for (const auto& c : dc->constants) {
                dc_copy.constants.push_back(c.deepCopy());
            }
            copy->default_chunks.push_back(std::move(dc_copy));
        } else {
            copy->default_chunks.push_back(std::nullopt);
        }
    }

    // First pass: recursively copy nested functions found in constants
    for (const auto& c : src->chunk.constants) {
        if (c.isVMClosure()) {
            auto& closure = c.asVMClosureConst();
            if (closure && closure->function) {
                deepCopyFunctionTree(closure->function, cache, owned);
            }
        }
    }

    // Second pass: deep-copy constants, replacing CompiledFunction* refs
    copy->chunk.constants.reserve(src->chunk.constants.size());
    for (const auto& c : src->chunk.constants) {
        if (c.isVMClosure()) {
            auto& orig_cl = c.asVMClosureConst();
            if (orig_cl && orig_cl->function && cache.count(orig_cl->function)) {
                auto new_cl = std::make_shared<VMClosure>(
                    cache[orig_cl->function],
                    orig_cl->upvalues);  // upvalues are shared_ptr, refcounted
                copy->chunk.constants.push_back(
                    interpreter::NaabVal::makeVMClosure(std::move(new_cl)));
            } else {
                copy->chunk.constants.push_back(c.deepCopy());
            }
        } else {
            copy->chunk.constants.push_back(c.deepCopy());
        }
    }

    owned.push_back(std::move(copy));
}

// ============================================================================
// Function calls
// ============================================================================

// A310: each argument a call passed against the callee's declared parameter
// type, the rule the tree-walker applies on every call path
// (naab/declared_type.h). "" when every argument is admitted.
static std::string declaredParamError(const CompiledFunction* fn,
                                      const interpreter::NaabVal* args, int argc) {
    if (!fn || !fn->declared_types) return "";
    const size_t n = std::min(static_cast<size_t>(argc < 0 ? 0 : argc), fn->param_types.size());
    for (size_t i = 0; i < n; i++) {
        std::string terr = ::naab::types::paramTypeError(
            args[i], fn->param_types[i],
            i < fn->param_names.size() ? fn->param_names[i] : std::string(), fn->name);
        if (!terr.empty()) return terr;
    }
    return "";
}

bool VM::callValue(interpreter::NaabVal callee, int argc) {
    // A contract clause calls len/type/typeof and nothing else -- checked at
    // load, and here, because a program can define its own `len` and a
    // parameter can hold any function (naab/contract_expr.h).
    if (contract_eval_depth_ > 0) {
        bool pure = false;
        if (callee.isString()) {
            const std::string& cs = callee.asString();
            pure = cs.rfind("__builtin__:", 0) == 0 &&
                   contracts::isPureContractBuiltin(cs.substr(12));
        }
        if (!pure) refuseInContractClause("call a function other than len(), type() or typeof()");
    }
    if (callee.isVMClosure()) {
        auto& closure = callee.asVMClosure();
        CompiledFunction* fn = closure->function;

        // Async function: spawn on separate thread, return FutureValue
        if (fn->is_async) {
            // A310: the declared parameter types, at the call (the tree-walker
            // runs an async fn on this thread and refuses here too)
            {
                std::string terr = declaredParamError(fn, stack_top_ - argc, argc);
                if (!terr.empty()) runtimeError("%s", terr.c_str());
            }
            // Collect args from stack — deep-copy for thread isolation
            interpreter::NaabVal* args_start = stack_top_ - argc;
            std::vector<interpreter::NaabVal> args;
            args.reserve(argc);
            // Each argument's taint goes with it to the worker, whose frame
            // then judges the result as a call on this thread does (Bundle 12);
            // the worker hands its return taint back through the future.
            std::vector<bool> arg_taint(static_cast<size_t>(argc), false);
            for (int i = 0; i < argc; i++) {
                args.push_back(args_start[i].deepCopy());
                if (governance_) arg_taint[static_cast<size_t>(i)] = peekTaint(argc - 1 - i);
            }

            // Deep-copy closure with pre-closed upvalues for the async thread.
            // Upvalue locations point into THIS VM's stack, which is invalid
            // in the async VM's separate stack. Close them now so the values
            // are self-contained in the ObjUpvalue::closed field.
            auto orig_closure = callee.asVMClosure();
            std::vector<std::shared_ptr<ObjUpvalue>> closed_upvalues;
            closed_upvalues.reserve(orig_closure->upvalues.size());
            for (auto& uv : orig_closure->upvalues) {
                auto new_uv = std::make_shared<ObjUpvalue>();
                // Deep-copy the current value for thread isolation
                new_uv->closed = uv->location->deepCopy();
                new_uv->location = &new_uv->closed;  // self-referencing
                new_uv->is_open = false;              // Mark as closed!
                // The captured value's taint, read as OP_GET_UPVALUE reads it.
                // A variable still live on this stack keeps its taint in
                // taint_stack_ (uv->tainted is written only when it closes), so
                // copying uv->tainted alone handed the async fn a clean copy of
                // a tainted local -- only the compiler's mark of the source
                // call caught it, never a value only the run knew (A129). The
                // deep copy is a new container, so a container's own mark is
                // read from the original here too.
                bool uv_tainted = uv->tainted;
                if (governance_) {
                    if (uv->is_open) {
                        size_t uv_offset = static_cast<size_t>(uv->location - stack_.get());
                        uv_tainted = taint_stack_[uv_offset];
                    }
                    uv_tainted = uv_tainted || containerTainted(*uv->location);
                }
                new_uv->tainted = uv_tainted;
                // Copy lineage for tainted upvalues
                if (uv_tainted) {
                    if (uv->is_open) {
                        size_t uv_offset = static_cast<size_t>(uv->location - stack_.get());
                        auto lit = taint_lineage_map_.find(uv_offset);
                        if (lit != taint_lineage_map_.end()) {
                            new_uv->lineage_func = lit->second.source_func;
                            new_uv->lineage_arg = lit->second.source_arg;
                        }
                    } else {
                        new_uv->lineage_func = uv->lineage_func;
                        new_uv->lineage_arg = uv->lineage_arg;
                    }
                }
                closed_upvalues.push_back(std::move(new_uv));
            }
            // Deep-copy the CompiledFunction tree so async thread has its own
            // handles for all constants — prevents cross-thread handle sharing.
            std::unordered_map<CompiledFunction*, CompiledFunction*> fn_cache;
            auto async_owned_fns = std::make_shared<std::vector<std::unique_ptr<CompiledFunction>>>();
            deepCopyFunctionTree(orig_closure->function, fn_cache, *async_owned_fns);
            CompiledFunction* fn_copy = fn_cache[orig_closure->function];

            auto closure_copy = std::make_shared<VMClosure>(
                fn_copy, std::move(closed_upvalues));
            // A closure the call returns or throws points into these copies;
            // every closure made from closure_copy shares them (OP_CLOSURE).
            // The lambda below used to own them alone, so they were freed with
            // the future and a returned closure crashed when called.
            closure_copy->function_owner = async_owned_fns;
            // V-CONC-007: Async VMs get their own StdLib instance to avoid
            // accessing the main thread's stack-local StdLib after scope exit.
            // Governance and module_resolver are also not shared (not thread-safe).
            auto async_stdlib = std::make_shared<stdlib::StdLib>();
            std::string file = fn->source_file;
            // V-CONC-006: Deep-copy globals to isolate async thread from shared containers
            // Every file's table, and two names that shared a slot share its copy.
            // `held` keeps each copy's first value until the future goes, here: a
            // value the worker replaces would otherwise be freed there, and a
            // handle freed on another thread's behalf is never used again
            // (naab_val.cpp), so a long run would use them up.
            std::unordered_map<const GlobalSlot*, std::shared_ptr<GlobalSlot>> slot_copies;
            std::vector<interpreter::NaabVal> held;
            auto copyTable = [&slot_copies, &held](const GlobalTable& from) {
                auto to = std::make_shared<GlobalTable>();
                to->reserve(from.size());
                for (auto& [k, slot] : from) {
                    auto& copied = slot_copies[slot.get()];
                    if (!copied) {
                        copied = std::make_shared<GlobalSlot>();
                        copied->value = slot->value.deepCopy();
                        held.push_back(copied->value);
                        copied->is_const = slot->is_const;  // A246
                        copied->tainted = slot->tainted;
                    }
                    (*to)[k] = copied;
                }
                return to;
            };
            auto globals_copy = copyTable(*globals_);
            std::unordered_map<uint32_t, std::shared_ptr<GlobalTable>> module_names_copy;
            for (auto& [id, table] : module_names_) module_names_copy[id] = copyTable(*table);
            slot_copies.clear();

            auto future_val = std::make_shared<interpreter::FutureValue>();
            auto return_taint = future_val->return_tainted;
            future_val->description = "async fn " + fn->name;
            future_val->func_name = fn->name;

            // Thread-local handle allocators ensure each async thread gets its
            // own handle range — no cross-thread handle reuse, no TOCTOU race.
            // The sandbox is thread_local and every capability check fails OPEN on
            // a null one, so an async fn ran with no enforcement at all — absolute
            // paths readable, polyglot subprocesses uncontained — regardless of
            // govern.json. Propagate it, same as the agent batch/fan_out pool does.
            auto async_sandbox_config =
                security::ScopedSandbox::effectiveConfig();
            // The governance engine pointer is thread_local too. Without it the
            // embedded Python audit hook on the worker had no project path
            // policy to ask, so a <<python>> block inside an async fn read
            // files blocked_paths denies on the main thread (measured on the VM;
            // the tree-walker's async path loads its own governance and was
            // already denied). Same capture-and-reactivate as the sandbox.
            auto* async_governance = governance::GovernanceEngine::getCurrent();
            // The async VM's OWN engine pointer. 4f65b2b0 dropped it (the engine
            // was not safe to share across threads then), and every check the VM
            // guards with `governance_` -- the stdlib filesystem gate, the polyglot
            // block checks and count, function attribution -- was skipped inside an
            // async fn on the default engine: a blocked_paths file was read and a
            // code_injection pattern ran. The engine state those checks change from
            // several threads is synchronised, so the async VM gets the engine back
            // (tests/governance_v4/test_vm_async_governance.sh).
            auto* async_vm_governance = governance_;
            // A92: the async VM counts as running from here, before its thread
            // starts: setGlobals() and the argument push double the refcount of
            // its globals and arguments before its own run() records it, and a
            // collection in this VM in that window cleared them.
            interpreter::PendingEngine async_pending;
            auto shared_future = std::async(std::launch::async,
                [closure_copy, args, arg_taint, return_taint, async_stdlib, file, globals_copy, module_names_copy,
                 held = std::move(held),
                 private_fns_copy = module_private_functions_,
                 async_sandbox_config, async_governance, async_vm_governance,
                 owned_fns = async_owned_fns,
                 pending = std::move(async_pending)]() mutable -> interpreter::NaabVal {
                    // Released when this body returns (or throws), after the
                    // async VM is gone and its result is an independent copy.
                    interpreter::PendingEngine running = std::move(pending);
                    security::ScopedSandbox async_sandbox(async_sandbox_config);
                    struct GovernanceScope {
                        explicit GovernanceScope(governance::GovernanceEngine* e) {
                            governance::GovernanceEngine::setCurrent(e);
                        }
                        ~GovernanceScope() { governance::GovernanceEngine::setCurrent(nullptr); }
                    } async_governance_scope(async_governance);
                    interpreter::NaabVal safe_result;
                    {
                        // After the async VM, however it ends: what this thread
                        // wrote is freed on it, and `held` is again the one
                        // reference to a first value (the collector takes an
                        // unreachable value with more for garbage).
                        struct ReleaseGlobals {
                            GlobalTable& globals;
                            std::unordered_map<uint32_t, std::shared_ptr<GlobalTable>>& modules;
                            ~ReleaseGlobals() {
                                for (auto& [name, slot] : globals) slot->value = interpreter::NaabVal();
                                for (auto& [id, table] : modules)
                                    for (auto& [name, slot] : *table) slot->value = interpreter::NaabVal();
                            }
                        } release_globals{*globals_copy, module_names_copy};
                        VM async_vm;
                        async_vm.setStdlib(async_stdlib.get());
                        // Its callbacks run on this VM, with the call's argument
                        // taint (A120(a)), as they do in main. Without it every
                        // callback function stopped the call and sort ignored its
                        // comparator (A124). The evaluator is not called after this
                        // block: async_stdlib is this worker's alone.
                        async_vm.wireArrayEvaluator();
                        async_vm.setGovernance(async_vm_governance);
                        async_vm.setCurrentFile(file);
                        async_vm.globals_ = globals_copy;
                        async_vm.module_names_ = module_names_copy;
                        async_vm.module_private_functions_ = private_fns_copy;  // A216
                        auto result = async_vm.callNaabFunction(
                            interpreter::NaabVal::makeVMClosure(closure_copy), args,
                            /*taint_all_args=*/false, &arg_taint);
                        // The flag is per thread: this worker's, set by the
                        // function's own return.
                        if (async_vm_governance && async_vm_governance->isActive() &&
                            async_vm_governance->lastReturnWasTainted())
                            return_taint->store(true);
                        safe_result = result.deepCopy();
                    }
                    // async_vm fully destructed — safe_result has independent handles
                    return safe_result;
                }).share();

            future_val->future = shared_future;
            for (int si = 0; si < argc + 1; si++)
                *(stack_top_ - 1 - si) = interpreter::NaabVal();
            stack_top_ -= (argc + 1);  // Pop args + callee
            syncTaintTop();
            push(interpreter::NaabVal::makeFuture(future_val));
            return true;
        }

        // Generator function: return GeneratorValue (eagerly evaluated when iterated)
        if (fn->is_generator) {
            // A310: the declared parameter types, when the generator is made
            {
                std::string terr = declaredParamError(fn, stack_top_ - argc, argc);
                if (!terr.empty()) runtimeError("%s", terr.c_str());
            }
            interpreter::NaabVal* args_start = stack_top_ - argc;
            std::vector<interpreter::NaabVal> args(args_start, stack_top_);
            auto closure_copy = callee.asVMClosure();

            auto gen = std::make_shared<interpreter::GeneratorValue>();
            // Store the VM closure and args for later execution
            // We'll use a shared_ptr<FunctionValue> wrapper for compatibility
            gen->args = std::move(args);
            // Store the closure in the generator for later use
            // We'll eagerly run it at iteration time via callNaabFunction

            // Called with tainted data, what it yields is tainted (the rule:
            // a call's result is tainted when an argument is). Read before
            // the arguments are popped.
            bool gen_args_tainted = false;
            if (governance_) {
                for (int i = 0; i < argc; i++)
                    if (peekTaint(i)) { gen_args_tainted = true; break; }
            }
            for (int si = 0; si < argc + 1; si++)
                *(stack_top_ - 1 - si) = interpreter::NaabVal();
            stack_top_ -= (argc + 1);  // Pop args + callee
            syncTaintTop();
            // Return the callee+args bundled — we'll eagerly collect yields when iterated
            // Use a dict to carry the closure + args
            std::unordered_map<std::string, interpreter::NaabVal> gen_info;
            gen_info["__generator__"] = interpreter::NaabVal::makeVMClosure(closure_copy);
            std::vector<interpreter::NaabVal> gen_args_list(gen->args.begin(), gen->args.end());
            gen_info["__args__"] = interpreter::NaabVal::makeList(std::move(gen_args_list));
            gen_info["__is_generator__"] = interpreter::NaabVal::makeBool(true);
            push(interpreter::NaabVal::makeDict(std::move(gen_info)));
            if (gen_args_tainted) peekTaint(0) = true;
            return true;
        }

        return callFunction(closure.get(), argc);
    }
    // Built-in functions stored as "__builtin__:name" marker strings
    if (callee.isString() && callee.asString().substr(0, 12) == "__builtin__:") {
        std::string name = callee.asString().substr(12);
        // Check arg taint for sanitizer detection and sink enforcement
        bool any_arg_tainted = false;
        for (int i = 0; i < argc; i++) {
            if (peekTaint(i)) { any_arg_tainted = true; break; }
        }
        // Taint sink check for print/println — governance may list "print" as a sink
        if (any_arg_tainted && governance_ && governance_->isActive() &&
            (name == "print" || name == "println")) {
            auto& cf = frames_[frame_count_-1];
            // The call instruction, one word back, as every other site reads
            // since A121(d); this one read the NEXT instruction, so a print in
            // a match arm was reported at the match's line (its jump).
            int gov_line = cf.function->chunk.getLine(
                static_cast<int>(cf.ip - cf.function->chunk.code.data()) - 1);
            // checkTaintedSink looks the NAME up in the taint set, so a lookup of
            // an unmarked label could never fire: "print" listed as a sink was
            // enforced by the tree-walker and silently ignored by the VM. The
            // argument's taint is known here, so it is passed to the engine
            // directly -- marking and clearing a fixed label in the shared set
            // raced across async fns.
            std::string terr = governance_->checkTaintedValueAtSink(
                "(print-arg)", "print", current_file_, gov_line);
            if (!terr.empty()) runtimeError("%s", terr.c_str());
        }
        interpreter::NaabVal* args_ptr = stack_top_ - argc;
        interpreter::NaabVal result = callBuiltinFunction(name, argc, args_ptr);
        // Clear stale slots, then pop args + callee
        for (int si = 0; si < argc + 1; si++)
            *(stack_top_ - 1 - si) = interpreter::NaabVal();
        stack_top_ -= (argc + 1);
        syncTaintTop();
        push(std::move(result));
        // Governance: sanitizer builtins (int, float, string, bool) clear taint
        if (governance_ && governance_->isActive() && any_arg_tainted) {
            if (governance_->isSanitizer(name)) {
                peekTaint(0) = false;
            } else {
                peekTaint(0) = true;  // Propagate taint through non-sanitizer calls
            }
        }
        return true;
    }
    // Stdlib module markers called as functions: "use string" then "string(42)"
    // Dispatch to builtin function of the same name (e.g., string, int, float, bool)
    if (callee.isString() && callee.asString().substr(0, 18) == "__stdlib_module__:") {
        std::string mod_name = callee.asString().substr(18);
        // Finding C fix: governance checks for direct stdlib function references via OP_CALL
        if (governance_) {
            if (mod_name == "file") {
                // Conservative: treat direct file module call as "write" (most restrictive)
                // since the specific function name is not available from the callee string
                // Gates: capabilities.filesystem.mode on a codegen/indirect sink.
                std::string err = governance_->isActive()
                    ? governance_->checkFilesystemAllowed("write") : std::string();
                if (!err.empty()) runtimeError("%s", err.c_str());
            } else if (mod_name == "http") {
                // Gates: capabilities.network on a codegen/indirect sink.
                std::string err = governance_->isActive()
                    ? governance_->checkNetworkAllowed() : std::string();
                if (!err.empty()) runtimeError("%s", err.c_str());
            }
            // Generic dangerous-calls policy check for ALL modules (Finding C parity)
            if (governance_->isActive()) {
                std::string full_call = mod_name + "." + "call";
                std::string derr = governance_->checkDangerousCall("naab", full_call, 0);
                if (!derr.empty()) runtimeError("%s", derr.c_str());
            }
            if (governance_->isActive()) {
                for (int ai = 0; ai < argc; ai++) {
                    ptrdiff_t arg_offset = (stack_top_ - argc + ai) - stack_.get();
                    if (taint_stack_[arg_offset]) {
                        std::string arg_label = "argument " + std::to_string(ai) + " of '" + mod_name + "()'";
                        std::string terr = governance_->checkTaintedValueAtSink(
                            arg_label, mod_name, current_file_, 0);
                        if (!terr.empty()) runtimeError("%s", terr.c_str());
                    }
                }
            }
        }
        bool module_args_tainted = false;
        if (governance_) {
            for (int i = 0; i < argc; i++)
                if (peekTaint(i)) { module_args_tainted = true; break; }
        }
        interpreter::NaabVal* args_ptr = stack_top_ - argc;
        interpreter::NaabVal result = callBuiltinFunction(mod_name, argc, args_ptr);
        for (int si = 0; si < argc + 1; si++)
            *(stack_top_ - 1 - si) = interpreter::NaabVal();
        stack_top_ -= (argc + 1);
        syncTaintTop();
        push(std::move(result));
        // Taint source/sanitizer post-call check; otherwise the result is
        // tainted when an argument was, as for a builtin. `"${x}"` compiles to
        // string(x), and after `use string` that is this route: interpolating
        // a value only the runtime knew was tainted laundered it (Bundle 12).
        if (governance_ && governance_->isActive()) {
            if (governance_->isTaintSource(mod_name)) {
                peekTaint(0) = true;
            } else if (governance_->isSanitizer(mod_name)) {
                peekTaint(0) = false;
            } else if (module_args_tainted) {
                peekTaint(0) = true;
            }
        }
        return true;
    }
    // Block method calls: dispatch to executor->callFunction(member_path, args)
    if (callee.isBlock()) {
        auto& block = callee.asBlock();
        auto* executor = block->getExecutor();
        if (executor && !block->member_path.empty()) {
            std::vector<interpreter::NaabVal> args;
            interpreter::NaabVal* args_start = stack_top_ - argc;
            for (int i = 0; i < argc; i++) {
                args.push_back(args_start[i]);
            }
            interpreter::NaabVal result = executor->callFunction(block->member_path, args);
            {
                std::string size_err = foreignResultError(governance_, block->metadata.language, result);
                if (!size_err.empty()) runtimeError("%s", size_err.c_str());
            }
            for (int si = 0; si < argc + 1; si++)
                *(stack_top_ - 1 - si) = interpreter::NaabVal();
            stack_top_ -= (argc + 1);
            syncTaintTop();
            push(std::move(result));
            return true;
        }
    }
    return false;
}

bool VM::callFunction(VMClosure* closure, int argc) {
    CompiledFunction* fn = closure->function;
    // Validate arg count
    if (argc < fn->arity) {
        runtimeError("Expected at least %d arguments but got %d", fn->arity, argc);
    }
    if (argc > fn->max_arity) {
        runtimeError("Expected at most %d arguments but got %d", fn->max_arity, argc);
    }
    // A310: each argument the call passed against its declared type. Every
    // frame a VM call builds starts here (direct calls, callbacks, the body of
    // an async fn or a generator); callValue() also checks an async fn's and a
    // generator's arguments where it is called, before any thread or iterator.
    {
        std::string terr = declaredParamError(fn, stack_top_ - argc, argc);
        if (!terr.empty()) runtimeError("%s", terr.c_str());
    }

    // Governance: check call depth + input contracts
    if (governance_) {
        // Gates: limits.execution.call_depth. The input-contract check on the very
        // next line already carries this gate -- the two sat in one block disagreeing.
        std::string err = governance_->isActive()
            ? governance_->checkCallDepth(static_cast<size_t>(frame_count_ + 1), FRAMES_MAX)
            : std::string();
        if (!err.empty()) runtimeError("%s", err.c_str());

        // Check function input contracts
        if (governance_->isActive() && !fn->name.empty()) {
            std::vector<std::string> arg_types;
            interpreter::NaabVal* args_start = stack_top_ - argc;
            for (int i = 0; i < argc; i++) {
                arg_types.push_back(args_start[i].getTypeName());
            }
            std::string cerr = governance_->checkFunctionInputContract(fn->name, arg_types);
            if (!cerr.empty()) runtimeError("%s", cerr.c_str());
        }
    }

    if (frame_count_ >= static_cast<int>(FRAMES_MAX)) {
        runtimeError("Stack overflow (call depth exceeded)");
    }

    // A parameter the call left out still needs its own slot: without one the
    // callee's first local would sit where the parameter is read (A71). Pad
    // with null; the function's prologue (OP_ARG_PASSED) replaces each padded
    // slot that has a default, in order, before the body runs.
    for (int i = argc; i < fn->max_arity; i++) {
        push(interpreter::NaabVal::makeNull());
    }

    CallFrame* new_frame = &frames_[frame_count_++];
    new_frame->function = fn;
    new_frame->names = namesOf(fn);
    new_frame->closure = closure;
    new_frame->ip = fn->chunk.code.data();
    // The callee + args are already on the stack
    // slots points to the callee's slot (slot 0 = function itself)
    new_frame->slots = stack_top_ - std::max(argc, fn->max_arity) - 1;
    new_frame->argc = argc;
    // The arguments the call passed (padded defaults are not data the caller
    // handed over). Their slots sit above the callee.
    new_frame->args_tainted = false;
    if (governance_) {
        for (int i = 0; i < argc; i++)
            if (taint_stack_[(new_frame->slots + 1 + i) - stack_.get()]) {
                new_frame->args_tainted = true; break;
            }
    }
    new_frame->handler_count = 0;
    new_frame->source_file = fn->source_file;
    if (new_frame->contract_args) new_frame->contract_args.reset();

    // Debugger: push call frame for backtrace
    if (debugger_ && debugger_->isActive()) {
        int line = fn->chunk.getLine(0);
        std::string loc = fn->source_file + ":" + std::to_string(line);
        naab::debugger::CallFrame dbg_frame(
            fn->name.empty() ? "<anonymous>" : fn->name, loc, frame_count_ - 1);
        debugger_->pushFrame(dbg_frame);
    }

    // Profiler: start timing this function
    if (profile_) {
        profiling::Profiler::instance().startFunction(
            fn->name.empty() ? "<anonymous>" : fn->name);
    }

    return true;
}

interpreter::NaabVal VM::callToolOnThreadVM(interpreter::NaabVal fn,
                                             const std::vector<interpreter::NaabVal>& args,
                                             bool taint_all_args) {
    runtime::ThreadVM here = runtime::currentThreadVM();
    if (!here.vm) {
        throw std::runtime_error(
            "Agent error: no VM to run the tool on\n\n"
            "  A tool runs on the VM that made the agent call, and this thread has none.\n");
    }
    auto* vm = static_cast<VM*>(here.vm);
    if (!here.loan) {
        return vm->callNaabFunction(std::move(fn), args, taint_all_args);
    }
    // A lent VM: its own thread waits in agent.batch; workers enter one at a time.
    std::lock_guard<std::mutex> entry(here.loan->entry);
    if (here.loan->revoked.load(std::memory_order_acquire)) {
        throw std::runtime_error(
            "Agent error: tool not run\n\n"
            "  The agent.batch call that started this send has ended.\n");
    }
    return vm->callNaabFunction(std::move(fn), args, taint_all_args);
}

interpreter::NaabVal VM::callNaabFunction(interpreter::NaabVal fn,
                                          const std::vector<interpreter::NaabVal>& args,
                                          bool taint_all_args,
                                          const std::vector<bool>* arg_taint) {
    if (!fn.isVMClosure()) {
        runtimeError("callNaabFunction: value is not a function");
    }

    if (++run_depth_ > MAX_RUN_DEPTH) {
        --run_depth_;
        runtimeError("Maximum callback nesting depth exceeded (%d). "
                     "This usually indicates infinite recursion in stdlib callbacks.",
                     MAX_RUN_DEPTH);
    }

    // Save stack position — we'll restore it after the call so the
    // caller's stack state isn't affected (important for re-entrant calls
    // from stdlib callbacks like array.map_fn)
    interpreter::NaabVal* saved_stack_top = stack_top_;

    // Push function + args onto stack
    push(fn);  // callee slot (untainted — it's the function itself)
    for (size_t ai = 0; ai < args.size(); ai++) {
        push(args[ai]);
        if (taint_all_args || (arg_taint && ai < arg_taint->size() && (*arg_taint)[ai])) {
            *(taint_top_ - 1) = true;  // override the false set by push()
        }
    }
    const size_t caller_cond_taint = cond_taint_.size();
    const size_t caller_pending = pending_errors_.size();

    int saved_stop = stop_frame_count_;
    const int caller_frames = frame_count_;  // frames below the callback's own
    const size_t caller_handlers = exception_handlers_.size();
    interpreter::NaabVal result;
    try {
        // Set up the call. A call the function does not take -- an argument too
        // few, one of another type than declared, a contract -- throws here, with
        // the function and its arguments on the stack (A399).
        if (!callFunction(fn.asVMClosure().get(), static_cast<int>(args.size())))
            runtimeError("callNaabFunction: failed to call function");
        // Run dispatch loop for this call (stops when OP_RETURN pops back)
        // Use frame_count_ - 1 so that inner function returns (which bring
        // frame_count_ back to this level) don't prematurely exit run().
        // Only when THIS function's own OP_RETURN fires (frame_count_ drops
        // below this level) does run() return.
        stop_frame_count_ = frame_count_ - 1;
        result = run();
    } catch (...) {
        // The callback threw out of run() (A41). Put the VM back as the
        // native caller found it -- frames, handlers, stack, stop level,
        // depth -- before the exception reaches that caller. Without this a
        // caller that survives the throw (an agent tool loop, a sort that
        // rethrows later) returned into a VM still holding the callback's
        // frames, and the next instruction read the wrong stack slots.
        while (frame_count_ > caller_frames) {
            closeUpvalues(frames_[frame_count_ - 1].slots);
            frame_count_--;
        }
        while (exception_handlers_.size() > caller_handlers) exception_handlers_.pop_back();
        if (cond_taint_.size() > caller_cond_taint) cond_taint_.resize(caller_cond_taint);
        while (pending_errors_.size() > caller_pending) pending_errors_.pop_back();
        stop_frame_count_ = saved_stop;
        interpreter::NaabVal* old_top = stack_top_;
        stack_top_ = saved_stack_top;
        for (auto* p = stack_top_; p < old_top; p++)
            *p = interpreter::NaabVal();
        syncTaintTop();
        --run_depth_;
        throw;
    }
    stop_frame_count_ = saved_stop;

    // Restore stack to before the call — the result is returned by value,
    // not left on the stack. Clear stale slots to release handles.
    {
        interpreter::NaabVal* old_top = stack_top_;
        stack_top_ = saved_stack_top;
        for (auto* p = stack_top_; p < old_top; p++)
            *p = interpreter::NaabVal();
    }
    syncTaintTop();
    --run_depth_;
    // The callback's own return left its taint in the return flag. A contract
    // clause is not a callback (it is evaluated, and puts the flag back).
    if (governance_ && contract_eval_depth_ == 0 && governance_->lastReturnWasTainted())
        callback_returned_tainted_ = true;
    return result;
}

std::unordered_map<std::string, interpreter::NaabVal> VM::getGlobals() const {
    std::unordered_map<std::string, interpreter::NaabVal> out;
    out.reserve(globals_->size());
    for (auto& [name, slot] : *globals_) out.emplace(name, slot->value);
    return out;
}

GlobalTable* VM::namesOf(const CompiledFunction* fn) const {
    if (fn && fn->module_id != 0) {
        auto it = module_names_.find(fn->module_id);
        if (it != module_names_.end()) return it->second.get();
    }
    return globals_.get();
}

GlobalSlot* VM::findGlobal(const CallFrame* frame, const std::string& name) const {
    if (frame->names != globals_.get()) {
        auto own = frame->names->find(name);
        if (own != frame->names->end()) return own->second.get();
    }
    auto it = globals_->find(name);
    return it == globals_->end() ? nullptr : it->second.get();
}

GlobalSlot& VM::bindGlobal(GlobalTable& table, const std::string& name,
                           interpreter::NaabVal value) {
    auto slot = std::make_shared<GlobalSlot>();
    slot->value = std::move(value);
    GlobalSlot& bound = *slot;
    table[name] = std::move(slot);
    return bound;
}

// What every VM already has under its own name: the built-in functions and the
// prelude's modules. The rest of a file's `use` names (csv, regex, ...) travel.
static bool isPreludeMarker(const interpreter::NaabVal& val) {
    if (!val.isString()) return false;
    const std::string& sv = val.asString();
    if (sv.compare(0, 12, "__builtin__:") == 0) return true;
    if (sv.compare(0, 18, "__stdlib_module__:") != 0) return false;
    static const std::unordered_set<std::string> prelude(
        std::begin(naab::stdlib::kVmPreludeModules), std::end(naab::stdlib::kVmPreludeModules));
    return prelude.count(sv.substr(18)) > 0;
}

void VM::bindModule(const std::shared_ptr<const LoadedModule>& module) {
    // Every name of the module becomes readable here (a program calls a
    // function of `use m` without its prefix), except where this file bound the
    // name itself: `import {check} from "./a.naab"` means a's check, whatever a
    // later import happens to declare (A381).
    for (auto& [name, slot] : *module->names) {
        if (own_names_.count(name) || isPreludeMarker(slot->value)) continue;
        (*globals_)[name] = slot;
    }
    last_import_ = module;

    push(interpreter::NaabVal::makeDict(
        std::unordered_map<std::string, interpreter::NaabVal>(module->public_api)));

    // A module dict holding a tainted export is a dict holding tainted data:
    // tainted as a whole, as any such dict is (its other members read tainted,
    // a call of one of its functions is decided by its arguments).
    if (!governance_ || !governance_->isActive() || module->tainted_exports->empty()) return;
    const interpreter::NaabVal& dict = peek(0);
    peekTaint(0) = true;  // the binding (OP_DEFINE_GLOBAL) records it
    tainted_containers_.insert_or_assign(dict.toLegacy().get(), dict);
    module_dict_tainted_keys_[dict.toLegacy().get()] = {dict, module->tainted_exports};
}

void VM::refusePrivateModuleRead(const std::string& name, const interpreter::NaabVal& value,
                                 const CallFrame* frame) {
    auto it = module_private_functions_.find(name);
    if (it == module_private_functions_.end()) return;
    // The global holds one of those functions (the program may have defined
    // its own of the same name since: then it is the program's). Compared by
    // the compiled function, which an async fn's copy of the globals shares.
    if (!value.isVMClosure()) return;
    const auto& now = value.asVMClosureConst();
    if (!now || !now->function) return;
    const PrivateModuleFunction* rec = nullptr;
    for (const auto& r : it->second)
        if (r.fn == now->function) { rec = &r; break; }
    if (!rec) return;
    if (frame && frame->function && frame->function->source_file == rec->owner) return;
    runtimeError("Undefined variable '%s'\n\n"
                 "  Help:\n"
                 "  - '%s' is a function of the module %s that the module does not\n"
                 "    export, so only that module's own functions can call it.\n"
                 "  - Export it there to call it from here.\n\n"
                 "  Example:\n"
                 "    x Wrong: fn %s(...) { ... }\n"
                 "    v Right: export fn %s(...) { ... }\n",
                 name.c_str(), name.c_str(), rec->owner.c_str(),
                 name.c_str(), name.c_str());
}

void VM::notePrivateModuleFunction(const std::string& name, const PrivateModuleFunction& rec) {
    auto& recs = module_private_functions_[name];
    for (const auto& r : recs)
        if (r.fn == rec.fn) return;
    recs.push_back(rec);
}

bool VM::importedExportTainted(const interpreter::NaabVal& module_dict,
                               const std::string& name) const {
    if (!governance_ || !governance_->isActive() || !module_dict.isDict()) return false;
    auto it = module_dict_tainted_keys_.find(module_dict.toLegacy().get());
    return it != module_dict_tainted_keys_.end() && it->second.second &&
           it->second.second->count(name) > 0;
}

void VM::startPython() {
    const auto* gov = governance_;
    if (gov && gov->isActive() && !governance::embeddedPythonReachable(gov->getRules())) return;
    runtime::LanguageRegistry::instance().prepare("python");
}

std::shared_ptr<const VM::LoadedModule> VM::importModule(const std::string& module_path) {
    // Check cache
    auto loaded_it = modules_.find(module_path);
    if (loaded_it != modules_.end()) {
        return loaded_it->second;
    }

    // naab-29 D-03: Circular import detection
    if (modules_executing_->count(module_path)) {
        runtimeError("Import error: circular import detected\n\n"
                     "  Module: %s\n"
                     "  is already being loaded.\n\n"
                     "  Help:\n"
                     "  - Break the cycle by extracting shared code into a third module\n",
                     module_path.c_str());
    }
    modules_executing_->insert(module_path);

    // Load the module file via ModuleResolver
    auto module = module_resolver_->loadModule(std::filesystem::path(module_path));
    if (!module || !module->ast) {
        modules_executing_->erase(module_path);
        runtimeError("Failed to load module: %s", module_path.c_str());
    }

    // Compile the module (skip main blocks)
    Compiler module_compiler;
    module_compiler.setGovernance(governance_);
    module_compiler.setSourceText(module->source);  // the text loadModule parsed (A45)
    auto* module_fn = module_compiler.compileModule(*module->ast, module_path);
    if (!module_fn) {
        runtimeError("Failed to compile module: %s (%s)",
                     module_path.c_str(), module_compiler.getLastError().c_str());
    }

    if (module_compiler.usesPython()) startPython();

    // Capture explicitly exported names (if any) for post-execution filtering
    auto module_exported_names = module_compiler.getExportedNames();

    // Take ownership of compiled functions so VMClosure pointers remain valid.
    // Each knows its file's number before anything runs: an async fn the module
    // calls while it loads can hand back a closure (A381).
    static std::atomic<uint32_t> next_module_id{1};
    const uint32_t module_id = next_module_id++;
    for (auto& fn : module_compiler.takeCompiledFunctions()) {
        fn->module_id = module_id;
        owned_functions_.push_back(std::move(fn));
    }

    // Execute the module in a fresh VM
    VM module_vm;
    module_vm.setStdlib(stdlib_);
    module_vm.setModuleResolver(module_resolver_);
    module_vm.setCurrentFile(module_path);
    module_vm.setGovernance(governance_);  // Propagate governance to modules
    module_vm.module_loading_depth_ = module_loading_depth_ + 1;

    // Share the module cache so sub-imports can find already-loaded modules
    module_vm.modules_ = modules_;
    module_vm.module_names_ = module_names_;
    module_vm.module_names_[module_id] = module_vm.globals_;
    module_vm.module_private_functions_ = module_private_functions_;
    // naab-29 D-03: Share executing set for cycle detection
    module_vm.modules_executing_ = modules_executing_;

    module_vm.execute(module_fn);

    // naab-29 D-03: Done executing this module
    modules_executing_->erase(module_path);

    // Also take functions from the sub-VM (from any sub-imports it did)
    for (auto& fn : module_vm.owned_functions_) {
        owned_functions_.push_back(std::move(fn));
    }

    auto loaded = std::make_shared<LoadedModule>();
    loaded->names = module_vm.globals_;
    // The modules it imported in turn, and their names (its functions run here
    // from now on, and so do theirs).
    module_names_ = std::move(module_vm.module_names_);
    for (auto& [path, sub] : module_vm.modules_) modules_[path] = sub;

    // Its public API, the dict behind `mod.func()`: only the exported names,
    // and enum types; every name when it exports none.
    // A224: which of them hold tainted data, read where the module VM left
    // them. Read once, now. The container-identity half is a precaution, not
    // a route measured today: a module's top level runs only declarations,
    // so it cannot fill a container by mutation, the one way taint lives in
    // tainted_containers_ alone. If it ever can, the caller holds the same
    // values, so it takes their identities with them.
    loaded->tainted_exports = std::make_shared<std::unordered_set<std::string>>();
    const bool governed = governance_ && governance_->isActive();
    for (auto& [name, slot] : *loaded->names) {
        const interpreter::NaabVal& val = slot->value;
        if (isPreludeMarker(val)) continue;
        if (!module_exported_names.empty() && !module_exported_names.count(name) &&
            !(val.isDict() && val.asDictConst().count("__enum_name__"))) continue;
        loaded->public_api.emplace(name, val);
        if (governed && (slot->tainted || module_vm.containerTainted(val)))
            loaded->tainted_exports->insert(name);
    }
    if (governed)
        for (auto& [key, held] : module_vm.tainted_containers_)
            tainted_containers_.insert_or_assign(key, held);

    // A216: the module's unexported functions stay its own. Only when it
    // declares exports (with none, everything is public, as for the module
    // dict above), and only functions compiled from this module's own file:
    // its globals also hold what IT imported, and another module's export
    // is not private here, while that module's helpers were recorded by its
    // own import (merged back from the module VM).
    for (auto& [name, recs] : module_vm.module_private_functions_)
        for (const auto& rec : recs) notePrivateModuleFunction(name, rec);
    if (!module_exported_names.empty()) {
        for (auto& [name, slot] : *loaded->names) {
            if (loaded->public_api.count(name) || !slot->value.isVMClosure()) continue;
            const auto& c = slot->value.asVMClosureConst();
            if (!c || !c->function || c->function->source_file != module_path) continue;
            notePrivateModuleFunction(name, {c->function, module_path});
        }
    }

    modules_[module_path] = loaded;
    return loaded;
}

interpreter::NaabVal VM::callBuiltinMethod(interpreter::NaabVal& obj, const std::string& method,
                                           int argc, interpreter::NaabVal* args) {
    // s.trim() is string.trim(s): charged alike, or a loop written with methods
    // walks past the limit (X9, the owner's decision of 2026-12-22).
    if (governance_ && governance_->isActive() &&
        (obj.isString() || obj.isList() || obj.isDict())) {
        std::string rate_err = governance_->checkStdlibRate();
        if (!rate_err.empty()) runtimeError("%s", rate_err.c_str());
    }

    // String methods
    if (obj.isString()) {
        const std::string& s = obj.asString();
        if (method == "length" || method == "size") {
            return interpreter::NaabVal::makeInt(static_cast<int>(s.size()));
        }
        if (method == "upper" || method == "toUpperCase") {
            std::string result = s;
            for (auto& c : result) c = static_cast<char>(toupper(c));
            return interpreter::NaabVal::makeString(std::move(result));
        }
        if (method == "lower" || method == "toLowerCase") {
            std::string result = s;
            for (auto& c : result) c = static_cast<char>(tolower(c));
            return interpreter::NaabVal::makeString(std::move(result));
        }
        if (method == "trim") {
            std::string result = s;
            auto start = result.find_first_not_of(" \t\n\r");
            auto end = result.find_last_not_of(" \t\n\r");
            if (start == std::string::npos) return interpreter::NaabVal::makeString("");
            return interpreter::NaabVal::makeString(result.substr(start, end - start + 1));
        }
        if (method == "contains" || method == "includes") {
            if (argc < 1) runtimeError("contains() requires 1 argument");
            return interpreter::NaabVal::makeBool(s.find(args[0].toString()) != std::string::npos);
        }
        if (method == "split") {
            if (argc < 1) runtimeError("split() requires 1 argument");
            std::string delim = args[0].toString();
            std::vector<interpreter::NaabVal> parts;
            size_t start = 0, end;
            while ((end = s.find(delim, start)) != std::string::npos) {
                parts.push_back(interpreter::NaabVal::makeString(s.substr(start, end - start)));
                start = end + delim.size();
            }
            parts.push_back(interpreter::NaabVal::makeString(s.substr(start)));
            return interpreter::NaabVal::makeList(std::move(parts));
        }
        if (method == "isEmpty") {
            return interpreter::NaabVal::makeBool(s.empty());
        }
        if (method == "indexOf" || method == "index_of") {
            if (argc < 1) runtimeError("indexOf() requires 1 argument");
            auto pos = s.find(args[0].toString());
            return interpreter::NaabVal::makeInt(pos == std::string::npos ? -1 : static_cast<int>(pos));
        }
        if (method == "lastIndexOf") {
            if (argc < 1) runtimeError("lastIndexOf() requires 1 argument");
            auto pos = s.rfind(args[0].toString());
            return interpreter::NaabVal::makeInt(pos == std::string::npos ? -1 : static_cast<int>(pos));
        }
        if (method == "substring" || method == "substr") {
            if (argc < 1) runtimeError("substring() requires at least 1 argument");
            return interpreter::NaabVal::makeString(
                strops::substring(s, args[0].toInt(), argc >= 2, argc >= 2 ? args[1].toInt() : 0));
        }
        if (method == "slice") {
            if (argc < 1) runtimeError("slice() requires at least 1 argument");
            return interpreter::NaabVal::makeString(
                strops::slice(s, args[0].toInt(), argc >= 2, argc >= 2 ? args[1].toInt() : 0));
        }
        if (method == "replace") {
            // Every occurrence, like string.replace() and the tree-walker. This
            // replaced only the FIRST, so s.replace("-", "+") gave "a+b-c" on
            // the VM and "a+b+c" on the tree-walker.
            if (argc < 2) runtimeError("replace() requires 2 arguments");
            return interpreter::NaabVal::makeString(
                strops::replaceAll(s, args[0].toString(), args[1].toString()));
        }
        if (method == "startsWith" || method == "starts_with") {
            if (argc < 1) runtimeError("startsWith() requires 1 argument");
            std::string prefix = args[0].toString();
            return interpreter::NaabVal::makeBool(s.substr(0, prefix.size()) == prefix);
        }
        if (method == "endsWith" || method == "ends_with") {
            if (argc < 1) runtimeError("endsWith() requires 1 argument");
            std::string suffix = args[0].toString();
            if (suffix.size() > s.size()) return interpreter::NaabVal::makeBool(false);
            return interpreter::NaabVal::makeBool(s.substr(s.size() - suffix.size()) == suffix);
        }
        if (method == "char_at") {
            if (argc < 1) runtimeError("char_at() requires 1 argument");
            int idx = args[0].toInt();
            if (idx < 0) idx += static_cast<int>(s.size());
            if (idx < 0 || idx >= static_cast<int>(s.size()))
                runtimeError("String index %d out of bounds (length %d)", idx, static_cast<int>(s.size()));
            return interpreter::NaabVal::makeString(std::string(1, s[idx]));
        }
        if (method == "reverse") {
            std::string result(s.rbegin(), s.rend());
            return interpreter::NaabVal::makeString(std::move(result));
        }
        if (method == "repeat") {
            if (argc < 1) runtimeError("repeat() requires 1 argument");
            int count = args[0].toInt();
            std::string result;
            for (int i = 0; i < count; i++) result += s;
            return interpreter::NaabVal::makeString(std::move(result));
        }
        if (method == "find") {
            if (argc < 1) runtimeError("find() requires 1 argument");
            auto pos = s.find(args[0].toString());
            return interpreter::NaabVal::makeInt(pos == std::string::npos ? -1 : static_cast<int>(pos));
        }
        if (method == "pad_left") {
            if (argc < 1 || argc > 2) runtimeError("pad_left() takes 1-2 arguments (width[, fill_char])");
            int width = args[0].toInt();
            char fill = ' ';
            if (argc == 2) {
                auto fs = args[1].toString();
                if (fs.length() != 1) runtimeError("pad_left() fill_char must be exactly 1 character");
                fill = fs[0];
            }
            if (static_cast<int>(s.length()) < width) {
                return interpreter::NaabVal::makeString(std::string(width - s.length(), fill) + s);
            }
            return interpreter::NaabVal::makeString(s);
        }
        if (method == "pad_right") {
            if (argc < 1 || argc > 2) runtimeError("pad_right() takes 1-2 arguments (width[, fill_char])");
            int width = args[0].toInt();
            char fill = ' ';
            if (argc == 2) {
                auto fs = args[1].toString();
                if (fs.length() != 1) runtimeError("pad_right() fill_char must be exactly 1 character");
                fill = fs[0];
            }
            std::string result = s;
            if (static_cast<int>(result.length()) < width) result.append(width - result.length(), fill);
            return interpreter::NaabVal::makeString(std::move(result));
        }
        // Common misspellings and camelCase→snake_case hints
        if (method == "len") {
            runtimeError("Unknown method: .len()\n  Did you mean: .length() or the builtin len(x)?");
        }
        if (method == "charAt") {
            runtimeError("Unknown method: .charAt()\n  Did you mean: .char_at()? NAAb uses snake_case.");
        }
        if (method == "startsWith") {
            runtimeError("Unknown method: .startsWith()\n  Did you mean: .starts_with()? NAAb uses snake_case.");
        }
        if (method == "endsWith") {
            runtimeError("Unknown method: .endsWith()\n  Did you mean: .ends_with()? NAAb uses snake_case.");
        }
        if (method == "toUpperCase") {
            runtimeError("Unknown method: .toUpperCase()\n  Did you mean: .upper()?");
        }
        if (method == "toLowerCase") {
            runtimeError("Unknown method: .toLowerCase()\n  Did you mean: .lower()?");
        }
        if (method == "strip") {
            runtimeError("Unknown method: .strip()\n  Did you mean: .trim()?");
        }
        runtimeError("String has no method '%s'\n\n"
                     "  Available string methods:\n"
                     "    .length(), .upper(), .lower(), .trim(), .split(delim),\n"
                     "    .contains(str), .starts_with(str), .ends_with(str),\n"
                     "    .indexOf(str), .index_of(str), .find(str),\n"
                     "    .substring(start, end), .slice(start, end),\n"
                     "    .replace(old, new), .char_at(i), .repeat(n), .reverse(),\n"
                     "    .pad_left(width, char), .pad_right(width, char), .isEmpty()\n", method.c_str());
    }

    // List methods
    if (obj.isList()) {
        auto& list = obj.asList();
        if (method == "length" || method == "size") {
            return interpreter::NaabVal::makeInt(static_cast<int>(list.size()));
        }
        if (method == "push" || method == "add" || method == "append") {
            if (argc < 1) runtimeError("push() requires 1 argument");
            {
                std::string gerr = naab::checkArrayGrowth(governance_, list.size() + 1);
                if (!gerr.empty()) runtimeError("%s", gerr.c_str());
            }
            list.push_back(args[0]);
            return interpreter::NaabVal::makeNull();
        }
        if (method == "pop") {
            if (list.empty()) runtimeError("Cannot pop from empty list");
            interpreter::NaabVal val = std::move(list.back());
            list.pop_back();
            return val;
        }
        if (method == "get") {
            if (argc < 1) runtimeError("get() requires 1 argument");
            int idx = args[0].toInt();
            if (idx < 0 || idx >= static_cast<int>(list.size())) {
                // Return default if provided, else null (safe access like dict.get)
                if (argc >= 2) return args[1];
                return interpreter::NaabVal::makeNull();
            }
            return list[static_cast<size_t>(idx)];
        }
        if (method == "isEmpty") {
            return interpreter::NaabVal::makeBool(list.empty());
        }
        if (method == "contains" || method == "includes") {
            if (argc < 1) runtimeError("contains() requires 1 argument");
            for (auto& item : list) {
                if (item.toString() == args[0].toString()) return interpreter::NaabVal::makeBool(true);
            }
            return interpreter::NaabVal::makeBool(false);
        }
        if (method == "join") {
            std::string delim = argc > 0 ? args[0].toString() : ",";
            std::string result;
            for (size_t i = 0; i < list.size(); i++) {
                if (i > 0) result += delim;
                result += list[i].toString();
            }
            return interpreter::NaabVal::makeString(std::move(result));
        }
        if (method == "reverse" || method == "reversed") {
            std::vector<interpreter::NaabVal> reversed(list.rbegin(), list.rend());
            return interpreter::NaabVal::makeList(std::move(reversed));
        }
        if (method == "take") {
            if (argc < 1) runtimeError("take() requires 1 argument");
            int count = args[0].toInt();
            if (count > static_cast<int>(list.size())) count = static_cast<int>(list.size());
            if (count < 0) count = 0;
            std::vector<interpreter::NaabVal> result(list.begin(), list.begin() + count);
            return interpreter::NaabVal::makeList(std::move(result));
        }
        if (method == "clone" || method == "copy") {
            std::vector<interpreter::NaabVal> result(list.begin(), list.end());
            return interpreter::NaabVal::makeList(std::move(result));
        }
        if (method == "indexOf" || method == "findIndex" || method == "index_of") {
            if (argc < 1) runtimeError("indexOf() requires 1 argument");
            for (size_t i = 0; i < list.size(); i++) {
                if (list[i].toString() == args[0].toString())
                    return interpreter::NaabVal::makeInt(static_cast<int>(i));
            }
            return interpreter::NaabVal::makeInt(-1);
        }
        if (method == "first") {
            if (list.empty()) return interpreter::NaabVal::makeNull();
            return list[0];
        }
        if (method == "last") {
            if (list.empty()) return interpreter::NaabVal::makeNull();
            return list[list.size() - 1];
        }
        if (method == "sort") {
            // Sort in-place via shared_ptr reference
            auto& arr = obj.asList();
            if (argc >= 1 && args[0].isVMClosure()) {
                // Comparator sort: fn(a, b) returns <0, 0, >0
                auto comp_fn = args[0];
                std::exception_ptr sort_ex;
                std::sort(arr.begin(), arr.end(), [this, &comp_fn, &sort_ex](const interpreter::NaabVal& a, const interpreter::NaabVal& b) -> bool {
                    if (sort_ex) return false;
                    try {
                        auto res = callNaabFunction(comp_fn, {a, b}, callback_args_tainted_);
                        if (res.isInt()) return res.asInt() < 0;
                        if (res.isDouble()) return res.asDouble() < 0;
                        return false;
                    } catch (...) {
                        sort_ex = std::current_exception();
                        return false;
                    }
                });
                if (sort_ex) std::rethrow_exception(sort_ex);
            } else {
                // Default sort: numeric then string
                std::sort(arr.begin(), arr.end(), [](const interpreter::NaabVal& a, const interpreter::NaabVal& b) {
                    bool a_num = a.isInt() || a.isDouble();
                    bool b_num = b.isInt() || b.isDouble();
                    if (a_num && b_num) {
                        double av = a.isInt() ? static_cast<double>(a.asInt()) : a.asDouble();
                        double bv = b.isInt() ? static_cast<double>(b.asInt()) : b.asDouble();
                        return av < bv;
                    }
                    return a.toString() < b.toString();
                });
            }
            return obj;
        }
        if (method == "sorted") {
            // Non-mutating sort — copy array, sort copy, return copy
            std::vector<interpreter::NaabVal> arr(list.begin(), list.end());
            if (argc >= 1 && args[0].isVMClosure()) {
                auto comp_fn = args[0];
                std::exception_ptr sort_ex;
                std::sort(arr.begin(), arr.end(), [this, &comp_fn, &sort_ex](const interpreter::NaabVal& a, const interpreter::NaabVal& b) -> bool {
                    if (sort_ex) return false;
                    try {
                        auto res = callNaabFunction(comp_fn, {a, b}, callback_args_tainted_);
                        if (res.isInt()) return res.asInt() < 0;
                        if (res.isDouble()) return res.asDouble() < 0;
                        return false;
                    } catch (...) {
                        sort_ex = std::current_exception();
                        return false;
                    }
                });
                if (sort_ex) std::rethrow_exception(sort_ex);
            } else {
                std::sort(arr.begin(), arr.end(), [](const interpreter::NaabVal& a, const interpreter::NaabVal& b) {
                    bool a_num = a.isInt() || a.isDouble();
                    bool b_num = b.isInt() || b.isDouble();
                    if (a_num && b_num) {
                        double av = a.isInt() ? static_cast<double>(a.asInt()) : a.asDouble();
                        double bv = b.isInt() ? static_cast<double>(b.asInt()) : b.asDouble();
                        return av < bv;
                    }
                    return a.toString() < b.toString();
                });
            }
            return interpreter::NaabVal::makeList(std::move(arr));
        }
        if (method == "slice") {
            if (argc < 1) runtimeError("slice() requires at least 1 argument");
            int len = static_cast<int>(list.size());
            int start = args[0].toInt();
            if (start < 0) start += len;
            if (start < 0) start = 0;
            int end_val = argc >= 2 ? args[1].toInt() : len;
            if (end_val < 0) end_val += len;
            if (end_val > len) end_val = len;
            if (start >= end_val) return interpreter::NaabVal::makeList({});
            std::vector<interpreter::NaabVal> result(list.begin() + start, list.begin() + end_val);
            return interpreter::NaabVal::makeList(std::move(result));
        }
        if (method == "remove" || method == "removeAt") {
            if (argc < 1) runtimeError("remove() requires 1 argument");
            int idx = args[0].toInt();
            if (idx < 0 || idx >= static_cast<int>(list.size()))
                runtimeError("Index %d out of bounds", idx);
            interpreter::NaabVal val = list[idx];
            list.erase(list.begin() + idx);
            return val;
        }
        if (method == "shift") {
            if (list.empty()) runtimeError("Cannot shift from empty list");
            interpreter::NaabVal val = list[0];
            list.erase(list.begin());
            return val;
        }
        if (method == "unshift") {
            if (argc < 1) runtimeError("unshift() requires 1 argument");
            {
                std::string gerr = naab::checkArrayGrowth(governance_, list.size() + 1);
                if (!gerr.empty()) runtimeError("%s", gerr.c_str());
            }
            list.insert(list.begin(), args[0]);
            return interpreter::NaabVal::makeInt(static_cast<int>(list.size()));
        }
        if (method == "find") {
            if (argc < 1) runtimeError("find() requires 1 argument (predicate function)");
            for (const auto& item : list) {
                auto res = callNaabFunction(args[0], {item}, callback_args_tainted_);
                if (res.toBool()) return item;
            }
            return interpreter::NaabVal::makeNull();
        }
        if (method == "for_each" || method == "forEach") {
            if (argc < 1) runtimeError("forEach() requires 1 argument (function)");
            for (const auto& item : list) {
                callNaabFunction(args[0], {item}, callback_args_tainted_);
            }
            return interpreter::NaabVal::makeNull();
        }
        if (method == "insert") {
            if (argc < 2) runtimeError("insert() requires 2 arguments (index, value)");
            int idx = args[0].toInt();
            if (idx < 0) idx += static_cast<int>(list.size());
            if (idx < 0 || idx > static_cast<int>(list.size()))
                runtimeError("Insert index %d out of bounds", idx);
            {
                std::string gerr = naab::checkArrayGrowth(governance_, list.size() + 1);
                if (!gerr.empty()) runtimeError("%s", gerr.c_str());
            }
            list.insert(list.begin() + idx, args[1]);
            return interpreter::NaabVal::makeNull();
        }
        // Common misspellings
        if (method == "len") {
            runtimeError("Unknown method: .len()\n  Did you mean: .length() or the builtin len(x)?");
        }
        if (method == "append") {
            runtimeError("Unknown method: .append()\n  Did you mean: .push()?");
        }
        if (method == "includes") {
            runtimeError("Unknown method: .includes()\n  Did you mean: .contains()?");
        }
        if (method == "findIndex") {
            runtimeError("Unknown method: .findIndex()\n  Did you mean: .indexOf()?");
        }
        runtimeError("List has no method '%s'\n\n"
                     "  Available list methods:\n"
                     "    .length(), .size(), .push(item), .pop(), .shift(), .unshift(item),\n"
                     "    .get(i), .contains(item), .indexOf(item), .join(sep),\n"
                     "    .reverse(), .sort(), .slice(start, end), .first(), .last(),\n"
                     "    .find(fn), .forEach(fn), .insert(i, item),\n"
                     "    .isEmpty(), .flat(), .unique(), .clone()\n", method.c_str());
    }

    // Dict methods
    if (obj.isDict()) {
        auto& dict = obj.asDict();
        if (method == "size" || method == "length") {
            return interpreter::NaabVal::makeInt(static_cast<int>(dict.size()));
        }
        if (method == "get") {
            if (argc < 1) runtimeError("get() requires 1 argument");
            std::string key = args[0].toString();
            auto it = dict.find(key);
            if (it != dict.end()) return it->second;
            if (argc >= 2) return args[1]; // default value
            if (!dict.empty()) {
                std::vector<std::string> keys;
                keys.reserve(dict.size());
                for (const auto& [k, v] : dict) { (void)v; keys.push_back(k); }
                naab::error::hintDictGetMiss(key, keys);
            }
            return interpreter::NaabVal::makeNull();
        }
        if (method == "has" || method == "has_key" || method == "contains" || method == "containsKey") {
            if (argc < 1) runtimeError("has() requires 1 argument");
            return interpreter::NaabVal::makeBool(dict.count(args[0].toString()) > 0);
        }
        if (method == "keys") {
            std::vector<interpreter::NaabVal> keys;
            for (auto& [k, v] : dict) {
                (void)v;
                keys.push_back(interpreter::NaabVal::makeString(k));
            }
            return interpreter::NaabVal::makeList(std::move(keys));
        }
        if (method == "values") {
            std::vector<interpreter::NaabVal> values;
            for (auto& [k, v] : dict) {
                (void)k;
                values.push_back(v);
            }
            return interpreter::NaabVal::makeList(std::move(values));
        }
        if (method == "put" || method == "set") {
            if (argc < 2) runtimeError("put() requires 2 arguments");
            dict[args[0].toString()] = args[1];
            return interpreter::NaabVal::makeNull();
        }
        if (method == "remove" || method == "delete") {
            if (argc < 1) runtimeError("remove() requires 1 argument");
            dict.erase(args[0].toString());
            return interpreter::NaabVal::makeNull();
        }
        if (method == "isEmpty") {
            return interpreter::NaabVal::makeBool(dict.empty());
        }
        if (method == "clone" || method == "copy") {
            std::unordered_map<std::string, interpreter::NaabVal> copy(dict.begin(), dict.end());
            return interpreter::NaabVal::makeDict(std::move(copy));
        }
        if (method == "getString" || method == "getInt" || method == "getFloat" || method == "getBool") {
            if (argc < 1) runtimeError("%s() requires at least 1 argument", method.c_str());
            std::string key = args[0].toString();
            auto it = dict.find(key);
            if (it != dict.end()) return it->second;
            if (argc >= 2) return args[1];
            return interpreter::NaabVal::makeNull();
        }
        if (method == "entries") {
            std::vector<interpreter::NaabVal> entries;
            for (auto& [k, v] : dict) {
                std::vector<interpreter::NaabVal> entry;
                entry.push_back(interpreter::NaabVal::makeString(k));
                entry.push_back(v);
                entries.push_back(interpreter::NaabVal::makeList(std::move(entry)));
            }
            return interpreter::NaabVal::makeList(std::move(entries));
        }
        if (method == "merge") {
            if (argc < 1) runtimeError("merge() requires 1 argument");
            if (!args[0].isDict()) runtimeError("merge() argument must be a dict");
            auto copy = dict;
            for (auto& [k, v] : args[0].asDict()) copy[k] = v;
            return interpreter::NaabVal::makeDict(std::move(copy));
        }
        // Common misspellings
        if (method == "len") {
            runtimeError("Unknown method: .len()\n  Did you mean: .size()?");
        }
        if (method == "set") {
            runtimeError("Unknown method: .set()\n  Did you mean: .put(key, value)?");
        }
        if (method == "delete") {
            runtimeError("Unknown method: .delete()\n  Did you mean: .remove(key)?");
        }
        if (method == "containsKey") {
            runtimeError("Unknown method: .containsKey()\n  Did you mean: .has(key)?");
        }
        runtimeError("Dict has no method '%s'\n\n"
                     "  Available dict methods:\n"
                     "    .size(), .get(key), .get(key, default), .has(key),\n"
                     "    .put(key, value), .remove(key), .keys(), .values(),\n"
                     "    .entries(), .isEmpty(), .clone(), .merge(other)\n", method.c_str());
    }

    // Block method calls: dispatch to executor->callFunction
    if (obj.isBlock()) {
        auto& block = obj.asBlock();
        auto* executor = block->getExecutor();
        if (executor) {
            std::vector<interpreter::NaabVal> arg_vec(args, args + argc);
            interpreter::NaabVal result = executor->callFunction(method, arg_vec);
            std::string size_err = foreignResultError(governance_, block->metadata.language, result);
            if (!size_err.empty()) runtimeError("%s", size_err.c_str());
            return result;
        }
    }

    if (obj.isNull()) {
        runtimeError("Cannot call method '%s' on null\n\n"
                     "  Hint: The value may be null from env.get() or dict access.\n"
                     "  Use ?? to provide a default: value ?? \"fallback\"\n"
                     "  Or use env.get(key, default) for environment variables.",
                     method.c_str());
    }
    runtimeError("Cannot call method '%s' on %s", method.c_str(), obj.getTypeName().c_str());
}

// The module gates a stdlib call gets before it runs: the filesystem mode and
// path policy (for what filesystemAccessMode() classifies), the network gate on
// http, and the dangerous-call policy. One copy for both VM routes that call a
// stdlib function (OP_CALL_METHOD, and OP_GET_MEMBER's zero-argument call), so a
// gate added to one route cannot miss the other -- the second route had only the
// checks someone remembered to copy (A51). args[0..argc) are the call's
// arguments; refusal is a runtimeError, as at the call site.
// A taint sink can name a NAAb function -- `post`, or `net.post` from an
// imported module (F-33). sinks used to match only the names the engine passes
// at its own check sites (a stdlib call's module.method, <lang>_exec, print,
// variable assignment), so a sink naming a NAAb function loaded without a word
// and was never checked. The call is judged by the name it is WRITTEN under
// (chunk.call_names, recorded by the compiler from calleeName(), the text the
// static report judges too) against the live rules, so a sink a reload adds
// applies. Only a call about to enter a NAAb function comes here: a stdlib call
// has its own check under its module name, and checking it twice would record
// two violations for one call.
void VM::checkNaabFunctionSink(const Chunk& chunk, int offset, int argc,
                               const std::string& resolved) {
    if (!governance_ || !governance_->isActive()) return;
    if (!governance_->getRules().taint_tracking.enabled) return;
    bool any_tainted = false;
    for (int ai = 0; ai < argc && !any_tainted; ai++) {
        ptrdiff_t arg_offset = (stack_top_ - argc + ai) - stack_.get();
        any_tainted = taint_stack_[arg_offset];
    }
    if (!any_tainted) return;
    // The written name first; a sink written as the resolved name (the type's
    // method, `Client.send`) must hold for the instance form too.
    std::string name;
    auto it = chunk.call_names.find(offset);
    if (it != chunk.call_names.end() && governance_->isTaintSink(it->second)) name = it->second;
    else if (!resolved.empty() && governance_->isTaintSink(resolved)) name = resolved;
    if (name.empty()) return;
    const int line = chunk.getLine(offset);
    for (int ai = 0; ai < argc; ai++) {
        ptrdiff_t arg_offset = (stack_top_ - argc + ai) - stack_.get();
        if (!taint_stack_[arg_offset]) continue;
        std::string arg_label = "argument " + std::to_string(ai) + " of '" + name + "()'";
        std::string terr = governance_->checkTaintedValueAtSink(arg_label, name, current_file_, line);
        if (!terr.empty()) runtimeError("%s", terr.c_str());
    }
}

void VM::stdlibCallGates(const std::string& mod, const std::string& method,
                         int argc, interpreter::NaabVal* args, int line) {
    if (!governance_) return;
    std::string fs_mode =
        governance::GovernanceEngine::filesystemAccessMode(mod, method);
    if (!fs_mode.empty()) {
        // log.set_output("stderr"/"stdout") names no file.
        bool fs_is_file_sink = true;
        if (mod == "log" && argc > 0) {
            interpreter::NaabVal sink = args[0];
            if (sink.isString() && (sink.asString() == "stderr" ||
                                    sink.asString() == "stdout")) {
                fs_is_file_sink = false;
            }
        }
        if (fs_is_file_sink) {
            // Gates: capabilities.filesystem.mode. isActive() is
            // false only for `mode: "off"`; note the sibling
            // checkDangerousCall below already carries this gate.
            std::string err = governance_->isActive()
                ? governance_->checkFilesystemAllowed(fs_mode) : std::string();
            if (!err.empty()) runtimeError("%s", err.c_str());
            // Path-level access check (first arg = file path)
            if (argc > 0) {
                interpreter::NaabVal path_arg = args[0];
                if (path_arg.isString()) {
                    // Gates: capabilities.filesystem allowed_paths/blocked_paths.
                    const std::string op_label = mod + "." + method;
                    const bool follow_final = !security::safe_fs::judgesLinkItself(mod, method);
                    std::string perr = governance_->isActive()
                        ? governance_->checkPathAccess(path_arg.asString(), fs_mode, op_label, follow_final)
                        : std::string();
                    if (!perr.empty()) runtimeError("%s", perr.c_str());
                }
            }
            // copy/move: also check destination path (second arg).
            // A directory destination is resolved to the file
            // the OS will land on (dir/basename(src)), or a
            // copy INTO a protected path is validated against
            // the directory name and passes.
            if ((method == "copy" || method == "move") && argc > 1) {
                interpreter::NaabVal dest_arg = args[1];
                interpreter::NaabVal src_arg = args[0];
                if (dest_arg.isString()) {
                    std::string eff = governance::GovernanceEngine::copyMoveDestination(
                        src_arg.isString() ? src_arg.asString() : std::string(),
                        dest_arg.asString());
                    // Gates: the same path policy, on a copy/move DESTINATION.
                    std::string perr = governance_->isActive()
                        ? governance_->checkPathAccess(eff, "write")
                        : std::string();
                    if (!perr.empty()) runtimeError("%s", perr.c_str());
                }
            }
        }
    }
    if (mod == "http") {
        // Gates: capabilities.network on a stdlib http call.
        std::string err = governance_->isActive()
            ? governance_->checkNetworkAllowed() : std::string();
        if (!err.empty()) runtimeError("%s", err.c_str());
    } else if (mod == "env") {
        // Finding E fix: enforce governance dangerous-call policy on env access
        if (governance_->isActive()) {
            std::string full = "env." + method;
            std::string err = governance_->checkDangerousCall("naab", full, 0);
            if (!err.empty()) runtimeError("%s", err.c_str());
        }
    }

    // Generic dangerous-calls policy check for ALL stdlib modules
    // (mirrors tree-walker call_dispatch.cpp:1366 — Finding C parity)
    if (governance_->isActive()) {
        std::string full_call = mod + "." + method;
        std::string derr = governance_->checkDangerousCall("naab", full_call, line);
        if (!derr.empty()) runtimeError("%s", derr.c_str());
    }
}

interpreter::NaabVal VM::callStdlibMethod(const std::string& module, const std::string& method,
                                          int argc, interpreter::NaabVal* args) {
    if (!stdlib_) {
        runtimeError("Stdlib not available");
    }

    // Rate limiting for stdlib calls
    if (governance_ && governance_->isActive()) {
        {
            std::string rate_err = governance_->checkStdlibRate();
            if (!rate_err.empty()) runtimeError("%s", rate_err.c_str());
        }
        if (module == "file") {
            std::string rate_err = governance_->checkFileOpsRate();
            if (!rate_err.empty()) runtimeError("%s", rate_err.c_str());
        }
    }

    // Convert args to vector for stdlib call
    std::vector<interpreter::NaabVal> arg_vec(args, args + argc);
    auto mod = stdlib_->getModule(module);
    if (!mod) {
        runtimeError("Unknown stdlib module '%s'", module.c_str());
    }
    auto result = mod->call(method, arg_vec);
    // Write back mutated args to stack (stdlib functions like array.pop mutate args[0])
    // This updates the stack copy, which we then propagate to locals below
    for (int i = 0; i < argc; i++) {
        args[i] = arg_vec[i];
    }
    return result;
}


// ============================================================================
// Upvalues
// ============================================================================

std::shared_ptr<ObjUpvalue> VM::captureUpvalue(interpreter::NaabVal* local) {
    // Walk the open upvalue list to see if we already have one for this slot
    std::shared_ptr<ObjUpvalue> prev;
    std::shared_ptr<ObjUpvalue> current = open_upvalues_;

    while (current && current->location > local) {
        prev = current;
        current = current->next;
    }

    if (current && current->location == local) {
        return current;  // Reuse existing upvalue
    }

    // Create new upvalue
    auto upvalue = std::make_shared<ObjUpvalue>();
    upvalue->location = local;
    upvalue->is_open = true;
    upvalue->next = current;

    if (!prev) {
        open_upvalues_ = upvalue;
    } else {
        prev->next = upvalue;
    }

    return upvalue;
}

void VM::closeUpvalues(interpreter::NaabVal* last) {
    while (open_upvalues_ && open_upvalues_->location >= last) {
        auto upvalue = open_upvalues_;
        // Copy taint from stack position to upvalue before closing
        if (governance_) {
            size_t stack_offset = static_cast<size_t>(upvalue->location - stack_.get());
            upvalue->tainted = taint_stack_[stack_offset];
            // Copy lineage from stack slot to closed upvalue
            if (upvalue->tainted && !taint_lineage_map_.empty()) {
                auto lit = taint_lineage_map_.find(stack_offset);
                if (lit != taint_lineage_map_.end()) {
                    upvalue->lineage_func = lit->second.source_func;
                    upvalue->lineage_arg = lit->second.source_arg;
                }
            }
        }
        upvalue->closed = *upvalue->location;
        upvalue->location = &upvalue->closed;
        upvalue->is_open = false;
        open_upvalues_ = upvalue->next;
    }
}

// ============================================================================
// Helper Error Messages (DX parity with tree-walker interpreter)
// ============================================================================

std::string VM::getVariableHelper(const std::string& name) const {
    // Known non-NAAb identifiers — mirrors interpreter.cpp:293-388 exactly
    if (name == "Sys" || name == "System" || name == "sys") {
        return "\n  NAAb does not have a 'Sys' object. Use built-in functions directly:\n"
               "    print(\"hello\")          // instead of Sys.print(\"hello\")\n"
               "    print(\"error: oops\")    // instead of Sys.error(\"oops\")\n\n"
               "  IMPORTANT - Sys.callFunction is NOT needed in NAAb:\n"
               "    Functions are first-class values. Call them directly:\n"
               "      let fn = someDict.get(\"myFunc\")\n"
               "      let result = fn(arg1, arg2)    // NOT Sys.callFunction(fn, arg1, arg2)\n"
               "      // or: someDict.myFunc(arg1, arg2)\n\n"
               "  Common replacements:\n"
               "    Sys.callFunction(fn, a, b) -> fn(a, b)\n"
               "    Sys.print(msg)             -> print(msg)\n"
               "    Sys.exit(code)             -> // just return or end the block\n\n"
               "  Built-in functions: print, len, type, typeof, int, float, string, bool\n"
               "  For sleep: import time; time.sleep(seconds)\n"
               "  For exit:  NAAb has no exit(). End the main block or return from functions.";
    }
    if (name == "Console" || name == "console") {
        return "\n  NAAb does not have a 'Console' object. Use:\n"
               "    print(\"hello\")          // instead of Console.log(\"hello\")\n"
               "    print(\"error: oops\")    // instead of Console.error(\"oops\")";
    }
    if (name == "Math") {
        return "\n  NAAb math functions are in the 'math' module (lowercase):\n"
               "    import math\n"
               "    let x = math.sqrt(16)   // instead of Math.sqrt(16)\n"
               "    let pi = math.PI";
    }
    if (name == "Array") {
        return "\n  NAAb array functions are in the 'array' module (lowercase):\n"
               "    import array\n"
               "    array.push(myArr, item) // instead of Array.push(...)";
    }
    if (name == "String") {
        return "\n  NAAb string functions are in the 'string' module (lowercase):\n"
               "    import string\n"
               "    string.upper(myStr)     // instead of String.toUpperCase(...)";
    }
    if (name == "File" || name == "fs" || name == "FS") {
        return "\n  NAAb file functions are in the 'file' module:\n"
               "    import file\n"
               "    let content = file.read(\"path.txt\")";
    }
    if (name == "sleep") {
        return "\n  'sleep' is not a global built-in. It's in the time module:\n"
               "    import time\n"
               "    time.sleep(1.0)          // sleep for 1 second";
    }
    if (name == "exit") {
        return "\n  NAAb has no exit() function. To stop execution:\n"
               "    return              // from a function\n"
               "    // or just let the main block end naturally";
    }
    if (name == "error") {
        return "\n  'error' is not a built-in function. To print errors:\n"
               "    print(\"ERROR: something went wrong\")\n"
               "  To throw an error:\n"
               "    throw \"something went wrong\"";
    }
    if (name == "require" || name == "include") {
        return "\n  NAAb uses 'import' for modules, not 'require':\n"
               "    import \"path/to/module.naab\" as MyModule\n"
               "    import math        // stdlib module";
    }
    if (name == "callFunction") {
        return "\n  NAAb does not need callFunction(). Functions are first-class:\n"
               "    let fn = myDict.get(\"funcName\")\n"
               "    let result = fn(arg1, arg2)   // call directly\n"
               "    // or: myDict.funcName(arg1, arg2)";
    }
    if (name == "args" || name == "argv" || name == "arguments" || name == "ARGV") {
        return "\n  NAAb does not have a global '" + name + "' variable.\n"
               "    Use env.get_args() to access command-line arguments:\n\n"
               "    let args = env.get_args()\n"
               "    let cmd = args.get(0) ?? \"help\"\n";
    }
    if (name == "process" || name == "os" || name == "OS") {
        return "\n  NAAb does not have a '" + name + "' object.\n"
               "    For environment variables: env.get(\"VAR_NAME\")\n"
               "    For command-line arguments: let args = env.get_args()";
    }
    if (name == "this" || name == "self") {
        return "\n  NAAb does not use '" + name + "'. In structs, access fields directly:\n"
               "    struct Point { x: Int, y: Int }\n"
               "  In closures/dicts, capture variables from the enclosing scope.";
    }
    if (name == "True" || name == "False") {
        std::string correct = (name == "True") ? "true" : "false";
        return "\n  NAAb uses '" + correct + "' (lowercase), not Python's '" + name + "':\n"
               "    let x = " + correct + "\n"
               "  Inside <<python>> blocks, use Python's " + name + ".";
    }
    if (name == "None" || name == "nil" || name == "undefined") {
        return "\n  NAAb uses 'null' (not '" + name + "'):\n"
               "    let x = null\n"
               "  Inside <<python>> blocks, use Python's None.";
    }
    if (name == "Object" || name == "Map") {
        return "\n  NAAb dicts are created with literal syntax:\n"
               "    let d = {\"key\": \"value\"}\n"
               "    d.get(\"key\")    // access values\n"
               "    d.put(\"k\", v)   // set values";
    }
    if (name == "JSON") {
        return "\n  NAAb does not have a JSON object. Use the json module (lowercase):\n"
               "    let data = json.parse(str)      // instead of JSON.parse(str)\n"
               "    let str = json.stringify(data)   // instead of JSON.stringify(data)\n"
               "  Dicts are native: let d = {\"key\": \"value\"}";
    }
    if (name == "round" || name == "abs" || name == "floor" || name == "ceil" ||
        name == "sqrt" || name == "pow" || name == "min" || name == "max" ||
        name == "random" || name == "sin" || name == "cos") {
        return "\n  '" + name + "' is not a builtin. It's in the math module:\n"
               "    use math\n"
               "    let x = math." + name + "(...)\n";
    }
    if (name == "PI" || name == "pi" || name == "E") {
        std::string correct = (name == "E") ? "E" : "PI";
        return "\n  '" + name + "' is not a builtin. It's a math constant:\n"
               "    use math\n"
               "    let x = math." + correct + "\n";
    }
    if (name == "keys" || name == "values" || name == "entries") {
        return "\n  '" + name + "' is not a global function. Use dot-notation on a dict:\n"
               "    let k = my_dict." + name + "()\n";
    }
    if (name == "push" || name == "pop" || name == "shift" || name == "unshift" ||
        name == "sort" || name == "sorted" || name == "reverse" || name == "contains" || name == "find") {
        return "\n  '" + name + "' is not a global function. Use dot-notation:\n"
               "    my_array." + name + "(...)\n";
    }
    if (name == "upper" || name == "lower" || name == "trim" || name == "split" ||
        name == "replace" || name == "starts_with" || name == "ends_with") {
        return "\n  '" + name + "' is not a global function. Use dot-notation:\n"
               "    my_string." + name + "(...)\n"
               "  Or use the string module:\n"
               "    use string\n"
               "    string." + name + "(my_string, ...)\n";
    }
    if (name == "parseInt" || name == "parseFloat" || name == "Number") {
        return "\n  NAAb uses type cast builtins instead:\n"
               "    let x = int(\"42\")      // parseInt\n"
               "    let y = float(\"3.14\")  // parseFloat\n";
    }
    if (name == "toString" || name == "str") {
        return "\n  NAAb uses the string() cast builtin:\n"
               "    let s = string(42)   // \"42\"\n";
    }
    if (name == "reversed") {
        return "\n  'reversed' is not a builtin. Arrays have a mutable method:\n"
               "    my_array.reverse()   // mutates in place\n";
    }
    if (name == "enumerate" || name == "zip") {
        return "\n  NAAb does not have '" + name + "'. Use index-based loops:\n"
               "    for i in 0..len(arr) {\n"
               "        let item = arr[i]\n"
               "    }\n";
    }
    if (name == "map" || name == "filter" || name == "reduce") {
        return "\n  '" + name + "' is not a global function. Use the array module:\n"
               "    use array\n"
               "    array." + name + "_fn(arr, fn(x) { return x })\n";
    }
    if (name == "append" || name == "extend") {
        return "\n  NAAb arrays use push() instead of '" + name + "':\n"
               "    my_array.push(item)\n";
    }
    if (name == "spawn" || name == "task") {
        return "\n  NAAb uses 'async function' for concurrent tasks:\n"
               "    async function myTask() { ... }\n"
               "    let future = myTask()\n"
               "    let result = await future\n";
    }
    if (name == "wait" || name == "wait_all" || name == "waitAll") {
        return "\n  NAAb uses 'await' keyword, not wait()/wait_all():\n"
               "    let result = await future\n";
    }
    if (name == "format" || name == "sprintf" || name == "printf") {
        return "\n  NAAb uses string concatenation with + operator:\n"
               "    let msg = \"Hello \" + name + \"!\"\n"
               "  Or use string() for type conversion:\n"
               "    let msg = \"Count: \" + string(count)\n";
    }

    // Fall back to fuzzy matching via error_helpers (stdlib modules, Python operators,
    // common typos, Levenshtein distance)
    std::vector<std::string> candidates;
    candidates.reserve(globals_->size());
    for (const auto& [gname, _] : *globals_) {
        // Skip internal markers
        if (gname.find("__stdlib_module__:") == 0) continue;
        if (gname.find("__builtin__:") == 0) continue;
        candidates.push_back(gname);
    }
    std::string fuzzy = naab::error::suggestForUndefinedVariable(name, candidates);
    // ALL_CAPS is almost always shell/env syntax that NAAb interpolated out of
    // a string ("echo ${HOME}") -- add the escape, keep any typo suggestion.
    if (interp::isAllCapsName(name)) fuzzy += interp::undefinedCapsHint(name);
    return fuzzy;
}

// ============================================================================
// Error reporting
// ============================================================================

// ============================================================================
// Contracts: requires / ensures (Bundle 11, naab/contract_expr.h)
// ============================================================================

namespace {

// --contract-search: a clause that failed during a searched call. A
// GovernanceHardError, so nothing between the clause and the search driver --
// a NAAb try/catch, a native callback's catch -- swallows it, as nothing
// swallows a HARD block; the driver is the only catch for this type.
struct ContractSearchStop : public governance::GovernanceHardError {
    bool entry_requires;  // the searched call's own requires: the input is set aside
    std::string function, kind, clause, outcome;
    ContractSearchStop(bool entry, std::string fn, std::string k, std::string c, std::string o)
        : governance::GovernanceHardError("a contract clause failed during --contract-search"),
          entry_requires(entry), function(std::move(fn)), kind(std::move(k)),
          clause(std::move(c)), outcome(std::move(o)) {}
};

std::string renderContractValue(const interpreter::NaabVal& v) {
    if (v.isString()) return "\"" + v.asString() + "\"";
    return v.toString();
}

std::string contractFirstLine(const std::string& s) {
    auto nl = s.find('\n');
    return nl == std::string::npos ? s : s.substr(0, nl);
}

}  // namespace

}  // namespace vm
namespace stdlib {
interpreter::NaabVal jsonToValue(const nlohmann::json& j);  // json_impl.cpp
// What a shape field may hold, as canonical JSON text (json_impl.cpp).
bool shapeDataToJsonText(const interpreter::NaabVal& v, std::string& out, std::string& why);
}  // namespace stdlib
namespace vm {

void VM::refuseInContractClause(const char* what) {
    runtimeError("Contract clause error: a contract clause may not %s", what);
}

void VM::evaluateClause(CompiledFunction* check, const std::vector<interpreter::NaabVal>& args,
                        interpreter::NaabVal& value, std::string& eval_error) {
    // A clause's own return writes the engine's per-thread return-taint
    // flag; put back what the program's code left there, so checking a
    // contract can neither launder a taint nor invent one.
    const bool saved_taint = governance_->lastReturnWasTainted();
    const std::string saved_source = governance_->lastTaintSource();
    ++contract_eval_depth_;
    try {
        auto closure = std::make_shared<VMClosure>(
            check, std::vector<std::shared_ptr<ObjUpvalue>>{});
        value = callNaabFunction(interpreter::NaabVal::makeVMClosure(std::move(closure)),
                                 args);
    } catch (const governance::GovernanceHardError&) {
        --contract_eval_depth_;
        governance_->setLastReturnTainted(saved_taint, saved_source);
        throw;
    } catch (const std::exception& e) {
        eval_error = contractFirstLine(e.what());
    }
    --contract_eval_depth_;
    governance_->setLastReturnTainted(saved_taint, saved_source);
}

// ---------------------------------------------------------------------------
// Bundle 23 PR 2: agent.run_shape's questions (naab/shape_vm_hooks.h)
// ---------------------------------------------------------------------------


shape::ClauseVerdict VM::evalShapeClause(const std::string& shape_name, const std::string& text,
                                         const std::map<std::string, std::string>& scope) {
    shape::ClauseVerdict verdict;
    if (!entry_function_ || !governance_) {
        verdict.error = "the clause was not compiled with this program";
        return verdict;
    }
    auto it = entry_function_->shape_clauses.find(shape::clauseKey(shape_name, text));
    if (it == entry_function_->shape_clauses.end() || !it->second) {
        verdict.error = "the clause was not compiled with this program";
        return verdict;
    }
    // The clause's parameters are the shape's fields in name order, as
    // Compiler::compileShapeClauses() compiled it; std::map is that order.
    std::vector<interpreter::NaabVal> args;
    args.reserve(scope.size());
    for (const auto& [name, value_text] : scope) {
        (void)name;
        try {
            args.push_back(stdlib::jsonToValue(nlohmann::json::parse(value_text)));
        } catch (const std::exception&) {
            verdict.error = "a field's value did not convert";
            return verdict;
        }
    }
    interpreter::NaabVal value;
    std::string eval_error;
    evaluateClause(it->second, args, value, eval_error);
    if (!eval_error.empty()) {
        verdict.error = eval_error;
        return verdict;
    }
    if (!value.isBool()) {
        verdict.error = "it evaluated to " + value.getTypeName() + ", not true or false";
        return verdict;
    }
    verdict.holds = value.asBool();
    return verdict;
}

shape::FnActorResult VM::callShapeFunction(const std::string& name, const std::string& arg_json,
                                           bool arg_tainted) {
    using Status = shape::FnActorResult::Status;
    shape::FnActorResult r;
    if (!entry_function_) return r;  // NotFound
    auto it = entry_function_->entry_functions.find(name);
    if (it == entry_function_->entry_functions.end() || !it->second) return r;
    CompiledFunction* f = it->second;
    if (f->is_async || f->is_generator || f->max_arity != 1) {
        r.status = Status::NotCallable;
        r.detail = f->is_async ? "it is an async fn"
                 : f->is_generator ? "it is a generator"
                 : "it takes " + std::to_string(f->max_arity) + " parameters, not one";
        return r;
    }
    if (arg_json.empty()) {  // a probe: the function exists and can be an actor
        r.status = Status::Ok;
        return r;
    }
    interpreter::NaabVal arg;
    try {
        arg = stdlib::jsonToValue(nlohmann::json::parse(arg_json));
    } catch (const std::exception&) {
        r.status = Status::NotData;
        r.detail = "its argument did not convert";
        return r;
    }
    // A top-level function captures nothing: this closure is the declared one.
    auto closure = std::make_shared<VMClosure>(f, std::vector<std::shared_ptr<ObjUpvalue>>{});
    const std::vector<bool> taint{arg_tainted};
    interpreter::NaabVal result = callNaabFunction(
        interpreter::NaabVal::makeVMClosure(std::move(closure)), {arg}, false, &taint);
    r.tainted = governance_ && governance_->lastReturnWasTainted();
    std::string why;
    if (!stdlib::shapeDataToJsonText(result, r.json, why)) {
        r.status = Status::NotData;
        r.detail = why;
        r.json.clear();
        return r;
    }
    r.status = Status::Ok;
    return r;
}

void VM::evalContractClauses(CompiledFunction* fn, bool ensures,
                             const std::vector<interpreter::NaabVal>& args,
                             const interpreter::NaabVal* result, int line,
                             const std::string& file, int frame_index) {
    const auto& clauses = ensures ? fn->contract_ensures : fn->contract_requires;
    for (const auto& clause : clauses) {
        if (!clause.check) continue;
        std::vector<interpreter::NaabVal> call_args = args;
        if (ensures) call_args.push_back(result ? *result : interpreter::NaabVal::makeNull());
        interpreter::NaabVal value;
        std::string eval_error;
        evaluateClause(clause.check, call_args, value, eval_error);
        // Only true holds. A clause that is not a boolean, or that cannot be
        // evaluated, is a violation: it checked nothing.
        if (eval_error.empty() && value.isBool() && value.asBool()) continue;

        std::string outcome;
        if (!eval_error.empty()) {
            outcome = "could not be evaluated: " + eval_error;
        } else if (value.isBool()) {
            outcome = "evaluated to false";
        } else {
            outcome = "evaluated to " + value.getTypeName() + " " +
                      governance_->contractShownValue(renderContractValue(value)) +
                      ", not true or false";
        }
        const char* kind = ensures ? "ensures" : "requires";
        if (contract_search_ && contract_search_frame_ >= 0) {
            throw ContractSearchStop(!ensures && frame_index == contract_search_frame_,
                                     fn->name, kind, clause.text, outcome);
        }
        std::vector<std::pair<std::string, std::string>> values;
        for (size_t i = 0; i < args.size(); ++i) {
            std::string pname = (i + 1 < fn->local_names.size() && !fn->local_names[i + 1].empty())
                ? fn->local_names[i + 1] : ("argument " + std::to_string(i + 1));
            values.emplace_back(pname, renderContractValue(args[i]));
        }
        if (ensures && result) values.emplace_back("result", renderContractValue(*result));
        std::string err = governance_->checkContractClauseFailed(
            fn->name, ensures, clause.text, outcome, values, line, file);
        if (!err.empty()) runtimeError("%s", err.c_str());
    }
}

void VM::checkReturnContracts(CallFrame* frame, const interpreter::NaabVal& result_in, int line,
                              bool explicit_value) {
    CompiledFunction* fn = frame->function;
    const std::string file = frame->source_file.empty() ? current_file_ : frame->source_file;
    const interpreter::NaabVal result = result_in;
    if (!fn->contract_ensures.empty() && frame->contract_args) {
        const std::vector<interpreter::NaabVal> args = *frame->contract_args;
        evalContractClauses(fn, true, args, &result, line, file, frame_count_ - 1);
    }
    if (!explicit_value) {
        const auto& fns = governance_->getRules().contracts.functions;
        if (fns.find(fn->name) == fns.end()) return;
    }
    std::string err = governance_->checkFunctionContract(
        fn->name, result.toString(), result.getTypeName(), line, file);
    if (!err.empty()) {
        governance_->logContractCheck(fn->name, "FAIL", err, file, line);
        runtimeError("%s", err.c_str());
    }
}

void VM::runContractSearchCases() {
    // One line per case, then one closing line with the count: the worker's
    // event stream drops lines longer than an event (worker.h), and the count
    // lets naab-gov tell a finished search from one cut short.
    auto emit = [&](const nlohmann::json& j) {
        if (contract_search_fd_ < 0) return;
        std::string text = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
        size_t off = 0;
        while (off < text.size()) {
#ifdef _WIN32
            int n = _write(contract_search_fd_, text.data() + off,
                           static_cast<unsigned>(text.size() - off));
#else
            ssize_t n = ::write(contract_search_fd_, text.data() + off, text.size() - off);
            if (n < 0 && errno == EINTR) continue;
#endif
            if (n <= 0) break;
            off += static_cast<size_t>(n);
        }
    };
    auto cut = [](std::string t, size_t n) {
        if (t.size() > n) t = t.substr(0, n - 3) + "...";
        return t;
    };
    auto shown = [&](const std::string& text) {
        return governance_ ? governance_->contractShownValue(text) : cut(text, 80);
    };
    size_t index = 0;
    for (const auto& c : contract_search_cases_) {
        nlohmann::json rec;
        rec["index"] = index++;
        auto git = globals_->find(c.function);
        if (git == globals_->end() || !git->second->value.isVMClosure()) {
            rec["outcome"] = "missing";
            emit({{"contract_search_case", rec}});
            continue;
        }
        std::vector<interpreter::NaabVal> args;
        bool bad = false;
        for (const auto& a : c.args_json) {
            try {
                args.push_back(stdlib::jsonToValue(nlohmann::json::parse(a)));
            } catch (const std::exception&) {
                bad = true;
                break;
            }
        }
        if (bad) {
            rec["outcome"] = "bad_case";
            emit({{"contract_search_case", rec}});
            continue;
        }
        contract_search_frame_ = frame_count_;
        try {
            interpreter::NaabVal r = callNaabFunction(git->second->value, args);
            rec["outcome"] = "returned";
            rec["result"] = shown(renderContractValue(r));
        } catch (const ContractSearchStop& stop) {
            rec["outcome"] = stop.entry_requires ? "requires_unmet" : "violated";
            rec["in_function"] = cut(stop.function, 200);
            rec["kind"] = stop.kind;
            rec["clause"] = cut(stop.clause, 300);
            rec["detail"] = cut(stop.outcome, 300);
        } catch (const governance::GovernanceHardError&) {
            contract_search_frame_ = -1;
            throw;  // a governance block ends the search as it ends a run
        } catch (const std::exception& e) {
            rec["outcome"] = "threw";
            rec["error"] = shown(contractFirstLine(e.what()));
        }
        contract_search_frame_ = -1;
        emit({{"contract_search_case", rec}});
    }
    emit({{"contract_search_done", {{"version", 1}, {"cases", index}}}});
}

void VM::runtimeError(const char* format, ...) {
    va_list args;
    va_start(args, format);
    va_list args_copy;
    va_copy(args_copy, args);
    int needed = vsnprintf(nullptr, 0, format, args_copy);
    va_end(args_copy);

    std::string msg(needed + 1, '\0');
    vsnprintf(msg.data(), msg.size(), format, args);
    va_end(args);
    msg.resize(needed);

    // Stack trace (always — both caught and uncaught errors need context)
    std::string trace = stackTraceText();

    // If there's an exception handler, route through it (with context)
    if (!exception_handlers_.empty()) {
        throw VMException(msg + trace);
    }

    throw std::runtime_error(msg + trace);
}

std::string VM::stackTraceText() const {
    std::string trace;
    for (int i = frame_count_ - 1; i >= 0; i--) {
        const CallFrame* f = &frames_[i];
        const CompiledFunction* fn = f->function;
        int offset = static_cast<int>(f->ip - fn->chunk.code.data()) - 1;
        int line = fn->chunk.getLine(offset);
        trace += "\n  at ";
        if (fn->name.empty()) {
            trace += "<script>";
        } else {
            trace += fn->name + "()";
        }
        trace += " [" + fn->source_file + ":" + std::to_string(line) + "]";
    }
    return trace;
}

std::vector<interpreter::NaabVal> VM::gcRoots() const {
    std::vector<interpreter::NaabVal> roots;
    roots.reserve(static_cast<size_t>(stack_top_ - stack_.get()) + globals_->size() + pending_errors_.size());
    for (auto* p = stack_.get(); p < stack_top_; ++p) roots.push_back(*p);
    // Every file's names: a value only a module's function can still reach is
    // in that module's table alone (A381).
    std::unordered_set<const GlobalSlot*> seen;
    auto add = [&](const GlobalTable& table) {
        for (auto& [k, slot] : table)
            if (seen.insert(slot.get()).second) roots.push_back(slot->value);
    };
    add(*globals_);
    for (auto& [id, table] : module_names_) add(*table);
    for (auto& p : pending_errors_) roots.push_back(p.value);
    return roots;
}

// The one way an error reaches a handler. There were four copies, and none
// closed the variables a closure captured inside the try body itself, so the
// closure read whatever used the slot next (A355).
CallFrame* VM::deliverToHandler(const interpreter::NaabVal& value, bool tainted,
                                std::exception_ptr error, std::string trace) {
    const ExceptionHandler handler = exception_handlers_.back();
    exception_handlers_.pop_back();
    while (frame_count_ - 1 > handler.frame_index) {
        closeUpvalues(frames_[frame_count_ - 1].slots);
        frame_count_--;
    }
    closeUpvalues(handler.stack_base);
    CallFrame* frame = &frames_[frame_count_ - 1];
    stack_top_ = handler.stack_base;
    syncTaintTop();
    if (cond_taint_.size() > handler.cond_taint_depth) cond_taint_.resize(handler.cond_taint_depth);
    // An error raised in a finally block replaces the one that was pending.
    while (pending_errors_.size() > handler.pending_depth) pending_errors_.pop_back();
    frame->ip = handler.catch_ip;
    if (handler.guards_catch) {
        pending_errors_.push_back({std::move(error), std::move(trace), value});
    } else {
        push(value);
        if (tainted) peekTaint(0) = true;
    }
    return frame;
}

std::vector<std::string> VM::getStackTrace() const {
    std::vector<std::string> trace;
    for (int i = frame_count_ - 1; i >= 0; i--) {
        const CallFrame* f = &frames_[i];
        const CompiledFunction* fn = f->function;
        int offset = static_cast<int>(f->ip - fn->chunk.code.data()) - 1;
        int line = fn->chunk.getLine(offset);
        std::string entry = fn->name.empty() ? "<script>" : fn->name + "()";
        entry += " [" + fn->source_file + ":" + std::to_string(line) + "]";
        trace.push_back(std::move(entry));
    }
    return trace;
}

// ============================================================================
// Disassembler
// ============================================================================

static const char* opcodeName(OpCode op) {
    switch (op) {
        case OpCode::OP_CONST: return "OP_CONST";
        case OpCode::OP_NULL: return "OP_NULL";
        case OpCode::OP_TRUE: return "OP_TRUE";
        case OpCode::OP_FALSE: return "OP_FALSE";
        case OpCode::OP_POP: return "OP_POP";
        case OpCode::OP_POPN: return "OP_POPN";
        case OpCode::OP_DUP: return "OP_DUP";
        case OpCode::OP_SWAP: return "OP_SWAP";
        case OpCode::OP_ADD: return "OP_ADD";
        case OpCode::OP_SUB: return "OP_SUB";
        case OpCode::OP_MUL: return "OP_MUL";
        case OpCode::OP_DIV: return "OP_DIV";
        case OpCode::OP_MOD: return "OP_MOD";
        case OpCode::OP_NEG: return "OP_NEG";
        case OpCode::OP_NOT: return "OP_NOT";
        case OpCode::OP_EQ: return "OP_EQ";
        case OpCode::OP_NE: return "OP_NE";
        case OpCode::OP_LT: return "OP_LT";
        case OpCode::OP_LE: return "OP_LE";
        case OpCode::OP_GT: return "OP_GT";
        case OpCode::OP_GE: return "OP_GE";
        case OpCode::OP_IN: return "OP_IN";
        case OpCode::OP_GET_LOCAL: return "OP_GET_LOCAL";
        case OpCode::OP_SET_LOCAL: return "OP_SET_LOCAL";
        case OpCode::OP_GET_UPVALUE: return "OP_GET_UPVALUE";
        case OpCode::OP_SET_UPVALUE: return "OP_SET_UPVALUE";
        case OpCode::OP_GET_GLOBAL: return "OP_GET_GLOBAL";
        case OpCode::OP_SET_GLOBAL: return "OP_SET_GLOBAL";
        case OpCode::OP_DEFINE_GLOBAL: return "OP_DEFINE_GLOBAL";
        case OpCode::OP_GET_QUALIFIED: return "OP_GET_QUALIFIED";
        case OpCode::OP_JUMP: return "OP_JUMP";
        case OpCode::OP_JUMP_BACK: return "OP_JUMP_BACK";
        case OpCode::OP_JUMP_IF_FALSE: return "OP_JUMP_IF_FALSE";
        case OpCode::OP_JUMP_IF_TRUE: return "OP_JUMP_IF_TRUE";
        case OpCode::OP_JUMP_IF_NULL: return "OP_JUMP_IF_NULL";
        case OpCode::OP_CALL: return "OP_CALL";
        case OpCode::OP_CALL_METHOD: return "OP_CALL_METHOD";
        case OpCode::OP_RETURN: return "OP_RETURN";
        case OpCode::OP_RETURN_NULL: return "OP_RETURN_NULL";
        case OpCode::OP_CLOSURE: return "OP_CLOSURE";
        case OpCode::OP_CLOSE_UPVALUE: return "OP_CLOSE_UPVALUE";
        case OpCode::OP_LIST: return "OP_LIST";
        case OpCode::OP_DICT: return "OP_DICT";
        case OpCode::OP_GET_INDEX: return "OP_GET_INDEX";
        case OpCode::OP_SET_INDEX: return "OP_SET_INDEX";
        case OpCode::OP_GET_MEMBER: return "OP_GET_MEMBER";
        case OpCode::OP_SET_MEMBER: return "OP_SET_MEMBER";
        case OpCode::OP_RANGE: return "OP_RANGE";
        case OpCode::OP_STRUCT_NEW: return "OP_STRUCT_NEW";
        case OpCode::OP_STRUCT_INIT_FIELD: return "OP_STRUCT_INIT_FIELD";
        case OpCode::OP_COPY_VALUE: return "OP_COPY_VALUE";
        case OpCode::OP_GET_ITER: return "OP_GET_ITER";
        case OpCode::OP_ITER_NEXT: return "OP_ITER_NEXT";
        case OpCode::OP_DESTRUCTURE_LIST: return "OP_DESTRUCTURE_LIST";
        case OpCode::OP_DESTRUCTURE_DICT: return "OP_DESTRUCTURE_DICT";
        case OpCode::OP_IMPORT: return "OP_IMPORT";
        case OpCode::OP_IMPORT_NAME: return "OP_IMPORT_NAME";
        case OpCode::OP_IMPORT_WILDCARD: return "OP_IMPORT_WILDCARD";
        case OpCode::OP_EXPORT_NAME: return "OP_EXPORT_NAME";
        case OpCode::OP_TRY_BEGIN: return "OP_TRY_BEGIN";
        case OpCode::OP_TRY_END: return "OP_TRY_END";
        case OpCode::OP_THROW: return "OP_THROW";
        case OpCode::OP_CATCH_BEGIN: return "OP_CATCH_BEGIN";
        case OpCode::OP_FINALLY_BEGIN: return "OP_FINALLY_BEGIN";
        case OpCode::OP_FINALLY_END: return "OP_FINALLY_END";
        case OpCode::OP_POLYGLOT: return "OP_POLYGLOT";
        case OpCode::OP_GOV_CHECK_FUNC: return "OP_GOV_CHECK_FUNC";
        case OpCode::OP_GOV_TAINT_MARK: return "OP_GOV_TAINT_MARK";
        case OpCode::OP_GOV_TAINT_CLEAR: return "OP_GOV_TAINT_CLEAR";
        case OpCode::OP_GOV_TAINT_CHECK_ASSIGN: return "OP_GOV_TAINT_CHECK_ASSIGN";
        case OpCode::OP_GOV_CHECK_POLYGLOT_VARS: return "OP_GOV_CHECK_POLYGLOT_VARS";
        case OpCode::OP_GOV_CHECK_CONTRACT_IN: return "OP_GOV_CHECK_CONTRACT_IN";
        case OpCode::OP_GOV_CHECK_CONTRACT_OUT: return "OP_GOV_CHECK_CONTRACT_OUT";
        case OpCode::OP_GOV_INCREMENT_BLOCK: return "OP_GOV_INCREMENT_BLOCK";
        case OpCode::OP_YIELD: return "OP_YIELD";
        case OpCode::OP_AWAIT: return "OP_AWAIT";
        case OpCode::OP_MAKE_GENERATOR: return "OP_MAKE_GENERATOR";
        case OpCode::OP_MAKE_ASYNC: return "OP_MAKE_ASYNC";
        case OpCode::OP_RUNTIME_START: return "OP_RUNTIME_START";
        case OpCode::OP_RUNTIME_EXEC: return "OP_RUNTIME_EXEC";
        case OpCode::OP_ARG_PASSED: return "OP_ARG_PASSED";
        case OpCode::OP_CONTRACT_ENTRY: return "OP_CONTRACT_ENTRY";
        case OpCode::OP_COND_TAINT: return "OP_COND_TAINT";
        case OpCode::OP_TAINT_OF: return "OP_TAINT_OF";
        case OpCode::OP_RANGE_ITER: return "OP_RANGE_ITER";
        case OpCode::OP_RANGE_NEXT: return "OP_RANGE_NEXT";
        case OpCode::OP_CHECK_TYPE: return "OP_CHECK_TYPE";
        case OpCode::OP_TRUNCATE: return "OP_TRUNCATE";
        case OpCode::OP_CHECK_RETURN: return "OP_CHECK_RETURN";
    }
    return "OP_UNKNOWN";
}

// ============================================================================
// Debugger: variable inspection
// ============================================================================

std::map<std::string, interpreter::NaabVal> VM::getCurrentScopeVariables() const {
    std::map<std::string, interpreter::NaabVal> vars;
    if (frame_count_ <= 0) return vars;
    const CallFrame& cf = frames_[frame_count_ - 1];
    const auto& names = cf.function->local_names;
    for (size_t i = 0; i < names.size(); i++) {
        if (names[i].empty()) continue;
        // Only include slots that are within the current stack range
        if (&cf.slots[i] < stack_top_) {
            vars[names[i]] = cf.slots[i];
        }
    }
    return vars;
}

// F46: the call stack and the live locals, in the tree-walker's format
// (StackFrame::toString: "  at NAME (FILE:LINE)"), for the debug module.
std::vector<std::string> VM::debugStack() const {
    std::vector<std::string> out;
    for (int i = 0; i < frame_count_; ++i) {
        const CallFrame& cf = frames_[i];
        if (!cf.function) continue;
        const auto& code = cf.function->chunk.code;
        int off = cf.ip ? static_cast<int>(cf.ip - code.data()) - 1 : 0;
        if (off < 0) off = 0;
        const int line = cf.function->chunk.getLine(off);
        const std::string name = cf.function->name.empty() ? "<script>" : cf.function->name;
        const std::string& file = cf.source_file.empty() ? current_file_ : cf.source_file;
        out.push_back("  at " + name + " (" + file + ":" + std::to_string(line) + ")");
    }
    return out;
}

std::vector<stdlib::DebugLocal> VM::debugScope() const {
    std::vector<stdlib::DebugLocal> out;
    if (frame_count_ <= 0) return out;
    const CallFrame& cf = frames_[frame_count_ - 1];
    if (!cf.function || !cf.ip) return out;
    const int off = static_cast<int>(cf.ip - cf.function->chunk.code.data()) - 1;
    const size_t base = static_cast<size_t>(cf.slots - stack_.get());
    // A later range shadows an earlier one of the same name.
    std::map<std::string, stdlib::DebugLocal> live;
    for (const auto& r : cf.function->local_ranges) {
        // The compiler's own locals, some named so that no program can (" __x__").
        if (r.name.empty() || r.name[0] == ' ' || r.name.compare(0, 2, "__") == 0) continue;
        if (off < r.start || (r.end >= 0 && off >= r.end)) continue;
        if (&cf.slots[r.slot] >= stack_top_) continue;
        const interpreter::NaabVal& v = cf.slots[r.slot];
        // The taint a load of this local would carry (OP_GET_LOCAL).
        const bool t = taint_stack_[base + static_cast<size_t>(r.slot)] || containerTainted(v);
        live[r.name] = {r.name, v, t};
    }
    for (auto& [n, l] : live) out.push_back(std::move(l));
    return out;
}

// ============================================================================
// Disassembler
// ============================================================================

void disassembleChunk(const Chunk& chunk, const std::string& name) {
    printf("== %s ==\n", name.c_str());
    int offset = 0;
    while (offset < static_cast<int>(chunk.code.size())) {
        offset = disassembleInstruction(chunk, offset);
    }
}

int disassembleInstruction(const Chunk& chunk, int offset) {
    printf("%04d ", offset);

    int line = chunk.getLine(offset);
    if (offset > 0 && line == chunk.getLine(offset - 1)) {
        printf("   | ");
    } else {
        printf("%4d ", line);
    }

    uint32_t instruction = chunk.code[static_cast<size_t>(offset)];
    OpCode op = decodeOp(instruction);
    uint32_t arg = decodeArg(instruction);

    const char* name_str = opcodeName(op);

    // Determine if this opcode uses a wide arg
    switch (op) {
        case OpCode::OP_CONST:
        case OpCode::OP_GET_LOCAL:
        case OpCode::OP_SET_LOCAL:
        case OpCode::OP_GET_UPVALUE:
        case OpCode::OP_SET_UPVALUE:
        case OpCode::OP_GET_GLOBAL:
        case OpCode::OP_SET_GLOBAL:
        case OpCode::OP_DEFINE_GLOBAL:
        case OpCode::OP_GET_QUALIFIED:
        case OpCode::OP_JUMP:
        case OpCode::OP_JUMP_BACK:
        case OpCode::OP_JUMP_IF_FALSE:
        case OpCode::OP_JUMP_IF_TRUE:
        case OpCode::OP_JUMP_IF_NULL:
        case OpCode::OP_CLOSURE:
        case OpCode::OP_CLOSE_UPVALUE:
        case OpCode::OP_LIST:
        case OpCode::OP_DICT:
        case OpCode::OP_GET_MEMBER:
        case OpCode::OP_SET_MEMBER:
        case OpCode::OP_STRUCT_NEW:
        case OpCode::OP_STRUCT_INIT_FIELD:
        case OpCode::OP_IMPORT:
        case OpCode::OP_IMPORT_NAME:
        case OpCode::OP_IMPORT_WILDCARD:
        case OpCode::OP_EXPORT_NAME:
        case OpCode::OP_TRY_BEGIN:
        case OpCode::OP_CATCH_BEGIN:
        case OpCode::OP_POLYGLOT:
        case OpCode::OP_ARG_PASSED:
        case OpCode::OP_COND_TAINT:
        case OpCode::OP_CHECK_TYPE:
        case OpCode::OP_FINALLY_BEGIN:
        case OpCode::OP_TRUNCATE:
        case OpCode::OP_CHECK_RETURN:
            printf("%-24s %d", name_str, arg);
            // For constant references, show the value
            if (op == OpCode::OP_CONST && arg < chunk.constants.size()) {
                printf(" '");
                printf("%s", chunk.constants[arg].toString().c_str());
                printf("'");
            }
            if ((op == OpCode::OP_GET_GLOBAL || op == OpCode::OP_SET_GLOBAL ||
                 op == OpCode::OP_DEFINE_GLOBAL) && arg < chunk.constants.size()) {
                printf(" '%s'", chunk.constants[arg].toString().c_str());
            }
            break;

        case OpCode::OP_CALL: {
            uint8_t argc = decodeA(instruction);
            printf("%-24s %d args", name_str, argc);
            break;
        }

        case OpCode::OP_CALL_METHOD: {
            uint16_t name_idx = static_cast<uint16_t>((arg >> 8) & 0xFFFF);
            uint8_t argc = static_cast<uint8_t>(arg & 0xFF);
            printf("%-24s %d '%s' %d args", name_str, name_idx,
                   name_idx < chunk.constants.size() ? chunk.constants[name_idx].toString().c_str() : "?",
                   argc);
            break;
        }

        case OpCode::OP_POPN: {
            printf("%-24s %d", name_str, decodeA(instruction));
            break;
        }

        default:
            printf("%-24s", name_str);
            break;
    }

    printf("\n");
    return offset + 1;
}

} // namespace vm
} // namespace naab
