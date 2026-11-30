#pragma once
// A244: a declared function's name cannot be reassigned, on either engine.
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

// A declared function's own name, as the engines record it. Lambdas are named
// "<lambda>" (VM) and "__lambda_N" (tree-walker), which no identifier equals,
// so a variable holding any function, a lambda included, is never matched.
inline bool holdsDeclarationOf(const std::string& function_name, const std::string& binding) {
    return !function_name.empty() && function_name == binding;
}

}  // namespace naab::lang
