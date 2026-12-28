#include "naab/compiler.h"
#include "naab/function_rebind.h"
#include "naab/taint_rule.h"
#include "naab/string_interpolation.h"
#include "naab/governance.h"
#include "naab/lexer.h"
#include "naab/parser.h"
#include "naab/contract_expr.h"
#include <algorithm>
#include <stdexcept>
#include <unordered_set>
#include <fstream>
#include <iterator>

namespace naab {
namespace vm {

// ============================================================================
// Compiler lifecycle
// ============================================================================

Compiler::Compiler() = default;
Compiler::~Compiler() = default;

CompiledFunction* Compiler::newFunction(const std::string& name) {
    auto fn = std::make_unique<CompiledFunction>();
    fn->name = name;
    fn->source_file = source_file_;
    CompiledFunction* raw = fn.get();
    compiled_functions_.push_back(std::move(fn));
    return raw;
}

void Compiler::beginFunction(CompiledFunction* fn) {
    auto* state = new CompilerState();
    state->function = fn;
    state->enclosing = current_;
    current_ = state;

    // Reserve slot 0 for the function itself (or "this" in methods)
    addLocal("");
    markInitialized();
}

CompiledFunction* Compiler::endFunction() {
    // Emit implicit return null (unless last instruction is already a RETURN)
    auto& code = currentChunk().code;
    bool already_returns = false;
    if (!code.empty()) {
        OpCode last_op = decodeOp(code.back());
        if (last_op == OpCode::OP_RETURN || last_op == OpCode::OP_RETURN_NULL) {
            already_returns = true;
        }
    }
    if (!already_returns) {
        emitOp(OpCode::OP_RETURN_NULL, 0);
    }

    CompiledFunction* fn = current_->function;
    fn->local_count = static_cast<int>(current_->locals.size());
    fn->upvalues = current_->upvalues;

    // Populate debug info: slot index → variable name
    fn->local_names.resize(current_->locals.size());
    for (size_t i = 0; i < current_->locals.size(); i++) {
        fn->local_names[i] = current_->locals[i].name;
    }

    // The function's own locals (its parameters and slot 0 at least) give
    // their names' compile-time taint back to the enclosing code (A121(a)).
    while (!current_->locals.empty()) popLocal();

    CompilerState* old = current_;
    current_ = current_->enclosing;
    delete old;

    return fn;
}

// ============================================================================
// Compilation entry points
// ============================================================================

void Compiler::setSourceText(const std::string& text) {
    parsed_source_ = text.empty() ? nullptr
                                  : std::make_shared<const source::ParsedSource>(text);
}

std::shared_ptr<const source::ParsedSource> Compiler::sourceForChecks() const {
    if (parsed_source_) return parsed_source_;
    return source_file_.empty() ? nullptr : source::readSourceFile(source_file_);
}

CompiledFunction* Compiler::compile(ast::Program& program, const std::string& source_file) {
    source_file_ = source_file;

    CompiledFunction* fn = newFunction("<script>");
    fn->source_file = source_file;
    fn->has_main_block = (program.getMainBlock() != nullptr);
    beginFunction(fn);

    // Visit the program
    program.accept(*this);

    compileShapeClauses(fn);

    return endFunction();
}

// A language name as a block tag or a string gives it.
static bool namesPython(std::string_view s) { return s == "python" || s == "py"; }

CompiledFunction* Compiler::compileModule(ast::Program& program, const std::string& source_file) {
    source_file_ = source_file;
    skip_main_ = true;  // Skip main blocks when compiling modules

    // An imported module gets the whole-source checks the entry file gets in
    // main.cpp. Its function bodies get checkNaabFunctionBody() in
    // imported_module mode below. Before, a module got neither (A31).
    if (governance_ && governance_->isActive() && !source_file.empty()) {
        if (auto src = sourceForChecks()) {
            std::string err = governance_->checkNaabSourceText(src->text, source_file);
            if (!err.empty()) {
                throw std::runtime_error(err);
            }
        }
    }

    CompiledFunction* fn = newFunction("<module>");
    fn->source_file = source_file;
    beginFunction(fn);

    program.accept(*this);

    skip_main_ = false;
    return endFunction();
}

// ============================================================================
// Scope management
// ============================================================================

void Compiler::beginScope() {
    current_->scope_depth++;
}

namespace {
// A118: counts the values a visitor holds on the stack while it compiles
// another child (CompilerState::expr_temps), and gives them back when the
// visitor is done with them, however it leaves.
class TempHold {
public:
    explicit TempHold(int& counter, int n = 0) : counter_(counter) { add(n); }
    void add(int k = 1) { counter_ += k; held_ += k; }
    ~TempHold() { counter_ -= held_; }
    TempHold(const TempHold&) = delete;
    TempHold& operator=(const TempHold&) = delete;
private:
    int& counter_;
    int held_ = 0;
};
const char* const kTempSlotName = " __expr_temp__";  // no identifier can name it
}  // namespace

int Compiler::reserveExprTempSlots() {
    const int n = current_->expr_temps;
    for (int i = 0; i < n; i++) {
        addLocal(kTempSlotName);
        markInitialized();
    }
    current_->expr_temps = 0;
    return n;
}

void Compiler::releaseExprTempSlots(int n) {
    for (int i = 0; i < n; i++) {
        if (current_->locals.empty() || current_->locals.back().name != kTempSlotName)
            throw std::runtime_error("Compiler error: expression temporaries out of step");
        popLocal();
    }
    current_->expr_temps = n;
}

void Compiler::endScope() {
    current_->scope_depth--;

    // Pop locals that went out of scope
    while (!current_->locals.empty() &&
           current_->locals.back().depth > current_->scope_depth) {
        if (current_->locals.back().is_captured) {
            emitWide(OpCode::OP_CLOSE_UPVALUE,
                     static_cast<uint32_t>(current_->locals.size() - 1), 0);
        } else {
            emitOp(OpCode::OP_POP, 0);
        }
        popLocal();
    }
}

int Compiler::addLocal(const std::string& name) {
    CompilerState::Local local;
    local.name = name;
    local.depth = -1;  // Not yet initialized
    local.is_captured = false;
    // A121(a): a declaration is a new variable. The compile-time taint names
    // were one flat map, written only by a `let` and an assignment, so a
    // parameter, a catch or match binding, a loop variable or an inner `let`
    // of a name read the state of the outer variable of that name -- a clean
    // value flagged -- and an inner `let` wrote over it for the rest of the
    // function. Start clean; popLocal() puts the outer state back.
    local.outer_tainted = tainted_vars_.count(name) > 0;
    tainted_vars_.erase(name);
    const int slot = static_cast<int>(current_->locals.size());
    if (current_->function) {   // F46: live from here until popLocal()
        current_->function->local_ranges.push_back(
            {slot, name, static_cast<int>(currentChunk().codeSize()), -1});
        local.range_index = static_cast<int>(current_->function->local_ranges.size()) - 1;
    }
    current_->locals.push_back(std::move(local));
    return slot;
}

void Compiler::popLocal() {
    const auto& local = current_->locals.back();
    if (current_->function && local.range_index >= 0 &&
        local.range_index < static_cast<int>(current_->function->local_ranges.size())) {
        current_->function->local_ranges[local.range_index].end =
            static_cast<int>(currentChunk().codeSize());
    }
    if (local.outer_tainted) tainted_vars_[local.name] = true;
    else tainted_vars_.erase(local.name);
    current_->locals.pop_back();
}

void Compiler::markInitialized() {
    if (!current_->locals.empty()) {
        current_->locals.back().depth = current_->scope_depth;
    }
}

int Compiler::resolveLocal(CompilerState* state, const std::string& name) {
    for (int i = static_cast<int>(state->locals.size()) - 1; i >= 0; i--) {
        if (state->locals[static_cast<size_t>(i)].name == name) {
            return i;
        }
    }
    return -1;
}

int Compiler::resolveUpvalue(CompilerState* state, const std::string& name) {
    if (state->enclosing == nullptr) return -1;

    // Check enclosing function's locals
    int local = resolveLocal(state->enclosing, name);
    if (local != -1) {
        state->enclosing->locals[static_cast<size_t>(local)].is_captured = true;
        // Add upvalue descriptor
        for (size_t i = 0; i < state->upvalues.size(); i++) {
            if (state->upvalues[i].index == static_cast<uint8_t>(local) &&
                state->upvalues[i].is_local) {
                return static_cast<int>(i);
            }
        }
        UpvalueDesc desc;
        desc.index = static_cast<uint8_t>(local);
        desc.is_local = true;
        state->upvalues.push_back(desc);
        return static_cast<int>(state->upvalues.size()) - 1;
    }

    // Check enclosing function's upvalues (recursive)
    int upvalue = resolveUpvalue(state->enclosing, name);
    if (upvalue != -1) {
        for (size_t i = 0; i < state->upvalues.size(); i++) {
            if (state->upvalues[i].index == static_cast<uint8_t>(upvalue) &&
                !state->upvalues[i].is_local) {
                return static_cast<int>(i);
            }
        }
        UpvalueDesc desc;
        desc.index = static_cast<uint8_t>(upvalue);
        desc.is_local = false;
        state->upvalues.push_back(desc);
        return static_cast<int>(state->upvalues.size()) - 1;
    }

    return -1;
}

// ============================================================================
// Emission helpers
// ============================================================================

void Compiler::emitOp(OpCode op, int line) {
    currentChunk().emit(encodeWide(op, 0), line);
}

void Compiler::emitWide(OpCode op, uint32_t arg, int line) {
    if (op == OpCode::OP_IMPORT) import_specs_.push_back(currentChunk().constants[arg].asString());
    currentChunk().emit(encodeWide(op, arg), line);
}

void Compiler::emit3(OpCode op, uint8_t a, uint8_t b, uint8_t c, int line) {
    currentChunk().emit(encode3(op, a, b, c), line);
}

int Compiler::emitJump(OpCode op, int line) {
    return currentChunk().emitJump(op, line);
}

void Compiler::patchJump(int offset) {
    currentChunk().patchJump(offset);
}

void Compiler::emitLoop(int loop_start, int line) {
    int offset = currentChunk().codeSize() - loop_start + 1;
    if (offset > 0xFFFFFF) {
        throw std::runtime_error("Loop body too large");
    }
    emitWide(OpCode::OP_JUMP_BACK, static_cast<uint32_t>(offset), line);
}

int Compiler::makeConstant(interpreter::NaabVal value) {
    return currentChunk().addConstant(std::move(value));
}

int Compiler::identifierConstant(const std::string& name) {
    return makeConstant(interpreter::NaabVal::makeString(name));
}

void Compiler::emitGetVariable(const std::string& name, int line) {
    int slot = resolveLocal(current_, name);
    if (slot != -1) {
        emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(slot), line);
    } else {
        int upvalue = resolveUpvalue(current_, name);
        if (upvalue != -1) {
            emitWide(OpCode::OP_GET_UPVALUE, static_cast<uint32_t>(upvalue), line);
        } else {
            emitWide(OpCode::OP_GET_GLOBAL, static_cast<uint32_t>(identifierConstant(name)), line);
        }
    }
}

bool Compiler::assignsDeclaredFunction(const std::string& name) const {
    for (const CompilerState* state = current_; state; state = state->enclosing) {
        for (int i = static_cast<int>(state->locals.size()) - 1; i >= 0; i--) {
            const auto& local = state->locals[static_cast<size_t>(i)];
            if (local.name == name) return local.is_function;
        }
    }
    return declared_global_functions_.count(name) > 0;
}

bool Compiler::assignsConstant(const std::string& name) const {
    for (const CompilerState* state = current_; state; state = state->enclosing) {
        for (int i = static_cast<int>(state->locals.size()) - 1; i >= 0; i--) {
            const auto& local = state->locals[static_cast<size_t>(i)];
            if (local.name == name) return local.is_const;
        }
    }
    return declared_global_consts_.count(name) > 0;
}

void Compiler::emitSetVariable(const std::string& name, int line) {
    // A244: the one emitter of the set opcodes, reached only by an assignment
    // (a declaration stores its closure itself), so the refusal here covers
    // every assignment the compiler can see.
    if (assignsDeclaredFunction(name)) {
        throw std::runtime_error(naab::lang::functionRebindError(name) +
                                 "\n  At: line " + std::to_string(line) + "\n");
    }
    if (assignsConstant(name)) {  // A246
        throw std::runtime_error(naab::lang::constRebindError(name) +
                                 "\n  At: line " + std::to_string(line) + "\n");
    }
    int slot = resolveLocal(current_, name);
    if (slot != -1) {
        emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(slot), line);
    } else {
        int upvalue = resolveUpvalue(current_, name);
        if (upvalue != -1) {
            emitWide(OpCode::OP_SET_UPVALUE, static_cast<uint32_t>(upvalue), line);
        } else {
            emitWide(OpCode::OP_SET_GLOBAL, static_cast<uint32_t>(identifierConstant(name)), line);
        }
    }
}

// ============================================================================
// Function compilation helper
// ============================================================================

void Compiler::emitTypeCheck(const ast::Type& type, const std::string& name,
                             const std::string& owner, bool is_field, int line) {
    if (!current_ || !current_->function) return;
    // A field typed any, or a generic parameter, admits anything: no check.
    if (is_field && (type.kind == ast::TypeKind::Any ||
                     type.kind == ast::TypeKind::TypeParameter)) return;
    auto& sites = current_->function->type_sites;
    CompiledFunction::TypeSite site;
    site.type = type; site.name = name; site.owner = owner; site.is_field = is_field;
    sites.push_back(std::move(site));
    emitWide(OpCode::OP_CHECK_TYPE, static_cast<uint32_t>(sites.size() - 1), line);
}

void Compiler::compileFunctionBody(const std::string& name,
                                   const std::vector<ast::Parameter>& params,
                                   ast::Stmt* body, bool is_async, int line,
                                   const ast::Type* return_type) {
    CompiledFunction* fn = newFunction(name);
    fn->arity = 0;
    fn->max_arity = static_cast<int>(params.size());
    fn->is_async = is_async;
    fn->source_line = line;
    // A310: what VM::callFunction() and the return opcodes check. An
    // undeclared return type is the parser's nullable any.
    fn->declared_types = true;
    for (const auto& p : params) {
        fn->param_types.push_back(p.type);
        fn->param_names.push_back(p.name);
    }
    fn->return_type = return_type ? *return_type : ast::Type::makeAny();

    // Detect if function body contains yield → mark as generator
    std::function<bool(ast::Stmt*)> containsYield = [&](ast::Stmt* stmt) -> bool {
        if (!stmt) return false;
        if (auto* compound = dynamic_cast<ast::CompoundStmt*>(stmt)) {
            for (auto& s : compound->getStatements()) {
                if (containsYield(s.get())) return true;
            }
        } else if (auto* expr_stmt = dynamic_cast<ast::ExprStmt*>(stmt)) {
            if (dynamic_cast<ast::YieldExpr*>(expr_stmt->getExpr())) return true;
        } else if (auto* if_stmt = dynamic_cast<ast::IfStmt*>(stmt)) {
            if (containsYield(if_stmt->getThenBranch())) return true;
            if (if_stmt->getElseBranch() && containsYield(if_stmt->getElseBranch())) return true;
        } else if (auto* for_stmt = dynamic_cast<ast::ForStmt*>(stmt)) {
            if (containsYield(for_stmt->getBody())) return true;
        } else if (auto* while_stmt = dynamic_cast<ast::WhileStmt*>(stmt)) {
            if (containsYield(while_stmt->getBody())) return true;
        } else if (auto* try_stmt = dynamic_cast<ast::TryStmt*>(stmt)) {
            if (containsYield(try_stmt->getTryBody())) return true;
            if (try_stmt->getCatchClause())
                if (containsYield(try_stmt->getCatchClause()->body.get())) return true;
        }
        return false;
    };
    fn->is_generator = containsYield(body);

    // The fewest arguments a call may pass: up to and including the last
    // parameter without a default. Counting the parameters without one let
    // `fn f(a = 1, b)` be called as f(5), leaving b unset; the tree-walker
    // refuses that call.
    for (size_t i = 0; i < params.size(); i++) {
        if (!params[i].default_value.has_value()) {
            fn->arity = static_cast<int>(i) + 1;
        }
    }

    beginFunction(fn);

    // Parameters become local variables in order
    for (auto& param : params) {
        addLocal(param.name);
        markInitialized();
    }

    // Defaults (A71). VM::callFunction() pads the slots of the parameters a
    // call left out; fill each one that has a default, in order, before the
    // body. This follows the tree-walker (call_dispatch.cpp): the default is
    // evaluated on every call, in the callee's scope, so it may use earlier
    // parameters and captured variables, and it is copied unless the
    // parameter is a `ref` type.
    for (size_t i = 0; i < params.size(); i++) {
        if (!params[i].default_value.has_value()) continue;
        ast::Expr* def = params[i].default_value->get();
        int dline = def->getLocation().line;
        emitWide(OpCode::OP_ARG_PASSED, static_cast<uint32_t>(i), dline);
        int passed = emitJump(OpCode::OP_JUMP_IF_TRUE, dline);
        emitOp(OpCode::OP_POP, dline);           // the test (not passed)
        def->accept(*this);
        if (!params[i].type.is_reference) {
            emitOp(OpCode::OP_COPY_VALUE, dline);
        }
        emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(resolveLocal(current_, params[i].name)), dline);
        emitOp(OpCode::OP_POP, dline);           // the default's value
        int done = emitJump(OpCode::OP_JUMP, dline);
        patchJump(passed);
        emitOp(OpCode::OP_POP, dline);           // the test (passed)
        patchJump(done);
    }

    // requires / ensures: after the defaults, so a clause sees the values the
    // body will see (Bundle 11).
    attachContractClauses(fn, name, params, line);

    // Compile the body
    beginScope();
    body->accept(*this);

    // Implicit return: detect last statement type and emit return value before endScope.
    // Tree-walker returns the last evaluated value when no explicit return is present.
    bool emitted_implicit_return = false;
    auto* compound = dynamic_cast<ast::CompoundStmt*>(body);
    if (compound && !compound->getStatements().empty()) {
        auto& stmts = compound->getStatements();
        auto* last_stmt = stmts.back().get();
        // Skip if last statement is already a return
        if (!dynamic_cast<ast::ReturnStmt*>(last_stmt)) {
            if (auto* var_decl = dynamic_cast<ast::VarDeclStmt*>(last_stmt)) {
                // VarDeclStmt: value is in the local we just defined. Push it and return.
                int slot = resolveLocal(current_, var_decl->getName());
                if (slot >= 0) {
                    emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(slot), line);
                    emitOp(OpCode::OP_RETURN, line);
                    emitted_implicit_return = true;
                }
            } else if (dynamic_cast<ast::ExprStmt*>(last_stmt)) {
                // ExprStmt: the OP_POP at the end discarded the value.
                // Replace it with OP_RETURN.
                auto& code = currentChunk().code;
                if (!code.empty()) {
                    OpCode last_op = decodeOp(code.back());
                    if (last_op == OpCode::OP_POP) {
                        // Replace opcode byte (high 8 bits) with OP_RETURN
                        code.back() = encodeWide(OpCode::OP_RETURN, code.back() & 0x00FFFFFF);
                        emitted_implicit_return = true;
                    }
                }
            }
        }
    }

    endScope();

    // endFunction emits OP_RETURN_NULL (unless we already emitted a return)
    CompiledFunction* compiled = endFunction();
    last_function_body_ = compiled;

    // Emit OP_CLOSURE with the function constant
    int fn_idx = makeConstant(interpreter::NaabVal::makeVMClosure(
        std::make_shared<VMClosure>(compiled, std::vector<std::shared_ptr<ObjUpvalue>>{})));
    emitWide(OpCode::OP_CLOSURE, static_cast<uint32_t>(fn_idx), line);

    // Emit upvalue descriptors following the closure instruction
    // Each upvalue is encoded as a 32-bit instruction: [is_local:8][index:24]
    for (auto& upval : compiled->upvalues) {
        uint32_t desc = (upval.is_local ? (1u << 24) : 0u) | upval.index;
        currentChunk().emit(desc, line);
    }
}

CompiledFunction* Compiler::compileClauseFunction(ast::Expr& expr,
                                                 const std::vector<std::string>& locals, int line) {
    // A function of its own, compiled at top level so nothing can
    // resolve to a variable of the function it checks.
    CompilerState* saved = current_;
    current_ = nullptr;
    CompiledFunction* check = newFunction("");
    check->arity = check->max_arity = static_cast<int>(locals.size());
    check->source_file = source_file_;
    check->source_line = line;
    beginFunction(check);
    for (const auto& l : locals) { addLocal(l); markInitialized(); }
    expr.accept(*this);
    emitOp(OpCode::OP_RETURN, line);
    endFunction();
    current_ = saved;
    return check;
}

void Compiler::compileShapeClauses(CompiledFunction* script) {
    if (!governance_ || !governance_->isActive() || !script) return;
    const auto& shapes = governance_->getRules().shapes;
    if (!shapes.present) return;
    for (const auto& shape : shapes.shapes) {
        std::vector<std::string> locals;
        for (const auto& f : shape.fields) locals.push_back(f.name);
        std::sort(locals.begin(), locals.end());
        auto compileOne = [&](const std::string& text) {
            const std::string key = naab::shape::clauseKey(shape.name, text);
            if (script->shape_clauses.count(key)) return;
            std::vector<std::string> names;
            std::string why;
            auto expr = contracts::parseContractClause(text, names, why);
            for (const auto& n : names) {
                if (!expr) break;
                if (std::find(locals.begin(), locals.end(), n) != locals.end()) continue;
                if (contracts::isPureContractBuiltin(n)) continue;
                why = "'" + n + "' is not a field of the shape";
                expr.reset();
            }
            if (!expr) {
                throw std::runtime_error(
                    "Governance config error: a clause of shape '" + shape.name +
                    "' cannot be checked\n\n"
                    "  Clause: " + text + "\n\n"
                    "  Help:\n"
                    "  - " + why + "\n"
                    "  - A stage clause reads the shape's fields (and len, type, typeof)\n"
                    "    and nothing else.\n");
            }
            script->shape_clauses[key] = compileClauseFunction(*expr, locals, 0);
        };
        for (const auto& stage : shape.stages) {
            for (const auto& t : stage.requires_clauses) compileOne(t);
            for (const auto& t : stage.ensures_clauses) compileOne(t);
        }
    }
}

void Compiler::attachContractClauses(CompiledFunction* fn, const std::string& name,
                                     const std::vector<ast::Parameter>& params, int line) {
    if (!governance_ || !governance_->isActive() || name.empty() || name == "<lambda>") return;
    const auto& fns = governance_->getRules().contracts.functions;
    auto it = fns.find(name);
    if (it == fns.end()) return;
    const auto& contract = it->second;
    if (contract.requires_clauses.empty() && contract.ensures_clauses.empty()) return;

    auto refuse = [&](const std::string& clause, const std::string& why) {
        throw std::runtime_error(
            "Governance config error: the contract for '" + name + "' cannot be checked\n\n"
            "  Clause: " + clause + "\n\n"
            "  Help:\n"
            "  - " + why + "\n"
            "  - A clause reads the function's parameters (and result, in ensures)\n"
            "    and nothing else, so it means the same wherever the function is\n"
            "    called from.\n");
    };
    if (fn->is_generator) {
        refuse(contract.requires_clauses.empty() ? contract.ensures_clauses.front()
                                                 : contract.requires_clauses.front(),
               "requires/ensures are not checked on a generator function, so a\n"
               "    contract on one would check nothing; remove it or make the\n"
               "    function return its values.");
    }
    std::vector<std::string> param_names;
    for (const auto& p : params) param_names.push_back(p.name);

    auto compileClauses = [&](const std::vector<std::string>& texts, bool ensures,
                              std::vector<ContractClause>& out) {
        for (const auto& text : texts) {
            std::vector<std::string> names;
            std::string why;
            auto expr = contracts::parseContractClause(text, names, why);
            if (!expr) refuse(text, why);
            std::vector<std::string> locals = param_names;
            if (ensures) {
                if (std::find(param_names.begin(), param_names.end(), "result") != param_names.end()) {
                    refuse(text, "the function has a parameter named result, the name an ensures\n"
                                 "    clause gives the returned value; rename the parameter.");
                }
                locals.push_back("result");
            }
            for (const auto& n : names) {
                if (std::find(locals.begin(), locals.end(), n) != locals.end()) continue;
                if (contracts::isPureContractBuiltin(n)) continue;
                refuse(text, "'" + n + "' is not a parameter of " + name +
                             (ensures ? " (nor result)" : "") + "; a clause can only read\n"
                             "    the function's inputs" + (ensures ? " and its returned value." : "."));
            }
            out.push_back(ContractClause{text, compileClauseFunction(*expr, locals, line)});
        }
    };
    compileClauses(contract.requires_clauses, false, fn->contract_requires);
    compileClauses(contract.ensures_clauses, true, fn->contract_ensures);
    emitOp(OpCode::OP_CONTRACT_ENTRY, line);
}

// ============================================================================
// Visitor implementations — Phase 1: stubs + Phase 2: core
// ============================================================================

void Compiler::visit(ast::Program& node) {
    // A244: every top-level function name is known before anything is
    // compiled, so an assignment to one is refused even when it comes first
    // (inside an earlier function, or in main before a later declaration).
    for (auto& func : node.getFunctions()) {
        declared_global_functions_.insert(func->getName());
    }
    for (auto& exp : node.getExports()) {
        if (exp->getKind() == ast::ExportStmt::ExportKind::Function && exp->getFunctionDecl()) {
            declared_global_functions_.insert(exp->getFunctionDecl()->getName());
        }
        if (exp->getKind() == ast::ExportStmt::ExportKind::Variable && exp->getVarDecl() &&
            exp->getVarDecl()->isConst()) {
            declared_global_consts_.insert(exp->getVarDecl()->getName());  // A246
        }
    }
    // Visit all top-level declarations in order
    for (auto& import : node.getImports()) {
        import->accept(*this);
    }
    for (auto& use : node.getModuleUses()) {
        use->accept(*this);
    }
    for (auto& imp : node.getModuleImports()) {
        imp->accept(*this);
    }
    for (auto& exp : node.getExports()) {
        exp->accept(*this);
    }
    for (auto& strct : node.getStructs()) {
        strct->accept(*this);
    }
    for (auto& enm : node.getEnums()) {
        enm->accept(*this);
    }
    for (auto& iface : node.getInterfaces()) {
        iface->accept(*this);
    }
    for (auto& func : node.getFunctions()) {
        func->accept(*this);
    }
    // S11: Top-level runtime declarations
    for (auto& rd : node.getRuntimeDecls()) {
        rd->accept(*this);
    }
    if (node.getMainBlock() && !skip_main_) {
        node.getMainBlock()->accept(*this);
    }
}

void Compiler::visit(ast::MainBlock& node) {
    // The main block's body gets the per-function checks, as on the
    // tree-walker since 247e229d (EVA-8, "Add MainBlock scanning");
    // d4f3fa89 brought the function-body checks to the VM and not this one,
    // so a TODO in main{} ran on the default engine only. A45
    int line = node.getLocation().line;
    if (governance_ && governance_->isActive() && !skip_main_ && line > 0) {
        auto src = sourceForChecks();
        if (src && line <= static_cast<int>(src->lines.size())) {
            // The check stamps its results with this location; scoped, so the
            // runtime rows after it are not taken for located static ones
            // and collapsed by deduplicate_checks (test_dedup_runtime.sh)
            governance::ScopedCheckContext check_loc(source_file_, line);
            std::string err = governance_->checkNaabFunctionBody(
                "main", source::declarationText(src->lines, line, ""), line, source_file_);
            if (!err.empty()) {
                throw std::runtime_error(err);
            }
        }
    }
    // --contract-search: the checks above ran; the body is the one thing a
    // search does not run (the cases call the functions instead).
    if (omit_main_body_) return;
    beginScope();
    node.getBody()->accept(*this);
    endScope();
}

void Compiler::visit(ast::CompoundStmt& node) {
    // Pre-hoist: declare all local function names so mutual recursion works
    for (auto& stmt : node.getStatements()) {
        if (auto* fn_stmt = dynamic_cast<ast::FunctionDeclStmt*>(stmt.get())) {
            int existing = resolveLocal(current_, fn_stmt->getDecl()->getName());
            if (existing == -1) {
                emitOp(OpCode::OP_NULL, fn_stmt->getDecl()->getLocation().line);
                addLocal(fn_stmt->getDecl()->getName());
                markInitialized();
                current_->locals.back().is_function = true;  // A244
            }
        }
    }
    for (auto& stmt : node.getStatements()) {
        stmt->accept(*this);
    }
}

void Compiler::visit(ast::ExprStmt& node) {
    node.getExpr()->accept(*this);
    emitOp(OpCode::OP_POP, node.getLocation().line);
}

void Compiler::visit(ast::ReturnStmt& node) {
    if (node.getExpr()) {
        // Pre-flight: if return expression is tainted, mark this function as returning tainted data
        if (governance_ && governance_->isActive() && current_ && current_->function) {
            if (exprContainsTaint(node.getExpr())) {
                tainted_functions_[current_->function->name] = true;
            }
        }
        node.getExpr()->accept(*this);
        emitStaticTaintMark(node.getExpr(), node.getLocation().line);
        emitReturn(/*has_value=*/true, node.getLocation().line);
    } else {
        emitReturn(/*has_value=*/false, node.getLocation().line);
    }
}

void Compiler::visit(ast::VarDeclStmt& node) {
    int line = node.getLocation().line;
    bool rhs_tainted = false;
    bool rhs_is_sanitizer = false;
    if (node.getInit()) {
        // Pre-flight: check if RHS expression is statically tainted BEFORE compiling
        // (we need the AST, which is lost after accept())
        if (governance_ && governance_->isActive()) {
            rhs_tainted = exprContainsTaint(node.getInit());
            // Check if RHS is a sanitizer call (clears taint)
            if (rhs_tainted) {
                if (auto* call = dynamic_cast<ast::CallExpr*>(node.getInit())) {
                    if (auto* id = dynamic_cast<ast::IdentifierExpr*>(call->getCallee())) {
                        if (governance_->isSanitizer(id->getName())) {
                            rhs_tainted = false;
                            rhs_is_sanitizer = true;
                        }
                    }
                    if (auto* mem = dynamic_cast<ast::MemberExpr*>(call->getCallee())) {
                        std::string full;
                        if (auto* oid = dynamic_cast<ast::IdentifierExpr*>(mem->getObject()))
                            full = oid->getName() + ".";
                        full += mem->getMember();
                        if (governance_->isSanitizer(full)) {
                            rhs_tainted = false;
                            rhs_is_sanitizer = true;
                        }
                    }
                }
            }
        }
        node.getInit()->accept(*this);
        // Deep copy lists/dicts for value semantics (let arr2 = arr1 → independent copies)
        emitOp(OpCode::OP_COPY_VALUE, line);
    } else {
        emitOp(OpCode::OP_NULL, line);
    }
    // A310: `let x: T = v` checks v as the tree-walker does
    if (node.getType().has_value()) {
        emitTypeCheck(node.getType().value(), node.getName(), "", false, line);
    }

    // Pre-flight: emit OP_GOV_TAINT_MARK to set taint on shadow taint stack
    if (rhs_tainted) {
        emitOp(OpCode::OP_GOV_TAINT_MARK, line);
        // Finding G: check tainted RHS against sink policy at assignment point
        int tca_idx = identifierConstant(node.getName());
        emitWide(OpCode::OP_GOV_TAINT_CHECK_ASSIGN, static_cast<uint32_t>(tca_idx), line);
    } else if (governance_ && governance_->isActive()) {
        // Emit OP_GOV_TAINT_CLEAR to clear runtime taint on TOS when RHS is a
        // sanitizer call. This mirrors the tree-walker's clearTaint() behavior.
        if (rhs_is_sanitizer) {
            emitOp(OpCode::OP_GOV_TAINT_CLEAR, line);
        }
    }

    if (current_->scope_depth > 0) {
        // Local variable
        addLocal(node.getName());
        markInitialized();
        current_->locals.back().is_const = node.isConst();  // A246
    } else {
        // Global variable
        int name_idx = identifierConstant(node.getName());
        if (node.isConst()) {  // A246: the VM records it as constant at the define
            declared_global_consts_.insert(node.getName());
            if (current_->function) current_->function->const_globals.insert(node.getName());
        }
        emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx), line);
    }
    // The new variable's compile-time taint, written after addLocal() has
    // recorded the outer variable's (A121(a)).
    if (rhs_tainted) {
        markVarTainted(node.getName());
    } else if (governance_ && governance_->isActive()) {
        clearVarTaint(node.getName());
    }
}

void Compiler::visit(ast::LiteralExpr& node) {
    int line = node.getLocation().line;

    switch (node.getLiteralKind()) {
        case ast::LiteralKind::Int: {
            try {
                int64_t val = std::stoll(node.getValue());
                if (val > INT32_MAX || val < INT32_MIN) {
                    // Exceeds 32-bit int range — promote to double
                    int idx = makeConstant(interpreter::NaabVal::makeDouble(static_cast<double>(val)));
                    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
                } else {
                    int idx = makeConstant(interpreter::NaabVal::makeInt(static_cast<int>(val)));
                    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
                }
            } catch (const std::out_of_range&) {
                double val = std::stod(node.getValue());
                int idx = makeConstant(interpreter::NaabVal::makeDouble(val));
                emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
            }
            break;
        }
        case ast::LiteralKind::Float: {
            // std::stod throws std::out_of_range on values exceeding double
            // (e.g. 1e400); surface a clear message instead of leaking "stod".
            double val;
            try {
                val = std::stod(node.getValue());
            } catch (const std::exception&) {
                throw std::runtime_error("Invalid float literal: " + node.getValue());
            }
            int idx = makeConstant(interpreter::NaabVal::makeDouble(val));
            emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
            break;
        }
        case ast::LiteralKind::String: {
            const std::string& raw = node.getValue();
            if (namesPython(raw)) uses_python_ = true;
            // One splitter for every consumer (see string_interpolation.h).
            if (interp::isPlainLiteral(raw)) {
                int idx = makeConstant(interpreter::NaabVal::makeString(raw));
                emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
                break;
            }
            // Compile as concatenation: literal parts as constants, each
            // ${expr} as string(expr), joined with OP_ADD.
            auto segments = interp::splitInterpolation(raw);
            if (segments.empty()) {
                int idx = makeConstant(interpreter::NaabVal::makeString(""));
                emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
                break;
            }
            bool have_value = false;
            for (const auto& seg : segments) {
                if (seg.is_expr) {
                    // Parse first: a parse error here used to escape as
                    // "line 1, column N" -- its position inside the extracted
                    // expression, with no file -- plus an unrelated hint.
                    std::unique_ptr<ast::Expr> expr_ast;
                    try {
                        naab::lexer::Lexer expr_lexer(seg.text);
                        auto expr_tokens = expr_lexer.tokenize();
                        // Tokens of the extracted expression count lines from 1; move them to
                        // the string's line so runtime errors inside ${...} point at it.
                        for (auto& t : expr_tokens) t.line += std::max(0, node.getLocation().line - 1);
                        naab::parser::Parser expr_parser(expr_tokens);
                        expr_ast = expr_parser.parseExpression();
                    } catch (const governance::GovernanceHardError&) {
                        throw;
                    } catch (const std::exception& e) {
                        auto loc = node.getLocation();
                        throw std::runtime_error(interp::formatInterpolationError(
                            seg.text, e.what(), source_file_, loc.line, loc.column));
                    }
                    int str_fn = identifierConstant("string");
                    emitWide(OpCode::OP_GET_GLOBAL, static_cast<uint32_t>(str_fn), line);
                    {
                        // the text so far and the string() callee are beneath it
                        TempHold hold(current_->expr_temps, (have_value ? 1 : 0) + 1);
                        expr_ast->accept(*this);
                    }
                    emit3(OpCode::OP_CALL, 1, 0, 0, line);  // string(expr)
                } else {
                    int tidx = makeConstant(interpreter::NaabVal::makeString(seg.text));
                    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(tidx), line);
                }
                if (have_value) {
                    emitOp(OpCode::OP_ADD, line);  // concat with previous
                }
                have_value = true;
            }
            break;
        }
        case ast::LiteralKind::Bool: {
            if (node.getValue() == "true") {
                emitOp(OpCode::OP_TRUE, line);
            } else {
                emitOp(OpCode::OP_FALSE, line);
            }
            break;
        }
        case ast::LiteralKind::Null: {
            emitOp(OpCode::OP_NULL, line);
            break;
        }
    }
}

void Compiler::visit(ast::IdentifierExpr& node) {
    emitGetVariable(node.getName(), node.getLocation().line);
}

void Compiler::visit(ast::UnaryExpr& node) {
    int line = node.getLocation().line;

    // Constant folding: -42 → OP_CONST(-42), !true → OP_CONST(false)
    if (auto* lit = dynamic_cast<ast::LiteralExpr*>(node.getOperand())) {
        if (node.getOp() == ast::UnaryOp::Neg && lit->getLiteralKind() == ast::LiteralKind::Int) {
            try {
                int v = std::stoi(lit->getValue());
                if (v == INT32_MIN) goto no_fold_unary;  // -INT_MIN overflows
                int ci = makeConstant(interpreter::NaabVal::makeInt(-v));
                emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line);
                return;
            } catch (...) { /* too large, fall through */ }
        }
        if (node.getOp() == ast::UnaryOp::Neg && lit->getLiteralKind() == ast::LiteralKind::Float) {
            double fv;
            try {
                fv = std::stod(lit->getValue());
            } catch (const std::exception&) {
                throw std::runtime_error("Invalid float literal: " + lit->getValue());
            }
            int ci = makeConstant(interpreter::NaabVal::makeDouble(-fv));
            emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line);
            return;
        }
        if (node.getOp() == ast::UnaryOp::Not && lit->getLiteralKind() == ast::LiteralKind::Bool) {
            int ci = makeConstant(interpreter::NaabVal::makeBool(lit->getValue() != "true"));
            emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line);
            return;
        }
    }

    no_fold_unary:
    node.getOperand()->accept(*this);

    switch (node.getOp()) {
        case ast::UnaryOp::Neg: emitOp(OpCode::OP_NEG, line); break;
        case ast::UnaryOp::Not: emitOp(OpCode::OP_NOT, line); break;
        case ast::UnaryOp::Pos: /* no-op */ break;
    }
}

void Compiler::visit(ast::BinaryExpr& node) {
    int line = node.getLocation().line;

    // Short-circuit And/Or
    if (node.getOp() == ast::BinaryOp::And) {
        node.getLeft()->accept(*this);
        int jump = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
        emitOp(OpCode::OP_POP, line);
        node.getRight()->accept(*this);
        patchJump(jump);
        return;
    }

    if (node.getOp() == ast::BinaryOp::Or) {
        node.getLeft()->accept(*this);
        int jump = emitJump(OpCode::OP_JUMP_IF_TRUE, line);
        emitOp(OpCode::OP_POP, line);
        node.getRight()->accept(*this);
        patchJump(jump);
        return;
    }

    // Null coalesce: a ?? b
    // Stack discipline: exactly one result value at end
    if (node.getOp() == ast::BinaryOp::NullCoalesce) {
        node.getLeft()->accept(*this);          // push a
        emitOp(OpCode::OP_DUP, line);           // push copy for null check
        int jump = emitJump(OpCode::OP_JUMP_IF_NULL, line); // pop copy; jump if null
        // Not null path: stack has [a, a_copy_pushed_back_by_JUMP_IF_NULL]
        // Pop the extra copy, keep original
        emitOp(OpCode::OP_POP, line);           // pop extra (JUMP_IF_NULL pushed back)
        int end_jump = emitJump(OpCode::OP_JUMP, line);
        // Null path: JUMP_IF_NULL consumed the copy and jumped, stack has [a]
        patchJump(jump);
        emitOp(OpCode::OP_POP, line);           // discard original null value
        node.getRight()->accept(*this);          // push b
        patchJump(end_jump);
        return;
    }

    // Assignment
    if (node.getOp() == ast::BinaryOp::Assign) {
        // Pre-flight taint analysis on RHS
        bool assign_tainted = false;
        bool assign_sanitizer = false;
        if (governance_ && governance_->isActive()) {
            assign_tainted = exprContainsTaint(node.getRight());
            // Check if RHS is a sanitizer call (clears taint)
            if (assign_tainted) {
                if (auto* call = dynamic_cast<ast::CallExpr*>(node.getRight())) {
                    if (auto* id = dynamic_cast<ast::IdentifierExpr*>(call->getCallee())) {
                        if (governance_->isSanitizer(id->getName())) {
                            assign_tainted = false;
                            assign_sanitizer = true;
                        }
                    }
                    if (auto* mem = dynamic_cast<ast::MemberExpr*>(call->getCallee())) {
                        std::string full;
                        if (auto* oid = dynamic_cast<ast::IdentifierExpr*>(mem->getObject()))
                            full = oid->getName() + ".";
                        full += mem->getMember();
                        if (governance_->isSanitizer(full)) {
                            assign_tainted = false;
                            assign_sanitizer = true;
                        }
                    }
                }
            }
        }
        node.getRight()->accept(*this);
        if (assign_tainted) {
            emitOp(OpCode::OP_GOV_TAINT_MARK, line);
        }
        // Determine assignment target
        if (auto* ident = dynamic_cast<ast::IdentifierExpr*>(node.getLeft())) {
            if (assign_tainted) {
                // Finding G: check tainted RHS against sink policy at assignment point
                int tca_idx = identifierConstant(ident->getName());
                emitWide(OpCode::OP_GOV_TAINT_CHECK_ASSIGN, static_cast<uint32_t>(tca_idx), line);
                markVarTainted(ident->getName());
            } else if (governance_ && governance_->isActive()) {
                if (assign_sanitizer) emitOp(OpCode::OP_GOV_TAINT_CLEAR, line);
                clearVarTaint(ident->getName());
            }
            emitSetVariable(ident->getName(), line);
        } else if (auto* member = dynamic_cast<ast::MemberExpr*>(node.getLeft())) {
            TempHold hold(current_->expr_temps, 1);  // the value
            member->getObject()->accept(*this);
            int name_idx = identifierConstant(member->getMember());
            emitWide(OpCode::OP_SET_MEMBER, static_cast<uint32_t>(name_idx), line);
        } else if (auto* sub = dynamic_cast<ast::BinaryExpr*>(node.getLeft())) {
            if (sub->getOp() == ast::BinaryOp::Subscript) {
                TempHold hold(current_->expr_temps, 1);  // the value
                sub->getLeft()->accept(*this);   // obj
                hold.add();
                sub->getRight()->accept(*this);  // index
                emitOp(OpCode::OP_SET_INDEX, line);
            }
        }
        return;
    }

    // Pipeline: x |> fn  → fn(x), or x |> fn(a,b) → fn(x, a, b)
    if (node.getOp() == ast::BinaryOp::Pipeline) {
        // A67: a member target -- x |> mod.fn(a), x |> mod.fn -- is a METHOD
        // call with the piped value first, compiled as obj.fn(x, a) is. The
        // generic path below compiled the callee on its own, and on the VM a
        // module member without parentheses CALLS the function with no
        // arguments: "hello" |> string.upper() failed with "upper() takes
        // exactly 1 argument". An optional member (obj?.fn) keeps that path.
        {
            ast::MemberExpr* member = nullptr;
            const std::vector<std::unique_ptr<ast::Expr>>* rest = nullptr;
            if (auto* call = dynamic_cast<ast::CallExpr*>(node.getRight())) {
                member = dynamic_cast<ast::MemberExpr*>(call->getCallee());
                rest = &call->getArgs();
            } else {
                member = dynamic_cast<ast::MemberExpr*>(node.getRight());
            }
            if (member && !member->isOptional()) {
                member->getObject()->accept(*this);       // the object
                TempHold hold(current_->expr_temps, 1);
                node.getLeft()->accept(*this);            // x, the first argument
                emitStaticTaintMark(node.getLeft(), line);
                hold.add();
                size_t argc = 1;
                if (rest) {
                    for (auto& arg : *rest) {
                        arg->accept(*this);
                        emitStaticTaintMark(arg.get(), line);
                        hold.add();
                        ++argc;
                    }
                }
                int name_idx = identifierConstant(member->getMember());
                uint32_t packed = (static_cast<uint32_t>(name_idx) << 8) |
                                  (static_cast<uint32_t>(argc) & 0xFF);
                recordCallName(member);
                emitWide(OpCode::OP_CALL_METHOD, packed, line);
                return;
            }
        }
        if (auto* call = dynamic_cast<ast::CallExpr*>(node.getRight())) {
            // Right side is a call: x |> fn(a, b) → fn(x, a, b)
            call->getCallee()->accept(*this);   // push fn
            TempHold hold(current_->expr_temps, 1);
            node.getLeft()->accept(*this);       // push x (first arg)
            hold.add();
            emitStaticTaintMark(node.getLeft(), line);
            for (auto& arg : call->getArgs()) {
                arg->accept(*this);              // push remaining args
                hold.add();
                emitStaticTaintMark(arg.get(), line);
            }
            int argc = 1 + static_cast<int>(call->getArgs().size());
            recordCallName(call->getCallee());
            emit3(OpCode::OP_CALL, static_cast<uint8_t>(argc), 0, 0, line);
        } else {
            // Right side is identifier: x |> fn → fn(x)
            node.getRight()->accept(*this);  // push fn
            TempHold hold(current_->expr_temps, 1);
            node.getLeft()->accept(*this);   // push x
            emitStaticTaintMark(node.getLeft(), line);
            recordCallName(node.getRight());
            emit3(OpCode::OP_CALL, 1, 0, 0, line);
        }
        return;
    }

    // Subscript: obj[index]
    if (node.getOp() == ast::BinaryOp::Subscript) {
        node.getLeft()->accept(*this);
        {
            TempHold hold(current_->expr_temps, 1);  // the object
            node.getRight()->accept(*this);
        }
        emitOp(OpCode::OP_GET_INDEX, line);
        return;
    }

    // Constant folding: evaluate binary ops on literals at compile time
    auto* left_lit = dynamic_cast<ast::LiteralExpr*>(node.getLeft());
    auto* right_lit = dynamic_cast<ast::LiteralExpr*>(node.getRight());
    if (left_lit && right_lit) {
        // Int op Int (only for values that fit in int)
        if (left_lit->getLiteralKind() == ast::LiteralKind::Int &&
            right_lit->getLiteralKind() == ast::LiteralKind::Int) {
            int a, b;
            try { a = std::stoi(left_lit->getValue()); b = std::stoi(right_lit->getValue()); }
            catch (...) { goto no_fold; }  // too large for int, skip folding
            switch (node.getOp()) {
                case ast::BinaryOp::Add: {
                    long long r = (long long)a + b;
                    if (r > INT32_MAX || r < INT32_MIN) break;  // overflow, skip folding → runtime will catch
                    int ci = makeConstant(interpreter::NaabVal::makeInt((int)r)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line);
                } return;
                case ast::BinaryOp::Sub: {
                    long long r = (long long)a - b;
                    if (r > INT32_MAX || r < INT32_MIN) break;  // overflow
                    int ci = makeConstant(interpreter::NaabVal::makeInt((int)r)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line);
                } return;
                case ast::BinaryOp::Mul: {
                    long long r = (long long)a * b;
                    if (r > INT32_MAX || r < INT32_MIN) break;  // overflow
                    int ci = makeConstant(interpreter::NaabVal::makeInt((int)r)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line);
                } return;
                case ast::BinaryOp::Div:
                    // Division always produces a double, matching the tree-walker
                    if (b != 0) { { int ci = makeConstant(interpreter::NaabVal::makeDouble((double)a / (double)b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return; }
                    break;
                case ast::BinaryOp::Mod:
                    // INT_MIN % -1 is UB in C++; the truncated-mod result is 0
                    if (b != 0) { { int ci = makeConstant(interpreter::NaabVal::makeInt(b == -1 ? 0 : a % b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return; }
                    break;
                case ast::BinaryOp::Lt: { int ci = makeConstant(interpreter::NaabVal::makeBool(a < b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return;
                case ast::BinaryOp::Le: { int ci = makeConstant(interpreter::NaabVal::makeBool(a <= b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return;
                case ast::BinaryOp::Gt: { int ci = makeConstant(interpreter::NaabVal::makeBool(a > b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return;
                case ast::BinaryOp::Ge: { int ci = makeConstant(interpreter::NaabVal::makeBool(a >= b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return;
                case ast::BinaryOp::Eq: { int ci = makeConstant(interpreter::NaabVal::makeBool(a == b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return;
                case ast::BinaryOp::Ne: { int ci = makeConstant(interpreter::NaabVal::makeBool(a != b)); emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); } return;
                default: break;
            }
        }
        // String + String concatenation. Fold only PLAIN literals: the raw
        // value of "n=${n}" is its source text, so folding it produced the
        // literal text "n=${n}!" on the VM while the tree-walker interpolated
        // ("n=5!"), and a \${ escape leaked its internal marker. Anything with
        // interpolation or an escape compiles normally, via the splitter.
        if (left_lit->getLiteralKind() == ast::LiteralKind::String &&
            right_lit->getLiteralKind() == ast::LiteralKind::String &&
            node.getOp() == ast::BinaryOp::Add &&
            interp::isPlainLiteral(left_lit->getValue()) &&
            interp::isPlainLiteral(right_lit->getValue())) {
            { int ci = makeConstant(interpreter::NaabVal::makeString(
                left_lit->getValue() + right_lit->getValue()));
              emitWide(OpCode::OP_CONST, static_cast<uint32_t>(ci), line); }
            return;
        }
    }
    no_fold:

    // Standard binary ops
    node.getLeft()->accept(*this);
    {
        TempHold hold(current_->expr_temps, 1);  // the left operand
        node.getRight()->accept(*this);
    }

    switch (node.getOp()) {
        case ast::BinaryOp::Add: emitOp(OpCode::OP_ADD, line); break;
        case ast::BinaryOp::Sub: emitOp(OpCode::OP_SUB, line); break;
        case ast::BinaryOp::Mul: emitOp(OpCode::OP_MUL, line); break;
        case ast::BinaryOp::Div: emitOp(OpCode::OP_DIV, line); break;
        case ast::BinaryOp::Mod: emitOp(OpCode::OP_MOD, line); break;
        case ast::BinaryOp::Eq:  emitOp(OpCode::OP_EQ, line); break;
        case ast::BinaryOp::Ne:  emitOp(OpCode::OP_NE, line); break;
        case ast::BinaryOp::Lt:  emitOp(OpCode::OP_LT, line); break;
        case ast::BinaryOp::Le:  emitOp(OpCode::OP_LE, line); break;
        case ast::BinaryOp::Gt:  emitOp(OpCode::OP_GT, line); break;
        case ast::BinaryOp::Ge:  emitOp(OpCode::OP_GE, line); break;
        case ast::BinaryOp::In:  emitOp(OpCode::OP_IN, line); break;
        default:
            throw std::runtime_error("Unhandled binary operator in compiler");
    }
}

// ============================================================================
// Stubs — will be implemented in later phases
// ============================================================================

void Compiler::visit(ast::IfStmt& node) {
    int line = node.getLocation().line;
    node.getCondition()->accept(*this);
    int else_jump = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
    emitOp(OpCode::OP_POP, line); // pop condition (true path)

    beginScope();
    node.getThenBranch()->accept(*this);
    endScope();

    if (node.getElseBranch()) {
        int end_jump = emitJump(OpCode::OP_JUMP, line);
        patchJump(else_jump);
        emitOp(OpCode::OP_POP, line); // pop condition (false path)
        beginScope();
        node.getElseBranch()->accept(*this);
        endScope();
        patchJump(end_jump);
    } else {
        // True path must jump over the false-path OP_POP
        int end_jump = emitJump(OpCode::OP_JUMP, line);
        patchJump(else_jump);
        emitOp(OpCode::OP_POP, line); // pop condition (false path)
        patchJump(end_jump);
    }
}

void Compiler::visit(ast::WhileStmt& node) {
    int line = node.getLocation().line;
    int loop_start = currentChunk().codeSize();

    // Push loop context for break/continue
    current_->loops.push_back({loop_start, {}, current_->scope_depth});

    node.getCondition()->accept(*this);
    int exit_jump = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
    emitOp(OpCode::OP_POP, line); // pop condition (true path)

    beginScope();
    node.getBody()->accept(*this);
    endScope();

    emitLoop(loop_start, line);
    patchJump(exit_jump);
    emitOp(OpCode::OP_POP, line); // pop condition (false path, loop exit)

    // Patch all breaks
    auto& loop = current_->loops.back();
    for (int offset : loop.break_jumps) {
        patchJump(offset);
    }
    current_->loops.pop_back();
}

// Emit one OP_TRY_END per try handler opened inside the innermost loop.
// break/continue jump past the OP_TRY_END that would normally close them, and
// a leaked handler is not inert: a later throw with no enclosing try resolves
// against it, re-enters the dead catch block and falls through, re-executing
// statements that already ran. Verified against the tree-walker, which is
// correct here.
//
// Only handlers opened INSIDE the loop are closed. Popping one belonging to a
// try that ENCLOSES the loop would destroy a handler that is still live —
// a worse failure than the leak, which is why this is bounded by the loop's
// own scope depth, the same bound emitLoopExit() uses for locals.
void Compiler::emitTryEndsForLoopExit(int loop_depth, int line) {
    for (int i = static_cast<int>(current_->open_try_depths.size()) - 1; i >= 0; i--) {
        if (current_->open_try_depths[i] > loop_depth) {
            emitOp(OpCode::OP_TRY_END, line);
        } else {
            break;  // depths are monotonically non-decreasing
        }
    }
}

void Compiler::visit(ast::BreakStmt& node) {
    if (current_->loops.empty()) {
        throw std::runtime_error("Break outside of loop");
    }
    emitLoopExit(/*is_break=*/true, node.getLocation().line);
}

void Compiler::visit(ast::ContinueStmt& node) {
    if (current_->loops.empty()) {
        throw std::runtime_error("Continue outside of loop");
    }
    emitLoopExit(/*is_break=*/false, node.getLocation().line);
}

void Compiler::emitLoopExit(bool is_break, int line) {
    // A351: the finally blocks between here and the loop run first.
    for (size_t i = current_->finallies.size(); i-- > 0;) {
        if (current_->finallies[i].loops < current_->loops.size()) break;  // the loop is inside it
        if (!current_->finallies[i].running) {
            emitLeaveToFinally(i, is_break ? kPendingBreak : kPendingContinue, line);
            return;
        }
        emitYieldToPending(i, kPendingNone, line);
    }
    const int loop_depth = current_->loops.back().scope_depth;
    emitTryEndsForLoopExit(loop_depth, line);
    // Leave the locals that are deeper than the loop's scope depth. OP_POPN did
    // this until A355: it left a variable a closure had captured pointing at
    // the stack, and counted at most 255 locals.
    size_t keep = current_->locals.size();
    while (keep > 0 && current_->locals[keep - 1].depth > loop_depth) keep--;
    if (keep < current_->locals.size()) {
        emitWide(OpCode::OP_TRUNCATE, static_cast<uint32_t>(keep), line);
    }
    if (is_break) {
        current_->loops.back().break_jumps.push_back(emitJump(OpCode::OP_JUMP, line));
    } else {
        emitLoop(current_->loops.back().start, line);
    }
}

// ============================================================================
// finally (A351)
// ============================================================================

void Compiler::emitReturn(bool has_value, int line) {
    if (!current_->finallies.empty()) {
        emitWide(OpCode::OP_CHECK_RETURN, has_value ? 0u : 1u, line);
    }
    for (size_t i = current_->finallies.size(); i-- > 0;) {
        if (!current_->finallies[i].running) {
            emitLeaveToFinally(i, has_value ? kPendingReturn : kPendingReturnNull, line);
            return;
        }
        emitYieldToPending(i, kPendingContinue, line);
    }
    emitOp(has_value ? OpCode::OP_RETURN : OpCode::OP_RETURN_NULL, line);
}

void Compiler::emitSetAction(int action_slot, PendingAction action, int line) {
    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(
        makeConstant(interpreter::NaabVal::makeInt(static_cast<int>(action)))), line);
    emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(action_slot), line);
    emitOp(OpCode::OP_POP, line);
}

void Compiler::emitLeaveToFinally(size_t context, PendingAction action, int line) {
    auto& f = current_->finallies[context];
    if (action == kPendingReturn) {  // keeps the value's taint; TOS goes with the locals
        emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(f.value_slot), line);
    }
    emitSetAction(f.action_slot, action, line);
    // The statement's own handler too: an error in the finally block is not
    // its catch block's.
    for (size_t i = current_->open_try_depths.size(); i > f.open_tries; i--) {
        emitOp(OpCode::OP_TRY_END, line);
    }
    emitWide(OpCode::OP_TRUNCATE, static_cast<uint32_t>(f.action_slot + 1), line);
    f.actions |= 1u << action;
    f.jumps.push_back(emitJump(OpCode::OP_JUMP, line));
}

void Compiler::emitYieldToPending(size_t context, PendingAction most, int line) {
    auto& f = current_->finallies[context];
    emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(f.action_slot), line);
    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(
        makeConstant(interpreter::NaabVal::makeInt(static_cast<int>(most)))), line);
    emitOp(OpCode::OP_LE, line);
    int counts = emitJump(OpCode::OP_JUMP_IF_TRUE, line);
    for (size_t i = current_->open_try_depths.size(); i > f.open_tries; i--) {
        emitOp(OpCode::OP_TRY_END, line);
    }
    emitWide(OpCode::OP_TRUNCATE, static_cast<uint32_t>(f.action_slot + 1), line);
    f.jumps.push_back(emitJump(OpCode::OP_JUMP, line));
    patchJump(counts);
    emitOp(OpCode::OP_POP, line);
}

void Compiler::visit(ast::IfExpr& node) {
    int line = node.getLocation().line;
    node.getCondition()->accept(*this);
    // The condition decides the value (Bundle 12: conditions count). Its taint
    // is saved here and laid over the branch's result at the end.
    emitCondTaint(0, line);
    int else_jump = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
    emitOp(OpCode::OP_POP, line); // pop condition (true path)
    node.getThenExpr()->accept(*this);
    int end_jump = emitJump(OpCode::OP_JUMP, line);
    patchJump(else_jump);
    emitOp(OpCode::OP_POP, line); // pop condition (false path)
    node.getElseExpr()->accept(*this);
    patchJump(end_jump);
    emitCondTaint(2, line);
}

void Compiler::visit(ast::TryCatchExpr& node) {
    int line = node.getLocation().line;

    // OP_TRY_BEGIN [catch_offset]
    int try_begin = emitJump(OpCode::OP_TRY_BEGIN, line);

    // Try expression — leaves value on stack
    current_->open_try_depths.push_back(current_->scope_depth);
    node.getTryExpr()->accept(*this);
    current_->open_try_depths.pop_back();

    // OP_TRY_END — pop exception handler
    emitOp(OpCode::OP_TRY_END, line);

    // Jump over catch block
    int skip_catch = emitJump(OpCode::OP_JUMP, line);

    // Catch block — exception value is on stack (pushed by VM on throw)
    patchJump(try_begin);

    // Bind error to local so catch expression can reference it. The handler
    // pushes it where the stack stood at OP_TRY_BEGIN, above any temporaries
    // of the enclosing expression, so those get slots first (A118).
    const int temp_slots = reserveExprTempSlots();
    beginScope();
    addLocal(node.getErrorName());
    markInitialized();
    // Stack: [..., error_val(local)]

    // Catch expression — leaves value on stack
    node.getCatchExpr()->accept(*this);
    // Stack: [..., error_val(local), catch_result]

    // Move catch_result under the local, then endScope pops the local
    emitOp(OpCode::OP_SWAP, line);
    endScope();  // pops error_val local
    releaseExprTempSlots(temp_slots);
    // Stack: [..., catch_result]

    patchJump(skip_catch);
}

// Finding G fix: UseStatement is the block-loading form (use BLOCK-xyz).
// The old silent no-op caused confusing crashes later; throw at compile time instead.
// ModuleUseStmt (use math) is fully supported — see visit(ast::ModuleUseStmt&).
void Compiler::visit(ast::UseStatement& node) {
    std::string block_id = node.getBlockId();
    // File path imports — compile like ModuleUseStmt via OP_IMPORT
    if (block_id.find("./") == 0 || block_id.find("../") == 0) {
        int line = node.getLocation().line;
        int path_idx = makeConstant(interpreter::NaabVal::makeString(block_id));
        emitWide(OpCode::OP_IMPORT, static_cast<uint32_t>(path_idx), line);
        int name_idx = identifierConstant(node.getAlias());
        emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx), line);
        return;
    }
    // Block-loading syntax — not supported in VM
    throw std::runtime_error(
        "Compiler error: 'use BLOCK-...' block-loading syntax is not supported in VM mode.\n\n"
        "  For stdlib modules use:   use math\n"
        "  For file modules use:     use mymodule\n"
        "  For block-loading syntax: run with --tree-walk (not under an enforce govern.json)\n"
    );
}

void Compiler::visit(ast::FunctionDecl& node) {
    int line = node.getLocation().line;

    // Governance: function body quality checks (oversimplification, complexity floor, etc.)
    // During module loading the heuristic checks are skipped (expensive regex,
    // false violations); content checks and behavioral contracts run (A31).
    if (governance_ && governance_->isActive() && line > 0) {
        auto src = sourceForChecks();
        if (src) {
            if (line <= static_cast<int>(src->lines.size())) {
                std::string body_text =
                    source::declarationText(src->lines, line, node.getName());
                governance::ScopedCheckContext check_loc(source_file_, line);  // see visit(MainBlock)
                if (!skip_main_) {
                    // Main file: full governance checks (includes behavioral contracts)
                    std::string err = governance_->checkNaabFunctionBody(
                        node.getName(), body_text, line, source_file_,
                        static_cast<int>(node.getParams().size()));
                    if (!err.empty()) {
                        throw std::runtime_error(err);
                    }
                } else {
                    // Module loading: content checks and the contract, not the
                    // heuristics (imported_module mode, A31)
                    std::string err = governance_->checkNaabFunctionBody(
                        node.getName(), body_text, line, source_file_,
                        static_cast<int>(node.getParams().size()),
                        /*imported_module=*/true);
                    if (!err.empty()) {
                        throw std::runtime_error(err);
                    }
                }
                // Intent validation handled by preflight gate in main.cpp
            }
        }
    }

    // For local scope, declare before body so recursive self-references resolve
    bool is_local = (current_->scope_depth > 0);
    if (is_local) {
        addLocal(node.getName());
    }

    // Compile the function body into a new CompiledFunction
    const ast::Type declared_return = node.getReturnType();
    compileFunctionBody(node.getName(), node.getParams(), node.getBody(),
                        node.isAsync(), node.getLocation().line, &declared_return);

    // A top-level declaration of the entry program is what a shape's fn:
    // actor binds to (Bundle 23 PR 2): the function as compiled here, not
    // whatever the globals table later holds under its name.
    if (!is_local && !skip_main_ && current_ && current_->function &&
        current_->function->name == "<script>" && last_function_body_) {
        current_->function->entry_functions[node.getName()] = last_function_body_;
    }

    // The closure is now on the stack. Define it.
    if (!is_local) {
        int name_idx = identifierConstant(node.getName());
        emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx),
                 node.getLocation().line);
    } else {
        markInitialized();
    }
}

void Compiler::visit(ast::StructDecl& node) {
    int line = node.getLocation().line;
    // Store struct definition as a dict with __struct_name__ and field defaults
    std::unordered_map<std::string, interpreter::NaabVal> def;
    def["__struct_name__"] = interpreter::NaabVal::makeString(node.getName());
    // Store field names as a list for validation
    std::vector<interpreter::NaabVal> field_names;
    auto& field_types = struct_field_types_[node.getName()];   // A310
    field_types.clear();
    for (auto& field : node.getFields()) {
        field_types.insert_or_assign(field.name, field.type);
        field_names.push_back(interpreter::NaabVal::makeString(field.name));
        def[field.name] = interpreter::NaabVal::makeNull(); // default
    }
    def["__fields__"] = interpreter::NaabVal::makeList(std::move(field_names));
    int idx = makeConstant(interpreter::NaabVal::makeDict(std::move(def)));
    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
    int name_idx = identifierConstant(node.getName());
    emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx), line);
}

void Compiler::visit(ast::EnumDecl& node) {
    int line = node.getLocation().line;
    // Build variant list for registry
    std::vector<std::pair<std::string, int>> variant_pairs;
    int next_val = 0;
    for (auto& v : node.getVariants()) {
        if (v.value.has_value()) next_val = v.value.value();
        variant_pairs.emplace_back(v.name, next_val);
        next_val++;
    }
    // Register enum and get ID for TAG_ENUM values
    uint16_t enum_id = interpreter::NaabVal::registerEnum(node.getName(), variant_pairs);
    // Store enum as a dict: variant_name -> TAG_ENUM value
    std::unordered_map<std::string, interpreter::NaabVal> variants;
    for (auto& [name, val] : variant_pairs) {
        variants[name] = interpreter::NaabVal::makeEnum(val, enum_id);
    }
    variants["__enum_name__"] = interpreter::NaabVal::makeString(node.getName());
    int idx = makeConstant(interpreter::NaabVal::makeDict(std::move(variants)));
    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
    int name_idx = identifierConstant(node.getName());
    emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx), line);
}

void Compiler::visit(ast::InterfaceDecl& node) {
    // Interfaces are parsed but not enforced at runtime (same as tree-walker)
    (void)node;
}

void Compiler::visit(ast::FunctionDeclStmt& node) {
    auto* decl = node.getDecl();
    int line = decl->getLocation().line;

    // Governance: function body quality checks (oversimplification, complexity floor, etc.)
    // During module loading the heuristic checks are skipped (expensive regex,
    // false violations); content checks and behavioral contracts run (A31).
    if (governance_ && governance_->isActive() && line > 0) {
        auto src = sourceForChecks();
        if (src) {
            if (line <= static_cast<int>(src->lines.size())) {
                std::string body_text =
                    source::declarationText(src->lines, line, decl->getName());
                governance::ScopedCheckContext check_loc(source_file_, line);  // see visit(MainBlock)
                if (!skip_main_) {
                    // Main file: full governance checks (includes behavioral contracts)
                    std::string err = governance_->checkNaabFunctionBody(
                        decl->getName(), body_text, line, source_file_,
                        static_cast<int>(decl->getParams().size()));
                    if (!err.empty()) {
                        throw std::runtime_error(err);
                    }
                } else {
                    // Module loading: content checks and the contract, not the
                    // heuristics (imported_module mode, A31)
                    std::string err = governance_->checkNaabFunctionBody(
                        decl->getName(), body_text, line, source_file_,
                        static_cast<int>(decl->getParams().size()),
                        /*imported_module=*/true);
                    if (!err.empty()) {
                        throw std::runtime_error(err);
                    }
                }
                // Intent validation handled by preflight gate in main.cpp
            }
        }
    }

    // Check if this function was pre-hoisted by CompoundStmt
    int existing = resolveLocal(current_, decl->getName());

    if (existing == -1) {
        // Not pre-hoisted: declare local BEFORE compiling body (self-recursion)
        addLocal(decl->getName());
        current_->locals.back().is_function = true;  // A244
    }

    const ast::Type declared_return = decl->getReturnType();
    compileFunctionBody(decl->getName(), decl->getParams(), decl->getBody(),
                        decl->isAsync(), line, &declared_return);

    if (existing != -1) {
        // Pre-hoisted: update the existing slot with the compiled closure
        emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(existing), line);
        emitOp(OpCode::OP_POP, line); // SET_LOCAL leaves value on stack
    } else {
        // The compiled closure is on the stack — it occupies the local slot
        markInitialized();
    }
}

void Compiler::visit(ast::StructDeclStmt& node) {
    auto* decl = node.getDecl();
    int line = decl->getLocation().line;
    // Build struct definition dict
    std::unordered_map<std::string, interpreter::NaabVal> def;
    def["__struct_name__"] = interpreter::NaabVal::makeString(decl->getName());
    std::vector<interpreter::NaabVal> field_names;
    auto& field_types = struct_field_types_[decl->getName()];   // A310
    field_types.clear();
    for (auto& field : decl->getFields()) {
        field_types.insert_or_assign(field.name, field.type);
        field_names.push_back(interpreter::NaabVal::makeString(field.name));
        def[field.name] = interpreter::NaabVal::makeNull();
    }
    def["__fields__"] = interpreter::NaabVal::makeList(std::move(field_names));
    int idx = makeConstant(interpreter::NaabVal::makeDict(std::move(def)));
    emitWide(OpCode::OP_CONST, static_cast<uint32_t>(idx), line);
    // Define as local in current scope
    addLocal(decl->getName());
    markInitialized();
}

void Compiler::visit(ast::RuntimeDeclStmt& node) {
    int line = node.getLocation().line;
    // Push runtime name and language as constants
    int name_idx = makeConstant(interpreter::NaabVal::makeString(node.getName()));
    if (namesPython(node.getLanguage())) uses_python_ = true;
    int lang_idx = makeConstant(interpreter::NaabVal::makeString(node.getLanguage()));
    // Encode: name_idx in upper 12 bits, lang_idx in lower 12 bits
    uint32_t packed = ((static_cast<uint32_t>(name_idx) & 0xFFF) << 12) |
                      (static_cast<uint32_t>(lang_idx) & 0xFFF);
    emitWide(OpCode::OP_RUNTIME_START, packed, line);
}

void Compiler::visit(ast::DestructureStmt& node) {
    int line = node.getLocation().line;
    node.getInit()->accept(*this);  // push the source value

    // Reserve source as a hidden local so we can reference it by slot index
    addLocal(" __destr_src__");
    markInitialized();
    int source_slot = static_cast<int>(current_->locals.size()) - 1;

    auto& names = node.getNames();
    int rest_index = node.getRestIndex();

    if (node.getDestructureKind() == ast::DestructureStmt::Kind::Array) {
        for (size_t i = 0; i < names.size(); i++) {
            // Load source from its local slot
            emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(source_slot), line);

            if (static_cast<int>(i) == rest_index) {
                // Rest element: arr.slice(i)
                emitWide(OpCode::OP_CONST, makeConstant(
                    interpreter::NaabVal::makeInt(static_cast<int>(i))), line);
                uint32_t slice_idx = static_cast<uint32_t>(identifierConstant("slice"));
                uint32_t method_arg = (slice_idx << 8) | 1;
                emitWide(OpCode::OP_CALL_METHOD, method_arg, line);
            } else {
                emitWide(OpCode::OP_CONST, makeConstant(
                    interpreter::NaabVal::makeInt(static_cast<int>(i))), line);
                emitOp(OpCode::OP_GET_INDEX, line);
            }
            addLocal(names[i]);
            markInitialized();
            current_->locals.back().is_const = node.isConst();  // A246
        }
    } else {
        // Dict destructuring: let {x, y} = expr
        // Use "get" method so missing keys return null instead of throwing
        for (auto& name : names) {
            emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(source_slot), line);
            emitWide(OpCode::OP_CONST, makeConstant(
                interpreter::NaabVal::makeString(name)), line);
            uint32_t get_idx = static_cast<uint32_t>(identifierConstant("get"));
            uint32_t method_arg = (get_idx << 8) | 1;
            emitWide(OpCode::OP_CALL_METHOD, method_arg, line);
            addLocal(name);
            markInitialized();
            current_->locals.back().is_const = node.isConst();  // A246
        }
    }
    // Hidden local stays on stack — cleaned up when scope ends
}

void Compiler::visit(ast::ForStmt& node) {
    int line = node.getLocation().line;

    // A66 (decision 17): a plain `for x in a..b` counts instead of building
    // the list (an index or destructuring keeps the list path below).
    if (auto* range = dynamic_cast<ast::RangeExpr*>(node.getIter());
        range && !node.isDestructuring() && !node.hasIndex()) {
        range->getStart()->accept(*this);
        if (governance_ && governance_->isActive() && exprContainsTaint(range->getStart())) {
            emitOp(OpCode::OP_GOV_TAINT_MARK, line);
        }
        {
            TempHold hold(current_->expr_temps, 1);  // the start
            range->getEnd()->accept(*this);
            if (governance_ && governance_->isActive() && exprContainsTaint(range->getEnd())) {
                emitOp(OpCode::OP_GOV_TAINT_MARK, line);
            }
        }
        emitWide(OpCode::OP_RANGE_ITER, range->isInclusive() ? 1u : 0u, line);
        addLocal("__iter_list__");   // the bound
        markInitialized();
        addLocal("__iter_idx__");    // the counter
        markInitialized();

        int loop_start = currentChunk().codeSize();
        current_->loops.push_back({loop_start, {}, current_->scope_depth});
        const uint32_t incl_bit = range->isInclusive() ? (1u << 23) : 0u;
        int next_offset = currentChunk().codeSize();
        currentChunk().emit(encodeWide(OpCode::OP_RANGE_NEXT, incl_bit), line);

        beginScope();
        addLocal(node.getVar());
        markInitialized();
        node.getBody()->accept(*this);
        endScope();
        emitLoop(loop_start, line);

        int after_loop = currentChunk().codeSize();
        int jump_dist = after_loop - next_offset - 1;
        currentChunk().code[next_offset] = encodeWide(OpCode::OP_RANGE_NEXT,
            incl_bit | (static_cast<uint32_t>(jump_dist) & 0x7FFFFFu));
        auto& loop = current_->loops.back();
        for (int offset : loop.break_jumps) patchJump(offset);
        current_->loops.pop_back();
        emitOp(OpCode::OP_POP, line);
        emitOp(OpCode::OP_POP, line);
        popLocal();   // __iter_idx__
        popLocal();   // __iter_list__
        return;
    }

    // Compile the iterable and convert to iterator state (list + index on stack)
    node.getIter()->accept(*this);
    // Pre-flight: if iterable expression is tainted, mark it so iterator elements inherit taint
    if (governance_ && governance_->isActive() && exprContainsTaint(node.getIter())) {
        emitOp(OpCode::OP_GOV_TAINT_MARK, line);
    }
    // arg: number of destructure vars (0 = no destructuring)
    // When > 0 and iterable is dict, OP_GET_ITER produces [key,value] pairs
    int destruct_vars = node.isDestructuring()
        ? static_cast<int>(node.getDestructureNames().size()) : 0;
    // Bit 23: flag that parens index form was used (for dict DX warning)
    // Lower 16 bits: destructure var count
    uint32_t iter_flag = static_cast<uint32_t>(destruct_vars);
    if (node.hasIndex()) iter_flag |= 0x800000u;
    emitWide(OpCode::OP_GET_ITER, iter_flag, line);

    // The iterator state occupies 2 stack slots: [list, index]
    // Reserve as anonymous locals so the stack accounting is correct
    addLocal("__iter_list__");
    markInitialized();
    addLocal("__iter_idx__");
    markInitialized();

    int loop_start = currentChunk().codeSize();
    current_->loops.push_back({loop_start, {}, current_->scope_depth});

    // OP_ITER_NEXT: advance or jump if done
    // Encode: [vars:8][jump:16] — jump offset patched later
    int num_vars = node.isDestructuring()
        ? static_cast<int>(node.getDestructureNames().size()) : 0;
    // Emit placeholder — we'll patch the jump offset
    int iter_next_offset = currentChunk().codeSize();
    uint32_t iter_arg = (static_cast<uint32_t>(num_vars) << 16) | 0; // jump=0 placeholder
    currentChunk().emit(encodeWide(OpCode::OP_ITER_NEXT, iter_arg), line);

    // Now the loop variable(s) are on the stack as locals
    beginScope();

    if (node.isDestructuring()) {
        for (auto& name : node.getDestructureNames()) {
            addLocal(name);
            markInitialized();
        }
    } else {
        addLocal(node.getVar());
        markInitialized();
    }

    // U2: If index variable requested, push current index (idx - 1, since ITER_NEXT already incremented)
    if (node.hasIndex()) {
        int idx_slot = resolveLocal(current_, "__iter_idx__");
        emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(idx_slot), line);
        emitOp(OpCode::OP_CONST, line);
        int one_idx = makeConstant(interpreter::NaabVal::makeInt(1));
        currentChunk().code.back() = encodeWide(OpCode::OP_CONST, static_cast<uint32_t>(one_idx));
        emitOp(OpCode::OP_SUB, line);
        addLocal(node.getIndexVar());
        markInitialized();
    }

    // Compile body
    node.getBody()->accept(*this);
    endScope(); // pops loop variables

    // Jump back to loop start
    emitLoop(loop_start, line);

    // Patch the OP_ITER_NEXT jump to here (past the loop)
    int after_loop = currentChunk().codeSize();
    int jump_dist = after_loop - iter_next_offset - 1;
    // Re-encode the instruction with the correct jump offset
    uint32_t patched_arg = (static_cast<uint32_t>(num_vars) << 16) |
                           (static_cast<uint32_t>(jump_dist) & 0xFFFF);
    currentChunk().code[iter_next_offset] = encodeWide(OpCode::OP_ITER_NEXT, patched_arg);

    // Patch all breaks to here (before iterator cleanup, since break already popped body locals)
    auto& loop = current_->loops.back();
    for (int offset : loop.break_jumps) {
        patchJump(offset);
    }
    current_->loops.pop_back();

    // Pop iterator state (list + index)
    emitOp(OpCode::OP_POP, line);
    emitOp(OpCode::OP_POP, line);
    // Remove the anonymous iterator locals
    popLocal(); // __iter_idx__
    popLocal(); // __iter_list__
}

void Compiler::visit(ast::ImportStmt& node) {
    int line = node.getLocation().line;
    // For file imports: store module path as constant, emit OP_IMPORT
    int path_idx = identifierConstant(node.getModulePath());
    emitWide(OpCode::OP_IMPORT, static_cast<uint32_t>(path_idx), line);

    if (node.isWildcard()) {
        // import * from "module" — import all names
        if (!node.getWildcardAlias().empty()) {
            int alias_idx = identifierConstant(node.getWildcardAlias());
            emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(alias_idx), line);
        } else {
            emitWide(OpCode::OP_IMPORT_WILDCARD, static_cast<uint32_t>(path_idx), line);
        }
    } else {
        // Named imports — module dict stays on stack, each OP_IMPORT_NAME
        // extracts a value without removing the module
        for (auto& item : node.getItems()) {
            int name_idx = identifierConstant(item.name);
            emitWide(OpCode::OP_IMPORT_NAME, static_cast<uint32_t>(name_idx), line);
            std::string bind_name = item.alias.empty() ? item.name : item.alias;
            int bind_idx = identifierConstant(bind_name);
            emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(bind_idx), line);
        }
        // Pop the module dict after all names extracted
        emitOp(OpCode::OP_POP, line);
    }
}

void Compiler::visit(ast::ExportStmt& node) {
    // Compile the inner declaration and record the exported name
    switch (node.getKind()) {
        case ast::ExportStmt::ExportKind::Function:
            if (node.getFunctionDecl()) {
                exported_names_.insert(node.getFunctionDecl()->getName());
                node.getFunctionDecl()->accept(*this);
            }
            break;
        case ast::ExportStmt::ExportKind::Variable:
            if (node.getVarDecl()) {
                exported_names_.insert(node.getVarDecl()->getName());
                node.getVarDecl()->accept(*this);
            }
            break;
        case ast::ExportStmt::ExportKind::Struct:
            if (node.getStructDecl()) {
                exported_names_.insert(node.getStructDecl()->getName());
                node.getStructDecl()->accept(*this);
            }
            break;
        case ast::ExportStmt::ExportKind::Enum:
            if (node.getEnumDecl()) {
                exported_names_.insert(node.getEnumDecl()->getName());
                node.getEnumDecl()->accept(*this);
            }
            break;
        case ast::ExportStmt::ExportKind::DefaultExpr:
            if (node.getExpr()) {
                exported_names_.insert("default");
                node.getExpr()->accept(*this);
                int name_idx = identifierConstant("default");
                emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx),
                         node.getLocation().line);
            }
            break;
    }
}

void Compiler::visit(ast::TryStmt& node) {
    int line = node.getLocation().line;
    const bool has_finally = node.hasFinally() && node.getFinallyBody();

    // A351: where a return, break, continue or error that leaves the statement
    // is kept while the finally block runs. No program can name the slots.
    if (has_finally) {
        beginScope();
        CompilerState::FinallyContext f;
        f.open_tries = current_->open_try_depths.size();
        f.loops = current_->loops.size();
        emitOp(OpCode::OP_NULL, line);
        f.value_slot = addLocal(" __finally_value__");
        markInitialized();
        emitWide(OpCode::OP_CONST, static_cast<uint32_t>(
            makeConstant(interpreter::NaabVal::makeInt(static_cast<int>(kPendingNone)))), line);
        f.action_slot = addLocal(" __finally_action__");
        markInitialized();
        current_->finallies.push_back(std::move(f));
    }

    // OP_TRY_BEGIN [catch_offset] — jump to catch on exception
    int try_begin = emitJump(OpCode::OP_TRY_BEGIN, line);

    // Compile try body
    current_->open_try_depths.push_back(current_->scope_depth);
    beginScope();
    node.getTryBody()->accept(*this);
    endScope();
    current_->open_try_depths.pop_back();

    // OP_TRY_END — pop the exception handler
    emitOp(OpCode::OP_TRY_END, line);

    // Jump over catch block
    int skip_catch = emitJump(OpCode::OP_JUMP, line);

    // Patch try_begin to jump here (catch block)
    patchJump(try_begin);

    int catch_error = -1;  // where an error in the catch block goes (A351)
    if (node.getCatchClause()) {
        beginScope();
        // The exception value is on the stack (pushed by VM on throw)
        addLocal(node.getCatchClause()->error_name);
        markInitialized();
        if (has_finally) {
            catch_error = emitJump(OpCode::OP_FINALLY_BEGIN, line);
            current_->open_try_depths.push_back(current_->scope_depth);
        }
        node.getCatchClause()->body->accept(*this);
        if (has_finally) {
            current_->open_try_depths.pop_back();
            emitOp(OpCode::OP_TRY_END, line);
        }
        endScope();
    }

    patchJump(skip_catch);
    if (!has_finally) return;

    const size_t idx = current_->finallies.size() - 1;
    if (catch_error >= 0) {
        int over = emitJump(OpCode::OP_JUMP, line);
        patchJump(catch_error);
        auto& f = current_->finallies[idx];
        emitSetAction(f.action_slot, kPendingError, line);
        emitWide(OpCode::OP_TRUNCATE, static_cast<uint32_t>(f.action_slot + 1), line);
        f.actions |= 1u << kPendingError;
        patchJump(over);
    }

    // The finally block: every way out of the try and catch blocks comes here,
    // with the stack as it was when the statement began plus the two slots.
    for (int jump : current_->finallies[idx].jumps) patchJump(jump);
    current_->finallies[idx].jumps.clear();
    current_->finallies[idx].running = true;
    beginScope();
    node.getFinallyBody()->accept(*this);
    endScope();
    for (int jump : current_->finallies[idx].jumps) patchJump(jump);
    const CompilerState::FinallyContext f = std::move(current_->finallies[idx]);
    current_->finallies.pop_back();

    // Go on with what was under way. An enclosing finally block is next.
    for (PendingAction action : {kPendingBreak, kPendingContinue, kPendingReturn,
                                 kPendingReturnNull, kPendingError}) {
        if (!(f.actions & (1u << action))) continue;
        emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(f.action_slot), line);
        emitWide(OpCode::OP_CONST, static_cast<uint32_t>(
            makeConstant(interpreter::NaabVal::makeInt(static_cast<int>(action)))), line);
        emitOp(OpCode::OP_EQ, line);
        int next = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
        emitOp(OpCode::OP_POP, line);
        switch (action) {
            case kPendingBreak:      emitLoopExit(/*is_break=*/true, line); break;
            case kPendingContinue:   emitLoopExit(/*is_break=*/false, line); break;
            case kPendingReturn:
                emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(f.value_slot), line);
                emitReturn(/*has_value=*/true, line);
                break;
            case kPendingReturnNull: emitReturn(/*has_value=*/false, line); break;
            case kPendingError:      emitOp(OpCode::OP_FINALLY_END, line); break;
            case kPendingNone:       break;
        }
        patchJump(next);
        emitOp(OpCode::OP_POP, line);
    }
    endScope();
}

void Compiler::visit(ast::ThrowStmt& node) {
    int line = node.getLocation().line;
    node.getExpr()->accept(*this);
    emitOp(OpCode::OP_THROW, line);
}

void Compiler::visit(ast::ThrowExpr& node) {
    int line = node.getLocation().line;
    node.getExpr()->accept(*this);
    emitOp(OpCode::OP_THROW, line);
}

void Compiler::visit(ast::ModuleUseStmt& node) {
    int line = node.getLocation().line;
    std::string module_path = node.getModulePath();
    // Match tree-walker: without alias, use last component of dotted path
    // "modules.identity" -> "identity", "math" -> "math"
    std::string bind_name;
    if (node.hasAlias()) {
        bind_name = node.getAlias();
    } else {
        bind_name = module_path;
        auto last_dot = module_path.find_last_of('.');
        if (last_dot != std::string::npos) {
            bind_name = module_path.substr(last_dot + 1);
        }
    }

    // Check if it's a known stdlib module name (prelude modules)
    static const std::unordered_set<std::string> stdlib_modules = {
        "io", "json", "http", "collections", "string", "array", "math",
        "time", "env", "csv", "regex", "crypto", "file", "debug",
        "bolo", "path", "dict", "log", "uuid", "validate", "process",
        "agent", "codegen", "governance", "orchestra"
    };
    if (stdlib_modules.count(module_path)) {
        // Stdlib module: emit marker string
        std::string marker = "__stdlib_module__:" + module_path;
        stdlib_bindings_[bind_name] = module_path;
        int marker_idx = makeConstant(interpreter::NaabVal::makeString(marker));
        emitWide(OpCode::OP_CONST, static_cast<uint32_t>(marker_idx), line);
        int name_idx = identifierConstant(bind_name);
        emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx), line);
    } else if (module_path.find("BLOCK-") == 0) {
        // Block import: blocks are pre-loaded by main.cpp via setGlobal()
        // No codegen needed — the global is already set before execution
    } else {
        // File-based module: use OP_IMPORT to load the .naab file
        // Convert dot notation to path: "foo.bar" -> "foo/bar"
        std::string file_path = module_path;
        for (auto& c : file_path) {
            if (c == '.') c = '/';
        }
        int path_idx = makeConstant(interpreter::NaabVal::makeString(file_path));
        emitWide(OpCode::OP_IMPORT, static_cast<uint32_t>(path_idx), line);
        // Define the module dict as a global with the bind name
        int name_idx = identifierConstant(bind_name);
        emitWide(OpCode::OP_DEFINE_GLOBAL, static_cast<uint32_t>(name_idx), line);
    }
}

void Compiler::visit(ast::CallExpr& node) {
    int line = node.getLocation().line;

    // Check for method call pattern: obj.method(args)
    if (auto* member = dynamic_cast<ast::MemberExpr*>(node.getCallee())) {
        if (member->isOptional()) {
            // Optional chaining method call: obj?.method(args)
            // If obj is null, skip the entire call and push null
            member->getObject()->accept(*this);
            emitOp(OpCode::OP_DUP, line);
            int skip_call = emitJump(OpCode::OP_JUMP_IF_NULL, line);
            emitOp(OpCode::OP_POP, line); // pop dup (not null)
            // Compile args (the object, then each argument, beneath the next)
            {
                TempHold hold(current_->expr_temps, 1);
                for (auto& arg : node.getArgs()) {
                    arg->accept(*this);
                    emitStaticTaintMark(arg.get(), line);
                    hold.add();
                }
            }
            // Emit method call
            int name_idx = identifierConstant(member->getMember());
            uint32_t packed = (static_cast<uint32_t>(name_idx) << 8) |
                              (static_cast<uint32_t>(node.getArgs().size()) & 0xFF);
            recordCallName(member);
            emitWide(OpCode::OP_CALL_METHOD, packed, line);
            int end = emitJump(OpCode::OP_JUMP, line);
            // Null path: OP_JUMP_IF_NULL consumed the dup when it jumped, so
            // the original null is the only value left and is the result.
            // Popping here removed it too (tests/vm/test_optional_chaining.sh).
            patchJump(skip_call);
            patchJump(end);
            return;
        }
        // debug.is_tainted("x"), x a local or an upvalue (F35): the answer is
        // the VALUE's taint. The runtime call looks the name up in the
        // engine's run-wide taint set, where the VM records only globals, so
        // it answered false for every tainted local (an unsafe answer: a
        // program guarding on it never refused). A computed name, or a name
        // that is a global or nothing, keeps the runtime call.
        if (auto* obj = dynamic_cast<ast::IdentifierExpr*>(member->getObject())) {
            auto b = stdlib_bindings_.find(obj->getName());
            if (b != stdlib_bindings_.end() && b->second == "debug" &&
                member->getMember() == "is_tainted" && node.getArgs().size() == 1 &&
                resolveLocal(current_, obj->getName()) == -1 &&
                resolveUpvalue(current_, obj->getName()) == -1) {
                auto* lit = dynamic_cast<ast::LiteralExpr*>(node.getArgs()[0].get());
                if (lit && lit->getLiteralKind() == ast::LiteralKind::String &&
                    lit->getValue().find("${") == std::string::npos) {
                    const std::string& var = lit->getValue();
                    if (resolveLocal(current_, var) != -1 || resolveUpvalue(current_, var) != -1) {
                        emitGetVariable(var, line);
                        emitOp(OpCode::OP_TAINT_OF, line);
                        return;
                    }
                }
            }
        }
        // Compile the object
        member->getObject()->accept(*this);
        // Compile arguments (the object, then each argument, beneath the next)
        {
            TempHold hold(current_->expr_temps, 1);
            for (auto& arg : node.getArgs()) {
                arg->accept(*this);
                emitStaticTaintMark(arg.get(), line);
                hold.add();
            }
        }
        // Emit OP_CALL_METHOD with method name and argc
        int name_idx = identifierConstant(member->getMember());
        uint32_t packed = (static_cast<uint32_t>(name_idx) << 8) |
                          (static_cast<uint32_t>(node.getArgs().size()) & 0xFF);
        recordCallName(member);
        emitWide(OpCode::OP_CALL_METHOD, packed, line);
        return;
    }

    // Normal function call: compile callee, then args, then OP_CALL
    node.getCallee()->accept(*this);
    {
        TempHold hold(current_->expr_temps, 1);  // the callee, then each argument
        for (auto& arg : node.getArgs()) {
            arg->accept(*this);
            emitStaticTaintMark(arg.get(), line);
            hold.add();
        }
    }
    recordCallName(node.getCallee());
    emit3(OpCode::OP_CALL, static_cast<uint8_t>(node.getArgs().size()), 0, 0, line);
}

// The name the next instruction -- a call -- is written by, for the sink check
// a call into a NAAb function makes (VM::checkNaabFunctionSink, F-33).
// calleeName() is the shared rule's, so the run and `naab-gov taint` judge the
// same text.
void Compiler::recordCallName(ast::Expr* callee) {
    std::string name = taint::calleeName(callee);
    if (!name.empty()) currentChunk().call_names[currentChunk().codeSize()] = std::move(name);
}

void Compiler::visit(ast::MemberExpr& node) {
    int line = node.getLocation().line;
    node.getObject()->accept(*this);
    if (node.isOptional()) {
        // Optional chaining: obj?.member → null if obj is null
        emitOp(OpCode::OP_DUP, line);
        int skip = emitJump(OpCode::OP_JUMP_IF_NULL, line);
        emitOp(OpCode::OP_POP, line); // pop dup (not null)
        int name_idx = identifierConstant(node.getMember());
        emitWide(OpCode::OP_GET_MEMBER, static_cast<uint32_t>(name_idx), line);
        int end = emitJump(OpCode::OP_JUMP, line);
        // Null path: OP_JUMP_IF_NULL consumed the dup when it jumped, so the
        // original null is the only value left and is the result. A POP here
        // removed it too, and the expression took the value below it
        // (tests/vm/test_optional_chaining.sh).
        patchJump(skip);
        patchJump(end);
    } else {
        int name_idx = identifierConstant(node.getMember());
        emitWide(OpCode::OP_GET_MEMBER, static_cast<uint32_t>(name_idx), line);
    }
}

void Compiler::visit(ast::DictExpr& node) {
    int line = node.getLocation().line;
    auto& entries = node.getEntries();
    {
        TempHold hold(current_->expr_temps);  // every earlier key and value
        for (auto& kv : entries) {
            kv.first->accept(*this);   // key
            hold.add();
            kv.second->accept(*this);  // value
            hold.add();
        }
    }
    emitWide(OpCode::OP_DICT, static_cast<uint32_t>(entries.size()), line);
}

void Compiler::visit(ast::ListExpr& node) {
    int line = node.getLocation().line;
    auto& elems = node.getElements();
    {
        TempHold hold(current_->expr_temps);  // every earlier element
        for (auto& elem : elems) {
            elem->accept(*this);
            hold.add();
        }
    }
    emitWide(OpCode::OP_LIST, static_cast<uint32_t>(elems.size()), line);
}

void Compiler::visit(ast::RangeExpr& node) {
    int line = node.getLocation().line;
    node.getStart()->accept(*this);
    {
        TempHold hold(current_->expr_temps, 1);  // the start
        node.getEnd()->accept(*this);
    }
    emitWide(OpCode::OP_RANGE, node.isInclusive() ? 1u : 0u, line);
}

void Compiler::visit(ast::StructLiteralExpr& node) {
    int line = node.getLocation().line;
    // Look up the struct definition — handle qualified names like "types.Vec2"
    std::string name = node.getStructName();
    auto dot = name.find('.');
    if (dot != std::string::npos) {
        // Qualified: emit GET for module, then GET_MEMBER for struct
        std::string mod = name.substr(0, dot);
        std::string member = name.substr(dot + 1);
        emitGetVariable(mod, line);
        int member_idx = identifierConstant(member);
        emitWide(OpCode::OP_GET_MEMBER, static_cast<uint32_t>(member_idx), line);
    } else {
        emitGetVariable(name, line);
    }
    // OP_STRUCT_NEW: clone the struct def dict as a new instance
    emitWide(OpCode::OP_STRUCT_NEW, 0, line);
    // Initialize fields (the instance is beneath each value)
    TempHold hold(current_->expr_temps, 1);
    // A310: a struct this file declares checks each field's declared type
    const std::unordered_map<std::string, ast::Type>* field_types = nullptr;
    if (dot == std::string::npos) {
        auto st = struct_field_types_.find(name);
        if (st != struct_field_types_.end()) field_types = &st->second;
    }
    for (auto& [field_name, expr] : node.getFieldInits()) {
        expr->accept(*this);
        if (field_types) {
            auto ft = field_types->find(field_name);
            if (ft != field_types->end()) emitTypeCheck(ft->second, field_name, name, true, line);
        }
        int field_idx = identifierConstant(field_name);
        emitWide(OpCode::OP_STRUCT_INIT_FIELD, static_cast<uint32_t>(field_idx), line);
    }
}

void Compiler::visit(ast::InlineCodeExpr& node) {
    int line = node.getLocation().line;
    // Store polyglot block info as a constant
    // At runtime, the VM dispatches to the appropriate language executor
    PolyglotBlockInfo info;
    info.language = node.getLanguage();
    if (namesPython(info.language)) uses_python_ = true;
    info.code = node.getCode();
    info.return_type = node.getReturnType();

    // Compile bound variables — push them on stack
    for (auto& var : node.getBoundVariables()) {
        emitGetVariable(var, line);
    }

    // Store the PolyglotBlockInfo in constants as a dict
    std::unordered_map<std::string, interpreter::NaabVal> block;
    block["__polyglot__"] = interpreter::NaabVal::makeBool(true);
    block["language"] = interpreter::NaabVal::makeString(info.language);
    block["code"] = interpreter::NaabVal::makeString(info.code);
    block["return_type"] = interpreter::NaabVal::makeString(info.return_type);
    // Store bound var names
    std::vector<interpreter::NaabVal> var_names;
    for (auto& v : node.getBoundVariables()) {
        var_names.push_back(interpreter::NaabVal::makeString(v));
    }
    block["bound_vars"] = interpreter::NaabVal::makeList(std::move(var_names));
    block["__line__"] = interpreter::NaabVal::makeInt(line);

    int info_idx = makeConstant(interpreter::NaabVal::makeDict(std::move(block)));
    uint32_t packed = (static_cast<uint32_t>(info_idx) << 8) |
                      (static_cast<uint32_t>(node.getBoundVariables().size()) & 0xFF);
    emitWide(OpCode::OP_POLYGLOT, packed, line);
}

void Compiler::visit(ast::LambdaExpr& node) {
    compileFunctionBody("<lambda>", node.getParams(), node.getBody(),
                        false, node.getLocation().line, &node.getReturnType());
    // Closure value is now on the stack
}

void Compiler::visit(ast::MatchExpr& node) {
    int line = node.getSubject()->getLocation().line;

    // Subject goes on stack as anonymous local, above any temporaries of the
    // enclosing expression, which get slots first (A118)
    node.getSubject()->accept(*this);
    const int temp_slots = reserveExprTempSlots();
    addLocal("__match_subject__");
    markInitialized();
    int subject_slot = static_cast<int>(current_->locals.size()) - 1;
    // The subject, each pattern compared with it and each guard decide which
    // arm's value the match takes (Bundle 12: conditions count).
    emitCondTaint(0, line);

    std::vector<int> end_jumps;

    for (auto& arm : node.getArms()) {
        if (arm.pattern == nullptr) {
            // Wildcard arm
            if (arm.guard) {
                // Guarded wildcard: _ if cond => body
                arm.guard->accept(*this);
                emitCondTaint(1, line);
                int no_guard = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
                emitOp(OpCode::OP_POP, line); // pop guard result (true)
                arm.body->accept(*this);
                end_jumps.push_back(emitJump(OpCode::OP_JUMP, line));
                patchJump(no_guard);
                emitOp(OpCode::OP_POP, line); // pop guard result (false)
            } else {
                // Unguarded wildcard: always matches
                arm.body->accept(*this);
                end_jumps.push_back(emitJump(OpCode::OP_JUMP, line));
            }
        } else {
            // Check if pattern is a variable binding (IdentifierExpr)
            auto* ident_pattern = dynamic_cast<ast::IdentifierExpr*>(arm.pattern.get());
            bool is_binding = ident_pattern != nullptr;  // any identifier is a binding

            // Check for array destructure pattern: [x, y] => ...
            auto* list_pattern = dynamic_cast<ast::ListExpr*>(arm.pattern.get());

            if (list_pattern) {
                // Array destructure pattern in match arm
                // Strategy: type check → length check → bind ALL elements as locals
                // → check literals → check guard → body
                // Each failure path cleans its own stack, jumps to next_arm.
                auto& elems = list_pattern->getElements();
                int num_elems = static_cast<int>(elems.size());

                // Type check: type(subject) == "array"
                int type_idx = identifierConstant("type");
                emitWide(OpCode::OP_GET_GLOBAL, static_cast<uint32_t>(type_idx), line);
                emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(subject_slot), line);
                emit3(OpCode::OP_CALL, 1, 0, 0, line);
                emitWide(OpCode::OP_CONST, makeConstant(
                    interpreter::NaabVal::makeString("array")), line);
                emitOp(OpCode::OP_EQ, line);
                int not_array = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
                emitOp(OpCode::OP_POP, line); // pop EQ true

                // Length check: subject.length() == num_elems
                emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(subject_slot), line);
                uint32_t len_idx = static_cast<uint32_t>(identifierConstant("length"));
                uint32_t len_packed = (len_idx << 8) | 0;
                emitWide(OpCode::OP_CALL_METHOD, len_packed, line);
                emitWide(OpCode::OP_CONST, makeConstant(
                    interpreter::NaabVal::makeInt(num_elems)), line);
                emitOp(OpCode::OP_EQ, line);
                int no_len_match = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
                emitOp(OpCode::OP_POP, line); // pop EQ true

                // Bind ALL elements as locals (even literals — check values after)
                int first_binding_slot = static_cast<int>(current_->locals.size());
                for (int i = 0; i < num_elems; i++) {
                    emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(subject_slot), line);
                    emitWide(OpCode::OP_CONST, makeConstant(
                        interpreter::NaabVal::makeInt(i)), line);
                    emitOp(OpCode::OP_GET_INDEX, line);

                    auto* elem_ident = dynamic_cast<ast::IdentifierExpr*>(elems[i].get());
                    std::string name = elem_ident ? elem_ident->getName()
                        : (" __match_elem_" + std::to_string(i) + "__");
                    addLocal(name);
                    markInitialized();
                }

                // Check literal values by comparing bound locals
                std::vector<int> check_fail_jumps;
                for (int i = 0; i < num_elems; i++) {
                    auto* elem_lit = dynamic_cast<ast::LiteralExpr*>(elems[i].get());
                    if (elem_lit) {
                        emitWide(OpCode::OP_GET_LOCAL,
                            static_cast<uint32_t>(first_binding_slot + i), line);
                        elems[i]->accept(*this);  // a literal: it declares no local
                        emitOp(OpCode::OP_EQ, line);
                        emitCondTaint(1, line);
                        check_fail_jumps.push_back(
                            emitJump(OpCode::OP_JUMP_IF_FALSE, line));
                        emitOp(OpCode::OP_POP, line); // pop EQ true
                    }
                }

                // Guard check
                if (arm.guard) {
                    arm.guard->accept(*this);
                    emitCondTaint(1, line);
                    check_fail_jumps.push_back(
                        emitJump(OpCode::OP_JUMP_IF_FALSE, line));
                    emitOp(OpCode::OP_POP, line); // pop guard true
                }

                // Compile body — result goes on stack above bindings
                arm.body->accept(*this);

                // Match path cleanup: store result in first binding slot, pop rest
                if (num_elems > 0) {
                    emitWide(OpCode::OP_SET_LOCAL,
                        static_cast<uint32_t>(first_binding_slot), line);
                    for (int i = 0; i < num_elems; i++) {
                        emitOp(OpCode::OP_POP, line);
                    }
                }
                end_jumps.push_back(emitJump(OpCode::OP_JUMP, line));

                // == Failure paths (each cleans its own stack, jumps to next_arm) ==

                // Literal/guard failure: pop false + all bindings
                int skip_check_fail = -1;
                if (!check_fail_jumps.empty()) {
                    for (int j : check_fail_jumps) patchJump(j);
                    emitOp(OpCode::OP_POP, line); // pop EQ/guard false
                    for (int i = 0; i < num_elems; i++) {
                        emitOp(OpCode::OP_POP, line); // pop bindings
                    }
                    skip_check_fail = emitJump(OpCode::OP_JUMP, line);
                }

                // Length check failure: pop false (no bindings exist)
                patchJump(no_len_match);
                emitOp(OpCode::OP_POP, line); // pop EQ false
                int skip_len_fail = emitJump(OpCode::OP_JUMP, line);

                // Type check failure: pop false (no bindings exist)
                patchJump(not_array);
                emitOp(OpCode::OP_POP, line); // pop EQ false

                // next_arm: all failure paths converge here
                if (skip_check_fail != -1) patchJump(skip_check_fail);
                patchJump(skip_len_fail);

                // Compile-time: remove all bindings from compiler locals (once)
                for (int i = 0; i < num_elems; i++) {
                    popLocal();
                }
            } else if (is_binding) {
                // Variable binding: bind subject to name, then optionally check guard
                emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(subject_slot), line);
                addLocal(ident_pattern->getName());
                markInitialized();

                if (arm.guard) {
                    arm.guard->accept(*this);
                    emitCondTaint(1, line);
                    int no_guard = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
                    emitOp(OpCode::OP_POP, line); // pop guard result (true)

                    arm.body->accept(*this);
                    // Stack: [..., binding_var, result]
                    int binding_slot = static_cast<int>(current_->locals.size()) - 1;
                    emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(binding_slot), line);
                    emitOp(OpCode::OP_POP, line);
                    end_jumps.push_back(emitJump(OpCode::OP_JUMP, line));

                    patchJump(no_guard);
                    emitOp(OpCode::OP_POP, line); // pop guard result (false)
                    emitOp(OpCode::OP_POP, line); // pop binding variable
                } else {
                    // No guard — always matches (catch-all binding)
                    arm.body->accept(*this);
                    // Stack: [..., binding_var, result]
                    int binding_slot = static_cast<int>(current_->locals.size()) - 1;
                    emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(binding_slot), line);
                    emitOp(OpCode::OP_POP, line);
                    end_jumps.push_back(emitJump(OpCode::OP_JUMP, line));
                }

                // Single compile-time cleanup of binding local
                popLocal();
            } else {
                // Compare subject == pattern
                emitWide(OpCode::OP_GET_LOCAL, static_cast<uint32_t>(subject_slot), line);
                {
                    TempHold hold(current_->expr_temps, 1);  // the subject's copy
                    arm.pattern->accept(*this);
                }
                emitOp(OpCode::OP_EQ, line);
                emitCondTaint(1, line);

                if (arm.guard) {
                    int no_match = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
                    emitOp(OpCode::OP_POP, line); // pop EQ result (true)
                    arm.guard->accept(*this);
                    emitCondTaint(1, line);
                    int no_guard = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
                    emitOp(OpCode::OP_POP, line); // pop guard result (true)
                    arm.body->accept(*this);
                    end_jumps.push_back(emitJump(OpCode::OP_JUMP, line));
                    patchJump(no_guard);
                    emitOp(OpCode::OP_POP, line); // pop guard result (false)
                    patchJump(no_match);
                    emitOp(OpCode::OP_POP, line); // pop EQ result (false)
                } else {
                    int no_match = emitJump(OpCode::OP_JUMP_IF_FALSE, line);
                    emitOp(OpCode::OP_POP, line); // pop EQ result (true)
                    arm.body->accept(*this);
                    end_jumps.push_back(emitJump(OpCode::OP_JUMP, line));
                    patchJump(no_match);
                    emitOp(OpCode::OP_POP, line); // pop EQ result (false)
                }
            }
        }
    }

    // Check if any arm is an unguarded wildcard (guaranteed catch-all).
    // A guarded wildcard (_ if cond) might not match, so it doesn't count.
    // An unguarded binding pattern (x => ...) without guard also always matches.
    bool has_catch_all = false;
    for (auto& arm : node.getArms()) {
        if (arm.pattern == nullptr && !arm.guard) {
            has_catch_all = true; break;
        }
        // Bare identifier without guard is also a catch-all (binds and always matches)
        if (arm.pattern && !arm.guard) {
            if (dynamic_cast<ast::IdentifierExpr*>(arm.pattern.get())) {
                has_catch_all = true; break;
            }
        }
    }

    if (!has_catch_all) {
        // No wildcard arm: if we reach here, no arm matched → throw
        int err_idx = makeConstant(interpreter::NaabVal::makeString(
            "Match error: no pattern matched the value"));
        emitWide(OpCode::OP_CONST, static_cast<uint32_t>(err_idx), line);
        emitOp(OpCode::OP_THROW, line);
    }

    for (int j : end_jumps) {
        patchJump(j);
    }

    // Stack: [..., subject@N, result@N+1]
    // Copy result into subject slot, then pop the duplicate
    emitWide(OpCode::OP_SET_LOCAL, static_cast<uint32_t>(subject_slot), line);
    emitOp(OpCode::OP_POP, line);
    // Stack: [..., result@N] — subject slot now holds the match result
    emitCondTaint(2, line);
    popLocal();
    releaseExprTempSlots(temp_slots);
}

void Compiler::visit(ast::AwaitExpr& node) {
    int line = node.getLocation().line;
    node.getExpr()->accept(*this);
    emitOp(OpCode::OP_AWAIT, line);
}

void Compiler::visit(ast::YieldExpr& node) {
    int line = node.getLocation().line;
    node.getExpr()->accept(*this);
    emitOp(OpCode::OP_YIELD, line);
}

// ============================================================================
// Pre-flight compile-time taint analysis
// The rule is naab/taint_rule.h, shared with the tree-walker (Bundle 12); this
// adapter supplies what the compiler knows: the names marked tainted so far,
// sources, sanitizers, and functions compiled to return tainted data. It adds
// what the runtime taint stack cannot see -- conditions (an if-condition, a
// match subject) and a callee that is a source -- wherever the compiler asks:
// a declaration, an assignment, a call argument, a returned value.
// ============================================================================

bool Compiler::exprContainsTaint(ast::Expr* expr) {
    if (!expr || !governance_ || !governance_->isActive()) return false;
    struct Hooks : taint::RuleHooks {
        Compiler& c;
        explicit Hooks(Compiler& comp) : c(comp) {}
        bool nameTainted(const std::string& name) override { return c.tainted_vars_.count(name) > 0; }
        taint::CallVerdict call(ast::CallExpr& call) override {
            const std::string name = taint::calleeName(call.getCallee());
            if (name.empty()) return taint::CallVerdict::Undecided;
            if (c.governance_->isTaintSource(name)) return taint::CallVerdict::Tainted;
            if (c.governance_->isSanitizer(name)) return taint::CallVerdict::Clean;
            if (dynamic_cast<ast::IdentifierExpr*>(call.getCallee()) &&
                c.tainted_functions_.count(name) > 0)
                return taint::CallVerdict::Tainted;
            return taint::CallVerdict::Undecided;
        }
    } hooks(*this);
    return taint::expressionTainted(expr, hooks);
}

// A value the static rule finds tainted is marked where it is produced, so the
// runtime taint stack carries it into the call or return it feeds.
void Compiler::emitCondTaint(uint32_t mode, int line) {
    if (governance_ && governance_->taintTrackingEnabled())
        emitWide(OpCode::OP_COND_TAINT, mode, line);
}

void Compiler::emitStaticTaintMark(ast::Expr* expr, int line) {
    if (governance_ && governance_->isActive() && exprContainsTaint(expr))
        emitOp(OpCode::OP_GOV_TAINT_MARK, line);
}

} // namespace vm
} // namespace naab
