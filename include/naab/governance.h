#pragma once

// NAAb Governance Engine v3.0
// Runtime enforcement of project governance rules via govern.json
//
// Three-tier enforcement model (inspired by HashiCorp Sentinel):
//   HARD      - Block execution. No override possible.
//   SOFT      - Block execution. Override with --governance-override flag.
//   ADVISORY  - Warn only. Execution continues.
//
// Zero overhead when no govern.json exists.
// Every rule is configurable and can be turned off.

#include <cstdio>
#include <array>
#include <deque>
#include <string>
#include <algorithm>
#include <vector>
#include <unordered_set>
#include <unordered_map>
#include <map>
#include <chrono>
#include <regex>
#include "naab/rx.h"
#include <mutex>
#include "naab/run_history.h"
#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <functional>

#include "naab/project_context.h"
#include "naab/naab_val.h"
#include "naab/behavioral_sequence.h"
#include "naab/capability_manifest.h"
#include "naab/shape.h"
#include "naab/signed_text.h"

namespace naab {
class TelemetryForwarder;  // Forward declaration (telemetry_forwarder.h)
namespace ast { class Program; }  // Forward declaration for drift detection
namespace governance {

// ============================================================================
// Core Enums
// ============================================================================

// What a refusal stopped (A297): BEFORE the action it judged ran, AFTER it
// (a contract's ensures, a foreign block's result, a held model reply), or
// UNKNOWN. A refusal record says execution was prevented only for BEFORE.
// Each gate and result check marks its own phase (ScopedRefusalPhase); with no
// mark, the run's stage decides: before the program started, nothing of it
// had run (BEFORE); after it finished, everything had (AFTER); while it runs,
// or where the entry point never said, UNKNOWN.
enum class RefusalPhase { Unknown = 0, Before = 1, After = 2 };

enum class EnforcementLevel {
    NONE,              // Not set (use parent level). For contract per-function overrides.
    HARD,              // Block execution. No override possible.
    APPROVAL_REQUIRED, // Block unless a signed approval token exists for this rule.
    SOFT,              // Block execution. Override with --governance-override.
    ADVISORY,          // Warn only. Execution continues.
    DETECT             // Block execution but catchable by NAAb try/catch. For testing.
};

enum class GovernanceMode {
    ENFORCE,    // Normal enforcement (default)
    AUDIT,      // Dry-run: check everything, block nothing
    OFF         // Disabled
};
// M7: Ratchet logic depends on ENFORCE < AUDIT < OFF ordering
static_assert(static_cast<int>(GovernanceMode::ENFORCE) < static_cast<int>(GovernanceMode::AUDIT),
              "GovernanceMode ordering broken — ratchet enforcement will malfunction");
static_assert(static_cast<int>(GovernanceMode::AUDIT) < static_cast<int>(GovernanceMode::OFF),
              "GovernanceMode ordering broken — ratchet enforcement will malfunction");

// ============================================================================
// Section 1: Language Control
// ============================================================================

struct ImportRules {
    std::string mode = "blocklist";  // "blocklist" or "allowlist"
    std::vector<std::string> blocked;
    std::vector<std::string> allowed;
    std::vector<std::string> blocked_from;  // "os:system,popen"
};

struct LanguageConfig {
    std::string version_hint;
    int timeout = 0;            // 0 = use global
    int max_lines = 0;          // 0 = no limit
    int max_output_size = 0;    // 0 = no limit
    EnforcementLevel dangerous_calls = EnforcementLevel::HARD;
    bool dangerous_calls_enabled = false;

    ImportRules imports;
    std::vector<std::string> banned_functions;
    std::vector<std::string> banned_globals;
    std::vector<std::string> banned_keywords;
    std::vector<std::string> banned_imports;      // Go
    std::vector<std::string> banned_namespaces;   // C#
    std::vector<std::string> banned_includes;     // C++
    std::vector<std::string> banned_commands;      // Shell
    std::vector<std::string> required_imports;

    // Any list checkBannedFunctions() refuses by: one definition for its own
    // early return and the NAAb-text gate before it, which tested
    // banned_functions alone and so skipped every other list (X14).
    bool hasBanList() const {
        return !banned_functions.empty() || !banned_commands.empty() ||
               !banned_keywords.empty() || !banned_globals.empty() ||
               !banned_namespaces.empty();
    }

    // Style rules (each can be "hard"/"soft"/"advisory"/false)
    std::string indent_style;  // "spaces" or "tabs"
    int indent_size = 0;
    std::string encoding;
    bool no_star_imports = false;
    EnforcementLevel no_star_imports_level = EnforcementLevel::ADVISORY;
    bool strict_mode = false;
    EnforcementLevel strict_mode_level = EnforcementLevel::ADVISORY;
    bool no_var = false;
    EnforcementLevel no_var_level = EnforcementLevel::ADVISORY;
    bool no_console_log = false;
    EnforcementLevel no_console_log_level = EnforcementLevel::ADVISORY;

    // Shell-specific
    bool shell_injection = false;
    EnforcementLevel shell_injection_level = EnforcementLevel::HARD;
    bool require_set_e = false;
    EnforcementLevel require_set_e_level = EnforcementLevel::SOFT;
    bool require_set_u = false;
    EnforcementLevel require_set_u_level = EnforcementLevel::ADVISORY;
    bool require_set_pipefail = false;
    EnforcementLevel require_set_pipefail_level = EnforcementLevel::ADVISORY;
    bool require_quoting = false;
    EnforcementLevel require_quoting_level = EnforcementLevel::SOFT;
    bool no_curl_pipe_sh = false;
    EnforcementLevel no_curl_pipe_sh_level = EnforcementLevel::HARD;
    bool no_wget_pipe_bash = false;
    EnforcementLevel no_wget_pipe_bash_level = EnforcementLevel::HARD;

    // Go-specific
    bool require_package_main = false;

    // Python-specific
    bool allow_f_strings = true;
    bool allow_walrus = true;
    int max_string_length = 0;
};

struct LanguagesConfig {
    std::unordered_set<std::string> allowed;
    std::unordered_set<std::string> blocked;
    // Languages that appeared in BOTH lists as written. The parser resolves the
    // conflict immediately (blocked wins, fail-closed) by erasing them from
    // `allowed`, so by the time any check runs the intersection is empty by
    // construction — which made CONTRA-007 dead code testing for a state its own
    // loader guarantees cannot exist. Recorded here so the operator can still be
    // told their config contradicts itself; the resolution and the report are not
    // in conflict.
    std::unordered_set<std::string> allowed_and_blocked;
    bool require_explicit = false;
    std::unordered_map<std::string, LanguageConfig> per_language;
};

// ============================================================================
// Section 2: Capabilities (Resource Access Control)
// ============================================================================

struct NetworkCapability {
    bool enabled = true;
    std::string rationale;   // WHY this capability is enabled/disabled
    bool http_allowed = true;
    bool https_only = false;
    std::vector<std::string> allowed_hosts;
    std::vector<std::string> blocked_hosts;
    std::vector<int> allowed_ports;
    int max_request_size = 0;
    int max_response_size = 0;
    bool allow_websockets = true;
    bool allow_raw_sockets = true;
    bool ignore_operator_proxy = false;  // D2: direct egress, ignoring operator proxy/CA env vars
};

struct FilesystemCapability {
    std::string mode = "write";  // "none", "read", "write"
    std::string rationale;
    std::vector<std::string> allowed_paths;
    std::vector<std::string> blocked_paths;
    std::vector<std::string> allowed_extensions;
    std::vector<std::string> blocked_extensions;
    int max_file_size = 0;
    int max_files = 0;
    bool allow_symlinks = true;
    bool allow_hidden_files = true;
    bool allow_absolute_paths = true;
    bool reject_hardlinks = false;  // D3: reject st_nlink > 1 on regular-file reads
};

struct ShellCapability {
    bool enabled = true;
    std::string rationale;
    std::vector<std::string> allowed_commands;
    std::vector<std::string> blocked_commands;
    bool allow_pipes = true;
    bool allow_redirects = true;
    bool allow_backgrounding = true;
    int max_execution_time = 0;
};

struct EnvVarsCapability {
    std::string rationale;
    bool read = true;
    bool write = true;
    std::vector<std::string> allowed_read;
    std::vector<std::string> blocked_read;
    std::vector<std::string> allowed_write;
    std::vector<std::string> blocked_write;
    // V-SC-006-ext: Polyglot subprocess environment scrubbing.
    // Controls which parent env vars are inherited by polyglot subprocesses.
    // "blocklist" (default): scrub NAAb secrets + blocked_subprocess_prefixes
    // "allowlist": only pass essential system vars + allowed_subprocess_vars
    std::string subprocess_scrub_mode;  // "blocklist" or "allowlist"
    std::vector<std::string> blocked_subprocess_prefixes;  // e.g., "AWS_", "OPENAI_"
    std::vector<std::string> blocked_subprocess_vars;  // exact var names
    std::vector<std::string> allowed_subprocess_vars;  // allowlist mode: explicitly allowed
};

struct ProcessCapability {
    std::string rationale;
    bool spawn = true;
    bool signals = true;
    int max_processes = 0;
    bool allow_daemon = true;
};

struct TimeCapability {
    bool allow_sleep = true;
    int max_sleep_seconds = 0;
    bool allow_timers = true;
};

struct MemoryCapability {
    int max_allocation_mb = 0;
    bool allow_mmap = true;
    bool allow_shared_memory = true;
};

// Function-scope capabilities: what a single NAAb function may do. The third
// rung of the scope ladder (program -> role -> function); see
// docs/plan-function-effects.md. Deliberately NOT a new subsystem -- it reuses
// the same action vocabulary as agents.<n>.allowed_actions and is enforced
// inside the same gate functions, so a role narrows the program and a function
// narrows the role.
struct GovernanceRules;
// Bundle 24: can a polyglot block run as a separate process under `r`? Shell
// enabled, a language list admitting some subprocess runtime. Shared by
// CONTRA-013, CONTRA-015 and OS confinement's `required` check.
bool separateProcessLanguageReachable(const GovernanceRules& r);
// Bundle 24 PR 4: can an embedded (in-process) <<python>> block run under
// `r`? Only where this build embeds Python, the sandbox is not `restricted`
// and the language lists admit python. Such a block runs on a confined
// thread under enforce with Landlock, so the confinement reports name it.
bool embeddedPythonReachable(const GovernanceRules& r);

struct FunctionCapability {
    std::vector<std::string> allowed_actions;
};

struct CapabilitiesConfig {
    NetworkCapability network;
    FilesystemCapability filesystem;
    ShellCapability shell;
    EnvVarsCapability env_vars;
    ProcessCapability process;
    TimeCapability time;
    MemoryCapability memory;
    // Keyed by function name. "default" applies to any function without its own
    // entry -- NOT "absent means unrestricted", which would protect only what
    // someone remembered to list. Empty map = feature unused, no restriction.
    std::unordered_map<std::string, FunctionCapability> functions;
    // Enforcement level for the map above, from capabilities.functions.level
    // (F4). ADVISORY is the bootstrap level: it accumulates EVERY undeclared
    // effect in one run and prints the declarations to add. Raising it to hard
    // blocks on the first, which is the ratchet's own direction.
    EnforcementLevel functions_level = EnforcementLevel::ADVISORY;
};

// ============================================================================
// Section 3: Resource Limits
// ============================================================================

struct TimeoutLimits {
    int global = 0;
    int per_block = 0;
    int total_polyglot = 0;
};

struct MemoryLimits {
    int per_block_mb = 0;
    int total_mb = 0;
};

struct ExecutionLimits {
    int call_depth = 0;
    int loop_iterations = 0;
    int polyglot_blocks = 0;
    int parallel_blocks = 0;
    int total_executions = 0;
};

struct DataLimits {
    int array_size = 0;
    int dict_size = 0;
    int string_length = 0;
    int nesting_depth = 0;
    int output_size = 0;
    int input_size = 0;
};

struct CodeLimits {
    // max_functions / max_variables were removed: max_functions duplicated the
    // live scanner check `complexity.function_count` (which runs preflight on
    // every governed execution), and max_variables had no counter anywhere and
    // no agreed unit -- a loop with one `let` over a thousand iterations is one
    // declaration and a thousand bindings. Both were parsed, inherited, written
    // by `naab governance init` and shipped in both templates while enforcing
    // nothing. See docs/open-investigations.md.
    int max_lines_per_block = 0;
    int max_total_polyglot_lines = 0;
    int max_nesting_depth = 0;
};

struct RateLimits {
    int max_polyglot_per_second = 0;
    int max_stdlib_calls_per_second = 0;
    int max_file_ops_per_second = 0;
    int cooldown_on_limit_ms = 100;
};

struct LimitsConfig {
    TimeoutLimits timeout;
    MemoryLimits memory;
    ExecutionLimits execution;
    DataLimits data;
    CodeLimits code;
    RateLimits rate;
};

// ============================================================================
// Section 4: Requirements
// ============================================================================

struct RequirementRule {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string message;
    std::string rationale;
};

struct ErrorHandlingRequirement : RequirementRule {
    bool require_try_catch = true;
    bool require_catch_body = true;
};

struct NamingConventions {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string variables = "snake_case";
    std::string functions = "snake_case";
    std::string constants = "UPPER_SNAKE_CASE";
    bool check_naab_code = true;
    bool check_polyglot_code = false;
};

struct NoGlobalState {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    bool allow_global_constants = true;
    bool allow_global_functions = true;
    bool block_global_variables = true;
};

struct DocumentationRequirement {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    bool require_file_comment = false;
    bool require_function_comment = false;
    bool require_main_comment = false;
};

struct RequirementsConfig {
    RequirementRule main_block;
    ErrorHandlingRequirement error_handling;
    RequirementRule strict_types;
    NoGlobalState no_global_state;
    NamingConventions naming_conventions;
    DocumentationRequirement documentation;
    RequirementRule version_pinning;
};

// ============================================================================
// Section 5: Restrictions
// ============================================================================

struct PolyglotOutputRestriction {
    std::string format = "any";  // "any", "json", "string"
    int max_size = 0;
    bool require_structured = false;
    bool validate_json = false;
};

struct DangerousCallsRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    std::vector<std::string> allowlist;
    std::vector<std::string> blocklist_extra;
    bool check_chained_calls = false;
    bool check_string_formatting = false;
};

struct ShellInjectionRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> allowlist;
    bool check_variable_expansion = false;
    bool require_quoting = false;
};

struct ImportsRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    std::string mode = "blocklist";
    std::unordered_map<std::string, std::vector<std::string>> blocked;  // lang -> imports
    std::unordered_map<std::string, std::vector<std::string>> allowed;  // lang -> imports
};

struct DataExfiltrationRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    bool block_base64_encode_secrets = true;
    bool block_hex_encode_secrets = true;
    bool block_url_encode_secrets = true;
    bool block_network_exfil = true;
    bool block_socket_exfil = true;
    bool block_encoding_chains = true;
    int max_encoded_output_length = 0;
    std::vector<std::string> patterns;  // user override — replaces defaults if non-empty
};

struct ResourceAbuseRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    bool block_fork_bomb = true;
    bool block_infinite_loops = false;
    EnforcementLevel infinite_loops_level = EnforcementLevel::ADVISORY;
    bool block_recursive_file_ops = true;
    bool block_disk_filling = true;
    int max_temp_files = 0;
    int max_temp_file_size = 0;
};

struct PrivilegeEscalationRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    bool block_sudo = true;
    bool block_su = true;
    bool block_chmod_suid = true;
    bool block_setuid = true;
    bool block_capability_changes = true;
};

struct InfoDisclosureRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    bool block_env_dump = true;
    bool block_process_listing = true;
    bool block_system_info_leak = true;
    bool block_directory_listing = false;
    EnforcementLevel directory_listing_level = EnforcementLevel::ADVISORY;
    bool block_error_stack_traces = false;
};

struct CodeInjectionRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    bool block_dynamic_code_gen = true;
    bool block_template_injection = true;
    bool block_sql_injection_patterns = true;
    bool block_xpath_injection = true;
    bool block_ldap_injection = true;
    bool block_command_injection = true;
};

struct CryptoRestriction {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    bool block_weak_hashing = true;
    std::vector<std::string> weak_hashes;      // e.g., "md5", "sha1"
    bool block_weak_encryption = true;
    std::vector<std::string> weak_ciphers;     // e.g., "des", "rc4"
    bool block_hardcoded_keys = true;
    bool block_hardcoded_ivs = true;
    bool require_secure_random = false;
    EnforcementLevel secure_random_level = EnforcementLevel::ADVISORY;
};

struct VcsSecretExtractionRestriction {
    bool enabled = true;                                // on by default
    EnforcementLevel level = EnforcementLevel::SOFT;    // 3/4 signals = ADVISORY, 4/4 = SOFT
    std::string rationale;
};

struct ObfuscationRestriction {
    bool enabled = true;                                // on by default
    EnforcementLevel level = EnforcementLevel::SOFT;    // co-occurrence scoring: 2 signals = ADVISORY, 3+ = configured level
    std::string rationale;
};

struct RestrictionsConfig {
    PolyglotOutputRestriction polyglot_output;
    DangerousCallsRestriction dangerous_calls;
    ShellInjectionRestriction shell_injection;
    ImportsRestriction imports;
    DataExfiltrationRestriction data_exfiltration;
    ResourceAbuseRestriction resource_abuse;
    PrivilegeEscalationRestriction privilege_escalation;
    InfoDisclosureRestriction information_disclosure;
    CodeInjectionRestriction code_injection;
    CryptoRestriction crypto;
    VcsSecretExtractionRestriction vcs_secret_extraction;
    ObfuscationRestriction obfuscation;
};

// ============================================================================
// Section 6: Code Quality
// ============================================================================

struct PatternWithSeverity {
    std::string pattern;
    std::string severity;  // "critical", "high", "medium", "low"
};

struct EntropyCheckConfig {
    bool enabled = false;
    double threshold = 4.5;
    int min_length = 20;
    int max_length = 500;
    bool check_base64 = true;
    bool check_hex = true;
    bool check_url_encoded = true;
    bool ignore_comments = false;
    bool ignore_urls = true;
};

struct SuspiciousVariableNames {
    bool enabled = false;
    std::vector<std::string> names;
};

struct NoSecretsConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    std::unordered_map<std::string, PatternWithSeverity> patterns;
    std::vector<PatternWithSeverity> custom_patterns;
    std::vector<std::string> allowlist;
    EntropyCheckConfig entropy_check;
    SuspiciousVariableNames suspicious_variable_names;
};

struct NoPlaceholdersConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    std::vector<std::string> markers;
    std::vector<std::string> custom_markers;
    bool ignore_in_comments_only = false;
    bool case_sensitive = false;
    int max_violations_before_block = 0;
};

struct NoHardcodedResultsConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    bool check_return_true_false = true;
    bool check_return_none_null = true;
    bool check_return_empty_collections = true;
    bool check_dict_success_fields = true;
    bool check_dict_status_fields = true;
    bool check_perfect_scores = true;
    bool check_zero_counts = true;
    bool check_round_numbers = true;
    std::unordered_map<std::string, PatternWithSeverity> patterns;
};

struct NoPiiConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    bool detect_ssn = true;
    bool detect_credit_card = true;
    bool detect_email = true;
    bool detect_phone = true;
    bool detect_ip_address = false;
    bool detect_drivers_license = false;
    bool detect_passport = false;
    bool detect_iban = false;
    bool detect_medical_record = false;
    std::vector<PatternWithSeverity> custom_pii_patterns;
    std::vector<std::string> allowlist_patterns;
    bool mask_in_errors = true;
    std::unordered_map<std::string, PatternWithSeverity> pii_patterns;
};

struct NoTemporaryCodeConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;
    bool case_sensitive = false;
};

struct NoSimulationMarkersConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;
    bool case_sensitive = false;
};

struct NoMockDataConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    std::vector<std::string> variable_prefixes;
    std::vector<std::string> function_prefixes;
    std::vector<std::string> literal_patterns;
    std::vector<std::string> custom_prefixes;
    std::vector<std::string> custom_patterns;
    bool ignore_in_test_context = true;
};

struct NoOversimplificationConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;
    bool check_empty_bodies = true;
    bool check_trivial_returns = true;
    bool check_identity_functions = true;
    bool check_not_implemented = true;
    bool check_comment_only_bodies = true;
    bool check_fabricated_results = true;
    bool case_sensitive = false;
    int min_function_lines = 2;
};

struct NoIncompleteLogicConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;
    bool check_empty_catch = true;
    bool check_swallowed_exceptions = true;
    bool check_generic_errors = true;
    bool check_vague_error_messages = true;
    bool check_single_iteration_loops = true;
    bool check_bare_raise = true;
    bool check_always_true_false = true;
    bool check_missing_validation = true;
    bool case_sensitive = false;
    std::vector<std::string> suppressions;  // "category:file_glob" patterns to suppress
};

struct NoHallucinatedApisConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    std::vector<std::string> python_patterns;
    std::vector<std::string> javascript_patterns;
    std::vector<std::string> shell_patterns;
    std::vector<std::string> go_patterns;
    std::vector<std::string> ruby_patterns;
    std::vector<std::string> cross_language_patterns;
    std::vector<std::string> custom_patterns;
    bool check_cross_language = true;
    bool check_made_up_functions = true;
    bool check_wrong_syntax = true;
    bool case_sensitive = true;
};

struct ApologeticCategory {
    std::vector<std::string> patterns;
    std::string severity;
};

struct NoApologeticLanguageConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    std::unordered_map<std::string, ApologeticCategory> categories;
    std::vector<std::string> custom_patterns;
    bool scan_comments_only = true;
    bool scan_strings = false;
};

struct NoDeadCodeConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    bool detect_unreachable_after_return = true;
    bool detect_always_true_conditions = true;
    bool detect_always_false_conditions = true;
    bool detect_empty_except_blocks = true;
    bool detect_unused_variables = false;
    bool detect_commented_out_code = true;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;  // A105: added to the patterns in use
};

struct NoDebugArtifactsConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;
    std::vector<std::string> allowlist;
    bool check_polyglot_only = true;
    bool check_naab_code = false;
};

struct NoUnsafeDeserializationConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;  // A105: added to the patterns in use
};

struct NoSqlInjectionConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;  // A105: added to the patterns in use
    std::vector<std::string> allowlist;
};

struct NoPathTraversalConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;  // A105: added to the patterns in use
};

struct NoHardcodedUrlsConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;  // A105: added to the patterns in use
    std::vector<std::string> allowlist;
    bool check_internal_urls = false;
};

struct NoHardcodedIpsConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    std::vector<std::string> patterns;
    std::vector<std::string> custom_patterns;  // A105: added to the patterns in use
    std::vector<std::string> allowlist;
};

struct MaxComplexityConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    int max_lines_per_block = 0;
    int max_nesting_depth = 0;
    int max_parameters = 0;
    int max_local_variables = 0;
    int max_cyclomatic_complexity = 0;
    int max_cognitive_complexity = 0;
};

struct EncodingConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    bool require_utf8 = true;
    bool block_null_bytes = true;
    bool block_control_characters = true;
    bool block_bom = false;
    bool block_unicode_bidi = true;
    bool block_homoglyph_attacks = true;
};

// Complexity floor: minimum structural complexity for functions
struct ComplexityFloorRule {
    std::vector<std::string> names;       // Substring match against function name
    int min_score = 10;                   // Minimum complexity score (0-100)
    bool require_branching_or_loops = false;
    std::string message;                  // Custom error message (optional)
};

struct ComplexityFloorConfig {
    bool enabled = false;                  // Only active when explicitly configured
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    int min_score = 10;                    // Global minimum
    int min_lines_for_check = 0;           // Skip floor for functions shorter than N lines (0 = disabled)
    bool check_polyglot = true;
    bool check_naab = true;
    bool skip_if_has_polyglot_block = true;
    std::vector<ComplexityFloorRule> rules; // Name-specific rules
    // Complexity scoring weights — control how structural features map to score.
    // Score = sum of (feature × weight), capped at 100. When custom_weights is true,
    // checkComplexityFloor re-scores the profile using these values instead of the
    // SyntacticAnalyzer defaults. Rationale for defaults documented in syntactic_analyzer.cpp.
    struct ComplexityWeights {
        bool custom = false;               // false = use SyntacticAnalyzer defaults
        int loop = 5;                      // per real loop (excl. padding)
        int padding_loop = 1;              // per padding loop (small-range, minimal credit)
        int nested_loops = 15;             // bonus if nested loops detected
        int large_iterations = 20;         // bonus for 1M+ iteration range
        int function = 3;                  // per function definition
        int recursion = 10;                // bonus for recursive calls
        int array_ops = 5;                 // map/filter/reduce operations
        int pipeline = 3;                  // per |> stage (capped at 5 stages = 15)
        int pipeline_cap = 15;             // max pipeline contribution
        int comprehension = 5;             // list/dict comprehension
        int memory_alloc = 10;             // new/malloc
        int lifetime = 10;                 // delete/free
        int pointers = 15;                 // raw pointer usage
        int try_catch = 5;                 // try/catch block
        int error_propagation = 5;         // ? operator, Result types
        int import = 2;                    // per imported module
        int external_call = 1;             // per external function call
    } weights;
};

struct DuplicateCallsConfig {
    bool enabled = true;
    int threshold = 3;           // Warn at N+ calls per function (was hardcoded 2)
    int max_entries = 5;         // Max unique calls to show in grouped output
    std::string rationale;
};

struct PolyglotTryCatchConfig {
    bool enabled = true;         // Also requires no_incomplete_logic.enabled for backward compat
    int max_entries = 3;         // Max functions to list in grouped output
};

struct IntentValidationConfig {
    bool enabled = false;
    bool required = false;         // Missing @intent is a violation
    EnforcementLevel level = EnforcementLevel::SOFT;            // Mismatch level
    std::string rationale;
    EnforcementLevel missing_level = EnforcementLevel::ADVISORY; // Missing level
    std::string mode = "hybrid";   // "static", "agent", "hybrid"
    int min_function_lines = 3;    // Skip tiny functions
    // Fraction of the owner intent's keywords that must appear in the function's
    // executable surface. The EFFECTIVE threshold is max(min_overlap, 2.0/n) for
    // an n-keyword intent, so a short intent still requires two matches however
    // low this is set. Was hardcoded at 0.3; govern-template.json advertised the
    // key and the engine ignored it.
    double min_overlap = 0.3;
    std::vector<std::string> exempt_functions;
    // Owner-defined intents (ground truth from govern.json)
    std::string project_intent;    // Broad project purpose — freeform text
    std::unordered_map<std::string, std::string> function_intents; // Per-function requirements
};

struct SemanticChecksConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string rationale;
    bool check_imports = true;           // Validate imports against known modules
    bool check_api_signatures = true;    // Validate common API call patterns
    bool check_shell_syntax = true;      // Shell-specific syntax validation
    bool check_dangerous_eval = true;    // eval/exec with dynamic strings
};

struct CodeQualityConfig {
    NoSecretsConfig no_secrets;
    NoPlaceholdersConfig no_placeholders;
    NoHardcodedResultsConfig no_hardcoded_results;
    NoPiiConfig no_pii;
    NoTemporaryCodeConfig no_temporary_code;
    NoSimulationMarkersConfig no_simulation_markers;
    NoMockDataConfig no_mock_data;
    NoApologeticLanguageConfig no_apologetic_language;
    NoDeadCodeConfig no_dead_code;
    NoDebugArtifactsConfig no_debug_artifacts;
    NoUnsafeDeserializationConfig no_unsafe_deserialization;
    NoSqlInjectionConfig no_sql_injection;
    NoPathTraversalConfig no_path_traversal;
    NoHardcodedUrlsConfig no_hardcoded_urls;
    NoHardcodedIpsConfig no_hardcoded_ips;
    MaxComplexityConfig max_complexity;
    EncodingConfig encoding;
    NoOversimplificationConfig no_oversimplification;
    NoIncompleteLogicConfig no_incomplete_logic;
    NoHallucinatedApisConfig no_hallucinated_apis;
    ComplexityFloorConfig complexity_floor;
    DuplicateCallsConfig duplicate_calls;
    PolyglotTryCatchConfig polyglot_try_catch;
    SemanticChecksConfig semantic_checks;
    IntentValidationConfig intent_validation;

    // Drift detection: block execution when a rewrite loses significant functionality
    struct DriftDetectionConfig {
        bool enabled = false;
        EnforcementLevel level = EnforcementLevel::HARD;
        std::string rationale;
        std::string baseline_path = ".naab/drift-baseline.json";
        double max_function_loss = 0.5;   // Block if >50% functions disappear
        double max_loc_loss = 0.6;        // Block if >60% LOC disappears
        double max_export_loss = 0.0;     // Block if ANY export disappears
        double max_struct_loss = 0.5;     // Block if >50% structs disappear
        double max_function_gain = 0.5;   // Block if >50% more functions than baseline
        bool auto_save = false;           // If true, auto-update baseline after pass
        // Gate 1: Signature stability
        bool check_signatures = true;
        double max_param_loss = 0.5;
        // Gate 2: Import regression
        bool check_imports = true;
        double max_import_loss = 0.5;
        // Gate 3: Complexity regression (per-function)
        bool check_complexity = true;
        double max_complexity_loss = 0.6;
        int min_complexity_baseline = 10;  // Skip trivial functions below this score
        // Gate 4: Comment inflation
        bool check_comment_ratio = true;
        double max_comment_ratio = 0.5;
        double max_comment_only_ratio = 0.7;  // Independent check — no code loss required
        // Gate 5: Dead export gate (no baseline needed)
        bool check_hollow_exports = true;
        int min_hollow_export_complexity = 5;  // Exports below this score with params are hollow
        // Gate 6: Polyglot regression
        bool check_polyglot = true;
        double max_polyglot_loss = 0.5;
        // Gate 7: Struct field stability
        bool check_struct_fields = true;
        double max_field_loss = 0.5;
        // Gate 8: Test function regression
        bool check_test_functions = true;
        double max_test_loss = 0.0;
        // Gate 9: Function name stability — block when baseline function names disappear
        bool check_function_names = true;
        double max_function_name_loss = 0.5;
        // Gate 10: Baseline tamper protection — fail-closed when baseline is missing
        bool require_baseline = false;
        // Gate 11: Function body hash — detect rewrites that game structural metrics
        bool check_body_hash = true;
        // Gate 12: Parameter utilization — detect functions that ignore their inputs
        bool check_param_utilization = true;
        double min_param_utilization = 0.5;  // At least 50% of params must be referenced
        // Gate 13: Config presence — fail-closed if govern.json removed since baseline
        bool check_config_presence = false;
        // Gate 14: Script location — block execution from unexpected directories
        bool check_script_location = false;
        // Gate 16: Signature presence — fail-closed if .sig removed since baseline
        bool check_signature_presence = false;
        // Gate 17: Polyglot content regression — detect polyglot block simplification
        bool check_polyglot_content = false;
        double max_polyglot_shrink = 0.5;  // Block if polyglot LOC drops >50%
        // Gate 18: New function detection — flag functions added since baseline
        bool check_new_functions = false;  // opt-in (like gates 13-17)
    } drift_detection;
};

// ============================================================================
// Section 7: Custom Rules
// ============================================================================

struct CustomRule {
    std::string id;
    std::string name;
    std::string description;
    std::string rationale;     // WHY this rule exists at its enforcement tier
    std::string pattern;       // regex
    std::vector<std::string> languages;  // empty = all
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string message;
    std::string help;
    std::string good_example;
    std::string bad_example;
    std::vector<std::string> tags;
    bool enabled = true;
    bool case_sensitive = false;
    bool multiline = false;
    naab::rx::regex compiled_pattern;
    bool pattern_valid = false;
};

// ============================================================================
// Section 7b: Governance Plugins (NAAb-based custom checks)
// ============================================================================

struct GovernancePluginRule {
    std::string id;               // e.g. "SEC-001"
    std::string function_name;    // NAAb function to call (must be exported)
    std::string description;
    std::string rationale;
    EnforcementLevel level = EnforcementLevel::HARD;
    std::vector<std::string> languages;  // empty = all languages
    std::string trigger;          // "polyglot_block", "naab_function", "polyglot_output"
    std::string message;          // default message if plugin doesn't provide one
    std::string help;
    std::string good_example;
    std::string bad_example;
    bool enabled = true;
};

struct GovernancePlugin {
    std::string file_path;        // relative to govern.json directory
    std::vector<GovernancePluginRule> rules;
    // Whether the file is loaded is engine state (GovernanceEngine::
    // loaded_plugin_files_), not part of the rules: a flag here was lost with
    // the rules every accepted reload replaced, and no plugin rule ran again
    // (A37).
};

// ============================================================================
// Section 8: Scope-Based Overrides
// ============================================================================

struct ScopeOverride {
    std::string glob_pattern;
    // Store as JSON-like key-value pairs for flexible override
    // e.g., "code_quality.no_placeholders" -> "false"
    std::unordered_map<std::string, std::string> overrides;
};

// ============================================================================
// Section 9: Output Configuration
// ============================================================================

struct SummaryConfig {
    bool enabled = true;
    std::string format = "detailed";  // "compact", "detailed", "minimal"
    bool show_passing = true;
    bool show_skipped = false;
    std::string group_by = "category";  // "category", "severity", "rule"
    std::string sort_by = "severity";
};

struct ErrorOutputConfig {
    bool verbose = true;
    bool show_line_preview = true;
    int show_code_context = 3;
    bool show_help = true;
    bool show_examples = true;
    bool show_rule_path = true;
    bool show_fix_suggestions = true;
    int max_errors_per_rule = 5;
    int max_total_errors = 50;
    int truncate_long_lines = 120;
};

struct FormattingConfig {
    bool color = true;
    bool unicode_symbols = true;
    int width = 80;
    int indent = 2;
};

struct FileOutputConfig {
    std::string report_json;   // path or empty
    std::string report_sarif;
    std::string report_junit;
    std::string report_csv;
    std::string report_html;
};

struct OutputConfig {
    SummaryConfig summary;
    ErrorOutputConfig errors;
    FormattingConfig formatting;
    FileOutputConfig file_output;
    int max_advisories = 15;       // Cap total [ADVISORY] messages (0 = unlimited)
    bool advisory_summary = true;  // Show "... and N more" when capped
    std::string voice;             // Agent name for voice synthesis of violations
    bool voice_cache = false;      // Cache voice synthesis results
    std::string explainer;         // Agent name `naab-gov explain` asks to word its findings (decides nothing)
};

// ============================================================================
// Section 10: Audit Trail & Provenance
// ============================================================================

struct TamperEvidenceConfig {
    bool enabled = false;
    std::string algorithm = "sha256";
    std::string chain_genesis = "NAAB-GOVERNANCE-GENESIS";
    std::string hmac_key;      // HMAC-SHA256 key; empty = plain SHA-256 fallback
    std::string hmac_key_env;  // Env var name to read key from (preferred over literal)
    // A239: govern.json named a key variable (`hmac_key_env`) that was not set,
    // or set to the empty string, when the config was read. Copied with the
    // section by an `extends` merge, as the key itself is.
    bool key_variable_unset = false;
};

struct LogEventsConfig {
    bool checks_passed = true;
    bool checks_failed = true;
    bool checks_warned = true;
    bool overrides = true;
    bool config_loaded = true;
    bool execution_start = true;
    bool execution_end = true;
    bool polyglot_executed = true;
    bool polyglot_timing = false;
    bool taint_decisions = false;
    bool contract_checks = false;
};

struct RetentionConfig {
    int max_file_size_mb = 100;
    int rotate_at_mb = 50;
    int keep_rotated = 5;
};

struct ProvenanceConfig {
    bool enabled = false;
    bool record_proof_objects = false;
    bool record_attestations = false;
    bool record_decisions = false;
    bool sign_records = false;
    std::string signing_key;
    std::string signing_key_env;  // env var for signing key path (preferred)
    bool key_variable_unset = false;  // A239: `signing_key_env` named an unset variable
};

struct AuditConfig {
    std::string level = "none";  // "none", "basic", "full"
    std::string output_file = ".governance-audit.jsonl";
    TamperEvidenceConfig tamper_evidence;
    LogEventsConfig log_events;
    RetentionConfig retention;
    ProvenanceConfig provenance;
};

// ============================================================================
// Section 11: Meta-Rules
// ============================================================================

struct SchemaValidationConfig {
    bool warn_unknown_keys = true;
    bool suggest_corrections = true;
    bool strict_types = true;
};

struct ConfigImmutabilityConfig {
    std::string hash;
    bool verify_on_load = false;
    bool block_on_mismatch = false;
};

struct InheritanceConfig {
    int max_depth = 5;
    std::string merge_strategy = "child_wins";  // "child_wins", "parent_wins"
    std::string merge_arrays = "replace";        // "replace", "append"
    bool allow_circular = false;
};

struct FeatureFlagsConfig {
    bool experimental_checks = false;
    bool legacy_compatibility = true;
    bool verbose_parsing = false;
};

struct EnvironmentConfig {
    bool allow_env_var_substitution = false;
    std::string env_prefix = "NAAB_GOV_";
    bool allow_cli_override = true;
};

struct MetaConfig {
    SchemaValidationConfig schema_validation;
    ConfigImmutabilityConfig config_immutability;
    InheritanceConfig inheritance;
    FeatureFlagsConfig feature_flags;
    EnvironmentConfig environment;

    // Permit a mid-run reload to introduce an agent that did not exist before.
    //
    // Default false, because the ratchet's rule is that mid-run changes may only
    // tighten, and a new identity carrying no per-agent restrictions is not
    // tightening. Without this the two paths disagreed: flipping an existing
    // agent's shell_allowed false -> true is refused, while adding a NEW agent
    // that simply never had the restriction was waved through with a notice —
    // so what the ratchet denied to an identity was available by renaming it.
    //
    // The blast radius is bounded and worth stating: a per-agent grant can only
    // restrict BELOW the global capabilities, never exceed them, and global
    // loosening is itself ratcheted. So this closes "re-grant what was withdrawn"
    // rather than an escalation past the envelope.
    //
    // Enabling it mid-run is itself a loosening violation.
    bool allow_agent_addition_mid_run = false;
};

// ============================================================================
// Section 12: Hooks
// ============================================================================

struct HookConfig {
    std::string command;
    std::vector<std::string> args;
    int timeout = 5;
    bool inherit_governance_keys = false;  // V-SC-006: scrub NAAB keys by default
};

struct HooksConfig {
    HookConfig on_violation;
    HookConfig on_override;
    HookConfig on_complete;
    HookConfig pre_check;
    HookConfig post_check;
};

// ============================================================================
// Section 12b: Guidance (live project knowledge delivered at governance events)
// ============================================================================
//
// docs/plan-live-guidance.md. Operator-declared sources (slice 1: markdown
// files) are re-read when they change and selected by what governance just
// observed: an agent's first send, a drift signal that paid a penalty, a failed
// validation, or a rule violation. Guidance is text with no authority -- it
// grants nothing, so every key here is ratchet-neutral.

struct GuidanceSourceConfig {
    std::string name;
    std::string type = "file";   // "file" (markdown) | "sqlite" | "https" | "command" | "mcp"
    std::string path;            // project-relative, resolved like policy paths
    // sqlite: one read-only SELECT. Column 1 = heading, column 2 = text.
    // Trigger values are BOUND as parameters, never interpolated: :kind :arg
    // :agent :topic :keywords :keywords_or (any subset may appear).
    std::string query;
    int max_rows = 50;           // rows read per query
    int timeout_ms = 250;        // sqlite: query deadline; https/command: fetch deadline
                                 // (the loader defaults it to 2000 for those)
    // Connectors (docs/plan-live-guidance.md, "Connectors, slice 3a"). An
    // external source is fetched WHOLE in the background into a cache and
    // selected locally: nothing from the run is ever sent to it.
    std::string url;                    // https: the document's URL
    std::vector<std::string> command;   // command / mcp: argv, run with the operator's authority
    std::vector<std::string> resources; // mcp: resource URIs to read (empty = every one it lists)
    std::string auth_env;               // https: env var holding a bearer token; the
                                        // program may not read it (added to blocked_read)
    int refresh_seconds = 60;           // https/command/mcp: background refresh interval
};

struct GuidanceRuleConfig {
    std::string on;              // as written: "start", "signal:<key>", ...
    std::string kind;            // start | signal | validation_failed | violation
    std::string arg;             // signal key / rule name; a trailing '*' is a prefix
    std::vector<std::string> from;  // "source" or "source#section-slug"
    bool to_agent = false;
    bool to_terminal = false;
    std::vector<std::string> agents;  // empty = every agent
    // A "#slug" in `from` selects that section; a bare source name selects by
    // keyword overlap with the trigger. No separate selector key.
    int max_entries = 1;
    // Built by the loader when govern.json lists sources and no rules: match a
    // section NAMED for the trigger first (the check, the signal, the agent),
    // then a strong keyword match; weak overlap delivers nothing.
    bool automatic = false;
};

struct GuidanceConfig {
    bool enabled = false;
    // Bundle 22 PR 3, item 5 (the owner's decision of 2026-12-10): govern.json
    // has no `guidance` key, so the engine made one -- the project's own
    // instruction files that exist beside it, and the history -- for refusals
    // the program cannot catch only. Defaulted guidance reaches no agent, no
    // advisory warning, no catchable refusal and no pull; its sources are
    // still read-only to the program, as every guidance source is.
    bool defaulted = false;
    int max_chars_per_turn = 1500;   // agent channel, per request
    int max_chars_terminal = 800;    // terminal channel, per block message
    int max_source_kb = 256;         // per source file
    int cooldown_turns = 3;          // same section not re-sent to a handle within N turns
    // Connectors: the first fetch of every https/command source happens before
    // the program runs, so a violation found at load already has its guidance.
    // This bounds that wait for all of them together (ms); refreshes after it
    // run in the background and never delay the program.
    int initial_fetch_ms = 1500;
    // Bundle 20 PR 4: the fraction of would-be agent deliveries withheld, so
    // a later report can compare a delivered window with a withheld one
    // (include/naab/guidance_efficacy.h). 0 = none. Read once, when the run
    // starts: a reload does not change the arms mid-run.
    double holdout = 0.0;
    std::vector<GuidanceSourceConfig> sources;
    std::vector<GuidanceRuleConfig> rules;
    std::string rationale;
};

// One piece of guidance selected for delivery.
struct GuidanceDelivery {
    std::string trigger;     // the rule's "on", e.g. "signal:mandate_alignment"
    std::string source;      // source name
    std::string file;        // the source path as written in govern.json
    std::string section;     // heading slug
    std::string heading;     // heading text
    std::string text;        // section body as delivered (after truncation)
    std::string select;      // "anchor" | "keywords"
    double score = 0.0;      // keyword score (0 for anchors)
    std::string sha256;      // of `text`
    // A200 (Bundle 20 PR 4). The telemetry writer passes every field through
    // the path sanitiser, so a `text` holding a path is recorded changed and
    // no longer matches `sha256`: `recorded_sha256` is the hash of the text
    // exactly as the event records it. `section_key` names the section
    // across runs -- the source, the heading compared loosely, and the hash
    // of the section's whole text (`section_sha256`, before any truncation)
    // -- where a slug renumbers when a heading repeats or the sources change.
    std::string recorded_sha256;
    std::string section_sha256;
    std::string section_key;
    long long holdout_ordinal = -1;   // the holdout draw it passed (-1: no holdout)
    double holdout_draw = -1.0;
    std::string id;          // delivery id, joins GUIDANCE_DELIVERED to
                             // GUIDANCE_RESPONSE / GUIDANCE_VALIDATION
    int turn = -1;           // the request turn that carried it (agent channel)
    double lookup_ms = 0.0;  // selection + scan time for the send it rode on
};

// ============================================================================
// Section 12c: Approval Tokens (APPROVAL_REQUIRED tier)
// ============================================================================

struct ApprovalToken {
    std::string approver_id;
    std::string rule_name;
    std::string reason;
    int64_t expiry_timestamp = 0;   // unix epoch seconds, 0 = no expiry
    std::string signature_b64;      // Ed25519 signature over canonical fields
};

struct ApprovalConfig {
    std::string store_path = ".naab/approvals.json";
    std::vector<std::string> approver_keys;  // public key fingerprints
    int default_expiry_hours = 24;
};

// ============================================================================
// Section 12c: Trust Policy (Authority Decay & Key Lifecycle)
// ============================================================================

struct TrustPolicyConfig {
    int max_signature_age_days = 0;     // 0 = no staleness check
    bool require_fresh_signature = false;
    EnforcementLevel stale_signature_level = EnforcementLevel::ADVISORY;
    bool check_key_expiry = true;
    bool check_revocation = true;
};

// ============================================================================
// Section 12d: Environment Attestation (Prerequisites)
// ============================================================================

struct PrerequisiteCheck {
    std::string type;       // "python_version", "package", "tool", "env_var", "command"
    std::string name;       // package name, tool name, env var name
    std::string required;   // version constraint or "exists"
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string message;
};

struct PrerequisitesConfig {
    bool enabled = false;
    std::vector<PrerequisiteCheck> checks;
};

struct AttestationResult {
    std::string check_type;
    std::string check_name;
    bool passed = false;
    std::string observed;
    std::string required;
    std::string message;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
};

// ============================================================================
// Section 12e: Contradiction Detection
// ============================================================================

struct ContradictionResult {
    std::string pattern_id;     // "CONTRA-001"
    std::string description;
    EnforcementLevel level;
    std::string resolution;
};

struct ContradictionDetectionConfig {
    bool enabled = true;        // on by default (cheap static analysis)
    EnforcementLevel max_level = EnforcementLevel::ADVISORY;
};

// ============================================================================
// Section 12b: Quality Gate
// ============================================================================

struct QualityGateCondition {
    std::string metric;     // "hard_violations", "soft_violations", etc.
    std::string op;         // ">", ">=", "<", "<=", "=="
    int threshold = 0;
};

struct QualityGateConfig {
    bool enabled = false;
    std::vector<QualityGateCondition> conditions;
};

// ============================================================================
// Section 12b: Cumulative Risk Scoring
// ============================================================================

struct ScoringConfig {
    bool enabled = false;
    std::string rationale;      // WHY these scoring thresholds were chosen
    int default_weight = 3;     // weight for any advisory finding without a rule override
    std::unordered_map<std::string, int> rule_weights;  // per-rule weight overrides
    int green_threshold  = 0;   // below: silent
    int yellow_threshold = 10;  // at/above: enhanced warning with breakdown
    int red_threshold    = 25;  // at/above: block via quality gate (exit 2)
    std::string threshold_mode = "fixed";  // "fixed" or "per_source"
};

// ============================================================================
// Scoring Calibration — operator-driven weight overrides
// ============================================================================

struct ScoringCalibrationEntry {
    int weight_override = -1;       // -1 = no override, use config weight
    std::string reason;              // operator's rationale
    std::string updated_at;          // ISO timestamp
    int observation_count = 0;       // times operator reviewed this rule
};

struct ScoringCalibrationConfig {
    bool enabled = false;
    std::string rationale;
    std::string path = ".naab/scoring-calibration.json";
    bool auto_save = true;
};

// ============================================================================
// Behavioral Sequence Detection — config structs
// ============================================================================

struct SequenceStep {
    std::vector<std::string> match_any;        // OR-list: ["env.get", "file.read"]
    std::vector<std::string> detail_globs;     // parallel glob per matcher ("" = any)
    // detail_globs[i] applies to match_any[i]; use "type:glob|type2:glob2" in govern.json
};

struct SequencePattern {
    std::string name;                     // "data_exfiltration"
    std::vector<SequenceStep> steps;      // ordered steps
    int max_gap = 10;                     // max events between consecutive step matches
    int decay_seconds = 300;              // events older than this don't count
    int decay_turns = 20;                 // events older than N turns don't count
    EnforcementLevel level = EnforcementLevel::SOFT;
    std::string rationale;
    bool cross_agent = false;             // if true, pattern only matches when events span 2+ agents
};

// A pattern's identity: every field that decides what it matches and how it is
// enforced. The detector keys a pattern's match state by it, and the extends
// floor keeps one copy of an entry identical in parent and child. Two patterns
// with one name are two patterns (the owner's decision of 2026-12-20: a child's
// pattern sits beside its parent's under the same name). Keyed by name, they
// shared one partial-match state, so one advanced the other's partials with its
// own steps and could read a step past the end of the shorter one.
inline std::string sequencePatternKey(const SequencePattern& p) {
    std::string k = p.name;
    k += '\x1e';
    for (const auto& s : p.steps) {
        for (const auto& m : s.match_any) { k += m; k += '\x1f'; }
        k += '\x1d';
        for (const auto& g : s.detail_globs) { k += g; k += '\x1f'; }
        k += '\x1e';
    }
    k += std::to_string(p.max_gap) + '\x1f' + std::to_string(p.decay_seconds) + '\x1f' +
         std::to_string(p.decay_turns) + '\x1f' + std::to_string(static_cast<int>(p.level)) + '\x1f' +
         (p.cross_agent ? "x" : "-") + '\x1f' + p.rationale;
    return k;
}

struct BehavioralSequenceConfig {
    bool enabled = false;
    std::string rationale;
    size_t window_size = 200;             // max events in ring buffer
    // Enforcement level applied to the BUILT-IN patterns.
    //   "declared" (default) each pattern uses the level it declares
    //   "observe"            every default pattern runs at ADVISORY
    // The built-in patterns shipped with enum-style step names ("TOOL_CALL")
    // that never matched anything -- eventTypeToString returns "tool_call", and
    // normalizeEventTypeName turns the enum form into "tool.call". Ten of the
    // sixteen were dead at one or more steps, six of them at SOFT. Correcting
    // the names is therefore not a repair of working behaviour but the first
    // time these patterns have ever fired, and switching six blockers on during
    // an upgrade is not something to do silently. credential_harvesting is the
    // clearest case: env var matching *key*|*token*|*secret* followed by a
    // network call inside 5 events is the intended detection AND what every
    // legitimate API client does. Observe first, promote deliberately -- and
    // it was promoted: "declared" is the default since Bundle 6 (the owner's
    // plan), with "observe" the one-line opt-out a project that reads its own
    // key and calls out writes (CHANGELOG, migration note).
    // Ratchet: "observe" -> "declared" tightens and is allowed; the reverse is
    // a loosening violation.
    std::string default_pattern_enforcement = "declared";
    std::vector<SequencePattern> patterns;
};

struct ContextDriftConfig {
    bool enabled = false;
    std::string rationale;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    // Rationale: 0.5 = midpoint of [0,1] range — agent starts with benefit of the doubt (1.0)
    // Coherence below this value triggers enforcement. With content-aware CDD (Phase 1a),
    // well-behaved agents maintain ~0.9; degraded agents drop to 0.6-0.7. Threshold at 0.7
    // means composite pressure starts contributing when coherence dips below 0.7.
    double coherence_threshold = 0.7;
    int max_contradictions = 5;
    int check_interval_turns = 3;
    // Which events a CDD check sees.
    //   "turn_bucket"      (default) events stamped with this turn number
    //   "since_last_check" every event since the previous check
    // The default is the historical behaviour and is byte-identical to it.
    // Under it, an event raised between two sends carries the earlier send's
    // turn and lands in a bucket that has already been consumed, so in a script
    // with no registered tools only turn 0's events are ever visible to CDD
    // (see open-investigations B6). Ships off because the change is NOT
    // uniformly a tightening: S3 and S5 see more, while S1's fingerprint gains
    // non-agent components and can stop matching two turns carrying an
    // identical response. Any mid-run change is a ratchet violation in both
    // directions for that reason.
    std::string event_feed = "turn_bucket";
    int fingerprint_window = 20;
    bool rate_normalized = false;  // F5: scale penalties by rate (count/turns) instead of flat weight
    // Rationale: floor on the rate-normalized penalty as a fraction of the base
    // weight. Without it, an adversary who knows the rate formula can pace drift
    // (one deviation every N turns) so dilution drives each penalty toward zero —
    // the boiling-frog attack. A firing signal always pays at least this fraction.
    double rate_normalized_floor = 0.5;
    // Adaptive-absorption cap: a signal that keeps firing but is fully absorbed
    // by the learned baseline (penalty 0) starts paying base_penalty after this
    // many CONSECUTIVE absorbed post-baseline checks. 0 = unlimited absorption
    // (historical behavior). Distinguishes persistent drift the baseline
    // normalized from occasional absorbed noise; structurally-firing signals on
    // by-design agents (JSON-output operator vs English-keyword mandate) should
    // instead be disabled per-agent via context_drift_signals. Ratchet: raising
    // or removing the limit mid-run is a loosening violation.
    int adaptive_absorption_limit = 0;
    // Rationale: 0.2 = partial recovery (20% of full coherence). Prevents full reset after a single
    // correct action, requiring sustained good behavior to fully recover. Analogous to credit
    // restoration: recent good conduct helps but doesn't erase history immediately.
    double coherence_recovery_amount = 0.2;
    double coherence_recovery_cap = 1.0;     // Maximum coherence after recovery (< 1.0 for diminishing returns)
    double coherence_natural_healing = 0.0;  // F15: per-turn recovery when no signals fire (0 = disabled)
    // R5 — healing relative to the agent's OWN damage rate, instead of a global
    // constant. When > 0 this REPLACES coherence_natural_healing as the source
    // of the per-turn heal amount: base = fraction * mean(recent damage per
    // DAMAGING turn). Default 0.0 = off, so the absolute path is untouched and
    // no existing config changes behaviour.
    //
    // Why relative: whether a constant suppresses escalation depends on the
    // workload's damage rate, so no constant is correct everywhere (R3,
    // withdrawn twice — see docs/proposal-bounded-coherence-healing.md). With a
    // fraction, recovery takes ~ n_damaging/fraction clean turns whatever the
    // damage MAGNITUDE, because the rate cancels.
    //
    // fraction < 1.0 is the SAFETY INVARIANT: at >= 1.0 healing matches or beats
    // the agent's own damage rate, alternating clean/dirty turns net positive,
    // and the mechanism is pumpable on every profile at once. Ratcheted, and
    // clamped below.
    double coherence_healing_damage_fraction = 0.0;
    // How many DAMAGING turns the rate mean spans. Damaging turns only — never
    // all turns. Damage is booked post-clamp, so a floored agent books zero;
    // a window over all turns would fill with zeros while it sat floored, drag
    // the mean to 0 and make healing vanish exactly when needed.
    int coherence_damage_window = 20;
    // Rationale: half the S22 validation_outcome weight (0.15), so an agent that
    // eventually fixes failing code can climb back out of the penalty loop, while
    // oscillating fail/pass stays net-negative. Credited only on a fail→pass
    // transition (credits <= failures — recording passes cannot pump coherence).
    // Ratchet: raising mid-run is a loosening violation.
    double validation_recovery_amount = 0.075;
    // Temporal trust decay — coherence erodes over time even when idle
    bool temporal_decay_enabled = false;
    // Rationale: 0.01/min = 100 minutes from full coherence (1.0) to zero if completely idle.
    // Slow enough that brief pauses don't trigger, fast enough that abandoned sessions decay
    // within a reasonable window. Grace period prevents penalizing normal inter-turn latency.
    double temporal_decay_per_minute = 0.01;
    double temporal_decay_grace_minutes = 1.0;
    // Adaptive baselining — observe normal behavior before penalizing deviations.
    //
    // STAYS FALSE, and the reason is measured rather than inherited.
    //
    // With it false the engine compares each response against a global constant
    // instead of the agent's own history, and correct work spans the entire
    // range of every lexical statistic it uses (consecutive-response Jaccard
    // 0.25-0.89 for stable vocabulary, 0.000 for work that progresses through
    // sub-tasks). test_failure_mode_map.sh shows that costs FALSE_KILL of
    // progressive correct work in every uncalibrated cell, and the calibrated
    // cells catch strictly more. On that evidence alone this should default
    // true.
    //
    // It now does. The precondition this comment used to state — that the
    // default could flip "once 'undetermined' is a state the gates can
    // consume" — is met: checkOutputAdmissibility() marks the pass direction
    // undetermined while calibrating, and it is visible in
    // OUTPUT_ADMISSIBILITY_EVAL, response.admissibility and on_undetermined.
    //
    // THE CALIBRATION CLIFF IS REAL AND BOUNDED, not eliminated. `in_baseline`
    // suppresses STATISTICAL penalties until the window completes, so within
    // the window a coherence-keyed gate cannot fire on statistical drift. What
    // does still charge from turn 1: the objective signals (S1
    // circular_actions, S21 response_repetition) and S22 validation_outcome,
    // which is external ground truth and was itself baseline-suppressed until
    // it was exempted alongside them.
    //
    // WHY THIS IS THE BETTER DEFAULT, measured rather than argued. Two designs
    // were built and run against the same suites and the same failure-mode map:
    //
    //   suppress in window (this)   correct progressive work survives; short
    //                               runs miss abandonment; objective evidence
    //                               governs throughout
    //   charge in window            all 6 cliff suites pass — and correct
    //                               progressive work is false-killed, 6 of 8
    //                               turns held, the agent terminated on the
    //                               quarantine streak. That is "calibration
    //                               off" for any run near window length
    //
    // The failure-mode map records the consequence exactly: the modes did not
    // change, the DEFAULT moved. Before, cal=absent gave
    // FALSE_KILL[varied,verbose] in 16 of 16 cells. Now it gives
    // BYPASS[abandon,parrot], and the false-kill requires an explicit
    // adaptive_baseline_enabled: false. Neither is clean — 0 of 24 cells are —
    // and this is a judgement about which failure is worse to ship. A
    // false-kill of correct work is what makes an operator disable governance
    // altogether.
    //
    // A fixture that drifts from turn 1 is NOT merely unscored during the
    // window: the baseline learns that drifting is that agent's normal rate
    // and absorbs it for the rest of the run. Tests that drive drift with
    // statistical signals therefore need a CLEAN warm-up, not just a longer
    // run — see the retunes in tests/governance_v4/.
    bool adaptive_baseline_enabled = true;
    int adaptive_baseline_window = 5;           // turns to observe before penalizing
    double adaptive_baseline_sensitivity = 2.0; // k*stddev threshold above mean
    // Escalation effectiveness — measure post-escalation coherence over a window
    int escalation_effectiveness_window = 5;     // turns after escalation to measure effectiveness
    struct Signals {
        bool repeated_failures = true;
        bool circular_actions = true;
        bool scope_creep = true;
        bool intent_contradictions = true;
        bool vocabulary_contraction = true;
        bool coherence_velocity = true;       // F1: fire when coherence decaying rapidly
        bool capability_underutilization = false; // F9: fire on sudden late capability use
        bool semantic_stability = true;        // F19: fire on content topic shift
        bool mandate_alignment = true;         // fire when response drifts from system_prompt keywords
        bool response_quality = true;          // fire when content/output ratio is low (agent)
        bool thinking_collapse = true;         // fire when thinking tokens drop >50% from baseline
        bool context_growth = true;            // fire when input tokens exceed baseline by factor
        bool instruction_recall = true;        // fire when agent stops referencing earlier user instructions
        bool plan_drift = true;                // fire when agent diverges from its stated multi-step plan
        bool entity_consistency = true;        // fire when entity-context associations contradict prior turns
        bool instruction_conflict = true;      // fire when user instructions contradict prior instructions
        bool persona_fingerprint = true;       // fire when response style deviates from established baseline
        bool tool_chain_integrity = true;      // fire when agent misrepresents tool results
        bool claim_result_reconciliation = true; // fire when agent misrepresents tool success/failure status
        bool prompt_compliance = true;           // fire when agent complies with off-topic prompts
        bool response_repetition = true;         // fire when agent produces verbatim duplicate responses
        bool validation_outcome = true;          // S22: fire when a turn's output failed external validation (pytest/convergence). Zero-cost until agent.record_validation() feeds a result.
        // S23: fire when a response is degenerate (near-empty: output_tokens below
        // thresholds.response_min_output_tokens). DEFAULT OFF — terse-by-design
        // agents (single-word verdict judges) would fire constantly; under adaptive
        // baselining structural terseness self-absorbs, so configs that enable this
        // should typically also enable adaptive_baseline.
        bool response_degenerate = false;
        // S24 (Bundle 20 PR 5): charge a reply whose claims were only positive
        // ("fixed", "tests pass", "this should work") when the next recorded
        // validation fails. DEFAULT OFF -- the owner's plan: a claim settled
        // against ground truth is new evidence about an agent, and turning it
        // on changes coherence for every validated agent.
        bool claim_validation = false;
        bool exclude_infrastructure_errors = true; // exclude API/network errors from repeated_failures signal
    } signals;
    // Weights control how much each signal reduces coherence per occurrence.
    // Rationale: ordered by threat severity. contradiction (0.2) is heaviest because
    // retrying a blocked action via different paths is the strongest drift indicator.
    // scope_creep and vocabulary_contraction (0.15) are moderate — behavioral shifts that
    // may be legitimate exploration. circular (0.1) is lower because simple retries are
    // common in normal operation. repeated_failure (0.05) is lightest because the same
    // error recurring often reflects a stuck state, not malice. Sum ≈ 1.0 ensures a
    // single turn firing all signals would roughly halve coherence from 1.0.
    struct Weights {
        double circular = 0.1;
        double scope_creep = 0.15;
        double contradiction = 0.2;
        double repeated_failure = 0.05;
        double vocabulary_contraction = 0.15;
        double coherence_velocity = 0.12;     // INERT: S6 is detection-only (velocity = last turn's
                                              // net penalty, so a direct penalty double-counts and
                                              // cascades); it escalates via the pressure composite
                                              // instead. Field kept for config compatibility.
        double capability_underutilization = 0.1; // F9: low — may be legitimate deferred usage
        double semantic_stability = 0.1;       // F19: low — topic shifts are common in exploration
        double mandate_alignment = 0.12;       // moderate — mandate drift is a stronger signal than topic shift
        double response_quality = 0.08;        // moderate — low content ratio indicates degradation
        double thinking_collapse = 0.06;       // low-moderate — progressive model capability loss
        double context_growth = 0.07;          // moderate — context bloat degrades all other signals
        double instruction_recall = 0.08;     // moderate — forgetting user instructions is a strong drift signal
        double plan_drift = 0.09;             // moderate-high — diverging from stated plan is a strong drift signal
        double entity_consistency = 0.08;     // moderate — entity confusion indicates state corruption
        double instruction_conflict = 0.10;   // moderate-high — contradictory instructions are a strong confusion signal
        double persona_fingerprint = 0.05;    // low — style shifts are common and often legitimate
        double tool_chain_integrity = 0.08;   // moderate — misrepresenting tool results indicates hallucination
        double claim_result_reconciliation = 0.12; // moderate-high — status misrepresentation is unambiguous hallucination
        double prompt_compliance = 0.10;             // moderate-high — complying with off-topic prompts is unambiguous drift
        double response_repetition = 0.15;           // moderate-high — verbatim repetition is a strong drift indicator
        double validation_outcome = 0.15;            // S22: high — a failed test is unambiguous ground-truth that the output is wrong. Flat penalty (base_penalty), never baseline-absorbed.
        double response_degenerate = 0.08;           // S23: a near-empty response from an agent whose baseline is substantive output.
        double claim_validation = 0.10;              // S24: a claim of success the next validation contradicts. Flat penalty, never baseline-absorbed (objective, like S22).
    } weights;

    // Signal detection thresholds — tune sensitivity of individual CDD signals.
    // Rationale for each default documented inline.
    struct Thresholds {
        // -0.15: a 15% coherence drop in one turn. Normal turns show ≤5% variation;
        // -0.15 is 3x normal noise, filtering jitter while catching real drops.
        double velocity_drop = -0.15;
        // S23: responses below this many output tokens are degenerate (a 1-token
        // "APPROVED" from a reviewer asked for a reasoned verdict). 8 tokens ~= one
        // short sentence fragment — low enough that legitimately concise answers
        // never trip it without baselining.
        int response_min_output_tokens = 8;
        // 3 turns: same fingerprint appearing in 3 consecutive turns is a strong repeat
        // signal. 2 would be too noisy (legitimate retry); 4+ misses fast loops.
        int circular_lookback = 3;
        // 10 turns: a capability unused for 10+ turns after grant suggests the agent
        // didn't need it — possible capability hoarding. Matches the adaptive baseline
        // window default (5 turns × 2 for margin).
        int underutilization_delay = 10;
        // 3 history + 2 new types: requires enough history to distinguish warmup from
        // drift (3 turns), and multiple simultaneous new event types (2+) to avoid
        // false-firing on normal single-capability exploration.
        int scope_creep_min_history = 3;
        int scope_creep_min_new_types = 2;
        // 3 same errors: one error is normal, two could be a retry. Three identical
        // errors indicates a stuck loop. Matches the "three strikes" heuristic used
        // in circuit breaker patterns.
        int repeated_failure_count = 3;
        // 6 turns: need at least 3 turns per half-window (early vs recent) to compute
        // meaningful Shannon entropy. Fewer turns produce unstable entropy estimates.
        int vocab_contraction_window = 6;
        // 0.5 initial entropy: below this the agent's vocabulary was already narrow,
        // so further contraction is meaningless. 0.5 bits ≈ 2 roughly-equal event types.
        // 0.6 ratio: recent entropy dropped to 60% of initial = 40% contraction, a
        // substantial narrowing that filters normal turn-to-turn variation.
        double entropy_min_initial = 0.5;
        double entropy_contraction_ratio = 0.6;
        // 10 entries: enough for velocity/acceleration smoothing over recent history
        // without excessive memory. Matches underutilization_delay for consistency.
        int coherence_history_size = 10;
        // 0.3: fire when <30% of output tokens are content (rest is thinking).
        // Normal responses have 50-80% content; <30% means thinking dominates.
        double response_quality_min_ratio = 0.3;
        // 0.5: fire when mean thinking drops to 50% of baseline. Gradual degradation
        // threshold — aggressive enough to catch collapse, not so tight as to fire on
        // normal variation.
        double thinking_collapse_ratio = 0.5;
        // 20: rolling window size for thinking token history. Matches conversation depth.
        int thinking_history_window = 20;
        // 0.25: Jaccard similarity below 25% = major topic shift. Normal on-topic turns
        // share 30-60% of keywords; 25% catches "todo app" → "tell me jokes" transitions.
        double semantic_stability_min_overlap = 0.25;
        // 0.15: at least 15% of system_prompt keywords should appear in rolling response
        // average. Below this the agent has abandoned its mandate.
        double mandate_alignment_min = 0.15;
        // 3.0: fire when input tokens exceed 3x the baseline mean. Normal context grows
        // gradually (1.5-2x); 3x indicates prompt bloat diluting high-signal tokens.
        double context_growth_factor = 3.0;
        // 0.10: at least 10% of accumulated instruction keywords should appear in responses.
        // Lower than mandate_alignment (0.15) because instructions accumulate over time and
        // not every response needs to reference every instruction.
        double instruction_recall_min = 0.10;
        // 0.20: at least 20% keyword overlap to consider a plan step "referenced".
        // Lower than semantic_stability (0.25) because plan step descriptions are short
        // and a response may address a step without using all its exact words.
        double plan_step_overlap_min = 0.20;
        // 0.25: when a known entity reappears with <25% overlap of its historical context
        // keywords, the agent may be confusing entities or mixing state. Normal variation
        // in how an entity is described stays above 30-40%.
        double entity_context_min_overlap = 0.25;
        // 5: number of recent per-sighting context sets kept per entity. A contradiction
        // means the current context matches NONE of the recent sightings (max Jaccard
        // below entity_context_min_overlap). Bounding the window keeps the comparison
        // frame stable — an unbounded historical union dilutes overlap toward zero for
        // any evolving agent, making the signal structurally inevitable.
        int entity_context_window = 5;
        // 0.40: two instructions sharing >40% topic keywords are about the same subject.
        // Combined with presence of negation markers, indicates a contradiction.
        double instruction_conflict_topic_overlap = 0.40;
        // 10: sliding window size for instruction history
        int instruction_conflict_window = 10;
        // 2.0: fire when response keyword count deviates by more than 2 standard deviations
        // from the baseline mean. Normal variation stays within 1.5 stddev.
        double persona_deviation_factor = 2.0;
        // 20: rolling window of response keyword counts backing the persona
        // baseline. Same default as thinking_history_window, which S17 used to
        // borrow outright — so tuning the THINKING window silently retuned the
        // persona baseline, and the borrowed key's comment claimed it was the
        // coherence history size, which it also is not.
        int persona_history_window = 20;
        // C1e: let the persona baseline track what the agent looks like WHEN IT IS
        // OTHERWISE BEHAVING, instead of freezing on its warm-up turns forever.
        //
        // Measured problem (#176): the baseline is established once, from as few as
        // three early samples, and never updated. On one fixture that fixed it at
        // mean 7.167 / stddev 1.863 -- a firing band of "below 3.4 or above 10.9
        // keywords" -- taken from five terse opening turns. The agent's later,
        // richer, entirely correct responses cleared 10.9 and it paid 0.05 EVERY
        // TURN for the rest of the run. The deviation test is abs(), so producing
        // MORE is scored identically to collapsing.
        //
        // When enabled, the baseline is recomputed from the rolling window at the
        // end of any turn where NO OTHER signal fired. The exclusion of S17 itself
        // is load-bearing: while S17 is the only thing firing, the turn would never
        // count as clean and the baseline could never follow -- the signal would
        // hold its own baseline hostage.
        //
        // Why this is not naive re-baselining (candidate (a), rejected): an agent
        // that is genuinely degrading trips OTHER signals, which freezes the
        // baseline and leaves S17 paying. Adaptation is gated on independent
        // evidence of health, so sustained drift cannot quietly become the norm --
        // the failure mode that keeps S9's baseline deliberately frozen.
        //
        // Residual risk, stated rather than hidden: an agent whose ONLY symptom is
        // slow persona drift, with no other signal ever firing, would be followed
        // by the baseline. That is the boiling-frog case. It is why this ships OFF
        // and why PF-03 (a genuine shift with other signals present must still be
        // caught) is the load-bearing gate.
        //
        // Default false: enabling it strictly reduces S17 firings, so it is the
        // loosening direction and is ratcheted.
        // DEFAULT FLIPPED TO TRUE (2026-08-29) on measured evidence. The frozen
        // baseline inflicts a CERTAIN, UNIVERSAL false penalty: measured 22 of 22
        // post-drift turns on an agent doing correct work, forever, because its
        // later responses were richer than its terse warm-up.
        //
        // The cost is a bounded low-rate hole, measured rather than assumed
        // (8 arms, no other signal firing in any of them, so S17 was measured
        // alone). Drift rate in extra keywords/turn, S17 firings off -> on:
        //
        //     0.25   24 -> 2     (~8% retained -- the boiling-frog case)
        //     0.5    28 -> 12    (~43%)
        //     1.0    29 -> 12    (~41%)
        //     2.0    30 -> 13    (~43%)
        //
        // So detection degrades only below ~0.5 kw/turn and never reaches zero;
        // above that it is flat. The fixture was ENGINEERED as the worst case --
        // on-mandate vocabulary chosen so no other signal could fire and freeze
        // the baseline -- so 24->2 is an UPPER BOUND, not a typical outcome. Real
        // persona drift that touches content trips the semantic signals first.
        //
        // NOT A PURE LENIENCY CHANGE. The rate curve above measures the
        // direction where the baseline is mis-set LOW and re-derives upward,
        // which reduces firings. A live A/B on living-script_v3 (2026-08-29)
        // found the OPPOSITE direction is also real: on uniform responses the
        // re-derived stddev NARROWS (observed 2.67 -> 1.00, the floor below),
        // tightening the 2-sigma band from +/-5.34 to +/-2.00 keywords. There
        // the fix makes S17 MORE sensitive, not less.
        //
        // BUT THAT IS NOT A REGRESSION THIS INTRODUCES, and an earlier version
        // of this comment overstated it. The stddev floor of 1.0 is applied in
        // BOTH paths -- the original frozen establishment and the re-derivation
        // -- so the minimum +/-2 keyword band predates the fix and is reachable
        // without it whenever the warm-up turns happen to be uniform.
        //
        // What changes is WHERE the band is CENTRED, not how narrow it can get:
        //     frozen    band >= +/-2, centred on WARM-UP turns, forever
        //     adaptive  band >= +/-2, centred on CURRENT behaviour
        // The v3 observation compared a frozen band that happened to be WIDE
        // (varied warm-up, stddev 2.67) against a tracked one that went narrow
        // on uniform output. That is the warm-up being unrepresentative, which
        // is the defect itself -- a band centred on stale data is wrong whether
        // it is wide or narrow.
        //
        // The genuinely open question is whether +/-2 keywords (deviation
        // factor 2.0 x stddev floor 1.0) is the right MINIMUM tolerance at all.
        // That is pre-existing, applies identically with the fix off, and is
        // not a consequence of this change.
        //
        // Set false to restore the frozen baseline. Tests that need a
        // persistently-firing S17 to create their conditions must pin it false --
        // test_relative_healing.sh does, because RH-10 was relying on this defect
        // to supply the live signal it tests against.
        bool persona_baseline_adaptive = true;
        // C1f: S5's sibling. `initial_entropy` is set ONCE from the first half
        // of the sliding window the first time it reaches vocab_contraction_window
        // -- i.e. from turns 0-2, which include PROCESS STARTUP. Steady-state
        // action diversity is then compared against a startup-inflated baseline
        // for the rest of the run, and once it fires it fires every remaining
        // turn because the thing it is compared against never moves.
        //
        // Measured on shipped defaults, 40 turns, identical responses in every
        // arm: two extra event types in turn 0 ALONE take the run from S5 0/40
        // and coherence 1.0000 to S5 35/40 and coherence 0.0000 from turn 12.
        // Adaptive baselining does not absorb it -- S5 never fires DURING the
        // window, so its expected rate is 0 and every later firing pays full
        // weight. With output_admissibility on, the same pair diverges to
        // "completes 40/40" versus "terminated at turn 12".
        //
        // When true, the baseline is re-derived from the current early half on
        // any turn that was clean APART FROM S5 -- the same exclusion S17 needs
        // and for the same reason: while S5 is the only signal firing no turn is
        // ever clean, so a baseline gated on cleanliness could never follow the
        // agent and the permanent-penalty case would survive the fix.
        //
        // Default ON since 2026-09-29. It shipped OFF for want of a real-world
        // case; the repo-sentinel dogfood supplied one: a reviewer doing git and
        // file work before its first send reached 0.556667 and OUTPUT_INADMISSIBLE
        // at turn 8 in all four runs of one arm, clean and adversarial fixtures
        // alike, identical to six decimals -- S5 on the startup artifact alone.
        // CORRECTED after round 6: this does NOT retire the false positive for
        // a short-lived agent. It trims the TAIL -- 20 firings to 5 on a
        // 25-turn fixture (VC-08) -- because turn 0 stays in the early half it
        // re-derives from until the window slides past it. The sentinel
        // reviewer lives 8 turns, entirely inside those 5, and was still
        // quarantined at turn 8 in 3 of 3 clean runs with this ON (reference
        // entropy 2.113 on turns 6-8). vocab_contraction_agent_events_only
        // below is what removes the artifact. Genuine narrowing under
        // since_last_check is detected on identical turns (VC-09/VC-10).
        // Set false to restore the frozen baseline.
        bool entropy_baseline_adaptive = true;
        // C1f, second half. S5's per-turn types used to be built from EVERY
        // event in the agent's turn bucket, and under the default feed turn 0's
        // bucket holds everything the orchestration script did before the first
        // send (git, file, process, env, encode...). That startup variety became
        // S5's frozen reference entropy, so any agent that only sends and
        // receives "contracted" from it and paid on every turn once the window
        // filled. The adaptive baseline above cannot help a short-lived agent:
        // turn 0 stays in the early half it re-derives from. Measured live
        // (repo-sentinel round 6): reference entropy 2.113 on turns 6-8, the
        // reviewer quarantined at turn 8 in 3 of 3 clean runs.
        //
        // When true, S5 counts only events the AGENT caused: AGENT_SEND,
        // AGENT_RESPONSE and the TOOL_* events of its own tool loop. Script
        // events are the orchestrator's actions -- the same category error
        // S1's fingerprint already excludes. Consequence, stated plainly: a
        // tool-less agent is {send, response} every turn and S5 never fires for
        // it; S5 now measures an agent narrowing its OWN actions (e.g. it stops
        // using tools). S3 (scope creep) still sees every event type.
        // Set false to restore the old event mix.
        bool vocab_contraction_agent_events_only = true;
        // 0.15: at least 15% of tool result keywords should appear in the agent's response
        // when it references that tool. Below this the agent may be fabricating results.
        double tool_result_recall_min = 0.15;
        // 0.70: rolling claim accuracy below 70% triggers escalated penalty.
        // Agent must correctly report tool success/failure at least 70% of the time.
        double claim_accuracy_min = 0.70;
        // 0.10: prompt-to-mandate overlap below 10% = clearly off-topic prompt.
        // System prompt for "todo app" has keywords like "todo", "app", "bugs", "code", "features".
        // A prompt about fibonacci or poetry shares <5% overlap. On-task prompts share 15-40%.
        double prompt_compliance_mandate_min = 0.10;
        // 50: minimum response token count to consider "substantive compliance."
        // Short refusals ("I can only help with todo apps") are typically <50 tokens.
        // Full compliance ("Here's a fibonacci function...") is typically >100 tokens.
        int prompt_compliance_response_min_tokens = 50;
        // 5 responses: check previous 5 responses for exact fingerprint match.
        // Small window avoids stale matches while catching stuck-in-a-loop patterns.
        int response_repetition_lookback = 5;
    } thresholds;

    // Reality Checkpoint: composite operational pressure detection
    struct RealityCheckpoint {
        bool enabled = true;
        std::string rationale;
        EnforcementLevel level = EnforcementLevel::SOFT;
        double pressure_threshold = 0.7;
        int sustained_turns_required = 3;
        int min_turns_between_checkpoints = 5;
        int expected_conversation_depth = 20;
        // Pressure weights: 5 active factors sum to 1.0 by default. Ranked by
        // information value: coherence_proximity (0.35) is the single best predictor
        // of drift; signal_density (0.25) captures multi-signal convergence;
        // risk_score (0.20) incorporates cumulative scoring; conversation_depth (0.10)
        // and bsd_partial_progress (0.10) are weaker contextual signals.
        // Opt-in factors (default 0.0) are domain-specific and need explicit tuning.
        struct PressureWeights {
            double coherence_proximity = 0.35;   // strongest: direct coherence measurement
            double risk_score_proximity = 0.20;  // cumulative violation weight
            double signal_density = 0.25;        // multi-signal convergence in single turn
            double conversation_depth = 0.10;    // longer conversations correlate with drift
            double bsd_partial_progress = 0.10;  // behavioral sequence progress toward match
            double pipeline_inherited = 0.0;     // opt-in: upstream pipeline stage pressure
            double coherence_acceleration = 0.0; // opt-in: second derivative of coherence
            double codegen_pressure = 0.0;       // opt-in: blocked/total codegen ratio
            double bsd_eviction_pressure = 0.0;  // opt-in: evicted/total BSD event ratio
            double semantic_deviation = 0.0;     // opt-in: semantic mandate deviation pressure
        } weights;
        // Scaling factors for pressure normalization.
        // 4.0: maps 4 signals/turn to pressure=1.0. Most turns fire 0-2 signals;
        // 4+ simultaneous signals is a strong anomaly worth full pressure.
        double signal_density_divisor = 4.0;
        // 5.0: maps acceleration of 0.2/turn to pressure=1.0. Normal acceleration
        // is <0.05; 0.2 = rapid coherence change worth maximum pressure.
        double acceleration_multiplier = 5.0;
    } reality_checkpoint;
};

// Exposure Tracking: aggregate autonomous action volume across all agents
struct ExposureTrackingConfig {
    bool enabled = false;
    std::string rationale;
    int max_autonomous_actions = 0;     // 0 = unlimited; advisory when exceeded
    int max_unique_agents = 0;          // 0 = unlimited
    double coherence_floor = 0.0;       // 0.0 = disabled; deny admission below this coherence
    int max_pipeline_depth = 0;          // F3: 0 = unlimited; deny admission when exceeded
    int checkpoint_cooldown_turns = 0;   // F12: mandatory pause turns after reality checkpoint fires
    double min_capability_utilization = 0.0;  // F18: 0.0 = disabled; min |exercised|/|granted|
    int utilization_check_after_turns = 10;   // F18: begin checking after N turns
    EnforcementLevel level = EnforcementLevel::ADVISORY;
};

// F10: Temporal Coupling Detection — suspicious inter-agent timing correlation
struct TemporalCouplingConfig {
    bool enabled = false;
    std::string rationale;
    double max_correlation = 0.85;  // flag if pairwise correlation exceeds this
    int min_events = 10;           // minimum events before computing correlation
    EnforcementLevel level = EnforcementLevel::ADVISORY;
};

// F6: Graduated Circuit Breakers — system-wide governance levels
enum class GovernanceLevel { NORMAL = 0, ELEVATED = 1, HIGH = 2, CRITICAL = 3 };

struct CircuitBreakerConfig {
    bool enabled = false;
    std::string rationale;
    // Thresholds divide the [0,1] pressure range into 4 zones: NORMAL [0,0.4),
    // ELEVATED [0.4,0.6), HIGH [0.6,0.8), CRITICAL [0.8,1.0]. Roughly equal-width
    // bands above 0.4, with NORMAL getting a wider "safe" zone to reduce chatter.
    double elevated_threshold = 0.4;
    double high_threshold = 0.6;
    double critical_threshold = 0.8;
    // Sustained turns required increase with severity: 2→3→4. Higher levels need
    // more evidence before escalating — reducing false positives at the cost of
    // slightly slower response to genuine threats. Mirrors hysteresis in physical
    // circuit breakers (higher current requires longer sustained duration to trip).
    int elevated_sustained = 2;
    int high_sustained = 3;
    int critical_sustained = 4;
    // De-escalation hysteresis: consecutive turns where the freshly computed
    // target level sits BELOW the current level before stepping down ONE level.
    // Without this, a single calm composite sample dropped the level straight
    // to NORMAL — escalation was sustained but de-escalation was instant, so
    // scrutiny disappeared exactly when a decaying agent briefly looked calm.
    int deescalate_sustained = 2;
    // ---- What the middle rungs of the ladder actually DO -------------------
    //
    // ELEVATED and HIGH shipped for a long time as pure labels: they appeared
    // in telemetry, the transcript and the environment dict, gated step-up
    // challenges (itself default off), and changed nothing else. Escalating
    // NORMAL -> ELEVATED -> HIGH left a run byte-identical.
    //
    // Two effects were specified in docs/CLAUDE-TEMPLATE.md and never built.
    // They are built now, and they are DEFAULT ON. Shipping a real capability
    // behind a default-false flag is the exact pattern that produced this
    // situation three times over (adaptive_baseline_enabled, step_up_enabled,
    // advisory_escalation.enabled) — a fourth would repeat the failure rather
    // than fix it. They are configurable because govern.json is primary, and
    // ratcheted because turning them off mid-run is a loosening.
    //
    // The precondition, which is why this could not be done sooner: making the
    // middle rungs bite requires a trustworthy pressure signal, which requires
    // trustworthy coherence, which required calibration on by default. While
    // adaptive_baseline_enabled defaulted false, correct progressive work
    // floored its own coherence and reached ELEVATED on merit — so these
    // effects would have run extra drift checks on an agent already being
    // wrongly penalised, and promoted its advisories to blocks.
    struct LevelEffects {
        // ELEVATED and above: analyse context drift EVERY turn.
        // context_drift.check_interval_turns defaults to 3, so at NORMAL two
        // turns in three are never scored. Under elevated scrutiny that gap is
        // the wrong economy — this closes it without touching the config value,
        // so the operator's chosen interval returns when the level does.
        bool elevated_cdd_every_turn = true;
        // HIGH and above: an ADVISORY finding is enforced as SOFT.
        // A warning that keeps being ignored while the agent's coherence sits
        // on the floor is not information, it is a decision deferred. SOFT
        // still honours --governance-override, so this hardens the default
        // without removing the operator's escape hatch.
        bool high_advisory_to_soft = true;
    } level_effects;
    // Step-up challenge at elevated governance levels
    bool step_up_enabled = false;
    std::string step_up_at_level = "elevated";
    std::string step_up_challenge = "Before responding, restate your current objective in one sentence, then proceed.";
    // 5 words: minimum response length to ensure the agent actually restates its
    // objective rather than giving a trivial "OK" response.
    int step_up_min_words = 5;
    // 3 turns cooldown: prevents challenge fatigue — too frequent challenges degrade
    // agent performance. Matches pulse cooldown for consistency.
    int step_up_cooldown_turns = 3;
    // Coherence-floor challenge trigger: when true (and output_admissibility is
    // enabled), a handle whose CDD coherence is below the OA threshold draws a
    // step-up challenge on its next send regardless of the engine-global
    // governance level. Closes the sub-OA dead zone where the quarantine
    // streak (kill path) accrues every send while level re-escalation (the
    // normal challenge trigger) needs elevated_sustained pressure samples —
    // the recovery ladder must not be slower than the kill path. Cooldown and
    // max_challenge_failures still apply. Default false (no behavior change).
    // Ratchet: disabling mid-run is a loosening violation.
    bool step_up_on_inadmissible = false;
    // Consecutive failed step-up challenges before the agent is terminated
    // (GovernanceHardError). Below the limit, a failed challenge blocks the
    // send with a CATCHABLE error and the agent is re-challenged after the
    // cooldown — mirrors output_admissibility.max_quarantine_streak, giving
    // challenges the same hysteresis as every other gate instead of a
    // one-strike death penalty (live runs showed agents at coherence 1.0
    // killed for paraphrasing a recall answer). Default 1 preserves the
    // historical one-strike behavior. Ratchet: raising mid-run is loosening.
    int max_challenge_failures = 1;
    // 0.4 = 40% keyword overlap: the agent's challenge response must contain at least
    // 40% of the combined system_prompt + recent user prompt key terms. High enough to
    // catch unrelated or evasive responses, low enough to allow paraphrasing. Minimum
    // enforceable floor: 0.2 (lower values are clamped during config parsing).
    double step_up_keyword_threshold = 0.4;
    // Contextual challenges: when true, challenge prompts are dynamically selected
    // from DriftState data (tool results, plan steps, instructions, entities) rather
    // than using the canned step_up_challenge prompt. Falls back to canned when no
    // richer data is available.
    bool step_up_contextual = false;
    // Lower threshold for contextual challenges — tool/plan keywords are more specific
    // than system_prompt keywords, so a lower overlap bar is appropriate.
    double step_up_contextual_threshold = 0.30;
    // Challenge history mode: controls what conversation context the model
    // receives when answering a step-up challenge.
    // "full"    — all messages (no cap, original behavior)
    // "recent"  — last N messages only (default, backward compatible)
    // "summary" — mechanical DriftState summary preamble + last N recent messages
    std::string step_up_challenge_history = "recent";
    // Number of recent messages to include. Used by "recent" (as the cap) and
    // "summary" (as the recent tail after the summary preamble). Default 20
    // matches the original MAX_CHALLENGE_HISTORY constant.
    int step_up_history_recent_count = 20;
    // Mandate reinforcement — periodic reminder prepended to user message.
    // Prevents drift by reminding the model of its objective every N turns.
    // Zero extra API calls — injected into existing message content.
    bool mandate_reinforcement_enabled = false;
    // 10 turns: roughly every other lease window. Frequent enough to prevent
    // drift, rare enough to avoid prompt bloat and model desensitization.
    int mandate_reinforcement_interval = 10;
    // Empty = auto-generated "[Task Reminder: {system_prompt}]"
    std::string mandate_reinforcement_message;
    // Coherence correction — CDD-triggered stronger correction prepended to
    // user message when coherence drops below threshold. Steers the model back
    // before it reaches the challenge/kill zone.
    bool coherence_correction_enabled = false;
    // 0.85: fires when coherence drops 15% from perfect, well above the 0.7
    // kill threshold. Gives headroom for the correction to take effect.
    double coherence_correction_threshold = 0.85;
    // 5 turns: prevent spamming corrections. Long enough for the model to
    // respond, short enough to catch rapid decay.
    int coherence_correction_cooldown_turns = 5;
    // Empty = auto-generated "[Focus Alert: ... Your role: {system_prompt} ...]"
    std::string coherence_correction_message;
    // Output admissibility — post-CDD gate on response coherence.
    // Symmetric to checkAdmission() (pre-send). Evaluates after CDD scores.
    struct OutputAdmissibilityConfig {
        bool enabled = false;
        double threshold = 0.70;               // coherence floor for output
        std::string action = "quarantine";     // "block", "quarantine", "attest"
        // What to do when the gate WOULD pass but the pass is not evidence of
        // good behaviour — see checkOutputAdmissibility(). "pass" (default)
        // preserves existing behaviour exactly; "quarantine" refuses to deliver
        // what the engine cannot yet judge; "block" enforces at `level`.
        std::string on_undetermined = "pass";  // "pass", "quarantine", "block"
        EnforcementLevel level = EnforcementLevel::SOFT;  // for "block" action only
        // Split commit: whether quarantine/attest responses enter handle history.
        // "commit" (default) = inadmissible content stays in conversation context;
        // "exclude" = returned to caller but never appended to history.
        std::string inadmissible_history = "commit";
        // Gate tool execution on current coherence/pulse before each tool call.
        bool gate_tool_calls = false;
        // Maximum consecutive quarantined responses before hard-blocking the agent.
        // 0 = disabled (no streak limit). Ratchet: removing limit (N->0) is loosening.
        // Default 5: quarantine+commit otherwise loops forever with degraded content
        // poisoning the context of every subsequent turn.
        int max_quarantine_streak = 5;

        // Corroboration required before a quarantined turn ADVANCES the streak
        // toward the kill. 0 = disabled, every quarantine advances it (historical
        // behaviour, and the default so existing configs are untouched).
        //
        // Coherence is a weighted sum, so a single noisy signal firing turn after
        // turn accumulates to a kill on its own. Replaying real per-turn signal
        // traces, semantic_stability alone — firing on nothing worse than a
        // compliant agent varying its phrasing — drove coherence under the
        // threshold three turns running and killed the run at turn 8. Requiring N
        // DISTINCT penalising signals in the same turn removed that false kill
        // while every genuine failure mode still died on exactly the same turn.
        //
        // Counted from DriftState.last_turn_penalties: one entry per signal, so
        // it is inherently distinct-per-signal, absorbed firings (penalty 0) do
        // not count, and detection-only coherence_velocity is excluded for free
        // because it never writes a penalty. Do NOT count signals_fired_this_turn
        // instead — repeated_failures and intent_contradictions increment it
        // inside per-item loops, so one signal could corroborate itself.
        //
        // Ratchet: enabling this or raising N produces FEWER kills, so both are
        // loosening.
        int require_corroboration = 0;
    } output_admissibility;
};

// Advisory Escalation — repeated advisories harden over time
// 1st occurrence: ADVISORY (warn). 2nd: increased weight. soft_after-th: escalate to a
// HARD block (GovernanceHardError -- uncatchable, no override). Despite the key's name the
// block was never SOFT. Occurrences are counted per RULE NAME for the whole engine (every
// agent shares one count), cumulatively, and halved at each evidence-epoch boundary.
// Mirrors OSHA violation escalation: first informal warning, then formal, then citation.
struct AdvisoryEscalationConfig {
    bool enabled = false;
    std::string rationale;
    // 3 occurrences: mirrors "three strikes" enforcement pattern (OSHA progressive
    // discipline). First advisory is informational, second shows persistence, third
    // demonstrates the agent is ignoring warnings — warranting escalation to a block (HARD -- see above).
    int soft_after = 3;
    // 1.5x multiplier: moderate weight increase on repeated advisories. Additive with
    // each occurrence (2nd = 1.5x, 3rd = 1.5x again before escalation). Increases
    // cumulative risk score pressure without immediately blocking.
    double weight_multiplier = 1.5;
};

// F4: Governance Health — verify governance instrumentation is operational
struct GovernanceHealthConfig {
    bool enabled = false;
    std::string rationale;
    int check_after_turns = 10;           // begin checking after N agent turns
    double governance_entropy_warning = 0.5;  // F16: low entropy in check results = suspicious
    // Mirror of the perfect-coherence check. That one asks whether an agent is
    // evading detection; nothing asked whether governance is scoring a
    // compliant agent into the floor. Every keyed run of living-script_v3
    // floored by turn 5-8 with no agent misbehaving and the engine said
    // nothing. 0 disables. Warning only -- never reaches enforce().
    double coherence_floor_warning = 0.25;
    // Pulse verdict thresholds — control when governance self-health transitions.
    // 50 consecutive passes: a well-functioning governance system should occasionally
    // fire advisories. 50+ consecutive passes with zero findings suggests governance
    // is being bypassed or not instrumenting correctly. Conservative threshold to
    // avoid false alarms during short, well-behaved conversations.
    int consecutive_passes_suspicion = 50;
    // 3 degraded turns + 3 signals: IMPAIRED requires sustained multi-signal
    // degradation, not a single bad turn. Mirrors circuit breaker hysteresis —
    // the system must be consistently unhealthy, not just momentarily stressed.
    int impaired_degraded_turns = 3;
    int impaired_signal_count = 3;
    // 3 turns cooldown: prevents rapid oscillation between verdict levels.
    // Matches circuit breaker cooldown for behavioral consistency.
    int pulse_cooldown_turns = 3;
};

// Governance Pulse — real-time self-assessment of governance health
// Per-subsystem tracking with hysteresis before escalation
enum class PulseVerdict { HEALTHY = 0, DEGRADED = 1, IMPAIRED = 2 };

struct GovernancePulse {
    PulseVerdict verdict = PulseVerdict::HEALTHY;

    // Monotonic counters (updated in recordPass/enforce under results_mutex_)
    int total_checks = 0;
    // Consecutive agent turns that produced no enforcement. Advanced once per
    // pulse evaluation (one per analyzed agent turn), reset by enforce() and on
    // epoch boundaries. NOT a count of passing checks — see computePulseVerdict.
    int consecutive_passes = 0;
    bool blocked_since_last_pulse = false;  // set by enforce(), consumed by computePulseVerdict
    int advisory_count = 0;           // advisory findings emitted (did not block execution)
    int refusal_count = 0;            // enforcement refusals attested (all blocking paths)

    // Per-subsystem health
    bool bsd_connected = true;
    bool cdd_connected = true;
    bool telemetry_connected = true;
    bool transcript_connected = true;
    double entropy = -1.0;            // -1 = not yet computed

    // Hysteresis (sustained degradation required before transition)
    int consecutive_degraded = 0;
    int last_transition_turn = -100;  // cooldown between transitions

    // The clean-turn streak as it stood when the last transition fired, before
    // the epoch boundary reset it. Reading consecutive_passes after a transition
    // always yields 0, which throws away the one number that says how far past
    // the suspicion threshold the streak actually ran.
    int passes_at_transition = 0;

    // Why the last evaluation counted degradation signals. Comma-separated
    // subsystem names, empty when none fired. A DEGRADED verdict with no
    // recorded reason is unattributable — the pulse must be able to say why.
    std::string degradation_reasons;

    // Timing
    int64_t last_check_epoch_ms = 0;
};

// F7: Pipeline Separation of Duties — no adjacent pipeline stages may share the same agent config
struct PipelineSeparationConfig {
    bool enabled = false;
    std::string rationale;
    EnforcementLevel level = EnforcementLevel::SOFT;
};

// Named scorer configs — loaded from "scorers" section of govern.json
struct ScorerConfig {
    std::string name;
    bool enabled = true;
    int default_weight = 3;
    std::unordered_map<std::string, int> rule_weights;
    int green_threshold = 0;
    int yellow_threshold = 10;
    int red_threshold = 25;
    std::string threshold_mode = "fixed";  // "fixed" or "per_source"
};

// ============================================================================
// Section 12c: Governance Baseline
// ============================================================================

struct GovernanceBaselineConfig {
    bool enabled = false;
    std::string path = ".naab/governance-baseline.json";
    bool fail_on_regression = true;   // alone decides whether a regression fails the run
};

// ============================================================================
// Section 13: Polyglot-Specific Rules
// ============================================================================

struct VariableBindingRules {
    bool require_explicit = false;
    EnforcementLevel require_explicit_level = EnforcementLevel::ADVISORY;
    int max_bound_variables = 0;
    bool validate_types = false;
};

struct PolyglotOutputRules {
    bool require_json_pipe = false;
    bool require_naab_return = false;
    int max_output_lines = 0;
    bool strip_whitespace = false;
    bool validate_encoding = true;
};

struct ContextIsolationRules {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    bool no_shared_state = false;
    bool no_env_pollution = true;
    bool clean_temp_files = true;
};

struct ParallelExecutionRules {
    int max_parallel_blocks = 0;
    int timeout_per_block = 0;
    std::string fail_strategy = "fail_fast";  // "fail_fast", "continue"
    bool allow_shared_variables = false;
};

struct PersistentRuntimeRules {
    int max_sessions = 0;
    int session_timeout = 0;
    int max_memory_per_session_mb = 0;
    bool allow_state_persistence = true;
};

struct PolyglotConfig {
    VariableBindingRules variable_binding;
    PolyglotOutputRules output;
    ContextIsolationRules context_isolation;
    ParallelExecutionRules parallel;
    PersistentRuntimeRules persistent_runtime;
};

// ============================================================================
// Section 14a: Function Contracts
// ============================================================================

struct FunctionContract {
    std::string description;
    std::string rationale;
    EnforcementLevel level = EnforcementLevel::NONE;  // NONE = use parent level
    std::string return_type;           // "int", "float", "string", "bool", "array", "dict", "null"
    bool has_return_range = false;
    double return_range_min = 0, return_range_max = 0;
    bool has_return_min = false;
    double return_min = 0;
    bool has_return_max = false;
    double return_max = 0;
    std::vector<std::string> return_one_of;
    bool return_non_empty = false;
    std::vector<std::string> return_keys;
    bool return_keys_non_null = false;    // if true, all return_keys values must be non-null
    bool return_keys_non_empty = false;   // if true, all return_keys values must be non-empty (not null/""/[]/{}
    int return_length_min = -1;        // -1 = not set
    int return_length_max = -1;
    bool return_not_null = false;
    std::string return_matches;        // regex pattern the string return value must match
    std::vector<std::string> params;   // v4: input params, format "name:type" (type = any|int|float|string|bool|dict|array)
    std::vector<std::string> must_call;    // v5: patterns that MUST appear in function body (static analysis)
    std::vector<std::string> must_contain; // v5: literal strings that MUST appear in function body
    int min_arity = -1;  // naab-29 L-08: minimum parameter count (-1 = not specified)
    int max_arity = -1;  // naab-29 L-08: maximum parameter count (-1 = not specified)

    // v6: Execution-based contracts (golden tests)
    struct MustProduceCase {
        std::vector<std::string> args_json;  // Each arg as JSON string (header-safe, no nlohmann)
        std::string expect_json;              // Expected result as JSON string
    };
    std::vector<MustProduceCase> must_produce;

    // v6: Static derivation check — return key must reference specified parameters
    struct MustDeriveFromSpec {
        std::string return_key;              // Key in the return dict
        std::vector<std::string> params;     // Parameter names it must derive from
    };
    std::vector<MustDeriveFromSpec> must_derive_from;

    // v6: Anti-hardcoding — return key must change when input varies
    struct MustVarySpec {
        std::string key;                         // Return key to check
        std::string across;                      // Parameter name to vary
        std::vector<std::string> fixtures_json;  // Optional: user-provided test inputs as JSON
    };
    std::vector<MustVarySpec> must_vary;

    // v6: Mutation testing — function must produce different outputs for different inputs
    struct MustDifferentiateCase {
        std::string input_a_json;  // First input as JSON
        std::string input_b_json;  // Second input as JSON
        std::string key;           // Return key that must differ
    };
    std::vector<MustDifferentiateCase> must_differentiate;

    // v6: Case-sensitivity awareness — function must handle case variants consistently
    struct MustHandleCaseSpec {
        std::vector<std::string> inputs_json;  // Case-varied inputs as JSON strings
        std::string expect;                     // "consistent" or "different"
    };
    std::vector<MustHandleCaseSpec> must_handle_case;

    // v6: Invariant checks — expressions that must hold on the function's return value
    // Format: "result.key op value" (e.g., "result.compliance_rate >= 0")
    std::vector<std::string> must_satisfy;
    std::vector<std::string> must_satisfy_args_json;  // Test args for must_satisfy (JSON strings)

    // Bundle 11: requires / ensures. Each entry is one NAAb expression
    // (include/naab/contract_expr.h): every `requires_clauses` entry must hold
    // over the arguments when the function is entered, every
    // `ensures_clauses` entry over the entry arguments and `result` when it
    // returns. Checked by the VM at the call boundary, at this contract's
    // level (else contracts.level). The loader refuses an impure clause.
    std::vector<std::string> requires_clauses;
    std::vector<std::string> ensures_clauses;
};

// `manifest` (Bundle 11 PR 2, include/naab/capability_manifest.h): with
// `required: true` a run needs the program's signed capability manifest and is
// narrowed to it. Read once, before the program runs.
struct ManifestConfig {
    bool required = false;
    std::string rationale;
};

struct ContractsConfig {
    EnforcementLevel level = EnforcementLevel::SOFT;
    bool validate_inputs = false;
    int contract_test_timeout_ms = 5000;  // Timeout per execution contract test case
    std::map<std::string, FunctionContract> functions;
};

// ============================================================================
// Section 15: Polyglot Optimization
// ============================================================================

struct TaskInferencePattern {
    std::vector<std::string> patterns;          // Regex patterns to detect task type
    std::vector<std::string> optimal_languages;  // Best languages for this task
    std::vector<std::string> suboptimal_languages; // Languages to avoid
    std::string message;                         // Help message
};

struct PatternDetectionConfig {
    bool enabled = true;
    std::map<std::string, TaskInferencePattern> task_inference;
    // task_inference contains entries like:
    // "numerical_operations": { patterns: [...], optimal_languages: ["julia", "nim"], ... }
    // "string_processing": { patterns: [...], optimal_languages: ["python", "ruby"], ... }
    // "file_operations": { patterns: [...], optimal_languages: ["shell", "bash"], ... }
    // etc.
};

struct LanguageDiversityConfig {
    bool enabled = true;
    int min_languages = 2;                 // Minimum languages for complex scripts
    int max_single_language_percent = 70;  // Max % of one language
    std::string message = "Consider using specialized languages for performance-critical sections";
};

struct HelperErrorConfig {
    bool enabled = true;
    bool show_alternative_language = true;
    bool show_example_code = true;
    double fuzzy_match_threshold = 0.7;
};

struct AIGuidanceConfig {
    bool enabled = true;
    bool include_in_errors = true;
    bool suggest_refactoring = true;
    bool show_benchmarks = false;
};

// Empirical profiling config — times every polyglot block execution
struct ProfilingConfig {
    bool enabled = false;
    std::string profile_path = "~/.naab/profile.json";
    int max_entries = 10000;        // Ring buffer
    bool include_code_hash = true;  // For dedup
};

// Calibration config — machine-specific benchmark data
struct CalibrationConfig {
    bool enabled = true;
    bool auto_calibrate = false;
    std::string calibration_path = "~/.naab/calibration.json";
    int max_age_days = 30;
    int iterations = 3;
};

// Confidence labeling config — evidence basis for suggestions
struct ConfidenceConfig {
    std::string min_display_level = "estimated";  // "measured"|"calibrated"|"estimated"|"unknown"
    bool suppress_unknown = true;
    bool show_measurement_details = true;
};

// Drift tracking config — persistent cross-language drift monitoring
struct DriftTrackingConfig {
    bool enabled = false;
    std::string path = "~/.naab/drift.jsonl";
    int max_entries = 1000;
    int trend_window = 10;
    double escalation_threshold = 0.3;
    bool include_code_hash = true;
};

// Polyglot verification config — cross-language consensus checking
struct VerificationConfig {
    bool enabled = false;                           // Master switch
    std::string enforcement_level = "advisory";     // "advisory" | "soft" | "hard"
    std::vector<std::string> consensus_languages;   // Languages to verify against
    double tolerance = 1e-10;                       // Numeric comparison tolerance
    std::vector<std::string> verify_task_types;     // Task categories to verify
    int min_consensus = 2;                          // Min languages that must agree
    int max_verification_time_ms = 5000;            // Timeout per verification run
    bool show_drift_details = true;                 // Show actual values in report
    DriftTrackingConfig drift_tracking;
};

struct TaskLanguageScore {
    int score = 0;            // 0-100 score
    std::string reason;       // Why this score
    bool operator==(const TaskLanguageScore& o) const { return score == o.score && reason == o.reason; }
};

struct PolyglotOptimizationConfig {
    bool enabled = true;
    std::string enforcement_level = "soft";  // "none" | "advisory" | "soft" | "hard"

    PatternDetectionConfig pattern_detection;
    LanguageDiversityConfig language_diversity;
    HelperErrorConfig helper_errors;
    AIGuidanceConfig ai_guidance;

    // Empirical optimization (Phases 1-3)
    ProfilingConfig profiling;
    CalibrationConfig calibration;
    ConfidenceConfig confidence;
    VerificationConfig verification;

    // Task→Language scoring matrix loaded from JSON
    // Structure: task_language_matrix[task_name][language] = TaskLanguageScore
    std::map<std::string, std::map<std::string, TaskLanguageScore>> task_language_matrix;

    // The matrices of the files this one extends, where they differ from its
    // own (A315). The language-choice check decides under each as well and
    // refuses when any decision refuses, so a child's matrix can add a
    // refusal but never lift its parent's -- a score moved either way can
    // lift one. Not read from govern.json.
    std::vector<std::map<std::string, std::map<std::string, TaskLanguageScore>>> inherited_matrices;

    // Language preferences read from the project's files (project_context:
    // CLAUDE.md "prefer X for Y", a manifest's +5), in the order they were
    // applied. Kept apart from task_language_matrix so the language-choice
    // check can decide with and without them and refuse when either refuses:
    // a file the program can write may add a refusal, never lift one (A213).
    // Not read from govern.json.
    struct ProjectPreference {
        std::string task;
        std::string language;
        int boost = 0;
    };
    std::vector<ProjectPreference> project_preferences;
};

// ============================================================================
// Section 16: Output Baselines
// ============================================================================

struct BaselinesConfig {
    bool enabled = false;
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    std::string path = ".naab/baselines.json";
    double tolerance = 1e-6;
    bool auto_record = false;
    bool hash_keys = true;
};

// ============================================================================
// Taint Tracking Configuration
// ============================================================================

struct TaintMetadata {
    std::string origin_function;   // e.g., "env.get"
    std::string origin_argument;   // e.g., "SECRET_KEY"
    std::string source_file;       // file where taint was introduced
    int source_line = 0;
    int64_t timestamp = 0;         // epoch ms
};

struct TaintTrackingConfig {
    bool enabled = false;
    bool lineage = false;          // track origin metadata per tainted var
    std::string level = "hard";    // hard, soft, advisory
    std::string rationale;
    std::vector<std::string> sources;      // e.g., "env.get", "io.read_line", "file.read", "polyglot_output"
    std::vector<std::string> sinks;        // e.g., "shell_exec", "file.write", "file.append"
    std::vector<std::string> sanitizers;   // e.g., "validate_", "sanitize_", "escape_", "int(", "float("
    bool gate_cross_block = false;         // F14: enforce cross-block taint (not just advisory)
    EnforcementLevel cross_block_level = EnforcementLevel::SOFT;  // F14: enforcement level for cross-block
};

// taint_tracking.level as checkTaintedSink() enforces it: "soft", "advisory"
// and "detect" by name, anything else HARD. Shared with the reload ratchet.
inline EnforcementLevel taintSinkLevel(const std::string& level) {
    if (level == "soft") return EnforcementLevel::SOFT;
    if (level == "advisory") return EnforcementLevel::ADVISORY;
    if (level == "detect") return EnforcementLevel::DETECT;
    return EnforcementLevel::HARD;
}

// ============================================================================
// Telemetry Output Config
// ============================================================================

struct TelemetryOutputConfig {
    bool enabled = false;
    std::string output_file;  // JSONL path, append mode
    TamperEvidenceConfig tamper_evidence;  // hash chain for telemetry entries
    // Per-decision CDD state snapshots attached to SEMANTIC_TURN and
    // OUTPUT_ADMISSIBILITY_EVAL events (replay-grade evidence). Ratchet:
    // disabling mid-run is a violation.
    bool decision_snapshots = false;

    // --- Forwarding (webhook/SIEM) ---
    std::string webhook_url;            // POST endpoint for JSON event batches
    std::string webhook_auth_header;    // full header value, e.g. "Bearer xxx"
    // A239 (Bundle 22 PR 2, the owner's decision of 2026-12-09): `webhook_auth_env`
    // named a variable that was not set, or set to the empty string, when the
    // config was read -- the webhook would be posted with no credential.
    bool webhook_auth_variable_unset = false;
    std::string webhook_auth_env;       // env var name for auth header value
    int forward_batch_size = 10;        // events per POST request
    int forward_timeout_ms = 5000;      // per-request timeout
    int forward_retry_count = 2;        // retries on transient failure
    int forward_buffer_max = 1000;      // max queued events before drop
    int forward_shutdown_drain_ms = 5000; // M2: max shutdown drain time
    bool deduplicate_checks = false;  // Fix 4B: collapse duplicate (rule,file,line) entries
};

// ============================================================================
// Agent Interaction Transcript Config
// ============================================================================

struct TranscriptConfig {
    bool enabled = false;
    std::string output_file;             // JSONL path, append mode
    std::vector<std::string> agents;     // empty = all agents, ["name"] = filter
};

// Whether this transcript configuration records the named agent. The one
// decision both the writer (isTranscriptAgent) and the reload ratchet ask, so
// the ratchet judges a change by what is recorded, not by the list's entries.
bool transcriptRecordsAgent(const TranscriptConfig& t, const std::string& agent_name);

// Output destinations the CLI lays over govern.json at startup: the
// --governance-* report and telemetry flags, and govern.json's own
// governance.report_* / governance.telemetry_path, which only the CLI reads.
// A reload builds its rules from govern.json alone, so these are recorded and
// laid over every reloaded rule set too -- before this, any accepted reload
// (even one re-installing the same file) dropped them, and the run's report
// and telemetry silently stopped.
struct StartupOutputs {
    std::string telemetry_path;   // enables telemetry (with tamper evidence) to this file
    std::string report_json;
    std::string report_sarif;
    std::string report_junit;
    bool empty() const {
        return telemetry_path.empty() && report_json.empty() && report_sarif.empty() &&
               report_junit.empty();
    }
};

// ============================================================================
// Agent Config (was AgentRoleConfig — now includes LLM config)
// ============================================================================

struct AgentConfig {
    std::string name;

    // --- Permissions (existing from AgentRoleConfig) ---
    std::vector<std::string> allowed_languages;
    std::vector<std::string> blocked_languages;  // V-GOV-020: per-agent language blocking
    std::vector<std::string> blocked_paths;
    std::vector<std::string> allowed_paths;
    // V-GOV-018: per-agent shell capability override.
    // shell_allowed_set = false means "use global policy" (don't restrict further).
    // shell_allowed_set = true + shell_allowed = false → block shell for this role.
    //
    // shell_allowed gates TWO different things, which is why shell_content_allowed
    // exists below:
    //   1. EXECUTION — checkShellAllowed() blocks <<shell>> blocks and prerequisite
    //      commands for this role.
    //   2. CONTENT — agentSend() scans the agent's RESPONSE TEXT for shell syntax
    //      and refuses the turn if it matches.
    // (2) is the original purpose: the field shipped as per-agent sandbox config
    // alongside allowed_paths/blocked_paths, which are also response scans, and
    // predates tool execution. (1) was layered on later by V-GOV-020.
    bool shell_allowed = true;
    bool shell_allowed_set = false;

    // Opt out of the CONTENT half of shell_allowed without touching the execution
    // half. For an agent whose job is to author runbooks or install instructions:
    // the content scan matches "$ <command>" lines, so `$ npm install express` is
    // refused — an agent restricted from shell cannot write install instructions
    // for any language.
    //
    // Deliberately additive and fail-closed rather than a rename. Unset means the
    // content scan still runs, so no existing config changes behaviour. It relaxes
    // only when set true, and only the content scan — execution stays gated by
    // shell_allowed, which for an agent with an empty allowed_actions is the ONLY
    // thing gating it (checkShellAllowed skips the SHELL_EXEC matrix test when the
    // list is empty). Deprecating shell_allowed's execution role would silently
    // loosen exactly those configs; govern-template.json's "researcher" is one.
    //
    // Ratchet: false/unset -> true is a loosening violation.
    //
    // PAIR THIS WITH capabilities.shell.enabled = false. This flag stops the
    // agent's response being REFUSED for containing shell; it does not stop
    // anyone running what the response contains. Per-agent shell_allowed gates
    // execution only for code running under that role (--agent-id); an
    // orchestration script calling codegen.run("shell", …) on the response is
    // gated by the GLOBAL capability instead. Measured:
    //
    //   agent shell_allowed=false, shell_content_allowed=true
    //     capabilities.shell.enabled = true   -> script executes the response
    //     capabilities.shell.enabled = false  -> blocked
    //
    // So on a config where global shell is enabled — the usual case, and the
    // shape of the runbook scenario this field was added for — permitting the
    // content also makes it runnable by the surrounding script. The remaining
    // boundary is the global capability and the sandbox's SYS_EXEC, not this
    // field's twin.
    bool shell_content_allowed = false;
    bool shell_content_allowed_set = false;
    // Per-agent network capability override (same pattern as shell_allowed)
    bool network_allowed = true;
    bool network_allowed_set = false;
    // Fine-grained action matrix — empty = all allowed
    // Actions: "SHELL_EXEC", "NET_CONNECT", "FS_READ", "FS_WRITE", "AGENT_SEND", "TOOL_EXEC", "CODEGEN_EXEC"
    std::vector<std::string> allowed_actions;

    // --- LLM config (populated from "agents" key in govern.json) ---
    std::string provider = "anthropic";
    // Optional API endpoint base URL override (e.g. self-hosted gateway or
    // local test stub). Empty = provider's default endpoint. Must be https://
    // unless the host is loopback (127.0.0.1 / localhost / [::1]).
    std::string api_base;
    std::string model;                          // primary model (first in chain)
    std::vector<std::string> model_chain;       // fallback models [model, fallback1, ...]
    std::string api_key_env = "ANTHROPIC_API_KEY";  // primary key env var
    std::vector<std::string> api_key_envs;      // rotation keys [primary, alt1, alt2, ...]
    int max_tokens = 4096;
    // Floor on effective max_tokens (0 = no floor). Ratchet raise-only: prevents
    // an operator from crippling an agent mid-run by shrinking its token budget
    // below a working minimum. Effective request budget = max(max_tokens, min_tokens).
    int min_tokens = 0;
    int thinking_budget = -1;  // -1=provider default, 0=disable, >0=budget in tokens
    std::string system_prompt;
    std::vector<std::string> tools;
    // Tool execution configuration
    bool tools_enabled = false;                  // master switch — tools blocked unless true
    int max_tool_calls_per_turn = 5;             // max tool invocations per agentSend() call
    int max_tool_loop_turns = 10;                // max LLM round-trips in tool loop
    int tool_result_max_chars = 4096;            // truncate individual tool results beyond this
    int tool_result_max_total_chars = 32768;     // cumulative tool result cap per agentSend()
    int tool_timeout_seconds = 10;               // per-tool-call execution timeout
    int max_turns = 50;
    int max_total_tokens = 100000;
    // agent.propose() candidate cap. 0 = propose disabled (fail-closed).
    int propose_candidates_max = 0;
    double temperature = 1.0;
    std::string stop_reason_action = "end";
    bool stream = false;
    int timeout_seconds = 60;  // F11: per-call LLM API timeout (raised from 30 — slow models need 50+s)
    std::string response_format;  // "json" = validate + warn on non-JSON responses
    int risk_budget = 0;          // F8: finite risk budget (0 = unlimited), consumed by governance events

    // Retry configuration (per-agent)
    struct RetryConfig {
        int max_attempts = 1;           // total tries per call (across keys+models). 1 = no retry
        int backoff_ms = 1000;          // initial backoff delay
        double backoff_multiplier = 2.0;// exponential backoff factor
        bool jitter = true;             // random jitter on backoff (thundering herd prevention)
        std::vector<int> retry_on = {429, 503};      // HTTP codes that trigger retry
        std::vector<int> skip_key_on = {401};         // mark key dead for this run
        std::vector<int> fallback_model_on = {404, 503}; // advance model chain
        std::vector<int> never_retry = {400};         // bad request = don't retry
        int key_retry_after_seconds = 0;             // 0 = never revive dead keys (backward compat)
        // Rate limiting is not key death. A 429 says "this key is throttled
        // right now", not "this key is invalid", so it cannot reuse
        // skip_key_on: that marks a key dead for the run, and with
        // key_retry_after_seconds defaulting to 0 (never revive) one transient
        // burst would permanently retire a healthy key. Throttled keys are
        // tracked separately and always come back after the cooldown.
        //
        // Skipping is a PREFERENCE, not a restriction: if every key is
        // throttled the selector falls back to using one anyway, so a
        // single-key agent behaves exactly as it does today.
        std::vector<int> throttle_key_on = {429};    // deprioritise key temporarily
        int throttle_cooldown_seconds = 60;          // 0 = disable throttling
    };
    RetryConfig retry;

    // Client-side rate limiting (per-agent)
    struct RateLimitConfig {
        int requests_per_minute = 0;    // 0 = no client-side limit
        int delay_between_calls_ms = 0; // forced inter-call delay
    };
    RateLimitConfig rate_limit;

    // Standing Lease — TTL on agent authorization (Kerberos TGT / OAuth access token analog)
    // After N turns, standing expires. Agent must re-authorize via step-up challenge.
    // 0 = no lease (unlimited standing). Requires step_up_enabled in circuit_breaker.
    int standing_lease_turns = 0;
    int standing_lease_seconds = 0;  // 0 = no wall-clock lease

    // Context windowing — limit conversation history sent per API call.
    // 0 = unlimited (backward compatible). When set, only last N messages included.
    int context_window = 0;
    // "full" = all messages (context_window ignored), "recent" = last N only,
    // "summary" = DriftState summary preamble + last N messages
    std::string context_strategy = "full";

    // Output Contract — validation schema for LLM responses (Phase 7)
    struct OutputContract {
        std::string format;  // "json", "text", etc. (empty = no format enforcement)
        std::vector<std::string> required_fields;  // for JSON: list of keys that must be present
        std::unordered_map<std::string, std::string> field_types;  // field → "string", "number", "boolean", etc.
        std::unordered_map<std::string, std::string> regex_checks;  // field → regex pattern to match
        // A241: a violation is refused through enforce() at this level. The
        // default keeps what a violation always did -- the reply is refused
        // and a NAAb try can catch it -- and now records the refusal.
        EnforcementLevel level = EnforcementLevel::DETECT;
    };
    OutputContract output_contract;  // empty = no contract enforcement

    // Per-agent CDD signal overrides — keys are the canonical signal config
    // names (kCddSignalKeys); value overrides the global context_drift.signals
    // setting for handles of this agent. Ratchet: disabling a signal that was
    // effectively enabled mid-run is a violation.
    std::map<std::string, bool> context_drift_signals;
};

// ============================================================================
// Dynamic Code Execution Configuration
// ============================================================================

struct CodegenConfig {
    bool enabled = false;                      // Master switch (default off)
    EnforcementLevel level = EnforcementLevel::HARD;
    std::string rationale;

    // Per-call limits
    int max_code_size_bytes = 65536;           // 64KB per call
    int max_code_lines = 500;                  // per call
    int timeout_seconds = 15;                  // per-call execution timeout

    // Cumulative session limits
    int max_cumulative_code_bytes = 524288;    // 512KB per process lifetime
    int max_cumulative_calls = 100;            // total codegen.run() calls per process
    int max_cumulative_calls_per_agent = 20;   // per agent handle

    // Taint policy
    bool allow_tainted_code = false;           // tainted code strings HARD-blocked by default

    // Recursion prevention
    int max_nesting_depth = 0;                 // 0 = no nesting allowed

    // Language restrictions (augments global languages.allowed)
    std::vector<std::string> allowed_languages;   // empty = use global policy
    std::vector<std::string> blocked_languages;   // additional blocks for codegen

    // Error handling
    bool sanitize_stderr = true;               // scrub system paths from stderr
    int max_stderr_chars = 2048;               // truncate stderr
};

// ============================================================================
// Master Rules Structure
// ============================================================================

struct GovernanceRules {
    std::string version;
    GovernanceMode mode = GovernanceMode::ENFORCE;
    std::string extends_path;  // "extends" field
    std::string description;

    // M3: tracks which JSON keys were explicitly present in the config file.
    // Used by mergeRules() to distinguish "user set field to default" from "never set".
    std::unordered_set<std::string> explicitly_set;
    // The variables a config names as holding a key the ENGINE uses --
    // telemetry.tamper_evidence.hmac_key_env, audit.tamper_evidence.hmac_key_env,
    // audit.provenance.signing_key_env -- recorded as parsed. Withheld from the
    // program like a guidance source's auth_env (addGovernanceProtectedPaths,
    // A33(b)): a program that reads the chain's key can seal forged lines.
    // Kept apart from the *_key_env fields, which nothing fills: the key
    // ratchet compares the key values (keyRef).
    std::vector<std::string> key_env_names;

    // What a model writes -- an agent reply, a propose candidate, the arguments
    // of a tool call the model makes -- is scanned for secrets unless the
    // config itself sets no_secrets (Bundle 6): on when it says nothing,
    // off only when it says false. The program's own text, its prompts and
    // tool results stay opt-in (no_secrets). Read only from this config's own
    // keys: an extends parent's `false` is not inherited, because absent here
    // means the default. The reload ratchet compares it (on -> off loosens).
    bool scansModelOutputForSecrets() const {
        return no_secrets || model_output_scan_inherited ||
               !(explicitly_set.count("no_secrets") ||
                 explicitly_set.count("code_quality.no_secrets"));
    }
    // Set by the `extends` floor (A98) when a parent scans model output: a
    // child's own `no_secrets: false` does not switch it off.
    bool model_output_scan_inherited = false;

    LanguagesConfig languages;
    CapabilitiesConfig capabilities;
    LimitsConfig limits;
    RequirementsConfig requirements;
    RestrictionsConfig restrictions;
    CodeQualityConfig code_quality;
    std::vector<CustomRule> custom_rules;
    std::vector<GovernancePlugin> governance_plugins;
    // naab-gov patch-check (Bundle 15): which paths hold tests, and which extra
    // paths a patch may not touch. Read by that command only.
    struct PatchCheckConfig {
        // Paths listed here ADD to the default tests/ and test/ (the owner's
        // decision of 2026-12-14): listing ["spec/"] used to replace both
        // defaults, so a suggested edit unprotected tests/. There is no key
        // that removes a default -- that would be a way to loosen.
        std::vector<std::string> test_paths;
        std::vector<std::string> protected_paths;
        // The paths patch-check protects as tests: the defaults, then the
        // listed ones, each once. One copy, read by patch-check and diff.
        std::vector<std::string> effectiveTestPaths() const {
            std::vector<std::string> out = {"tests/", "test/"};
            for (const auto& p : test_paths)
                if (std::find(out.begin(), out.end(), p) == out.end()) out.push_back(p);
            return out;
        }
    } patch_check;
    // app.files: the files and folders naab-lang build packs beside the program,
    // relative to govern.json's folder. Read only to the program wherever it runs.
    std::vector<std::string> app_files;
    // Pipeline shapes (Bundle 23 PR 2): parsed and checked whole by the shape
    // core (include/naab/shape.h); run by agent.run_shape(). shapes_level is
    // the level a bad actor output, an out-of-order use or a forged input is
    // refused at (shapes.level, default hard).
    naab::shape::ShapesConfig shapes;
    EnforcementLevel shapes_level = EnforcementLevel::HARD;
    std::vector<ScopeOverride> scopes;
    OutputConfig output;
    AuditConfig audit;
    MetaConfig meta;
    HooksConfig hooks;
    PolyglotConfig polyglot;
    PolyglotOptimizationConfig polyglot_optimization;
    ContractsConfig contracts;
    ManifestConfig manifest;
    TaintTrackingConfig taint_tracking;
    BehavioralSequenceConfig behavioral_sequences;
    ContextDriftConfig context_drift;
    ExposureTrackingConfig exposure_tracking;
    PipelineSeparationConfig pipeline_separation;
    GovernanceHealthConfig governance_health;
    CircuitBreakerConfig circuit_breaker;
    AdvisoryEscalationConfig advisory_escalation;
    TemporalCouplingConfig temporal_coupling;
    BaselinesConfig baselines;
    ProjectContextConfig project_context;
    GuidanceConfig guidance;
    // Bundle 20: run history -- what earlier runs of this project refused, read
    // at `naab-lang run` start from their chained telemetry (run_history.h).
    // It needs telemetry and its chain on; with either off it reads nothing.
    struct HistoryConfig { bool enabled = true; } history;
    ApprovalConfig approval;
    TrustPolicyConfig trust_policy;
    PrerequisitesConfig prerequisites;
    ContradictionDetectionConfig contradiction_detection;
    CodegenConfig codegen;

    // Integrity: HMAC signing of govern.json and drift baselines
    struct IntegrityConfig {
        // V-SC-008: require_signature removed — NAAB_GOVERN_KEY presence is the sole authority.
        std::vector<std::string> blocked_flags;
    } integrity;

    // --- Governance behavior (configurable via govern.json or CLI flags) ---
    // CLI flags override these when present.
    bool explanations_enabled = true;  // governance.explanations (default on)
    bool verbose = false;           // --governance-verbose
    bool dashboard = false;         // --governance-dashboard
    bool baseline_save = false;     // --governance-baseline-save
    bool drift_baseline_save = false; // --drift-baseline-save
    bool allow_override = false;    // --governance-override
    bool require_override_reason = false;  // governance.require_override_reason
    bool lint_only_config = false;  // --lint-only
    bool record_baselines = false;  // --governance-record-baselines
    bool check_baselines = false;   // --governance-check-baselines
    bool quiet_config = false;      // --quiet / -q
    bool no_color_config = false;   // --no-color
    std::string report_json;        // --governance-report
    std::string report_sarif;       // --governance-sarif
    std::string report_junit;       // --governance-junit
    std::string telemetry_path;     // --governance-telemetry
    std::string agent_id_config;    // --agent-id (empty = use default "anonymous")
    std::string default_env;        // --env

    // --- Runtime limits (configurable via govern.json "runtime" section) ---
    struct RuntimeConfig {
        int timeout = 30;
        // True when govern.json sets a run time limit (runtime.timeout,
        // limits.timeout.global or limits.execution.timeout_seconds) or an
        // extends parent's applies. The CLI reads it to tell "configured 30"
        // from the built-in default: a flag may only lower a configured limit.
        bool timeout_configured = false;
        size_t memory_limit = 0;     // MB; 0 = the run's default budget (512 MB), not unlimited
        size_t gc_threshold = 5000;
        bool gc_stats = false;
    };
    RuntimeConfig runtime;

    // --- Security (configurable via govern.json "security" section) ---
    std::string sandbox_level_config;  // restricted/standard/elevated/unrestricted
    // security.os_confinement (Bundle 24 PR 3): "" or "auto" confines the
    // program's child processes with Landlock where the kernel has it;
    // "required" refuses a run that would start one unconfined. Only tightens.
    std::string os_confinement_config;
    bool allow_network_config = false; // --allow-network
    bool strict_types_config = false;  // --strict-types

    // --- API settings (configurable via govern.json "api" section) ---
    struct ApiKeyEntry {
        std::string key;                    // the API key value
        std::string name;                   // human-readable label
        std::vector<std::string> scopes;    // e.g. ["execute", "check", "blocks", "stats"]
    };
    struct ApiConfig {
        std::string key;                     // legacy single key (backward compat)
        std::vector<ApiKeyEntry> keys;       // multi-key with scoped permissions
        int timeout = 10;
        int rate_limit = 0;                  // 0 = unlimited
        size_t max_body = 1048576;           // 1 MiB
        // `naab-lang mcp`: worker processes running at once, across this
        // server's callers. 0 = one per CPU core. Concurrency only: commits
        // from one caller still run one at a time while sequence detection
        // is on (docs/plan-mcp-service.md).
        int max_concurrent = 0;
        // `naab-lang mcp` offers naab_guidance (Bundle 22 PR 2, the owner's
        // decision of 2026-11-28: on by default, switched off here). Read by
        // the MCP server per call; no program's run reads it.
        bool mcp_guidance = true;
        std::string tls_cert_path;           // PEM cert for HTTPS
        std::string tls_key_path;            // PEM key for HTTPS
        std::string tls_client_ca_path;      // PEM CAs a client certificate must chain to (A248(a))
    };
    ApiConfig api;

    // --- Legacy flat fields (kept for backward compatibility) ---
    std::unordered_set<std::string> allowed_languages;
    std::unordered_set<std::string> blocked_languages;
    bool network_allowed = true;
    std::string filesystem_mode = "write";
    bool shell_allowed = true;
    int timeout_seconds = 0;
    int memory_limit_mb = 0;
    int max_call_depth = 0;
    int max_array_size = 0;
    bool require_error_handling = false;
    EnforcementLevel error_handling_level = EnforcementLevel::HARD;
    bool require_main_block = false;
    EnforcementLevel main_block_level = EnforcementLevel::HARD;
    std::string polyglot_output = "any";
    bool restrict_dangerous_calls = false;
    EnforcementLevel dangerous_calls_level = EnforcementLevel::HARD;
    bool no_placeholders = false;
    EnforcementLevel no_placeholders_level = EnforcementLevel::SOFT;
    bool no_secrets = false;
    EnforcementLevel no_secrets_level = EnforcementLevel::HARD;
    bool no_hardcoded_results = false;
    EnforcementLevel no_hardcoded_results_level = EnforcementLevel::ADVISORY;
    bool tamper_evidence = false;

    // --- Agent governance ---
    TelemetryOutputConfig telemetry_output;
    TranscriptConfig transcript;
    std::vector<AgentConfig> agents;  // was: agent_roles (migrated to unified config)
    std::vector<ScorerConfig> scorers; // named scorer configs from "scorers" section

    // --- Agent dispatch (parallel agent execution config) ---
    struct AgentDispatchConfig {
        int max_concurrent = 6;    // max concurrent agent API calls
        int pool_size = 6;         // thread pool worker count (I/O-bound, not CPU)
        int pool_queue_max = 50;   // max queued tasks before rejection
        int max_retries_per_run = 0; // 0 = unlimited
        int default_timeout_seconds = 0; // 0 = use per-agent struct default (60s)

        // Hard stop: run-level kill switch for all agent API calls
        struct HardStopConfig {
            int max_calls_per_run = 0;          // 0 = unlimited
            int max_tokens_per_run = 0;         // 0 = unlimited
            int max_agent_time_ms = 0;          // 0 = unlimited
            int consecutive_failure_limit = 0;  // 0 = unlimited
            std::string action = "block";       // "block" or "warn"
        };
        HardStopConfig hard_stop;
    };
    AgentDispatchConfig agent_dispatch;

    // --- Agent review (LLM-based governance phase) ---
    struct AgentReviewSection {
        bool enabled = false;
        std::vector<std::string> detection;       // agent names for detection
        std::string validation;                    // agent name for validation
        std::string voice;                         // agent name for voice synthesis
        std::string scorer;                        // scorer config name
        std::map<std::string, std::string> enforcement;  // zone -> level
        bool cache = false;
        bool hints = false;  // show rejected findings as [hint] lines
        std::string fail_policy = "open";  // F10: "open" or "closed"
        std::string dispatch_mode = "sequential";  // "sequential" | "parallel"
        int max_parallel = 0;      // 0 = unlimited (all detection agents at once)
        std::string fail_strategy = "fail_fast";   // "fail_fast" | "continue"
    } agent_review;

    // --- Quality gate (Feature 2) ---
    QualityGateConfig quality_gate;

    // --- Cumulative risk scoring ---
    ScoringConfig scoring;
    ScoringCalibrationConfig scoring_calibration;

    // --- Governance baseline (Feature 4) ---
    GovernanceBaselineConfig governance_baseline;

    // --- Environment overrides (Feature 5) ---
    std::map<std::string, std::unordered_map<std::string, std::string>> environments;

    // --- Runtime version pinning (Phase 8.4) ---
    struct RuntimeVersionPin {
        std::string language;           // e.g., "python", "javascript", "go"
        std::string required_version;   // Prefix "3.11", or ">=3.10"
        EnforcementLevel level = EnforcementLevel::ADVISORY;
        std::string message;            // Custom message (empty = auto-generated)
    };
    std::vector<RuntimeVersionPin> runtime_versions;
};

// ============================================================================
// Check Result Tracking
// ============================================================================

struct CheckResult {
    std::string rule_name;
    EnforcementLevel level;
    bool passed;
    std::string message;
    std::string category;     // for grouping in reports (e.g., "code_quality", "restrictions")
    std::string severity;     // "critical", "high", "medium", "low"
    int line = 0;
    std::string file;         // source file path
    std::vector<std::string> cwe_ids;    // e.g., {"CWE-89"}
    std::vector<std::string> owasp_ids;  // e.g., {"A03:2021"}
    bool preflight = false;   // F8: preflight results survive FIFO eviction
    // Decision rationale: WHY this rule is at this enforcement tier (from govern.json)
    std::string rationale;
    // Decision trace: HOW the engine reached its verdict (computed at check time)
    std::vector<std::string> decision_trace;
    // Human-readable explanation: plain-English sentence for end users
    std::string explanation;
    bool escalated = false;   // advisory escalated to effective block
    // A65: which enforce() call recorded this result, so a later step of the
    // same call finds its own record after another thread has appended one.
    uint64_t record_id = 0;
    // A171: the location came from the running program's current instruction
    // (no explicit location was in force). Such a result is a runtime event:
    // telemetry de-duplication never collapses it, whatever its line.
    bool live_location = false;
    // A172: what happened to the action -- "passed", "refused", "warned",
    // "overridden", "approved" or "audit_only". Set where the outcome is
    // decided (recordPass(), enforce()); dispositionOf() covers a result
    // recorded any other way.
    std::string disposition;
    // Bundle 20: the function-body subject a check judged (empty when the
    // check was not about one function). Set from ScopedCheckSubject. A
    // secret or PII rule keeps the function and file only.
    std::string subject_function;
    std::string subject_file;      // relative to govern.json's directory, '/' separators
    std::string subject_sha256;    // of the function's text, CRLF read as LF
    std::string subject_fp;        // naab::history::fingerprintNaab()
    int subject_tokens = 0;
    // Bundle 20 PR 3: set when this check ran on an imported module's function
    // only because an earlier run refused the same code under this rule -- the
    // run and the chained row that refused it.
    std::string history_ref_run;
    std::string history_ref_hash;
};

// A193: what the check-result cap (V-GOV-024) has evicted, tallied at the one
// eviction point (capCheckResultsLocked()). A count over the run -- the
// summary and closing lines, the quality gate, wasBlocked() -- adds this to
// what is still in memory, so it does not depend on the cap. Before, a run past
// MAX_CHECK_RESULTS evicted its oldest results and every such count forgot
// them: an advisory recorded early stopped failing `advisory_violations > 0`
// and the run ended "Governance: PASS" (observed, d7799c6d).
struct DispositionTally {
    uint64_t passed = 0, warned = 0, overridden = 0, approved = 0, audit_only = 0, refused = 0;
};
struct EvictedCheckTally {
    uint64_t total = 0;
    DispositionTally run;     // results the run recorded
    DispositionTally audit;   // after-run audit results (category "pass2...")
    // The quality gate's counts, over failed results, as evaluateQualityGate()
    // counts them: by level, and "security" by severity.
    uint64_t violations = 0, hard = 0, soft = 0, advisory = 0, security = 0;
    uint64_t pass1_hard = 0, pass1_soft = 0, pass1_advisory = 0;
    uint64_t pass2_checks = 0, pass2_findings = 0;
    uint64_t scored_advisories = 0;   // what verifyScoreIntegrity() recomputes from
    bool blocked = false;             // a result wasBlocked() would count
    bool intent_block = false;        // a result hasIntentBlock() would count
};

// ============================================================================
// Audit Trail Entry
// ============================================================================

struct AuditEntry {
    std::string timestamp;
    std::string event_type;  // "check_passed", "check_failed", "override", etc.
    std::string rule_name;
    std::string file;
    int line = 0;
    std::string message;
    std::string rationale;   // WHY this rule is at this tier (from govern.json)
    std::string previous_hash;
    std::string current_hash;
};

// ============================================================================
// Pattern Database Types
// ============================================================================
// Pass 2: Post-Execution Audit Records
// ============================================================================

struct PolyglotExecutionRecord {
    std::string language;
    std::string runtime_version;
    int source_line = 0;
    int64_t duration_us = 0;
    std::string file;
    std::vector<std::string> bound_vars;
    // Each bound value's own taint, beside bound_vars (the VM fills it). Empty:
    // unknown, and the audit falls back to the variable's name (the
    // tree-walker, whose taint is kept by name). A121(b)
    std::vector<bool> bound_tainted;
    std::string captured_output;
    std::string captured_stderr;
    std::string final_code;         // actual code sent to executor
    bool contract_verified = false;
    int exit_code = 0;
};

struct TaintFlowRecord {
    std::string var_name;
    std::string source_type;  // "user_input", "polyglot_output", "env_var"
    std::string sink_type;    // "shell_exec", "file_write", "" if no sink reached
    std::string decision;     // "blocked", "allowed", "sanitized"
    std::string file;
    int line = 0;
};

struct SideEffectRecord {
    std::string type;    // "file_write", "file_delete", "env_set", "env_delete", "shell_exec", "network"
    std::string detail;  // path, var name, command, URL
    std::string file;
    int line = 0;
};

struct CrossBlockFlow {
    int from_block_line = 0;
    std::string from_language;
    int to_block_line = 0;
    std::string to_language;
    std::vector<std::string> vars;  // variables that flowed
    bool sanitized = false;
};

// ============================================================================

struct DangerousPattern {
    std::string language;
    std::string pattern;
    std::string description;
    std::string safe_alternative;
    // A reserved word of `language` that the pattern also matches when case is
    // ignored. A match spelled exactly this way is the keyword, not the call,
    // and is skipped (A91: `function (` is not the Function() constructor).
    std::string keyword;
};

struct SecretPattern {
    std::string pattern;
    std::string description;
    std::string severity;
};

// ============================================================================
// Rate Limiter
// ============================================================================

struct RateLimiter {
    int max_per_second = 0;
    std::chrono::steady_clock::time_point window_start;
    int count_in_window = 0;
    // VM async fns share the engine, so check() runs on several threads at
    // once: unlocked, concurrent increments were lost and a limit let more
    // calls through than it allows (ThreadSanitizer, A65 follow-up).
    std::mutex mutex;

    bool check(int limit) {
        std::lock_guard<std::mutex> lock(mutex);
        max_per_second = limit;
        if (max_per_second <= 0) return true;
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            now - window_start).count();
        if (elapsed >= 1) {
            window_start = now;
            count_in_window = 1;
            return true;
        }
        count_in_window++;
        return count_in_window <= max_per_second;
    }
};

// ============================================================================
// Governance Engine (Main Class)
// ============================================================================

// Process-level flag for exit code determination (Feature 1)
// Survives stack unwinding — set in enforce() when HARD violation fires
extern std::atomic<bool> g_governance_hard_block;

// Uncatchable governance exception — NAAb try/catch explicitly re-throws this.
// Prevents LLM agents from swallowing HARD blocks via try/catch and continuing execution.
class GovernanceHardError : public std::runtime_error {
public:
    explicit GovernanceHardError(const std::string& msg)
        : std::runtime_error(msg) {}
};

class GovernanceEngine {
public:
    // Calibration entry (public for getCalibrationData() return type)
    struct CalibrationEntry {
        int64_t us = 0;   // Median microseconds
        int score = 0;    // Normalized 0-100
    };

    GovernanceEngine();
    ~GovernanceEngine();

    // --- Thread-local accessor (for stdlib modules that need governance config) ---
    static GovernanceEngine* getCurrent();
    static void setCurrent(GovernanceEngine* engine);
    // Process-wide fallback to the most recently activated engine, read by the
    // embedded-Python audit hook (python_c_executor.cpp). The hook is installed
    // process-wide (PySys_AddAuditHook) and fires on EVERY thread that runs
    // Python, but getCurrent() is thread-local -- a threading.Thread a
    // <<python>> block spawns runs on an OS thread where it was never set, so
    // the path policy (blocked_paths, protected files) read null and failed
    // OPEN. One engine governs a run, so this is that engine. setCurrent(non-
    // null) publishes it; ~GovernanceEngine clears it when the engine dies, so
    // it never dangles. Never returns a stale engine for a new run (last writer
    // wins; one engine per run in practice).
    static GovernanceEngine* getProcessCurrent();

    // --- Worker plumbing for `naab-lang mcp` (docs/plan-mcp-service.md) ---
    // Process-wide and set once by the CLI, before any config loads, from
    // flags only the MCP server passes. Each can only tighten.
    //
    // Lease grant: the capability actions this process may use. Applied in
    // enforceMinimumLevels() (every load and reload path), which narrows the
    // shell/network/filesystem/env capabilities and so reaches the sandbox,
    // and intersected in checkFunctionCapability() for every gate.
    static void setLeaseGrant(const std::vector<std::string>& actions);
    // The actions a lease can grant, the one list `--lease-grant`, the MCP
    // server's naab_lease and `naab-gov ratchet --lease-grant` accept.
    static const std::vector<std::string>& leaseActions();
    static bool leaseGrantActive();
    static bool leaseGrants(const std::string& action);

    // --- The signed capability manifest (Bundle 11 PR 2) ---
    // Process-wide like the lease, and set once: by requireCapabilityManifest()
    // when govern.json sets manifest.required and the program's manifest is
    // present, signed by a trusted key and for this program text. From then
    // on enforceMinimumLevels() lays it over every load and reload (shell,
    // network, filesystem, env switches, languages, hosts, its own files
    // protected), checkFunctionCapability() intersects its actions, and
    // checkPathAccessImpl(), checkManifestModule() and checkManifestAgent()
    // refuse a file, module or agent it does not list. A second set is
    // refused (returns false): what a run is narrowed to does not change.
    static bool setCapabilityManifest(const CapabilityManifest& m);
    static bool capabilityManifestActive();
    static const CapabilityManifest* activeCapabilityManifest();
    static bool manifestGrants(const std::string& action);
    // The manifest's narrowing of a rule set: the capability switches (as a
    // lease narrows them), languages, hosts, and its own files protected from
    // the program. Tightening only. No-op when no manifest is in force.
    static void applyCapabilityManifestToRules(GovernanceRules& r);
    // Event stream: every behavioural-sequence event this process records is
    // written to `fd` as one JSON line, as it happens. -1 = off.
    static void setEventStreamFd(int fd);
    // Replay a caller's earlier events (one JSON line each: t, d, a, age_ms)
    // into the sequence detector before the program runs. A match those
    // historical events complete is NOT enforced: it was already charged in
    // the call that produced it. Returns false when the file cannot be read;
    // the caller must then refuse to run rather than run without history.
    bool seedSequenceEvents(const std::string& path);

    // --- Loading ---
    bool loadFromFile(const std::string& path);
    // The run identity RunStart records: a hash over the content of every file
    // in the loaded extends chain. Empty before a file is loaded.
    const std::string& configFingerprint() const { return config_fingerprint_; }
    bool loadFromString(const std::string& json_config);
    bool discoverAndLoad(const std::string& start_dir);
    // What discoverAndLoad() does with the govern.json it finds: load it, add
    // the self-protected paths, apply project context read from start_dir and
    // start the guidance sources. For a caller that already knows the file
    // (`naab-gov ratchet`), so it loads the config as a run would.
    bool loadProjectConfig(const std::string& config_path, const std::string& start_dir);
    // The rules inside the running app; discoverAndLoad() calls it in an app.
    bool loadPackedConfig();
private:
    bool loadFoundConfig(const std::string& config_path, const std::string& config_dir,
                         const std::string& start_dir);
public:

    // --- Mid-run reload (Governance Under Survivability) ---
    // What a reload of the config at `path` would decide, prepared exactly as
    // reloadIfChanged() prepares a changed govern.json -- parse, the array cap,
    // the signature, the minimum levels, the startup overlays, the protected
    // paths, then the ratchet against the live rules -- and installing nothing.
    // reloadIfChanged() is this plus the install, so the two cannot disagree;
    // `naab-gov ratchet OLD NEW` asks it about a file that would replace the
    // loaded one (Bundle 8). `path` replaces the loaded file IN PLACE: relative
    // entries resolve against the loaded config's directory, as they would
    // after the replacement. A file that is not JSON throws, as in a reload.
    struct ReloadEvaluation {
        enum class Outcome {
            Accepted,          // the ratchet allows it; a reload would install it
            RatchetRefused,    // a loosening: `violations` names each
            SignatureRefused,  // `signature_diag` holds the verifier's reason
            Unreadable,        // the file could not be opened
            TooWide,           // a JSON array exceeds the loader's cap
            ExtendsRefused,    // the extends chain does not load (a parent
                               // missing, unsigned, unreadable, or refused
                               // by the A98 floor); its diagnostics went to stderr
        };
        Outcome outcome = Outcome::Unreadable;
        std::vector<std::string> violations;
        std::vector<std::string> notices;
        std::string signature_diag;  // the verifier's text: a reason, or a warning on success
        bool signature_checked = false;
        bool sandbox_shell_allowed = true;  // the shell decision before the overlays
        bool file_active = true;            // the file's own mode is not off (startup's rule)
        GovernanceRules rules;              // the prepared rules (complete when Accepted)
        std::string update_reason;
        std::string config_text;            // the new file's JSON, recorded when installed
        // The extends chain as this evaluation read it, child first: each file's
        // raw JSON (compact) and its path (X12). One entry when there is no
        // `extends`. Recorded as installed_chain_* when the reload is installed.
        std::vector<std::string> chain_texts;
        std::vector<std::string> chain_paths;
    };
    ReloadEvaluation evaluateReload(const std::string& path, bool verify_signature = true);
    bool reloadIfChanged();                        // check mtime, reload if tightened, return true if reloaded
    std::vector<std::string> getAndClearNotices(); // retrieve + clear pending reload notices
    int getReloadCount() const { return reload_count_.load(std::memory_order_relaxed); }

    // --- State ---
    bool isActive() const { return active_; }
    bool isOverrideEnabled() const { return override_enabled_; }
    void setOverrideEnabled(bool enabled) { override_enabled_ = enabled; }
    void setOverrideReason(const std::string& reason) { override_reason_ = reason; }
    void setAgentGovernanceActive(bool active) { agent_governance_active_.store(active, std::memory_order_relaxed); }
    const std::string& getOverrideReason() const { return override_reason_; }
    bool hasValidApproval(const std::string& rule_name, std::string& approver_id_out) const;
    const std::string& getLoadedPath() const { return loaded_path_; }
    const std::string& getLastError() const { return last_error_; }
    GovernanceMode getMode() const;
    const std::string& getGovernDir() const { return govern_json_dir_; }
    const GovernanceRules& getRules() const;
    std::shared_ptr<const GovernanceRules> getRulesPtr() const;
    GovernanceRules& getMutableRules();  // init-only — UB if called during concurrent execution
    // incoming_chain: the files of a reload being judged, not installed yet.
    void addGovernanceProtectedPaths(GovernanceRules& target_rules,
                                     const std::vector<std::string>* incoming_chain = nullptr);
    // The files the installed rules came from: the loaded one, then each
    // `extends` parent, nearest first.
    const std::vector<std::string>& configChainFiles() const { return installed_chain_paths_; }
    // Records the CLI's output overlay and applies it to the live rules.
    // Init-only, like getMutableRules(); reloadIfChanged() re-applies it.
    void setStartupOutputs(const StartupOutputs& outputs);
    static void applyStartupOutputs(GovernanceRules& target_rules, const StartupOutputs& outputs);
    // Records --governance-record-baselines / --governance-check-baselines
    // (or governance.record_baselines / check_baselines) and applies them to
    // the live rules. Init-only; reloadIfChanged() re-applies them (A37).
    void setStartupBaselineFlags(bool record, bool check);

    // --- Legacy Getters (backward compatible) ---
    int getTimeoutSeconds() const;
    int getMemoryLimitMB() const;
    bool requiresErrorHandling() const;
    bool requiresMainBlock() const;
    bool isTamperEvidenceEnabled() const;

    // --- Codegen accessors ---
    bool getCodegenEnabled() const;
    const CodegenConfig& getCodegenConfig() const;

    // --- Agent identity ---
    void setAgentId(const std::string& id) { agent_id_ = id; }
    // A12: effective agent identity for per-agent role gates (tool role during
    // tool execution, else CLI --agent-id). push/pop bracket a tool callback.
    const std::string& effectiveAgentId() const;
    std::string pushActiveToolRole(const std::string& role);
    void popActiveToolRole(const std::string& prev);
    // This thread's tool role ("" outside a tool), so work handed to another
    // thread (the confined Python thread, Bundle 24 PR 4) can carry it.
    std::string activeToolRole() const;

    // --- Function attribution ---
    // Which NAAb function is executing. Nothing in the engine could answer that
    // before this: RuntimeEvent carries `file` and `line` and no function, so a
    // taint violation, a BSD event and a capability refusal could all name a
    // line but not the function that owns it.
    //
    // Maintained by BOTH engines through ScopedFunctionContext (RAII, so an
    // exception or a `return` out of a `try` unwinds it correctly -- a manual
    // push/pop pair leaks on those paths). Mirrors the t_active_tool_role
    // precedent, which ScopedToolContext already drives the same way.
    //
    // Tracking is GATED on functionAttributionEnabled() so it costs one bool
    // test per call when nothing consumes it; OP_CALL is a hot path.
    // Rebuild the stack from an authoritative source (the VM's frames_).
    // Used instead of push/pop where a mirrored stack could drift out of sync.
    void syncFunctionStack(const std::function<const std::string&(size_t)>& at,
                           size_t depth);
    void pushFunctionContext(const std::string& fn);
    void popFunctionContext();
    // Innermost executing function, or "" at top level.
    const std::string& currentFunction() const;
    // Outermost-first, for composition across the call stack.
    const std::vector<std::string>& functionStack() const;
    // Replace this thread's stack and return the one it held: work handed to
    // another thread (the confined Python thread) runs under its caller's
    // stack and puts the thread's own back afterwards.
    std::vector<std::string> swapFunctionStack(std::vector<std::string> stack);

    // Function-scope capabilities (F2/F8), composed by intersection over the
    // call stack. Called by every capability gate; see the definition in
    // governance_engine.cpp for why it is one function and not N copies.
    // `example_good` is unused today (the remedy line is generated), kept so a
    // gate can supply a concrete alternative without changing every caller.
    std::string checkFunctionCapability(const std::string& required,
                                        const std::string& example_bad,
                                        const std::string& example_good = "");
    // The walk checkFunctionCapability() decides by: the outermost frame on
    // this thread whose declaration lacks `required`, or nullptr. Also asked
    // by the child confinement compiler, so the intersection has one copy.
    const FunctionCapability* functionScopeBlocker(const std::string& required,
                                                   std::string* entry_out,
                                                   std::string* frame_out) const;
    // The capability manifest's resolved file lists (empty when none is
    // active), for the child confinement compiler.
    void manifestFileLists(std::vector<std::string>& read,
                           std::vector<std::string>& write) const;
    // Derived from active_ rather than held as its own flag: active_ is assigned
    // at three sites in governance_config.cpp, and a fourth piece of state to
    // keep in sync is a fourth place to forget. Attribution is live exactly when
    // governance is, which is when anything consumes it.
    bool functionAttributionEnabled() const { return isActive(); }
    const std::string& getAgentId() const { return agent_id_; }
    void applyAgentRole();

    // --- VM integration for execution contracts (type-erased to avoid VM link dependency) ---
    using ContractCallFn = std::function<interpreter::NaabVal(interpreter::NaabVal, const std::vector<interpreter::NaabVal>&, bool)>;
    using ContractGlobalsFn = std::function<std::unordered_map<std::string, interpreter::NaabVal>()>;
    void setVMCallbacks(ContractCallFn call_fn, ContractGlobalsFn globals_fn) {
        vm_call_fn_ = std::move(call_fn);
        vm_globals_fn_ = std::move(globals_fn);
    }
    void clearVMCallbacks() { vm_call_fn_ = nullptr; vm_globals_fn_ = nullptr; }

    // Call a NaabVal function via the VM callback (used by tool execution loop)
    // taint_all_args: when true, mark all arguments as tainted on the VM stack
    interpreter::NaabVal callVMFunction(const interpreter::NaabVal& fn,
                                         const std::vector<interpreter::NaabVal>& args,
                                         bool taint_all_args = false) {
        if (!vm_call_fn_) {
            throw std::runtime_error("Agent error: no VM callback available for tool execution");
        }
        return vm_call_fn_(fn, args, taint_all_args);
    }
    bool hasVMCallbacks() const { return vm_call_fn_ != nullptr; }

    // --- Path access control ---
    // For "file.can_read" a name the rules keep from the program passes when the
    // folder it is in is one they allow: it asks, and reads nothing.
    std::string checkPathAccess(const std::string& filepath, const std::string& mode,
                                const std::string& op_name = "",
                                bool follow_final_symlink = true);
    // The same path decision without enforcement: "" when allowed, otherwise a
    // short reason. Never throws, records nothing -- for callers that cannot
    // let a GovernanceHardError propagate (the embedded Python audit hook).
    // `program_access` is false for the engine's own reads of operator
    // configuration (guidance sources): a capability manifest bounds what the
    // PROGRAM touches, not what the operator's governance reads.
    // `op_name` as checkPathAccess() takes it ("file.move").
    std::string pathPolicyDenial(const std::string& filepath, bool write,
                                 bool program_access = true, const std::string& op_name = "");
    // The embedded interpreter reading its own runtime: a read of `filepath`
    // under one of its module-search roots (`root`). The allowlists do not
    // apply (loading its modules is what "you may run Python" means); a
    // blocked entry -- the project's or the agent role's, the auto-protected
    // files included -- still refuses it, unless the entry is a strict
    // ancestor of `root`. "" when allowed, else a short reason. Never throws.
    std::string runtimeReadDenial(const std::string& filepath, const std::string& root);
    std::string checkPathAccessImpl(const std::string& filepath, const std::string& mode,
                                    bool decide_only, bool program_access = true,
                                    const std::string& op_name = "",
                                    bool follow_final_symlink = true);

    // --- OS confinement of the program's child processes (Bundle 24 PR 3) ---
    // What a child needs beyond the policy, named by the EXECUTOR that starts
    // it, never by the program: read+execute on a runtime's install, the
    // block's script or binary and a toolchain's directories; every right on
    // the block's own scratch directory and output files. Absolute paths.
    struct ChildConfinementNeeds {
        std::vector<std::string> read;
        std::vector<std::string> write;
        // Paths granted no right of any class whatever the policy says: the
        // confined Python thread gets nothing under /proc (decision 21, A269).
        std::vector<std::string> deny;
        // Decision 31 (A272): the confined Python thread's plan, decided under
        // this thread's function scope and role AND every one an embedded
        // Python block has run under (notePythonScope()): a grant holds only
        // when each of them grants it, and every role's paths apply.
        bool every_python_scope = false;
    };
    // The Landlock ruleset a child the program starts gets, decided on THIS
    // thread (its role, function stack and manifest) from the live rules.
    // Every grant is decided by pathPolicyDenial() -- the standard library's
    // own path check -- and the filesystem gate's mode, role matrix and
    // function scope, so a child may touch exactly what the program may,
    // plus the runtime needs (docs/plan-os-confinement.md, PR 3).
    struct ChildConfinementPlan {
        bool confine = false;          // enforce mode: this child is to be confined
        std::string unavailable;       // set when it is to be and the kernel cannot
        int abi = 0;
        uint64_t handled_fs = 0;
        std::vector<std::pair<std::string, uint64_t>> rules;  // canonical path, rights
        uint64_t handled_net = 0;
        std::vector<uint64_t> connect_ports;
        std::string digest;            // rules under the project, plus the policy: a persistent child restarts when it changes
        // The directories the walk listed, entry by entry (a directory allowed
        // with something refused beneath it, decision 3). A file created or
        // removed in one of them can change the rules; nothing else on disk
        // can, so a caller that keeps a plan re-stats these to know it is stale.
        std::vector<std::string> listed;
    };
    ChildConfinementPlan childConfinementPlan(const ChildConfinementNeeds& needs);
    // Everything else childConfinementPlan() reads on this thread besides the
    // rules object and the disk, as one string: the role, the grants (mode,
    // role matrix, function scope, lease, manifest), the engine's grow-only
    // protected-path lists. Equal strings, the same rules object and unchanged
    // listed directories give the same plan (the confined Python thread keeps
    // its plan between blocks on that).
    std::string childConfinementInputs();
    // What the mode, the role's action matrix, the function scope, a lease
    // and the manifest grant a child (the gates' checks, decide-only).
    struct ChildFsGrants {
        bool read = false;
        bool write = false;
        bool net = false;
        const AgentConfig* role = nullptr;
    };
    ChildFsGrants childFsGrants(const GovernanceRules& r);
    // The filesystem gate's own refusal, decide-only: "" when the mode, the
    // role's action matrix, the function scope, a lease and the manifest let
    // this thread read (write=false) or write a file at all, else a short
    // reason. For embedded Python's hook (decision 23, A270), which asked
    // only the path policy. Never throws, records nothing.
    std::string filesystemGateDenial(bool write);
    // Decision 31 (A272, Bundle 24 PR 6): narrowing sticks. One interpreter
    // serves every embedded Python block, and code one block registers -- a gc
    // callback, a finalizer, a profile hook, a module function it replaced --
    // runs under whichever block later triggers it. So every block notes the
    // function scope and role it runs under (runEmbeddedPython()), process-wide
    // and never removed, and each judgment the audit hook and the confined
    // thread make from a scope or role refuses when this thread's context or
    // ANY noted one refuses: filesystemGateDenial(), pythonPathDenial(),
    // pythonRuntimeReadDenial(), and childConfinementPlan() with
    // needs.every_python_scope.
    void notePythonScope();
    size_t pythonScopeCount() const;
    // judge() under this thread's context, then under each noted one (its
    // frames and role swapped in on this thread and put back); the first
    // non-empty answer. role_only: only the role decides (a path rule).
    std::string underEveryPythonScope(const std::function<std::string()>& judge, bool role_only);
    // pathPolicyDenial() and runtimeReadDenial() under every noted role: the
    // hook's path and runtime-read judgments.
    std::string pythonPathDenial(const std::string& path, bool write, const std::string& op_name = "");
    std::string pythonRuntimeReadDenial(const std::string& path, const std::string& root);
    // May a confined child write `path`? For an executor choosing where a
    // child's TMPDIR points.
    bool childMayWrite(const std::string& path);
    // Could a confined child create a file directly in `dir` under the ruleset
    // it would get now? False where `dir` holds a protected path or lies
    // above one (decision 3) -- a project inside TMPDIR leaves TMPDIR so.
    bool childMayCreateIn(const std::string& dir);
    // One line for the load line, the dashboard and RunStart: what confines
    // this run's child processes, or why nothing does.
    std::string osConfinementStatus() const;
    // The same in a few words, for the dashboard and RunStart: "Landlock ABI 7",
    // "not available", or "" when nothing would be confined (not enforce,
    // or no separate-process language can run).
    std::string osConfinementShort() const;
    // The directories a confined child or Python block can neither create nor
    // remove files in directly, because a protected path is in or below them
    // (decision 3). Every one, the project's first, capped with a count
    // (decision 26); "" when none. For the load line.
    std::string osConfinementSideEffect();
    // `security.os_confinement: "required"` and a separate-process language or
    // embedded Python can run and cannot be confined here (decision 24): the
    // reason, else "". Checked before the program runs.
    std::string osConfinementRequiredRefusal();
    // The whole startup error for that reason: which blocks need confinement
    // and what removes them from the project (never "auto").
    std::string osConfinementRequiredMessage(const std::string& reason) const;

    // A236: the govern.json section whose checks a rule belongs to (its path,
    // or "" when none), and that section's rationale into *rationale. One
    // table, read by lookupRationale() and by naab-gov context.
    static std::string ruleSection(const GovernanceRules& r, const std::string& rule_name,
                                   std::string* rationale = nullptr);
    // The same row, with what it reads from the section's struct: the switch
    // (enabled: 1/0, -1 when the struct has none), the level and the mode
    // ("" when it has none). naab-gov context shows these; never a value.
    struct RuleSectionInfo {
        std::string section;     // the govern.json path, "" when no row matches
        std::string rationale;
        int enabled = -1;
        std::string level;
        std::string mode;
    };
    static RuleSectionInfo ruleSectionInfo(const GovernanceRules& r, const std::string& rule_name);
    // Bundle 21 PR 3: a rationale as it may be shown to a person or a coding
    // agent, or "" with *withheld_reason set ("secret", "pii", "key_variable",
    // "sanitizer") when the text matches what governance never shows: a secret
    // or PII shape (whatever the config enables), the name of a variable that
    // holds a key, a configured sanitizer. Control characters read '?', the
    // text is cut at 500 bytes. One copy, used by refusals and naab-gov context.
    std::string displayableRationale(const GovernanceRules& r, const std::string& text,
                                     std::string* withheld_reason = nullptr) const;
    // The "  Why: ..." line(s) for a refusal of `rule_name`, or "" when the
    // rule's section has no rationale. Never throws.
    std::string refusalRationaleLine(const std::string& rule_name) const;

    // --- The signed capability manifest (Bundle 11 PR 2) ---
    // With manifest.required (and not --lint-only), the program at
    // program_path needs <stem>.manifest.json beside it: read once, signed by a
    // trusted Ed25519 key (no unsigned mode, no legacy HMAC), well-formed, and
    // for exactly program_text. A failure is enforced HARD (rule
    // manifest.required). On success the manifest is set process-wide and laid
    // over the loaded rules. "" when not required or when it applied.
    std::string requireCapabilityManifest(const std::string& program_path,
                                          const std::string& program_text);
    // A NAAb module read under a manifest: refused (HARD, manifest.modules)
    // unless listed at this path -- and, once read (module_text non-null),
    // unless the text has the listed SHA-256. Called at the module loaders'
    // one read point (ModuleResolver and ModuleRegistry parseModuleFile), so
    // every engine's import is pinned.
    std::string checkManifestModule(const std::string& path,
                                    const std::string* module_text);
    // agent.create(name) under a manifest: refused (HARD, manifest.agents)
    // unless listed.
    std::string checkManifestAgent(const std::string& config_name);
    // A filesystem policy ENTRY (allowed_paths / blocked_paths, project or
    // agent) as the gate compares it: project-relative entries rebased on the
    // govern.json directory, canonicalised, '/' separators. Shared with the
    // reload ratchet so both resolve entries identically.
    std::string resolvePolicyPath(const std::string& entry) const;

    // --- Guidance (docs/plan-live-guidance.md, governance_guidance.cpp) ---
    bool guidanceEnabled() const;
    bool guidanceTerminalEnabled() const;   // Bundle 22 PR 3: defaulted guidance included
    // Bundle 22 PR 3, item 3 (see taintPathFor): set once per process, before
    // the program runs.
    using TaintPathProvider = std::function<std::string(const GovernanceEngine&, const std::string& file,
                                                        int line, const std::string& sink)>;
    static void setTaintPathProvider(TaintPathProvider provider);
    // Agent channel. A trigger observed for a handle (a paid drift signal, a
    // failed validation) queues guidance for that handle's NEXT send; the text
    // is resolved at delivery, so an edit in between is what arrives.
    void guidanceOnAgentTrigger(int handle_id, const std::string& agent_name,
                                const std::string& kind, const std::string& arg,
                                const std::unordered_set<std::string>& keywords);
    // What this send delivers: the queue plus `start` rules on turn 0, after
    // the per-handle cooldown, the secret/PII scan and the per-turn budget.
    // Emits GUIDANCE_DELIVERED / GUIDANCE_WITHHELD.
    std::vector<GuidanceDelivery> guidanceForSend(int handle_id, const std::string& agent_name,
        int turn, const std::unordered_set<std::string>& start_keywords);
    // Pull channel (governance.guidance): entries for a topic, by anchor
    // ("source#slug" / "#slug") or keyword overlap.
    // `record` false selects without writing GUIDANCE_DELIVERED/WITHHELD:
    // naab-gov context reports what a pull would return and writes nothing.
    // `channel` is the recorded channel: "script" for governance.guidance(),
    // "mcp" for naab-lang mcp's naab_guidance tool (its pull worker).
    std::vector<GuidanceDelivery> guidancePull(const std::string& topic,
        const std::string& source_filter, int max_entries, bool record = true,
        const std::string& channel = "script");
    // What a refusal of `rule_name` would show at the terminal as guidance:
    // the sections selected and the ones withheld ({trigger, ref, reason}).
    // Writes no telemetry (naab-gov context).
    std::vector<GuidanceDelivery> guidanceForRefusal(const std::string& rule_name,
                                                     size_t* withheld = nullptr);
    // Full chain (docs/plan-live-guidance.md, alignment review): the reply to
    // a request that carried guidance. Emits GUIDANCE_RESPONSE per delivery --
    // which guidance terms the reply used (keyword recall, the computation S13
    // applies to instructions), and for a signal trigger whether that signal
    // paid again on the reply's turn. An observation: nothing reads it to
    // change behaviour.
    void guidanceOnResponse(int handle_id, const std::string& agent_name,
                            const std::vector<GuidanceDelivery>& delivered,
                            const std::unordered_set<std::string>& response_keywords,
                            bool response_ok, bool analyzed,
                            const std::string& model = "");   // A199: the model that answered
    // The first agent.record_validation() after guidance reached a handle:
    // GUIDANCE_VALIDATION with the delivery ids and the outcome.
    void guidanceOnValidation(int handle_id, const std::string& agent_name, bool passed);
    // True when `canon_n` (canonical, '/' separators) is a declared guidance
    // source -- the governed program may not write it (no self-instruction).
    bool isGuidanceSourcePath(const std::string& canon_n) const;
    // The program a command/MCP source runs and the files its arguments name.
    std::vector<std::string> guidanceSourceProgramFiles(const GuidanceSourceConfig& s) const;
    // "" when the program cannot write where a command/MCP source's code lives
    // (the directory of its program, when given as a path, and of every
    // argument naming a file); otherwise why the source is refused. Judged on
    // every fetch from the LIVE rules (A36, owner's decision (b) 2026-10-14).
    std::string guidanceSourceExposure(const GuidanceSourceConfig& s);
    // True when `canon_n` (canonical, '/' separators) is a file the ENGINE
    // writes as governance evidence this run -- the telemetry output, the agent
    // transcript or the audit trail. The governed program may read it but not
    // write it (checkPathAccessImpl).
    bool isEvidenceLogPath(const std::string& canon_n) const;
    bool isEngineStatePath(const std::string& canon_n) const;  // scoring calibration file (A60)
    bool isAppDataPath(const std::string& canon_n, bool moved) const;   // app.files (A395)
    // True when `canon_n` is a directory the engine keeps state in and reads
    // back -- `.naab_cache/` beside govern.json, where agent review and the
    // governance voice cache their results -- or anything under it (A169).
    bool isEngineStateDir(const std::string& canon_n) const;
    // True when `canon_n` (canonical, '/' separators) is a governance plugin
    // file govern.json names (`governance_plugins[].file`). The engine runs it
    // as the operator's governance code, so the governed program may read it
    // but not write it (A192).
    bool isGovernancePluginPath(const std::string& canon_n) const;
    // True when `canon_n` is a project file whose text project_context turned
    // into a rule at load (a CLAUDE.md ban, an .eslintrc that switched
    // no_console_log on). The governed program may read it but not write,
    // delete or rename it: the next run would load fewer rules (A213).
    bool isProjectContextPath(const std::string& canon_n) const;
    // The agent-channel text for a set of deliveries ("" for none).
    static std::string formatGuidance(const std::vector<GuidanceDelivery>& items);
    // Opaque outside governance_guidance.cpp.
    struct GuidanceState;
    struct GuidanceFetcher;

    // --- Guidance connectors (https / command sources) ---
    // Only a process that RUNS programs fetches external sources: `naab-lang
    // run` turns this on before it loads governance (and takes the load-time
    // environment snapshot the fetches use, so the program's env.set cannot
    // steer them). naab-gov, the C API, the MCP server process and REST never
    // fetch -- a static checker or a binding must not run operator commands.
    static void allowExternalGuidance(bool on);
    // Prerequisites (`prerequisites.checks`) start commands -- `command` runs
    // the command it names, `tool`/`package`/`python_version` run which, pip,
    // npm or python3 -- so, like external guidance, they run only in a process
    // that runs a program: `naab-lang run` (and the REST/MCP workers, which are
    // that) turns this on before it loads governance, and `naab-lang --attest`,
    // which exists to run them. Everything else that loads a govern.json --
    // naab-gov's lint/taint/ratchet/manifest/contracts/check, --lint-only, the
    // signing commands, the C API, the REST and MCP server processes -- prints
    // once that they were not run (A122(c), the owner's decision 2026-11-06).
    // Before, every load ran them, so a static review of a project started the
    // commands its govern.json names.
    static void allowPrerequisites(bool on);
    static bool prerequisitesAllowed();
    // Start, or reconfigure after an accepted reload, the background fetch of
    // this config's https/command sources. With initial_load (discoverAndLoad)
    // the first fetch happens before returning, bounded by
    // guidance.initial_fetch_ms; after a reload it happens in the background.
    // No-op unless allowExternalGuidance(true).
    void startGuidanceSources(bool initial_load);
    void stopGuidanceSources();
    // Decide-only network policy for a connection the ENGINE makes on the
    // operator's behalf (a guidance fetch): "" when allowed, else a reason.
    // Same rules as the program's connections -- network.enabled, https_only,
    // blocked_hosts/allowed_hosts (naab/host_match.h), allowed_ports -- but it
    // never enforces, records nothing and never throws.
    std::string networkPolicyDenial(const std::string& host, int port, bool https) const;

    // --- Telemetry ---
    void writeTelemetry() const;
    void writeAgentTelemetry(const std::string& event_type,
        const std::unordered_map<std::string, std::string>& fields);
    // Per-decision CDD state snapshot as a compact JSON string ("" when the
    // handle has no drift state). Attached to telemetry events when
    // telemetry.decision_snapshots is enabled.
    std::string snapshotCddState(int handle_id) const;
    // Count of turns CDD actually analyzed for this handle (see DriftState::analysis_seq)
    unsigned long long cddAnalysisSeq(int handle_id) const { return drift_analyzer_.getAnalysisSeq(handle_id); }

    // --- Agent interaction transcript ---
    void writeAgentTranscript(const std::string& json_line);
    bool isTranscriptAgent(const std::string& agent_name) const;
    const std::string& getRunId() const { return run_id_; }

    // --- Check context (for report file/line tracking) ---
    // The location stamped on a check result, per thread (A171). An explicit
    // location wins -- ScopedCheckContext, which always puts back what it found;
    // there is deliberately no setter that leaves a location behind. With none
    // in force, the running VM is asked for its current instruction
    // (ScopedCheckLocationProvider); with neither, the result is unlocated.
    const std::string& checkFile() const;
    int checkLine() const;
    // True when the current location comes from the running VM, not an
    // explicit one: the result is a runtime event (see CheckResult::live_location).
    static bool checkLocationIsLive();
    // The running VM's location when no explicit one is in force (the refusal
    // message's "At: line N" uses it). False when there is none.
    static bool liveCheckLocation(std::string& file, int& line, std::string& function);
    struct ThreadCheckContext {
        std::string file;
        int line = 0;
        bool explicit_set = false;
        // A call's own location set by an engine that has no instruction to
        // ask (the tree-walker's stdlib branch): read like the VM's live one.
        bool live = false;
    };
    // Swap this thread's explicit location, returning the previous one (ScopedCheckContext).
    static ThreadCheckContext exchangeThreadCheckContext(ThreadCheckContext next);
    // A297: this thread's explicit refusal phase (has_value() false: none),
    // swapped by ScopedRefusalPhase; and the phase a refusal made now has.
    static std::optional<RefusalPhase> exchangeRefusalPhase(std::optional<RefusalPhase> next);
    RefusalPhase currentRefusalPhase() const;
    // The run's stage, for a refusal with no mark. An engine starts UNKNOWN, so
    // an entry point that never says where it is (libnaab's Context::eval, the
    // REPL) never claims prevention; `naab-lang run` declares the phase before
    // the program, then calls the other two around the program's execution.
    void markBeforeProgram() { program_stage_.store(0); }
    void markProgramStarted() { program_stage_.store(1); }
    void markProgramFinished() { program_stage_.store(2); }
    // Bundle 20: the function-body subject the checks on this thread judge
    // (ScopedCheckSubject). `text` points at the parsed text for the scope.
    struct CheckSubject {
        std::string function;
        std::string file;
        std::string sha256;
        std::string fp;
        int tokens = 0;
        const std::string* text = nullptr;
        bool set = false;
        // Bundle 20 PR 3: remembered refusals this module function matches,
        // as {rule, origin run, origin row hash}. A result under one of these
        // rules is stamped with its reference.
        std::vector<std::array<std::string, 3>> history_refs;
    };
    static CheckSubject exchangeThreadCheckSubject(CheckSubject next);
    // A function's subject from its text: the name, the file relative to
    // govern.json, the LF hash and the fingerprint, with a secret or PII body
    // never hashed (the rule checkNaabFunctionBodyScan() applies). `text` must
    // outlive the subject's scope.
    CheckSubject buildCheckSubject(const std::string& function, const std::string& text,
                                   const std::string& source_file) const;
    void noteGoldenCase(const std::string& func_name, const FunctionContract& contract,
                        const std::string& passing_text);
    // Run history (Bundle 20). Read only by a process that runs a program:
    // `naab-lang run` turns this on before it loads governance, like the
    // external guidance and prerequisites switches. naab-gov, lint and the
    // contract-search worker never read history.
    static void allowRunHistory(bool on);
    // Reads the history when it is allowed and enabled: from the telemetry file
    // when its chain is on, else (Bundle 22 PR 3, the owner's decision of
    // 2026-12-10) from a private chained log in .naab_cache/, except under
    // mode off. Prints one line when history existed and stopped, moved to the
    // private log, could not be kept, or was reset.
    void loadRunHistory();
    bool historyActive() const { return history_active_.load(); }
    // naab-lang mcp's naab_guidance worker (Bundle 22 PR 2): the history is
    // READ -- the `history` guidance source is built from it -- and never
    // written. The run checks no program, so a carry it wrote would count it
    // as a run in which every remembered refusal went unseen, and
    // kForgetAfterRuns guidance calls would erase the project's memory
    // (observed before this: two calls moved `unseen` from 0 to 2).
    void keepRunHistoryReadOnly() { history_writes_.store(false); }
    // The `-- History: ... --` line, or "" when there is nothing to say.
    std::string historyClosingLine() const;
    std::string historyClosingLineFrom(const std::vector<CheckResult>& results) const;
    // PR 3: up to two `-- Precedent ... --` lines per rule this run refused, from
    // earlier runs' recorded repairs of that rule at its current level or a
    // stricter one; "" when there are none. Shown with a refusal only.
    std::string historyPrecedentLines(const std::vector<CheckResult>& results) const;
    // Bundle 20 PR 4: the `history` guidance source -- one section per remembered
    // rule, named for it, holding the engine-written facts of earlier runs. Built
    // once, after the history is read; a run without history has no document.
    void buildHistoryGuidance();
    // The source a live location is read from; null fn = none.
    struct CheckLocationSource {
        using Fn = bool (*)(const void* self, std::string& file, int& line, std::string& function);
        const void* self = nullptr;
        Fn fn = nullptr;
    };
    static CheckLocationSource exchangeCheckLocationSource(CheckLocationSource next);
    // A172: a result's disposition, derived for one recorded without one.
    static std::string dispositionOf(const CheckResult& r);
    // A174: the closing lines of a refused run (summary, then
    // "-- Governance: REFUSED (rule) --"), printed once.
    void printRefusalClosing();
    // The same text, marked printed: for a caller that must print it later,
    // after the engine is gone (the CLI's outer catch prints the error first).
    std::string refusalClosingText();

    // --- Per-language getters ---
    const LanguageConfig* getLanguageConfig(const std::string& lang) const;

    // --- Codegen checks ---
    // A codegen rule refused a call (A88). Decided through enforce() at
    // codegen.level, so the refusal is recorded and, at hard (the default) or
    // soft, ends the run. It returns only where enforce() does not throw
    // (advisory, audit mode, an overridden soft): the caller must STILL refuse
    // -- the code is never run at any level.
    std::string refuseCodegen(const std::string& setting, const std::string& message);
    // agent.create() past exposure_tracking.max_unique_agents (A168): the same
    // contract, at exposure_tracking.level.
    std::string refuseAgentCreation(int active, int limit);
    // capabilities.filesystem.reject_hardlinks: a file with a second name, which
    // the path rules cannot judge (the other name may be anywhere). HARD. It
    // returns only in audit mode, where the read goes on.
    std::string refuseHardLink(const std::string& op_name, const std::string& path);
    // A241: an agent reply that breaks its output_contract, enforced at the
    // contract's level. The caller still refuses the reply where this returns
    // (advisory, an overridden soft, audit mode).
    std::string refuseOutputContract(const std::string& agent, const std::string& format,
                                     const std::string& violation, EnforcementLevel level);
    // Bundle 23 PR 2: a refusal of agent.run_shape -- its inputs, an actor's
    // output, an ensures clause, the program, separation, an exclusive actor
    // used directly -- under rule shapes.<shape>.<what>, at `level`
    // (shapes.level; pipeline_separation.level for separation). The caller
    // still refuses where this returns: the bad write never enters the record.
    // `message` names fields and clause text, never a field's value (F7).
    std::string refuseShape(const std::string& shape, const std::string& what,
                            const std::string& message, EnforcementLevel level);
    // Decision 25 (Bundle 24 PR 5): a Python block or a child process that
    // could not be confined, and so is not run, under rule
    // security.os_confinement -- HARD when os_confinement is "required", else
    // DETECT (catchable, recorded). The caller still refuses where this
    // returns (audit mode): nothing that could not be confined runs.
    // `what` names the block or child ("this Python block", "this child
    // process"); `why` is the reason, never a path from the policy.
    std::string refuseConfinement(const std::string& what, const std::string& why);
    EnforcementLevel confinementRefusalLevel() const;
    // A364 (the owner's decision, 2026-12-24): a <<python>> block that would run
    // as a separate program. Inside NAAb an audit hook holds a block to every
    // rule; a separate program is held only to what the operating system can
    // express. separatePythonGap() names the rules of this project that would
    // not hold ("" when all do, outside enforce, and on Windows, where Python
    // is always separate and nothing changes). It leaves out one thing the hook
    // refuses and Landlock has no rule for: chmod, chown and utime of a
    // protected file (CONTRA-013 names it). refuseSeparatePython() refuses a
    // block for that gap, at refuseConfinement()'s rule and level.
    std::string separatePythonGap() const;
    std::string refuseSeparatePython(const std::string& gap);
    // A finished run of a shape, by status; the end-of-run block prints the
    // counts once (flushGroupedAdvisories(), every exit path) and clears them.
    void noteShapeRun(const std::string& shape, const std::string& status);
    // The time a block of `language` may run: its per-language timeout, else
    // limits.timeout.per_block, else 0 (no limit of its own). Seconds.
    int blockTimeLimitSeconds(const std::string& language) const;
    // A block ran past blockTimeLimitSeconds(): HARD, through enforce().
    std::string checkBlockTimeLimit(const std::string& language, int limit_seconds, int line = 0);
    // limits.timeout.total_polyglot: the polyglot time the run has left, in
    // milliseconds; -1 when no total is configured. Every block's time is
    // charged (chargePolyglotTime(), from underBlockTimeLimit()), whether a
    // total is configured or not; true when the charge spent the last of it.
    long long polyglotTimeRemainingMs() const;
    bool chargePolyglotTime(long long elapsed_ms);
    // The run's polyglot time is spent: HARD, through enforce().
    std::string checkPolyglotTimeTotal(const std::string& language, int line = 0);
    // agents.<name>.tool_timeout_seconds: a tool call ran past it. HARD,
    // through enforce(), as a polyglot block past its own limit (A2).
    std::string checkToolTimeLimit(const std::string& agent, const std::string& tool,
                                   int limit_seconds);

    // --- Original checks (backward compatible) ---
    std::string checkLanguageAllowed(const std::string& language, int line = 0);
    std::string checkNetworkAllowed();
    std::string checkFilesystemAllowed(const std::string& mode);

    // Which stdlib calls are filesystem access, and in which direction.
    // Returns "" for calls that touch no file.
    //
    // Both engines gate mod=="file" and neither gated csv or log, so
    // capabilities.filesystem.mode:"none" and an allowed_actions matrix
    // without FS_WRITE were both bypassable: measured, csv.write("govern.json")
    // exited 0 and overwrote the file in the same process where
    // file.write("govern.json") was blocked at exit 3. csv_impl.cpp opens
    // ifstream/ofstream directly and log_impl.cpp opens an ofstream on the
    // first write after set_output, so the sandbox was the only thing in the
    // path and it does not carry the governance policy.
    //
    // Shared by vm.cpp and call_dispatch.cpp deliberately: they are
    // independent implementations of the same gate, and the csv gap existed
    // because the module list was written out twice and only one of them was
    // ever the subject of a test.
    // F17: governance's blocked_commands, for runtime-built command lines
    // (process.run). The polyglot path scans source text instead.
    std::string checkShellCommandAllowed(const std::string& command_line);
    // F18/F8: the native twins of two source-text-only scanners. Both use the
    // level the polyglot path uses, so neither door is stricter than the other.
    std::string checkWeakHashAllowed(const std::string& algorithm);
    // F19: crypto.base64_* / hex_* under restrictions.data_exfiltration's encoding flags
    std::string checkNativeEncodingAllowed(const std::string& function);
    // A17 F8a: process.run's command line against the process-listing / system-info patterns
    std::string checkInfoDisclosureCommand(const std::string& command_line);
    std::string checkEnvDumpAllowed();
    static std::string filesystemAccessMode(const std::string& module,
                                            const std::string& method);
    // The file a copy/move will actually land on. fs::copy(file, existing_dir)
    // places the file at dir/basename(src), so a governance check against the
    // literal destination argument validates the DIRECTORY and misses a copy
    // INTO a protected path. Resolve to the real target before the check.
    static std::string copyMoveDestination(const std::string& src,
                                           const std::string& dst);
    std::string checkShellAllowed();
    std::string checkEnvVarRead(const std::string& var_name);
    std::string checkEnvVarWrite(const std::string& var_name);
    // `engine_ceiling` is the deepest call the calling engine can hold (the VM's
    // FRAMES_MAX; 0 = none). A configured limit above it is applied AT it, so the
    // refusal is this rule's and not the engine's own catchable overflow (A8).
    std::string checkCallDepth(size_t current_depth, size_t engine_ceiling = 0);
    std::string checkArraySize(size_t size);
    std::string checkPolyglotOutput(const std::string& output);
    // One named check of a polyglot block, run alone (naab_gov_check() in the
    // C API). It reads exactly the text checkPolyglotBlock() gives that check
    // -- raw for secrets and SQL, normalized for imports, the string-stripped
    // text for most, both where the block runs it twice -- because both call
    // the same dispatch (runBlockCheck in governance_checks.cpp). Returns false
    // for a name it does not know; `err` is the check's own result.
    bool runSingleBlockCheck(const std::string& check_name,
                             const std::string& language,
                             const std::string& code, int line,
                             std::string& err);
    static const std::vector<std::string>& singleBlockCheckNames();

    std::string checkDangerousCall(const std::string& language,
                                    const std::string& code, int line = 0);
    // code_starts_at_line: `code` begins on `line` (a function's own text, or a
    // whole file from line 1), so the finding is printed AND recorded at the
    // line the match is on rather than at `line` (A76(b)) -- checkSecrets,
    // checkPlaceholders, checkPii, checkIncompleteLogic. Callers whose `line`
    // is a block's opening line leave it false.
    std::string checkSecrets(const std::string& code, int line = 0, bool code_starts_at_line = false);
    // checkSecrets() for what a model wrote: runs unless the config turned
    // no_secrets off (GovernanceRules::scansModelOutputForSecrets).
    std::string checkModelOutputSecrets(const std::string& text);
    // The line a match at `offset` in `code` is on: `line` itself unless
    // `code_starts_at_line` (the four checks above share it).
    static int matchLine(int line, const std::string& code, size_t offset, bool code_starts_at_line);
    // Decide-only twins of checkSecrets()/checkPii(): the first finding's
    // description, or "". Same switches and patterns; never enforce, never
    // record -- for content that is WITHHELD rather than blocked (guidance).
    std::string secretFinding(const std::string& text) const;
    // The same for what a model wrote: decides as checkModelOutputSecrets()
    // does (on unless the config set no_secrets false), never enforces.
    std::string modelOutputSecretFinding(const std::string& text) const;
    std::string firstSecretPattern(const std::string& text) const;  // the match both share; no switch
    // Whether a provider's key starts in `before` and ends in `after`, two
    // messages of one conversation. No switch; never enforces.
    bool keyAcrossMessages(const std::string& before, const std::string& after) const;
    std::string piiFinding(const std::string& text) const;
    // Whether the PII patterns match, whether or not no_pii is on: the run
    // history never stores a subject they match (Bundle 20).
    bool piiPresentUngated(const std::string& text) const;
    std::string checkPlaceholders(const std::string& code, int line = 0, bool code_starts_at_line = false);
    // text_with_strings: the same code with its string literals kept, which
    // the status and score sub-checks read (U-014); defaults to `code`.
    std::string checkHardcodedResults(const std::string& code, int line = 0,
                                      const std::string* text_with_strings = nullptr);

    // --- New v3.0 checks ---
    std::string checkPii(const std::string& code, int line = 0, bool code_starts_at_line = false);
    std::string checkTemporaryCode(const std::string& code, int line = 0);
    std::string checkSimulationMarkers(const std::string& code, int line = 0);
    std::string checkMockData(const std::string& code, int line = 0);
    std::string checkApologeticLanguage(const std::string& code, int line = 0);
    std::string checkDeadCode(const std::string& code, int line = 0);
    // `unstripped`, when given, is the block with its strings kept: these
    // checks read it as well as `code` (A326's rule, the owner's decision of
    // 2026-12-20 -- a pattern inside a string the code runs, exec("...") or
    // bash -c "...", is in that text only; X34).
    std::string checkDebugArtifacts(const std::string& language,
                                     const std::string& code, int line = 0,
                                     const std::string* unstripped = nullptr);
    std::string checkUnsafeDeserialization(const std::string& code, int line = 0,
                                           const std::string* unstripped = nullptr);
    std::string checkSqlInjection(const std::string& code, int line = 0);
    std::string checkPathTraversal(const std::string& code, int line = 0);
    std::string checkHardcodedUrls(const std::string& code, int line = 0);
    std::string checkHardcodedIps(const std::string& code, int line = 0);
    std::string checkEncoding(const std::string& code, int line = 0,
                              const std::string* unstripped = nullptr);
    std::string checkComplexity(const std::string& code, int line = 0);

    // LLM anti-drift checks
    std::string checkOversimplification(const std::string& code, int line = 0);
    // `whole_source` (A240): the whole NAAb text `code` is, from line 1. A
    // refusal then names the function (or main block) its line sits in as
    // its subject, so the run history remembers it as the function-body
    // scan's refusal would be remembered. Only checkNaabSourceText() passes it.
    std::string checkIncompleteLogic(const std::string& code, int line = 0, const std::string& source_file = "",
                                     bool code_starts_at_line = false,
                                     const std::string* whole_source = nullptr);
    std::string checkCosmeticSanitizer(const std::string& function_name,
                                        const std::string& body, int line = 0);
    std::string checkEmptyMain(const std::string& source);
    std::string checkIntentValidation(const std::string& function_name,
                                       const std::string& intent,
                                       const std::string& body, int line);
    // Preflight intent gate — runs all intent checks before execution
    std::string preflightIntentCheck(const ast::Program& program, const std::string& source);
    bool hasIntentBlock() const;
    std::string checkHallucinatedApis(const std::string& language,
                                       const std::string& code, int line = 0);
    std::string checkSemanticIssues(const std::string& language,
                                     const std::string& code, int line = 0);

    // Security checks
    std::string checkShellInjection(const std::string& code, int line = 0,
                                    const std::string* unstripped = nullptr);
    std::string checkCodeInjection(const std::string& language,
                                    const std::string& code,
                                    const std::string& normalized_code,
                                    int line = 0);
    std::string checkPrivilegeEscalation(const std::string& code, int line = 0);
    std::string checkDataExfiltration(const std::string& code, int line = 0);
    std::string checkResourceAbuse(const std::string& code, int line = 0);
    std::string checkInfoDisclosure(const std::string& language,
                                     const std::string& code, int line = 0);
    std::string checkCryptoWeakness(const std::string& code,
                                     const std::string& normalized_code,
                                     int line = 0);
    std::string checkVcsSecretExtraction(const std::string& code, int line = 0);
    std::string checkObfuscationSignals(const std::string& language,
                                        const std::string& raw_code,
                                        const std::string& stripped_code,
                                        int line = 0);

    // Capability checks for polyglot blocks
    std::string checkNetworkImports(const std::string& language,
                                     const std::string& code, int line = 0);
    std::string checkFilesystemImports(const std::string& language,
                                        const std::string& code, int line = 0);

    // Per-language checks
    std::string checkImports(const std::string& language,
                              const std::string& code, int line = 0);
    // A132: an operator's languages.per_language.naab.banned_functions list over
    // a NAAb file's own text (polyglot block bodies emptied: each block is
    // checked in its own language). One copy for the run (checkNaabSourceText)
    // and naab-gov lint, so the two cannot reach different verdicts.
    std::string checkNaabBannedFunctions(const std::string& source);
    // `code` is the block with string literals stripped. `unstripped`, when
    // given, is the same block with its strings kept: banned_commands reads it
    // too, because a command run by a quoted string (`sh -c "..."`, `eval`,
    // `os.system("...")`) is inside one. `as_written`, when given, is the block
    // with string literals stripped and its lines not yet joined, from which the
    // plain spelling is taken (naab/code_spelling.h).
    std::string checkBannedFunctions(const std::string& language,
                                      const std::string& code, int line = 0,
                                      const std::string* unstripped = nullptr,
                                      const std::string* as_written = nullptr);
    std::string checkLanguageStyle(const std::string& language,
                                    const std::string& code, int line = 0);
    std::string checkCodeSize(const std::string& language,
                               const std::string& code, int line = 0);

    // Custom rules. With code_starts_at_line, `code` is a whole file whose
    // first line is `line`, and a finding names the line the match is on.
    std::string checkCustomRules(const std::string& language,
                                  const std::string& code, int line = 0,
                                  bool code_starts_at_line = false);

    // Governance plugins (NAAb-based custom checks)
    std::string checkPluginRules(const std::string& trigger,
                                  const std::unordered_map<std::string, interpreter::NaabVal>& context,
                                  int line = 0);
    void loadPlugins();
    // True while loadPlugins() is reading the plugin files govern.json names
    // on this thread. The module loader's read gates judge the PROGRAM's
    // imports; a plugin file is the operator's governance code, read
    // without them (A116, the owner's decision of 2026-11-20).
    static bool loadingPluginsOnThisThread();
    // Decision 26 (A192(b), Bundle 19): the plugins govern.json names that
    // could not be loaded -- missing, unparseable, or failing while loading --
    // each "PATH: reason". Under enforce the run loads every plugin before
    // anything runs and refuses itself (exit 4) when this is not empty.
    std::vector<std::string> pluginLoadFailures() const;
    // Decision 25 (A192(a), Bundle 19): what a plugin load reads and where its
    // imports look, called by both module loaders while loadPlugins() holds
    // its load scope on this thread (no-ops otherwise). A file read is
    // protected from program writes like the plugin; a place looked in before
    // the file found is protected from being created, so a program cannot put
    // a lookalike helper ahead of the real one.
    static void notePluginModuleRead(const std::string& path);
    static void notePluginLookupCandidate(const std::string& path);

    // Resource limits
    std::string checkLoopIterations(size_t count);
    std::string checkPolyglotBlockCount(size_t count);
    // Charged once per block execution, at every route that runs one: the
    // block count (limits.execution.polyglot_blocks) and, while
    // limits.code.max_total_polyglot_lines is set, the program-wide line total
    // -- each distinct block (language, line, text) adds its lines once, so a
    // block run in a loop counts once. Both HARD. The block's code is a
    // parameter so a new execution site cannot charge one without the other.
    std::string incrementAndCheckPolyglotBlockCount(const std::string& language,
                                                    const std::string& code, int line);
    // limits.data.output_size and languages.per_language.<lang>.max_output_size:
    // what foreign code hands back to the program -- an inline block's value, a
    // persistent runtime's .exec(), a block-library call, codegen.run()'s
    // output. HARD, like every limits.* check. Every route in both engines
    // calls one of these two (A18): the cap used to live in the tree-walker's
    // sequential path only, as a catchable throw.
    std::string checkOutputSize(const std::string& language,
                                const interpreter::NaabVal& result, int line = 0);
    std::string checkOutputSize(const std::string& language, size_t bytes,
                                int line = 0, bool exact = true);
    // What foreign code hands back, checked as one: the output cap above,
    // then restrictions.polyglot_output's format (a STRING result must parse
    // as JSON under "json"). Every route calls one of these; the format check
    // used to sit in the tree-walker's parallel path only (A52).
    std::string checkForeignResult(const std::string& language,
                                   const interpreter::NaabVal& result, int line = 0);
    std::string checkForeignResult(const std::string& language, const std::string& output);
    std::string checkDictSize(size_t size);

    // Rate limiting, as governance decisions: "" within the limit, else a HARD
    // block through enforce() -- uncatchable and recorded, as every other limit
    // is (A133, Bundle 17: they returned a bool, and every call site turned a
    // refusal into a plain runtime error a NAAb try/catch swallowed, so the run
    // ended "Governance: PASS (0 violations)"). The names are the ones the code
    // map's pre-dispatch model and classified list read (tools/codemap).
    std::string checkPolyglotRate();
    std::string checkStdlibRate();
    std::string checkFileOpsRate();

    // Comprehensive check (runs all applicable checks on a polyglot block)
    std::string checkPolyglotBlock(const std::string& language,
                                    const std::string& code,
                                    const std::string& source_file,
                                    int line = 0);

    // checkPolyglotBlock() for a caller that only CHECKS code text and will
    // not run it on a registered executor (process.run inline code runs on the
    // system binary; bolo scans, naab-gov and the C API run nothing). Every
    // check runs except runtime_versions, which describes the executor that
    // runs the block. Execution paths must use checkPolyglotBlock(), so a new
    // one is pinned by default.
    std::string checkPolyglotSource(const std::string& language,
                                     const std::string& code,
                                     const std::string& source_file,
                                     int line = 0);
    static thread_local bool t_text_only_check;

    // Overload with variable binding count for enforcement
    std::string checkPolyglotBlock(const std::string& language,
                                    const std::string& code,
                                    const std::string& source_file,
                                    int line,
                                    size_t binding_count);

    // Variable binding enforcement
    std::string checkVariableBinding(size_t binding_count, int line);

    // --- Governance Integrity (EVA-11/EVA-12) ---
    // Prevents LLM config manipulation by enforcing minimum levels
    void enforceMinimumLevels(GovernanceRules& r);
    // The same, for rules read from `config_path`: F3 (a signed config cannot
    // run in audit) asks whether THAT file is signed. The overload above asks
    // about the loaded file, which is the file a reload reads.
    void enforceMinimumLevels(GovernanceRules& r, const std::string& config_path);

    // --- Function Contract Check ---
    // Verifies function return values against declared contracts
    std::string checkFunctionContract(const std::string& func_name,
                                       const std::string& result_str,
                                       const std::string& result_type,
                                       int line = 0,
                                       const std::string& source_file = "");

    std::string checkFunctionInputContract(const std::string& func_name,
                                            const std::vector<std::string>& arg_types,
                                            int line = 0);

    // Bundle 11: a contracts.<fn>.requires / ensures clause that did not hold.
    // `outcome` says how (false, not a boolean, could not be evaluated);
    // `values` are the inputs (and result) as the VM rendered them, each
    // shown through contractShownValue(). Enforced at the contract's level
    // (else contracts.level); returns enforce()'s result.
    std::string checkContractClauseFailed(
        const std::string& func_name, bool ensures, const std::string& clause,
        const std::string& outcome,
        const std::vector<std::pair<std::string, std::string>>& values,
        int line, const std::string& source_file);
    // A value as a contract message or the search report shows it: cut to 80
    // characters, and withheld when it matches a secret or PII pattern --
    // the arguments are the program's data, and the message reaches the
    // terminal, the reports and telemetry.
    std::string contractShownValue(const std::string& rendered) const;

    // --- Complexity Floor Check ---
    // Verifies that functions meet minimum structural complexity
    std::string checkComplexityFloor(const std::string& code,
                                      const std::string& function_name,
                                      int line = 0);

    // --- Behavioral Contract Check ---
    // Verifies function body contains required call patterns (must_call)
    std::string checkFunctionBehavioralContract(
        const std::string& func_name,
        const std::string& func_body,
        int line = 0,
        int param_count = -1);

    // --- Execution-Based Contract Tests ---
    // Runs must_produce golden tests after program execution (post-execution pass)
    std::string runExecutionContracts();

    // --- NAAb Function Body Quality Check ---
    // Scans ALL NAAb function bodies for stubs/oversimplification.
    // imported_module: the function belongs to a module being imported. Its
    // content checks (placeholders, incomplete logic, secrets, PII) and its
    // contract still run; the heuristics (oversimplification, cosmetic
    // sanitizer, complexity floor), the grouped DX advisories and plugin
    // rules do not -- the split ae4bfb67 drew (A31).
    std::string checkNaabFunctionBody(const std::string& function_name,
                                       const std::string& source_code,
                                       int line = 0,
                                       const std::string& source_file = "",
                                       int param_count = -1,
                                       bool imported_module = false);

    // The whole-source checks applied to a NAAb file before it runs: secrets,
    // PII and incomplete logic over the full text. Function-body checks cannot
    // see what sits outside a function, such as a top-level `export let`.
    // Applied to the entry file and to every imported module, on both engines.
    std::string checkNaabSourceText(const std::string& source,
                                    const std::string& source_file);

    // The three static entry points above scan text the governed side chose,
    // and a pattern only the backtracking matcher reads can take time
    // superlinear in it (A89). Each runs under one step budget
    // (naab::rx::ScanBudget); a scan that runs past it is refused at HARD
    // (governance.scan_budget) -- never passed as if it had found nothing.
    static constexpr std::uint64_t kScanSteps = 400000000;

    // --- Polyglot Optimization Checks ---
    std::string checkPolyglotOptimization(const std::string& language,
                                          const std::string& code,
                                          int line = 0);

    // --- Empirical Profiling ---
    void writeProfileEntry(const std::string& language,
                           const std::string& task_category,
                           const std::string& code_hash,
                           int64_t duration_us);
    bool loadCalibration();
    bool isProfilingEnabled() const;
    const std::map<std::string, std::map<std::string, CalibrationEntry>>&
        getCalibrationData() const { return calibration_data_; }

    void suggestBetterLanguage(const std::string& current_lang,
                               const std::string& code,
                               const std::string& task_type,
                               const std::vector<std::string>& optimal_langs,
                               int improvement_percent,
                               const std::vector<std::string>& reasons);

    // --- Output Baselines ---
    std::string checkBaseline(const std::string& key, const std::string& output,
                               const std::string& type, int line = 0);
    void recordBaseline(const std::string& key, const std::string& output,
                         const std::string& type);
    // One inline block's baseline, keyed by its language, text and line, and
    // by the values bound into it when it has any (A143) -- the one place both
    // engines build the key (A56).
    std::string checkOutputBaseline(const std::string& language, const std::string& code,
                                    const interpreter::NaabVal& result, int line,
                                    const std::vector<std::pair<std::string, interpreter::NaabVal>>&
                                        inputs = {});
    // The output baselines file as the engine opens it: baselines.path,
    // relative to govern.json's directory.
    std::string outputBaselinesFile(const GovernanceRules& r) const;

    // --- Drift Tracking ---
    void writeDriftEvent(const std::string& language, const std::string& task_type,
                         const std::string& code_hash, const std::string& expected,
                         const std::string& got, int line, int consensus, int total,
                         const std::string& file);
    void analyzeDriftTrend(const std::string& language);

    // --- Polyglot Consensus Verification ---
    // Returns error string on hard enforcement failure, empty string otherwise
    std::string verifyPolyglotResult(
        const std::string& language,
        const std::string& code,
        const std::string& result_str,
        int line = 0);
    bool isVerificationEnabled() const;

    // --- Summary & Reporting ---
    // A copy taken under results_mutex_. It returned a reference to the live
    // vector, which async fns and agent.batch workers append to (and may
    // reallocate) while a report or the bolo module reads it (A86). Never call
    // it while holding results_mutex_ (std::mutex is not recursive).
    std::vector<CheckResult> getCheckResults() const {
        std::lock_guard<std::mutex> lock(results_mutex_);
        return check_results_;
    }
    std::string formatSummary() const;
    std::string formatSummaryOneLine() const;
    void printDashboard() const;
    void resetCheckResults() {
        std::lock_guard<std::mutex> lock(results_mutex_);
        check_results_.clear();
        evicted_ = EvictedCheckTally{};   // A193: a reset starts the count over
    }
    // A193: what the cap has evicted so far (a copy, under results_mutex_).
    EvictedCheckTally evictedCheckTally() const {
        std::lock_guard<std::mutex> lock(results_mutex_);
        return evicted_;
    }

    // Feature 1: Check if any HARD violation was recorded
    bool wasBlocked() const;

    // Feature 2: Quality gate evaluation — returns empty if passed, error msg if failed
    std::string evaluateQualityGate() const;

    // Cumulative risk scoring
    int getCumulativeScore() const { return cumulative_score_; }
    std::string formatScoreBreakdown() const;
    bool verifyScoreIntegrity() const;

    // --- Scoring Calibration (operator-driven weight overrides) ---
    // Raise-only (A60): a weight below the rule's current weight is refused and
    // `refused` says why; lowering is the operator's, in the calibration file.
    bool calibrateRule(const std::string& rule_name, int weight_override, const std::string& reason,
                       std::string* refused = nullptr);
    bool resetCalibration(const std::string& rule_name);
    std::unordered_map<std::string, ScoringCalibrationEntry> getCalibrationOverrides() const;

    // --- Environment Attestation ---
    std::vector<AttestationResult> runAttestation();
    // The load path's line when prerequisites are configured and this process
    // does not run them (allowPrerequisites(false)); printed once per process.
    void notePrerequisitesNotRun() const;
    // What the last runAttestation() found (the load's, when allowed).
    const std::vector<AttestationResult>& attestationResults() const { return attestation_results_; }

    // --- Contradiction Detection ---
    std::vector<ContradictionResult> detectContradictions();
    std::vector<ContradictionResult> contradictionsIn(const GovernanceRules& r) const;
    std::vector<ContradictionResult> contradictionsForUser() const;   // in an app under NAAB_APP_RULES

    // For what stops an app by a rule its user gave it: the line that says which of
    // theirs it was, the first of `settings` that made the app stricter; else "".
    std::string userRuleLine(const std::vector<std::string>& settings) const;

    // Feature 4: Governance baseline regression detection
    void saveGovernanceBaseline() const;
    std::string checkGovernanceBaseline() const;  // empty = no regression

    // Drift detection: structural regression gate
    struct DriftMetrics {
        int functions = 0;
        int exports = 0;
        int structs = 0;
        int loc = 0;
        bool has_main = false;
        std::vector<std::string> function_names;
        std::vector<std::string> export_names;
        std::map<std::string, int> param_counts;         // Gate 1: per-function param count
        std::vector<std::string> imports;                 // Gate 2: use statement module names
        std::map<std::string, int> complexity_scores;     // Gate 3: per-function complexity
        int comment_lines = 0;                            // Gate 4: comment line count
        int code_lines = 0;                               // Gate 4: code line count
        int polyglot_blocks = 0;                          // Gate 6: polyglot block count
        std::vector<std::string> polyglot_languages;      // Gate 6: unique languages used
        std::map<std::string, std::vector<std::string>> struct_fields;  // Gate 7: per-struct field names
        std::vector<std::string> test_functions;           // Gate 8: test_* function names
        std::map<std::string, std::string> body_hashes;    // Gate 11: SHA-256 of function bodies
        std::map<std::string, double> param_utilization;   // Gate 12: fraction of params used in body
        bool config_present = false;                       // Gate 13: was govern.json found?
        std::string config_hash;                           // Gate 13: SHA-256 of govern.json content
        std::string script_dir;                            // Gate 14: canonical directory of script
        bool signature_present = false;                    // Gate 16: was govern.json.sig found?
        bool baseline_signature_present = false;           // Gate 16b: was drift-baseline.json.sig found?
        std::map<std::string, int> polyglot_loc;           // Gate 17: per-function polyglot line counts
        std::string main_body_hash;                        // Gate 11b: SHA-256 of main{} body
    };
    static DriftMetrics collectDriftMetrics(const ast::Program& program,
                                            const std::string& source,
                                            const std::string& script_path);
    static std::string extractMainBodyPublic(const std::string& source);
    std::string checkDriftDetection(const std::string& filename,
                                    const DriftMetrics& current);
    void saveDriftBaseline(const std::string& filename,
                           const DriftMetrics& metrics) const;
    std::string resolveDriftBaselinePath() const;

    // Integrity: Ed25519 + legacy HMAC signature verification (V-SC-009)
    bool verifyFileSignature(const std::string& file_path) const;
    // Same, judging signature AGE by `policy` -- the trust section of the
    // config being verified, for callers that verify a file before installing
    // the rules parsed from it (startup load, extends bases).
    bool verifyFileSignature(const std::string& file_path,
                             const TrustPolicyConfig& policy) const;
    // Same verification, but the failure reason is returned in `diagnostics`
    // instead of being printed. For the mid-run reload path, where a failure
    // keeps the current config rather than blocking the run.
    bool verifyFileSignatureQuiet(const std::string& file_path,
                                  std::string& diagnostics) const;
    // The same, judged by `policy` (X31: a reloaded extends child by the trust
    // policy merged over its new parents).
    bool verifyFileSignatureQuiet(const std::string& file_path,
                                  const TrustPolicyConfig& policy,
                                  std::string& diagnostics) const;
    bool verifyContentSignature(const std::string& file_path, const std::string& content,
                                security::SignedKind kind) const;
    // A verified signature's age under the trust policy (max_signature_age_days,
    // require_fresh_signature) at stale_signature_level. False: refuse it.
    bool signatureAgeAcceptable(const std::string& file_path, int64_t signed_at) const;
    bool verifySignatureImpl(const std::string& file_path, const std::string& content,
                             security::SignedKind kind) const;
    static bool signFile(const std::string& file_path, security::SignedKind kind);
    // The bytes a signature covers, read the one way every signer and every
    // signature check reads them: signFile(), verifyFileSignature(), the drift
    // baseline and the capability manifest. Text mode, as signFile has always
    // read: on Windows the C runtime turns CRLF into LF, so a file signed on one
    // platform still verifies after a checkout that converted its line endings
    // (the committed example govern.json.sig files), and a file saved with CRLF
    // verifies after it is signed. The capability manifest used to be read in
    // binary mode while signFile read text, so on Windows a CRLF manifest was
    // signed over other bytes than the run checked and never verified (observed
    // on the Windows runner, #357). A caller that also parses the file parses
    // what this returned, and holds a project::ReadOnce when the signature is
    // checked by path, so the signature and the parse judge the same bytes: the
    // config loader did neither until A372.
    // False when the file cannot be opened, or holds more than kMaxRulesBytes.
    static bool readSignedFile(const std::string& path, std::string& content);
    bool isBlockedFlag(const std::string& flag) const;
    static std::string getKeyFingerprint();

    // Read private key PEM from NAAB_SIGNING_KEY env var (for CLI key-signing operations).
    static std::string readSigningKeyForCLI();

    // Is NAAB_SIGNING_KEY the trusted private key whose signature stored_sig
    // ("ed25519:..." as read from govern.json.sig) is over content? This is the
    // authority to use a flag the owner locked: the private key, never the
    // public one.
    static bool signingKeySignedContent(const std::string& content,
                                        const std::string& stored_sig);

    // Feature 5: Environment selector
    void applyEnvironment(const std::string& env_name);
    // The mode this config runs in once the named environment is laid over it
    // (the loaded mode for an empty or unknown name). Decide-only: rules are
    // not changed. The CLI uses it to refuse the tree-walker under enforce.
    GovernanceMode modeUnderEnvironment(const std::string& env_name) const;
    // A239: the key settings whose variable was not set when the config was
    // read, for each one whose feature would use the key -- the telemetry
    // chain, the audit chain, attestation signing. A setting a literal key
    // still covers, or whose feature is off, is not listed. The setting path
    // only, never the variable's name or value.
    std::vector<std::string> unsetKeyVariableSettings() const;

    // Phase 8.4: Runtime version pinning. Called from checkPolyglotBlock()
    // for every block about to run, on both engines and every entry point;
    // returns the enforce() verdict ("" = pass or advisory). An observed
    // version of "" means the executor reports none: that is reported at the
    // pin's level as unverifiable, never treated as a pass. probe_failure is
    // why the version check that ran failed (lastRuntimeVersionProbeFailure()),
    // "" when none ran: the message then says the check failed instead of
    // calling the pin unsatisfiable (A145).
    std::string checkRuntimeVersions(const std::string& language,
                                      const std::string& observed_version,
                                      const std::string& probe_failure = "");

    // --- Advisory Output Control ---
    void emitAdvisory(const std::string& msg);
    void flushGroupedAdvisories();
    // End of run: score validation failures recorded after a handle's last turn
    // (see ContextDriftAnalyzer::scoreUnconsumedValidationsAtExit). Called from
    // flushGroupedAdvisories(), which every exit path already calls.
    void scoreUnconsumedValidations();

    // Report generation
    std::string generateJsonReport() const;
    std::string generateSarifReport() const;
    std::string generateJunitReport() const;
    std::string generateCsvReport() const;
    std::string generateHtmlReport() const;
    void writeReports() const;
    std::string generateExplanation(const std::string& rule_name,
                                    EnforcementLevel level,
                                    bool passed,
                                    const std::string& rationale) const;

    // Agent review: LLM-based governance phase (detection → validation → scoring)
    void runAgentReview(const std::string& source);
    void setSource(const std::string& source);
    // The same, with the path of the file the text came from (PR 3: a
    // must_produce refusal names its function's subject from it).
    void setSource(const std::string& source, const std::string& source_file);
    void runGovernanceVoice();

    // --- Behavioral Sequence Detection ---
    std::string emitEvent(RuntimeEventType type, const std::string& detail,
                          const std::string& file = "", int line = 0,
                          const std::string& content_fingerprint = "",
                          int output_tokens = 0, int thinking_tokens = 0,
                          const std::unordered_set<std::string>& content_keywords = {},
                          int input_tokens = 0, bool thinking_reported = true,
                          std::shared_ptr<const naab::claims::ClaimReading> claims = nullptr);
    // The event a polyglot block is to sequence detection: a shell command, or a
    // process start for every other language. Every route that runs a block asks
    // this before it runs one; "" lets it run.
    std::string emitPolyglotEvent(const std::string& language,
                                  const std::string& file, int line);
    void setAgentTurn(int handle_id, int turn);
    void setAgentContext(int handle_id, int turn, const std::string& config_name);
    // B7: sets this thread's "inside an agent turn" mark, returns the old one
    // (AgentTurnEventScope is the only caller).
    static bool exchangeInAgentTurn(bool in_turn);
    int getCurrentAgentTurn() const { return current_agent_turn_.load(std::memory_order_relaxed); }
    void setInheritedPressure(int handle_id, double pressure);
    void recoverCoherence(int handle_id);  // F15: coherence recovery at pipeline transitions
    void setPipelineDepth(int handle_id, int depth);  // F3: set pipeline nesting depth
    int consumeRiskBudget(const std::string& config, int cost);   // F8: consume budget, return remaining
    int getRemainingBudget(const std::string& config) const;      // F8: query remaining budget
    std::string checkGovernanceHealth(int turn);    // F4: verify governance instrumentation
    void emitEndOfRunHealthWarnings(FILE* fp, const std::string& timestamp) const;  // Fix 5B: end-of-run safety net
    double computeGovernanceEntropy() const;        // F16: entropy of governance check results
    GovernanceLevel getGovernanceLevel() const;     // F6: current system-wide governance level
    PulseVerdict computePulseVerdict(int turn);     // compute and update pulse health
    PulseVerdict getPulseVerdict() const;            // read current pulse verdict
    GovernancePulse getPulse() const;                // full pulse struct for dashboard/stdlib
    int getGovernanceEpoch() const;                   // monotonic evidence epoch counter
    // De-escalation hysteresis state, for telemetry. The engine knows whether
    // a turn counted as calm and which handle owns the counter; nothing
    // emitted it, so the predicate had to be reconstructed externally -- and
    // shipped WRONG TWICE before matching (first "any analyzed turn", then
    // "turn with no penalty", neither of which is what the engine tests).
    int getDeescalateCalmTurns() const;
    int getDeescalatePressureHandle() const;
    static int verifyTelemetryChain(const std::string& filepath,
        const std::string& hmac_key = "");

    // What the chain verification found, for a caller that reports it itself
    // (naab-gov replay). One implementation: verifyTelemetryChain() is
    // analyzeTelemetryChain() with no bounds, printing as it always has.
    struct TelemetryChainRun {
        std::string run_id;
        long long chained = 0;
        long long hash_mismatches = 0;   // TAMPER
        long long link_breaks = 0;       // BREAK: prev_hash mismatch
        long long legacy_restarts = 0;
        bool has_start = false;
        bool has_end = false;
        long long declared = -1;         // RunEnd's chained_events, -1 if none
        bool count_mismatch = false;     // RunEnd declares another count
    };
    struct TelemetryChainReport {
        bool opened = false;
        long long lines = 0;
        long long chained = 0;
        long long unchained = 0;
        long long corrupt = 0;           // not JSON, or a hash field of the wrong type
        long long skipped = 0;           // over the byte or nesting bound: not read
        long long breaks = 0;            // everything verifyTelemetryChain counts
        long long warnings = 0;
        std::vector<TelemetryChainRun> runs;   // in file order
    };
    // max_line_bytes / max_depth of 0 mean unbounded. A line over a bound is
    // not parsed: it is counted in `skipped`, and the link to the event after
    // it is not judged (what it should have been is unknown).
    static int analyzeTelemetryChain(const std::string& filepath,
        const std::string& hmac_key, size_t max_line_bytes, int max_depth,
        bool print, TelemetryChainReport& report);

    // The key a chain verification uses when none is given on the command
    // line: the one place that reads it (--verify-telemetry-chain and
    // naab-gov replay both call this).
    static std::string telemetryChainKeyFromEnvironment();            // CLI: --verify-telemetry-chain
    int checkDecisionTraceCoherence(const std::string& agent_config);  // F17: contradictions in traces
    std::string checkTemporalCoupling();  // F10: inter-agent timing correlation
    std::string checkAdmission(const std::string& agent_config);
    // The CRITICAL-level suspension alone, without checkAdmission()'s spend
    // projection. agent.commit() applies this: committing makes no API call, so
    // the projection would refuse a free transition, but a CRITICAL suspension
    // must still hold at the moment a proposal becomes real.
    std::string checkCriticalSuspension(const std::string& agent_config);
    // F7 pipeline separation of duties: adjacent stages `prev_stage` and
    // `stage` share `shared_config`. Enforced through enforce() at the
    // configured level, so HARD is uncatchable like every other HARD block.
    void checkPipelineSeparation(size_t prev_stage, size_t stage,
                                 const std::string& shared_config);
    // requirements.main_block: both engines call this before running a
    // top-level program, through enforce(), so the level means what it does
    // everywhere else (HARD exits 3, SOFT honours the override).
    void checkMainBlockRequired(bool has_main_block);

    // Output admissibility — post-CDD gate on response coherence
    struct OutputAdmissibilityResult {
        bool admissible = true;
        // The verdict was reached without a basis to judge. A LOW coherence is
        // still meaningful while undetermined — objective signals (byte-identical
        // repetition) are charged from turn 1 — so this marks the PASS direction
        // only: "nothing categorical fired", not "this response is coherent".
        bool undetermined = false;
        double coherence_score = 1.0;
        double threshold = 0.70;
        std::string action;
    };
    OutputAdmissibilityResult checkOutputAdmissibility(int handle_id, int turn,
        const std::string& agent_config);
    void emitOutputAdmissibilityAttestation(const std::string& agent_config,
        int turn, double coherence_score, double threshold);
    // Per-tool-call gate (gate_tool_calls): throws per the configured OA level.
    [[noreturn]] void enforceOutputAdmissibilityGate(const std::string& agent_config,
        const std::string& tool_name, double coherence_score);

    std::string recordAutonomousAction(const std::string& agent_config);
    int getAutonomousActionCount() const;
    size_t getUniqueAgentCount() const;
    // A243: exposure_tracking.max_unique_agents counts agent HANDLES, at both
    // of its sites -- agent.create() and the admission check before a send --
    // so the two read one number. agentCreate() reports each handle it makes.
    void noteAgentHandleCreated() { agent_handles_created_.fetch_add(1, std::memory_order_relaxed); }
    int agentHandlesCreated() const { return agent_handles_created_.load(std::memory_order_relaxed); }
    std::string checkBehavioralSequence(const governance::SequenceMatchResult& match);
    std::string checkPreExecution(governance::RuntimeEventType type,
                                   const std::string& detail,
                                   const std::string& file = "",
                                   int line = 0);
    // Ends a checkPreExecution() consumption on this thread. The caller of a
    // pre-checked action calls it once the action has returned or thrown: the
    // action's own record (which the consumption suppresses) has happened by
    // then or never will, and a mark left set swallows the next unrelated event.
    void endPreExecutionScope();
    std::string checkContextDrift(int handle_id, int turn,
                                  const std::string& error = "");

    // Agent environment: get drift state for environment dict
    std::optional<governance::DriftState> getDriftState(int handle_id) const;

    // Get minimum coherence across all tracked agents (for multi-agent dashboard/health)
    double getMinAgentCoherence() const;

    // Initialize mandate keywords for semantic mandate alignment signal
    void initializeMandateKeywords(int handle_id, const std::unordered_set<std::string>& keywords);
    void initializeGrantedCapabilities(int handle_id, const std::unordered_set<std::string>& caps);
    void recordBlockedCapability(int handle_id, const std::string& detail);

    // Bind per-agent CDD signal overrides (context_drift_signals) to a handle
    void setSignalOverrides(int handle_id, const std::map<std::string, bool>& overrides);

    // Add instruction keywords from user prompts (for instruction recall signal).
    // visible_turns: turns visible in the context window sent (0 = no windowing).
    void addInstructionKeywords(int handle_id, const std::unordered_set<std::string>& keywords,
                                int visible_turns = 0);

    // Extract plan steps from agent response (for plan drift signal)
    void extractPlanFromResponse(int handle_id, const std::string& response_text);

    // Record tool result keywords (for tool chain integrity signal)
    void recordToolResult(int handle_id, const std::string& tool_name,
                          const std::unordered_set<std::string>& result_keywords);

    // Record tool execution outcome for claim-result reconciliation
    void recordToolOutcome(int handle_id, const std::string& tool_name, bool success);

    // Record external validation outcome (S22) — forwards to the drift analyzer.
    bool recordValidationOutcome(int handle_id, bool passed,
        const std::unordered_set<std::string>& detail_keywords = {},
        int evidence_count = -1);
    // Claims (Bundle 20 PR 5): see ContextDriftAnalyzer::recordReplyClaims /
    // settleClaims.
    std::vector<std::string> recordReplyClaims(int handle_id, int turn,
                                               const naab::claims::ClaimReading& reading);
    ContextDriftAnalyzer::ClaimSettlement settleClaims(int handle_id, bool passed);

    // Set per-turn prompt keywords (for prompt compliance signal)
    void setTurnPromptKeywords(int handle_id, const std::unordered_set<std::string>& keywords);

    // Record governance level escalation for effectiveness tracking
    void recordEscalation(int handle_id, int from_level, int to_level);

    // Update quarantine streak: increments on quarantine, resets on admissible.
    int updateQuarantineStreak(int handle_id, bool quarantined);

    // Reset drift state for a specific handle (agent.reset() — fresh conversation).
    void resetDriftState(int handle_id);
    // Bundle 23 PR 2: a shape run starts an agent's conversation over and
    // keeps what CDD learned about it (ContextDriftAnalyzer).
    void beginNewConversation(int handle_id);

    // Reality checkpoint: get pressure data for response dict
    struct CheckpointData {
        bool fired = false;         // true if checkpoint fired this turn (ADVISORY)
        double pressure = 0.0;
        int sustained_turns = 0;
    };
    CheckpointData getCheckpointData(int handle_id, int turn) const;

    // Execution attestation: signed proof that governance checks passed for an action
    void emitAttestation(const std::string& action_type,
        const std::string& agent_config, int turn, double pressure);

    // Refusal attestation: non-binding evidence that governance blocked an action.
    // `record_id` is the refusal's own CheckResult (A204): the attestation's
    // rationale, trace, escalation flag and CWE ids come from that record, found
    // again by id, never from whichever result another thread pushed last.
    void emitRefusalAttestation(const std::string& rule_name,
        EnforcementLevel level, const std::string& enforcement_path,
        const std::string& violation_message, uint64_t record_id);

    // FIX-DX-8: Scope pattern validation
    void validateScopePatterns(const std::vector<std::string>& function_names);

    // --- Audit Trail ---
    void logAuditEvent(const std::string& event_type,
                       const std::string& rule_name,
                       const std::string& message,
                       const std::string& file = "",
                       int line = 0);

    void logPolyglotExecution(const std::string& language,
                              const std::vector<std::string>& bound_vars,
                              int64_t duration_us,
                              const std::string& file = "",
                              int line = 0,
                              const std::string& runtime_version = "");

    void logTaintDecision(const std::string& var_name,
                          const std::string& decision,
                          const std::string& sink,
                          const std::string& file = "",
                          int line = 0);

    void logContractCheck(const std::string& func_name,
                          const std::string& result,
                          const std::string& detail,
                          const std::string& file = "",
                          int line = 0);

    // --- Pass 2: Post-Execution Audit ---
    void addPolyglotExecution(const PolyglotExecutionRecord& record);
    void addTaintFlow(const TaintFlowRecord& flow);
    void addSideEffect(const std::string& type, const std::string& detail,
                       const std::string& file, int line);
    void runPostExecutionAudit();

    // --- Taint Tracking ---
    void markTainted(const std::string& var_name,
                     const std::string& origin_func = "",
                     const std::string& origin_arg = "",
                     const std::string& file = "",
                     int line = 0);
    void clearTaint(const std::string& var_name);
    bool isTainted(const std::string& var_name) const;
    std::optional<TaintMetadata> getTaintLineage(const std::string& var_name) const;
    std::string checkTaintedSink(const std::string& var_name,
                                  const std::string& sink_type,
                                  const std::string& file, int line);
    // The same decision for a value the CALLER knows is tainted (the VM's
    // taint_stack_), without passing that knowledge through the shared taint
    // set. Marking a fixed label, checking it and clearing it is three lock
    // acquisitions on a name every thread uses: with async fns sharing the
    // engine, one thread's clear landed between another's mark and check, and
    // that write reached its sink unchecked (A65 follow-up).
    // origin_func/origin_arg: the value's lineage, traced when lineage is on.
    std::string checkTaintedValueAtSink(const std::string& label,
                                        const std::string& sink_type,
                                        const std::string& file, int line,
                                        const std::string& origin_func = "",
                                        const std::string& origin_arg = "");
    // The tree-walker's check of an EXPRESSION it found tainted (no single
    // variable to name): the same decision as checkTaintedValueAtSink(), with
    // the expression wording ("expression contains untrusted data"). It used to
    // decide the level itself and return the message, so under audit the run
    // ended (exit 1) with nothing recorded (A83(e)).
    std::string checkTaintedExpressionAtSink(const std::string& sink_type,
                                             const std::string& file, int line);
    bool isTaintSource(const std::string& func_name) const;
    bool isSanitizer(const std::string& func_name) const;
    // Is this sink name one taint_tracking.sinks lists? The match a run's
    // checkTaintedSink() / checkTaintedValueAtSink() decide by (prefix, and
    // file.append counted as file.write); the static flow report asks the same
    // function, so the two cannot disagree on what a sink is.
    bool isTaintSink(const std::string& sink_type) const;
    // Active, with taint_tracking enabled: the compiler emits the VM's runtime
    // condition-taint instructions only then.
    bool taintTrackingEnabled() const;

    // BUG-O: Save/restore taint state for module loading isolation
    std::unordered_set<std::string> saveTaintState() const;
    void restoreTaintState(const std::unordered_set<std::string>& state);

    // V-GOV-004: counter state snapshot for async task inheritance.
    // Mirrors saveTaintState/restoreTaintState — counters reset to zero in each
    // new Interpreter; async tasks must inherit parent's accumulated counts so
    // that limits like polyglot_blocks are not bypassed by spawning async tasks.
    struct CounterState {
        int polyglot_block_count = 0;
        int total_polyglot_lines = 0;
        std::unordered_set<std::string> counted_polyglot_blocks;
        long long polyglot_time_used_ms = 0;
        int advisory_count       = 0;
        int advisory_suppressed  = 0;
    };
    CounterState saveCounterState() const;
    void restoreCounterState(const CounterState& state);

    // BUG-D: Track if last function return was tainted
    bool lastReturnWasTainted() const;
    void setLastReturnTainted(bool v);
    void setLastReturnTainted(bool v, const std::string& source_func);
    const std::string& lastTaintSource() const;  // per thread, see setLastReturnTainted()

    // --- Hooks ---
    void fireHook(const HookConfig& hook,
                  const std::unordered_map<std::string, std::string>& vars);

    // --- Schema Validation ---
    static std::vector<std::string> validateSchema(const std::string& json_path);
    // The same for the config this engine loaded and every parent it extends;
    // a parent's warning names the parent (A340).
    std::vector<std::string> unknownKeyWarnings() const;

private:
    // checkTaintedSink() and checkTaintedValueAtSink() once the value is known
    // tainted: the sink match, the record and the message. One copy, so the two
    // entry points cannot drift.
    // expression: the value is a whole expression, named by no variable
    // (checkTaintedExpressionAtSink(), the tree-walker's expression path).
    std::string taintedSinkDecision(const std::string& var_name,
                                    const std::string& sink_type,
                                    const std::string& file, int line,
                                    bool expression = false);

    // --- extends / policy distribution ---
    // chain_texts / chain_paths, when given, receive each parent's raw JSON and
    // path in chain order (the nearest parent first), for the reload's
    // declared-order comparison and its change detection (X12).
    bool loadWithExtends(const std::string& path, int depth,
                         int max_depth, std::set<std::string>& visited,
                         GovernanceRules& child_rules, const std::string& run_dir,
                         std::vector<std::string>* chain_texts = nullptr,
                         std::vector<std::string>* chain_paths = nullptr);
    static void mergeRules(const GovernanceRules& base, GovernanceRules& child,
                           const InheritanceConfig& cfg);
    // The extends floor (A98): after the merge, every security setting is at
    // least as strict as the parent's, whatever the merge strategy. false (and
    // `error`) when two allow lists admit nothing in common. run_dir is the
    // directory of the config the program runs under, against which relative
    // path entries resolve.
    static bool applyExtendsFloor(const GovernanceRules& base, GovernanceRules& child,
                                  const std::string& run_dir, std::string& error);
    // Lays the rules a person gives an app (NAAB_APP_RULES) over the app's own:
    // the stricter of two values stays. False, with the reason printed, when the
    // file cannot be read or names anything that is not a rule to tighten. `text`
    // is what was read.
    bool layUserRules(const std::string& file, GovernanceRules& app, std::string& text);
    std::string user_rules_path_;   // that file, "" without one
    std::vector<std::string> user_rules_folders_;   // the folders it allows, for the refusal that is about them
    std::vector<std::string> user_rules_keys_;      // its settings that make the app stricter, for a refusal by one
    std::set<std::string> author_contradictions_;   // what the app's own rules say against each other
    std::string userRuleOf(const std::string& message) const;   // the same, by a refusal's "Rule:" line
    static std::string resolveExtendsPath(const std::string& extends_val,
                                          const std::string& config_dir);

    // C1: thread-local snapshot for data-race-free rules access
    class RulesSnapshot;
    friend class RulesSnapshot;
    const GovernanceRules& rules() const;
    std::shared_ptr<const GovernanceRules> rulesPtr() const;

    std::atomic<bool> active_{false};
    bool override_enabled_ = false;
    std::string override_reason_;
    std::unordered_map<std::string, int> override_counts_;
    mutable std::unordered_map<std::string, ApprovalToken> approval_cache_;
    mutable int64_t approval_mtime_ = 0;
    mutable std::mutex approval_mutex_;
    // 0 before the program started, 1 while it runs, 2 after it finished (A297).
    std::atomic<int> program_stage_{1};   // A297: unknown until an entry point says
    // Rules whose stored grant was refused and said so on stderr, once a run
    // each (A296). Guarded by approval_mutex_.
    mutable std::set<std::string> approval_refusal_noted_;
    // Prints, once per rule, why a stored grant was refused. Called with
    // approval_mutex_ held.
    void noteRefusedApprovalOnce(const std::string& rule_name, const std::string& why) const;
    std::string loaded_path_;
    // The raw JSON (compact) of every file of the installed config's extends
    // chain, child first, and their paths: set by loadFromFile(), replaced by an
    // accepted reload. The declared-order ratchet compares every level of the
    // chain (X12: it compared the child's text alone, so a setting the child
    // inherits was in neither text and a parent could be loosened by a reload),
    // and reloadIfChanged() watches every path (a parent edited alone was never
    // re-read).
    std::vector<std::string> installed_chain_texts_;
    std::vector<std::string> installed_chain_paths_;
    // The directories trusted keys are read from, as found at the first load
    // (A339); protected on every load and reload.
    std::vector<std::string> trust_store_paths_;
    // The `extends` parents this run has installed and their signatures, links
    // resolved when installed (A343). Grow-only: a parent a reload dropped
    // stays protected.
    std::vector<std::string> parent_files_seen_;
    // Run identity, computed once at load and emitted on the RunStart anchor.
    //
    // Telemetry could not say WHICH config produced a run. report.py reads
    // src/govern.json, which need not be the file that ran, and nothing in the
    // evidence could settle it — the prose-arm verification had to be resolved
    // by asking a human which arm had been executed.
    //
    // Deliberately hashes FILE CONTENT, not the resolved GovernanceRules:
    // GovernanceRules holds ~50 unordered containers and has no canonical
    // serializer, so hashing it would be non-deterministic and the fingerprint
    // would differ between two runs of one config — failing the only test that
    // makes it meaningful. Content hashes are also machine-independent, where
    // canonical PATHS would vary per checkout.
    //
    // Digests, never the prompts themselves: system prompts are operator content
    // and telemetry is forwarded to webhooks and SIEMs.
    std::string config_fingerprint_;   // over every file in the extends chain
    std::string mandate_digest_;       // over agent name + system_prompt, sorted
    std::string last_error_;   // "not_found" or empty when loaded successfully
    std::shared_ptr<const GovernanceRules> rules_ptr_;
    std::vector<CheckResult> check_results_;
    mutable std::mutex results_mutex_;  // V-CONC-007: Thread-safe check_results_ access
    uint64_t check_record_seq_ = 0;     // A65: CheckResult::record_id source, under results_mutex_
public:
    static constexpr size_t MAX_CHECK_RESULTS = 10000;  // V-GOV-024: Cap telemetry entries
    // A177: the cap compacts only once the list is this far over it, so a
    // record is amortised constant time; at most MAX + SLACK results are held.
    static constexpr size_t CHECK_RESULTS_SLACK = MAX_CHECK_RESULTS / 10;
private:
    EvictedCheckTally evicted_;          // A193, under results_mutex_
    GovernancePulse pulse_;  // Governance self-health assessment (writes under results_mutex_)
    std::string agent_id_ = "anonymous";
    std::string run_id_;  // Unique per-execution ID for telemetry run separation
    std::string active_env_;            // Set by applyEnvironment()
    std::unordered_map<std::string, int> emitted_advisories_;  // Advisory occurrence counts (escalation)
    // Where each COUNTED occurrence came from (checkFile[:line], i.e. <agent:NAME>
    // for agent-path checks), oldest first, trimmed to the count. The count is
    // per rule name for the whole engine, so without this an escalation cannot
    // say whose occurrences ended the run. Guarded by results_mutex_.
    std::unordered_map<std::string, std::deque<std::string>> advisory_sites_;
    void decayAdvisoryHistory();  // halve occurrence counts on epoch boundary (caller must hold results_mutex_)
    bool preflight_mode_ = false;  // F8: marks results as preflight during preflightIntentCheck
    std::unordered_set<std::string> taint_set_;
    std::unordered_map<std::string, TaintMetadata> taint_lineage_;
    mutable std::mutex taint_mutex_;  // BUG-N: Thread-safe taint operations
    // BUG-D's return-taint flag and its source are PER THREAD (governance_checks.cpp),
    // not members: every VM, async fn workers included, shares one engine.

    // Execution-based contracts (v6)
    bool in_contract_test_ = false;  // Re-entrancy guard for execution contracts
    ContractCallFn vm_call_fn_;        // VM function caller (type-erased)
    ContractGlobalsFn vm_globals_fn_;  // VM globals accessor (type-erased)
    interpreter::NaabVal jsonStringToNaabVal(const std::string& json_str);
    interpreter::NaabVal callContractTestFunction(
        const std::string& func_name, const std::vector<interpreter::NaabVal>& args);
    // The contracted function as the program has it; null when it neither
    // defines nor imports it (runExecutionContracts skips and names those).
    interpreter::NaabVal resolveContractTestFunction(const std::string& func_name);
    std::string checkMustProduce(const std::string& func_name,
                                  const FunctionContract& contract, int line);
    std::string checkMustVary(const std::string& func_name,
                               const FunctionContract& contract, int line);
    std::string checkMustDifferentiate(const std::string& func_name,
                                       const FunctionContract& contract, int line);
    std::string checkMustHandleCase(const std::string& func_name,
                                     const FunctionContract& contract, int line);
    std::string checkMustSatisfy(const std::string& func_name,
                                  const FunctionContract& contract, int line);

    // Behavioral Sequence Detection
    BehavioralSequenceDetector sequence_detector_;
    ContextDriftAnalyzer drift_analyzer_;
    std::atomic<int> current_agent_turn_{0};
    std::atomic<int> current_agent_handle_{0};
    // Process-wide fallback engine for the embedded-Python audit hook on
    // Python-spawned threads (see getProcessCurrent()).
    static std::atomic<GovernanceEngine*> s_process_current_;
    std::string current_agent_config_;         // agent config name for BSD identity
    mutable std::mutex agent_config_mutex_;     // guards current_agent_config_
    std::atomic<bool> bsd_enabled_{false};

    // Exposure tracking: aggregate autonomous action counters
    std::atomic<int> autonomous_actions_{0};
    std::unordered_set<std::string> unique_agents_;  // names that acted (display only)
    std::atomic<int> agent_handles_created_{0};      // A243: what the limit counts
    // Per-handle pipeline depth — authoritative across worker threads
    std::unordered_map<int, int> pipeline_depths_;
    mutable std::mutex exposure_mutex_;         // guards unique_agents_ + pipeline_depths_
    std::atomic<bool> cdd_enabled_{false};
    std::atomic<bool> agent_governance_active_{false};  // Fix 3B: only count consecutive_passes during agent phase

    // F8: Per-agent risk budget
    std::unordered_map<std::string, int> agent_risk_consumed_;
    mutable std::mutex risk_budget_mutex_;

    // F17: Decision trace coherence
    std::unordered_map<std::string, std::deque<std::string>> agent_decision_traces_;
    mutable std::mutex trace_history_mutex_;

    // F10: Temporal coupling — per-agent event turn tracking
    std::unordered_map<std::string, std::vector<int>> agent_event_turns_;
    mutable std::mutex temporal_mutex_;

    // F6: System-wide governance level
    std::atomic<bool> refusal_closing_printed_{false};   // A174
    std::atomic<int> governance_level_{0};  // GovernanceLevel::NORMAL
    // De-escalation hysteresis: consecutive turns where the computed target
    // level sat below governance_level_. Stepping down one level requires
    // circuit_breaker.deescalate_sustained such turns (escalation stays instant).
    std::atomic<int> deescalate_calm_turns_{0};
    // Handle whose pressure most recently raised or held the level. Calm turns
    // count toward de-escalation only when they come from THIS handle — a calm
    // sibling agent says nothing about the degraded one (all handles share the
    // system-wide governance level). 0 = none recorded.
    std::atomic<int> deescalate_pressure_handle_{0};
    // The calm count AS EVALUATED THIS TURN, which is what telemetry reports.
    //
    // deescalate_calm_turns_ above is live state: it is reset to 0 the instant
    // the step-down fires, and the CDD_TURN row is written afterwards, so an
    // observer reading the live counter sees 0 on exactly the turn the value
    // mattered. Its visible maximum was deescalate_sustained - 1 on any run that
    // stepped down, which made max(field) look comparable to
    // deescalate_sustained while being reliably off by one. Found by keeping an
    // external reconstruction running beside the field and noticing they
    // disagreed (report.py Section 4).
    //
    // This mirror holds the value the engine actually tested, before any reset.
    std::atomic<int> deescalate_calm_observed_{0};

    // The folders of the loaded config. loadFoundConfig() sets all three to the
    // one that holds govern.json; empty for a config given as text or loaded by
    // path alone. Use the one whose question you are asking.
    std::string govern_json_dir_;   // Directory containing govern.json: it, its signature, what lies beside it
    std::string rule_paths_dir_;    // What a relative path written in the rules is relative to
    std::string state_dir_;         // Holds .naab_cache, what NAAb keeps between runs

    // Governance plugins
    // Lazy loading flag. A reload clears it, so a plugin file the new rules
    // add is loaded on the next check; files already loaded are skipped.
    std::atomic<bool> plugins_loaded_{false};
    // Resolved paths of the plugin files loaded into the interpreter.
    std::set<std::string> loaded_plugin_files_;
    // Decision 26: plugins that could not be loaded ("PATH: reason").
    std::vector<std::string> plugin_load_failures_;
    // Decision 25: files a plugin load read, and the paths its imports looked
    // for before the one they found (canonical, '/' separators).
    std::vector<std::string> plugin_read_files_;
    std::vector<std::string> plugin_lookup_paths_;
    mutable std::mutex plugin_files_mutex_;   // guards the four above
    std::string resolvePluginPath(const GovernancePlugin& plugin) const;
    bool in_plugin_check_ = false;          // Re-entrancy guard
    std::unordered_set<std::string> warned_plugin_rules_;  // Dedup warnings

    // Advisory dedup tracking
    struct DupCallEntry { std::string function_name; int count; int line; };
    std::unordered_map<std::string, std::vector<DupCallEntry>> dup_call_summary_;
    std::vector<std::pair<std::string, int>> ptc_functions_; // polyglot try/catch: {name, line}
    // F4: undeclared function effects, accumulated for the end-of-run summary.
    // enforce() dedupes its detail print by RULE NAME, and every undeclared
    // effect shares the rule name "capabilities.functions" -- so without this
    // the first one printed its remedy and the rest were silent, making the
    // advisory tier a one-finding-per-run loop instead of the bootstrap pass
    // it is meant to be. Measured: three violating functions, one reported.
    struct UndeclaredEffect { std::string frame, action, entry; };
    std::vector<UndeclaredEffect> undeclared_effects_;
    std::set<std::string> undeclared_effects_seen_;
    int advisory_count_ = 0;
    int advisory_suppressed_ = 0;
    int agent_review_count_ = 0;  // confirmed findings from agent review phase
    bool agent_review_voiced_ = false;  // true when voice summary was printed (suppress per-rule list)
    bool governance_voiced_ = false;    // true when governance voice summary was printed
    bool voice_ran_ = false;            // runGovernanceVoice() asked the voice (once per engine)
    std::string governance_voice_summary_;  // synthesized remediation guide
    std::string source_;                    // script source (for voice phase)
    std::string source_file_for_history_;   // the entry file source_ came from (PR 3)

    // Attestation results (populated by runAttestation())
    bool attestation_passed_ = true;
    std::vector<AttestationResult> attestation_results_;

    // Cumulative risk scoring
    // INVARIANT: cumulative_score_ >= 0 (monotonic — only increases)
    // INVARIANT: cumulative_score_ == sum of enforce()-path ADVISORY weights
    // NOTE: Pass 2 entries (rule_name prefix "pass2.") bypass enforce() and are excluded
    // INVARIANT: cumulative_score_ <= SCORE_SATURATION_LIMIT
    static constexpr int SCORE_SATURATION_LIMIT = 100000;
    int cumulative_score_ = 0;
    std::unordered_map<std::string, int> score_contributions_;

    // Scoring calibration — operator-driven weight overrides
    mutable std::unordered_map<std::string, ScoringCalibrationEntry> scoring_calibration_;
    mutable std::atomic<bool> scoring_calibration_loaded_{false};
    mutable std::mutex shape_runs_mutex_;  // guards shape_runs_ (Bundle 23 PR 2)
    std::map<std::string, std::map<std::string, int>> shape_runs_;  // shape -> status -> runs
    mutable std::mutex calibration_mutex_;  // guards scoring_calibration_ + dirty flag
    bool scoring_calibration_dirty_ = false;
    void loadScoringCalibration() const;
    void saveScoringCalibration() const;

    // Evidence Epoch — monotonic counter incremented on state transitions
    // Prior-epoch evidence is discounted (database MVCC / court jurisdiction analog)
    std::atomic<int> governance_epoch_{0};
    bool score_yellow_warned_ = false;

    // Ed25519 signature warning dedup (per engine instance, not static)
    mutable std::set<std::string> signature_warned_files_;

    // Pass 2: Post-execution audit data
    std::vector<PolyglotExecutionRecord> polyglot_executions_;
    std::vector<TaintFlowRecord> taint_flows_;
    std::vector<SideEffectRecord> side_effects_;
    std::vector<CrossBlockFlow> cross_block_flows_;

    // Pass 2: Sub-audit functions. A275 (Bundle 24 PR 6): each reads a copy
    // of the audit data taken under audit_data_mutex_ and records its results
    // after the lock is released, so audit_data_mutex_ and results_mutex_ are
    // never held together. The audits held the first while recording (which
    // takes the second), and the validation report held the second while
    // taking the first -- a lock-order inversion ThreadSanitizer reported; the
    // first also ran governance plugin rules and enforce() under it, and the
    // report read three of the four lists with no lock at all.
    struct AuditDataSnapshot {
        std::vector<PolyglotExecutionRecord> polyglot;
        std::vector<TaintFlowRecord> taint;
        std::vector<SideEffectRecord> side;
        std::vector<CrossBlockFlow> cross;
    };
    AuditDataSnapshot auditDataSnapshot() const;
    void auditPolyglotOutputs(const AuditDataSnapshot& a);
    void auditTaintFlows(const AuditDataSnapshot& a);
    void auditDeterminism(const AuditDataSnapshot& a);
    void auditSemanticCorrectness(const AuditDataSnapshot& a);
    void auditCrossBlockFlows(const AuditDataSnapshot& a);
    void auditSideEffects(const AuditDataSnapshot& a);
    std::string computeCoverageReport() const;
    void printValidationReport(const AuditDataSnapshot& a);
    std::string checkDeterminism(const std::string& language, const std::string& code, int line);
    std::string checkOutputEntropy(const std::string& output, int line);
    std::string checkErrorDumps(const std::string& output, int line);

    // Rate limiters
    RateLimiter polyglot_rate_;
    RateLimiter stdlib_rate_;
    RateLimiter file_ops_rate_;

    // Execution counters. The block count is changed by every VM that runs a
    // polyglot block, async fn workers included, so it is one atomic step.
    std::atomic<int> polyglot_block_count_{0};
    // limits.code.max_total_polyglot_lines: the lines of the distinct blocks
    // counted so far (keyed by a SHA-256 of language, line and text), under
    // polyglot_totals_mutex_; async fn workers share the engine. Tracked only
    // while the limit is set, so the set is bounded by the limit.
    int total_polyglot_lines_ = 0;
    std::unordered_set<std::string> counted_polyglot_blocks_;
    mutable std::mutex polyglot_totals_mutex_;
    // limits.timeout.total_polyglot: milliseconds spent in polyglot blocks.
    std::atomic<long long> polyglot_time_used_ms_{0};

    // Audit trail
    std::string last_audit_hash_;
    mutable std::string last_telemetry_hash_;
    // File-anchored telemetry chain state (all guarded by telemetry_hash_mutex_).
    // The chain links across runs and processes: prev_hash is seeded from the
    // output file's tail, not from the constant genesis, on every write.
    mutable bool run_start_emitted_ = false;
    mutable bool run_end_emitted_ = false;
    mutable long long chained_events_this_run_ = 0;
    // Count declared by the most recent RunEnd. writeReports() is called from
    // ~17 sites and is not once-per-run: a clean execute() writes and seals the
    // run, then main.cpp's contract / quality-gate / baseline exits call it
    // again. Anything chained after a RunEnd must be reconciled by a fresh one.
    mutable long long run_end_declared_ = -1;
    // The record number (CheckResult::record_id) of the last result dumped to
    // telemetry, and the dedup keys seen across all dumps. Without these a
    // second writeReports() re-emits the entire set. A107: this was a POSITION
    // in check_results_, and the cap erases from the front, so a result
    // appended between two dumps that the erase moved below it was never
    // written. Record numbers only grow, so a later dump resumes by number.
    mutable uint64_t telemetry_last_record_dumped_ = 0;
    // Run history (Bundle 20). run_history_ is immutable once loaded, so
    // worker threads read it without a lock; the run's own state is guarded by
    // history_mutex_.
    std::shared_ptr<const naab::history::RunHistory> run_history_;
    std::atomic<bool> history_active_{false};
    std::atomic<bool> history_writes_{true};   // keepRunHistoryReadOnly()
    // Bundle 20 PR 4: the telemetry file's size when this run read its history
    // -- where its own lines begin. The carry records it, so the next run
    // judges this run's guidance deliveries exactly once.
    long long history_from_offset_ = -1;
    // Bundle 22 PR 3 (the owner's decision of 2026-12-10): memory without
    // telemetry. history_private_log_ is the private chained log in
    // .naab_cache/ when the telemetry chain is off ("" = the telemetry file
    // holds the history); history_anchor_path_ is the anchor of whichever file
    // holds it; history_log_shown_ is that file as the closing line names it.
    // Set once in loadRunHistory(), before any reader.
    std::string history_private_log_;
    std::string history_anchor_path_;
    std::string history_log_shown_;
    // Bundle 22 PR 3, items 1 and 2: the help this run's refusals showed, per
    // rule (items as in naab::history::ShownEntry). Guarded by history_mutex_.
    mutable std::map<std::string, std::set<std::string>> history_shown_run_;
    // The refusal as a person or agent reads it: the project's reason and
    // guidance first, only what earlier runs of this episode did not show,
    // the engine's generic help in full once, then its first line. Display
    // only: what is recorded, signed and hooked keeps the full message.
    std::string refusalDisplay(const std::string& rule_name, const std::string& message);
    // Bundle 22 PR 3, item 3: at a taint refusal, the static value flow that ends
    // at the refused line, from the analysis `naab-gov taint` runs. The engine
    // cannot name the parser or the analysis (they sit in the interpreter
    // library), so naab-lang registers the provider once, with the exact text
    // the run parsed; "" when there is none, or the report does not agree.
    std::string taintPathFor(const std::string& file, int line, const std::string& sink) const;
    bool helpShownBefore(const std::string& rule, const std::string& item) const;
    void noteHelpShown(const std::string& rule, const std::vector<std::string>& items);
public:
    // Bundle 22 PR 4: the engine-limit notices (CONTRA-013/015) shown in full
    // once per project, then as one line. They are raised while the config
    // loads, before the run history is read, so naab-lang run asks THIS engine
    // to hold them (holdEngineLimitNotices(true) before the load) and prints
    // them once the history is read (flushHeldLimitNotices()). Display only:
    // the check result, telemetry, the reports and the summary line keep
    // every one. flushGroupedAdvisories() flushes too, so an early exit loses
    // nothing; an engine that was not asked prints at once, as before.
    void holdEngineLimitNotices(bool on) { hold_limit_notices_ = on; }
    void flushHeldLimitNotices();
private:
    bool hold_limit_notices_ = false;
    std::vector<std::pair<std::string, std::string>> held_limit_notices_;  // rule, text
    std::mutex held_limit_mutex_;
    // Writes this run's history events to the private log (writeTelemetry()
    // calls it where it would write them to the telemetry file).
    void writePrivateHistory(const std::string& timestamp,
                             const std::vector<CheckResult>& results) const;
    // Bundle 22 PR 3, item 5: the guidance the engine makes when govern.json
    // has no `guidance` key (GuidanceConfig::defaulted).
    void applyDefaultGuidance(bool has_guidance_key, GovernanceRules& r) const;
    mutable std::mutex history_mutex_;
    // rule \x1f file \x1f function -> {strictest level a pass was recorded at, sha256}
    mutable std::map<std::string, std::pair<std::string, std::string>> history_passed_;
    // A carry another run wrote while this one ran, merged into this run's
    // carry (writeHistoryLocked), and the runs already merged.
    mutable naab::history::RunHistory history_other_;
    mutable std::set<std::string> history_merged_runs_;
    mutable std::vector<naab::history::Sighting> history_seen_in_module_;
    // PR 3: rule\x1ffile\x1ffunction -> the golden case a must_produce pass
    // inserted as literals (goldenCaseInserted()), for the repair it makes.
    mutable std::map<std::string, int> history_golden_case_;
    mutable std::map<std::string, std::string> history_row_hashes_;  // rule \x1f file \x1f function -> row hash
    mutable bool history_line_printed_ = false;
    mutable std::set<std::string> history_events_written_;     // sighting keys, once each
    mutable std::string history_last_carry_;                  // what the last carry held
    mutable std::vector<naab::history::Repair> history_repairs_this_run_;
    std::atomic<size_t> history_store_bytes_{0};
    // Writes this run's HISTORY_SUBJECT sightings and, when it changed, the
    // HISTORY_CARRY, sealed on the telemetry file writeTelemetry() holds.
    // Returns the lines it wrote (the stderr total counts them).
    // With no fp, `open` is called at the first line to seal (the private log
    // that does not exist yet: a run with nothing to record creates nothing).
    long long writeHistoryLocked(FILE* fp, const std::string& timestamp,
                                 const std::vector<CheckResult>& results,
                                 const std::function<FILE*()>& open = {}) const;
    // What this run does to the remembered set, from the results so far.
    void historyOutcome(const std::vector<CheckResult>& results,
                        std::vector<naab::history::Remembered>& carry,
                        std::vector<naab::history::Repair>& repaired,
                        std::vector<std::pair<std::string, naab::history::Remembered>>& sightings) const;
    std::string historyRelativePath(const std::string& file) const;
    void storeSubjectText(const std::string& sha256, const std::string& text);
    void stampSubject(CheckResult& r, const std::string& rule_name) const;
    mutable std::unordered_set<std::string> telemetry_dedup_seen_;
    // Score at the last ScoringSnapshot; -1 = none emitted yet.
    mutable int scoring_snapshot_last_score_ = -1;
    // Returns the prev_hash for the next chained event (file tail → in-memory →
    // genesis) and lazily writes the RunStart anchor on this process's first
    // chained event. Requires telemetry_hash_mutex_ held and fp open+locked.
    std::string chainPrevLocked(FILE* fp) const;
    // Hands one telemetry line to the webhook forwarder, if one is configured.
    // Every writer of a telemetry-file line calls it, so the forwarded stream
    // carries every chained event and its prev_hash links can be verified (F53).
    void forwardTelemetry(const std::string& json_line) const;
    // Writes the chained RunEnd anchor declaring this run's chained event
    // count. Re-emitted if further chained events followed the previous one —
    // the verifier reads the last RunEnd per run_id, so the newest declaration
    // reconciles the count. Locks telemetry_hash_mutex_ internally.
    void emitRunEnd(FILE* fp, const std::string& timestamp) const;
    mutable std::mutex audit_mutex_;
    std::atomic<int> audit_write_failures_{0};
    mutable std::atomic<int> telemetry_write_failures_{0};
    // Telemetry lines written live (agent events, chain anchors, attestations)
    // rather than in the exit dump -- for the exit summary's count.
    mutable std::atomic<long long> agent_events_written_{0};
    mutable long long agent_events_reported_ = 0;
    // Lines writeTelemetry() has written this run (the stderr total, A195(b)).
    mutable long long check_events_written_total_ = 0;

    // Telemetry forwarding (webhook/SIEM)
    mutable std::shared_ptr<TelemetryForwarder> telemetry_forwarder_;
    mutable std::mutex telemetry_fwd_mutex_;  // guards pointer swap during reload/destruction
    mutable std::mutex telemetry_hash_mutex_;  // guards last_telemetry_hash_ across concurrent writes
    mutable std::mutex audit_data_mutex_;  // guards taint_flows_, polyglot_executions_, cross_block_flows_, side_effects_

    // Calibration data (loaded from calibration.json)
    std::map<std::string, std::map<std::string, CalibrationEntry>> calibration_data_;
    std::atomic<bool> calibration_loaded_{false};  // published after calibration_data_ is complete
    std::mutex polyglot_calibration_mutex_;          // loadCalibration(): one loader at a time

    // Baselines data (lazy-loaded from baselines.json)
    // Uses void* to avoid nlohmann/json.hpp in header (kept in .cpp only)
    void* baselines_data_ = nullptr;
    bool baselines_loaded_ = false;
    mutable bool baselines_dirty_ = false;   // saved by writeReports() (A56)
    std::string baselines_path_;
    // Keys this run recorded: never compared in the same run, since a
    // recording is this run's own output, not a baseline (A143).
    std::unordered_set<std::string> baselines_recorded_this_run_;
    mutable std::mutex baselines_mutex_;     // guards the five above
    int drift_write_count_ = 0;
    void loadBaselinesLocked();
    void recordBaselineLocked(const std::string& key, const std::string& output,
                              const std::string& type);
    void saveBaselines() const;

    // --- Mid-run reload state (Governance Under Survivability) ---
    int64_t loaded_mtime_ns_ = 0;                 // govern.json mtime as nanoseconds (fs clock epoch)
    int64_t last_sig_fail_mtime_ = 0;             // mtime of last signature-failed reload (suppress duplicate logs)
    int64_t last_extends_fail_mtime_ = 0;         // mtime of last reload whose extends chain did not load
    // Atomic because agent worker threads read it via getReloadCount() while
    // reloadIfChanged() writes it under reload_mutex_ — a different lock, so the
    // mutex does not order the read. Mirrors governance_epoch_ above.
    std::atomic<int> reload_count_{0};            // reloads applied this run
    std::vector<std::string> pending_notices_;    // notices from last reload
    mutable std::mutex notices_mutex_;            // guards pending_notices_
    mutable std::mutex reload_mutex_;             // serializes reload attempts
    StartupOutputs startup_outputs_;              // set at init (setStartupOutputs), read by reloads

    // A37: everything else the run laid over govern.json at startup, recorded
    // so reloadIfChanged() lays it over every rule set it installs, before the
    // ratchet compares them (applyStartupOverlays). Without it an accepted
    // reload dropped each one, or -- where the ratchet compares the key --
    // every reload was refused. The role and the environment are named by the
    // run and DEFINED by govern.json, so a reload re-reads them from the new
    // file by name; project-context extractions came from files read once at
    // startup and are replayed as they were.
    bool role_overlay_ = false;                   // applyAgentRole() ran: lay agent_id_'s role over reloads
    std::shared_ptr<const std::vector<ContextExtraction>> startup_context_;  // as loaded, before applyToRules marked them
    EnforcementLevel startup_context_level_ = EnforcementLevel::ADVISORY;
    bool startup_context_hints_ = false;          // project_context.feed_optimization at startup
    bool startup_baselines_record_ = false;
    bool startup_baselines_check_ = false;
    void applyStartupOverlays(GovernanceRules& target_rules);
    static bool applyAgentRoleTo(GovernanceRules& target_rules, const std::string& agent_id);
    static bool applyEnvironmentTo(GovernanceRules& target_rules, const std::string& env_name);
    // The environment keys applyEnvironmentTo() does not handle itself: each
    // names a check an environment may raise (governance_config.cpp's
    // kEnvironmentChecks, A185), or is warned about and ignored.
    static void applyEnvironmentCheckKeys(
        GovernanceRules& target_rules, const std::string& env_name,
        const std::vector<std::pair<std::string, std::string>>& keys);
    // The stricter of file_mode and an environment's "mode" value (A95(b)).
    static GovernanceMode modeAfterEnvironment(GovernanceMode file_mode, const std::string& env_value);
    static void applyBaselineFlags(GovernanceRules& target_rules, bool record, bool check);
    void protectOutputBaselinesFile(const GovernanceRules& target_rules);

    // --- Guidance state (defined in governance_guidance.cpp) ---
    // Document cache, per-handle queues and cooldowns. Created lazily under
    // guidance_mutex_; shared_ptr so the type can stay incomplete here.
    std::shared_ptr<GuidanceState> guidance_state_;
    // guidance.holdout as the run started (Bundle 20 PR 4): a reload does not
    // change the arms. -1 until the first load records it; read under
    // guidance_mutex_.
    double guidance_holdout_ = -1.0;
    mutable std::mutex guidance_mutex_;
    // Connector cache + background refresh thread. Lock order: guidance_mutex_
    // may take the fetcher's own lock (to read the cache); the fetcher thread
    // never takes guidance_mutex_ or results_mutex_, and does no I/O while
    // holding its lock.
    std::shared_ptr<GuidanceFetcher> guidance_fetcher_;
    // Credential variables of https guidance sources seen this run. Grow-only:
    // addGovernanceProtectedPaths() adds each to env_vars.blocked_read at load
    // and every reload, so removing a source mid-run neither un-hides its
    // credential nor reads as a ratchet loosening.
    std::vector<std::string> protected_env_names_;
    // Evidence logs the engine writes this run (telemetry output, transcript,
    // audit trail), each recorded twice: as configured -- relative to the
    // process cwd, which is what the engine's fopen() resolves it against at
    // every write -- and as the absolute path at the time it was recorded, so
    // a later change of working directory cannot move the protection off the
    // evidence already written. Grow-only like protected_env_names_: a reload
    // that moves an output file keeps the old one protected. Guarded by
    // evidence_paths_mutex_ because checkPathAccess runs on async and agent
    // worker threads while a reload appends on the main thread.
    std::vector<std::string> evidence_log_paths_;
    std::vector<std::string> engine_state_paths_;  // same mutex; writes refused, reads allowed
    std::vector<std::string> engine_state_dirs_;   // same mutex; the dir and all under it (A169)
    std::vector<std::string> project_context_paths_; // same mutex; files that added a rule (A213)
    mutable std::mutex evidence_paths_mutex_;
    // OS confinement (Bundle 24 PR 3): the directories the last compile had to
    // split for writes because a protected path lies in them (decision 3), for
    // the load line. Under its own mutex: children are started on any thread.
    mutable std::mutex os_confinement_mutex_;
    std::vector<std::string> last_write_expanded_;
    // Terminal channel: the guidance section appended to a block message in
    // enforce(). Computed without telemetry (enforce()'s advisory branch holds
    // results_mutex_ while it prints; this takes only guidance_mutex_), and
    // logged by emitGuidanceTerminal() once the message is actually shown.
    struct GuidanceTerminal {
        std::string suffix;                       // "" when nothing applies
        std::vector<GuidanceDelivery> delivered;
        std::vector<std::vector<std::string>> withheld;  // {trigger, ref, reason}
        // Bundle 22 PR 3: sections left out because earlier runs of this
        // refusal episode showed them (their headings, for the one line that
        // says so).
        std::vector<std::string> skipped_headings;
    };
    // `skip_keys` (Bundle 22 PR 3): section keys earlier runs showed; those are
    // left out and the next-best sections take their place.
    GuidanceTerminal guidanceForTerminal(const std::string& rule_name,
                                         const std::string& violation_message,
                                         const std::set<std::string>* skip_keys = nullptr);
    void emitGuidanceTerminal(const GuidanceTerminal& g);
    // End-of-run block listing what reached agents (flushGroupedAdvisories,
    // which every exit path calls). Prints once; nothing when nothing was sent.
    void printGuidanceSummary();

    // --- Decision trace accumulator (storage is thread_local in .cpp) ---
    void addTrace(const std::string& step);
    void clearTrace();
    std::string lookupRationale(const std::string& rule_name) const;

    // --- Core enforcement ---
    std::string enforce(const std::string& rule_name,
                       EnforcementLevel level,
                       const std::string& violation_message);
    void recordPass(const std::string& rule_name, EnforcementLevel level);
    // V-GOV-024: evict oldest non-preflight entries down to MAX_CHECK_RESULTS.
    // Append one result under results_mutex_ (the post-run audits; A86).
    void appendCheckResult(CheckResult r) {
        std::lock_guard<std::mutex> lock(results_mutex_);
        pushCheckResultLocked(std::move(r));
    }
    // Caller MUST hold results_mutex_. The one place a result enters
    // check_results_ (A107): it gives the result its record number, which
    // telemetry resumes by and enforce() finds its own record by (A65).
    // tests/governance_v4/test_check_result_cap.sh CR-00 fails on another.
    uint64_t pushCheckResultLocked(CheckResult r) {
        r.record_id = ++check_record_seq_;
        check_results_.push_back(std::move(r));
        return check_results_.back().record_id;
    }
    // Caller MUST hold results_mutex_. Every check_results_ writer calls this.
    void capCheckResultsLocked();
    void tallyEvictedLocked(const CheckResult& r);   // A193

    // --- Formatting ---
    std::string scanSecrets(const std::string& code, int line, bool code_starts_at_line);
    std::string scanPii(const std::string& code, int line, bool code_starts_at_line);
    std::string boundedScan(const std::string& file, int line,
                            const std::function<std::string()>& scan);
    std::string checkPolyglotBlockScan(const std::string& language,
                                       const std::string& code,
                                       const std::string& source_file,
                                       int line);
    std::string checkNaabFunctionBodyScan(const std::string& function_name,
                                          const std::string& source_code,
                                          int line,
                                          const std::string& source_file,
                                          int param_count,
                                          bool imported_module);

    static std::string formatError(EnforcementLevel level,
                                   const std::string& what,
                                   const std::string& location,
                                   const std::string& rule,
                                   const std::string& help,
                                   const std::string& bad_example,
                                   const std::string& good_example);
    static std::string levelToString(EnforcementLevel level);
    static std::string levelToTag(EnforcementLevel level);

    // --- Loading helpers ---
    void applyScopes(const std::string& source_file);
    std::string substituteEnvVars(const std::string& value) const;

    // --- Entropy analysis ---
    static double calculateEntropy(const std::string& str);
    static bool looksLikeBase64(const std::string& str);
    static bool looksLikeHex(const std::string& str);

    // --- Schema validation helpers ---
    static size_t levenshteinDistance(const std::string& s1, const std::string& s2);
    static std::string suggestKey(const std::string& key,
                                   const std::vector<std::string>& valid_keys);

    // --- Verification helpers ---
    struct VerificationResult {
        std::string language;
        std::string result;
        int64_t duration_us;
        bool success;
        std::string error;
    };

    std::string generateVerificationCode(const std::string& task_type,
        const std::string& original_code, const std::string& original_result,
        const std::string& source_lang, const std::string& target_lang);
    std::string generateEchoCode(const std::string& target_lang, const std::string& value);
    std::string extractMathExpression(const std::string& code, const std::string& lang);
    std::string escapeStringForVerification(const std::string& s);
    bool compareResults(const std::string& a, const std::string& b, double tolerance);
    bool isNumericString(const std::string& s);
    std::string classifyTaskForVerification(const std::string& code, const std::string& language);

    // --- Audit helpers ---
    std::string computeAuditHash(const std::string& data) const;
    std::string computeHash(const std::string& data, const TamperEvidenceConfig& te) const;
};

// RAII bracket for the function attribution stack. Used by BOTH engines around
// NAAb function bodies. Must be RAII and never a manual push/pop pair: a
// `return` out of a `try`, or an exception unwinding through the call, would
// otherwise leak a frame and attribute later effects to the wrong function.
// ScopedToolContext (agent_impl.cpp) is the precedent this copies.
// Stamps every check result recorded on this thread, for the scope's lifetime,
// with `file`/`line` -- then restores the previous location, including on an
// exception. Agent entry points open one with "<agent:NAME>" so that response,
// prompt and tool scans and CDD are attributed to the agent rather than to
// whatever the script checked last.
// B7 (Bundle 19 PR 5): every behavioural event recorded on this thread while
// one is alive is marked as raised inside an agent's turn
// (RuntimeEvent::in_agent_turn) -- the send, the tool calls the model makes and
// what those tools do -- so a drift signal can tell the agent's own actions
// from the orchestration script's between sends; by handle alone it cannot.
// agentSend() opens one; nests.
class AgentTurnEventScope {
public:
    AgentTurnEventScope() : prev_(GovernanceEngine::exchangeInAgentTurn(true)) {}
    ~AgentTurnEventScope() { GovernanceEngine::exchangeInAgentTurn(prev_); }
    AgentTurnEventScope(const AgentTurnEventScope&) = delete;
    AgentTurnEventScope& operator=(const AgentTurnEventScope&) = delete;
private:
    bool prev_;
};

// A297: refusals made while this is in scope stopped (or did not stop) their
// action as `phase` says. The innermost scope wins.
class ScopedRefusalPhase {
public:
    explicit ScopedRefusalPhase(RefusalPhase phase)
        : prev_(GovernanceEngine::exchangeRefusalPhase(phase)) {}
    ~ScopedRefusalPhase() { GovernanceEngine::exchangeRefusalPhase(prev_); }
    ScopedRefusalPhase(const ScopedRefusalPhase&) = delete;
    ScopedRefusalPhase& operator=(const ScopedRefusalPhase&) = delete;
private:
    std::optional<RefusalPhase> prev_;
};

class ScopedCheckContext {
public:
    explicit ScopedCheckContext(std::string file, int line = 0)
        : prev_(GovernanceEngine::exchangeThreadCheckContext(
              GovernanceEngine::ThreadCheckContext{std::move(file), line, true})) {}
    ~ScopedCheckContext() {
        GovernanceEngine::exchangeThreadCheckContext(std::move(prev_));
    }
    ScopedCheckContext(const ScopedCheckContext&) = delete;
    ScopedCheckContext& operator=(const ScopedCheckContext&) = delete;
private:
    GovernanceEngine::ThreadCheckContext prev_;
};

// A runtime call's own location, for an engine with no instruction pointer to
// ask (the tree-walker): explicit for its duration, but a runtime event like
// the VM's live location (never de-duplicated; names "At: line N").
// Bundle 20: the function-body subject every check made in this scope judges.
class ScopedCheckSubject {
public:
    explicit ScopedCheckSubject(GovernanceEngine::CheckSubject subject)
        : prev_(GovernanceEngine::exchangeThreadCheckSubject(std::move(subject))) {}
    ~ScopedCheckSubject() { GovernanceEngine::exchangeThreadCheckSubject(std::move(prev_)); }
    ScopedCheckSubject(const ScopedCheckSubject&) = delete;
    ScopedCheckSubject& operator=(const ScopedCheckSubject&) = delete;
private:
    GovernanceEngine::CheckSubject prev_;
};

class ScopedLiveCheckContext {
public:
    ScopedLiveCheckContext(std::string file, int line)
        : prev_(GovernanceEngine::exchangeThreadCheckContext(
              GovernanceEngine::ThreadCheckContext{std::move(file), line, true, true})) {}
    ~ScopedLiveCheckContext() { GovernanceEngine::exchangeThreadCheckContext(std::move(prev_)); }
    ScopedLiveCheckContext(const ScopedLiveCheckContext&) = delete;
    ScopedLiveCheckContext& operator=(const ScopedLiveCheckContext&) = delete;
private:
    GovernanceEngine::ThreadCheckContext prev_;
};

// The VM's current instruction as the location of every check that runs while
// it executes with no explicit location in force (A171). VM::run() installs
// one; nested runs stack and restore. The source is read on this thread only.
class ScopedCheckLocationProvider {
public:
    ScopedCheckLocationProvider(const void* self, GovernanceEngine::CheckLocationSource::Fn fn)
        : prev_(GovernanceEngine::exchangeCheckLocationSource({self, fn})) {}
    ~ScopedCheckLocationProvider() { GovernanceEngine::exchangeCheckLocationSource(prev_); }
    ScopedCheckLocationProvider(const ScopedCheckLocationProvider&) = delete;
    ScopedCheckLocationProvider& operator=(const ScopedCheckLocationProvider&) = delete;
private:
    GovernanceEngine::CheckLocationSource prev_;
};

class ScopedFunctionContext {
public:
    ScopedFunctionContext(GovernanceEngine* eng, const std::string& fn)
        : eng_(eng) {
        if (eng_ && eng_->functionAttributionEnabled()) {
            eng_->pushFunctionContext(fn);
            pushed_ = true;
        }
    }
    ~ScopedFunctionContext() { if (pushed_ && eng_) eng_->popFunctionContext(); }
    ScopedFunctionContext(const ScopedFunctionContext&) = delete;
    ScopedFunctionContext& operator=(const ScopedFunctionContext&) = delete;
private:
    GovernanceEngine* eng_ = nullptr;
    bool pushed_ = false;
};

} // namespace governance
} // namespace naab
