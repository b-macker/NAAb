#pragma once

// NAAb Block Assembly Language - Interpreter
// Direct AST execution with visitor pattern

#include "naab/ast.h"
#include "naab/block_loader.h"
#include "naab/naab_val.h"
#include <stdexcept>
#include "naab/stdlib.h"
#ifndef _WIN32
#include "naab/cpp_executor.h"
#endif
#include "naab/language_registry.h"
#include "naab/debugger.h"
#include "naab/module_resolver.h"  // Phase 3.1
#include "naab/module_system.h"    // Phase 4.0: Module registry
#include "naab/error_reporter.h"    // Phase 3.1: Enhanced error messages
#include "naab/suggestion_system.h" // Phase 3.1: "Did you mean?" suggestions
#include "naab/governance.h"        // Governance engine for govern.json enforcement
#include "naab/scanner.h"           // Code quality scanner for govern.json scanner section
#include "naab/declaration_source.h" // Parsed text the governance checks read (A45)
#include "naab/python_api.h"
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <variant>

// Forward declare CycleDetector
namespace naab {
namespace interpreter {
class CycleDetector;
struct DependencyGroup;  // From polyglot_dependency_analyzer.h
}
namespace vm {
struct VMClosure;
}
}

namespace naab {

namespace interpreter {

// Forward declarations
class Value;
class Environment;

// Block wrapper for loaded blocks (multi-language support)
struct BlockValue {
    runtime::BlockMetadata metadata;
    std::string code;
    std::string python_namespace;  // Python namespace name for this block (Python only)
    std::string member_path;        // For member access like "Class.method"

    // Phase 7: Executor support (either owned or borrowed)
    runtime::Executor* executor_;              // Borrowed executor (for shared executors like JS)
    std::unique_ptr<runtime::Executor> owned_executor_;  // Owned executor (for C++ blocks)

    BlockValue(const runtime::BlockMetadata& meta, const std::string& c,
               const std::string& ns = "", const std::string& mp = "")
        : metadata(meta), code(c), python_namespace(ns), member_path(mp), executor_(nullptr) {}

    // Phase 7: Constructor with borrowed executor (for JS, Python, etc.)
    BlockValue(const runtime::BlockMetadata& meta, const std::string& c,
               runtime::Executor* exec)
        : metadata(meta), code(c), python_namespace(""), member_path(""), executor_(exec) {}

    // Phase 7: Constructor with owned executor (for C++)
    BlockValue(const runtime::BlockMetadata& meta, const std::string& c,
               std::unique_ptr<runtime::Executor> exec)
        : metadata(meta), code(c), python_namespace(""), member_path(""),
          executor_(nullptr), owned_executor_(std::move(exec)) {}

    // C++ block ID for multi-block executor sharing (set after compile)
    std::string cpp_block_id;

    // Phase 7: Get active executor (owned or borrowed)
    runtime::Executor* getExecutor() const {
        return owned_executor_ ? owned_executor_.get() : executor_;
    }
};

// Function wrapper for user-defined functions
struct FunctionValue {
    std::string name;
    std::vector<std::string> params;
    std::vector<ast::Type> param_types;  // Phase 2.1: Parameter types (for ref checking)
    std::vector<ast::Expr*> defaults;  // Default values for parameters (non-owning pointers)
    std::shared_ptr<ast::CompoundStmt> body;
    std::vector<std::string> type_parameters;  // Phase 2.4.1: Generic type parameters (T, U, etc.)
    ast::Type return_type;  // Phase 2.4.2: Return type for validation
    std::string source_file;  // Phase 3.1: Source file for stack traces
    int source_line;  // Phase 3.1: Line number for stack traces
    std::shared_ptr<Environment> closure;  // ISS-022: Closure environment for lexical scoping
    bool is_async = false;  // Phase 6: async function flag
    bool is_generator = false;  // Phase 5: function contains yield

    FunctionValue(const std::string& n,
                  const std::vector<std::string>& p,
                  std::vector<ast::Type> pt,
                  std::vector<ast::Expr*> d,
                  std::shared_ptr<ast::CompoundStmt> b,
                  std::vector<std::string> tp = {},
                  ast::Type rt = ast::Type::makeAny(),
                  std::string sf = "",
                  int sl = 0,
                  std::shared_ptr<Environment> cls = nullptr,
                  bool async = false)
        : name(n), params(p), param_types(std::move(pt)), defaults(std::move(d)), body(b), type_parameters(std::move(tp)), return_type(std::move(rt)), source_file(std::move(sf)), source_line(sl), closure(cls), is_async(async) {}
};

// Python object wrapper for method chaining
#ifndef _WIN32
struct PythonObjectValue {
    PyObject* obj;       // Owned reference
    std::string repr;    // String representation for display

    // Without an object: only the text is kept (a value from python3).
    explicit PythonObjectValue(PyObject* o = nullptr) : obj(o), repr("<python-object>") {
        if (obj) {
            Py_INCREF(obj);  // Take ownership
            // Get string representation
            PyObject* str_obj = PyObject_Str(obj);
            if (str_obj) {
                const char* str_val = PyUnicode_AsUTF8(str_obj);
                if (str_val) repr = str_val;
                Py_DECREF(str_obj);
            }
        }
    }

    // NAAb drops its values on whatever thread holds the last copy, which is
    // usually not a thread holding Python's lock, so the release takes it
    // (A271: it decremented without the GIL). No release once Python is gone.
    void releaseObject() noexcept {
        if (!obj) return;
        if (Py_IsInitialized()) {
            PyGILState_STATE g = PyGILState_Ensure();
            Py_DECREF(obj);
            PyGILState_Release(g);
        }
        obj = nullptr;
    }

    ~PythonObjectValue() { releaseObject(); }

    // Delete copy constructor/assignment to prevent double-free
    PythonObjectValue(const PythonObjectValue&) = delete;
    PythonObjectValue& operator=(const PythonObjectValue&) = delete;

    // Allow move
    PythonObjectValue(PythonObjectValue&& other) noexcept
        : obj(other.obj), repr(std::move(other.repr)) {
        other.obj = nullptr;
    }

    PythonObjectValue& operator=(PythonObjectValue&& other) noexcept {
        if (this != &other) {
            releaseObject();
            obj = other.obj;
            repr = std::move(other.repr);
            other.obj = nullptr;
        }
        return *this;
    }
};
#else
// Stub when Python is not available — keeps ValueData variant indices stable
struct PythonObjectValue {
    std::string repr{"<python-unavailable>"};
    PythonObjectValue() = default;
};
#endif // !_WIN32

// ============================================================================
// Error Handling - Phase 4.1
// ============================================================================

// Error types for classification
enum class ErrorType {
    GENERIC,          // Generic error
    TYPE_ERROR,       // Type mismatch error
    RUNTIME_ERROR,    // Runtime execution error
    REFERENCE_ERROR,  // Variable not found
    SYNTAX_ERROR,     // Syntax/parse error
    IMPORT_ERROR,     // Module import error
    BLOCK_ERROR,      // Block execution error
    ASSERTION_ERROR   // Assertion failure
};

// Stack frame for call stack tracking
struct StackFrame {
    std::string function_name;  // Function or block name
    std::string file_path;      // Source file (empty for REPL)
    int line_number;            // Line number in source
    int column_number;          // Column number in source

    StackFrame(std::string fn, std::string fp, int line, int col = 0)
        : function_name(std::move(fn)), file_path(std::move(fp)),
          line_number(line), column_number(col) {}

    std::string toString() const;
};

// Enhanced error with stack trace - Phase 4.1
class NaabError : public std::runtime_error {
public:
    // Constructor with all fields
    NaabError(std::string message, ErrorType type = ErrorType::GENERIC,
              std::vector<StackFrame> stack = {})
        : std::runtime_error(message), message_(std::move(message)),
          error_type_(type), stack_trace_(std::move(stack)) {}

    // Constructor from thrown value (implementation in .cpp to avoid forward declaration issues)
    explicit NaabError(NaabVal value);

    // Getters
    const std::string& getMessage() const { return message_; }
    ErrorType getType() const { return error_type_; }
    const std::vector<StackFrame>& getStackTrace() const { return stack_trace_; }
    NaabVal getValue() const { return value_; }
    bool isTainted() const { return tainted_; }

    // Setters
    void setTainted(bool t) { tainted_ = t; }

    // Add frame to stack trace
    void pushFrame(const StackFrame& frame) {
        stack_trace_.push_back(frame);
    }

    // Format full error message with stack trace
    std::string formatError() const;

    // Get error type as string
    static std::string errorTypeToString(ErrorType type);

private:
    std::string message_;
    ErrorType error_type_;
    std::vector<StackFrame> stack_trace_;
    NaabVal value_;  // For throw <value> support
    bool tainted_ = false;  // V-TAINT-THROW: propagate taint across throw/catch
};

// Forward declarations for struct and enum types
struct StructDef;
struct StructValue;
struct EnumDef;

// Struct type definition
struct StructDef {
    std::string name;
    std::vector<ast::StructField> fields;
    std::unordered_map<std::string, size_t> field_index;
    std::vector<std::string> type_parameters;  // Phase 2.4.1: Generic type parameters (T, U, etc.)

    StructDef() = default;
    StructDef(std::string n, std::vector<ast::StructField> f,
              std::vector<std::string> tp = {})
        : name(std::move(n)), fields(std::move(f)), type_parameters(std::move(tp)) {
        for (size_t i = 0; i < fields.size(); ++i) {
            field_index[fields[i].name] = i;
        }
    }
};

// Struct instance value
struct StructValue {
    std::string type_name;
    std::shared_ptr<StructDef> definition;
    std::vector<NaabVal> field_values;

    StructValue() = default;
    StructValue(std::string name, std::shared_ptr<StructDef> def)
        : type_name(std::move(name)), definition(def) {
        if (def) {
            field_values.resize(def->fields.size());
        }
    }

    // Optimized: inline for zero call overhead
    inline NaabVal getField(const std::string& name) const {
        if (!definition) [[unlikely]] {
            throw std::runtime_error("Struct has no definition");
        }
        auto it = definition->field_index.find(name);
        if (it == definition->field_index.end()) [[unlikely]] {
            throw std::runtime_error("Field '" + name +
                                   "' not found in struct '" + type_name + "'");
        }
        return field_values[it->second];
    }
    // Optimized: inline for zero call overhead
    inline void setField(const std::string& name, NaabVal value) {
        if (!definition) [[unlikely]] {
            throw std::runtime_error("Struct has no definition");
        }
        auto it = definition->field_index.find(name);
        if (it == definition->field_index.end()) [[unlikely]] {
            throw std::runtime_error("Field '" + name +
                                   "' not found in struct '" + type_name + "'");
        }
        field_values[it->second] = value;
    }

    // Fast path: direct indexed access (bypasses hash lookup)
    inline NaabVal getFieldByIndex(size_t index) const {
        if (index >= field_values.size()) [[unlikely]] {
            throw std::runtime_error("Field index out of bounds");
        }
        return field_values[index];
    }

    inline void setFieldByIndex(size_t index, NaabVal value) {
        if (index >= field_values.size()) [[unlikely]] {
            throw std::runtime_error("Field index out of bounds");
        }
        field_values[index] = value;
    }

    // Get field index by name (for caching)
    inline size_t getFieldIndex(const std::string& name) const {
        if (!definition) [[unlikely]] {
            throw std::runtime_error("Struct has no definition");
        }
        auto it = definition->field_index.find(name);
        if (it == definition->field_index.end()) [[unlikely]] {
            throw std::runtime_error("Field '" + name +
                                   "' not found in struct '" + type_name + "'");
        }
        return it->second;
    }
};

// Enum type definition (Phase 4.1: Module System)
struct EnumDef {
    std::string name;
    std::vector<std::pair<std::string, int>> variants;  // variant_name -> value
    std::unordered_map<std::string, int> variant_values;

    EnumDef() = default;
    EnumDef(std::string n, std::vector<std::pair<std::string, int>> v)
        : name(std::move(n)), variants(std::move(v)) {
        for (const auto& [variant_name, value] : variants) {
            variant_values[variant_name] = value;
        }
    }
};

// Future value for async function results
struct FutureValue {
    std::shared_future<NaabVal> future;
    std::string description;  // for error messages (e.g., "async fn fetch_data")
    std::string func_name;    // BUG-K: for return contract check at await
    std::shared_ptr<std::atomic<bool>> return_tainted;  // BUG-AwaitExpr: shared ownership with async lambda

    FutureValue() : return_tainted(std::make_shared<std::atomic<bool>>(false)) {}
};

// Generator value for yield-based iteration (eager collection)
struct GeneratorValue {
    std::shared_ptr<FunctionValue> func;  // The generator function
    std::vector<NaabVal> args;  // Arguments passed at creation
    std::vector<NaabVal> collected_values;  // Yielded values
    bool yielded_tainted = false;  // a yielded value was tainted (Bundle 12)
};

// Runtime value types
using ValueData = std::variant<
    std::monostate,  // void/null (index 0)
    int,             // index 1
    double,          // index 2
    bool,            // index 3
    std::string,     // index 4
    std::vector<NaabVal>,  // list (index 5)
    std::unordered_map<std::string, NaabVal>,  // dict (index 6)
    std::shared_ptr<BlockValue>,  // block (index 7)
    std::shared_ptr<FunctionValue>,  // function (index 8)
    std::shared_ptr<PythonObjectValue>,  // python object (index 9)
    std::shared_ptr<StructValue>,  // struct (index 10)
    std::shared_ptr<FutureValue>,  // future (index 11) - Phase 6: async/await
    std::shared_ptr<GeneratorValue>,  // generator (index 12) - Phase 5: generators
    std::shared_ptr<vm::VMClosure>   // VM closure (index 13) - Bytecode VM
>;

class Value {
public:
    ValueData data;

    Value() : data(std::monostate{}) {}
    explicit Value(int v) : data(v) {}
    explicit Value(double v) : data(v) {}
    explicit Value(bool v) : data(v) {}
    explicit Value(std::string v) : data(std::move(v)) {}
    explicit Value(std::vector<NaabVal> v) : data(std::move(v)) {}
    explicit Value(std::unordered_map<std::string, NaabVal> v) : data(std::move(v)) {}
    explicit Value(std::shared_ptr<BlockValue> v) : data(std::move(v)) {}
    explicit Value(std::shared_ptr<FunctionValue> v) : data(std::move(v)) {}
    explicit Value(std::shared_ptr<PythonObjectValue> v) : data(std::move(v)) {}
    explicit Value(std::shared_ptr<StructValue> v) : data(std::move(v)) {}
    explicit Value(std::shared_ptr<FutureValue> v) : data(std::move(v)) {}
    explicit Value(std::shared_ptr<GeneratorValue> v) : data(std::move(v)) {}
    explicit Value(std::shared_ptr<vm::VMClosure> v) : data(std::move(v)) {}

    std::string toString() const;
    bool toBool() const;
    int toInt() const;
    double toFloat() const;

    // Phase 3.2: Cycle detection support - traverse all referenced values
    void traverse(std::function<void(const NaabVal&)> visitor) const;
};

// Variable environment (scoping)
class Environment {
public:
    Environment() : parent_(nullptr) {}
    explicit Environment(std::shared_ptr<Environment> parent) : parent_(parent) {}

    void define(const std::string& name, NaabVal value);
    // A244: a binding made by a function declaration (or a named import of
    // one under its own name); an assignment to it is refused.
    void defineFunction(const std::string& name, NaabVal value);
    bool isDeclaredFunctionBinding(const std::string& name) const;
    // A246: a binding made by `const` (or a same-name named import of one);
    // an assignment to it is refused.
    void defineConst(const std::string& name, NaabVal value);
    bool isConstBinding(const std::string& name) const;
    NaabVal get(const std::string& name);
    void set(const std::string& name, NaabVal value);
    bool has(const std::string& name) const;
    std::vector<std::string> getAllNames() const;
    std::vector<std::string> getOwnNames() const;

    // Phase 3.2: GC support - access to values for cycle detection
    const std::unordered_map<std::string, NaabVal>& getValues() const { return values_; }
    std::shared_ptr<Environment> getParent() const { return parent_; }

    // V-CONC-005: Shallow copy of this env's values into a new independent env.
    // Used by async to avoid sharing mutable state across threads.
    std::shared_ptr<Environment> shallowCopy() const {
        auto copy = std::make_shared<Environment>();
        copy->values_ = values_;  // copy the map
        copy->function_bindings_ = function_bindings_;  // A244
        copy->const_bindings_ = const_bindings_;        // A246
        copy->exported_structs_ = exported_structs_;  // async needs struct types
        copy->exported_enums_ = exported_enums_;       // async needs enum types
        // Don't copy parent_ — async gets a flat snapshot of globals
        return copy;
    }

    // Exported structs from this module (Week 7)
    std::unordered_map<std::string, std::shared_ptr<StructDef>> exported_structs_;

    // Exported enums from this module (Phase 4.1: Module System)
    std::unordered_map<std::string, std::shared_ptr<EnumDef>> exported_enums_;

private:
    std::unordered_map<std::string, NaabVal> values_;
    std::unordered_set<std::string> function_bindings_;  // A244
    std::unordered_set<std::string> const_bindings_;     // A246
    std::shared_ptr<Environment> parent_;
};

// Interpreter
class Interpreter : public ast::ASTVisitor {
public:
    Interpreter();
    ~Interpreter();  // Phase 3.2: Declared here, defined in .cpp (for unique_ptr<CycleDetector>)

    // Execute a program
    void execute(ast::Program& program);

    // Phase 3.1: Set source code for enhanced error messages
    void setSourceCode(const std::string& source, const std::string& filename = "");

    // Visitor implementations
    void visit(ast::Program& node) override;
    void visit(ast::UseStatement& node) override;
    void visit(ast::ModuleUseStmt& node) override;  // Phase 4.0
    void visit(ast::ImportStmt& node) override;  // Phase 3.1
    void visit(ast::ExportStmt& node) override;  // Phase 3.1
    void visit(ast::FunctionDecl& node) override;
    void visit(ast::StructDecl& node) override;
    void visit(ast::EnumDecl& node) override;  // Phase 2.4.3
    void visit(ast::InterfaceDecl& node) override;  // Phase 6
    void visit(ast::FunctionDeclStmt& node) override;  // Nested function declaration
    void visit(ast::StructDeclStmt& node) override;    // Nested struct declaration
    void visit(ast::RuntimeDeclStmt& node) override;   // Phase 12: Persistent runtime
    void visit(ast::DestructureStmt& node) override;   // Destructuring assignment
    void visit(ast::MainBlock& node) override;
    void visit(ast::CompoundStmt& node) override;
    void visit(ast::ExprStmt& node) override;
    void visit(ast::ReturnStmt& node) override;
    void visit(ast::IfStmt& node) override;
    void visit(ast::IfExpr& node) override;
    void visit(ast::TryCatchExpr& node) override;
    void visit(ast::ThrowExpr& node) override;
    void visit(ast::MatchExpr& node) override;
    void visit(ast::AwaitExpr& node) override;
    void visit(ast::YieldExpr& node) override;
    void visit(ast::LambdaExpr& node) override;
    void visit(ast::ForStmt& node) override;
    void visit(ast::WhileStmt& node) override;
    void visit(ast::BreakStmt& node) override;
    void visit(ast::ContinueStmt& node) override;
    void visit(ast::VarDeclStmt& node) override;
    void visit(ast::TryStmt& node) override;      // Phase 4.1
    void runTryCatch(ast::TryStmt& node);         // its try and catch blocks (A351)
    void visit(ast::ThrowStmt& node) override;    // Phase 4.1
    void visit(ast::BinaryExpr& node) override;
    void visit(ast::UnaryExpr& node) override;
    void visit(ast::CallExpr& node) override;
    void visit(ast::MemberExpr& node) override;
    void visit(ast::IdentifierExpr& node) override;
    void visit(ast::LiteralExpr& node) override;
    void visit(ast::DictExpr& node) override;
    void visit(ast::ListExpr& node) override;
    void visit(ast::RangeExpr& node) override;
    void visit(ast::StructLiteralExpr& node) override;
    void visit(ast::InlineCodeExpr& node) override;

    // Get last evaluated value
    NaabVal getResult() const { return result_; }

    // Phase 6: Async execution support
    void setGlobalEnv(std::shared_ptr<Environment> env) { global_env_ = env; }
    void setCurrentEnv(std::shared_ptr<Environment> env) { current_env_ = env; }
    std::shared_ptr<Environment> getGlobalEnv() const { return global_env_; }
    NaabVal executeBodyInEnv(ast::CompoundStmt& body, std::shared_ptr<Environment> env);

    // Call a function value with arguments (for higher-order functions)
    NaabVal callFunction(NaabVal fn, const std::vector<NaabVal>& args);

    // Phase 11.1: Flush captured output from polyglot executors
    void flushExecutorOutput(runtime::Executor* executor);
    // The output cap and restrictions.polyglot_output's format over result_,
    // the value a block-library call just returned (A18, A52). Throws on a
    // refusal.
    void checkForeignResult(const std::string& language);

    // Phase 12: Polyglot header-aware injection
    // .sort() / .sorted() on a list: one comparator rule for both (A59(b)).
    void sortListValues(std::vector<NaabVal>& v, const std::vector<NaabVal>& args);
    std::string injectDeclarationsAfterHeaders(const std::string& declarations,
                                                const std::string& code,
                                                const std::string& language);

    // Debugger support
    void setDebugger(std::shared_ptr<debugger::Debugger> debugger);
    std::shared_ptr<debugger::Debugger> getDebugger() const { return debugger_; }
    bool isDebugging() const { return debugger_ && debugger_->isActive(); }

    // Verbose mode support
    void setVerboseMode(bool v) { verbose_mode_ = v; }
    void setReplMode(bool v) { repl_mode_ = v; }
    bool isVerboseMode() const { return verbose_mode_; }

    // Profile mode support
    void setProfileMode(bool p) { profile_mode_ = p; }
    bool isProfileMode() const { return profile_mode_; }
    void profileStart(const std::string& name);
    void profileEnd(const std::string& name);
    void printProfile() const;

    // Explain mode support
    void setExplainMode(bool e) { explain_mode_ = e; }
    bool isExplainMode() const { return explain_mode_; }
    void explain(const std::string& message) const;

    // Phase 3.2: Garbage collection support
    void runGarbageCollection(std::shared_ptr<Environment> env = nullptr);
    void setGCEnabled(bool enabled) { gc_enabled_ = enabled; }
    bool isGCEnabled() const { return gc_enabled_; }
    void setGCThreshold(size_t threshold) { gc_threshold_ = threshold; }
    size_t getAllocationCount() const { return allocation_count_; }
    size_t getGCCollectionCount() const;   // cycle values cleared
    size_t getGCCollectionsRun() const;
    size_t getGCCollectionsDeferred() const;  // another engine was executing (A92)
    void registerValue(NaabVal value);  // Track value for complete GC

    // Command-line arguments support (ISS-028)
    void setScriptArgs(const std::vector<std::string>& args) { script_args_ = args; }
    const std::vector<std::string>& getScriptArgs() const { return script_args_; }

    // Debug module support: scope inspection
    std::string getCurrentFilename() const { return current_file_; }
    std::unordered_map<std::string, NaabVal> getCurrentScopeVariables() const;
    std::vector<std::string> getCallStackInfo() const;

    // Governance engine support
    governance::GovernanceEngine* getGovernance() const { return governance_.get(); }
    void setGovernanceOverride(bool enabled) {
        if (governance_) governance_->setOverrideEnabled(enabled);
    }
    void setGovernanceVerbose(bool v) { governance_verbose_ = v; }
    void setRequireGovernance(bool v) { require_governance_ = v; }
    void disableGovernance() {
        governance_.reset();
        governance::GovernanceEngine::setCurrent(nullptr);
    }
    // Governance v4: Taint tracking getter (BUG-AwaitExpr fix)
    bool wasLastReturnTainted() const {
        return governance_ ? governance_->lastReturnWasTainted() : false;
    }

    // Get the result of the last expression executed by execute()
    // Used by Context::eval() in the embedding API (Phase 8.1).
    NaabVal getLastResult() const { return result_; }

    // Governance Plugin API (#23): Load a .naab plugin file, exports go to global_env_
    void loadPluginFile(const std::string& path);

private:
    std::shared_ptr<Environment> global_env_;
    std::shared_ptr<Environment> current_env_;
    NaabVal result_;
    bool returning_;
    bool breaking_;
    bool continuing_;
    bool require_governance_ = false;  // If true, abort when govern.json is not found

    // Phase 5: Active generator context (set when running inside a generator)
    GeneratorValue* active_generator_ = nullptr;

    int module_loading_depth_ = 0;  // >0 = loading module, skip main blocks
    int plugin_loading_depth_ = 0;  // >0 = loading a governance plugin (exempt from code checks)

    // Block loading
    std::unique_ptr<runtime::BlockLoader> block_loader_;
    std::unordered_map<std::string, runtime::BlockMetadata> loaded_blocks_;

    // Phase 4.4: Block pair tracking for usage analytics
    std::string last_executed_block_id_;

#ifndef _WIN32
    // C++ block execution
    std::unique_ptr<runtime::CppExecutor> cpp_executor_;
#endif

    // Standard library
    std::unique_ptr<stdlib::StdLib> stdlib_;
    std::unordered_map<std::string, std::shared_ptr<stdlib::Module>> imported_modules_;

    // Debugger
    std::shared_ptr<debugger::Debugger> debugger_;

    // Phase 3.1: Module system (ES6-style imports)
    std::unique_ptr<modules::ModuleResolver> module_resolver_;
    std::unordered_map<std::string, std::shared_ptr<Environment>> loaded_modules_;  // Module path -> exports
    std::unordered_set<std::string> modules_executing_;  // naab-29 D-03: Cycle detection for circular imports
    std::unordered_map<std::string, NaabVal> module_exports_;  // Exported symbols from current module
    // A224: per module (path as loaded), its exported names whose values were
    // tainted when it finished running. Read before BUG-O restores the
    // caller's taint set, so the importer can mark exactly the binding it
    // makes, never a module-internal name.
    std::unordered_map<std::string, std::unordered_set<std::string>> module_tainted_exports_;
    void markImportBindingTainted(const std::string& module_key, const std::string& binding,
                                  const std::string& export_name = "");
    // A216: the functions a module declares and does not export, when it
    // exports anything (with no export, everything is public, as on the VM).
    const std::unordered_set<std::string>& privateModuleFunctions(ast::Program* program);
    std::unordered_map<const ast::Program*, std::unordered_set<std::string>> private_module_functions_;
    // The program an `import` loaded, by path (the resolver keeps it alive).
    std::unordered_map<std::string, ast::Program*> import_module_programs_;
    std::unordered_set<std::string> loaded_plugin_files_;  // Governance plugin files already loaded

    // Phase 4.0: Module system (Rust-style use statements)
    std::unique_ptr<modules::ModuleRegistry> module_registry_;

    // Phase 4.1: Call stack for error reporting
    std::vector<StackFrame> call_stack_;
    std::string current_file_;  // Current source file being executed

    // Week 1, Task 1.3: Track call depth to prevent stack overflow
    size_t call_depth_ = 0;

    // Phase 2.4.2: Track current function for return type validation
    std::shared_ptr<FunctionValue> current_function_;

    // Phase 2.4.4: Track current type substitutions for generic functions
    std::map<std::string, ast::Type> current_type_substitutions_;

    // Verbose mode
    bool verbose_mode_ = false;
    bool repl_mode_ = false;

    // Governance verbose mode (show full check-by-check summary)
    bool governance_verbose_ = false;

    // Profile mode
    bool profile_mode_ = false;
    std::chrono::time_point<std::chrono::high_resolution_clock> profile_start_;
    std::unordered_map<std::string, long long> profile_timings_;  // microseconds

    // Explain mode
    bool explain_mode_ = false;

    // Phase 3.2: Garbage collection
    std::unique_ptr<CycleDetector> cycle_detector_;
    bool gc_enabled_ = true;  // GC enabled by default
    const ast::Expr* statement_expr_ = nullptr;  // the expression whose value no one uses
    bool gc_suspended_ = false;  // Temporarily suspend GC (e.g., during polyglot execution)
    size_t gc_threshold_ = 5000;  // Run GC every N allocations
    size_t allocation_count_ = 0;
    // tracked_values_ removed in Phase J — handle table is iterated directly by GC

    // BUG-10 fix: Track caller environments during nested function calls
    // When callFunction() switches current_env_ to func_env, the caller's env
    // is saved as a C++ stack local (saved_env). The GC can't see these envs,
    // so it may incorrectly mark values in caller envs as unreachable cycles
    // and clear their dict/list entries. This stack makes them visible to GC.
    std::vector<std::shared_ptr<Environment>> env_stack_;

    // Phase 3.1: Enhanced error reporting
    error::ErrorReporter error_reporter_;
    std::string source_code_;  // Source code for error context

    // The text each file was PARSED from, keyed as current_file_ names it, so
    // the governance checks read the program that runs rather than whatever
    // is on disk under that name (A45). Recorded by setSourceCode() and at
    // every module load; a file with no entry is read from disk as before.
    std::unordered_map<std::string, std::shared_ptr<const source::ParsedSource>> parsed_sources_;
    void rememberParsedSource(const std::string& file, const std::string& text);
    std::shared_ptr<const source::ParsedSource> parsedSourceFor(const std::string& file) const;

    // Command-line arguments (ISS-028)
    std::vector<std::string> script_args_;

    // Loop depth tracking for break/continue validation
    int loop_depth_;

    // Governance engine (loaded from govern.json)
    std::unique_ptr<governance::GovernanceEngine> governance_;
    // Did any NAAb callback a stdlib call ran return tainted data? The return
    // flag is last-write-wins across callbacks (Bundle 12; the VM keeps the
    // same accumulator).
    bool callback_returned_tainted_ = false;

    // Scanner engine (loaded from govern.json "scanner" section)
    std::unique_ptr<scanner::ScannerEngine> scanner_;

    // Phase 6: Interface registry — simplified method signatures (copyable)
    struct InterfaceMethodSig {
        std::string name;
        std::vector<std::pair<std::string, ast::Type>> params;  // name, type (no default_value)
        ast::Type return_type = ast::Type::makeAny();
    };
    struct InterfaceInfo {
        std::vector<InterfaceMethodSig> methods;
    };
    std::unordered_map<std::string, InterfaceInfo> interface_registry_;

    // Phase 12: Persistent sub-runtime contexts
    // Maps runtime name -> {language, executor, code_buffer (for subprocess langs)}
    struct PersistentRuntime {
        std::string language;
        std::shared_ptr<runtime::Executor> executor;
        std::string code_buffer;  // Accumulated code for subprocess-based languages
    };
    std::unordered_map<std::string, PersistentRuntime> named_runtimes_;

    // File context tracking for relative imports
    std::vector<std::filesystem::path> file_context_stack_;

    // Nested types for parallel execution
    struct VariableSnapshot {
        std::unordered_map<std::string, NaabVal> variables;

        void capture(
            Environment* env,
            const std::vector<std::string>& var_names,
            Interpreter* interp
        );
    };

    // Helpers
    NaabVal eval(ast::Expr& expr);
    void executeStmt(ast::Stmt& stmt);
    void defineBuiltins();
    std::shared_ptr<Environment> loadAndExecuteModule(const std::string& module_path);  // Phase 3.1
    NaabVal copyValue(NaabVal value);  // Phase 2.1: Deep copy for value parameters
    std::string serializeValueForLanguage(NaabVal value, const std::string& language, int depth = 0, std::unordered_set<const void*>* visited = nullptr);  // Phase 2.2: Serialize value for target language

    // File context management for relative imports
    void pushFileContext(const std::filesystem::path& file_path);
    void popFileContext();
    std::filesystem::path getCurrentFileDirectory() const;

    // Parallel polyglot execution
    void executePolyglotGroupParallel(const DependencyGroup& group);

    // Governance v4: Taint propagation through expression trees
    bool expressionContainsTaint(ast::Expr* expr);
    // REFACTOR-1: Unified taint decision helpers (replace 10 copy-pasted blocks)
    bool checkRhsTainted(ast::Expr* rhs_expr);
    bool checkRhsSanitized(ast::Expr* rhs_expr);
    // FIX-D: Deduplicated polyglot bound-variable taint sink check
    void checkPolyglotBoundVarTaint(const std::string& language,
        const std::vector<std::string>& bound_vars, int line);
    // Governance v4: Helper to check if CompoundStmt can produce tainted return (BUG-MatchExpr fix)
    // Governance v4: Check expression-level taint at sink (handles both identifiers and complex expressions)
    std::string checkExpressionTaintedSink(ast::Expr* expr, const std::string& sink_type,
                                            const std::string& file, int line);

    // Variable access helper
    NaabVal getVariable(const std::string& name) const;

    // Path resolution helper
    std::filesystem::path resolveRelativePath(const std::string& path) const;

    // Phase 4.1: Stack trace helpers
    void pushStackFrame(const std::string& function_name, int line = 0);
    void popStackFrame();
    NaabError createError(const std::string& message, ErrorType type = ErrorType::RUNTIME_ERROR);

    // Phase 3.2: GC helpers
    void trackAllocation();
    // getTrackedValues() removed in Phase J — handle table is iterated directly

    // Phase 2.4.1: Generics/Monomorphization helpers
    ast::Type inferValueType(NaabVal value);
    std::map<std::string, ast::Type> inferTypeBindings(
        const std::vector<std::string>& type_params,
        const std::vector<ast::StructField>& fields,
        const std::vector<std::pair<std::string, std::unique_ptr<ast::Expr>>>& field_inits
    );
    ast::Type substituteType(const ast::Type& type, const std::map<std::string, ast::Type>& bindings);
    std::shared_ptr<StructDef> monomorphizeStruct(
        const std::shared_ptr<StructDef>& generic_def,
        const std::map<std::string, ast::Type>& type_bindings
    );

    // Phase 2.4.2: Union type validation helpers
    bool valueMatchesType(NaabVal value, const ast::Type& type);
    bool valueMatchesUnion(NaabVal value, const std::vector<ast::Type>& union_types);
    std::string getValueTypeName(NaabVal value);
    std::string formatTypeName(const ast::Type& type);

    // Phase 2.4.5: Null safety helpers
    bool isNull(NaabVal value);

    // Phase 2.4.4: Type inference helpers
    ast::Type inferTypeFromValue(NaabVal value);

    // Phase 2.4.4 Phase 2: Function return type inference
    ast::Type inferReturnType(ast::Stmt* body);
    void collectReturnTypes(ast::Stmt* stmt, std::vector<ast::Type>& return_types);

    // Phase 2.4.4 Phase 3: Generic argument inference
    std::vector<ast::Type> inferGenericArgs(
        const std::shared_ptr<FunctionValue>& func,
        const std::vector<NaabVal>& args
    );
    void collectTypeConstraints(
        const ast::Type& param_type,
        const ast::Type& arg_type,
        std::map<std::string, ast::Type>& constraints
    );
    ast::Type substituteTypeParams(
        const ast::Type& type,
        const std::map<std::string, ast::Type>& substitutions
    );
};

} // namespace interpreter
} // namespace naab

