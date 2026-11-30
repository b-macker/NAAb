#pragma once
// A244: a declared function's name cannot be reassigned, on either engine;
// A246: nor can a name declared with `const`.
//
// `run_tests = fake` used to replace the binding `fn run_tests` declared, so
// every later call of the name ran another function -- one with none of the
// declared function's contract clauses, function-scope capabilities or golden
// tests, which are attached to the declaration, not to the name. The VM
// compiler refuses the assignment wherever it sees the target, and both
// engines refuse it at run time when the binding holds the declared function
// of the same name. One message for every site.
#include <string>

namespace naab::lang {

inline std::string functionRebindError(const std::string& name) {
    return "Assignment error: '" + name + "' is a declared function and cannot be reassigned\n\n"
           "  A function's name always refers to its declaration, so every call of it\n"
           "  runs the code that was declared.\n\n"
           "  Help:\n"
           "  - Keep a choice between functions in a variable of its own\n\n"
           "  Example:\n"
           "    x Wrong: " + name + " = other_fn\n"
           "    v Right: let chosen = other_fn\n";
}

// A246: a name declared with `const` is bound once. The binding cannot be
// assigned again -- on either engine, by the code that declared it, a closure,
// another module's code, or an importer. What it holds is not frozen: a list
// or dict a constant holds can still be changed through an index or a member
// store, as in JavaScript.
inline std::string constRebindError(const std::string& name) {
    return "Assignment error: '" + name + "' is a constant and cannot be reassigned\n\n"
           "  It was declared with 'const', which binds a name once.\n\n"
           "  Help:\n"
           "  - Declare it with 'let' if it is meant to change\n"
           "  - Or keep the new value in a variable of its own\n\n"
           "  Example:\n"
           "    x Wrong: const " + name + " = 1  then  " + name + " = 2\n"
           "    v Right: let " + name + " = 1  then  " + name + " = 2\n";
}

inline std::string constWithoutValueError(const std::string& name) {
    return "'const " + name + "' needs a value: a constant cannot be assigned later.\n\n"
           "  Help:\n"
           "  - Give it its value where it is declared\n\n"
           "  Example:\n"
           "    x Wrong: const " + name + "\n"
           "    v Right: const " + name + " = 10\n";
}

// A declared function's own name, as the engines record it. Lambdas are named
// "<lambda>" (VM) and "__lambda_N" (tree-walker), which no identifier equals,
// so a variable holding any function, a lambda included, is never matched.
inline bool holdsDeclarationOf(const std::string& function_name, const std::string& binding) {
    return !function_name.empty() && function_name == binding;
}

}  // namespace naab::lang
