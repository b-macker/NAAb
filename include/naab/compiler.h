#pragma once
// NAAb Bytecode Compiler — AST to bytecode compilation
// Walks the AST via the visitor pattern, emitting bytecode into Chunks.

#include "ast.h"
#include "vm.h"
#include "naab/declaration_source.h"

#include <string>
#include <vector>

namespace naab {

// Forward declarations
namespace governance { class GovernanceEngine; }

namespace vm {

class Compiler : public ast::ASTVisitor {
public:
    Compiler();
    ~Compiler();

    // Compile a full program -> top-level CompiledFunction
    CompiledFunction* compile(ast::Program& program, const std::string& source_file = "");

    // Compile a module -> CompiledFunction (for imports)
    CompiledFunction* compileModule(ast::Program& program, const std::string& source_file = "");

    // Governance-aware compilation
    void setGovernance(governance::GovernanceEngine* gov) { governance_ = gov; }

    // The text the program was parsed from. The governance checks read it
    // instead of re-reading source_file from disk (A45); without it they read
    // the file, as they always did.
    void setSourceText(const std::string& text);

    const std::string& getLastError() const { return last_error_; }

    // --contract-search (Bundle 11): compile() runs main{}'s governance checks
    // as for a run but emits none of its body, so executing the result only
    // defines the program's functions.
    void setOmitMainBody(bool v) { omit_main_body_ = v; }

    // Transfer ownership of all compiled functions (for keeping them alive after compiler dies)
    std::vector<std::unique_ptr<CompiledFunction>> takeCompiledFunctions() {
        return std::move(compiled_functions_);
    }

    // Names explicitly marked with `export` keyword during compilation.
    // If non-empty, importModule() should only expose these names.
    const std::unordered_set<std::string>& getExportedNames() const { return exported_names_; }
    // Every import this compiler emitted, as written, in order (naab-lang build
    // packs what they lead to). Taken where OP_IMPORT is emitted, so a new way
    // to import cannot be missed.
    const std::vector<std::string>& getImportSpecs() const { return import_specs_; }

    // Names created by `import "..." as name` or `use name` — module import bindings
    // that exported functions may reference. Must pass through the export filter.
    const std::unordered_set<std::string>& getModuleImportBindings() const { return module_import_bindings_; }

private:
    // Nested compiler state (one per function scope)
    struct CompilerState {
        CompiledFunction* function = nullptr;

        struct Local {
            std::string name;
            int depth = -1;         // Scope depth (-1 = uninitialized)
            bool is_captured = false;
            // A121(a): the name's compile-time taint (tainted_vars_) before this
            // local was declared, put back when it goes out of scope.
            bool outer_tainted = false;
            int range_index = -1;   // F46: its entry in function->local_ranges
            // A244: this local is a nested `fn` declaration's name, which
            // an assignment may not replace.
            bool is_function = false;
            // A246: declared with `const`; an assignment may not replace it.
            bool is_const = false;
        };
        std::vector<Local> locals;
        std::vector<UpvalueDesc> upvalues;
        int scope_depth = 0;
        CompilerState* enclosing = nullptr;

        // Loop break/continue tracking
        struct LoopContext {
            int start;                          // Loop start offset
            std::vector<int> break_jumps;       // Offsets to patch on break
            int scope_depth;                    // Depth at loop start
        };
        std::vector<LoopContext> loops;

        // Scope depth of each try whose BODY is currently being compiled, i.e.
        // whose exception handler is live at this point in the bytecode. break
        // and continue jump out of those bodies without running the OP_TRY_END
        // that normally closes them, so they must emit one per entry opened
        // inside the loop. Pushed at OP_TRY_BEGIN and popped before OP_TRY_END,
        // so a break inside a CATCH block sees nothing for that try — its
        // handler is already gone by then, on both the fall-through path
        // (OP_TRY_END) and the exception path (the unwinder pops it).
        std::vector<int> open_try_depths;

        // A351: a `try` statement with a finally block that is being compiled,
        // innermost last. The block is compiled once. Whatever leaves the
        // statement early -- a return, break or continue in the try or catch
        // block, an error in the catch block -- records what it was doing in
        // `action_slot` (a returned value in `value_slot`), drops the locals
        // above, and jumps to the block; the code after it goes on with it.
        struct FinallyContext {
            bool running = false;       // the finally block itself is being compiled
            int value_slot = -1;
            int action_slot = -1;
            size_t open_tries = 0;      // handlers open outside the statement
            size_t loops = 0;           // loops open outside the statement
            unsigned actions = 0;       // the PendingActions that occur, as bits
            std::vector<int> jumps;     // to the block; once running, to its end
        };
        std::vector<FinallyContext> finallies;
        // A118: values the expression being compiled holds on the stack above
        // the declared locals -- a callee and earlier arguments, a left
        // operand, earlier list elements -- while it compiles another child.
        // A local an expression declares (a match subject or binding, a catch
        // binding) sits above them, so reserveExprTempSlots() gives them
        // placeholder slots first; without that the local's slot was one of
        // them (print(match ...) wrote the match over print).
        int expr_temps = 0;
        bool dead_code = false;  // Set after unconditional return/jump; skip emitting
    };

    CompilerState* current_ = nullptr;
    governance::GovernanceEngine* governance_ = nullptr;
    std::string last_error_;
    std::string source_file_;
    std::shared_ptr<const source::ParsedSource> parsed_source_;  // setSourceText()
    std::shared_ptr<const source::ParsedSource> sourceForChecks() const;
    bool skip_main_ = false;  // True when compiling a module (skip main blocks)
    bool omit_main_body_ = false;  // --contract-search: main's checks run, its body is not emitted

    // Owned compiled functions (for memory management)
    std::vector<std::unique_ptr<CompiledFunction>> compiled_functions_;

    // String interning: dedup string constants in the constant pool
    std::unordered_map<std::string, int> string_constants_;

    // Names explicitly exported by the module (populated during visit(ExportStmt))
    std::unordered_set<std::string> exported_names_;
    std::vector<std::string> import_specs_;

    // A244: the top-level `fn` (and `export fn`) names of the file being
    // compiled, filled before anything is compiled, so an assignment to one
    // is refused wherever it appears (assignsDeclaredFunction()).
    std::unordered_set<std::string> declared_global_functions_;
    // A246: the file's top-level constants (`export const`), filled the same
    // way. The compiled function also carries them (const_globals), so the VM
    // refuses an assignment the compiler cannot see -- another module's code,
    // an importer, an async VM's copy.
    std::unordered_set<std::string> declared_global_consts_;

    // Module import bindings (populated during visit(ImportStmt) / visit(ModuleUseStmt))
    std::unordered_set<std::string> module_import_bindings_;
    // The name each `use <stdlib module>` binds, and the module it names:
    // `use debug as d` is {"d": "debug"}. Read by debug.is_tainted's
    // compile-time case (F35).
    std::unordered_map<std::string, std::string> stdlib_bindings_;

    // Pre-flight taint analysis: track statically-tainted variables at compile time
    // Mirrors tree-walker's expressionContainsTaint() for static analysis
    std::unordered_map<std::string, bool> tainted_vars_;
    std::unordered_map<std::string, bool> tainted_functions_;  // functions that return tainted data
    bool exprContainsTaint(ast::Expr* expr);
    void emitStaticTaintMark(ast::Expr* expr, int line);  // OP_GOV_TAINT_MARK when the static rule says tainted
    void recordCallName(ast::Expr* callee);  // chunk.call_names for the next (call) instruction (F-33)
    // OP_COND_TAINT (0 save, 1 add, 2 apply), only when taint tracking is on.
    void emitCondTaint(uint32_t mode, int line);
    // A118: placeholder slots for the temporaries beneath a local an
    // expression declares; release after the local is gone (compile-time only:
    // the values belong to the enclosing expression).
    int reserveExprTempSlots();
    void releaseExprTempSlots(int n);
    void markVarTainted(const std::string& name) { tainted_vars_[name] = true; }
    void clearVarTaint(const std::string& name) { tainted_vars_.erase(name); }
    // A121(a): tainted_vars_ is scoped like the locals. addLocal() starts each
    // declaration clean, remembering the outer state of its name; popLocal()
    // (every place a local goes out of scope) puts it back.
    void popLocal();

    // Scope management
    void beginScope();
    void endScope();
    int resolveLocal(CompilerState* state, const std::string& name);
    int resolveUpvalue(CompilerState* state, const std::string& name);
    int addLocal(const std::string& name);
    void markInitialized();

    // Emission helpers
    Chunk& currentChunk() { return current_->function->chunk; }
    void emitOp(OpCode op, int line);
    void emitWide(OpCode op, uint32_t arg, int line);
    void emit3(OpCode op, uint8_t a, uint8_t b, uint8_t c, int line);
    int emitJump(OpCode op, int line);
    void patchJump(int offset);
    void emitLoop(int loop_start, int line);
    int makeConstant(interpreter::NaabVal value);
    int identifierConstant(const std::string& name);

    // Variable emission (resolves local vs upvalue vs global)
    void emitGetVariable(const std::string& name, int line);
    void emitSetVariable(const std::string& name, int line);
    // A244: does an assignment to NAME, resolved as emitSetVariable resolves
    // it (local, then each enclosing state, then global), reach a declared
    // function? Marks nothing captured, unlike resolveUpvalue().
    bool assignsDeclaredFunction(const std::string& name) const;
    // A246: the same resolution, for a binding declared with `const`.
    bool assignsConstant(const std::string& name) const;

    // Compile a function body (shared by FunctionDecl, LambdaExpr, FunctionDeclStmt)
    void compileFunctionBody(const std::string& name,
                             const std::vector<ast::Parameter>& params,
                             ast::Stmt* body, bool is_async, int line,
                             const ast::Type* return_type = nullptr);

    // A310: emit OP_CHECK_TYPE for TOS against a declared type (a `let x: T`,
    // or a struct literal's field), recorded in the function being compiled.
    void emitTypeCheck(const ast::Type& type, const std::string& name,
                       const std::string& owner, bool is_field, int line);
    // A310: each struct this file declares, its fields' declared types, so a
    // literal of it checks each field as the tree-walker does. A literal of a
    // struct another module declares (`m.Point { ... }`) is not checked here.
    std::unordered_map<std::string, std::unordered_map<std::string, ast::Type>> struct_field_types_;

    // contracts.<name>.requires / ensures (Bundle 11): compile each clause
    // into its own closure-free function of the parameters (plus `result`
    // for ensures) and attach it to `fn`. Called inside compileFunctionBody()
    // after the default prologue; emits OP_CONTRACT_ENTRY when a clause
    // exists. A clause naming anything that is not a parameter, or one on a
    // generator, is a config error (exit 4).
    // One clause (contract requires/ensures, a shape stage's requires/ensures)
    // as a closure-free function of `locals`, in order, compiled at top level.
    // The caller has parsed the clause and checked the names it reads.
    CompiledFunction* compileClauseFunction(ast::Expr& expr, const std::vector<std::string>& locals,
                                            int line);
    // Bundle 23 PR 2: compile every stage clause of every configured shape
    // into the entry program's "<script>" function (shape_clauses). A clause
    // the contract parser refuses, or that reads a name that is not one of
    // the shape's fields (or len/type/typeof), refuses the program -- the
    // loader already refused it, so this is the second layer.
    void compileShapeClauses(CompiledFunction* script);
    // The function compileFunctionBody() compiled last (visit(FunctionDecl)
    // records a top-level declaration of the entry program by it).
    CompiledFunction* last_function_body_ = nullptr;
    void attachContractClauses(CompiledFunction* fn, const std::string& name,
                               const std::vector<ast::Parameter>& params, int line);

    // Create a new CompiledFunction, return raw pointer (owned by compiled_functions_)
    CompiledFunction* newFunction(const std::string& name = "");

    // Begin compiling a new function body
    void beginFunction(CompiledFunction* fn);
    CompiledFunction* endFunction();

    // ========================================================================
    // Visitor implementations (AST -> bytecode)
    // ========================================================================
    void visit(ast::Program& node) override;
    void visit(ast::UseStatement& node) override;
    void visit(ast::FunctionDecl& node) override;
    void visit(ast::MainBlock& node) override;
    void visit(ast::StructDecl& node) override;
    void visit(ast::EnumDecl& node) override;
    void visit(ast::InterfaceDecl& node) override;
    void visit(ast::FunctionDeclStmt& node) override;
    void visit(ast::StructDeclStmt& node) override;
    void visit(ast::RuntimeDeclStmt& node) override;
    void visit(ast::DestructureStmt& node) override;
    void visit(ast::CompoundStmt& node) override;
    void visit(ast::ExprStmt& node) override;
    void visit(ast::ReturnStmt& node) override;
    void visit(ast::IfStmt& node) override;
    void visit(ast::ForStmt& node) override;
    void visit(ast::WhileStmt& node) override;
    void visit(ast::BreakStmt& node) override;
    void visit(ast::ContinueStmt& node) override;
    void visit(ast::VarDeclStmt& node) override;
    void visit(ast::ImportStmt& node) override;
    void visit(ast::ExportStmt& node) override;
    void visit(ast::TryStmt& node) override;
    void visit(ast::ThrowStmt& node) override;
    void visit(ast::ModuleUseStmt& node) override;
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
    void visit(ast::IfExpr& node) override;
    void emitTryEndsForLoopExit(int loop_depth, int line);
    // A351: what was under way when a finally block was entered. Ordered: a
    // `return` in the block counts below Return, `break` and `continue` only
    // at None; an error raised in it replaces any of them.
    enum PendingAction { kPendingNone, kPendingBreak, kPendingContinue,
                         kPendingReturn, kPendingReturnNull, kPendingError };
    void emitReturn(bool has_value, int line);      // the value is on the stack
    void emitLoopExit(bool is_break, int line);
    void emitSetAction(int action_slot, PendingAction action, int line);
    void emitLeaveToFinally(size_t context, PendingAction action, int line);
    // Inside a running finally block: unless what is pending is at most `most`,
    // end the block here and let it go on.
    void emitYieldToPending(size_t context, PendingAction most, int line);

    void visit(ast::TryCatchExpr& node) override;
    void visit(ast::ThrowExpr& node) override;
    void visit(ast::LambdaExpr& node) override;
    void visit(ast::MatchExpr& node) override;
    void visit(ast::AwaitExpr& node) override;
    void visit(ast::YieldExpr& node) override;
};

} // namespace vm
} // namespace naab
