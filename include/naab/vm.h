#pragma once
// NAAb Bytecode VM — Stack-based virtual machine with NaN-boxed values
// Replaces tree-walking interpreter for faster execution.
// The tree-walker remains available via --tree-walk flag.

#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <optional>

#include "naab_val.h"
#include "debug_local.h"
#include "ast.h"
#include "shape_vm_hooks.h"

namespace naab {

// Forward declarations
namespace governance { class GovernanceEngine; }
namespace debugger { class Debugger; }
namespace stdlib { class StdLib; }
namespace modules { class ModuleResolver; }
namespace runtime { class Executor; }
namespace interpreter { class CycleDetector; }  // V-RT-008: GC

namespace vm {

// Internal exception for routing runtime errors through try/catch handlers
struct VMException : public std::runtime_error {
    VMException(const std::string& msg) : std::runtime_error(msg) {}
};

// A NAAb `throw` that no handler of the current run() invocation can catch
// (A41). A callback -- a sort comparator, an agent tool, array.map_fn -- runs
// in a nested run() with its native caller on the C++ stack between it and
// the caller's frames, so it may not jump to a handler those frames pushed.
// It leaves run() as this exception instead, carrying the thrown value and
// its taint, and the run() that owns the handler delivers the value itself.
struct VMThrownValue : public VMException {
    interpreter::NaabVal value;
    bool tainted = false;
    VMThrownValue(const std::string& msg, interpreter::NaabVal v, bool t)
        : VMException(msg), value(std::move(v)), tainted(t) {}
};

// ============================================================================
// Opcodes — 8-bit, ~90 instructions
// ============================================================================
enum class OpCode : uint8_t {
    // Stack & value operations
    OP_CONST,           // [idx:24] Push constant pool[idx]
    OP_NULL,            // Push null
    OP_TRUE,            // Push true
    OP_FALSE,           // Push false
    OP_POP,             // Pop and discard TOS
    OP_POPN,            // [n:8] Pop n values
    OP_DUP,             // Duplicate TOS
    OP_SWAP,            // Swap top two

    // Arithmetic & comparison
    OP_ADD,             // a + b (int/double/string/list)
    OP_SUB,             // a - b
    OP_MUL,             // a * b
    OP_DIV,             // a / b
    OP_MOD,             // a % b
    OP_NEG,             // -a
    OP_NOT,             // !a
    OP_EQ,              // a == b
    OP_NE,              // a != b
    OP_LT,              // a < b
    OP_LE,              // a <= b
    OP_GT,              // a > b
    OP_GE,              // a >= b
    OP_IN,              // item in container

    // Variable access
    OP_GET_LOCAL,       // [slot:24] Push locals[slot]
    OP_SET_LOCAL,       // [slot:24] Peek -> locals[slot]
    OP_GET_UPVALUE,     // [idx:24] Push upvalues[idx]
    OP_SET_UPVALUE,     // [idx:24] Peek -> upvalues[idx]
    OP_GET_GLOBAL,      // [name_idx:24] Push global by name
    OP_SET_GLOBAL,      // [name_idx:24] Peek -> set global
    OP_DEFINE_GLOBAL,   // [name_idx:24] Pop -> define global
    OP_GET_QUALIFIED,   // [name_idx:24] Qualified name lookup

    // Control flow
    OP_JUMP,            // [offset:24] Unconditional forward jump
    OP_JUMP_BACK,       // [offset:24] Unconditional backward jump
    OP_JUMP_IF_FALSE,   // [offset:24] Pop; jump if falsy
    OP_JUMP_IF_TRUE,    // [offset:24] Pop; jump if truthy
    OP_JUMP_IF_NULL,    // [offset:24] Pop; jump if null

    // Function calls
    OP_CALL,            // [argc:8] Call function with argc args
    OP_CALL_METHOD,     // [name_idx:16, argc:8] Call method on TOS obj
    OP_RETURN,          // Return TOS from function
    OP_RETURN_NULL,     // Return null (implicit return)
    OP_CLOSURE,         // [fn_idx:24] Create closure
    OP_CLOSE_UPVALUE,   // [slot:24] Close upvalue at stack slot

    // Object operations
    OP_LIST,            // [count:24] Pop count values -> list
    OP_DICT,            // [count:24] Pop count k/v pairs -> dict
    OP_GET_INDEX,       // Pop index, obj -> obj[index]
    OP_SET_INDEX,       // Pop value, index, obj -> obj[index] = value
    OP_GET_MEMBER,      // [name_idx:24] Pop obj -> obj.member
    OP_SET_MEMBER,      // [name_idx:24] Pop value, obj -> obj.member = value
    OP_RANGE,           // [inclusive:8] Pop end, start -> range list
    OP_STRUCT_NEW,      // [type_idx:24] Create struct from def
    OP_STRUCT_INIT_FIELD, // [name_idx:24] Pop value -> init TOS struct field
    OP_COPY_VALUE,      // Deep copy TOS (value semantics)

    // Iteration
    OP_GET_ITER,        // Pop iterable -> push iterator state
    OP_ITER_NEXT,       // [vars:8, jump:16] Advance or jump if done

    // Destructuring
    OP_DESTRUCTURE_LIST, // [count:8, rest_idx:8] Pop list -> push values
    OP_DESTRUCTURE_DICT, // [count:8] Pop dict -> push values

    // Module & import
    OP_IMPORT,          // [path_idx:24] Load module, push exports
    OP_IMPORT_NAME,     // [name_idx:24] Pop module -> extract export
    OP_IMPORT_WILDCARD, // [alias_idx:24] Pop module -> define all exports
    OP_EXPORT_NAME,     // [name_idx:24] Mark local as exported

    // Exception handling
    OP_TRY_BEGIN,       // [catch_offset:24] Push exception handler
    OP_TRY_END,         // Pop exception handler
    OP_THROW,           // Throw TOS as exception
    OP_CATCH_BEGIN,     // [var_slot:24] Store exception in local
    OP_FINALLY_BEGIN,   // [offset:24] A351: push the handler that guards a catch block which has a
                        // finally block: an error is kept in pending_errors_ and execution goes to
                        // the offset, with nothing pushed
    OP_FINALLY_END,     // A351: raise the error OP_FINALLY_BEGIN's handler kept

    // Polyglot
    OP_POLYGLOT,        // [info_idx:24] Execute polyglot block

    // Governance
    OP_GOV_CHECK_FUNC,       // [name_idx:24] Check function governance
    OP_GOV_TAINT_MARK,       // [slot:24] Mark local as tainted
    OP_GOV_TAINT_CLEAR,      // [slot:24] Clear taint
    OP_GOV_TAINT_CHECK_ASSIGN, // [info:24] Check RHS taint
    OP_GOV_CHECK_POLYGLOT_VARS, // [info:24] Check bound vars taint
    OP_GOV_CHECK_CONTRACT_IN,   // [name_idx:24] Input contract
    OP_GOV_CHECK_CONTRACT_OUT,  // [name_idx:24] Output contract
    OP_GOV_INCREMENT_BLOCK,     // Increment polyglot block count

    // Async & generators
    OP_YIELD,           // Yield TOS; save VM state
    OP_AWAIT,           // Await future TOS
    OP_MAKE_GENERATOR,  // [fn_idx:24] Wrap as generator
    OP_MAKE_ASYNC,      // [fn_idx:24] Mark for async exec

    // Persistent runtime
    OP_RUNTIME_START,   // [name_idx:24, lang_idx:24] Create persistent runtime
    OP_RUNTIME_EXEC,    // [runtime_idx:24] Execute on persistent runtime

    // Parameters
    OP_ARG_PASSED,      // [param:24] Push true if the call passed parameter `param`

    // Contracts (Bundle 11)
    OP_CONTRACT_ENTRY,  // after the default prologue: check requires, keep the entry arguments for ensures

    // Taint (Bundle 12): a condition taints the value of the if or match it
    // decides. [mode:24] 0 = save TOS's taint, 1 = add TOS's taint to the saved
    // one (a match pattern or guard), 2 = add the saved taint to TOS and drop it.
    OP_COND_TAINT,

    // debug.is_tainted("x") naming a local or upvalue (F35): pop the value,
    // push whether it is tainted. The VM keeps a local's taint on its value
    // (taint_stack_), not under its name, so the name lookup the runtime call
    // makes answered false for every tainted local.
    OP_TAINT_OF,
    // A66 (decision 17): `for x in a..b` iterates without building the list.
    // OP_RANGE built every element first, so a loop counted against
    // limits.array_size and the VM refused `for i in 0..5000` under a limit of
    // 1000 that the tree-walker's lazy range never met. A range VALUE (`let
    // xs = 0..n`, range()) still builds its list and stays capped.
    OP_RANGE_ITER,      // [inclusive:24] pop end, start (ints): push [end, start]
    OP_RANGE_NEXT,      // [inclusive:1, jump:23] counter past end ? jump : push counter, counter + 1
    // A310: TOS against a declared type -- `let x: T` or a struct literal's
    // field -- with the rule the tree-walker applies (naab/declared_type.h).
    // Leaves TOS. [site:24] indexes the running function's type_sites.
    OP_CHECK_TYPE,
    // A351: leave the slots from [slot:24] up: close the variables closures
    // captured there and drop the values. What `break`, `continue` and the way
    // into a finally block do with the locals they leave behind.
    OP_TRUNCATE,
    // A351: a `return` that leaves through a finally block: the declared return
    // type, while the try's own catch can still take the error, as on the
    // tree-walker. [mode:24] 0 = TOS, 1 = a bare `return` (null).
    OP_CHECK_RETURN,
};

// ============================================================================
// Instruction encoding helpers
// ============================================================================

// Encode: [opcode:8][arg:24]
inline uint32_t encodeWide(OpCode op, uint32_t arg) {
    return (static_cast<uint32_t>(op) << 24) | (arg & 0x00FFFFFF);
}

// Encode: [opcode:8][a:8][b:8][c:8]
inline uint32_t encode3(OpCode op, uint8_t a, uint8_t b, uint8_t c) {
    return (static_cast<uint32_t>(op) << 24) |
           (static_cast<uint32_t>(a) << 16) |
           (static_cast<uint32_t>(b) << 8) |
           static_cast<uint32_t>(c);
}

// Decode
inline OpCode decodeOp(uint32_t instr) {
    return static_cast<OpCode>((instr >> 24) & 0xFF);
}

inline uint32_t decodeArg(uint32_t instr) {
    return instr & 0x00FFFFFF;
}

inline uint8_t decodeA(uint32_t instr) {
    return static_cast<uint8_t>((instr >> 16) & 0xFF);
}

inline uint8_t decodeB(uint32_t instr) {
    return static_cast<uint8_t>((instr >> 8) & 0xFF);
}

inline uint8_t decodeC(uint32_t instr) {
    return static_cast<uint8_t>(instr & 0xFF);
}

// ============================================================================
// Chunk — compiled bytecode for one function/scope
// ============================================================================

struct LineInfo {
    int offset;     // Bytecode offset
    int line;       // Source line number
};

struct Chunk {
    std::vector<uint32_t> code;
    std::vector<interpreter::NaabVal> constants;
    std::vector<LineInfo> lines;
    std::string source_file;
    // The name each call instruction was written by (calleeName(): `post`,
    // `net.post`), keyed by its code offset. A taint sink can name a NAAb
    // function, and a call is judged by the name it is written under (F-33):
    // the bytecode carries only the callee value.
    std::unordered_map<int, std::string> call_names;

    // Add a constant, return its index
    int addConstant(interpreter::NaabVal value);

    // Emit an instruction
    void emit(uint32_t instruction, int line);

    // Emit a jump with placeholder, return offset to patch
    int emitJump(OpCode op, int line);

    // Backpatch jump target
    void patchJump(int offset);

    // Get source line for bytecode offset
    int getLine(int offset) const;

    // Current code size
    int codeSize() const { return static_cast<int>(code.size()); }
};

// ============================================================================
// Upvalue descriptor (for closures)
// ============================================================================

struct UpvalueDesc {
    uint8_t index;      // Stack slot or parent upvalue index
    bool is_local;      // true = from enclosing stack, false = from enclosing upvalue
};

// ============================================================================
// CompiledFunction — bytecode + metadata for one function
// ============================================================================

struct CompiledFunction;

// One contracts.<fn>.requires / ensures clause (naab/contract_expr.h): its text
// and the closure-free function it compiles to -- fn(params...) for requires,
// fn(params..., result) for ensures -- which returns true when it holds.
struct ContractClause {
    std::string text;
    CompiledFunction* check = nullptr;
};

struct CompiledFunction {
    std::string name;
    int arity = 0;                  // Required params (min args)
    int max_arity = 0;              // With defaults (max args)
    int local_count = 0;            // Local variable slots needed
    Chunk chunk;
    std::vector<UpvalueDesc> upvalues;
    // A310: the declared types the VM checks, with the rule the tree-walker
    // applies (naab/declared_type.h). Set by Compiler::compileFunctionBody()
    // (declared_types); a chunk compiled any other way (the script, a module,
    // a contract clause) declares nothing. The compiler never filled these
    // before, so on the VM a declared type checked nothing.
    std::vector<ast::Type> param_types;
    std::vector<std::string> param_names;
    ast::Type return_type{ast::TypeKind::Any};
    bool declared_types = false;
    struct TypeSite {
        ast::Type type{ast::TypeKind::Any};
        std::string name;    // the variable, or the field
        std::string owner;   // the struct, for a field
        bool is_field = false;
    };
    std::vector<TypeSite> type_sites;   // OP_CHECK_TYPE's operand
    bool is_generator = false;
    bool is_async = false;
    // Top-level function only: did the source have a main {} block? The VM's
    // requirements.main_block check used to infer this from the chunk being
    // at most one instruction, which an empty main never is, so the check
    // never fired on the default engine.
    bool has_main_block = false;
    // A246: names this chunk defines as constants at top level
    // (`export const`); OP_DEFINE_GLOBAL marks their slots (GlobalSlot).
    std::unordered_set<std::string> const_globals;
    std::string source_file;
    int source_line = 0;

    // Which file's top-level names this function's code means (A381): the
    // number VM::importModule() gave the module it was compiled from, 0 for
    // the main program. A number and not a table, because an async fn's VM
    // holds its own copy of every table.
    uint32_t module_id = 0;

    // Default parameter expressions (compiled as sub-chunks)
    std::vector<std::optional<Chunk>> default_chunks;

    // Debug info: slot index → variable name (for debugger variable inspection)
    std::vector<std::string> local_names;
    // F46: each local's slot, name and the instructions where it is live
    // [start, end). local_names keeps only the names left at the function's
    // end (a block's locals are popped before it), so debug.env() read none
    // of main's variables.
    struct LocalRange { int slot; std::string name; int start; int end; };
    std::vector<LocalRange> local_ranges;

    // contracts.<name>.requires / ensures, compiled when this function was
    // (Bundle 11). Non-empty only when govern.json gives the function a
    // clause; the body then starts with OP_CONTRACT_ENTRY.
    std::vector<ContractClause> contract_requires;
    std::vector<ContractClause> contract_ensures;

    // Bundle 23 PR 2, on the entry program's "<script>" function only:
    // every shape stage clause, keyed by naab::shape::clauseKey(shape, text)
    // and compiled over the shape's field names, sorted; and every top-level
    // function the entry program DECLARES, by name -- what a shape's fn:
    // actor binds to (never the globals table, which a program can rebind).
    std::unordered_map<std::string, CompiledFunction*> shape_clauses;
    std::unordered_map<std::string, CompiledFunction*> entry_functions;
};

// ============================================================================
// CallFrame — one frame on the call stack
// ============================================================================

// ============================================================================
// GlobalSlot — a top-level name's value
// ============================================================================

// Each file has a table of its own (A381): there was one table for the whole
// program, so two modules that each declared `count` shared one variable, and a
// program's `check()` ran whichever imported file's `check` came last. Files
// that mean the same variable share the SLOT -- a module and whoever imports it
// -- so a change the module makes to its variable is seen by both.
struct GlobalSlot {
    interpreter::NaabVal value;
    bool is_const = false;  // A246: `export const`; an assignment is refused
    bool tainted = false;   // by slot, not by name: names repeat across files
};
using GlobalTable = std::unordered_map<std::string, std::shared_ptr<GlobalSlot>>;

struct CallFrame {
    CompiledFunction* function = nullptr;
    GlobalTable* names = nullptr;        // The top-level names of the function's own file
    uint32_t* ip = nullptr;             // Instruction pointer
    interpreter::NaabVal* slots = nullptr;  // Base into value stack
    VMClosure* closure = nullptr;        // Closure with upvalues (if any)
    int handler_count = 0;               // Exception handlers in this frame
    int argc = 0;                        // Arguments the call passed (the rest are defaults)
    // A call's result is tainted when an argument was (Bundle 12: the rule the
    // static walks apply, include/naab/taint_rule.h), unless the function is a
    // configured sanitizer. Set when the frame is pushed, read at its return.
    bool args_tainted = false;
    std::string source_file;
    // The arguments on entry (after defaults, lists and dicts copied), kept
    // by OP_CONTRACT_ENTRY for an ensures clause; null otherwise.
    std::shared_ptr<std::vector<interpreter::NaabVal>> contract_args;
};

// ============================================================================
// ObjUpvalue — heap-stored captured variable
// ============================================================================

struct ObjUpvalue {
    interpreter::NaabVal* location = nullptr;  // Points into stack while open
    interpreter::NaabVal closed;               // Value after closing
    std::shared_ptr<ObjUpvalue> next;          // Linked list (shared for safe cleanup)
    bool is_open = true;
    bool tainted = false;                      // Governance taint tracking
    std::string lineage_func;                  // Taint lineage: source function (closed upvalues)
    std::string lineage_arg;                   // Taint lineage: source argument (closed upvalues)
};

// ============================================================================
// ExceptionHandler — for try/catch/finally
// ============================================================================

struct ExceptionHandler {
    int frame_index = 0;
    uint32_t* catch_ip = nullptr;
    interpreter::NaabVal* stack_base = nullptr;
    size_t cond_taint_depth = 0;  // the condition-taint stack when the handler was pushed
    bool guards_catch = false;    // A351: pushed by OP_FINALLY_BEGIN
    size_t pending_depth = 0;     // A351: pending_errors_ when the handler was pushed
};

// A351: an error that left a catch block whose finally block is running. The
// exception itself, so what reaches the next handler, or ends the program, is
// what would have without the finally block (process.exit() is one).
struct PendingError {
    std::exception_ptr error;
    std::string trace;            // for an error run() adds its trace to on delivery
    interpreter::NaabVal value;   // a thrown value, kept here so the collector sees it
};

// ============================================================================
// PolyglotBlockInfo — stored in constant pool
// ============================================================================

struct PolyglotBlockInfo {
    std::string language;
    std::string code;
    std::string return_type;
    std::vector<int> bound_var_slots;
    std::vector<std::string> bound_var_names;
};

// ============================================================================
// VMClosure — compiled function + captured upvalues
// ============================================================================

struct VMClosure {
    CompiledFunction* function = nullptr;
    std::vector<std::shared_ptr<ObjUpvalue>> upvalues;
    // The copies of the function tree an async call runs (VM::callValue
    // deep-copies it for the call's thread): a closure made there points
    // into them, and one returned or thrown out of the async fn outlives the
    // call, so it keeps them alive. Inherited by every closure made while it
    // runs (OP_CLOSURE). Null for the main program's functions, which the VM
    // owns. Constants never hold it, so it forms no cycle.
    std::shared_ptr<void> function_owner;

    VMClosure() = default;
    VMClosure(CompiledFunction* fn, std::vector<std::shared_ptr<ObjUpvalue>> ups)
        : function(fn), upvalues(std::move(ups)) {}
};

// ============================================================================
// VM — the bytecode virtual machine
// ============================================================================

class VM {
public:
    VM();
    ~VM();

    // Main entry point: execute a compiled function
    interpreter::NaabVal execute(CompiledFunction* main_fn);

    // Configuration (mirrors Interpreter)
    // Start Python on this thread, unless the rules refuse it: for a program or
    // module whose text uses it (Compiler::usesPython()).
    void startPython();
    void setGovernance(governance::GovernanceEngine* gov) { governance_ = gov; }
    void setStdlib(stdlib::StdLib* stdlib) { stdlib_ = stdlib; }
    void setDebugger(debugger::Debugger* dbg) { debugger_ = dbg; }
    void setVerboseMode(bool v) { verbose_ = v; }
    void setProfileMode(bool p) { profile_ = p; }
    void setExplainMode(bool e) { explain_ = e; }
    void setSourceCode(const std::string& src) { source_code_ = src; }
    void setScriptArgs(const std::vector<std::string>& args) { script_args_ = args; }
    void setCurrentFile(const std::string& f) { current_file_ = f; }
    // Before the program runs: a name main.cpp fills in (a block library's).
    void setGlobal(const std::string& name, interpreter::NaabVal val) {
        bindGlobal(*globals_, name, std::move(val));
    }
    void setModuleResolver(modules::ModuleResolver* mr) { module_resolver_ = mr; }
    void setGovernanceVerbose(bool v) { governance_verbose_ = v; }
    governance::GovernanceEngine* getGovernance() const { return governance_; }
    void setGCThreshold(size_t t) { gc_threshold_ = t; }  // V-RT-008
    size_t getAllocationCount() const { return allocation_count_; }
    // --gc-stats: collections this VM ran, deferred (another engine was
    // executing, A92) and the cycle values they cleared.
    size_t gcCollectionsRun() const;
    size_t gcCollectionsDeferred() const;
    size_t gcValuesCollected() const;

    // The program's own top-level names, for governance contract function lookup
    std::unordered_map<std::string, interpreter::NaabVal> getGlobals() const;

    // Call a NAAb function from C++ (used by stdlib callbacks and governance contracts)
    // taint_all_args: when true, mark all arguments as tainted (for tool execution with LLM-generated args)
    // arg_taint: each argument's taint, for a caller that knows it (an async
    // fn's worker); an argument past its end is untainted.
    interpreter::NaabVal callNaabFunction(interpreter::NaabVal fn,
                                          const std::vector<interpreter::NaabVal>& args,
                                          bool taint_all_args = false,
                                          const std::vector<bool>* arg_taint = nullptr);

    // A registered tool, on the VM the agent call came from (A93,
    // naab/thread_vm.h): the VM running on this thread, else the one an
    // agent.batch dispatcher lent this worker, entered under the loan's lock.
    // Throws when this thread has neither, or the loan was revoked.
    static interpreter::NaabVal callToolOnThreadVM(interpreter::NaabVal fn,
                                                   const std::vector<interpreter::NaabVal>& args,
                                                   bool taint_all_args);

    // Debugger: get current scope variables (slot → name mapping)
    std::map<std::string, interpreter::NaabVal> getCurrentScopeVariables() const;
    // F46: the debug module's view of this VM (debug.env/stack/snapshot/trace).
    std::vector<std::string> debugStack() const;
    std::vector<stdlib::DebugLocal> debugScope() const;

    // --contract-search (Bundle 11, `naab-gov contracts`): after the program's
    // definitions run (main is not compiled in this mode), call each case's
    // function with its arguments and write one JSON line describing every
    // outcome to `out_fd`. A clause that fails during a case stops that case
    // and is reported instead of enforced; everything else is governed as in
    // a run.
    struct ContractSearchCase {
        std::string function;
        std::vector<std::string> args_json;
    };
    void setContractSearch(std::vector<ContractSearchCase> cases, int out_fd) {
        contract_search_cases_ = std::move(cases);
        contract_search_fd_ = out_fd;
        contract_search_ = true;
    }

private:
    // A171: the location of a check made while this VM runs with no explicit
    // location in force -- the current frame's instruction (VM::run() installs
    // it as the thread's governance::ScopedCheckLocationProvider).
    static bool currentCheckLocation(const void* self, std::string& file, int& line,
                                     std::string& function);
    // Bundle 11: requires / ensures. Evaluates `fn`'s clauses of one kind over
    // `args` (and `result` for ensures); a clause that is false, not a bool,
    // or cannot be evaluated is a violation, enforced at the contract's level.
    // `frame_index` is the checked function's frame (the search tells its own
    // call's requires apart from a nested one).
    // Run one compiled clause (a contract's, a shape stage's) on `args` under
    // the clause purity guard (contract_eval_depth_), the return-taint flag
    // saved and put back. `eval_error` is set when it did not evaluate; a
    // GovernanceHardError is rethrown.
    void evaluateClause(CompiledFunction* check, const std::vector<interpreter::NaabVal>& args,
                        interpreter::NaabVal& value, std::string& eval_error);
    void evalContractClauses(CompiledFunction* fn, bool ensures,
                             const std::vector<interpreter::NaabVal>& args,
                             const interpreter::NaabVal* result, int line,
                             const std::string& file, int frame_index);
    // Refuses, while a clause is being evaluated, what a clause may not do
    // at run time: a call that is not len/type/typeof, a member access on a
    // value that is not a dict (naab/contract_expr.h).
    void refuseInContractClause(const char* what);
    // Bundle 23 PR 2: what agent.run_shape asks this VM (naab/shape_vm_hooks.h).
    // entry_function_ is the entry program's "<script>" function, set by
    // execute() for that function only -- null in an async fn's VM and a
    // module's VM, whose functions are copies or another file's.
    CompiledFunction* entry_function_ = nullptr;
    shape::ClauseVerdict evalShapeClause(const std::string& shape_name, const std::string& text,
                                         const std::map<std::string, std::string>& scope);
    shape::FnActorResult callShapeFunction(const std::string& name, const std::string& arg_json,
                                           bool arg_tainted);
    int contract_eval_depth_ = 0;
    // A function with a contract that returns through OP_RETURN or
    // OP_RETURN_NULL: the output contract and the ensures clauses.
    // explicit_value: OP_RETURN (the output contract runs for every named
    // function, as it always did); OP_RETURN_NULL runs it only for a
    // function that has a contract, so a null return leaves no location
    // behind for functions without one.
    void checkReturnContracts(CallFrame* frame, const interpreter::NaabVal& result, int line,
                              bool explicit_value);
    void runContractSearchCases();
    bool contract_search_ = false;
    int contract_search_fd_ = -1;
    int contract_search_frame_ = -1;  // the searched call's frame while a case runs
    std::vector<ContractSearchCase> contract_search_cases_;

    // Value stack (heap-allocated to avoid 560KB on C++ stack)
    static constexpr size_t STACK_MAX = 65536;
    std::unique_ptr<interpreter::NaabVal[]> stack_;
    interpreter::NaabVal* stack_top_;

    // Shadow taint stack (mirrors value stack 1:1 for governance taint tracking)
    std::unique_ptr<bool[]> taint_stack_;
    // Did any NAAb callback a stdlib call ran (array.map_fn's function) return
    // tainted data? Set by callNaabFunction(), saved and cleared around each
    // stdlib call. The return flag alone is last-write-wins: map_fn over [1, 2]
    // whose callback returned the tainted value for 1 and a constant for 2 read
    // clean (Bundle 12).
    bool callback_returned_tainted_ = false;
    // Is the stdlib or built-in call now running given tainted data (an
    // argument, or the receiver of a method)? Set around the call by
    // CallbackArgTaintScope; the array module's evaluator and
    // callBuiltinMethod's sort/sorted/find/for_each callbacks hand it to
    // callNaabFunction(), which then taints the callback's parameters, as the
    // static rule judges them (taint_flow.cpp: a callback's parameters get the
    // call's other data). Before, the elements of a tainted list reached the
    // callback clean: `array.map_fn([t], fn(v) { sink(v) })` was not flagged
    // (A120(a)). Coarse by design: every parameter, every element.
    bool callback_args_tainted_ = false;
    // Points the stdlib's array module at this VM for its callbacks
    // (map_fn, filter_fn, reduce_fn, find, sort/sorted with a comparator).
    // execute(), importModule() and an async fn's worker each call it; the
    // worker never ran execute(), so inside an async fn the module had no
    // evaluator at all (A124).
    void wireArrayEvaluator();
    // The taint of each if-condition and match subject/pattern/guard being
    // decided (OP_COND_TAINT). A branch is one expression, so only an exception
    // leaves it early: each handler records the depth and delivery restores it,
    // as callNaabFunction() does for a throw out of a nested run().
    std::vector<uint8_t> cond_taint_;
    // Did a value a generator yielded carry taint? Saved and cleared around each
    // generator's collection (OP_GET_ITER).
    bool generator_yield_tainted_ = false;
    bool* taint_top_;

    // VM taint lineage: maps absolute stack offset → origin info.
    // Only populated when taint_tracking.lineage is enabled. Zero cost otherwise.
    struct VmTaintOrigin {
        std::string source_func;   // e.g., "env.get"
        std::string source_arg;    // e.g., "HOME"
        std::string file;
        int line = 0;
    };
    std::unordered_map<size_t, VmTaintOrigin> taint_lineage_map_;

    // Call frames (heap-allocated)
    static constexpr size_t FRAMES_MAX = 1024;
    std::unique_ptr<CallFrame[]> frames_;
    int frame_count_ = 0;

    // Main closure wrapper (keeps it alive)
    std::shared_ptr<VMClosure> main_closure_;

    // Open upvalues (shared_ptr for automatic cleanup when closures are destroyed)
    std::shared_ptr<ObjUpvalue> open_upvalues_;

    // Exception handlers
    std::vector<ExceptionHandler> exception_handlers_;
    // A351: errors that left a catch block whose finally block is running,
    // innermost last. A finally block may hold a try of its own.
    std::vector<PendingError> pending_errors_;
    // The trace of the error OP_FINALLY_END is raising again: where it was
    // raised first, not the end of the finally block.
    std::string carried_trace_;

    // The top-level names of the file this VM runs: the program's, or, in the
    // VM importModule() makes, the module's.
    std::shared_ptr<GlobalTable> globals_ = std::make_shared<GlobalTable>();
    // The names of every module this VM has loaded, by CompiledFunction::module_id.
    std::unordered_map<uint32_t, std::shared_ptr<GlobalTable>> module_names_;
    // The names this file bound itself (an import's or a use's, its own
    // declarations): what another import brings along never replaces them.
    std::unordered_set<std::string> own_names_;

    GlobalTable* namesOf(const CompiledFunction* fn) const;
    // The slot `name` means in this frame: its own file's, else the program's
    // (a block library's name, a name `use m` made visible); null when neither
    // has one.
    GlobalSlot* findGlobal(const CallFrame* frame, const std::string& name) const;
    // Gives `name` a new slot: whoever shared the old one keeps it.
    static GlobalSlot& bindGlobal(GlobalTable& table, const std::string& name,
                                  interpreter::NaabVal value);

    // A module this VM has loaded, by the path it was asked for.
    struct LoadedModule {
        std::shared_ptr<GlobalTable> names;  // every top-level name it has
        // The exported names' values when it finished loading: `mod.func()`.
        std::unordered_map<std::string, interpreter::NaabVal> public_api;
        // A224: the exported names whose values were tainted then.
        std::shared_ptr<std::unordered_set<std::string>> tainted_exports;
    };
    std::unordered_map<std::string, std::shared_ptr<const LoadedModule>> modules_;
    // Makes the module's names visible to this file, and pushes its dict.
    void bindModule(const std::shared_ptr<const LoadedModule>& module);
    // What OP_IMPORT_NAME took last, for the OP_DEFINE_GLOBAL that names it:
    // under its own name, the two files share the slot.
    std::shared_ptr<const LoadedModule> last_import_;
    std::string imported_name_;
    // A224: per module dict this VM pushed (by identity, holding the dict
    // alive), its tainted exports, for a named import.
    std::unordered_map<const void*, std::pair<interpreter::NaabVal,
        std::shared_ptr<std::unordered_set<std::string>>>> module_dict_tainted_keys_;
    // A216: a module's unexported functions, by global name, with the file
    // that owns them. An import makes every name of the module visible to the
    // importer (8669f246); a bare-name read of one of these from code that is
    // not the owning module's is refused, as `m.hidden` already was. Every
    // module's function of a name is kept, by its compiled function (no value
    // handle, so an async fn's copy reads it from its own thread): with one
    // record per name, a cached re-import put an earlier module's helper back
    // in the slot while the record named a later one, and the read passed.
    struct PrivateModuleFunction { const CompiledFunction* fn; std::string owner; };
    std::unordered_map<std::string, std::vector<PrivateModuleFunction>> module_private_functions_;
    void notePrivateModuleFunction(const std::string& name, const PrivateModuleFunction& rec);
    // Refuses (runtimeError) when `name` holds a module's private function and
    // the running frame's code is not that module's.
    void refusePrivateModuleRead(const std::string& name, const interpreter::NaabVal& value,
                                 const CallFrame* frame);
    bool importedExportTainted(const interpreter::NaabVal& module_dict, const std::string& name) const;
    // naab-29 D-03: Circular import detection — shared between parent/child VMs
    std::shared_ptr<std::unordered_set<std::string>> modules_executing_ = std::make_shared<std::unordered_set<std::string>>();
    // Keep compiled functions alive so VMClosure pointers remain valid after module compilation
    std::vector<std::unique_ptr<CompiledFunction>> owned_functions_;
    int module_loading_depth_ = 0;

    // Recursive run() depth guard (callNaabFunction re-enters run())
    int run_depth_ = 0;
    static constexpr int MAX_RUN_DEPTH = 64;

    // Integration
    governance::GovernanceEngine* governance_ = nullptr;
    stdlib::StdLib* stdlib_ = nullptr;
    debugger::Debugger* debugger_ = nullptr;
    modules::ModuleResolver* module_resolver_ = nullptr;

    // State
    int stop_frame_count_ = 0;  // run() stops when frame_count_ drops to this
    std::string current_file_;
    bool verbose_ = false;
    bool profile_ = false;
    bool explain_ = false;
    bool governance_verbose_ = false;
    int last_debug_line_ = -1;  // Track line changes for debugger (avoid multi-break per line)
    std::string source_code_;
    std::vector<std::string> script_args_;

    // Persistent runtimes (Phase 12: runtime py = python.start())
    struct PersistentRuntime {
        std::string language;
        runtime::Executor* executor;
        std::string code_buffer;
    };
    std::unordered_map<std::string, PersistentRuntime> named_runtimes_;

    // Generator state (for yield collection)
    std::vector<interpreter::NaabVal>* generator_values_ = nullptr;

    // Loop iteration counters for governance (keyed by back-edge target IP)
    std::unordered_map<uint32_t*, int> loop_iter_counts_;

    // V-VM-003: container-level taint side-table. When a tainted value is stored
    // into a dict or list (OP_SET_INDEX or dict.put via CALL_METHOD), the container's
    // underlying Value* identity is inserted here. OP_GET_INDEX and dict.get check
    // this set so taint survives the container's pop/push cycle.
    // NOTE: rawBits() is NOT used because NaabVal uses a handle table on ARM64 —
    // each fromLegacy() call allocates a new handle even for the same Value object.
    // toLegacy().get() returns the stable raw Value* shared by all NaabVal copies.
    // The map stores NaabVal copies as values to prevent the underlying Value from
    // being freed (which would leave stale raw pointers as keys).
    std::unordered_map<const void*, interpreter::NaabVal> tainted_containers_;
    // A list/dict a tainted value was pushed/put into is recorded in
    // tainted_containers_ by IDENTITY, because the mutation does not go
    // through the variable's taint slot. Only .get() used to consult it, so
    // loading the container -- into a polyglot binding, a function argument,
    // a sink -- read it as clean: `held.push(agent_output)` laundered the
    // taint (measured: a pushed agent response reached javascript_exec).
    // Every load opcode now ORs this in. Free when nothing was ever tainted.
    bool containerTainted(const interpreter::NaabVal& v) const {
        if (tainted_containers_.empty() || !(v.isList() || v.isDict())) return false;
        return tainted_containers_.count(v.toLegacy().get()) > 0;
    }

    // V-RT-008: GC cycle detector + instruction-count trigger
    // gc_detector_ runs mark-and-sweep on the VM stack + globals as roots.
    // gc_instruction_count_ increments at each OP_JUMP_BACK (loop back-edge).
    // gc_threshold_ matches the tree-walker's global_gc_threshold (default 5000).
    std::unique_ptr<interpreter::CycleDetector> gc_detector_;
    size_t gc_instruction_count_ = 0;
    size_t gc_threshold_ = 5000;
    size_t allocation_count_ = 0;  // S7: track heap allocations for --gc-stats

    // Core dispatch loop
    interpreter::NaabVal run();

    // Stack operations (inline for speed)
    void push(interpreter::NaabVal val) {
        if (stack_top_ >= stack_.get() + STACK_MAX) {
            runtimeError("Stack overflow");
        }
        *stack_top_++ = std::move(val);
        *taint_top_++ = false;  // default untainted
    }

    interpreter::NaabVal pop() {
        if (stack_top_ <= stack_.get()) {
            runtimeError("Stack underflow");
        }
        --taint_top_;
        return std::move(*--stack_top_);
    }

    interpreter::NaabVal& peek(int distance = 0) {
        if (stack_top_ - stack_.get() < distance + 1) {
            runtimeError("Stack underflow");
        }
        return *(stack_top_ - 1 - distance);
    }

    // Taint stack access (mirrors peek)
    bool& peekTaint(int distance = 0) {
        if (taint_top_ - taint_stack_.get() < distance + 1) {
            runtimeError("Stack underflow");
        }
        return *(taint_top_ - 1 - distance);
    }

    // Sync taint_top_ after direct stack_top_ manipulation
    void syncTaintTop() {
        taint_top_ = taint_stack_.get() + (stack_top_ - stack_.get());
    }

    // Function calls
    bool callValue(interpreter::NaabVal callee, int argc);
    bool callFunction(VMClosure* closure, int argc);
    interpreter::NaabVal callBuiltinMethod(interpreter::NaabVal& obj, const std::string& method,
                                           int argc, interpreter::NaabVal* args);
    interpreter::NaabVal callStdlibMethod(const std::string& module, const std::string& method,
                                          int argc, interpreter::NaabVal* args);
    // A call about to enter a NAAb function: when taint_tracking.sinks names it
    // (as written at the call, chunk.call_names) and an argument is tainted, the
    // sink's check runs, as at a stdlib sink (F-33). `resolved` is the name the
    // call resolved to when it differs from the written one (a struct method
    // called on an instance, `c.send(x)`, runs `Client.send`).
    void checkNaabFunctionSink(const Chunk& chunk, int offset, int argc,
                               const std::string& resolved = "");
    // The module gates every VM route runs before calling a stdlib function.
    void stdlibCallGates(const std::string& mod, const std::string& method,
                         int argc, interpreter::NaabVal* args, int line);
    interpreter::NaabVal callBuiltinFunction(const std::string& name, int argc,
                                             interpreter::NaabVal* args);

    // callNaabFunction moved to public section

    // Upvalue management
    std::shared_ptr<ObjUpvalue> captureUpvalue(interpreter::NaabVal* local);
    void closeUpvalues(interpreter::NaabVal* last);
    // Unwinds to the innermost handler and gives it the error (`error` and
    // `trace` are kept only by one that guards a catch block, A351). Returns
    // the frame execution goes on in.
    CallFrame* deliverToHandler(const interpreter::NaabVal& value, bool tainted,
                                std::exception_ptr error, std::string trace);
    // The values the collector must treat as reachable: the stack, every
    // file's top-level names and the errors pending a finally block.
    std::vector<interpreter::NaabVal> gcRoots() const;

    // Module import
    std::shared_ptr<const LoadedModule> importModule(const std::string& module_path);

    // Helper error messages (DX parity with tree-walker)
    std::string getVariableHelper(const std::string& name) const;

    // Error
    [[noreturn]] void runtimeError(const char* format, ...);
    // "\n  at fn() [file:line]" for every live frame, innermost first.
    std::string stackTraceText() const;
    std::vector<std::string> getStackTrace() const;
};

// ============================================================================
// Disassembler — human-readable bytecode output
// ============================================================================

void disassembleChunk(const Chunk& chunk, const std::string& name);
int disassembleInstruction(const Chunk& chunk, int offset);

} // namespace vm
} // namespace naab
