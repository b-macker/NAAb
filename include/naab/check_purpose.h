#pragma once
// What a check protects, in NAAb's own words (Bundle 22 PR 3, items 2 and 6).
//
// One sentence per check, saying what goes wrong without it. Two readers:
//   * a refusal whose govern.json gives the rule no rationale shows this
//     sentence once per refusal episode, labelled as NAAb's words -- never as
//     the project's `Why:` (GovernanceEngine::refusalDisplay);
//   * `naab-lang init` writes it as the starting rationale of each check it
//     enables, for the project to edit (governance_init.cpp).
//
// Only checks whose meaning was read from their own refusal text are listed
// (2026-12-10); a check missing here simply has no engine sentence. Nothing
// here names a configuration key, a bypass or a value a check compares
// against (CLAUDE.md, error messages; tests/security/test_error_msg_leaks.sh).
#include <string_view>

namespace naab {
namespace governance {

inline std::string_view checkPurpose(std::string_view rule) {
    struct Entry { std::string_view rule, purpose; };
    static constexpr Entry kTable[] = {
        {"code_quality.no_placeholders",
         "A placeholder (TODO, FIXME, ...) makes code look finished when it is not, so the work it defers ships undone."},
        {"code_quality.no_oversimplification",
         "A body that returns a constant or an empty value where logic belongs passes simple checks while doing none of the work."},
        {"code_quality.no_incomplete_logic",
         "An error path that swallows the failure or returns a default hides the error and lets a wrong result carry on."},
        {"code_quality.no_hardcoded_results",
         "A hard-coded result can satisfy a test without computing anything, so the test then proves nothing."},
        {"code_quality.no_mock_data",
         "Mock or fake data left in code reaches its users as if it were real."},
        {"code_quality.no_simulation_markers",
         "Code marked as simulated presents a stand-in as the real computation."},
        {"code_quality.no_temporary_code",
         "Code marked temporary tends to stay, and carries its shortcut into the finished program."},
        {"code_quality.no_debug_artifacts",
         "Debug leftovers expose internal state and clutter what the program's users see."},
        {"code_quality.no_dead_code",
         "Unreachable code misleads a reader about what the program does and can hide a mistake."},
        {"code_quality.no_hallucinated_apis",
         "A call to a function that does not exist in the language fails only when that line runs."},
        {"code_quality.no_secrets",
         "A credential written into code is exposed to everyone who can read the code or its output."},
        {"code_quality.no_pii",
         "Personal data in code or output can reach people who must not see it."},
        {"code_quality.no_path_traversal",
         "A path built from input can reach files outside the directory it was meant for."},
        {"code_quality.no_sql_injection",
         "SQL assembled from input lets that input change what the query does."},
        {"code_quality.no_unsafe_deserialization",
         "An unsafe deserializer can run code that the data it reads carries."},
        {"code_quality.encoding",
         "A null byte embedded in code can be used to cut a string short and inject what follows."},
        {"code_quality.complexity_floor",
         "A function far simpler than its task usually skips part of the task."},
        {"taint_tracking.sink_violation",
         "Untrusted data that reaches a sensitive operation lets its source decide what that operation does."},
    };
    for (const auto& e : kTable)
        if (e.rule == rule) return e.purpose;
    return {};
}

}  // namespace governance
}  // namespace naab
