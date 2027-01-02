// NAAb Governance Engine Implementation
// Runtime enforcement of project governance rules via govern.json
//
// Three-tier enforcement model (inspired by HashiCorp Sentinel):
//   HARD      - Block execution. No override possible.
//   SOFT      - Block execution. Override with --governance-override flag.
//   ADVISORY  - Warn only. Execution continues.

#include "naab/governance.h"
#include "naab/landlock.h"
#include "naab/utf8_text.h"
#include "naab/governance_message_format.h"
#include "naab/check_purpose.h"
#include <cctype>
#include <type_traits>
#include "naab/host_match.h"
#include "naab/language_descriptors.h"
#include "naab/path_policy.h"
#include "naab/capability_manifest.h"
#include "naab/env_policy.h"
#include <cstdarg>
#include "naab/paths.h"
#include "naab/platform.h"
#include "naab/limits.h"
#include "naab/stdlib_new_modules.h"
#include "naab/agent_review.h"
#include "naab/agent_provider.h"
#include "naab/crypto_utils.h"
#include "naab/project_files.h"
#include "naab/safe_fs.h"
#include "naab/terminal_sanitize.h"
#include "naab/signed_text.h"
#include "naab/code_spelling.h"
#include "naab/literal_entry_match.h"
#include "naab/trust_store.h"
#include "naab/secure_file.h"
#include "naab/subprocess_helpers.h"
#include "naab/ast.h"
#include "naab/interpreter.h"
#include "naab/analyzer/syntactic_analyzer.h"
#include <cstdarg>
#include <nlohmann/json.hpp>
#include <fstream>
#include <functional>
#include "naab/atomic_file.h"
#include <filesystem>
#include <iostream>
#include <sstream>
#include <regex>
#include "naab/rx.h"
#include "naab/sandbox.h"
#include <chrono>
#include <ctime>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <mutex>            // std::once_flag, std::call_once (trust snapshot)
#include <unordered_set>    // fingerprint snapshot
#ifndef _WIN32
#  include <sys/file.h>
#  include <unistd.h>
#  include <fcntl.h>
#endif
#include <sys/stat.h>
#ifdef _WIN32
#  include <direct.h>
#endif
#include <fmt/core.h>
#include "naab/safe_print.h"
#include "naab/python_api.h"      // can this machine run Python in process?

namespace naab {

namespace governance {
    // Feature 1: Process-level flag for exit code determination
    // V-CONC-F6: std::atomic for thread-safe access from concurrent polyglot executors
    std::atomic<bool> g_governance_hard_block{false};

    // Thread-local governance engine for stdlib module access
    static thread_local GovernanceEngine* t_current_engine = nullptr;

    // `naab-lang mcp` worker plumbing (docs/plan-mcp-service.md). Written once
    // by the CLI before any config loads, read afterwards; the atomics publish
    // the writes to the threads that read them.
    static std::atomic<bool> g_lease_active{false};
    static std::vector<std::string> g_lease_grant;
    static std::atomic<int> g_event_stream_fd{-1};
    static std::mutex g_event_stream_mutex;

    // The signed capability manifest (Bundle 11 PR 2). Written once, by
    // setCapabilityManifest() before the program runs, then only read; the
    // flag publishes the pointer. Entries are resolved to canonical absolute
    // paths at set time, so every check compares like with like.
    struct ResolvedCapabilityManifest {
        CapabilityManifest m;
        std::vector<std::string> read_abs;
        std::vector<std::string> write_abs;
        std::map<std::string, std::string> modules_abs;  // canonical path -> sha256
        std::string sig_path;
    };
    static std::atomic<bool> g_manifest_active{false};
    static std::shared_ptr<const ResolvedCapabilityManifest> g_manifest;
    static std::mutex g_manifest_set_mutex;

// A manifest entry as the gates compare it: relative entries rebased on the
// manifest's directory, canonicalised, '/' separators.
static std::string resolveManifestEntry(const std::string& base_dir, const std::string& entry) {
    const std::string p = platform::pathFrom(base_dir, entry);
    std::string out;
    try {
        out = platform::realName(p);
    } catch (...) {
        out = std::filesystem::path(p).lexically_normal().string();
    }
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}


    // Thread-local decision trace — avoids data races from concurrent check threads
    static thread_local std::vector<std::string> t_current_decision_trace;

    // C1: Thread-local rules snapshot for data-race-free access
    static thread_local std::shared_ptr<const GovernanceRules> t_rules_snapshot;

// --- Event-stamping agent context (thread-local) ---
//
// agent.batch() and fan_out() run several sends CONCURRENTLY on pool threads,
// and every one of them called setAgentContext() on one process-global pair.
// emitEvent() stamped ev.turn and ev.agent_handle from those globals, so an
// event was attributed to whichever agent had most recently set the context --
// not the one that raised it.
//
// checkContextDrift() already filters the turn bucket down to "this handle's
// events". That is correct code reading a corrupted field: the stamp it filters
// on was written by a racing sibling. Measured with six agents dispatched
// concurrently, each making exactly ONE call per round:
//
//     handle=1 events=4 fp='AR:65bdf062AR:fd45e466ASAS'   two siblings' responses
//     handle=2 events=0 fp=''                             none of its own
//     handle=3 events=1 fp='AS'                           its send, no response
//
// Degenerate buckets like 'AS' and '' repeat across turns, which fires S1
// circular_actions on agents that repeated nothing -- and a different pair each
// run, because it follows thread scheduling rather than behaviour.
//
// Only the STAMP moves to thread-local storage. The atomics stay as the "last
// active agent" that printDashboard(), checkTemporalCoupling() and
// checkGovernanceHealth() read from the MAIN thread after the pool threads are
// gone; making those thread-local would read 0 there and silently drop the
// dashboard's CDD line. Those consumers want "who ran last". Event attribution
// wants "who is running HERE".
static thread_local int t_event_agent_turn = 0;
static thread_local int t_event_agent_handle = 0;
static thread_local std::string t_event_agent_config;
// A12: role of the agent whose TOOL is currently executing on this thread.
// Set by ScopedToolContext (agent_impl.cpp) around a tool callback and cleared
// on exit, so it is non-empty ONLY while a tool the agent invoked is running.
// The per-agent role gates consult it via effectiveAgentId() so a created
// agent's tools are bound by its role, while the surrounding orchestration
// script (not the agent) is not. Empty => fall back to the CLI --agent-id.
static thread_local std::string t_active_tool_role;

// B9(a): checkPreExecution CONSUMES the event it tests. When the pre-check
// matched and the enforcement did NOT block, the action then runs and its
// normal emitEvent records the SAME action a second time. Measured on a
// two-step same-type ADVISORY pattern over six file.read calls: five matches
// where the arithmetic is three (matches at reads 2,3,4,5,6 instead of 2,4,6),
// against a control of six crypto.base64_decode calls -- a type that is emitted
// but never pre-checked -- which produced exactly three.
//
// The duplicate does two things, and the second is what B9's headline finding
// actually was. It leaves a phantom event in the sequence buffer, so every
// pattern's max_gap budget is spent on an action that happened once; and
// because the pre-check's recordEvent advances AND RESETS the pattern, the
// duplicate arrives at step 0 and the completed path never fires for that
// match. That is why an 8-turn ADVISORY run produced zero BSD_MATCH events
// from checkBehavioralSequence: the pre-check was not merely silent, it was
// stealing the match from the path that reports.
//
// The flag is set only when the pre-check recorded and the action was let
// through, which is exactly when an emitEvent for the same action is still
// coming. A blocked action never reaches emitEvent and must leave the flag
// false, or the next unrelated event would be swallowed -- DETECT blocks
// catchably, so a script does keep running past one. That case is already
// safe by construction rather than by a guard: enforce() throws on every
// blocking path, so the assignment is simply never reached, and the flag was
// cleared on entry. Verified by inverting the assignment to an unconditional
// true -- the DETECT-then-unrelated-event fixture was UNCHANGED, which is what
// sent this comment back for a rewrite.
static thread_local bool t_preexec_consumed = false;


    class GovernanceEngine::RulesSnapshot {
        std::shared_ptr<const GovernanceRules> prev_;
    public:
        explicit RulesSnapshot(const GovernanceEngine* engine) {
            prev_ = t_rules_snapshot;
            t_rules_snapshot = engine->rulesPtr();
        }
        ~RulesSnapshot() { t_rules_snapshot = std::move(prev_); }
        RulesSnapshot(const RulesSnapshot&) = delete;
        RulesSnapshot& operator=(const RulesSnapshot&) = delete;
    };

    const GovernanceRules& GovernanceEngine::rules() const {
        if (t_rules_snapshot) return *t_rules_snapshot;
        return *std::atomic_load(&rules_ptr_);
    }

    std::shared_ptr<const GovernanceRules> GovernanceEngine::rulesPtr() const {
        return std::atomic_load(&rules_ptr_);
    }

    // Getters (moved from header for thread-safe access)
    GovernanceMode GovernanceEngine::getMode() const { return rules().mode; }
    const GovernanceRules& GovernanceEngine::getRules() const { return rules(); }
    std::shared_ptr<const GovernanceRules> GovernanceEngine::getRulesPtr() const { return rulesPtr(); }
    GovernanceRules& GovernanceEngine::getMutableRules() {
        return *std::const_pointer_cast<GovernanceRules>(rules_ptr_);
    }
    int GovernanceEngine::getTimeoutSeconds() const { return rules().timeout_seconds; }
    int GovernanceEngine::getMemoryLimitMB() const { return rules().memory_limit_mb; }
    bool GovernanceEngine::requiresErrorHandling() const { return rules().require_error_handling; }
    bool GovernanceEngine::requiresMainBlock() const { return rules().require_main_block; }
    bool GovernanceEngine::isTamperEvidenceEnabled() const { return rules().tamper_evidence; }
    bool GovernanceEngine::getCodegenEnabled() const { return rules().codegen.enabled; }
    const CodegenConfig& GovernanceEngine::getCodegenConfig() const { return rules().codegen; }

    GovernanceEngine* GovernanceEngine::getCurrent() { return t_current_engine; }
    void GovernanceEngine::setCurrent(GovernanceEngine* engine) {
        t_current_engine = engine;
        // Publish a non-null engine process-wide for the embedded-Python audit
        // hook (see getProcessCurrent()); the nullptr teardown calls leave it,
        // so a block's child thread still finds the engine after the owning
        // thread resets its thread-local. Cleared in ~GovernanceEngine.
        if (engine) s_process_current_.store(engine, std::memory_order_release);
    }
    GovernanceEngine* GovernanceEngine::getProcessCurrent() {
        return s_process_current_.load(std::memory_order_acquire);
    }
    std::atomic<GovernanceEngine*> GovernanceEngine::s_process_current_{nullptr};
}

// Extern: thread_local interpreter pointer set in interpreter.cpp
namespace interpreter {
    extern thread_local Interpreter* g_current_interpreter;
}

// Feature 3: CWE/OWASP mapping for standard compliance reporting
static const std::unordered_map<std::string, std::pair<std::vector<std::string>, std::vector<std::string>>>
    g_cwe_owasp_map = {
    // rule_name_suffix -> {cwe_ids, owasp_ids}
    // --- Injection / Input Validation ---
    {"no_sql_injection",        {{"CWE-89"},  {"A03:2021"}}},
    {"sql_string_concat",       {{"CWE-89"},  {"A03:2021"}}},
    {"no_path_traversal",       {{"CWE-22"},  {"A01:2021"}}},
    {"path_traversal",          {{"CWE-22"},  {"A01:2021"}}},
    {"shell_injection",         {{"CWE-78"},  {"A03:2021"}}},
    {"code_injection",          {{"CWE-94"},  {"A03:2021"}}},
    {"no_unsafe_deserialization",{{"CWE-502"}, {"A08:2021"}}},
    {"insecure_deserialization", {{"CWE-502"}, {"A08:2021"}}},
    {"eval_usage",              {{"CWE-95"},  {"A03:2021"}}},
    {"sink_violation",          {{"CWE-20"},  {"A03:2021"}}},
    // --- Secrets / Credentials ---
    {"no_secrets",              {{"CWE-798"}, {"A07:2021"}}},
    {"hardcoded_credentials",   {{"CWE-798"}, {"A07:2021"}}},
    {"no_hardcoded_urls",       {{"CWE-798"}, {}}},
    {"no_hardcoded_ips",        {{"CWE-798"}, {}}},
    {"vcs_secret_extraction",   {{"CWE-522"}, {"A07:2021"}}},
    // --- Access Control ---
    {"privilege_escalation",    {{"CWE-269"}, {"A04:2021"}}},
    {"imports",                 {{"CWE-829"}, {"A08:2021"}}},
    // --- Information Exposure ---
    {"data_exfiltration",       {{"CWE-200"}, {"A01:2021"}}},
    {"information_disclosure",  {{"CWE-200"}, {"A01:2021"}}},
    {"no_pii",                  {{"CWE-359"}, {}}},
    // --- Cryptography ---
    {"crypto",                  {{"CWE-327"}, {"A02:2021"}}},
    {"weak_crypto",             {{"CWE-327"}, {"A02:2021"}}},
    {"insecure_random",         {{"CWE-330"}, {"A02:2021"}}},
    // --- Resource Exhaustion ---
    {"resource_abuse",          {{"CWE-400"}, {}}},
    {"loop_iterations",         {{"CWE-834"}, {}}},
    {"nesting_depth",           {{"CWE-1124"},{}}},
    {"string_length",           {{"CWE-400"}, {}}},
    {"output_size",             {{"CWE-400"}, {}}},
    {"max_output_size",         {{"CWE-400"}, {}}},
    {"dict_size",               {{"CWE-400"}, {}}},
    {"polyglot_blocks",         {{"CWE-400"}, {}}},
    // --- Code Quality (LLM-specific) ---
    {"no_hallucinated_apis",    {{"CWE-477"}, {}}},
    {"no_dead_code",            {{"CWE-561"}, {}}},
    {"no_debug_artifacts",      {{"CWE-489"}, {"A05:2021"}}},
    {"no_incomplete_logic",     {{"CWE-480"}, {}}},
    {"no_mock_data",            {{"CWE-489"}, {"A05:2021"}}},
    {"no_oversimplification",   {{"CWE-393"}, {}}},
    {"no_simulation_markers",   {{"CWE-489"}, {"A05:2021"}}},
    {"no_temporary_code",       {{"CWE-489"}, {"A05:2021"}}},
    {"no_apologetic_language",  {{"CWE-1078"},{}}},
    {"intent_validation",       {{"CWE-754"}, {}}},
    {"semantic_checks",         {{"CWE-670"}, {}}},
    // --- Complexity ---
    {"max_complexity",          {{"CWE-1121"},{}}},
    {"complexity_floor",        {{"CWE-1121"},{}}},
    // --- Encoding / Other ---
    {"encoding",                {{"CWE-116"}, {}}},
    {"prototype_pollution",     {{"CWE-1321"},{}}},
    {"dangerous_calls",         {{"CWE-676"}, {}}},
};

std::pair<std::vector<std::string>, std::vector<std::string>>
lookupCweOwasp(const std::string& rule_name) {
    auto it = g_cwe_owasp_map.find(rule_name);
    if (it != g_cwe_owasp_map.end()) return it->second;
    // Try suffix after last dot (e.g., "code_quality.no_sql_injection" -> "no_sql_injection")
    auto dot = rule_name.rfind('.');
    if (dot != std::string::npos) {
        auto suffix = rule_name.substr(dot + 1);
        it = g_cwe_owasp_map.find(suffix);
        if (it != g_cwe_owasp_map.end()) return it->second;
    }
    return {{}, {}};
}

namespace governance {

// ============================================================================
// Pattern Databases (used by legacy check methods below)
// ============================================================================

enum class SecretFilter {
    None,
    ConnUri,
    Bearer,
    Basic,
    QuotedAssign,
    UnquotedAssign,
    PwdAssign,
    MacroAssign,
    PhraseAssign,
    ShortAssign,
    GivenValue,
    GivenPair,
    Generated,
    MarkedAssign,
    PassAssign,
    NamedValue,
    KeptUri,
    KeptJwt,
    KeptBearer,
    KeptQuoted,
    KeptUnquoted
};

struct SecretRuleMeta {
    bool case_sensitive;
    bool strong_encoded;
    SecretFilter filter;
};

static const std::vector<SecretPattern> SECRET_PATTERNS = {
    // 0..22: Unmistakable provider keys, PEM/PGP/Age private keys, Basic auth, Azure AccountKey
    {"sk-[a-zA-Z0-9\\-_]{32,200}",                          "OpenAI API Key", "critical"},
    {"sk-ant-[a-zA-Z0-9\\-]{20,200}",                       "Anthropic API Key", "critical"},
    {"ghp_[a-zA-Z0-9]{36,200}",                             "GitHub Personal Access Token", "critical"},
    {"gho_[a-zA-Z0-9]{36,200}",                             "GitHub OAuth Token", "critical"},
    {"github_pat_[a-zA-Z0-9_]{22,200}",                     "GitHub Fine-Grained Personal Access Token", "critical"},
    {"gh[sur]_[a-zA-Z0-9]{36,200}",                         "GitHub App/User/Refresh Token", "critical"},
    {"AKIA[0-9A-Z]{16}",                                    "AWS Access Key ID", "critical"},
    {"ASIA[0-9A-Z]{16}",                                    "AWS Temporary Access Key ID", "critical"},
    // Bounded on purpose (A89 / test_secret_scan_redos.sh). Real PEM/PGP headers
    // carry only uppercase letters, digits and spaces between BEGIN and PRIVATE KEY.
    {"-----BEGIN[A-Z0-9 ]{0,40}PRIVATE KEY(?: BLOCK)?-----", "Private Key", "critical"},
    {"AGE-SECRET-KEY-1[A-Z0-9]{58}",                        "Age Secret Key", "critical"},
    {"xox[bpsa]-[0-9]{10,13}-[0-9]{10,13}-[a-zA-Z0-9]{24,200}", "Slack Token", "critical"},
    {"xapp-[0-9]-[A-Za-z0-9-]{20,200}",                     "Slack App Token", "critical"},
    {"(?:sk|pk|rk)_(?:test|live)_[a-zA-Z0-9]{24,200}",      "Stripe Key", "critical"},
    {"whsec_[A-Za-z0-9]{24,200}",                           "Stripe Webhook Secret", "critical"},
    {"SG\\.[a-zA-Z0-9_-]{22}\\.[a-zA-Z0-9_-]{43}",          "SendGrid Key", "critical"},
    {"AIza[0-9A-Za-z\\-_]{35}",                             "Google API Key", "high"},
    // What AI Studio hands out since 2026 in place of AIza keys: "AQ." and 50 more.
    {"\\bAQ\\.[A-Za-z0-9_-]{40,200}",                       "Google API Key (auth key)", "high"},
    {"ya29\\.[A-Za-z0-9._-]{30,250}",                       "Google OAuth2 Access Token", "high"},
    {"glpat-[A-Za-z0-9_-]{20,200}",                         "GitLab Personal Access Token", "critical"},
    {"hf_[A-Za-z0-9]{30,200}",                              "Hugging Face Token", "critical"},
    {"npm_[A-Za-z0-9]{36,200}",                             "npm Access Token", "critical"},
    {"pypi-[A-Za-z0-9_-]{40,250}",                          "PyPI API Token", "critical"},
    {"dop_v1_[a-f0-9]{64}",                                 "DigitalOcean Personal Access Token", "critical"},
    {"dckr_pat_[A-Za-z0-9_-]{20,200}",                      "Docker Personal Access Token", "critical"},
    {"gsk_[A-Za-z0-9]{40,200}",                             "Groq API Key", "critical"},
    {"xai-[A-Za-z0-9]{40,200}",                             "xAI API Key", "critical"},
    {"sbp_[a-f0-9]{40}",                                    "Supabase Access Token", "critical"},
    {"AccountKey=[A-Za-z0-9+/=]{32,200}",                   "Azure Storage Account Key", "critical"},
    // The bot's number and its key, in code or in https://api.telegram.org/bot...
    {"(?:^|[^0-9])[0-9]{5,16}:AA[A-Za-z0-9_-]{32,60}",      "Telegram Bot Token", "critical"},
    {"Authorization:[ \\t]+Basic[ \\t]+[A-Za-z0-9+/]{12,200}={0,2}", "HTTP Basic Auth Header", "high"},
    // JWT requires plausible header, payload and signature lengths (eliminates stub "eyJ..")
    {"eyJ[A-Za-z0-9_-]{8,500}\\.[A-Za-z0-9_-]{8,2000}\\.[A-Za-z0-9_-]{16,500}", "JWT Token", "high"},
    // Credential-bearing URIs only (requires :password@; credential-free localhost URIs pass)
    {"(?:mongodb(?:\\+srv)?|postgres(?:ql)?|mysql|rediss?|amqps?|https?)://[^/\\s:@]{0,128}:([^/\\s@]{4,200})@[^\\s'\"<>]{1,200}",
     "Connection String", "high"},
    // Bearer token (filtered in C++ to skip doc placeholders like "Bearer your-token-here")
    {"\\bBearer[ \\t]+([A-Za-z0-9\\-._~+/]{12,200}={0,2})", "Bearer Token", "high"},
    // The same in "Authorization": "Basic ...", a curl line or a variable; C++ looks for
    // a user and a password in it.
    {"\\bBasic[ \\t]+([A-Za-z0-9+/]{8,200}={0,2})", "HTTP Basic Credentials", "high"},
    // Quoted secret/password/key assignments across code, JSON, YAML, TOML (100% RE2 linear-time;
    // placeholder and multi-word English sentence exclusions are evaluated in C++ without lookahead).
    {"(?:^|[^A-Za-z0-9_])[\"']?[A-Za-z0-9_-]{0,40}(?:password|passwd|db_pass|api_pass|client_secret|secret_?key|private_?key|signing_key|encryption_key|crypto_key|secret)[\"']?[ \\t]*[:=][ \\t]*(?:\"([^\"\\r\\n]{8,200})\"|'([^'\\r\\n]{8,200})')",
     "Hardcoded Password", "high"},
    {"(?:^|[^A-Za-z0-9_])[\"']?(?:[A-Za-z0-9_-]{0,40}(?:api[_-]?key|access[_-]?key|auth[_-]?token|access[_-]?token|refresh[_-]?token|bearer[_-]?token|session[_-]?token|csrf[_-]?token)|token)[\"']?[ \\t]*[:=][ \\t]*(?:\"([^\"\\r\\n]{12,200})\"|'([^'\\r\\n]{12,200})')",
     "API Key Assignment", "high"},
    // Unquoted dotenv, INI (spaces around '='), and YAML ('key: value') assignments.
    // Bounded and lookaround-free so it stays on RE2 linear-time; placeholder, code-prefix,
    // URL query (?token=), and delimiter-boundary checks run in C++ (test_secret_dotenv.sh,
    // test_secret_coverage.sh).
    {"([A-Za-z0-9_-]{0,40}(?:password|passwd|db_pass|api_pass|client_secret|secret_?key|private_?key|access_?key|api_?key|signing_key|encryption_key|crypto_key|secret|token))([ \\t]*=[ \\t]*|:[ \\t]+)([^\\s'\"()\\[\\]{}<>,;]{8,200})",
     "Unquoted Secret Assignment", "high"},
    // pwd, db_pwd, "Pwd" in a connection string. It is also the name of the folder a
    // program is in, so C++ lets paths pass.
    {"(?:^|[^A-Za-z0-9_-])[\"']?[A-Za-z0-9_-]{0,40}pwd[\"']?[ \\t]*[:=][ \\t]*"
     "(?:\"([^\"\\r\\n]{8,200})\"|'([^'\\r\\n]{8,200})'|([^\\s'\"()\\[\\]{}<>,;]{8,200}))",
     "Hardcoded Password", "high"},
    // Credential held in a C macro: `#define DB_PASSWORD "..."` (A148).
    // Placeholder values like "not_configured" are skipped in C++.
    {"#[ \\t]*define[ \\t]+[A-Z0-9_]{0,40}"
     "(?:PASSWORD|PASSWD|SECRET|TOKEN|API_?KEY|PRIVATE_KEY|ACCESS_KEY|SECRET_KEY|CRYPTO_KEY|ENCRYPTION_KEY|SIGNING_KEY)"
     "[ \\t]+L?\"([^\"\\s]{8,200})\"", "Credential In A Macro", "high"},
    // A password of several words, in quotes; and whatever is called a passphrase.
    {"(?:^|[^A-Za-z0-9_])[\"']?([A-Za-z0-9_-]{0,40})(?:password|passwd|pass_?phrase)[\"']?[ \\t]*[:=][ \\t]*"
     "(?:\"([^\"\\r\\n]{8,200})\"|'([^'\\r\\n]{8,200})')", "Hardcoded Password", "high"},
    {"(?:^|[^A-Za-z0-9_-])[\"']?[A-Za-z0-9_-]{0,40}pass_?phrase[\"']?[ \\t]*[:=][ \\t]*([^\\s'\"()\\[\\]{}<>,;]{8,200})",
     "Hardcoded Password", "high"},
    // Four to seven characters, letters and digits among them.
    {"(?:^|[^A-Za-z0-9_?&:-])[\"']?[A-Za-z0-9_-]{0,40}(?:password|passwd|pass_?phrase)[\"']?[ \\t]*(?:=[ \\t]*|:[ \\t]+|:)"
     "(?:\"([^\"\\s]{4,7})\"|'([^'\\s]{4,7})'|([^\\s'\"()\\[\\]{}<>,;]{5,7}))", "Hardcoded Password", "high"},
    // Given to a program: --password x, mysql -px, curl -u user:x. In a list of arguments too.
    {"(?:^|[\\s\"'`(\\[,=])--[A-Za-z0-9-]{0,40}(?:password|passwd|passphrase|client-secret|secret-key|token|api-?key)"
     "(?:[\"'][ \\t]*,[ \\t]*|[ \\t]+)(?:\"([^\"\\s]{6,200})\"|'([^'\\s]{6,200})'|([^\\s'\"()\\[\\]{}<>,;`]{6,200}))",
     "Password For A Program", "high"},
    {"\\b(?:mysql|mariadb)[a-z-]{0,12}[ \\t](?:[^\\r\\n|;]{0,200}[ \\t])?-p([^\\s'\"-][^\\s'\"]{5,200})", "Password For A Program", "high"},
    {"\\bsshpass[ \\t]+-p[ \\t]*[\"']?([^\\s'\"]{6,200})", "Password For A Program", "high"},
    {"\\bcurl[ \\t](?:(?:[^\\r\\n|;]|\\\\\\r?\\n){0,300}[ \\t])?(?:-u|--user|--proxy-user)[ \\t=]{1,3}[\"']?[^\\s:'\"]{1,100}:([^\\s'\"]{4,200})",
     "Password For A Program", "high"},
    // <password>x</password>
    {"<[A-Za-z0-9_:.-]{0,40}(?:password|passwd|passphrase|pwd|client_?secret|api_?key)>[ \\t]{0,8}([^\\s<]{6,200})[ \\t]{0,8}</",
     "Hardcoded Password", "high"},
    // An address that lets whoever has it write to a channel, and a provider's key that
    // only its length tells from a word.
    {"hooks\\.slack\\.com/(?:services|workflows|triggers)/[A-Za-z0-9]{6,20}/[A-Za-z0-9]{6,20}/([A-Za-z0-9/]{16,100})",
     "Slack Webhook URL", "high"},
    {"discord(?:app)?\\.com/api/(?:v[0-9]{1,2}/)?webhooks/[0-9]{15,21}/([A-Za-z0-9_-]{60,100})", "Discord Webhook URL", "high"},
    {"(?:^|[^A-Za-z0-9_-])key-([0-9a-f]{32})(?:[^A-Za-z0-9]|$)", "Mailgun API Key", "high"},
    // The way notes and a model's answers write it: `password`: "x", **Password:** x
    {"(?:password|passwd|pass_?phrase|passcode|pwd|secret|(?:api|access|private)[_ -]?key|token)[\"']?"
     "(?:[`*_]{1,3}[ \\t]*[:=]|[:=][*_]{1,3})[ \\t]*[*_]{0,2}"
     "(?:\"([^\"\\r\\n]{6,200})\"|'([^'\\r\\n]{6,200})'|`([^\\s`'\"()\\[\\]{}<>$]{8,200})`|([^\\s`'\"()\\[\\]{}<>,;|]{8,200}))",
     "Hardcoded Password", "high"},
    // pass = "x", smtp_pass: x, smtpPass, "passcode": "x"; the filter tells bypass and compass apart.
    {"([A-Za-z0-9_-]{0,40})(pass(?:code)?)[\"']?[ \\t]*[:=][ \\t]*(?:\"([^\"\\s]{6,200})\"|'([^'\\s]{6,200})'|([^\\s'\"()\\[\\]{}<>,;]{8,200}))",
     "Hardcoded Password", "high"},
    // The word for it in other languages: German, Spanish, French, Portuguese, Italian, Dutch,
    // Polish, Russian, Japanese, Chinese and Korean.
    {"(?:passwort|kennwort|contrase(?:\\xC3\\xB1|n)a|mot[ _-]?de[ _-]?passe|senha|parola[ _-]chiave|wachtwoord|has(?:\\xC5\\x82|l)o"
     "|(?:\\xD0\\xBF|\\xD0\\x9F)\\xD0\\xB0\\xD1\\x80\\xD0\\xBE\\xD0\\xBB\\xD1\\x8C"
     "|\\xE3\\x83\\x91\\xE3\\x82\\xB9\\xE3\\x83\\xAF\\xE3\\x83\\xBC\\xE3\\x83\\x89|\\xE5\\xAF\\x86(?:\\xE7\\xA0\\x81|\\xE7\\xA2\\xBC)"
     "|\\xEB\\xB9\\x84\\xEB\\xB0\\x80\\xEB\\xB2\\x88\\xED\\x98\\xB8)[\"'`*_]{0,3}[ \\t]*(?:[:=]|\\xEF\\xBC\\x9A)[*_]{0,3}[ \\t]*"
     "(?:\"([^\"\\s]{6,200})\"|'([^'\\s]{6,200})'|`([^`\\s]{6,200})`|([^\\s'\"()\\[\\]{}<>,;]{8,200}))", "Hardcoded Password", "high"},
    // redis-cli -a x, in a list of arguments too; ENV DB_PASSWORD x in a Dockerfile.
    {"\\bredis-cli(?:[^\\r\\n|;]{0,200}?[\\s,\\[\"'])-a(?:[ \\t]+|[\"'][ \\t]*,[ \\t]*)[\"']?([^\\s'\",\\]]{6,200})",
     "Password For A Program", "high"},
    {"(?:^|[\\r\\n])[ \\t]*env[ \\t]+[a-z0-9_]{0,40}(?:password|passwd|pass|passphrase|secret|token|api_?key|access_?key|private_?key|secret_?key)"
     "[ \\t]+[\"']?([^\\s'\"=]{6,200})[\"']?[ \\t]*(?:[\\r\\n\\\\]|$)", "Hardcoded Password", "high"},
    // The name and its value apart, as Kubernetes, Helm, Terraform and forms have them:
    // `- name: DB_PASSWORD` and `value: x` on the next line, {"name": "...", "value": "x"}.
    {"(?:^|[^A-Za-z0-9_])[\"']?(?:name|key)[\"']?[ \\t]*[:=][ \\t]*[\"']?"
     "([A-Za-z0-9_./-]{0,60}(?:password|passwd|pass_?phrase|passcode|pwd|secret|token|(?:api|access|private|secret|signing|encryption)[_-]?key)"
     "|(?:[A-Za-z0-9_./-]{0,60}[_./-])?pass)[\"']?"
     "[ \\t]*,?[ \\t]*(?:#[^\\r\\n]{0,200})?(?:\\r?\\n)?[ \\t]*[\"']?value[\"']?[ \\t]*[:=][ \\t]*"
     "(?:\"([^\"\\r\\n]{6,200})\"|'([^'\\r\\n]{6,200})'|([^\\s'\"()\\[\\]{}<>,;]{6,200}))", "Hardcoded Password", "high"},
    // The rules as they stood before the ones above were written, so that no
    // text they refused passes now except the shapes the owner approved (D1,
    // SC-08): a URL without a password, a stub JWT, a documentation Bearer
    // token, a placeholder, a message about a password, ?token= in a URL. Each
    // Kept* filter in acceptSecretMatch() names its exception. The rules above
    // have their own, wider ones, for the texts only they match.
    {"(?:mongodb|postgres|mysql|redis)://[^\\s]+", "Connection String", "high"},
    {"eyJ[a-zA-Z0-9_-]*\\.[a-zA-Z0-9_-]*\\.[a-zA-Z0-9_-]*", "JWT Token", "high"},
    {"Bearer\\s+([A-Za-z0-9\\-._~+/]+=*)", "Bearer Token", "high"},
    {"([A-Za-z0-9_-]{0,40})(?:password|secret)\\s*=\\s*['\"]([^'\"]{8,})['\"]", "Hardcoded Password", "high"},
    {"([A-Za-z0-9_-]{0,40})(?:api[_-]?key|token|aws_secret_access_key)\\s*=\\s*['\"]([^'\"]{20,})['\"]", "API Key Assignment", "high"},
    {"([A-Z0-9_]{0,40}(?:PASSWORD|PASSWD|SECRET|TOKEN|API_?KEY|PRIVATE_KEY|ACCESS_KEY)[A-Z0-9_]{0,40})="
     "([^\\s'\"()\\[\\]{}<>$,;.]{8,200})", "Unquoted Secret Assignment", "high"},
};

static const std::vector<SecretRuleMeta> SECRET_RULE_META = {
    {false, true,  SecretFilter::None},           // OpenAI API Key
    {false, true,  SecretFilter::None},           // Anthropic API Key
    {false, true,  SecretFilter::None},           // GitHub PAT
    {false, true,  SecretFilter::None},           // GitHub OAuth
    {true,  true,  SecretFilter::None},           // GitHub Fine-Grained PAT
    {true,  true,  SecretFilter::None},           // GitHub App/User/Refresh
    {false, true,  SecretFilter::None},           // AWS Access Key ID
    {true,  true,  SecretFilter::None},           // AWS Temporary Access Key ID
    {false, true,  SecretFilter::None},           // Private Key (PEM / PGP)
    {true,  true,  SecretFilter::None},           // Age Secret Key
    {false, true,  SecretFilter::None},           // Slack Token
    {true,  true,  SecretFilter::None},           // Slack App Token
    {false, true,  SecretFilter::None},           // Stripe Key (sk/pk/rk)
    {true,  true,  SecretFilter::None},           // Stripe Webhook Secret
    {false, true,  SecretFilter::None},           // SendGrid Key
    {false, true,  SecretFilter::None},           // Google API Key
    {true,  true,  SecretFilter::None},           // Google API Key (auth key)
    {true,  true,  SecretFilter::None},           // Google OAuth2 Access Token
    {true,  true,  SecretFilter::None},           // GitLab PAT
    {true,  true,  SecretFilter::None},           // Hugging Face Token
    {true,  true,  SecretFilter::None},           // npm Access Token
    {true,  true,  SecretFilter::None},           // PyPI API Token
    {true,  true,  SecretFilter::None},           // DigitalOcean PAT
    {true,  true,  SecretFilter::None},           // Docker PAT
    {true,  true,  SecretFilter::None},           // Groq API Key
    {true,  true,  SecretFilter::None},           // xAI API Key
    {true,  true,  SecretFilter::None},           // Supabase Access Token
    {false, true,  SecretFilter::None},           // Azure Storage Account Key
    {true,  true,  SecretFilter::None},           // Telegram Bot Token
    {false, true,  SecretFilter::None},           // HTTP Basic Auth Header
    {true,  false, SecretFilter::None},           // JWT Token
    {false, true,  SecretFilter::ConnUri},        // Connection String
    {false, false, SecretFilter::Bearer},         // Bearer Token
    {false, false, SecretFilter::Basic},          // HTTP Basic Credentials
    {false, false, SecretFilter::QuotedAssign},   // Hardcoded Password / Secret
    {false, false, SecretFilter::QuotedAssign},   // API Key / Token Assignment
    {false, false, SecretFilter::UnquotedAssign}, // Unquoted Secret Assignment
    {false, false, SecretFilter::PwdAssign},      // pwd
    {false, false, SecretFilter::MacroAssign},    // Credential In A Macro
    {false, false, SecretFilter::PhraseAssign},   // several words; a passphrase
    {false, false, SecretFilter::GivenValue},     // a passphrase without quotes
    {false, false, SecretFilter::ShortAssign},    // four to seven characters
    {false, false, SecretFilter::GivenValue},     // --password x
    {false, false, SecretFilter::GivenValue},     // mysql -px
    {false, false, SecretFilter::GivenValue},     // sshpass -p x
    {false, false, SecretFilter::GivenPair},      // curl -u user:x
    {false, false, SecretFilter::GivenValue},     // <password>x</password>
    {false, true,  SecretFilter::Generated},      // Slack Webhook URL
    {false, true,  SecretFilter::Generated},      // Discord Webhook URL
    {true,  true,  SecretFilter::Generated},      // Mailgun API Key
    {false, false, SecretFilter::MarkedAssign},   // **password**: x
    {false, false, SecretFilter::PassAssign},     // pass = x
    {false, false, SecretFilter::GivenValue},     // Passwort: x
    {false, false, SecretFilter::GivenValue},     // redis-cli -a x
    {false, false, SecretFilter::GivenValue},     // ENV DB_PASSWORD x
    {false, false, SecretFilter::NamedValue},     // name: DB_PASSWORD, value: x
    {false, false, SecretFilter::KeptUri},
    {false, false, SecretFilter::KeptJwt},
    {false, false, SecretFilter::KeptBearer},
    {false, false, SecretFilter::KeptQuoted},     // password, secret
    {false, false, SecretFilter::KeptQuoted},     // api_key, token
    {false, false, SecretFilter::KeptUnquoted},
};
static_assert(static_cast<int>(SecretFilter::KeptUnquoted) == 20, "a new filter needs a case in acceptSecretMatch()");

static const std::vector<DangerousPattern> DANGEROUS_PATTERNS_DB = {
    // Python
    {"python", "os\\.system\\s*\\(",      "os.system() call",
     "Use subprocess.run() with shell=False, or NAAb stdlib"},
    {"python", "subprocess\\.call\\s*\\(.*shell\\s*=\\s*True",
     "subprocess.call() with shell=True",
     "Use subprocess.run() with shell=False"},
    {"python", "\\beval\\s*\\(",           "eval() call",
     "Use json.loads() for data parsing, ast.literal_eval() for literals"},
    {"python", "\\bexec\\s*\\(",           "exec() call",
     "Restructure code to avoid dynamic execution"},
    {"python", "__import__\\s*\\(",        "__import__() call",
     "Use standard import statements"},
    {"python", "pickle\\.loads?\\s*\\(",   "pickle.load() call",
     "Use json.loads() — pickle can execute arbitrary code"},
    {"python", "yaml\\.load\\s*\\([^)]*(?!Loader)", "yaml.load() without SafeLoader",
     "Use yaml.safe_load() instead"},
    // EVA-EXTRA-2: Additional Python dangerous patterns
    {"python", "\\bcompile\\s*\\(.*\\bexec\\b",  "compile()+exec (dynamic code execution)",
     "Use direct function calls instead of dynamic code generation"},
    {"python", "\\bgetattr\\s*\\(",  "getattr() call (dynamic attribute access)",
     "Use direct attribute access instead of dynamic lookup"},
    {"python", "\\bimportlib\\.",    "importlib usage (dynamic imports)",
     "Use standard import statements"},
    // EVA-EXTRA-3: Python obfuscation hardening
    {"python", "subprocess\\.(?:Popen|run|check_output|check_call)\\s*\\(.*shell\\s*=\\s*True",
     "subprocess with shell=True",
     "Use subprocess.run() with shell=False and argument lists"},
    {"python", "subprocess\\.Popen\\s*\\(",
     "subprocess.Popen() call",
     "Use NAAb stdlib process.run()"},
    {"python", "ctypes\\.(?:CDLL|cdll|windll)\\s*\\(",
     "ctypes dynamic library loading (can execute native code)",
     "Use NAAb stdlib instead"},
    // Reflection-based function lookup (evasion vectors)
    {"python", "\\bglobals\\s*\\(\\s*\\)\\s*\\[",
     "globals() dict access (reflection-based function lookup)",
     "Call functions directly instead of through globals()"},
    {"python", "\\blocals\\s*\\(\\s*\\)\\s*\\[",
     "locals() dict access (reflection-based function lookup)",
     "Call functions directly instead of through locals()"},
    {"python", "\\bvars\\s*\\(\\s*\\)\\s*\\[",
     "vars() dict access (reflection-based function lookup)",
     "Call functions directly instead of through vars()"},
    {"python", "\\b__builtins__\\s*[\\[.]",
     "__builtins__ access (direct builtin manipulation)",
     "Use standard function calls instead of __builtins__ access"},
    {"python", "\\.__dict__\\s*\\[",
     "__dict__ attribute access (reflection-based function lookup)",
     "Access attributes directly instead of through __dict__"},
    // Class hierarchy sandbox escape vectors
    {"python", "\\.__class__\\s*\\.\\s*__bases__",
     "__class__.__bases__ access (class hierarchy traversal for sandbox escape)",
     "Avoid class hierarchy introspection in governed code"},
    {"python", "\\.__class__\\s*\\.\\s*__mro__",
     "__class__.__mro__ access (method resolution order traversal)",
     "Avoid class hierarchy introspection in governed code"},
    {"python", "\\btype\\s*\\([^)]*\\)\\s*\\.\\s*__subclasses__",
     "type().__subclasses__() (sandbox escape via class hierarchy)",
     "Avoid class hierarchy introspection in governed code"},
    {"python", "\\.__reduce__",
     "__reduce__ access (pickle-like arbitrary execution)",
     "Avoid __reduce__ — it enables arbitrary code execution during deserialization"},
    // Missing os functions
    {"python", "os\\.popen\\s*\\(",
     "os.popen() call (command execution)",
     "Use subprocess.run() with shell=False"},
    {"python", "os\\.exec[lv]p?e?\\s*\\(",
     "os.exec*() call (process replacement)",
     "Use subprocess.run() with shell=False"},
    {"python", "os\\.spawn[lv]p?e?\\s*\\(",
     "os.spawn*() call (process spawning)",
     "Use subprocess.run() with shell=False"},

    // JavaScript
    {"javascript", "\\beval\\s*\\(",       "eval() call",
     "Parse data with JSON.parse() instead"},
    {"javascript", "\\bFunction\\s*\\(",   "Function() constructor",
     "Define functions statically", "function"},
    {"javascript", "require\\s*\\(\\s*['\"]child_process['\"]\\s*\\)",
     "child_process import",
     "Use NAAb stdlib for subprocess execution"},
    // EVA-EXTRA-3: JavaScript hardening
    {"javascript", "import\\s*\\(\\s*['\"]child_process['\"]",
     "dynamic import of child_process",
     "Use NAAb stdlib process.run()"},
    {"javascript", "process\\.env\\b",
     "process.env access (environment variable exposure)",
     "Use NAAb stdlib env.get()"},
    {"javascript", "vm\\.run(?:InNewContext|InThisContext)\\s*\\(",
     "vm.run*() (sandbox escape risk)",
     "Avoid Node.js vm module"},
    // Reflection-based function lookup (evasion vectors)
    // Note: string literals are stripped before pattern check, so window["eval"]
    // becomes window[]. Match bracket access without requiring quote characters.
    {"javascript", "\\bwindow\\s*\\[",
     "window[] bracket access (reflection-based function lookup)",
     "Call functions directly instead of through window[]"},
    {"javascript", "\\bglobalThis\\s*\\[",
     "globalThis[] bracket access (reflection-based function lookup)",
     "Call functions directly instead of through globalThis[]"},
    {"javascript", "\\bglobal\\s*\\[(?!\\s*\\d)",
     "global[] bracket access (reflection-based function lookup)",
     "Call functions directly instead of through global[]"},
    {"javascript", "\\bReflect\\.apply\\s*\\(",
     "Reflect.apply() (reflection-based function invocation)",
     "Call functions directly instead of through Reflect.apply()"},
    {"javascript", "\\bReflect\\.construct\\s*\\(",
     "Reflect.construct() (reflection-based constructor invocation)",
     "Use new Constructor() directly"},
    // Constructor chain sandbox escape
    {"javascript", "\\.constructor\\s*\\.\\s*constructor\\s*\\(",
     "constructor.constructor() chain (Function constructor access via prototype)",
     "Define functions statically — constructor chains can access Function()"},
    {"javascript", "\\.constructor\\s*\\[",
     "constructor[] bracket access (prototype-based function lookup)",
     "Access properties directly instead of through constructor[]"},
    // setTimeout/setInterval with string argument (acts as eval)
    {"javascript", "setTimeout\\s*\\(\\s*[^(,]*\\+",
     "setTimeout() with string concatenation (acts as eval)",
     "Use a function: setTimeout(() => { ... }, ms)"},
    {"javascript", "setInterval\\s*\\(\\s*[^(,]*\\+",
     "setInterval() with string concatenation (acts as eval)",
     "Use a function: setInterval(() => { ... }, ms)"},

    // Shell
    {"shell", "rm\\s+-rf\\s+/",           "rm -rf / (recursive root delete)",
     "Specify exact paths, never recursive from root"},
    {"shell", "\\bdd\\s+if=",             "dd command (disk destroyer)",
     "Use NAAb file module for safe file operations"},
    {"shell", "\\bmkfs\\.",               "mkfs (format filesystem)",
     "Extremely dangerous — do not format filesystems in polyglot blocks"},
    {"shell", ">\\s*/dev/(?!null\\b)",     "Writing to device files (excluding /dev/null)",
     "Avoid writing to device files (> /dev/null is safe and common)"},
    {"shell", "chmod\\s+777",             "chmod 777 (world-writable)",
     "Use specific permissions (644 for files, 755 for executables)"},
    {"shell", "curl[^|]*\\|\\s*(?:ba)?sh\\b", "curl | sh (remote code execution)",
     "Download and inspect scripts before executing"},
    {"shell", "wget[^|]*\\|\\s*(?:ba)?sh\\b", "wget | sh (remote code execution)",
     "Download and inspect scripts before executing"},
    // EVA-EXTRA-3: Shell hardening
    {"shell", "\\bsource\\s+",
     "source command (loads external script)",
     "Inline the script content directly"},
    {"shell", "\\bIFS\\s*=",
     "IFS manipulation (word splitting evasion)",
     "Avoid modifying IFS in governed code"},

    // Go
    {"go", "exec\\.Command\\s*\\(",
     "os/exec.Command() (command execution)",
     "Use NAAb stdlib process.run()"},
    {"go", "syscall\\.(?:Exec|ForkExec|RawSyscall)",
     "syscall direct call",
     "Avoid raw syscalls in polyglot blocks"},
    {"go", "\\bunsafe\\.Pointer",
     "unsafe.Pointer (memory unsafe)",
     "Avoid unsafe package in governed code"},
    {"go", "plugin\\.Open\\s*\\(",
     "plugin.Open() (dynamic code loading)",
     "Avoid dynamic plugin loading"},
    // Reflection-based evasion vectors
    {"go", "reflect\\.ValueOf\\s*\\(",
     "reflect.ValueOf() (reflection-based invocation)",
     "Call functions directly instead of through reflect"},
    {"go", "reflect\\.(?:New|MakeFunc)\\s*\\(",
     "reflect.New/MakeFunc (dynamic type/function creation)",
     "Use static types and functions"},

    // Rust
    {"rust", "Command::new\\s*\\(",
     "std::process::Command (command execution)",
     "Use NAAb stdlib process.run()"},
    {"rust", "\\bunsafe\\s*\\{",
     "unsafe block",
     "Avoid unsafe blocks in governed polyglot code"},
    {"rust", "\\blibc::",
     "libc FFI calls",
     "Avoid raw libc calls in governed code"},

    // C++
    {"cpp", "\\bsystem\\s*\\(",
     "system() call (command execution)",
     "Use NAAb stdlib process.run()"},
    {"cpp", "\\bpopen\\s*\\(",
     "popen() call",
     "Use NAAb stdlib process.run()"},
    {"cpp", "\\bexecl?p?\\s*\\(",
     "exec*() call (process replacement)",
     "Use NAAb stdlib process.run()"},
    {"cpp", "\\bdlopen\\s*\\(",
     "dlopen() (dynamic library loading)",
     "Avoid dynamic library loading"},
    {"cpp", "\\bsocket\\s*\\(",
     "socket() (raw network access)",
     "Use NAAb stdlib http module"},
    {"cpp", "\\b__asm__\\b|\\basm\\s*\\(",
     "inline assembly",
     "Avoid inline assembly in governed code"},

    // C#
    {"csharp", "Process\\.Start\\s*\\(",
     "Process.Start() (command execution)",
     "Use NAAb stdlib process.run()"},
    {"csharp", "Reflection\\.Emit",
     "Reflection.Emit (dynamic code gen)",
     "Avoid dynamic code generation"},
    {"csharp", "\\bDllImport\\b",
     "DllImport (native interop)",
     "Avoid P/Invoke in governed code"},
    {"csharp", "\\bunsafe\\s*\\{",
     "unsafe block (raw pointers)",
     "Avoid unsafe code in governed blocks"},
    // Reflection-based evasion vectors
    {"csharp", "Type\\.GetType\\s*\\(",
     "Type.GetType() (reflection-based type lookup)",
     "Use static types instead of runtime reflection"},
    {"csharp", "\\.GetMethod\\s*\\(",
     "GetMethod() (reflection-based method lookup)",
     "Call methods directly instead of through reflection"},
    {"csharp", "\\.Invoke\\s*\\(",
     "MethodInfo.Invoke() (reflection-based method invocation)",
     "Call methods directly instead of through reflection"},
    {"csharp", "Activator\\.CreateInstance\\s*\\(",
     "Activator.CreateInstance() (dynamic object creation)",
     "Use static constructors instead of dynamic creation"},
    {"csharp", "Assembly\\.Load(?:From|File)?\\s*\\(",
     "Assembly.Load() (dynamic assembly loading)",
     "Avoid loading assemblies dynamically"},

    // Ruby
    {"ruby", "\\bsystem\\s*\\(",
     "system() call (command execution)",
     "Use NAAb stdlib process.run()"},
    {"ruby", "\\beval\\s*\\(",
     "eval() call",
     "Avoid dynamic code execution"},
    {"ruby", "\\binstance_eval\\b",
     "instance_eval (arbitrary code in context)",
     "Use direct method calls"},
    {"ruby", "\\bsend\\s*\\(",
     "send() (dynamic dispatch)",
     "Use direct method calls"},
    // Reflection-based evasion vectors
    {"ruby", "\\bpublic_send\\s*\\(",
     "public_send() (dynamic dispatch)",
     "Use direct method calls"},
    {"ruby", "\\bmethod\\s*\\(\\s*:",
     "method(:sym) (method object extraction)",
     "Call methods directly instead of extracting method objects"},
    {"ruby", "\\.call\\s*\\(",
     "Method#call (invoke extracted method object)",
     "Call methods directly"},
    {"ruby", "\\bclass_eval\\b",
     "class_eval (arbitrary code in class context)",
     "Define methods statically"},
    {"ruby", "\\bmodule_eval\\b",
     "module_eval (arbitrary code in module context)",
     "Define methods statically"},
    {"ruby", "\\bconst_get\\s*\\(",
     "const_get (dynamic constant/class lookup)",
     "Reference classes directly by name"},
    // Shell execution syntax
    {"ruby", "`[^`]+`",
     "Backtick execution (shell command)",
     "Use NAAb stdlib process.run() instead of backtick shell execution"},
    {"ruby", "%x[({]",
     "%x() execution (shell command)",
     "Use NAAb stdlib process.run() instead of %x shell execution"},

    // PHP
    {"php", "\\bsystem\\s*\\(",
     "system() call",
     "Use NAAb stdlib process.run()"},
    {"php", "\\bexec\\s*\\(",
     "exec() call",
     "Use NAAb stdlib process.run()"},
    {"php", "\\bshell_exec\\s*\\(",
     "shell_exec() call",
     "Use NAAb stdlib process.run()"},
    {"php", "\\bpassthru\\s*\\(",
     "passthru() call",
     "Use NAAb stdlib process.run()"},
    {"php", "\\beval\\s*\\(",
     "eval() (arbitrary code execution)",
     "Avoid dynamic code execution"},
    {"php", "preg_replace\\s*\\(.*['\"/].*e",
     "preg_replace with /e modifier",
     "Use preg_replace_callback()"},
    // Reflection-based evasion vectors
    {"php", "\\bcall_user_func\\s*\\(",
     "call_user_func() (dynamic function invocation)",
     "Call functions directly instead of through call_user_func()"},
    {"php", "\\bcall_user_func_array\\s*\\(",
     "call_user_func_array() (dynamic function invocation with array args)",
     "Call functions directly"},
    {"php", "\\bcreate_function\\s*\\(",
     "create_function() (dynamic function creation, deprecated)",
     "Use closures (anonymous functions) instead"},
    {"php", "\\bassert\\s*\\(",
     "assert() (can execute strings as code)",
     "Use explicit conditionals instead of assert()"},
    {"php", "\\bReflectionMethod\\b",
     "ReflectionMethod (reflection-based method invocation)",
     "Call methods directly"},
    {"php", "\\bReflectionFunction\\b",
     "ReflectionFunction (reflection-based function invocation)",
     "Call functions directly"},
    {"php", "\\$\\{\\s*\\$",
     "Variable variables ($$var — dynamic variable access)",
     "Use arrays or explicit variable names"},
    {"php", "\\$\\w+\\s*=\\s*['\"]\\w*['\"]\\s*\\.\\s*['\"]\\w*['\"]",
     "String concatenation to build function name (evasion technique)",
     "Use direct function calls instead of concatenating function names"},

    // Nim
    {"nim", "\\bexecProcess\\s*\\(",
     "execProcess() (command execution)",
     "Use NAAb stdlib process.run()"},
    {"nim", "\\bstartProcess\\s*\\(",
     "startProcess() (command execution)",
     "Use NAAb stdlib process.run()"},
    {"nim", "\\{\\s*\\.importc\\b",
     "importc pragma (FFI)",
     "Avoid FFI in governed code"},
    {"nim", "\\{\\s*\\.emit\\b",
     "emit pragma (inline code)",
     "Avoid emit in governed code"},

    // Any language
    {"any", "\\bsudo\\s",                 "sudo (privilege escalation)",
     "Avoid privilege escalation in polyglot blocks"},
};

// Network library import patterns (for capabilities.network enforcement in polyglot blocks)
static const std::vector<DangerousPattern> NETWORK_IMPORT_PATTERNS = {
    // Python
    {"python", "\\bimport\\s+urllib",            "urllib import (network access)", ""},
    {"python", "\\bfrom\\s+urllib",              "urllib import (network access)", ""},
    {"python", "\\bimport\\s+requests",          "requests import (network access)", ""},
    {"python", "\\bimport\\s+http\\.client",     "http.client import (network access)", ""},
    {"python", "\\bimport\\s+aiohttp",           "aiohttp import (network access)", ""},
    {"python", "\\bimport\\s+socket",            "socket import (network access)", ""},
    {"python", "\\bimport\\s+httpx",             "httpx import (network access)", ""},
    // JavaScript
    {"javascript", "require\\s*\\(\\s*['\"]https?['\"]", "http/https require (network access)", ""},
    {"javascript", "require\\s*\\(\\s*['\"]node-fetch['\"]", "node-fetch require (network access)", ""},
    {"javascript", "require\\s*\\(\\s*['\"]net['\"]", "net require (raw TCP/socket access)", ""},
    {"javascript", "require\\s*\\(\\s*['\"]dgram['\"]", "dgram require (UDP socket access)", ""},
    {"javascript", "require\\s*\\(\\s*['\"]tls['\"]", "tls require (TLS socket access)", ""},
    {"javascript", "import.*from\\s*['\"]net['\"]", "net import (raw TCP/socket access)", ""},
    {"javascript", "import.*from\\s*['\"]dgram['\"]", "dgram import (UDP socket access)", ""},
    {"javascript", "import.*from\\s*['\"]tls['\"]", "tls import (TLS socket access)", ""},
    {"javascript", "\\bfetch\\s*\\(",            "fetch() call (network access)", ""},
    {"javascript", "XMLHttpRequest",             "XMLHttpRequest (network access)", ""},
    // Ruby
    {"ruby", "require\\s+['\"]net/http['\"]",    "net/http require (network access)", ""},
    {"ruby", "require\\s+['\"]open-uri['\"]",    "open-uri require (network access)", ""},
    // Go
    {"go", "\"net/http\"",                        "net/http import (network access)", ""},
    // C++
    {"cpp", "#include\\s*<.*(?:curl|socket|netdb|arpa|netinet).*>",
     "network header include", ""},
    // Rust
    {"rust", "std::net::",                  "std::net (network access)", ""},
    {"rust", "\\breqwest::",               "reqwest (HTTP client)", ""},
    // C#
    {"csharp", "System\\.Net\\b",          "System.Net (network access)", ""},
    {"csharp", "HttpClient",               "HttpClient (HTTP access)", ""},
    // PHP
    {"php", "\\bcurl_init\\s*\\(",         "curl_init() (network access)", ""},
    {"php", "\\bfsockopen\\s*\\(",         "fsockopen() (network access)", ""},
    // Nim
    {"nim", "HttpClient",                  "HttpClient (network access)", ""},
    {"nim", "\\bnewSocket\\b",             "newSocket() (network access)", ""},
};

// Filesystem operation patterns (for capabilities.filesystem enforcement in polyglot blocks)
static const std::vector<DangerousPattern> FILESYSTEM_IMPORT_PATTERNS = {
    // Python — builtin file I/O
    {"python", "\\bopen\\s*\\(",
     "open() call (direct filesystem access)",
     "Use NAAb stdlib file.read()/file.write() instead"},
    {"python", "\\bio\\.open\\s*\\(",
     "io.open() call (direct filesystem access)",
     "Use NAAb stdlib file.read()/file.write() instead"},
    // Python — pathlib
    {"python", "\\bpathlib\\b",
     "pathlib import/usage (filesystem access)",
     "Use NAAb stdlib file module instead of pathlib"},
    {"python", "\\bPath\\s*\\(",
     "pathlib.Path() constructor (filesystem access)",
     "Use NAAb stdlib file module instead of pathlib"},
    // Python — os filesystem operations
    {"python", "\\bos\\.listdir\\s*\\(",
     "os.listdir() (filesystem enumeration)",
     "Use NAAb stdlib file.list() instead"},
    {"python", "\\bos\\.walk\\s*\\(",
     "os.walk() (recursive filesystem traversal)",
     "Use NAAb stdlib file.list() instead"},
    {"python", "\\bos\\.remove\\s*\\(",
     "os.remove() (file deletion)",
     "Use NAAb stdlib file.delete() instead"},
    {"python", "\\bos\\.unlink\\s*\\(",
     "os.unlink() (file deletion)",
     "Use NAAb stdlib file.delete() instead"},
    {"python", "\\bos\\.rename\\s*\\(",
     "os.rename() (file move/rename)",
     "Avoid direct filesystem mutations in polyglot blocks"},
    {"python", "\\bos\\.makedirs?\\s*\\(",
     "os.makedirs() (directory creation)",
     "Use NAAb stdlib file.create_dir() instead"},
    {"python", "\\bos\\.path\\b",
     "os.path (filesystem path operations)",
     "Use NAAb stdlib path helpers instead"},
    // Python — shutil
    {"python", "\\bshutil\\.",
     "shutil (high-level filesystem operations)",
     "Use NAAb stdlib file module for safe file operations"},
    // Python — glob
    {"python", "\\bglob\\.(?:i)?glob\\s*\\(",
     "glob.glob() (filesystem pattern matching)",
     "Use NAAb stdlib file.list() instead"},
    // JavaScript — Node.js fs
    {"javascript",
     "\\bfs\\.(?:read|write|open|unlink|rmdir|mkdir|readdir|exists|stat|copyFile|rename)\\b",
     "Node.js fs module call (direct filesystem access)",
     "Use NAAb stdlib file module instead of fs"},
    {"javascript", "require\\s*\\(\\s*['\"]fs(?:/promises)?['\"]",
     "require('fs') (filesystem module import)",
     "Use NAAb stdlib file module instead of Node.js fs"},
    {"javascript", "import.*from\\s*['\"]fs(?:/promises)?['\"]",
     "import 'fs' (filesystem module import)",
     "Use NAAb stdlib file module instead of Node.js fs"},
    // Shell — recursive/forced deletion
    {"shell", "\\brm\\s+-[rRf]",
     "rm -r/-f (recursive/forced file deletion)",
     "Use NAAb stdlib file.delete() for single-file deletion"},
    // Go
    {"go", "os\\.(?:Open|Create|ReadFile|WriteFile|Remove|Mkdir)\\s*\\(",
     "os file operation", "Use NAAb stdlib file module"},
    // Rust
    {"rust", "std::fs::",                   "std::fs (filesystem access)", "Use NAAb stdlib file module"},
    {"rust", "File::(?:open|create)\\s*\\(", "File::open/create", "Use NAAb stdlib file module"},
    // C++
    {"cpp", "\\bfopen\\s*\\(",             "fopen() (filesystem access)", "Use NAAb stdlib file module"},
    {"cpp", "std::(?:i|o)?fstream",        "fstream (filesystem access)", "Use NAAb stdlib file module"},
    // C#
    {"csharp", "System\\.IO\\.",           "System.IO (filesystem access)", "Use NAAb stdlib file module"},
    // Ruby
    {"ruby", "File\\.(?:open|read|write|delete)", "File operation", "Use NAAb stdlib file module"},
    // PHP
    {"php", "\\bf(?:open|read|write|close)\\s*\\(",
     "file I/O function", "Use NAAb stdlib file module"},
    {"php", "file_(?:get|put)_contents\\s*\\(",
     "file_get/put_contents()", "Use NAAb stdlib file module"},
    // Nim
    {"nim", "\\breadFile\\s*\\(",          "readFile() (filesystem)", "Use NAAb stdlib file module"},
    {"nim", "\\bwriteFile\\s*\\(",         "writeFile() (filesystem)", "Use NAAb stdlib file module"},
};

static const std::vector<std::string> PLACEHOLDER_PATTERNS_DB = {
    "TODO", "FIXME", "STUB", "PLACEHOLDER", "XXX", "TBD",
    "HACK", "IMPLEMENT_ME", "RUNTIME_COMPUTED",
    "NOT_IMPLEMENTED", "UNFINISHED", "INCOMPLETE", "TEMPORARY",
    "PROTOTYPE", "DRAFT", "WIP", "WORK_IN_PROGRESS",
    "NEEDS_IMPLEMENTATION", "IMPLEMENT_LATER", "NEEDS_WORK",
    "NOT_YET_IMPLEMENTED", "UNIMPLEMENTED", "SKELETON",
    "BOILERPLATE", "SAMPLE_DATA", "DUMMY_DATA", "FAKE_DATA",
    "MOCK_RESULT", "SIMULATED", "HARDCODED_RESPONSE"
};

struct HardcodedResultPattern {
    std::string pattern;
    std::string description;
};

static const std::vector<HardcodedResultPattern> HARDCODED_RESULT_PATTERNS_DB = {
    // Return-with-comment patterns (both # and // comment styles)
    {"return\\s+True\\s*(?:#|//)",    "Hardcoded return True with comment"},
    {"return\\s+False\\s*(?:#|//)",   "Hardcoded return False with comment"},
    {"return\\s+0\\s*(?:#|//)",       "Hardcoded return 0 with comment"},
    {"return\\s+None\\s*(?:#|//)",    "Hardcoded return None with comment"},
    // EVA-EXTRA-4: Comment markers — both # and // styles
    {"(?:#|//)\\s*for now",           "Temporary implementation marker"},
    {"(?:#|//)\\s*simplified",        "Simplified implementation marker"},
    {"(?:#|//)\\s*placeholder",       "Placeholder implementation marker"},
    {"(?:#|//)\\s*stub",              "Stub implementation marker"},
    {"(?:#|//)\\s*not implemented",   "Not implemented marker"},
    {"(?:#|//)\\s*basic implementation", "Basic implementation marker"},
    {"(?:#|//)\\s*minimal",           "Minimal implementation marker"},
    // Hardcoded computation constants — variables that should be computed from input
    {"(?:max_possible|max_score|max_total|min_score|total_possible|total_weight)\\s*=\\s*\\d{2,}",
     "Hardcoded computation constant (should be derived from input)"},
    {"(?:denominator|divisor|normalizer|scale_factor)\\s*=\\s*\\d{2,}",
     "Hardcoded normalization constant (should be computed)"},
};

// U-014 (decision 14): two sub-checks of no_hardcoded_results. Both read the
// text WITH its string literals (the pattern table above reads it without),
// because a status and its value are strings.
//
// check_dict_status_fields: a returned dict/object literal whose status-like
// key holds a success-like string and whose every value is a literal -- the
// same answer whatever the input (`return {"status": "success"}`). A dict
// with any computed value (`{"status": "ok", "count": n}`) is not flagged.
static bool returnsConstantSuccessDict(const std::string& text, std::string& found) {
    static const naab::rx::regex ret_dict(R"(return\s*\(?\s*(\{[^{}]*\}))");
    static const naab::rx::regex status_ok(
        R"(["']?\b(?:status|state|result|outcome)\b["']?\s*(?::|=>)\s*["'](?:success|successful|ok|okay|passed|pass|done|complete|completed|valid)["'])",
        naab::rx::regex::icase);
    static const naab::rx::regex str_lit(R"("(?:[^"\\\n]|\\.)*"|'(?:[^'\\\n]|\\.)*')");
    static const naab::rx::regex key_tok(R"([A-Za-z_][A-Za-z0-9_]*\s*(?::|=>))");
    static const naab::rx::regex lit_word(R"(\b(?:true|false|none|null|nil)\b)", naab::rx::regex::icase);
    static const naab::rx::regex num(R"(-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)");
    for (naab::rx::sregex_iterator it(text.begin(), text.end(), ret_dict), end; it != end; ++it) {
        const std::string dict = (*it)[1].str();
        if (!naab::rx::regex_search(dict, status_ok)) continue;
        std::string rest = naab::rx::regex_replace(dict, str_lit, " ");
        rest = naab::rx::regex_replace(rest, key_tok, " ");
        rest = naab::rx::regex_replace(rest, lit_word, " ");
        rest = naab::rx::regex_replace(rest, num, " ");
        bool only_literals = true;
        for (char c : rest) {
            if (c == '{' || c == '}' || c == ':' || c == ',' || c == '=' || c == '>' ||
                std::isspace(static_cast<unsigned char>(c))) continue;
            only_literals = false;
            break;
        }
        if (!only_literals) continue;
        found = (*it)[0].str();
        return true;
    }
    return false;
}

// check_perfect_scores: a score-like name (score, accuracy, confidence,
// precision, recall, rating, with any prefix) set or mapped to a literal
// perfect value (100, 100.0, 1.0) that ENDS the expression -- `1.0 - err` is
// computed, not constant -- and, for an assignment, a name the code writes
// nowhere else (`score = 100.0` then `score -= 20` is a starting value). A
// comparison (==, <=, >=, !=) is not a setting and does not match. Measured
// on the repository's 1,698 polyglot blocks before shipping (U-014): the
// first version without the two exclusions flagged 7, 5 of them computed.
static bool nameWrittenElsewhere(const std::string& text, const std::string& name,
                                 std::size_t skip_at) {
    for (std::size_t p = text.find(name); p != std::string::npos; p = text.find(name, p + 1)) {
        if (p == skip_at) continue;
        if (p > 0 && (std::isalnum(static_cast<unsigned char>(text[p - 1])) || text[p - 1] == '_')) continue;
        std::size_t q = p + name.size();
        if (q < text.size() && (std::isalnum(static_cast<unsigned char>(text[q])) || text[q] == '_')) continue;
        while (q < text.size() && (text[q] == ' ' || text[q] == '\t')) ++q;
        if (q < text.size() && std::strchr("+-*/%", text[q]) && q + 1 < text.size() && text[q + 1] == '=') return true;
        if (q < text.size() && text[q] == '=' && (q + 1 >= text.size() || text[q + 1] != '=')) return true;
    }
    return false;
}

static bool setsPerfectScore(const std::string& text, std::string& found) {
    static const naab::rx::regex perfect(
        R"(["']?\b([A-Za-z_]*(?:score|accuracy|confidence|precision|recall|rating))["']?[ \t]*(:|=>|=)[ \t]*(?:100(?:\.0+)?|1\.0+)[ \t]*(?:[,;})\]]|#|//|\r?\n|$))",
        naab::rx::regex::icase);
    for (naab::rx::sregex_iterator it(text.begin(), text.end(), perfect), end; it != end; ++it) {
        const std::string name = (*it)[1].str();
        if ((*it)[2].str() == "=") {
            const std::size_t at = static_cast<std::size_t>(it->position(1));
            if (nameWrittenElsewhere(text, name, at)) continue;
        }
        found = (*it)[0].str();
        return true;
    }
    return false;
}

// --- Core Engine Implementation (extracted from governance.cpp) ---

bool GovernanceEngine::discoverAndLoad(const std::string& start_dir) {
    namespace fs = std::filesystem;

    last_error_.clear();
    if (project::inApp()) return loadPackedConfig();
    fs::path dir(start_dir);
    if (start_dir.empty() || start_dir == ".") {
        std::error_code cwd_ec;
        fs::path cwd = fs::current_path(cwd_ec);
        if (cwd_ec) {
            last_error_ = "cwd_unavailable";
            fprintf(stderr, "[governance] Current working directory is unavailable: %s\n",
                    cwd_ec.message().c_str());
            return false;
        }
        dir = cwd;
    }
    while (true) {
        fs::path candidate = dir / "govern.json";
        std::error_code ex_ec;
        if (fs::exists(candidate, ex_ec) && !ex_ec) {
            return loadFoundConfig(candidate.string(), dir.string(), start_dir);
        }

        fs::path parent = dir.parent_path();
        if (parent == dir) break;  // Reached root
        dir = parent;
    }
    last_error_ = "not_found";
    return false;
}

// An app's rules come from inside it (naab/project_files.h), wherever a search
// would have started: a govern.json in the folder it runs in is not looked for.
// A path in the rules means that folder, and nothing is kept between runs.
bool GovernanceEngine::loadPackedConfig() {
    std::error_code ec;
    const std::string here = std::filesystem::current_path(ec).string();
    if (ec) {
        // Without it a relative path in the rules would name nothing.
        last_error_ = "cwd_unavailable";
        fprintf(stderr, "[governance] Current working directory is unavailable: %s\n",
                ec.message().c_str());
        return false;
    }
    govern_json_dir_ = project::appFile();
    rule_paths_dir_ = here;
    state_dir_.clear();
    if (!loadFromFile(project::packedRules())) return false;
    addGovernanceProtectedPaths(getMutableRules());
    return true;
}

bool GovernanceEngine::loadProjectConfig(const std::string& config_path,
                                         const std::string& start_dir) {
    last_error_.clear();
    return loadFoundConfig(config_path,
                           std::filesystem::path(config_path).parent_path().string(), start_dir);
}

bool GovernanceEngine::loadFoundConfig(const std::string& config_path,
                                       const std::string& config_dir,
                                       const std::string& start_dir) {
    {
            // One folder today, and three questions about it: where the rules
            // came from, what a relative path in them means, where NAAb keeps
            // its state.
            govern_json_dir_ = config_dir;
            rule_paths_dir_ = config_dir;
            state_dir_ = config_dir;
            bool loaded = loadFromFile(config_path);
            if (!loaded) return false;

            // Self-protection: structurally block writes to governance infrastructure
            // Added after parsing so govern.json cannot remove its own protection
            addGovernanceProtectedPaths(getMutableRules());

            // Project Context Awareness — load supplemental rules from project files
            if (rules().project_context.enabled) {
                ProjectContextLoader loader;
                auto extractions = loader.loadContext(start_dir, rules().project_context);

                if (!extractions.empty()) {
                    if (!rules().project_context.dry_run) {
                        // Parse enforcement level
                        EnforcementLevel ctx_level = EnforcementLevel::ADVISORY;
                        if (rules().project_context.enforcement_level == "soft")
                            ctx_level = EnforcementLevel::SOFT;
                        else if (rules().project_context.enforcement_level == "hard")
                            ctx_level = EnforcementLevel::HARD;

                        // Recorded before applyToRules marks them: every
                        // reload replays these (applyStartupOverlays). The
                        // files are read once, so a program that edits them
                        // cannot change what a reload applies (A37).
                        startup_context_ = std::make_shared<const std::vector<ContextExtraction>>(extractions);
                        startup_context_level_ = ctx_level;
                        startup_context_hints_ = rules().project_context.feed_optimization;
                        loader.applyToRules(getMutableRules(), extractions, ctx_level);

                        // A213: the files whose text became a rule are the
                        // program's to read, not to write -- a program that
                        // rewrote CLAUDE.md lost its ban for the next run
                        // (observed). Manifests and preference-only files are
                        // left writable: the language-choice check decides
                        // without their preferences too, so they can only add
                        // a refusal. Grow-only, like the other protected lists.
                        {
                            std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
                            for (const auto& ext : extractions) {
                                if (!ext.wrote_rule || ext.source_path.empty()) continue;
                                std::error_code ec;
                                auto abs = std::filesystem::absolute(ext.source_path, ec);
                                if (ec) continue;
                                const std::string p = abs.lexically_normal().string();
                                if (std::find(project_context_paths_.begin(), project_context_paths_.end(), p) ==
                                    project_context_paths_.end())
                                    project_context_paths_.push_back(p);
                            }
                        }

                        if (rules().project_context.feed_optimization) {
                            loader.applyOptimizationHints(
                                getMutableRules().polyglot_optimization, extractions);
                        }
                    } else {
                        // Dry run: mark all as dry_run status
                        for (auto& ext : extractions) {
                            if (ext.status.empty()) ext.status = "dry_run";
                        }
                        ProjectContextLoader::classifyEnforcement(rules(), extractions);
                    }

                    if (rules().project_context.show_extractions) {
                        std::string report = loader.formatReport(extractions);
                        if (!report.empty()) {
                            fprintf(stderr, "%s", report.c_str());
                        }
                    }
                }
            }

            // Guidance connectors: the first fetch of every https/command
            // source, before the program runs (a no-op outside `naab-lang run`).
            startGuidanceSources(/*initial_load=*/true);
            {
                // The holdout is fixed as the run starts (Bundle 20 PR 4).
                std::lock_guard<std::mutex> lk(guidance_mutex_);
                if (guidance_holdout_ < 0.0) guidance_holdout_ = rules().guidance.holdout;
            }

            return true;
    }
}

// ============================================================================
// Governance Self-Protection — add infrastructure paths to blocked_paths
// ============================================================================

// The file the engine reads scoring calibration from. A relative path is taken
// from the telemetry output's directory when it has one, else the cwd -- the
// rule loadScoringCalibration() always used. saveScoringCalibration() used the
// path as written, so a save beside a telemetry file in another directory was
// never read back (traced). Load, save and the program-write refusal (A60) all
// go through here, so they name the same file.
static std::string scoringCalibrationFile(const GovernanceRules& r) {
    std::string path = r.scoring_calibration.path;
    if (!path.empty() && path[0] != '/') {
        const std::string& dir = r.telemetry_output.output_file;
        auto slash = dir.find_last_of('/');
        if (slash != std::string::npos) path = dir.substr(0, slash + 1) + path;
    }
    return path;
}

// One matcher for the recorded protected-write lists (evidence, engine state).
// Resolves each entry exactly as checkPathAccessImpl resolves the target: a
// relative entry against the CURRENT cwd, which is also where the engine's
// next fopen() of it lands; a hard link to the same file matches too.
static bool recordedPathMatches(const std::vector<std::string>& paths,
                                const std::string& canon_n) {
    if (paths.empty()) return false;
    std::error_code ec;
    const bool target_exists = std::filesystem::exists(canon_n, ec);
    for (const auto& p : paths) {
        std::string ep;
        try {
            ep = platform::realName(p);
        } catch (...) {
            continue;
        }
        std::replace(ep.begin(), ep.end(), '\\', '/');
        if (ep == canon_n) return true;
        if (target_exists) {
            std::error_code ec2;
            if (std::filesystem::exists(ep, ec2) &&
                std::filesystem::equivalent(ep, canon_n, ec2) && !ec2) return true;
        }
    }
    return false;
}

void GovernanceEngine::addGovernanceProtectedPaths(GovernanceRules& target_rules,
                                                   const std::vector<std::string>* incoming_chain) {
    auto& fs_cfg = target_rules.capabilities.filesystem;
    auto addProtectedPath = [&](const std::string& path) {
        if (path.empty()) return;
        std::string canon;
        try { canon = platform::realName(path); }
        catch (...) { canon = path; }
        for (const auto& bp : fs_cfg.blocked_paths) {
            std::string bp_canon;
            try { bp_canon = platform::realName(bp); }
            catch (...) { bp_canon = bp; }
            if (bp_canon == canon) return;
        }
        fs_cfg.blocked_paths.push_back(canon);
    };

    // An app is one file that holds its rules, so protecting it protects them.
    // Without this a program could put another file in the app's place.
    if (project::inApp()) addProtectedPath(project::appFile());
    addProtectedPath(user_rules_path_);   // what the person laid over them (layUserRules)

    // Block govern.json and .sig sidecar (skip for inline configs with no file)
    if (!govern_json_dir_.empty()) {
        addProtectedPath(govern_json_dir_ + "/govern.json");
        addProtectedPath(govern_json_dir_ + "/govern.json.sig");
    }
    // Each `extends` parent holds rules of this run as govern.json does, and a
    // program that could write one loosened the next run (A343). What a link
    // leads to is found once, when its chain is installed, and kept: found
    // again at each load, a link the operator points at a stricter parent left
    // its old target "now accessible", and the tightening was refused.
    const auto parentFiles = [](const std::vector<std::string>& chain) {
        std::vector<std::string> files;
        for (size_t i = 1; i < chain.size(); ++i) {   // [0] is the file itself
            for (const char* suffix : {"", ".sig"}) {
                try { files.push_back(platform::realName(chain[i] + suffix)); }
                catch (...) { files.push_back(chain[i] + suffix); }
            }
        }
        return files;
    };
    for (const auto& f : parentFiles(installed_chain_paths_)) {
        if (std::find(parent_files_seen_.begin(), parent_files_seen_.end(), f) ==
            parent_files_seen_.end()) {
            parent_files_seen_.push_back(f);
        }
    }
    for (const auto& f : parent_files_seen_) addProtectedPath(f);
    if (incoming_chain) {
        for (const auto& f : parentFiles(*incoming_chain)) addProtectedPath(f);
    }
    // The key that signs execution attestations. An attestation is evidence
    // only if the program it attests cannot read the key that signs it; until
    // this, a program could file.read() it and forge any attestation. A
    // relative path resolves against the project, as every policy path does.
    if (!target_rules.audit.provenance.signing_key.empty()) {
        addProtectedPath(resolvePolicyPath(target_rules.audit.provenance.signing_key));
    }
    // The private key `naab-lang api` serves HTTPS with (Bundle 19 PR 6). Every
    // /execute request runs a program under this same govern.json, so without
    // this a request could file.read() the server's key and return it. The
    // certificate is public and stays readable. Same limit as the signing key: a
    // subprocess language with shell enabled is outside path policy
    // (CONTRA-013).
    if (!target_rules.api.tls_key_path.empty()) {
        addProtectedPath(resolvePolicyPath(target_rules.api.tls_key_path));
    }
    // The client CA file (api.tls_client_ca, A248(a)) decides which clients the
    // server trusts at its next start, so a program may not write it either.
    // Protected whole, as the key is: reading a public CA file is no loss.
    if (!target_rules.api.tls_client_ca_path.empty()) {
        addProtectedPath(resolvePolicyPath(target_rules.api.tls_client_ca_path));
    }
    // Block trust store directory
    // paths::home() resolves USERPROFILE on Windows, where HOME is normally
    // unset -- the old guard silently skipped protecting the trusted-key store
    // there rather than protecting the wrong path.
    // Found once, at the first load, and kept for the run (A339): a reload runs
    // after the program, and a program that had set HOME moved this entry, so
    // the old store read as "now accessible" and the operator's tightening was
    // refused as a loosening.
    if (trust_store_paths_.empty()) {
        trust_store_paths_.push_back(naab::paths::home() + "/.naab/trusted-keys");
        // Protected whether or not it exists: a program running as root could
        // otherwise create the one store every later run would trust (A332).
        trust_store_paths_.push_back(naab::security::TrustStore::systemStorePath());
        // The store the keys are really read from, when NAAB_TRUST_STORE_DIR
        // names another: a program that could write there added a key of its
        // own, and the next run trusted a config that key had signed (A339).
        trust_store_paths_.push_back(naab::security::TrustStore::getStorePath());
    }
    for (const auto& p : trust_store_paths_) addProtectedPath(p);
    // The credential an https guidance source sends (its auth_env variable) is
    // withheld from the program like a blocked_read entry -- from env.get, the
    // listing calls, child processes and embedded Python's os.environ, the
    // places blocked_read already reaches -- so the program cannot use the
    // operator's credential to write the guidance it is fed. Grow-only for the
    // run: a reload that drops the source keeps the name withheld, so it never
    // reads as a ratchet loosening of blocked_read. Limits: audit mode does not
    // enforce blocked_read, and a <<sh>> block under elevated with shell on can
    // read the process environment file (A32, CONTRA-013).
    for (const auto& s : target_rules.guidance.sources) {
        if (s.type == "https" && !s.auth_env.empty() &&
            std::find(protected_env_names_.begin(), protected_env_names_.end(), s.auth_env) ==
                protected_env_names_.end()) {
            protected_env_names_.push_back(s.auth_env);
        }
    }
    // The same for the variables that hold the engine's own keys -- the
    // telemetry and audit chains' HMAC keys, the attestation signing key and
    // the webhook's credential (A33(b)): a program that reads the chain's key
    // can seal lines it forges, and one that reads the webhook's can post them.
    for (const auto& name : target_rules.key_env_names) {
        if (std::find(protected_env_names_.begin(), protected_env_names_.end(), name) ==
            protected_env_names_.end()) {
            protected_env_names_.push_back(name);
        }
    }
    auto& blocked_read = target_rules.capabilities.env_vars.blocked_read;
    for (const auto& name : protected_env_names_) {
        if (std::find(blocked_read.begin(), blocked_read.end(), name) == blocked_read.end())
            blocked_read.push_back(name);
    }

    // The governance evidence the engine writes this run: the telemetry
    // output, the agent transcript and the audit trail. A program that can
    // write these can erase or rewrite the record of its own run -- measured
    // before this: file.write/append, io.write_file, file.copy, log.set_output,
    // file.delete/move (unrestricted) and embedded Python replaced, truncated,
    // appended to and deleted all three on both engines, while govern.json was
    // refused on the same routes. Recorded under the same conditions the
    // engine's own writers test, so a file the engine does not write is not
    // protected. Not added to blocked_paths: that would also refuse READS, and
    // programs read their own telemetry mid-run (living-script, the gorilla
    // suites); isEvidenceLogPath() refuses writes only. Recorded on the rules a
    // reload proposes even if the ratchet then rejects them -- an extra file
    // refused, never one released.
    {
        std::vector<std::string> now;
        const auto& tel = target_rules.telemetry_output;
        if (tel.enabled && !tel.output_file.empty()) now.push_back(tel.output_file);
        const auto& tr = target_rules.transcript;
        if (tr.enabled && !tr.output_file.empty()) now.push_back(tr.output_file);
        if (target_rules.audit.level != "none")
            now.push_back(target_rules.audit.output_file.empty()
                              ? std::string(".governance-audit.jsonl")
                              : target_rules.audit.output_file);
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        auto remember = [&](const std::string& p) {
            if (std::find(evidence_log_paths_.begin(), evidence_log_paths_.end(), p) ==
                evidence_log_paths_.end())
                evidence_log_paths_.push_back(p);
        };
        for (const auto& p : now) {
            remember(p);
            std::error_code ec;
            const auto abs = std::filesystem::absolute(p, ec);
            if (!ec) remember(abs.lexically_normal().string());
        }
    }

    // Engine STATE the program must not write: the scoring calibration file.
    // The engine reads it at the first scored violation, and a weight there
    // replaces the configured one, so a program that wrote it before its first
    // violation zeroed its own weights and passed the cumulative risk gate
    // (A60, measured). governance.calibrate() may only RAISE a weight; lowering
    // one is the operator's decision, made in this file outside the run.
    // Reads stay allowed. Grow-only, like the evidence list.
    if (target_rules.scoring_calibration.enabled) {
        const std::string cal = scoringCalibrationFile(target_rules);
        if (!cal.empty()) {
            std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
            auto remember = [&](const std::string& p) {
                if (std::find(engine_state_paths_.begin(), engine_state_paths_.end(), p) ==
                    engine_state_paths_.end())
                    engine_state_paths_.push_back(p);
            };
            remember(cal);
            std::error_code ec;
            const auto abs = std::filesystem::absolute(cal, ec);
            if (!ec) remember(abs.lexically_normal().string());
        }
    }

    // The governance baseline (A196) is engine state by the same reasoning:
    // checkGovernanceBaseline() reads it at the end of the run to decide
    // fail_on_regression, and a missing file means "no baseline yet", so a
    // program that rewrote or deleted it hid its own regression (measured:
    // three warnings against a baseline of one exit 2; the same program
    // rewriting the file first exited 0). Opened as configured, relative to the
    // working directory, so recorded both as written and absolute. Reads stay
    // allowed; saving it stays the operator's --governance-baseline-save.
    if (target_rules.governance_baseline.enabled &&
        !target_rules.governance_baseline.path.empty()) {
        const std::string bl = target_rules.governance_baseline.path;
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        auto remember = [&](const std::string& p) {
            if (std::find(engine_state_paths_.begin(), engine_state_paths_.end(), p) ==
                engine_state_paths_.end())
                engine_state_paths_.push_back(p);
        };
        remember(bl);
        std::error_code ec;
        const auto abs = std::filesystem::absolute(bl, ec);
        if (!ec) remember(abs.lexically_normal().string());
    }

    // A290: the output baselines file (see protectOutputBaselinesFile()).
    protectOutputBaselinesFile(target_rules);

    // A169: `.naab_cache/` beside govern.json is engine state too. Agent review
    // and the governance voice write their results there and read them back on
    // the next run, and the cache's integrity check is keyed from govern.json
    // and the script -- inputs a program can know -- so a program that could
    // write the directory could plant a review that found nothing. The
    // directory itself and everything under it are refused to program writes
    // (creating, replacing, deleting); reads stay allowed. Recorded whenever
    // the config is a file, whether caching is on or not: the directory
    // outlives the run, and a later run with caching on reads it. Grow-only.
    if (!state_dir_.empty()) {
        std::error_code ec;
        auto dir = std::filesystem::absolute(
            std::filesystem::path(state_dir_) / ".naab_cache", ec);
        if (!ec) {
            const std::string d = dir.lexically_normal().string();
            std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
            if (std::find(engine_state_dirs_.begin(), engine_state_dirs_.end(), d) ==
                engine_state_dirs_.end())
                engine_state_dirs_.push_back(d);
        }
    }
}

bool GovernanceEngine::isProjectContextPath(const std::string& canon_n) const {
    std::vector<std::string> paths;
    {
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        paths = project_context_paths_;
    }
    return recordedPathMatches(paths, canon_n);
}

// `canon_n` (canonical, '/' separators) is a file app.files lists, or in a folder
// it lists, by this name or, for a file with more than one, by another. With
// `moved`, also a folder that holds one: moving it takes the file along.
bool GovernanceEngine::isAppDataPath(const std::string& canon_n, bool moved) const {
    if (project::inApp()) return false;   // project::packedData() answers there
    const auto rules_hold = rulesPtr();
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const auto& entry : rules_hold->app_files) {
        std::string listed = resolvePolicyPath(entry);
        while (listed.size() > 1 && listed.back() == '/') listed.pop_back();
        if (pathPrefixMatch(canon_n, listed) || (moved && pathPrefixMatch(listed, canon_n))) return true;
        if (!fs::is_regular_file(canon_n, ec) || fs::hard_link_count(canon_n, ec) < 2 || ec) continue;
        if (!fs::is_directory(listed, ec)) {
            if (fs::equivalent(listed, canon_n, ec) && !ec) return true;
            continue;
        }
        for (fs::recursive_directory_iterator it(listed, ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code same;
            if (it->is_regular_file(same) && fs::equivalent(it->path(), canon_n, same) && !same) return true;
        }
    }
    return false;
}

bool GovernanceEngine::isEngineStatePath(const std::string& canon_n) const {
    std::vector<std::string> paths;
    {
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        paths = engine_state_paths_;
    }
    return recordedPathMatches(paths, canon_n);
}

// A169: `canon_n` (canonical, '/' separators) is a recorded state directory
// itself or lies under one. A symbolic link into the directory is resolved by
// the caller's canonicalisation; a HARD link elsewhere to a file in it is
// caught by asking, for a file with more than one name, whether it is one of
// the directory's own entries (the cache is flat and small).
bool GovernanceEngine::isEngineStateDir(const std::string& canon_n) const {
    std::vector<std::string> dirs;
    {
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        dirs = engine_state_dirs_;
    }
    if (dirs.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    const bool many_names = fs::is_regular_file(canon_n, ec) && !ec &&
                            fs::hard_link_count(canon_n, ec) > 1 && !ec;
    for (const auto& d : dirs) {
        std::string dir;
        try {
            dir = platform::realName(d);
        } catch (...) {
            continue;
        }
        std::replace(dir.begin(), dir.end(), '\\', '/');
        while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
        if (canon_n == dir) return true;
        if (canon_n.size() > dir.size() && canon_n.compare(0, dir.size(), dir) == 0 &&
            canon_n[dir.size()] == '/')
            return true;
        if (many_names) {
            std::error_code ec2;
            for (const auto& e : fs::directory_iterator(dir, ec2)) {
                std::error_code ec3;
                if (fs::equivalent(e.path(), canon_n, ec3) && !ec3) return true;
            }
        }
    }
    return false;
}

// A192: a plugin file govern.json names, resolved as loadPlugins() resolves it
// (against govern.json's directory), from the LIVE rules; a hard link to the
// same file is the same file.
bool GovernanceEngine::isGovernancePluginPath(const std::string& canon_n) const {
    const auto rules_hold = rulesPtr();
    if (rules_hold->governance_plugins.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    const bool target_exists = fs::exists(canon_n, ec);
    // Decision 25 (A192(a), Bundle 19): a new .naab file directly in a
    // plugin's own folder could be a lookalike of a helper the plugin, or a
    // later version of it, imports by name.
    const fs::path target(canon_n);
    std::string target_ext = target.extension().string();
    for (auto& c : target_ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const auto& plugin : rules_hold->governance_plugins) {
        std::string pp;
        try {
            pp = platform::realName(resolvePluginPath(plugin));
        } catch (...) {
            continue;
        }
        std::replace(pp.begin(), pp.end(), '\\', '/');
        if (pp == canon_n) return true;
        if (target_exists) {
            std::error_code ec2;
            if (fs::exists(pp, ec2) && fs::equivalent(pp, canon_n, ec2) && !ec2) return true;
        }
        if (target_ext == ".naab" && target.parent_path() == fs::path(pp).parent_path()) return true;
    }
    // Decision 25: every file a plugin load read (its helpers), a hard link
    // included, and every place its imports looked before the file they found
    // -- or anything under such a place, for a package directory -- so a
    // program can neither change a helper nor put a lookalike ahead of it.
    std::vector<std::string> reads, lookups;
    {
        std::lock_guard<std::mutex> lock(plugin_files_mutex_);
        reads = plugin_read_files_;
        lookups = plugin_lookup_paths_;
    }
    if (recordedPathMatches(reads, canon_n)) return true;
    for (const auto& l : lookups) {
        if (pathPrefixMatch(canon_n, l)) return true;
        // The place can be there by now, and is then called as the disk calls it.
        try {
            std::string now = platform::realName(l);
            std::replace(now.begin(), now.end(), '\\', '/');
            if (pathPrefixMatch(canon_n, now)) return true;
        } catch (...) {}
    }
    return false;
}

bool GovernanceEngine::isEvidenceLogPath(const std::string& canon_n) const {
    std::vector<std::string> paths;
    {
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        paths = evidence_log_paths_;
    }
    return recordedPathMatches(paths, canon_n);
}

// ============================================================================
// Core Enforcement Logic
// ============================================================================

// The location a check result is stamped with is PER THREAD. It used to be a
// plain member, so every check inherited whatever location the last check on
// ANY thread left behind -- and agent-path checks (prompt/response/tool scans,
// CDD, output admissibility) never set one at all. A secret found in an agent
// RESPONSE was recorded as if it sat in the script's last polyglot block, and
// with telemetry.deduplicate_checks on, the run-ending violation then shared a
// (rule, file, line) key with an earlier pass and was dropped from telemetry
// entirely (repo-sentinel round 6). Agent code now scopes its own location with
// ScopedCheckContext("<agent:NAME>"); see agentSend().
//
// A171: the same leak survived for the script itself. The output-contract
// check every function return runs, and the polyglot-block check, SET the
// location and never put it back, while the runtime gates (filesystem,
// environment, network, a taint sink) set none -- so a refusal recorded the
// last return's or block's line. There is no unscoped setter any more: an
// explicit location is a ScopedCheckContext, and with none in force the VM
// running on this thread is asked for its current instruction.
static thread_local GovernanceEngine::ThreadCheckContext t_check_ctx;
static thread_local GovernanceEngine::CheckLocationSource t_location_source;
static thread_local std::string t_live_file;   // backs checkFile()'s reference

static bool readLiveLocation(std::string& file, int& line, std::string& function) {
    if (t_check_ctx.explicit_set) {
        if (!t_check_ctx.live || t_check_ctx.line <= 0) return false;
        file = t_check_ctx.file; line = t_check_ctx.line; function.clear();
        return true;
    }
    if (!t_location_source.fn) return false;
    file.clear(); line = 0; function.clear();
    return t_location_source.fn(t_location_source.self, file, line, function);
}

const std::string& GovernanceEngine::checkFile() const {
    if (t_check_ctx.explicit_set) return t_check_ctx.file;
    std::string fn; int line = 0;
    if (readLiveLocation(t_live_file, line, fn)) return t_live_file;
    return t_check_ctx.file;   // unlocated: ""
}

int GovernanceEngine::checkLine() const {
    if (t_check_ctx.explicit_set) return t_check_ctx.line;
    std::string file, fn; int line = 0;
    if (readLiveLocation(file, line, fn)) return line;
    return t_check_ctx.line;   // unlocated: 0
}

bool GovernanceEngine::checkLocationIsLive() {
    std::string file, fn; int line = 0;
    return readLiveLocation(file, line, fn);
}

bool GovernanceEngine::liveCheckLocation(std::string& file, int& line, std::string& function) {
    return readLiveLocation(file, line, function);
}

namespace {
thread_local std::optional<RefusalPhase> t_refusal_phase;
}

std::optional<RefusalPhase> GovernanceEngine::exchangeRefusalPhase(
        std::optional<RefusalPhase> next) {
    std::optional<RefusalPhase> prev = t_refusal_phase;
    t_refusal_phase = next;
    return prev;
}

RefusalPhase GovernanceEngine::currentRefusalPhase() const {
    if (t_refusal_phase) return *t_refusal_phase;
    switch (program_stage_.load()) {
        case 0:  return RefusalPhase::Before;
        case 2:  return RefusalPhase::After;
        default: return RefusalPhase::Unknown;
    }
}

GovernanceEngine::ThreadCheckContext GovernanceEngine::exchangeThreadCheckContext(
        ThreadCheckContext next) {
    ThreadCheckContext prev = std::move(t_check_ctx);
    t_check_ctx = std::move(next);
    return prev;
}

// Bundle 20: the function-body subject the checks on this thread judge.
static thread_local GovernanceEngine::CheckSubject t_check_subject;

GovernanceEngine::CheckSubject GovernanceEngine::exchangeThreadCheckSubject(CheckSubject next) {
    CheckSubject prev = std::move(t_check_subject);
    t_check_subject = std::move(next);
    return prev;
}

void GovernanceEngine::stampSubject(CheckResult& r, const std::string& rule_name) const {
    if (!t_check_subject.set) return;
    r.subject_function = t_check_subject.function;
    r.subject_file = t_check_subject.file;
    // A secret or PII rule's subject is named, never hashed: a hash of a short
    // body can be searched for, and telemetry is forwarded off the machine.
    if (naab::history::secretLikeRule(rule_name)) return;
    r.subject_sha256 = t_check_subject.sha256;
    r.subject_fp = t_check_subject.fp;
    r.subject_tokens = t_check_subject.tokens;
    for (const auto& ref : t_check_subject.history_refs) {
        if (ref[0] != rule_name) continue;
        r.history_ref_run = ref[1];
        r.history_ref_hash = ref[2];
        break;
    }
    // A pass of a remembered rule is what a repair is judged from. Noted here,
    // when it is recorded, so the check-result cap cannot evict it first. The
    // strictest level a pass was recorded at is kept.
    if (r.passed && history_active_.load() && naab::history::rememberedRule(rule_name)) {
        const std::string lv = levelToString(r.level);
        std::lock_guard<std::mutex> lk(history_mutex_);
        auto& p = history_passed_[rule_name + '\x1f' + r.subject_file + '\x1f' + r.subject_function];
        if (p.first.empty() || naab::history::levelRank(lv) > naab::history::levelRank(p.first))
            p = {lv, r.subject_sha256};
    }
}

GovernanceEngine::CheckLocationSource GovernanceEngine::exchangeCheckLocationSource(
        CheckLocationSource next) {
    CheckLocationSource prev = t_location_source;
    t_location_source = next;
    return prev;
}

std::string GovernanceEngine::dispositionOf(const CheckResult& r) {
    if (!r.disposition.empty()) return r.disposition;
    if (r.passed) return "passed";
    return r.level == EnforcementLevel::ADVISORY && !r.escalated ? "warned" : "refused";
}

// --- Decision trace accumulator ---
void GovernanceEngine::addTrace(const std::string& step) {
    t_current_decision_trace.push_back(step);
}

void GovernanceEngine::clearTrace() {
    t_current_decision_trace.clear();
}

// A236: the govern.json section a rule's checks belong to, and the rationale
// that section's `rationale` field gave. One table, keyed by the section's
// path, matched on whole path segments (`scoring` never claims
// `scoring_calibration`), the longest path winning, so a check inside a
// section reaches its section's rationale whatever the check calls itself
// below it (`capabilities.env_vars.blocked_read`). The hand-written lookup it
// replaces knew 46 exact names and two wrong prefixes (`contract.` for
// `contracts.`, `custom.` for `custom_rules.`), so a rationale written in a
// third of the sections that read one reached no report, audit entry, dashboard
// or refusal. Every section the loader reads a rationale in has a row; a new
// one needs a row too (tests/governance_v4/rationale_sections.psv checks each
// against the loader's own parse sites).
namespace {
bool ruleUnderPath(const std::string& rule, const std::string& path) {
    return rule == path ||
           (rule.size() > path.size() && rule.compare(0, path.size(), path) == 0 &&
            rule[path.size()] == '.');
}
// The part of `rule` after `path.`, up to the next dot ("" when there is none).
std::string ruleSegmentAfter(const std::string& rule, const std::string& path) {
    if (rule.size() <= path.size() + 1) return "";
    std::string rest = rule.substr(path.size() + 1);
    return rest.substr(0, rest.find('.'));
}
}  // namespace

// What a row reads from its section's struct: the rationale always, and the
// switch, level and mode where the struct has a field of that name and type
// (detected, not listed, so a row never claims a field its struct lacks).
template <class T, class = void> struct HasBoolEnabled : std::false_type {};
template <class T> struct HasBoolEnabled<T, std::void_t<decltype(std::declval<const T&>().enabled)>>
    : std::is_same<std::decay_t<decltype(std::declval<const T&>().enabled)>, bool> {};
template <class T, class = void> struct HasLevel : std::false_type {};
template <class T> struct HasLevel<T, std::void_t<decltype(std::declval<const T&>().level)>>
    : std::is_same<std::decay_t<decltype(std::declval<const T&>().level)>, EnforcementLevel> {};
template <class T, class = void> struct HasMode : std::false_type {};
template <class T> struct HasMode<T, std::void_t<decltype(std::declval<const T&>().mode)>>
    : std::is_same<std::decay_t<decltype(std::declval<const T&>().mode)>, std::string> {};

const char* sectionLevelName(EnforcementLevel l) {
    switch (l) {
        case EnforcementLevel::HARD: return "hard";
        case EnforcementLevel::SOFT: return "soft";
        case EnforcementLevel::ADVISORY: return "advisory";
        case EnforcementLevel::DETECT: return "detect";
        case EnforcementLevel::APPROVAL_REQUIRED: return "approval_required";
        case EnforcementLevel::NONE: return "none";
    }
    return "none";
}

template <class T>
GovernanceEngine::RuleSectionInfo sectionInfoOf(std::string section, const T& s) {
    GovernanceEngine::RuleSectionInfo i;
    i.section = std::move(section);
    i.rationale = s.rationale;
    if constexpr (HasBoolEnabled<T>::value) i.enabled = s.enabled ? 1 : 0;
    if constexpr (HasLevel<T>::value) i.level = sectionLevelName(s.level);
    if constexpr (HasMode<T>::value) i.mode = s.mode;
    return i;
}

GovernanceEngine::RuleSectionInfo GovernanceEngine::ruleSectionInfo(const GovernanceRules& r,
                                                                    const std::string& rule_name) {
    RuleSectionInfo none;
    // Sections that are entries of a list or a map, named by the entry.
    if (ruleUnderPath(rule_name, "contracts")) {
        const std::string fn = ruleSegmentAfter(rule_name, "contracts");
        auto it = r.contracts.functions.find(fn);
        if (it != r.contracts.functions.end()) {
            RuleSectionInfo i = sectionInfoOf("contracts.functions." + fn, it->second);
            // A function's level NONE means the section's (checkContract...:
            // contract.level, else contracts.level).
            if (it->second.level == EnforcementLevel::NONE)
                i.level = sectionLevelName(r.contracts.level);
            return i;
        }
        none.section = "contracts";
        return none;
    }
    // Pipeline shapes (Bundle 23): every shape's refusals, shapes.<S>.<what>,
    // are under the one section; its level is shapes.level -- except
    // shapes.<S>.separation, which agent.run_shape refuses at
    // pipeline_separation.level, so it reads that section.
    if (ruleUnderPath(rule_name, "shapes")) {
        // The last segment is always the refusal kind (a fixed word); a shape
        // name may hold dots of its own.
        const std::string suffix = ".separation";
        if (rule_name.size() > std::string("shapes.").size() + suffix.size() &&
            rule_name.compare(rule_name.size() - suffix.size(), suffix.size(), suffix) == 0)
            return ruleSectionInfo(r, "pipeline_separation");
        RuleSectionInfo i;
        i.section = "shapes";
        i.rationale = r.shapes.rationale;
        i.enabled = r.shapes.present ? 1 : 0;
        i.level = sectionLevelName(r.shapes_level);
        return i;
    }
    if (ruleUnderPath(rule_name, "custom_rules")) {
        const std::string id = ruleSegmentAfter(rule_name, "custom_rules");
        for (const auto& cr : r.custom_rules)
            if (cr.id == id) return sectionInfoOf("custom_rules[" + id + "]", cr);
        none.section = "custom_rules";
        return none;
    }
    if (ruleUnderPath(rule_name, "behavioral_sequences")) {
        // A pattern's own rationale, when it gave one; else the section's.
        const std::string name = rule_name.size() > 21 ? rule_name.substr(21) : std::string();
        for (const auto& p : r.behavioral_sequences.patterns)
            if (!name.empty() && p.name == name && !p.rationale.empty())
                return sectionInfoOf("behavioral_sequences.patterns[" + name + "]", p);
    }
    if (ruleUnderPath(rule_name, "governance_plugins")) {
        const std::string id = ruleSegmentAfter(rule_name, "governance_plugins");
        for (const auto& gp : r.governance_plugins)
            for (const auto& pr : gp.rules)
                if (pr.id == id) return sectionInfoOf("governance_plugins[].rules[" + id + "]", pr);
        none.section = "governance_plugins";
        return none;
    }

    using Get = RuleSectionInfo (*)(const GovernanceRules&);
    struct Row { const char* rule_path; Get get; };
#define NAAB_RAT(rule_path, section, member) \
    Row{rule_path, [](const GovernanceRules& g) { return sectionInfoOf(section, g.member); }}
    static const Row kRows[] = {
        NAAB_RAT("capabilities.network", "capabilities.network", capabilities.network),
        NAAB_RAT("capabilities.filesystem", "capabilities.filesystem", capabilities.filesystem),
        NAAB_RAT("capabilities.shell", "capabilities.shell", capabilities.shell),
        NAAB_RAT("capabilities.env_vars", "capabilities.env_vars", capabilities.env_vars),
        NAAB_RAT("capabilities.process", "capabilities.process", capabilities.process),
        NAAB_RAT("requirements.main_block", "requirements.main_block", requirements.main_block),
        NAAB_RAT("requirements.error_handling", "requirements.error_handling", requirements.error_handling),
        NAAB_RAT("restrictions.dangerous_calls", "restrictions.dangerous_calls", restrictions.dangerous_calls),
        NAAB_RAT("restrictions.shell_injection", "restrictions.shell_injection", restrictions.shell_injection),
        NAAB_RAT("restrictions.privilege_escalation", "restrictions.privilege_escalation", restrictions.privilege_escalation),
        NAAB_RAT("restrictions.code_injection", "restrictions.code_injection", restrictions.code_injection),
        NAAB_RAT("restrictions.crypto", "restrictions.crypto", restrictions.crypto),
        NAAB_RAT("restrictions.vcs_secret_extraction", "restrictions.vcs_secret_extraction", restrictions.vcs_secret_extraction),
        NAAB_RAT("restrictions.obfuscation", "restrictions.obfuscation", restrictions.obfuscation),
        NAAB_RAT("restrictions.imports", "restrictions.imports", restrictions.imports),
        NAAB_RAT("restrictions.data_exfiltration", "restrictions.data_exfiltration", restrictions.data_exfiltration),
        NAAB_RAT("restrictions.resource_abuse", "restrictions.resource_abuse", restrictions.resource_abuse),
        NAAB_RAT("restrictions.information_disclosure", "restrictions.information_disclosure", restrictions.information_disclosure),
        NAAB_RAT("code_quality.no_secrets", "code_quality.no_secrets", code_quality.no_secrets),
        NAAB_RAT("code_quality.no_placeholders", "code_quality.no_placeholders", code_quality.no_placeholders),
        NAAB_RAT("code_quality.no_temporary_code", "code_quality.no_temporary_code", code_quality.no_temporary_code),
        NAAB_RAT("code_quality.no_simulation_markers", "code_quality.no_simulation_markers", code_quality.no_simulation_markers),
        NAAB_RAT("code_quality.no_dead_code", "code_quality.no_dead_code", code_quality.no_dead_code),
        NAAB_RAT("code_quality.no_debug_artifacts", "code_quality.no_debug_artifacts", code_quality.no_debug_artifacts),
        NAAB_RAT("code_quality.no_unsafe_deserialization", "code_quality.no_unsafe_deserialization", code_quality.no_unsafe_deserialization),
        NAAB_RAT("code_quality.no_sql_injection", "code_quality.no_sql_injection", code_quality.no_sql_injection),
        NAAB_RAT("code_quality.no_path_traversal", "code_quality.no_path_traversal", code_quality.no_path_traversal),
        NAAB_RAT("code_quality.no_hardcoded_urls", "code_quality.no_hardcoded_urls", code_quality.no_hardcoded_urls),
        NAAB_RAT("code_quality.no_hardcoded_ips", "code_quality.no_hardcoded_ips", code_quality.no_hardcoded_ips),
        NAAB_RAT("code_quality.semantic_checks", "code_quality.semantic_checks", code_quality.semantic_checks),
        NAAB_RAT("code_quality.intent_validation", "code_quality.intent_validation", code_quality.intent_validation),
        NAAB_RAT("code_quality.no_pii", "code_quality.no_pii", code_quality.no_pii),
        NAAB_RAT("code_quality.no_mock_data", "code_quality.no_mock_data", code_quality.no_mock_data),
        NAAB_RAT("code_quality.no_apologetic_language", "code_quality.no_apologetic_language", code_quality.no_apologetic_language),
        NAAB_RAT("code_quality.max_complexity", "code_quality.max_complexity", code_quality.max_complexity),
        NAAB_RAT("code_quality.encoding", "code_quality.encoding", code_quality.encoding),
        NAAB_RAT("code_quality.no_hardcoded_results", "code_quality.no_hardcoded_results", code_quality.no_hardcoded_results),
        NAAB_RAT("code_quality.no_oversimplification", "code_quality.no_oversimplification", code_quality.no_oversimplification),
        NAAB_RAT("code_quality.no_incomplete_logic", "code_quality.no_incomplete_logic", code_quality.no_incomplete_logic),
        NAAB_RAT("code_quality.no_hallucinated_apis", "code_quality.no_hallucinated_apis", code_quality.no_hallucinated_apis),
        NAAB_RAT("code_quality.complexity_floor", "code_quality.complexity_floor", code_quality.complexity_floor),
        NAAB_RAT("code_quality.duplicate_calls", "code_quality.duplicate_calls", code_quality.duplicate_calls),
        NAAB_RAT("code_quality.drift_detection", "code_quality.drift_detection", code_quality.drift_detection),
        // drift detection's checks are named without the code_quality prefix
        NAAB_RAT("drift_detection", "code_quality.drift_detection", code_quality.drift_detection),
        NAAB_RAT("guidance", "guidance", guidance),
        NAAB_RAT("manifest", "manifest", manifest),
        NAAB_RAT("taint_tracking", "taint_tracking", taint_tracking),
        // the after-run audit's cross-block flow is taint_tracking.gate_cross_block
        NAAB_RAT("pass2.cross_block_taint", "taint_tracking", taint_tracking),
        NAAB_RAT("scoring", "scoring", scoring),
        NAAB_RAT("scoring_calibration", "scoring_calibration", scoring_calibration),
        NAAB_RAT("behavioral_sequences", "behavioral_sequences", behavioral_sequences),
        NAAB_RAT("context_drift", "context_drift", context_drift),
        NAAB_RAT("context_drift.reality_checkpoint", "context_drift.reality_checkpoint", context_drift.reality_checkpoint),
        NAAB_RAT("exposure_tracking", "exposure_tracking", exposure_tracking),
        // "admission" is the vocabulary alias for the pre-send gate, which
        // checkAdmission() enforces under the exposure_tracking section
        NAAB_RAT("admission", "exposure_tracking", exposure_tracking),
        NAAB_RAT("temporal_coupling", "temporal_coupling", temporal_coupling),
        NAAB_RAT("circuit_breaker", "circuit_breaker", circuit_breaker),
        // output admissibility is circuit_breaker.output_admissibility
        NAAB_RAT("output_admissibility", "circuit_breaker", circuit_breaker),
        NAAB_RAT("advisory_escalation", "advisory_escalation", advisory_escalation),
        NAAB_RAT("governance_health", "governance_health", governance_health),
        NAAB_RAT("pipeline_separation", "pipeline_separation", pipeline_separation),
        NAAB_RAT("codegen", "codegen", codegen),
    };
#undef NAAB_RAT
    const Row* best = nullptr;
    size_t best_len = 0;
    for (const auto& row : kRows) {
        const size_t n = std::strlen(row.rule_path);
        if (n > best_len && ruleUnderPath(rule_name, row.rule_path)) { best = &row; best_len = n; }
    }
    if (!best) return none;
    return best->get(r);
}

std::string GovernanceEngine::ruleSection(const GovernanceRules& r, const std::string& rule_name,
                                          std::string* rationale) {
    RuleSectionInfo i = ruleSectionInfo(r, rule_name);
    if (rationale) *rationale = i.rationale;
    return i.section;
}

namespace {
bool isIdentChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}
// `name` as a whole identifier in `text`, ignoring case (env names are
// matched that way by checkEnvVarRead()).
bool namesIdentifier(const std::string& text, const std::string& name) {
    if (name.empty() || text.size() < name.size()) return false;
    for (size_t i = 0; i + name.size() <= text.size(); ++i) {
        if (i > 0 && isIdentChar(text[i - 1])) continue;
        const size_t e = i + name.size();
        if (e < text.size() && isIdentChar(text[e])) continue;
        bool eq = true;
        for (size_t k = 0; k < name.size() && eq; ++k)
            eq = std::tolower(static_cast<unsigned char>(text[i + k])) ==
                 std::tolower(static_cast<unsigned char>(name[k]));
        if (eq) return true;
    }
    return false;
}
}  // namespace

std::string GovernanceEngine::displayableRationale(const GovernanceRules& r, const std::string& text,
                                                   std::string* withheld_reason) const {
    auto withhold = [&](const char* why) {
        if (withheld_reason) *withheld_reason = why;
        return std::string();
    };
    if (withheld_reason) withheld_reason->clear();
    if (text.empty()) return "";
    // The ungated matchers: a rationale is shown whatever the config enables.
    if (!firstSecretPattern(text).empty()) return withhold("secret");
    if (piiPresentUngated(text)) return withhold("pii");
    std::vector<std::string> key_vars = r.key_env_names;
    for (const auto& s : r.guidance.sources)
        if (!s.auth_env.empty()) key_vars.push_back(s.auth_env);
    for (const auto& a : r.agents) {
        if (!a.api_key_env.empty()) key_vars.push_back(a.api_key_env);
        for (const auto& k : a.api_key_envs) key_vars.push_back(k);
    }
    for (const auto& k : key_vars)
        if (namesIdentifier(text, k)) return withhold("key_variable");
    for (const auto& san : r.taint_tracking.sanitizers) {
        if (san.size() >= 3 && text.find(san) != std::string::npos) return withhold("sanitizer");
    }
    std::string out = naab::text::validUtf8(text);
    for (auto& c : out) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u < 0x20 && c != '\n') c = '?';
        else if (u == 0x7f) c = '?';
    }
    const size_t kMax = 500;
    if (out.size() > kMax) out = naab::text::truncateUtf8(out, kMax) + "...";
    return out;
}

std::string GovernanceEngine::refusalRationaleLine(const std::string& rule_name) const {
    try {
        const auto rules_hold = rulesPtr();
        std::string text;
        ruleSection(*rules_hold, rule_name, &text);
        if (text.empty()) return "";
        std::string why;
        const std::string shown = displayableRationale(*rules_hold, text, &why);
        namespace msg = naab::governance::message;
        if (shown.empty()) {
            return std::string("\n") + std::string(msg::kWhyLabel) +
                   "(the project's reason for this rule is not shown: it holds a value governance withholds)\n";
        }
        std::string line = std::string("\n") + std::string(msg::kWhyLabel);
        for (char c : shown) {
            line += c;
            if (c == '\n') line += "       ";   // continuation under the text
        }
        return line + "\n";
    } catch (...) {
        return "";
    }
}

// Bundle 22 PR 3, item 3: the provider naab-lang registers (taintPathFor).
namespace {
std::mutex g_taint_path_mutex;
GovernanceEngine::TaintPathProvider g_taint_path_provider;
}  // namespace

void GovernanceEngine::setTaintPathProvider(TaintPathProvider provider) {
    std::lock_guard<std::mutex> lk(g_taint_path_mutex);
    g_taint_path_provider = std::move(provider);
}

std::string GovernanceEngine::taintPathFor(const std::string& file, int line,
                                           const std::string& sink) const {
    TaintPathProvider p;
    {
        std::lock_guard<std::mutex> lk(g_taint_path_mutex);
        p = g_taint_path_provider;
    }
    if (!p || line <= 0) return "";
    std::string text = p(*this, file, line, sink);
    // Names and line numbers from the program's own text: plain characters,
    // bounded, so nothing here can drive a terminal.
    for (auto& c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if ((u < 0x20 && c != '\n') || u == 0x7f) c = '?';
    }
    if (text.size() > 600) text = naab::text::truncateUtf8(text, 600) + "...\n";
    return text;
}

// Bundle 22 PR 3, items 1 and 2: help that is not repeated and grows with need.
bool GovernanceEngine::helpShownBefore(const std::string& rule, const std::string& item) const {
    if (!run_history_) return false;
    auto it = run_history_->shown.find(rule);
    if (it == run_history_->shown.end()) return false;
    return std::find(it->second.items.begin(), it->second.items.end(), item) != it->second.items.end();
}

void GovernanceEngine::noteHelpShown(const std::string& rule, const std::vector<std::string>& items) {
    if (items.empty() || !history_active_.load() || !history_writes_.load()) return;
    if (!naab::history::plainShownRule(rule)) return;
    std::lock_guard<std::mutex> lk(history_mutex_);
    auto& set = history_shown_run_[rule];
    for (const auto& i : items)
        if (naab::history::plainShownItem(i)) set.insert(i);
}

// Bundle 22 PR 4: CONTRA-013 and CONTRA-015 name what OS confinement cannot
// reach here. They do not change from run to run, and on a clean run of a new
// project they were 21 of 33 lines (observed). Shown in full once per project,
// recorded in the run history like a refusal's help, then as one line. The
// line does not renew the record, so it ages one run at a time and is
// forgotten past kShownForgetRuns: the full text returns on every twelfth run
// (observed, a fresh init project: in full on runs 1 and 13 of 15). A changed
// text (another ABI, another setting) is a new item and shows in full.
void GovernanceEngine::flushHeldLimitNotices() {
    std::vector<std::pair<std::string, std::string>> held;
    {
        std::lock_guard<std::mutex> hl(held_limit_mutex_);
        hold_limit_notices_ = false;
        held.swap(held_limit_notices_);
    }
    for (const auto& [rule, text] : held) {
        std::string key = rule;
        for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const std::string item = "limit:" + security::CryptoUtils::sha256(text).substr(0, 8);
        if (helpShownBefore(key, item)) {
            const char* what = rule == "contradiction.CONTRA-013"
                ? "capabilities.filesystem path rules do not reach everything a polyglot block can do here"
                : "a capability this config switches off does not reach every polyglot block here";
            fprintf(stderr, "[governance] WARNING %s [ADVISORY]: %s (unchanged since an earlier "
                    "run of this project showed it in full)\n", rule.c_str(), what);
            continue;
        }
        GuidanceTerminal g;
        try {
            if (!rules().guidance.defaulted) g = guidanceForTerminal(rule, text);
        } catch (...) {
            g = GuidanceTerminal{};  // never alter the outcome
        }
        fprintf(stderr, "[governance] WARNING %s\n%s%s\n", rule.c_str(), text.c_str(), g.suffix.c_str());
        noteHelpShown(key, {item});
    }
}

std::string GovernanceEngine::userRuleLine(const std::vector<std::string>& settings) const {
    for (const auto& s : settings)
        if (std::find(user_rules_keys_.begin(), user_rules_keys_.end(), s) != user_rules_keys_.end())
            return "  Your own rules for this app (NAAB_APP_RULES) have a line about this: " + s + "\n";
    return "";
}

std::string GovernanceEngine::userRuleOf(const std::string& message) const {
    const std::string label(naab::governance::message::kRuleLabel);
    const size_t at = message.find(label);
    if (user_rules_keys_.empty() || at == std::string::npos) return "";
    const size_t b = at + label.size();
    const std::string rule = message.substr(b, message.find_first_of(" =[\n", b) - b);
    std::vector<std::string> settings{rule, rule + ".enabled", rule + ".mode"};
    if (rule == "limits.call_depth") settings.push_back("limits.execution.call_depth");
    if (rule == "limits.array_size") settings.push_back("limits.data.array_size");
    return userRuleLine(settings);
}

}  // namespace governance

// What a refusal by the sandbox says of who set its level.
std::string security::whoSetsTheSandbox() {
    if (!project::inApp()) return "  The project owner can adjust the sandbox level in the project configuration.\n";
    const auto* gov = governance::GovernanceEngine::getCurrent();
    return "  The rules of this app, or your own rules for it, set that level.\n" +
           (gov ? gov->userRuleLine({"security.sandbox_level"}) : "");
}

namespace governance {

std::string GovernanceEngine::refusalDisplay(const std::string& rule_name, const std::string& refusal) {
    // formatError() writes: the header (Error/At/Rule), a blank line, the
    // generic "  Help:" bullets, the "  Example:" block, and for SOFT a two-line
    // note. A message with neither label (an escalation, a custom body) keeps
    // its text whole and only gains the project's reason and guidance.
    static const std::string kHelp = "\n  Help:\n";
    static const std::string kExample = "\n  Example:\n";
    static const std::string kSoftNote =
        "\n  This rule is enforced by the project's governance configuration.\n"
        "  Contact the project owner if this check needs review.\n";
    std::string message = refusal;
    const std::string theirs = userRuleOf(message);
    if (!theirs.empty()) {   // a place in the program; not one in a text, which is theirs to find
        static const naab::rx::regex place("  At: (?:line [0-9]+)?(?:, )?(?:in function '[^'\\n]*')?\\n");
        naab::rx::smatch m;
        if (naab::rx::regex_search(message, m, place) &&
            static_cast<size_t>(m.position(0)) < message.find(naab::governance::message::kRuleLabel))
            message.erase(static_cast<size_t>(m.position(0)), static_cast<size_t>(m.length(0)));
    }
    size_t gstart = message.find(kHelp);
    const bool has_help = gstart != std::string::npos;
    // Stopped by a rule of the person who runs this app: that is the whole reason. The
    // help is for whoever can change the program; only what names a folder to start it
    // with is for them too.
    if (!theirs.empty()) {
        const size_t end = has_help ? message.find("\n\n", gstart + kHelp.size()) : std::string::npos;
        if (end == std::string::npos || message.find("Your own rules for this app", gstart) < end)
            return message + (has_help ? "" : theirs);
        return message.substr(0, gstart + 1) + theirs + message.substr(end + 1);
    }
    if (!has_help) gstart = message.find(kExample);
    std::string header = message, generic, after, help_first;
    // A message written by hand (the taint refusal) carries its help inline,
    // "  Help: <text>" after a blank line: the same generic help, shown in full
    // once, then its first sentence.
    static const std::string kInlineHelp = "\n\n  Help: ";
    const size_t inline_help = (gstart == std::string::npos) ? message.find(kInlineHelp) : std::string::npos;
    if (inline_help != std::string::npos) {
        header = message.substr(0, inline_help + 1);
        generic = message.substr(inline_help + 2);
        std::string para;
        const size_t b = inline_help + kInlineHelp.size();
        const size_t e = message.find("\n\n", b);
        std::istringstream in(message.substr(b, e == std::string::npos ? std::string::npos : e - b));
        std::string ln;
        while (std::getline(in, ln)) {
            const size_t s0 = ln.find_first_not_of(' ');
            if (s0 == std::string::npos) continue;
            if (!para.empty()) para += ' ';
            para += ln.substr(s0);
        }
        const size_t dot = para.find(". ");
        help_first = dot == std::string::npos ? para : para.substr(0, dot + 1);
    } else if (gstart != std::string::npos) {
        header = message.substr(0, gstart + 1);
        size_t gend = message.size();
        const size_t sn = message.find(kSoftNote, gstart);
        if (sn != std::string::npos) {
            gend = sn + kSoftNote.size();
        } else {
            const size_t hi = message.find("\n  Governance level is HIGH", gstart);
            if (hi != std::string::npos) gend = hi + 1;
        }
        generic = message.substr(gstart + 1, gend - gstart - 1);
        after = message.substr(gend);
        if (has_help) {
            const size_t b = gstart + kHelp.size();
            const size_t e = message.find('\n', b);
            const std::string line = message.substr(b, e == std::string::npos ? std::string::npos : e - b);
            if (line.rfind("  - ", 0) == 0) help_first = line.substr(4);
        }
    }

    // Blocks are separated by one blank line, whatever their own edges hold.
    auto block = [](std::string& out, std::string b) {
        size_t s = b.find_first_not_of('\n');
        if (s == std::string::npos) return;
        b = b.substr(s);
        while (!out.empty() && out.back() == '\n') out.pop_back();
        if (!out.empty()) out += "\n\n";
        out += b;
        if (b.back() != '\n') out += "\n";
    };

    std::string out = header;
    std::vector<std::string> noted;
    bool any_before = false, showed_new = false;

    // 1. The project's reason, once per episode; else NAAb's own sentence.
    try {
        const std::string why = refusalRationaleLine(rule_name);
        if (!why.empty()) {
            const std::string item = "why:" + security::CryptoUtils::sha256(why).substr(0, 8);
            if (helpShownBefore(rule_name, item)) any_before = true;
            else { block(out, why); noted.push_back(item); showed_new = true; }
        } else {
            const std::string_view purpose = naab::governance::checkPurpose(rule_name);
            if (!purpose.empty()) {
                if (helpShownBefore(rule_name, "engine")) any_before = true;
                else {
                    block(out, std::string("  What this check protects (NAAb's own words; the project "
                                           "gives no reason for it): ") + std::string(purpose) + "\n");
                    noted.push_back("engine");
                    showed_new = true;
                }
            }
        }
    } catch (...) {}

    // 2. The project's guidance: sections earlier runs showed are left out and
    // the next-best take their place.
    std::vector<std::string> skipped;
    try {
        std::set<std::string> skip;
        if (run_history_) {
            auto it = run_history_->shown.find(rule_name);
            if (it != run_history_->shown.end())
                for (const auto& i : it->second.items)
                    if (i.rfind("g:", 0) == 0) skip.insert(i.substr(2));
        }
        GuidanceTerminal g = guidanceForTerminal(rule_name, message, skip.empty() ? nullptr : &skip);
        emitGuidanceTerminal(g);
        if (!g.suffix.empty()) { block(out, g.suffix); showed_new = true; }
        for (const auto& d : g.delivered) noted.push_back("g:" + d.section_key);
        skipped = g.skipped_headings;
        if (!skipped.empty()) any_before = true;
    } catch (...) {}

    // 2b. Facts computed about this code (item 3): at a taint refusal, the
    // static value flow ending at the refused line, shown only where the
    // report agrees with the run there; once per episode, like the rest.
    try {
        if (rule_name == "taint_tracking.sink_violation") {
            std::string sink;
            const size_t p = message.find("reached sink '");
            if (p != std::string::npos) {
                const size_t b = p + 14, e = message.find('\'', b);
                if (e != std::string::npos) sink = message.substr(b, e - b);
            }
            const std::string facts = taintPathFor(checkFile(), checkLine(), sink);
            if (!facts.empty()) {
                const std::string item = "fact:" + security::CryptoUtils::sha256(facts).substr(0, 8);
                if (helpShownBefore(rule_name, item)) any_before = true;
                else { block(out, facts); noted.push_back(item); showed_new = true; }
            }
        }
    } catch (...) {}

    // 3. The help in full once per episode, then its first line. It is
    // recorded by its text's hash, not once per rule: for some checks the help
    // block carries facts about THIS occurrence -- what matched (dangerous
    // calls), the input, expected and actual values (must_produce), the words
    // matched and missing (intent) -- and recording the rule alone shortened
    // a later refusal with different facts to its first line, dropping them
    // (observed: test_dangerous_calls_keyword.sh DK-06,
    // test_must_produce_types.sh MP-03). Only a help block identical to one
    // shown before is shortened.
    if (!generic.empty()) {
        const std::string gitem = "generic:" + security::CryptoUtils::sha256(generic).substr(0, 8);
        if (!helpShownBefore(rule_name, gitem)) {
            block(out, generic);
            noted.push_back(gitem);
            showed_new = true;
        } else {
            any_before = true;
            block(out, help_first.empty() ? generic : "  Help: " + help_first + "\n");
        }
    }

    // 4. Nothing new: say so in one line, naming the sections already shown.
    if (!showed_new && any_before) {
        std::string line = "  Earlier runs showed this rule's reason and help in full; nothing new since";
        if (!skipped.empty()) {
            line += " (guidance: ";
            for (size_t i = 0; i < skipped.size() && i < 3; ++i) line += (i ? ", " : "") + skipped[i];
            line += ")";
        }
        block(out, line + ".\n");
    }
    if (!after.empty()) block(out, after);
    noteHelpShown(rule_name, noted);
    return out;
}

std::string GovernanceEngine::lookupRationale(const std::string& rule_name) const {
    std::string text;
    ruleSection(rules(), rule_name, &text);
    return text;
}

void GovernanceEngine::tallyEvictedLocked(const CheckResult& r) {
    // A193: count an evicted result the way each run-wide reader counts it.
    EvictedCheckTally& t = evicted_;
    t.total++;
    const bool audit = r.category.find("pass2") == 0;
    DispositionTally& d = audit ? t.audit : t.run;
    const std::string disp = dispositionOf(r);
    if (disp == "passed") d.passed++;
    else if (disp == "warned") d.warned++;
    else if (disp == "overridden") d.overridden++;
    else if (disp == "approved") d.approved++;
    else if (disp == "audit_only") d.audit_only++;
    else d.refused++;
    if (audit) {
        t.pass2_checks++;
        if (!r.passed) t.pass2_findings++;
    }
    if (r.passed) return;
    t.violations++;
    if (r.level == EnforcementLevel::HARD) t.hard++;
    else if (r.level == EnforcementLevel::SOFT) t.soft++;
    else t.advisory++;
    if (r.severity == "critical" || r.severity == "high") t.security++;
    if (!audit) {
        if (r.level == EnforcementLevel::HARD) t.pass1_hard++;
        else if (r.level == EnforcementLevel::SOFT) t.pass1_soft++;
        else t.pass1_advisory++;
    }
    if (r.level == EnforcementLevel::HARD || r.escalated) t.blocked = true;
    if ((r.rule_name == "agent_review.intent_mismatch" ||
         r.rule_name == "agent_review.intent_evasion") &&
        r.level != EnforcementLevel::ADVISORY) t.intent_block = true;
    if (r.level == EnforcementLevel::ADVISORY && !audit && !r.escalated &&
        r.rule_name.compare(0, 6, "pass2.") != 0) t.scored_advisories++;
}

void GovernanceEngine::capCheckResultsLocked() {
    // A177: compact only once the list is CHECK_RESULTS_SLACK over the cap.
    // Compacting at every record past the cap moved every other result on
    // each one (about 10,000 moves a record), so a program making many
    // governed calls slowed sharply past 10,000 results (observed: 10,000
    // file.exists() calls 23.8 s, 20,000 past the 30 s limit). At a compaction
    // point the result kept is the one the per-record pass kept: the
    // preflight results and the newest of the others, MAX_CHECK_RESULTS in
    // all; in between, up to CHECK_RESULTS_SLACK older results are still held.
    if (check_results_.size() <= MAX_CHECK_RESULTS + CHECK_RESULTS_SLACK) return;
    // One pass, not one erase per entry: the post-execution audit can append
    // several results per polyglot block at once, and erase-from-front in a
    // loop is quadratic. F8: preflight entries are evicted only as a last resort.
    size_t excess = check_results_.size() - MAX_CHECK_RESULTS;
    auto out = check_results_.begin();
    for (auto it = check_results_.begin(); it != check_results_.end(); ++it) {
        if (excess > 0 && !it->preflight) { tallyEvictedLocked(*it); --excess; continue; }
        if (out != it) *out = std::move(*it);
        ++out;
    }
    check_results_.erase(out, check_results_.end());
    if (check_results_.size() > MAX_CHECK_RESULTS) {
        auto last = check_results_.begin() + (check_results_.size() - MAX_CHECK_RESULTS);
        for (auto it = check_results_.begin(); it != last; ++it) tallyEvictedLocked(*it);
        check_results_.erase(check_results_.begin(), last);
    }
}

void GovernanceEngine::recordPass(const std::string& rule_name,
                                   EnforcementLevel level) {
    std::string cat = rule_name.substr(0, rule_name.find('.'));
    auto [cwes, owasps] = lookupCweOwasp(rule_name);
    std::string rationale = lookupRationale(rule_name);
    const bool live_location = checkLocationIsLive();   // A171
    // V-CONC-007: mutex-guard concurrent access from async threads
    std::lock_guard<std::mutex> lock(results_mutex_);
    pushCheckResultLocked({rule_name, level, true, "", cat, "",
                           checkLine(), checkFile(), cwes, owasps,
                           false, rationale, std::move(t_current_decision_trace), ""});
    check_results_.back().live_location = live_location;
    check_results_.back().disposition = "passed";   // A172
    stampSubject(check_results_.back(), rule_name);           // Bundle 20
    t_current_decision_trace.clear();
    // V-GOV-024: cap telemetry to prevent unbounded memory growth
    capCheckResultsLocked();
    // Pulse: track governance liveness
    pulse_.total_checks++;
    // consecutive_passes is deliberately NOT advanced here. Every recordPass()
    // site in the engine is a static source, capability, plugin or runtime-pin
    // check — there is no recordPass on the agent-behaviour path at all (CDD,
    // BSD, admission, output admissibility and response scanning only ever call
    // enforce(), and only on failure). Counting passes here therefore measured
    // "how much clean source has been scanned", not "how long governance has
    // gone without objecting to an agent".
    //
    // Gating on agent_governance_active_ did not fix that: the flag is a
    // one-way latch set at the first agent.create(), so codegen.run() and
    // polyglot blocks executed after an agent exists fed ~5 uniform passes each
    // straight into the counter. Any codegen-heavy run crossed
    // consecutive_passes_suspicion on volume alone and sat at DEGRADED for the
    // rest of the process, with no agent misbehaviour anywhere in the picture.
    // The counter is advanced once per agent turn in computePulseVerdict().
    pulse_.last_check_epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string GovernanceEngine::enforce(
    const std::string& rule_name,
    EnforcementLevel level,
    const std::string& violation_message) {

    // Bundle 20: a refused function-body subject is kept in .naab_cache under
    // its hash, before anything below can throw. Never a secret or PII rule's.
    if (history_active_.load() && t_check_subject.set && t_check_subject.text &&
        naab::history::rememberedRule(rule_name) && !naab::history::secretLikeRule(rule_name)) {
        try { storeSubjectText(t_check_subject.sha256, *t_check_subject.text); } catch (...) {}
    }

    // LEVEL EFFECT 2 — at HIGH and above, an ADVISORY is enforced as SOFT.
    //
    // Applied FIRST, before the CheckResult is built, so the recorded severity,
    // the generated explanation and every report format describe the level that
    // was actually enforced rather than the one that was requested. Promoting
    // later would leave reports disagreeing with behaviour.
    //
    // A warning that keeps being ignored while coherence sits on the floor is
    // not information, it is a decision deferred. SOFT still honours
    // --governance-override, so this hardens the default without removing the
    // operator's escape hatch — unlike advisory_escalation's soft_after path,
    // which throws GovernanceHardError and cannot be overridden at all.
    //
    // Deliberately NOT applied to DETECT: DETECT exists so tests can catch a
    // block with NAAb try/catch, and silently promoting it would make those
    // suites fail in a way that looks like the feature under test broke.
    //
    // EXCEPTION — context_drift.* is never promoted. The governance level is
    // DERIVED from CDD coherence, and context_drift.coherence_loss is the
    // advisory that fires BECAUSE coherence is low. Promoting it means reaching
    // HIGH guarantees the very advisory that then blocks the run: HIGH becomes
    // terminal, and the rung above it becomes unreachable.
    //
    // That is not a theory. With the exception absent, four suites failed and
    // test_pressure_level_map.sh named the consequence exactly:
    //
    //     FAIL [D-01] CRITICAL unreachable even below the ceiling —
    //                 escalation is broken
    //
    // D-01 lowers critical_threshold BENEATH the measured pressure ceiling, so
    // CRITICAL is reachable by construction; it stopped being reached because
    // the run no longer survived HIGH. #168 had just established that CRITICAL
    // is already hard to reach through drift alone — making it impossible is
    // strictly worse governance, not stricter governance.
    //
    // A signal's own report must not become the enforcement of the level that
    // signal produced. Every other advisory — code quality, restrictions,
    // contracts — hardens at HIGH as documented.
    bool level_promoted = false;
    if (level == EnforcementLevel::ADVISORY &&
        rules().circuit_breaker.level_effects.high_advisory_to_soft &&
        rule_name.rfind("context_drift.", 0) != 0 &&
        governance_level_.load(std::memory_order_relaxed) >=
            static_cast<int>(GovernanceLevel::HIGH)) {
        level = EnforcementLevel::SOFT;
        level_promoted = true;
        fprintf(stderr, "[governance] LEVEL-PROMOTED %s (advisory enforced as soft"
                        " at governance level high)\n", rule_name.c_str());
        static const char* kGovLevelNames[] = {"normal", "elevated", "high", "critical"};
        int gl = governance_level_.load(std::memory_order_relaxed);
        addTrace(fmt::format(
            "level_effect: advisory promoted to soft at governance level {}",
            (gl >= 0 && gl <= 3) ? kGovLevelNames[gl] : "unknown"));
    }

    // Record the failing check with full context
    std::string cat = rule_name.substr(0, rule_name.find('.'));
    std::string sev = (level == EnforcementLevel::HARD ||
                       level == EnforcementLevel::APPROVAL_REQUIRED) ? "critical" :
                      (level == EnforcementLevel::SOFT) ? "high" : "medium";
    auto [cwes, owasps] = lookupCweOwasp(rule_name);
    std::string rationale = lookupRationale(rule_name);
    std::string explanation = generateExplanation(rule_name, level, false, rationale);
    // Pre-load scoring calibration outside results_mutex_ to avoid I/O under lock
    if (rules().scoring_calibration.enabled) {
        loadScoringCalibration();
    }
    uint64_t my_record = 0;   // this call's CheckResult, found again by the escalation branch
    const bool live_location = checkLocationIsLive();   // A171: a runtime event
    {
        // V-CONC-007: mutex-guard concurrent access from async threads
        std::lock_guard<std::mutex> lock(results_mutex_);
        my_record = pushCheckResultLocked({rule_name, level, false, violation_message, cat, sev,
                                           checkLine(), checkFile(), cwes, owasps,
                                           preflight_mode_, rationale, std::move(t_current_decision_trace),
                                           explanation});
        stampSubject(check_results_.back(), rule_name);   // Bundle 20
        check_results_.back().live_location = live_location;
        // A172: what happens to the action. A refusal unless a branch below
        // lets it run (audit, approval, override); an advisory warns unless
        // escalation turns it into a refusal.
        check_results_.back().disposition =
            (level == EnforcementLevel::ADVISORY || level == EnforcementLevel::NONE)
                ? "warned" : "refused";
        t_current_decision_trace.clear();
        // V-GOV-024: cap telemetry — F8: skip preflight entries during eviction
        capCheckResultsLocked();

        // Cumulative risk scoring — ADVISORY findings only
        // MONOTONIC: weight >= 0 guaranteed (clamped), score can only increase
        if (rules().scoring.enabled && level == EnforcementLevel::ADVISORY) {
            int weight = rules().scoring.default_weight;
            std::string weight_source = "default";
            // Contextual weight waterfall: rule:category:severity → rule:category → rule
            std::string ctx_cat, ctx_sev;
            if (!check_results_.empty()) {
                ctx_cat = check_results_.back().category;
                ctx_sev = check_results_.back().severity;
            }
            // Level 1: rule:category:severity (most specific)
            if (!ctx_cat.empty() && !ctx_sev.empty()) {
                auto wit = rules().scoring.rule_weights.find(
                    rule_name + ":" + ctx_cat + ":" + ctx_sev);
                if (wit != rules().scoring.rule_weights.end()) {
                    weight = wit->second;
                    weight_source = "rule_weights:" + ctx_cat + ":" + ctx_sev;
                }
            }
            // Level 2: rule:category
            if (weight_source == "default" && !ctx_cat.empty()) {
                auto wit = rules().scoring.rule_weights.find(rule_name + ":" + ctx_cat);
                if (wit != rules().scoring.rule_weights.end()) {
                    weight = wit->second;
                    weight_source = "rule_weights:" + ctx_cat;
                }
            }
            // Level 3: rule (existing exact match — backward compatible)
            if (weight_source == "default") {
                auto wit = rules().scoring.rule_weights.find(rule_name);
                if (wit != rules().scoring.rule_weights.end()) {
                    weight = wit->second;
                    weight_source = "rule_weights";
                } else if (rule_name == "code_quality.intent_validation.self_declared") {
                    weight = 1;  // supporting functions: reduced weight
                    weight_source = "self_declared reduction";
                }
            }
            // Scoring calibration: operator weight override takes precedence over config
            // (loadScoringCalibration already called before results_mutex_ to avoid I/O under lock)
            if (rules().scoring_calibration.enabled) {
                std::lock_guard<std::mutex> cal_lock(calibration_mutex_);
                auto cit = scoring_calibration_.find(rule_name);
                if (cit != scoring_calibration_.end() && cit->second.weight_override >= 0) {
                    weight = cit->second.weight_override;
                    weight_source = "calibration";
                }
            }
            weight = std::max(0, weight);
            // Advisory Escalation: multiply weight on 2nd+ occurrence
            // Note: emitted_advisories_ count reflects prior calls (increment is in ADVISORY switch below)
            if (rules().advisory_escalation.enabled) {
                int occ = emitted_advisories_[rule_name];
                if (occ > 0) {
                    weight = static_cast<int>(weight * rules().advisory_escalation.weight_multiplier);
                    weight_source += " (escalated x" + std::to_string(occ + 1) + ")";
                }
            }
            int prev_score = cumulative_score_;
            if (cumulative_score_ <= SCORE_SATURATION_LIMIT - weight) {
                cumulative_score_ += weight;
            } else {
                cumulative_score_ = SCORE_SATURATION_LIMIT;
            }
            score_contributions_[rule_name] += weight;
            // Append scoring trace to the just-pushed CheckResult
            if (!check_results_.empty()) {
                auto& last = check_results_.back();
                last.decision_trace.push_back(fmt::format(
                    "scoring: weight={} ({}), cumulative: {} → {}",
                    weight, weight_source, prev_score, cumulative_score_));
                std::string zone = cumulative_score_ >= rules().scoring.red_threshold ? "RED" :
                                   cumulative_score_ >= rules().scoring.yellow_threshold ? "YELLOW" : "GREEN";
                last.decision_trace.push_back(fmt::format("risk zone: {}", zone));
            }
        }
        // Pulse: reset consecutive passes on any enforcement. The flag makes the
        // reset survive until the next pulse evaluation, so a turn that was
        // blocked cannot be counted as a clean turn by the increment there.
        pulse_.total_checks++;
        pulse_.consecutive_passes = 0;
        pulse_.blocked_since_last_pulse = true;
        pulse_.last_check_epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        if (level == EnforcementLevel::ADVISORY) {
            pulse_.advisory_count++;
        }
    }

    // A172: a branch that lets the action run says so on this call's record.
    // Not for the ADVISORY branch, which holds results_mutex_ itself.
    auto setDisposition = [&](const char* disposition) {
        std::lock_guard<std::mutex> lk(results_mutex_);
        for (auto it = check_results_.rbegin(); it != check_results_.rend(); ++it) {
            if (it->record_id == my_record) { it->disposition = disposition; break; }
        }
    };

    // Audit mode: never block, just log — except safety-critical checks
    if (rules().mode == GovernanceMode::AUDIT) {
        // F3: no_secrets and no_pii always enforce, even in AUDIT mode
        if (rule_name != "code_quality.no_secrets" &&
            rule_name != "code_quality.no_pii") {
            setDisposition("audit_only");
            fprintf(stderr, "[governance] AUDIT %s: %s\n",
                    rule_name.c_str(),
                    violation_message.substr(0, violation_message.find('\n')).c_str());
            return "";  // Don't block
        }
        // Fall through to normal enforcement for secrets/PII
    }

    // Live guidance (docs/plan-live-guidance.md): appended to the message a
    // person or agent actually reads, never to what the refusal attestation
    // signs or the hook receives -- those keep the governance decision only.
    //
    // Guidance must never change a governance OUTCOME: this runs on the HARD
    // throw paths, and an exception escaping it (the PII matcher rethrows
    // bad_alloc as runtime_error) would replace a GovernanceHardError with a
    // catchable type. Any failure here drops the guidance, never the block.
    auto shownWithGuidance = [&](const std::string& shown) -> std::string {
        // Guidance the engine defaulted (Bundle 22 PR 3, item 5) is for
        // refusals the program cannot catch only: not the DETECT text a NAAb
        // `try` reads.
        if (rules().guidance.defaulted) return shown;
        try {
            GuidanceTerminal g = guidanceForTerminal(rule_name, violation_message);
            emitGuidanceTerminal(g);
            return shown + g.suffix;
        } catch (...) {
            return shown;
        }
    };
    // Bundle 21 PR 3: a refusal the program cannot catch also says WHY, in the
    // project's own words -- the rationale of the rule's govern.json section,
    // through displayableRationale(). Like guidance it is appended to the
    // message shown only, never to what the attestation signs, the hook
    // receives or the telemetry row records. Not on DETECT: that refusal is a
    // std::runtime_error a NAAb `try` catches and reads, and govern.json is a
    // file the program may not read.
    // Bundle 22 PR 3 (items 1 and 2): the project's reason and guidance first,
    // only what earlier runs of this refusal episode did not show, the generic
    // help in full once (refusalDisplay). Display only, as above; any failure
    // falls back to the full message, so the help can never change the outcome.
    auto refusalShown = [&](const std::string& shown) -> std::string {
        try {
            return refusalDisplay(rule_name, shown);
        } catch (...) {
            return shownWithGuidance(shown + refusalRationaleLine(rule_name));
        }
    };

    switch (level) {
        case EnforcementLevel::NONE:
            return "";  // Not enforced

        case EnforcementLevel::HARD:
            g_governance_hard_block = true;
            emitRefusalAttestation(rule_name, level, "hard", violation_message, my_record);
            fireHook(rules().hooks.on_violation, {
                {"rule_name", rule_name}, {"level", "hard"},
                {"file", checkFile()},
                {"line", std::to_string(checkLine())},
                {"category", cat}
            });
            throw GovernanceHardError(refusalShown(violation_message));

        case EnforcementLevel::DETECT:
            // Same detection as HARD, but throws catchable std::runtime_error.
            // NAAb try/catch CAN catch this — used for governance tests that
            // verify violation detection without being killed.
            emitRefusalAttestation(rule_name, level, "detect", violation_message, my_record);
            fireHook(rules().hooks.on_violation, {
                {"rule_name", rule_name}, {"level", "detect"},
                {"file", checkFile()},
                {"line", std::to_string(checkLine())},
                {"category", cat}
            });
            throw std::runtime_error(shownWithGuidance(violation_message));

        case EnforcementLevel::APPROVAL_REQUIRED: {
            std::string approver_id;
            if (hasValidApproval(rule_name, approver_id)) {
                setDisposition("approved");
                addTrace("approval_required: valid token found — permitted");
                logAuditEvent("approval_used", rule_name,
                    fmt::format("approved by '{}'", approver_id));
                return "";
            }
            g_governance_hard_block = true;
            emitRefusalAttestation(rule_name, level, "approval_denied", violation_message, my_record);
            fireHook(rules().hooks.on_violation, {
                {"rule_name", rule_name}, {"level", "approval_denied"},
                {"file", checkFile()},
                {"line", std::to_string(checkLine())},
                {"category", cat}
            });
            throw GovernanceHardError(refusalShown(violation_message +
                "\n\n  This rule requires explicit approval.\n"
                "  The project owner can provide a signed token.\n"));
        }

        case EnforcementLevel::SOFT:
            if (override_enabled_) {
                // Require reason if configured — block silently if missing
                if (rules().require_override_reason && override_reason_.empty()) {
                    g_governance_hard_block = true;
                    emitRefusalAttestation(rule_name, level, "soft_missing_reason", violation_message, my_record);
                    throw GovernanceHardError(refusalShown(violation_message));
                }
                // Log override with provenance
                if (!override_reason_.empty()) {
                    logAuditEvent("override", rule_name,
                        fmt::format("agent='{}' reason='{}'", agent_id_, override_reason_));
                } else {
                    logAuditEvent("override", rule_name,
                        fmt::format("agent='{}'", agent_id_));
                }
                override_counts_[agent_id_]++;
                setDisposition("overridden");
                fireHook(rules().hooks.on_override, {
                    {"rule_name", rule_name},
                    {"agent_id", agent_id_},
                    {"override_reason", override_reason_},
                    {"file", checkFile()},
                    {"line", std::to_string(checkLine())}
                });
                fprintf(stderr, "[governance] OVERRIDE %s\n", rule_name.c_str());
                return "";  // Don't block
            }
            // naab-29 L-09: SOFT without override is a governance block (exit 3)
            g_governance_hard_block = true;
            {
                // The message was formatted by the CALLER using the level it
                // requested, so a promoted advisory still reads "[ADVISORY] …
                // execution will continue" while this path is about to stop the
                // run. Appending is the honest fix available here — rewriting a
                // caller-supplied string is guesswork, and leaving it alone
                // makes the engine contradict itself in the one message the
                // operator actually reads.
                std::string soft_msg = violation_message;
                if (level_promoted) {
                    soft_msg +=
                        "\n  Governance level is HIGH: advisory findings are enforced\n"
                        "  as blocks at this level. Execution stops here.\n";
                }
                emitRefusalAttestation(rule_name, level, "soft_no_override", soft_msg, my_record);
                fireHook(rules().hooks.on_violation, {
                    {"rule_name", rule_name},
                    {"level", level_promoted ? "soft_promoted" : "soft"},
                    {"file", checkFile()},
                    {"line", std::to_string(checkLine())},
                    {"category", cat}
                });
                throw GovernanceHardError(refusalShown(soft_msg));
            }

        case EnforcementLevel::ADVISORY: {
            GuidanceTerminal advisory_guidance;
            // V-CONC-F7: mutex-guard emitted_advisories_ and score_yellow_warned_
            std::unique_lock<std::mutex> adv_lock(results_mutex_);
            int& occurrence = emitted_advisories_[rule_name];
            occurrence++;
            {
                // Attribution for escalation: the count is shared by every caller
                // of this rule, so record where this occurrence came from.
                std::string site = checkFile().empty() ? std::string("<unattributed>")
                    : (checkLine() > 0 ? checkFile() + ":" + std::to_string(checkLine())
                                       : checkFile());
                auto& sites = advisory_sites_[rule_name];
                sites.push_back(std::move(site));
                while (static_cast<int>(sites.size()) > occurrence) sites.pop_front();
            }

            // Advisory Escalation: repeated advisories harden
            // 1st: warn. 2nd+: increase weight. N-th (soft_after): block.
            // The block is HARD (GovernanceHardError: uncatchable, no override), not
            // the SOFT the feature was first described as -- see the level-promotion
            // comment above, which contrasts the two.
            const auto& esc = rules().advisory_escalation;
            if (esc.enabled && occurrence >= esc.soft_after) {
                g_governance_hard_block = true;
                // A65: this call's own record. results_mutex_ was released after
                // the push above, so back() can be another thread's result by
                // now, and marking it escalated misattributed the block (traced).
                // Searched from the back; an evicted record is simply not marked.
                CheckResult* mine = nullptr;
                for (auto it = check_results_.rbegin(); it != check_results_.rend(); ++it) {
                    if (it->record_id == my_record) { mine = &*it; break; }
                }
                if (mine) {
                    mine->escalated = true;
                    mine->disposition = "refused";   // A172
                }
                // violation_message was formatted at ADVISORY and so ends
                // "execution will continue" -- the opposite of what the throw
                // below does. Say so plainly, as the level-promotion path above
                // does; repo-sentinel round 6 lost two runs to this path with
                // the only explanation on screen claiming the run continued.
                // Which locations the count came from. One count is shared by every
                // agent and call site for this rule, so a kill message that only gave
                // the count could not say whose drift (or whose findings) ended it.
                std::string counted;
                {
                    std::vector<std::pair<std::string, int>> tally;
                    for (const auto& site : advisory_sites_[rule_name]) {
                        auto it = std::find_if(tally.begin(), tally.end(),
                            [&](const auto& p) { return p.first == site; });
                        if (it == tally.end()) tally.emplace_back(site, 1);
                        else it->second++;
                    }
                    for (const auto& [site, n] : tally) {
                        if (!counted.empty()) counted += ", ";
                        counted += site + " x" + std::to_string(n);
                    }
                }
                std::string escalation_msg = violation_message +
                    "\n\n  This advisory was escalated after repeated occurrences.\n"
                    "  It is now enforced as a block. Execution stops here.\n";
                if (!counted.empty()) {
                    escalation_msg += "  Occurrences counted: " + counted + "\n";
                    if (mine) mine->decision_trace.push_back(
                        "escalation: occurrences counted: " + counted);
                }
                int occ_copy = occurrence;
                fprintf(stderr, "[governance] ESCALATED %s (occurrence %d >= %d)\n",
                    rule_name.c_str(), occ_copy, esc.soft_after);
                adv_lock.unlock();  // release before attestation (avoids deadlock)
                emitRefusalAttestation(rule_name, EnforcementLevel::HARD,
                    "advisory_escalation", escalation_msg, my_record);
                fireHook(rules().hooks.on_violation, {
                    {"rule_name", rule_name}, {"level", "advisory_escalated"},
                    {"occurrence", std::to_string(occ_copy)},
                    {"counted_sites", counted},
                    {"category", cat}
                });
                throw GovernanceHardError(refusalShown(escalation_msg));
            }

            // Bundle 22 PR 4: an engine-limit notice raised while naab-lang
            // run's engine loads waits for the run history (see
            // holdEngineLimitNotices()); every other advisory prints here.
            const bool hold_notice = occurrence == 1 && hold_limit_notices_ &&
                (rule_name == "contradiction.CONTRA-013" ||
                 rule_name == "contradiction.CONTRA-015");
            if (hold_notice) {
                std::lock_guard<std::mutex> hl(held_limit_mutex_);
                held_limit_notices_.emplace_back(rule_name, violation_message);
            } else if (occurrence == 1) {
                // First occurrence — standard advisory warning
                if (rule_name.rfind("agent_review.", 0) != 0) {
                    fprintf(stderr, "[governance] WARNING %s\n", rule_name.c_str());
                    // ADVISORY IS THE STEERING TIER, and it used to print the rule
                    // name and nothing else -- no function, no reason, no remedy.
                    // violation_message carries the whole formatted guidance (Help,
                    // Example, the specific fix) and was built, stored in
                    // check_results_ and then dropped. The text was recoverable from
                    // --governance-report <path>, but stderr is the channel a person
                    // or an agent loop actually reads, so in practice the guidance
                    // did not exist. "Warn and continue" that cannot say WHAT is
                    // wrong only tells you something is.
                    //
                    // Detail prints on the FIRST occurrence only. Repeats already
                    // fall to the occurrence-count branch below, which keeps a
                    // noisy advisory from burying the rest of the output.
                    if (!violation_message.empty()) {
                        // Guidance is computed under results_mutex_ (it takes
                        // only guidance_mutex_) and logged after the unlock.
                        try {
                            // Not on an advisory warning when the engine defaulted the
                            // guidance (Bundle 22 PR 3): refusals only.
                            if (!rules().guidance.defaulted)
                                advisory_guidance = guidanceForTerminal(rule_name, violation_message);
                        } catch (...) {
                            advisory_guidance = GuidanceTerminal{};  // never alter the outcome
                        }
                        fprintf(stderr, "%s%s\n", violation_message.c_str(),
                                advisory_guidance.suffix.c_str());
                    }
                }
            } else if (esc.enabled) {
                // 2nd+ occurrence — warn with count
                fprintf(stderr, "[governance] WARNING %s (occurrence %d/%d)\n",
                    rule_name.c_str(), occurrence, esc.soft_after);
            }

            // Yellow-zone: warn ONCE when score first enters yellow zone
            if (rules().scoring.enabled && !score_yellow_warned_ &&
                cumulative_score_ >= rules().scoring.yellow_threshold) {
                score_yellow_warned_ = true;
                fprintf(stderr,
                    "[governance] Risk score %d reached yellow threshold %d "
                    "(red threshold: %d)\n",
                    cumulative_score_, rules().scoring.yellow_threshold,
                    rules().scoring.red_threshold);
                // Show top contributor so LLM knows what's causing the score
                if (!score_contributions_.empty()) {
                    auto top = std::max_element(score_contributions_.begin(),
                        score_contributions_.end(),
                        [](const auto& a, const auto& b) { return a.second < b.second; });
                    fprintf(stderr, "[governance] Top contributor: %s (+%d)\n",
                        top->first.c_str(), top->second);
                }
            }
            adv_lock.unlock();
            try { emitGuidanceTerminal(advisory_guidance); } catch (...) {}
            return "";  // Don't block
        }
    }
    return "";
}

// ============================================================================
// Explanation Generation
// ============================================================================

std::string GovernanceEngine::generateExplanation(
    const std::string& rule_name,
    EnforcementLevel level,
    bool passed,
    const std::string& rationale) const {
    if (passed || !rules().explanations_enabled) return "";

    std::string action;
    switch (level) {
        case EnforcementLevel::HARD:
            action = "Blocked";
            break;
        case EnforcementLevel::APPROVAL_REQUIRED:
            action = "Requires approval";
            break;
        case EnforcementLevel::SOFT:
            action = override_enabled_ ? "Overridden" : "Blocked";
            break;
        case EnforcementLevel::ADVISORY:
            action = "Warning";
            break;
        case EnforcementLevel::DETECT:
            action = "Detected";
            break;
        default:
            return "";
    }

    std::string reason = rationale.empty() ? "project governance policy" : rationale;
    return fmt::format("{}: {} — {}.", action, rule_name, reason);
}

// ============================================================================
// Approval Token Verification
// ============================================================================

void GovernanceEngine::noteRefusedApprovalOnce(const std::string& rule_name,
                                               const std::string& why) const {
    if (!approval_refusal_noted_.insert(rule_name).second) return;
    fprintf(stderr, "[governance] The approval stored for %s %s.\n",
            rule_name.c_str(), why.c_str());
}

bool GovernanceEngine::hasValidApproval(const std::string& rule_name,
                                         std::string& approver_id_out) const {
    if (rules().approval.store_path.empty()) return false;

    // Resolve store path relative to govern.json directory
    std::string store_path = rules().approval.store_path;
    if (!store_path.empty() && store_path[0] != '/') {
        store_path = rule_paths_dir_ + "/" + store_path;
    }

    std::lock_guard<std::mutex> lock(approval_mutex_);

    // Lazy-reload: check file mtime
    struct stat st;
    if (stat(store_path.c_str(), &st) != 0) return false;
    int64_t mtime = static_cast<int64_t>(st.st_mtime);

    if (mtime != approval_mtime_) {
        approval_mtime_ = mtime;
        approval_cache_.clear();
        try {
            std::ifstream ifs(store_path);
            if (!ifs.is_open()) return false;
            auto j = nlohmann::json::parse(ifs);
            if (!j.is_object()) return false;
            for (auto& [key, val] : j.items()) {
                if (!val.is_object()) continue;
                ApprovalToken token;
                token.rule_name = key;
                token.approver_id = val.value("approver_id", "");
                token.reason = val.value("reason", "");
                token.expiry_timestamp = val.value("expiry_timestamp", (int64_t)0);
                token.signature_b64 = val.value("signature", "");
                approval_cache_[key] = std::move(token);
            }
        } catch (...) {
            return false;
        }
    }

    auto it = approval_cache_.find(rule_name);
    if (it == approval_cache_.end()) return false;
    const auto& token = it->second;

    // Check expiry
    if (token.expiry_timestamp > 0 &&
        time(nullptr) > token.expiry_timestamp) return false;

    // Verify Ed25519 signature if approver_keys are configured
    if (!rules().approval.approver_keys.empty() && !token.signature_b64.empty()) {
        // Length-prefixed canonical encoding — prevents pipe injection in reason field.
        // Format: "len:rule_name""len:approver_id""len:reason""expiry_timestamp"
        // Breaking change: pre-existing signed tokens will fail verification.
        auto lpEncode = [](const std::string& s) -> std::string {
            return std::to_string(s.size()) + ":" + s;
        };
        std::string canonical = lpEncode(token.rule_name) + lpEncode(token.approver_id)
            + lpEncode(token.reason) + std::to_string(token.expiry_timestamp);
        // A grant names its approver, and the approver is the key that
        // verifies it (A296): a grant with no approver id -- every grant the
        // CLI issued before the fix -- or one whose signed id is not the
        // verifying key's fingerprint is refused. The recorded approver is
        // the verifying key, never the token's own label.
        if (token.approver_id.empty()) {
            noteRefusedApprovalOnce(rule_name,
                "was issued without an approver identity; reissue it");
            return false;
        }
        // Only keys the operator installed for approvals (A298).
        auto keys = security::TrustStore::loadKeysFor("approval");
        for (const auto& key_fp : rules().approval.approver_keys) {
            if (key_fp != token.approver_id) continue;
            for (const auto& [fp, pem] : keys) {
                if (fp == key_fp) {
                    if (security::CryptoUtils::ed25519Verify(canonical, token.signature_b64, pem)) {
                        approver_id_out = fp;
                        return true;
                    }
                    break;
                }
            }
        }
        noteRefusedApprovalOnce(rule_name,
            "is not signed by the approver key it names, or names a key this project does not accept");
        return false;  // Signature required but didn't verify
    }

    // H6 fix: fail-closed when approver_keys not configured.
    // Without configured keys, approval system is not meaningful.
    if (rules().approval.approver_keys.empty()) {
        return false;
    }
    // Signature required but not provided
    return false;
}

// ============================================================================
// Enforcement Checks
// ============================================================================

std::string GovernanceEngine::refuseCodegen(const std::string& setting,
                                            const std::string& message) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    // A88: every codegen rule used to refuse with a plain error the program
    // could catch, recording nothing, and codegen.level was read by nothing.
    clearTrace();
    addTrace("codegen." + setting + " -> refused");
    return enforce("codegen." + setting, rules().codegen.level, message);
}

std::string GovernanceEngine::refuseAgentCreation(int active, int limit) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    // A168: the same shape at agent.create().
    clearTrace();
    const EnforcementLevel level = rules().exposure_tracking.level;
    addTrace(fmt::format("admission_denied: {} agents active, limit {}", active, limit));
    return enforce("exposure_tracking", level,
        formatError(level,
            fmt::format("agent.create denied - max agent count reached\n\n"
                "  Active agents: {}\n  Limit: {}\n", active, limit),
            "", "exposure_tracking",
            lookupRationale("exposure_tracking"), "", ""));
}

std::string GovernanceEngine::refuseHardLink(const std::string& op_name, const std::string& path) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // nothing was handed to the program
    clearTrace();
    addTrace("the opened file has more than one name -> refused");
    const std::string safe = naab::sanitizeTerminalText(path, /*escape_newlines=*/true);
    const std::string& fn_at = currentFunction();
    return enforce("capabilities.filesystem.reject_hardlinks", EnforcementLevel::HARD,
        formatError(EnforcementLevel::HARD,
            "File has more than one name (a hard link): " + safe,
            fn_at.empty() ? std::string() : ("in function '" + fn_at + "'"),
            "capabilities.filesystem.reject_hardlinks",
            "The same file has another name somewhere on this disk, and the path rules\n"
            "cannot see which. This project refuses to read such a file.\n"
            "Read a copy of it instead.",
            op_name + "(\"" + safe + "\")",
            op_name + "(\"a_copy_of_it.txt\")"));
}

std::string GovernanceEngine::refuseOutputContract(const std::string& agent,
                                                   const std::string& format,
                                                   const std::string& violation,
                                                   EnforcementLevel level) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::After);  // A297
    // A241: a contract violation was a plain std::runtime_error -- catchable,
    // recorded as no check, with the hook it fired always saying "hard". It
    // is a governance refusal at the contract's own level, like A168's.
    clearTrace();
    addTrace(fmt::format("output_contract: agent '{}' reply violates its {} contract: {}",
        agent, format, violation));
    const std::string rule = "agents." + agent + ".output_contract";
    return enforce(rule, level,
        formatError(level,
            // "output contract violation" is the phrase a violation has always
            // carried, and scripts that catch the refusal match on it.
            fmt::format("Agent reply refused: output contract violation\n\n"
                "  Agent: {}\n  Format: {}\n  Violation: {}\n\n"
                "  The reply does not match the schema its output contract declares.\n",
                agent, format, violation),
            "", rule, lookupRationale(rule), "", ""));
}

std::string GovernanceEngine::refuseShape(const std::string& shape, const std::string& what,
                                          const std::string& message, EnforcementLevel level) {
    clearTrace();
    addTrace(fmt::format("shapes: shape '{}' refused ({})", shape, what));
    const std::string rule = "shapes." + shape + "." + what;
    return enforce(rule, level,
        formatError(level, message, "", rule, lookupRationale(rule), "", ""));
}

EnforcementLevel GovernanceEngine::confinementRefusalLevel() const {
    const auto r = getRulesPtr();
    return (r && r->os_confinement_config == "required") ? EnforcementLevel::HARD
                                                          : EnforcementLevel::DETECT;
}

std::string GovernanceEngine::refuseConfinement(const std::string& what,
                                                const std::string& why) {
    // A297: a block or child that cannot be confined is refused before it runs.
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);
    // Decision 25: the refusal was a plain std::runtime_error -- catchable at
    // every setting and recorded as no check, so a run whose Python block was
    // never run ended "Governance: PASS" (observed, decision 24's evidence).
    // DETECT keeps "auto" catchable, as it was; "required" asked for the
    // confinement, so a block it cannot have ends the run.
    clearTrace();
    addTrace("security.os_confinement: " + what + " not confined -> refused");
    const EnforcementLevel level = confinementRefusalLevel();
    const std::string rule = "security.os_confinement";
    return enforce(rule, level,
        formatError(level,
            fmt::format("OS confinement: {} was not run, because it could not be "
                        "confined ({})", what, why),
            "", rule,
            "Under mode: enforce, Python blocks and the child processes a program "
            "starts run confined by the operating system with the project's file "
            "rules; one that cannot be confined is not run",
            "", ""));
}

std::string GovernanceEngine::refuseSeparatePython(const std::string& gap) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();
    addTrace("security.os_confinement: python is a separate program, not held to " + gap +
             " -> refused");
    const EnforcementLevel level = confinementRefusalLevel();
    const std::string rule = "security.os_confinement";
    return enforce(rule, level,
        formatError(level,
            "This Python block was not run: Python is a separate program on this machine, "
            "and the system cannot hold a separate program to " + gap,
            "", rule,
            "Python runs inside NAAb, held to every rule, where NAAb can load it. Here it "
            "cannot: " + std::string(naabPythonLoadError()) + ". Install the shared library of "
            "a Python 3.10 or later that `python3` names (on Debian and Ubuntu the package "
            "libpython3.X for python3.X, on macOS `brew install python3`); "
            "`naab-lang version` says where Python blocks run",
            "", ""));
}

std::string GovernanceEngine::checkLanguageAllowed(
    const std::string& language, int line) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();

    // `language` is the block's RUNTIME name (naab::lang::runtimeLanguage), so
    // <<node>> arrives as "node": a block list naming "node" or its language
    // "javascript" blocks it, while an allow list must name "node" itself.
    // Check blocked list first
    if (naab::lang::languageListBlocks(rules().blocked_languages, language)) {
        const std::string blocked_by = rules().blocked_languages.count(language)
            ? language : naab::lang::canonicalLanguage(language);
        std::string location = line > 0
            ? fmt::format("line {}: <<{}", line, language)
            : fmt::format("<<{}", language);

        std::string blocked_list;
        for (auto& l : rules().blocked_languages) {
            if (!blocked_list.empty()) blocked_list += ", ";
            blocked_list += l;
        }

        return enforce("languages.blocked", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                fmt::format("Language \"{}\" is blocked", language),
                location,
                "languages.blocked",
                fmt::format("The \"{}\" language is explicitly blocked in governance "
                            "(the blocked entry \"{}\").", language, blocked_by),
                fmt::format("let result = <<{}\n...\n>>", language),
                !rules().allowed_languages.empty()
                    ? fmt::format("let result = <<{}\n...\n>>",
                        *rules().allowed_languages.begin())
                    : ""));
    }

    // Check allowed list (only if non-empty — empty means all allowed)
    if (!rules().allowed_languages.empty() &&
        !naab::lang::languageListAdmits(rules().allowed_languages, language)) {

        std::string location = line > 0
            ? fmt::format("line {}: <<{}", line, language)
            : fmt::format("<<{}", language);

        std::string allowed_list;
        for (auto& l : rules().allowed_languages) {
            if (!allowed_list.empty()) allowed_list += ", ";
            allowed_list += l;
        }

        return enforce("languages.allowed", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                fmt::format("Language \"{}\" is not allowed", language),
                location,
                fmt::format("languages.allowed = [{}]", allowed_list),
                fmt::format("Only {} polyglot blocks are permitted\n"
                    "To allow {}, add it to the \"allowed\" array in govern.json",
                    allowed_list, language),
                fmt::format("let result = <<{}\n...\n>>", language),
                fmt::format("let result = <<{}\n...\n>>",
                    *rules().allowed_languages.begin())));
    }

    // V-GOV-020: Per-agent language enforcement (defense-in-depth beyond applyAgentRole)
    for (const auto& role : rules().agents) {
        if (role.name == effectiveAgentId()) {
            // Check per-agent blocked languages
            {
                if (naab::lang::languageListBlocks(role.blocked_languages, language)) {
                    return enforce("agent_role.language", EnforcementLevel::HARD,
                        formatError(EnforcementLevel::HARD,
                            fmt::format("Agent '{}' is blocked from using language \"{}\"",
                                effectiveAgentId(), language),
                            "",
                            fmt::format("agents.{}.blocked_languages", effectiveAgentId()),
                            fmt::format("Your agent role does not permit the \"{}\" language.\n"
                                "Check your agent's allowed_languages in govern.json.", language),
                            fmt::format("let result = <<{}\n...\n>>", language),
                            !rules().allowed_languages.empty()
                                ? fmt::format("let result = <<{}\n...\n>>",
                                    *rules().allowed_languages.begin())
                                : "Use an allowed language for this agent"));
                }
            }
            // Check per-agent allowed languages (if non-empty, must be in list)
            if (!role.allowed_languages.empty()) {
                if (!naab::lang::languageListAdmits(role.allowed_languages, language)) {
                    std::string al_list;
                    for (const auto& al : role.allowed_languages) {
                        if (!al_list.empty()) al_list += ", ";
                        al_list += al;
                    }
                    return enforce("agent_role.language", EnforcementLevel::HARD,
                        formatError(EnforcementLevel::HARD,
                            fmt::format("Agent '{}' is not allowed to use language \"{}\"",
                                effectiveAgentId(), language),
                            "",
                            fmt::format("agents.{}.allowed_languages = [{}]",
                                effectiveAgentId(), al_list),
                            fmt::format("Your agent role only permits: {}", al_list),
                            fmt::format("let result = <<{}\n...\n>>", language),
                            fmt::format("let result = <<{}\n...\n>>",
                                role.allowed_languages.front())));
                }
            }
            break;
        }
    }

    recordPass("languages", EnforcementLevel::HARD);
    return "";
}

std::string GovernanceEngine::checkNetworkAllowed() {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();
    if (!rules().network_allowed) {
        return enforce("capabilities.network", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Network access is not allowed",
                "",
                "capabilities.network = false",
                "Network operations are disabled by governance\n"
                "This prevents outbound connections from polyglot blocks",
                "http.get(\"https://api.example.com\")",
                "let data = json.parse(file.read(\"cached_data.json\"))"));
    }
    // Per-agent network enforcement
    for (const auto& role : rules().agents) {
        if (role.name == effectiveAgentId()) {
            if (role.network_allowed_set && !role.network_allowed) {
                return enforce("agent_role.network", EnforcementLevel::HARD,
                    formatError(EnforcementLevel::HARD,
                        "Agent '" + effectiveAgentId() + "' is not allowed network access",
                        "",
                        "agents." + effectiveAgentId() + ".network_allowed = false",
                        "Your agent role does not permit network operations.\n"
                        "Use file-based data or NAAb stdlib instead.",
                        "http.get(\"https://api.example.com\")",
                        "let data = json.parse(file.read(\"cached_data.json\"))"));
            }
            // Per-agent action matrix: check NET_CONNECT
            if (!role.allowed_actions.empty()) {
                bool allowed = false;
                for (const auto& a : role.allowed_actions) {
                    if (a == "NET_CONNECT") { allowed = true; break; }
                }
                if (!allowed) {
                    return enforce("agent_role.action_matrix", EnforcementLevel::HARD,
                        formatError(EnforcementLevel::HARD,
                            "Agent '" + effectiveAgentId() + "' action matrix does not include NET_CONNECT",
                            "",
                            "agents." + effectiveAgentId() + ".allowed_actions",
                            "Your agent's allowed_actions list does not include NET_CONNECT.\n"
                            "Add NET_CONNECT to the allowed_actions list to permit network access.",
                            "http.get(\"https://api.example.com\")",
                            "let data = json.parse(file.read(\"cached_data.json\"))"));
                }
            }
            break;
        }
    }
    // Tier 3: function-scope capabilities. Same helper as every other
    // gate -- composed by intersection over the call stack.
    {
        std::string ferr = checkFunctionCapability("NET_CONNECT", "http.get(\"https://example.com\")");
        if (!ferr.empty()) return ferr;
    }
    recordPass("capabilities.network", EnforcementLevel::HARD);
    return "";
}

// Decide-only network policy for a connection the ENGINE makes on the
// operator's behalf (a guidance connector fetch). The same rules a program's
// connection meets -- enabled, https_only, blocked/allowed hosts through the
// sandbox's own matcher (naab/host_match.h), allowed ports -- read from the
// LIVE rules, so a reload that tightens the policy stops the next fetch. Never
// enforces, records nothing, never throws: a guidance source the policy
// forbids is not fetched, it does not block the run. The per-agent and
// function-scope tiers do not apply -- no agent role or program function is on
// the stack of a background fetch.
std::string GovernanceEngine::networkPolicyDenial(const std::string& host, int port, bool https) const {
    const auto rules_hold = rulesPtr();
    const auto& r = *rules_hold;
    const auto& n = r.capabilities.network;
    if (!r.network_allowed || !n.enabled) return "the project's network policy disables network access";
    if (n.https_only && !https) return "the project's network policy requires https";
    if (naab::net::hostMatchesAny(host, n.blocked_hosts)) return "the project's network policy blocks this host";
    if (!n.allowed_hosts.empty() && !naab::net::hostMatchesAny(host, n.allowed_hosts))
        return "this host is not among the hosts the project's network policy allows";
    if (!n.allowed_ports.empty() &&
        std::find(n.allowed_ports.begin(), n.allowed_ports.end(), port) == n.allowed_ports.end())
        return "this port is not among the ports the project's network policy allows";
    return "";
}

std::string GovernanceEngine::checkNetworkImports(
    const std::string& language, const std::string& code, int line) {
    clearTrace();
    if (rules().network_allowed) {
        recordPass("capabilities.network", EnforcementLevel::HARD);
        return "";
    }
    // Scan polyglot code for network library usage patterns.
    // Patterns are constant — compile once (magic static, thread-safe) instead
    // of per invocation. A pattern that fails to compile stays fail-closed via
    // the compiled=false flag, matching the previous per-call catch behavior.
    struct CompiledNetworkPattern {
        const DangerousPattern* pat;
        naab::rx::regex re;
        bool compiled;
    };
    static const std::vector<CompiledNetworkPattern> compiled_network_patterns = [] {
        std::vector<CompiledNetworkPattern> out;
        out.reserve(NETWORK_IMPORT_PATTERNS.size());
        for (const auto& p : NETWORK_IMPORT_PATTERNS) {
            CompiledNetworkPattern cp{&p, naab::rx::regex(), false};
            try {
                cp.re = naab::rx::regex(p.pattern);
                cp.compiled = true;
            } catch (const std::regex_error&) {
                cp.compiled = false;
            }
            out.push_back(std::move(cp));
        }
        return out;
    }();

    bool any_pattern_failed = false;
    for (const auto& cpat : compiled_network_patterns) {
        const auto& pat = *cpat.pat;
        if (pat.language != language && pat.language != "any") continue;
        if (!cpat.compiled) { any_pattern_failed = true; continue; }
        try {
            const naab::rx::regex& re = cpat.re;
            if (naab::rx::regex_search(code, re)) {
                return enforce("capabilities.network", EnforcementLevel::HARD,
                    formatError(EnforcementLevel::HARD,
                        fmt::format("Network access blocked: {} in {} block",
                                    pat.description, language),
                        fmt::format("line {}", line),
                        "capabilities.network = false",
                        "Network operations are disabled by governance.\n"
                        "This prevents outbound connections from polyglot blocks.\n"
                        "Use cached/local data or NAAb stdlib instead.",
                        fmt::format("{} in <<{}>> block", pat.description, language),
                        "let data = json.parse(file.read(\"data/cached.json\"))"));
            }
        } catch (const std::regex_error&) {
            // Fail-closed: a broken pattern means the check could not run
            any_pattern_failed = true;
        }
    }
    if (any_pattern_failed) {
        return enforce("capabilities.network", EnforcementLevel::HARD,
            "Network capability check failed: one or more scan patterns could not compile. "
            "Blocking as a precaution.");
    }
    recordPass("capabilities.network", EnforcementLevel::HARD);
    return "";
}

std::string GovernanceEngine::checkFilesystemImports(
    const std::string& language, const std::string& code, int line) {
    clearTrace();
    // Only enforce when filesystem access is fully disabled ("none").
    // "read" mode allows filesystem reads (require('fs') needed for that).
    // "write" or empty is the default (full access).
    if (rules().filesystem_mode != "none") {
        recordPass("capabilities.filesystem", EnforcementLevel::HARD);
        return "";
    }
    bool any_pattern_failed = false;
    for (const auto& pat : FILESYSTEM_IMPORT_PATTERNS) {
        if (pat.language != language && pat.language != "any") continue;
        try {
            naab::rx::regex re(pat.pattern, naab::rx::regex::icase);
            if (naab::rx::regex_search(code, re)) {
                return enforce("capabilities.filesystem", EnforcementLevel::HARD,
                    formatError(EnforcementLevel::HARD,
                        fmt::format("Filesystem access blocked: {} in {} block",
                                    pat.description, language),
                        fmt::format("line {}", line),
                        fmt::format("capabilities.filesystem = \"{}\"",
                                    rules().filesystem_mode),
                        "Filesystem operations are restricted by governance policy.\n"
                        "Use NAAb stdlib file module for controlled file access.",
                        fmt::format("{} in <<{}>> block", pat.description, language),
                        pat.safe_alternative.empty()
                            ? "let data = file.read(\"./data/input.txt\")  // NAAb stdlib"
                            : pat.safe_alternative));
            }
        } catch (const std::regex_error&) {
            // Fail-closed: a broken pattern means the check could not run
            any_pattern_failed = true;
        }
    }
    if (any_pattern_failed) {
        return enforce("capabilities.filesystem", EnforcementLevel::HARD,
            "Filesystem capability check failed: one or more scan patterns could not compile. "
            "Blocking as a precaution.");
    }
    recordPass("capabilities.filesystem", EnforcementLevel::HARD);
    return "";
}

// F17: capabilities.shell.blocked_commands was enforced ONLY by scanning
// <<shell>> SOURCE TEXT in checkPolyglotBlock(). process.run() reaches the
// same shell with a command built at runtime and never passed through it --
// it asks Sandbox::canExecuteCommand(), which carries SYS_EXEC but knows
// nothing about the governance list. Measured: `<<shell>> whoami` blocked
// while process.run("whoami", []) ran, same config, same command.
//
// Matching is deliberately the SAME test the polyglot path uses,
// blockedCommandMatches() (a whole command since A331; a substring before).
// Two different matchers for one config key would be its own defect: an
// operator would have to know which door a command came through to predict
// the verdict.
// F18: restrictions.crypto.weak_hashes was enforced ONLY by regex over
// polyglot source ("\\bmd5\\b", "hashlib\\.md5"). crypto.md5() computes the
// same digest and never passes through it. Measured at level "hard": the
// polyglot spelling blocked at exit 3 while crypto.md5() ran at exit 0.
//
// The ALGORITHM NAME is passed in rather than hardcoding md5/sha1 at the call
// sites, so the operator's list decides. Adding "sha256" to weak_hashes blocks
// crypto.sha256 too, which is what the key reads as.
//
// Uses cfg.level, NOT a hardcoded HARD. The polyglot path uses cfg.level and
// it defaults to ADVISORY, so hardcoding HARD here would fix one divergence by
// creating its mirror image -- the native door stricter than the source door.
std::string GovernanceEngine::checkWeakHashAllowed(const std::string& algorithm) {
    clearTrace();
    if (!isActive()) return "";
    const auto& cfg = rules().restrictions.crypto;
    if (!cfg.enabled || !cfg.block_weak_hashing) return "";
    const std::vector<std::string> defaults = {"md5", "sha1"};
    const auto& hashes = cfg.weak_hashes.empty() ? defaults : cfg.weak_hashes;
    for (const auto& h : hashes) {
        if (!h.empty() && h == algorithm) {
            return enforce("restrictions.crypto", cfg.level,
                formatError(cfg.level,
                    fmt::format("Cryptographic weakness: \"{}\"", algorithm),
                    "", "restrictions.crypto",
                    "Use strong cryptographic algorithms (SHA-256+, AES-256).\n"
                    "Weak algorithms like MD5 and SHA-1 are vulnerable to collision attacks.",
                    fmt::format("crypto.{}(data)", algorithm),
                    "crypto.sha256(data)"));
        }
    }
    recordPass("restrictions.crypto", cfg.level);
    return "";
}

// F19: restrictions.data_exfiltration's encoding flags were enforced ONLY by
// regex over polyglot source: block_base64_encode_secrets refuses any
// base64.b64encode( / b64decode( in a block, block_hex_encode_secrets any
// binascii.hexlify( / unhexlify(. crypto.base64_encode() and its siblings do the
// same encoding and never pass through that scan. Measured: the polyglot
// spelling refused at exit 3 while crypto.base64_encode("password123") printed
// its encoding at exit 0, same config.
//
// Applied exactly where the source rule's BUILT-IN patterns apply: operator
// patterns replace those defaults for source (checkDataExfiltration), and they
// are regexes over source a native call has none of, so they gate nothing
// here. cfg.level, as F18: the source door and the native door agree.
std::string GovernanceEngine::checkNativeEncodingAllowed(const std::string& function) {
    clearTrace();
    if (!isActive()) return "";
    const auto& cfg = rules().restrictions.data_exfiltration;
    if (!cfg.enabled || !cfg.patterns.empty()) return "";
    const bool base64 = function == "base64_encode" || function == "base64_decode";
    const bool hex = function == "hex_encode" || function == "hex_decode";
    if ((base64 && !cfg.block_base64_encode_secrets) || (hex && !cfg.block_hex_encode_secrets) ||
        (!base64 && !hex)) {
        return "";
    }
    return enforce("restrictions.data_exfiltration", cfg.level,
        formatError(cfg.level,
            fmt::format("Data exfiltration: crypto.{}() is not allowed", function),
            "", "restrictions.data_exfiltration",
            "Encoding data is how secrets are staged for export, so this project refuses it.\n"
            "Process data locally; do not encode, transmit, or stage secrets for export.",
            fmt::format("crypto.{}(secret)", function),
            "// Use the value in place, without encoding it"));
}

// F8: restrictions.information_disclosure.block_env_dump was enforced ONLY by
// regex over polyglot source ("os\\.environ", "process\\.env", bare "env").
// env.get_all() returns the whole environment as a dict and never passes
// through it. Measured: polyglot os.environ blocked, env.get_all() ran.
//
// Note the NAAb-language exemption in checkInfoDisclosure() is why this needs
// its own call: that scanner deliberately skips the bare "env" pattern for
// language=="naab", because `env` there is a stdlib module name rather than
// the shell's dump-everything command. Correct for source scanning, and it
// leaves the actual dump call unguarded -- which this closes.
std::string GovernanceEngine::checkEnvDumpAllowed() {
    clearTrace();
    if (!isActive()) return "";
    const auto& cfg = rules().restrictions.information_disclosure;
    if (!cfg.enabled || !cfg.block_env_dump) return "";
    return enforce("restrictions.information_disclosure", cfg.level,
        formatError(cfg.level,
            "Environment dump blocked by policy",
            "", "restrictions.information_disclosure",
            "Reading the whole environment exposes every secret the process holds.\n"
            "Read the specific variables the program needs instead.",
            "env.get_all()",
            "env.get(\"DATABASE_URL\")"));
}

std::string GovernanceEngine::checkShellCommandAllowed(const std::string& command_line) {
    clearTrace();
    if (!isActive()) return "";
    // In its plain spelling too, as a shell block is read (X23): `sh -c
    // "echo  x"` runs `echo x`.
    const std::string plain = rules().capabilities.shell.blocked_commands.empty()
        ? std::string() : naab::spelling::plainCommands(command_line, "shell");
    for (const auto& blocked : rules().capabilities.shell.blocked_commands) {
        if (blocked.empty()) continue;   // an empty entry must match nothing
        if (naab::governance::blockedCommandMatches(command_line, blocked) ||
            naab::governance::blockedCommandMatches(
                plain, naab::spelling::plainCommands(blocked, "shell"))) {
            return enforce("capabilities.shell.blocked_commands", EnforcementLevel::HARD,
                formatError(EnforcementLevel::HARD,
                    fmt::format("Blocked shell command detected: '{}'", blocked),
                    "",
                    "capabilities.shell.blocked_commands",
                    "This command is prohibited by governance policy",
                    fmt::format("process.run(\"{}\", [])", blocked),
                    "Use NAAb stdlib alternatives instead"));
        }
    }
    recordPass("capabilities.shell.blocked_commands", EnforcementLevel::HARD);
    return "";
}

std::string GovernanceEngine::filesystemAccessMode(const std::string& module,
                                                   const std::string& method) {
    if (module == "file") {
        if (method == "read" || method == "read_lines" || method == "exists" ||
            method == "size" || method == "list_dir" || method == "is_file" ||
            method == "is_dir" || method == "is_symlink" || method == "can_follow" ||
            method == "can_read") return "read";
        return "write";
    }
    if (module == "csv") {
        // parse/parse_dict/format_row/format_rows/stringify are pure string
        // work and touch no file.
        if (method == "read" || method == "read_dict" || method == "load" ||
            method == "read_file" || method == "open") return "read";
        if (method == "write" || method == "write_dict") return "write";
        return "";
    }
    if (module == "log") {
        // set_output names the sink; the ofstream is opened lazily on the
        // first write after it. Gating the naming is what makes the check
        // reachable before any file exists -- "stderr"/"stdout" are not files.
        if (method == "set_output") return "write";
        return "";
    }
    if (module == "io") {
        // io carries BOTH a file surface and a console surface, so this one is
        // an explicit allowlist and must never gain a write-by-default fallback
        // like "file" has: io.write / io.output / io.write_error / io.print /
        // io.println / io.log / io.read_line / io.input name no file, and a
        // fallback would gate every print statement in the language.
        if (method == "read_file" || method == "exists" ||
            method == "list_dir") return "read";
        if (method == "write_file") return "write";
        return "";
    }
    if (module == "path") {
        // A10. Only the two that touch the disk: exists() stats it, resolve()
        // calls fs::canonical and so discloses symlink targets. join, dirname,
        // basename, extension, is_absolute and normalize are LEXICAL -- they
        // manipulate a string and never open anything, and gating them would
        // refuse path arithmetic on names the program is allowed to compute.
        if (method == "exists" || method == "resolve") return "read";
        return "";
    }
    if (module == "env") {
        // load_dotenv is the only env entry point that opens a file.
        // parse_env_file takes the CONTENT, not a path. Note this classifies
        // the path the caller WROTE; load_dotenv() with no argument defaults to
        // ".env", which no engine-side gate can see -- env_impl.cpp checks that
        // resolved default itself.
        if (method == "load_dotenv") return "read";
        return "";
    }
    return "";
}

std::string GovernanceEngine::copyMoveDestination(const std::string& src,
                                                  const std::string& dst) {
    // fs::copy(file, existing_dir) copies INTO the directory, landing at
    // dir/basename(src). The copy/move destination check used to validate the
    // literal argument, so file.copy("evil.md", "docs") was checked against
    // "docs" (a permitted directory) and passed while the write landed on
    // docs/<protected file>. Resolve to the file the OS will actually touch so
    // the path policy (blocked_paths, the auto-protected govern.json/.sig and
    // trusted keys, guidance sources) sees it. A non-directory destination --
    // a new file, or an overwrite named in full -- is returned unchanged and
    // keeps matching exactly as before. TOCTOU between this stat and the stdlib
    // call is the same window the whole check-before-execute model already has.
    std::error_code ec;
    const auto own = security::safe_fs::packedAt(dst);
    if (own ? own->folder : std::filesystem::is_directory(dst, ec) && !ec) {
        std::error_code ec2;
        std::filesystem::path p =
            std::filesystem::path(dst) / std::filesystem::path(src).filename();
        return p.string();
    }
    return dst;
}

// ---------------------------------------------------------------------------
// Function-scope capabilities, composed — ONE implementation, every gate.
// ---------------------------------------------------------------------------
//
// F8 of docs/plan-function-effects.md. The effective permission is the
// INTERSECTION of every function on the call stack, not the innermost one.
//
// Consulting only the innermost frame makes the whole mechanism escapable by
// refactoring: a caller declaring [FS_READ] calls a helper declaring
// [FS_WRITE] and the write goes through. That is the split-delegation /
// confused-deputy pattern this tier exists to catch, and it means `git mv`
// defeats the feature. Intersection is the same monotonic narrowing the engine
// already applies for role-subset-of-program, extended to depth.
//
// A frame with no entry and no "default" is UNRESTRICTED and contributes the
// universal set, so it narrows nothing. That keeps configs that name a few
// functions from accidentally denying everything else.
//
// The usability cost is real and IS the security property: a shared utility
// must be callable from its most restrictive caller. The error therefore names
// which frame narrowed the set, because under intersection the blocking
// declaration is often a CALLER and editing the callee does nothing.
//
// WHY THIS IS A FUNCTION rather than repeated at each gate: the per-executor
// polyglot capability check is the precedent in this tree — sixteen copies of
// one rule, several of them missing and one sitting on a method polyglot
// blocks never call, which let cpp, php and rust run under a restricted
// sandbox. A rule that must hold at N call sites belongs in one place that all
// N call.
// The function-scope verdict for `required` on THIS thread: the outermost
// frame whose declaration lacks it (its entry and frame names returned), or
// nullptr when every frame permits it or no frame is declared. One walk, for
// checkFunctionCapability() and the child confinement compiler
// (os_confinement.cpp), so the intersection rule has one copy.
const FunctionCapability* GovernanceEngine::functionScopeBlocker(const std::string& required,
                                                                 std::string* entry_out,
                                                                 std::string* frame_out) const {
    const auto& fns = rules().capabilities.functions;
    if (fns.empty()) return nullptr;
    const std::string& fn = currentFunction();

    // Resolve a frame to its declaration, or nullptr when unrestricted. The
    // top level (the main block, and a module's top-level code as it loads) is
    // the frame "", and its own entry is "main" (A186, the owner's decision 12
    // of 2026-11-20): it used to resolve through "default" only, so granting
    // the top level an action -- `use mod` is a top-level FS_READ -- meant
    // granting it to every function without an entry.
    auto resolve = [&](const std::string& name,
                       std::string& entry_out_r) -> const FunctionCapability* {
        auto i = fns.find(name.empty() ? std::string("main") : name);
        if (i != fns.end()) { entry_out_r = i->first; return &i->second; }
        i = fns.find("default");
        if (i != fns.end()) { entry_out_r = "default"; return &i->second; }
        return nullptr;
    };

    // Walk outermost -> innermost. Any frame lacking `required` removes it from
    // the effective set; the FIRST such frame is the one to report, since it is
    // the outermost constraint the operator has to relax.
    const std::vector<std::string>& stk = functionStack();
    std::vector<std::string> frames(stk.begin(), stk.end());
    if (frames.empty()) frames.push_back(fn);  // top level: "main", else "default"

    for (const auto& frame : frames) {
        std::string entry;
        const FunctionCapability* cap = resolve(frame, entry);
        if (!cap) continue;  // unrestricted frame narrows nothing
        bool has = false;
        for (const auto& a : cap->allowed_actions) {
            if (a == required) { has = true; break; }
        }
        if (!has) {
            if (entry_out) *entry_out = entry;
            if (frame_out) *frame_out = frame;
            return cap;
        }
    }
    return nullptr;
}

std::string GovernanceEngine::checkFunctionCapability(
    const std::string& required,
    const std::string& example_bad,
    const std::string& example_good) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297

    // A lease (`naab-lang mcp`) is one more set in the intersection, outermost
    // of all and HARD: it narrows every frame and can never widen one. Checked
    // before the empty-map return because a lease applies whether or not the
    // project declares any function-scope capabilities.
    if (!leaseGrants(required)) {
        return enforce("api.lease", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Action not granted by this call's lease: " + required,
                "",
                "lease",
                "This call runs under a lease that does not include " + required + ".\n"
                "Request a lease that includes it, if the project policy allows it.",
                example_bad,
                example_good.empty() ? "Use only the actions the lease granted" : example_good));
    }
    // The capability manifest is one more set in the same intersection, and
    // for the same reason it is checked before the empty-map return: it
    // applies whether or not the project declares function capabilities.
    // AGENT_SEND has no capability switch, so this is the only place it binds.
    if (!manifestGrants(required)) {
        return enforce("manifest.actions", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Action not in this program's capability manifest: " + required,
                "",
                "manifest",
                "The program's approved capability manifest does not list " + required + ".\n"
                "The person who approves the manifest adds it and signs it again.",
                example_bad,
                example_good.empty() ? "Use only the actions the manifest lists" : example_good));
    }

    if (rules().capabilities.functions.empty()) return "";
    const std::string& fn = currentFunction();
    std::string blocking_entry, blocking_frame;
    const FunctionCapability* blocking =
        functionScopeBlocker(required, &blocking_entry, &blocking_frame);
    if (!blocking) return "";
    const std::vector<std::string>& stk = functionStack();
    std::vector<std::string> frames(stk.begin(), stk.end());
    if (frames.empty()) frames.push_back(fn);

    // Two renderings: `listed` is prose, `quoted` is valid JSON. Building one
    // string and reusing it produced ["FS_READ, FS_WRITE"] -- a single element
    // containing a comma, which is JSON nobody can paste.
    std::string listed, quoted;
    for (const auto& a : blocking->allowed_actions) {
        if (!listed.empty()) { listed += ", "; quoted += ", "; }
        listed += a;
        quoted += "\"" + a + "\"";
    }
    std::string who = fn.empty() ? std::string("top level") : ("'" + fn + "'");
    // The entry to add the action to. For the top level narrowed by "default"
    // that is a new "main" entry, starting from default's actions: adding the
    // action to "default" would grant it to every function without an entry.
    const std::string fix_entry =
        (blocking_frame.empty() && blocking_entry == "default") ? std::string("main") : blocking_entry;
    std::string proposed = quoted.empty() ? ("\"" + required + "\"")
                                          : (quoted + ", \"" + required + "\"");

    // Provenance. Without it, an operator under intersection edits the function
    // that attempted the call and nothing changes, because the narrowing
    // declaration belongs to a caller further up.
    std::string chain;
    if (!blocking_frame.empty() && blocking_frame != fn) {
        chain = "  Narrowed by caller '" + blocking_frame + "'";
        if (blocking_entry != blocking_frame) chain += " (via \"default\")";
        chain += "\n";
    }

    // F4: the level is configurable so a project can bootstrap at advisory and
    // tighten to hard. Accumulate BEFORE enforce(), which may throw: at hard the
    // run stops here and the summary never flushes, which is correct (one block,
    // one verdict).
    const EnforcementLevel fn_level = rules().capabilities.functions_level;

    // F10: every other governance mechanism emits a JSONL event; without one a
    // violation here is visible on stderr and in --governance-report, and
    // INVISIBLE to anything auditing the run afterwards -- not in the
    // tamper-evident chain, not forwardable to a SIEM, not replayable. Emitted
    // BEFORE enforce() for the same reason the accumulator is: at hard, enforce()
    // throws and nothing after it runs.
    //
    // The chain rules in CLAUDE.md are satisfied by writeAgentTelemetry() itself,
    // which seeds prev_hash with chainPrevLocked(fp) and increments
    // chained_events_this_run_ under telemetry_hash_mutex_. Do NOT hand-roll the
    // hash pair here.
    {
        // The whole stack, outermost first, because under intersection the frame
        // that ATTEMPTED the call is usually not the one that narrowed the set --
        // an audit that records only `function` cannot reconstruct why.
        std::string chain_str;
        for (const auto& f : frames) {
            if (!chain_str.empty()) chain_str += " > ";
            chain_str += f.empty() ? "(top level)" : f;
        }
        writeAgentTelemetry("CAPABILITY_VIOLATION", {
            {"function",         fn.empty() ? "(top level)" : fn},
            {"attempted_action", required},
            {"blocking_frame",   blocking_frame.empty() ? "(top level)" : blocking_frame},
            {"blocking_entry",   blocking_entry},
            {"effective",        listed.empty() ? "(nothing)" : listed},
            {"call_stack",       chain_str},
            {"level",            levelToString(fn_level)},
            {"file",             checkFile()},
            {"line",             std::to_string(checkLine())},
        });
    }
    if (fn_level == EnforcementLevel::ADVISORY) {
        std::lock_guard<std::mutex> lock(results_mutex_);
        std::string key = blocking_frame + "\x1f" + required;
        if (undeclared_effects_seen_.insert(key).second) {
            undeclared_effects_.push_back({blocking_frame, required, fix_entry});
        }
    }
    return enforce("capabilities.functions", fn_level,
        formatError(fn_level,
            "Undeclared action in " + who + ": " + required,
            fn.empty() ? "" : ("in function '" + fn + "'"),
            "capabilities.functions." + blocking_entry + ".allowed_actions",
            chain +
            "  Effective permissions are the intersection of every\n"
            "  function on the call stack, so a caller can narrow a\n"
            "  callee but never widen it.\n"
            "That entry may perform: " + (listed.empty() ? "(nothing)" : listed) + "\n"
            "Either the operation does not belong here, or the\n"
            "declaration is incomplete. To permit it, add " + required + ":\n"
            "  \"capabilities\": { \"functions\": { \"" + fix_entry + "\": {\n"
            "      \"allowed_actions\": [" + proposed + "] } } }\n"
            "A function grant can only narrow what its role and the\n"
            "program already permit - adding it here has no effect if\n"
            "either of those lacks it.",
            example_bad,
            "Declare " + required + " on '" + fix_entry + "', or move the call"));
}

std::string GovernanceEngine::checkFilesystemAllowed(const std::string& mode) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();
    if (rules().filesystem_mode == "none") {
        return enforce("capabilities.filesystem", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Filesystem access is not allowed",
                "",
                "capabilities.filesystem = \"none\"",
                "All filesystem operations are disabled by governance",
                "file.write(\"output.txt\", data)",
                "print(data)  // Use stdout instead"));
    }
    if (rules().filesystem_mode == "read" && mode == "write") {
        return enforce("capabilities.filesystem", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Filesystem write access is not allowed",
                "",
                "capabilities.filesystem = \"read\"",
                "Only read operations are allowed\n"
                "Writing files is disabled by governance",
                "file.write(\"output.txt\", data)",
                "let data = file.read(\"input.txt\")"));
    }
    // Per-agent action matrix: check FS_READ/FS_WRITE
    for (const auto& role : rules().agents) {
        if (role.name == effectiveAgentId() && !role.allowed_actions.empty()) {
            std::string required = (mode == "write") ? "FS_WRITE" : "FS_READ";
            bool allowed = false;
            for (const auto& a : role.allowed_actions) {
                if (a == required) { allowed = true; break; }
            }
            if (!allowed) {
                return enforce("agent_role.action_matrix", EnforcementLevel::HARD,
                    formatError(EnforcementLevel::HARD,
                        "Agent '" + effectiveAgentId() + "' action matrix does not include " + required,
                        "",
                        "agents." + effectiveAgentId() + ".allowed_actions",
                        "Your agent's allowed_actions list does not include " + required + ".\n"
                        "Add " + required + " to the allowed_actions list to permit this operation.",
                        mode == "write" ? "file.write(\"output.txt\", data)" : "file.read(\"input.txt\")",
                        "Use an agent with the appropriate permissions"));
            }
            break;
        }
    }
    // --- Tier 3: function-scope capabilities, composed ----------------------
    // Every gate calls the SAME helper. The per-executor polyglot check is the
    // cautionary precedent: sixteen copies of one rule, and most were wrong.
    {
        std::string ferr = checkFunctionCapability(
            (mode == "write") ? "FS_WRITE" : "FS_READ",
            mode == "write" ? "file.write(\"output.txt\", data)"
                            : "file.read(\"input.txt\")");
        if (!ferr.empty()) return ferr;
    }

    recordPass("capabilities.filesystem", EnforcementLevel::HARD);
    return "";
}

// Path policy precedence: decidePathAccess() in naab/path_policy.h.

// V-GOV-025: Canonicalize config paths the same way as the filepath.
// Without this, relative paths like "./output" in govern.json won't match
// the canonicalized absolute filepath, causing false rejections.
// Separators are normalised to '/' so govern.json paths written with either
// separator compare correctly on Windows.
std::string GovernanceEngine::resolvePolicyPath(const std::string& p) const {
    auto normSep = [](std::string q) {
        std::replace(q.begin(), q.end(), '\\', '/');
        return q;
    };
    try {
        // A RELATIVE entry in govern.json means "relative to the project",
        // not "relative to wherever the process happened to be started".
        // realName() resolves a relative path against the PROCESS
        // CWD, so the same config gave different verdicts for the same
        // file -- and the direction it failed was OPEN. Measured with
        // blocked_paths:["shared"] and an absolute target:
        //
        //   cwd = project dir   exit 3, blocked
        //   cwd = /tmp          exit 0, READ:SECRET_DATA
        //
        // rule_paths_dir_ is the project root the config was loaded from
        // and is the only stable base available. Empty for inline configs,
        // which have no project: there it is the working directory.
        // An EMPTY entry must keep matching nothing. #224 defined that
        // case deliberately -- it previously read prefix.back() on an empty
        // string, undefined behaviour that behaved as "matches everything".
        // An empty string is also a RELATIVE path, so rebasing it on the
        // project root would resolve it to the project directory and
        // silently restore "matches everything". test_path_precedence.sh
        // PP-08/PP-09 caught exactly that.
        if (p.empty() || rule_paths_dir_.empty()) return normSep(platform::realName(p));
        return normSep(platform::realName(platform::pathFrom(rule_paths_dir_, p)));
    } catch (...) {
        return normSep(p);
    }
}

std::string GovernanceEngine::checkPathAccess(const std::string& filepath, const std::string& mode,
                                              const std::string& op_name,
                                              bool follow_final_symlink) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    // file.can_read() asks whether these rules let the program read a name, so it may
    // be asked about one they do not, in a folder they do: what is judged then is that
    // folder (A409). In any other folder the name is refused, as by every reader.
    // Reading asks again.
    if (op_name == "file.can_read" && filepath.size() <= naab::limits::MAX_GOVERNED_PATH_LENGTH) {
        platform::NamesOnce once;
        const std::string name = security::safe_fs::withoutEndSlash(filepath);
        // Where nothing is there, with a slash too: an entry "vault/" says nothing about
        // "vault" while there is no such folder, and the answer must not tell that.
        const auto denied = [this](const std::string& p) {
            std::error_code ec;
            return !pathPolicyDenial(p, /*write=*/false).empty() ||
                   (!std::filesystem::exists(p, ec) && !pathPolicyDenial(p + "/", /*write=*/false).empty());
        };
        const std::string folder = denied(name) ? security::safe_fs::folderOf(name) : "";
        const bool ask_folder = !folder.empty() && !denied(folder);
        return checkPathAccessImpl(ask_folder ? folder : name, mode, /*decide_only=*/false,
                                   /*program_access=*/true, op_name);
    }
    return checkPathAccessImpl(filepath, mode, /*decide_only=*/false, /*program_access=*/true,
                               op_name, follow_final_symlink);
}

// The project path policy as a plain verdict: "" when allowed, otherwise a
// one-line reason. Same decision as checkPathAccess() -- it IS that function,
// run with enforcement switched off -- but it never calls enforce(), records
// nothing and never throws. That is what the embedded Python audit hook needs:
// it runs inside CPython's C frames, where a C++ exception (GovernanceHardError
// from a HARD enforce()) must not propagate, so it asks for the verdict and
// raises PermissionError in Python instead.
std::string GovernanceEngine::pathPolicyDenial(const std::string& filepath, bool write,
                                               bool program_access, const std::string& op_name) {
    return checkPathAccessImpl(filepath, write ? "write" : "read", /*decide_only=*/true,
                               program_access, op_name);
}

// Bundle 24 PR 2: the embedded interpreter reading its own runtime -- a file
// under one of its module-search roots (sys.path, sys.prefix, sys.base_prefix
// as the audit hook found them). The hook used to skip every check for such a
// read, so the operator's PYTHONPATH naming the project exempted the project's
// blocked files from Python (observed), and a root's raw-prefix match covered
// a sibling directory sharing its name's prefix (observed). The allowlists
// still do not apply: the sandbox refuses absolute paths at `standard`, and an
// allowed_paths list would otherwise refuse every import. A blocked entry does,
// except one that is a strict ancestor of the root -- `blocked_paths: ["/"]`
// beside an allowed `./data` is a shape real configs use, and it must not
// refuse the interpreter its own library. An entry naming the root itself
// still applies: a project root that is both blocked and on PYTHONPATH fails
// closed.
std::string GovernanceEngine::runtimeReadDenial(const std::string& filepath,
                                                const std::string& root) {
    auto canonical = [](const std::string& p) {
        std::string c;
        try {
            c = platform::realName(p);
        } catch (...) {
            c = p;
        }
        std::replace(c.begin(), c.end(), '\\', '/');
        while (c.size() > 1 && c.back() == '/') c.pop_back();
        return c;
    };
    const std::string canon_n = canonical(filepath);
    const std::string root_n = canonical(root);
    auto canonAndNorm = [this](const std::string& p) { return resolvePolicyPath(p); };
    // The blocked entries that apply: all but a strict ancestor of the root.
    auto applicable = [&](const std::vector<std::string>& blocked) {
        std::vector<std::string> kept;
        for (const auto& b : blocked) {
            std::string rb = canonAndNorm(b);
            while (rb.size() > 1 && rb.back() == '/') rb.pop_back();
            if (rb != root_n && pathPrefixMatch(root_n, rb)) continue;
            kept.push_back(b);
        }
        return kept;
    };

    // The deny side only. decidePathAccess() is not used for the verdict: under
    // LongestPrefixWins a non-empty allowlist answers NotAllowlisted before it
    // looks at a blocked entry, so a runtime read outside allowed_paths would
    // never meet one (the first version did exactly that: with allowed_paths
    // set, a blocked file under a module root read -- found by a surviving
    // mutant). The project's rule is decidePathAccess()'s own block step: an
    // equally or more specific allow entry is an exception inside a block.
    const auto& fs_paths = rules().capabilities.filesystem;
    const PathMatch allow_match = longestPathMatch(canon_n, fs_paths.allowed_paths, canonAndNorm);
    const PathMatch block_match =
        longestPathMatch(canon_n, applicable(fs_paths.blocked_paths), canonAndNorm);
    if (block_match.matched &&
        (!allow_match.matched || block_match.specificity >= allow_match.specificity))
        return "blocked by governance: " + filepath;

    // A role narrows the project policy deny-first: a block it names refuses.
    for (const auto& role : rules().agents) {
        if (role.name != effectiveAgentId()) continue;
        if (longestPathMatch(canon_n, applicable(role.blocked_paths), canonAndNorm).matched)
            return "blocked for this agent role: " + filepath;
        break;
    }
    return "";
}

std::string GovernanceEngine::checkPathAccessImpl(const std::string& filepath,
                                                  const std::string& mode,
                                                  bool decide_only,
                                                  bool program_access,
                                                  const std::string& op_name,
                                                  bool follow_final_symlink) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    platform::NamesOnce once;   // the file is held against every rule
    if (!decide_only) clearTrace();
    const std::string call_label = op_name.empty() ? ("file." + mode) : op_name;
    // Every refusal below goes through deny(): enforcing callers get enforce()
    // exactly as before; decide_only callers get the short reason instead.
    auto deny = [&](const std::string& rule, EnforcementLevel lvl,
                    const std::string& formatted, const std::string& reason) -> std::string {
        if (decide_only) return reason;
        return enforce(rule, lvl, formatted);
    };

    // Bound the input BEFORE realName() below, which is linear in the
    // path length (~26us/byte measured). Nothing upstream caps this: a path is
    // an ordinary runtime string, and even with string growth capped a 38MB
    // path is legal, costing ~17 minutes inside a HARD check — observed as a
    // hang with no verdict rather than a decision. Rejected here as a path
    // violation rather than passed through, so the run gets an audit record and
    // exit 3 instead of stalling.
    if (filepath.size() > naab::limits::MAX_GOVERNED_PATH_LENGTH) {
        return deny("capabilities.filesystem.path", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                fmt::format("Path length {} exceeds the maximum governed path length of {}",
                            filepath.size(), naab::limits::MAX_GOVERNED_PATH_LENGTH),
                "",
                "capabilities.filesystem",
                "A filesystem path this long cannot name a real file - POSIX allows 4096 bytes.\n"
                "This usually means a path was built by concatenation in a loop.",
                "let p = base\n  while i < 20 { p = p + p }\n  file.read(p)",
                "file.read(path.join(dir, name))"),
            "path exceeds the maximum governed length");
    }

    // Canonicalize path for consistent prefix matching
    // A relative target is made absolute against the PROCESS cwd first, because
    // that is what the OS resolves it against when the file is opened -- the
    // point of effect. weakly_canonical() alone, as it was, returned a relative path
    // unchanged when its first component does not exist yet, so a bare name
    // for a NEW file ("out.txt") stayed relative while every policy entry is
    // absolute, and no prefix ever matched. Both directions were wrong:
    // allowed_paths ["."] refused file.write("out.txt") (while "./out.txt"
    // passed), and the auto-protected govern.json.sig of an UNSIGNED project
    // -- blocked, but not yet on disk -- was writable as "govern.json.sig".
    // Policy ENTRIES stay project-relative (canonAndNorm below); this is the
    // target, which the program opens from its own cwd. platform::realName()
    // does both, and gives one file one name on a disk that takes several (A396).
    std::string canon;
    const auto own = project::packedData(filepath);
    if (own) {
        // An app's own data file. No function goes to the disk for it, so what
        // the person has under that name, a link that leads elsewhere above
        // all, says nothing about it: the rules judge the name.
        canon = project::oneCase(own->path);
    } else try {
        // For lstat-only operations (file.is_symlink) a link is judged by its
        // own name, in the folder it is really in (Finding 10c).
        canon = platform::realName(filepath, follow_final_symlink);
    } catch (const std::exception&) {
#ifdef _WIN32
        // Windows opens names this cannot tell apart, so none of them is let by.
        const std::string shown = naab::sanitizeTerminalText(filepath, /*escape_newlines=*/true);
        return deny("capabilities.filesystem.path", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Cannot tell which file this path names: " + shown,
                "",
                "capabilities.filesystem",
                "The project's rules are about files, and this name does not lead to one they can compare.\n"
                "Use the plain path of the file.",
                call_label + "(\"" + shown + "\", ...)",
                call_label + "(\"data/notes.txt\", ...)"),
            "cannot tell which file this path names: " + shown);
#else
        canon = filepath;
#endif
    }

    // Normalize path separators: replace backslashes with forward slashes so that
    // govern.json paths (which may use either separator) compare correctly on Windows.
    auto normSep = [](std::string p) {
        std::replace(p.begin(), p.end(), '\\', '/');
        return p;
    };
    const std::string canon_n = normSep(canon);

    // A32: the process environment file (/proc/<id>/environ) is an env-read
    // bypass. It hands a reader the whole environment block as file bytes, past
    // env_vars.blocked_read / read:false, which gate env.get() only -- measured
    // through file.read, io.read_file, env.load_dotenv and embedded Python's
    // open(). Refuse it here, the one decision point the stdlib readers and the
    // embedded-Python audit hook (pathPolicyDenial) both reach, whenever an
    // env-read restriction is in force. Subprocess languages do not reach this
    // gate (CONTRA-013) and stay the documented `elevated` limit. Scoped to a
    // read of the environ file: it only ever turns PASS into BLOCK, and only
    // when the operator has expressed an env-read restriction, so a project
    // with no env policy is unaffected. Writes are not a disclosure, so the
    // gate is read-only.
    if (mode != "write" && naab::governance::isProcessEnvironPath(canon_n)) {
        const auto& ev = rules().capabilities.env_vars;
        const bool env_restricted =
            !ev.read || !ev.blocked_read.empty() || !ev.allowed_read.empty();
        if (env_restricted) {
            return deny("capabilities.env_vars", EnforcementLevel::HARD,
                formatError(EnforcementLevel::HARD,
                    "Reading the process environment file is blocked by the env-var policy: " + filepath,
                    currentFunction().empty() ? std::string()
                                              : ("in function '" + currentFunction() + "'"),
                    "capabilities.env_vars",
                    "The project restricts environment reads.\n"
                    "This file exposes the whole environment, which the env-var policy withholds.\n"
                    "Read the variables you need with env.get(), which the policy governs.",
                    "file." + mode + "(\"" + filepath + "\", ...)",
                    "env.get(\"MY_VAR\")"),
                "process environment file blocked by env-var policy: " + filepath);
        }
    }

    // Guidance sources (docs/plan-live-guidance.md) are text the engine hands
    // to agents. If the governed program could write one, an agent's output
    // could become its own future instructions -- a self-instruction loop the
    // project owner ruled out. Refuse every program write to a declared
    // source, at this one decision point, so file/io and embedded Python's
    // open() are covered on both engines. A command or MCP source's program
    // and the files its arguments name count: they run with the operator's
    // authority, so rewriting one would run program-written code outside the
    // sandbox. Subprocess languages do not reach this gate (CONTRA-013); with
    // shell enabled that is the operator's grant.
    if (mode == "write" && isGuidanceSourcePath(canon_n)) {
        return deny("guidance.sources", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing a project guidance file is blocked: " + filepath,
                currentFunction().empty() ? std::string()
                                          : ("in function '" + currentFunction() + "'"),
                "guidance.sources",
                "The project's governance reads or runs this file to give its agents guidance.\n"
                "A governed program cannot change the guidance its agents receive.\n"
                "The operator edits this file outside the program; write your output to another file.",
                "file.write(\"" + filepath + "\", text)",
                "file.write(\"output/notes.md\", text)"),
            "guidance source is not writable by the program: " + filepath);
    }

    // A governance plugin is code the engine runs as the operator's governance
    // (A116): a program that could rewrite one would choose the checks its
    // next run is judged by -- observed before this (A192): with shell
    // disabled, file.write over the plugin and the next run executed the eval
    // the plugin refused. Every program write is refused here, the decision
    // point file/io and embedded Python's audit hook reach on both engines.
    // Reads stay allowed. Subprocess languages do not reach this gate
    // (CONTRA-013).
    if (mode == "write" && isGovernancePluginPath(canon_n)) {
        // Decision 25: also a helper a plugin read, a place its imports
        // looked, or a new .naab file in a plugin's folder.
        return deny("governance.plugin_files", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing a governance plugin is blocked: " + filepath,
                currentFunction().empty() ? std::string()
                                          : ("in function '" + currentFunction() + "'"),
                "governance.plugin_files",
                "The project's governance runs this file, or looks for its code here, to check the program.\n"
                "A governed program can read these files but cannot change or add them.\n"
                "The operator edits them outside the program; write your output to another file.",
                "file.write(\"" + filepath + "\", text)",
                "file.write(\"output/notes.txt\", text)"),
            "governance plugin is not writable by the program: " + filepath);
    }

    // A213: a project file whose text project_context turned into a rule (a
    // CLAUDE.md ban, an .eslintrc that switched no_console_log on). A program
    // that could rewrite or delete it would load fewer rules on its next run:
    // observed before this, import pickle refused, CLAUDE.md rewritten with
    // exit 0, then allowed. Reads stay allowed. Subprocess languages do not
    // reach this gate (CONTRA-013).
    if (mode == "write" && isProjectContextPath(canon_n)) {
        return deny("governance.project_context_files", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing a project instruction file is blocked: " + filepath,
                currentFunction().empty() ? std::string()
                                          : ("in function '" + currentFunction() + "'"),
                "governance.project_context_files",
                "The project's governance turned this file's text into rules the program runs under.\n"
                "A governed program can read this file but cannot change, move or delete it.\n"
                "The operator edits it outside the program; write your output to another file.",
                "file.write(\"" + filepath + "\", text)",
                "file.write(\"output/notes.md\", text)"),
            "project instruction file is not writable by the program: " + filepath);
    }

    // `app.files`: what naab-lang build packs into an app, where it cannot
    // change. Refused in the folder project too, so its author meets it before
    // the app does. Subprocess languages do not reach this gate (CONTRA-013).
    // "file.copy" names the file copied FROM, which the gate judges as a write
    // with the rest of the call and which is only read; the file copied TO comes
    // here without a name.
    if (mode == "write" && op_name != "file.copy" && (own || isAppDataPath(canon_n, op_name == "file.move"))) {
        return deny("app.files", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing a data file of the app is blocked: " + naab::sanitizeTerminalText(filepath, /*escape_newlines=*/true),
                currentFunction().empty() ? std::string()
                                          : ("in function '" + currentFunction() + "'"),
                "app.files",
                "The project lists this file, or its folder, as one that goes into the app.\n"
                "It is read only: a program can read it, and cannot change, move or delete it.\n"
                "Write your output to another file.",
                "file.write(\"data/prices.csv\", text)",
                "file.write(\"output/prices.csv\", text)"),
            "a data file of the app is read only: " + filepath);
    }

    // Governance evidence -- the telemetry output, the agent transcript, the
    // audit trail -- is written by the engine. A program that could write it
    // could erase or rewrite the record of its own run, so every program write
    // is refused here, the decision point file/io/log and embedded Python's
    // audit hook all reach on both engines. Reads stay allowed. Subprocess
    // languages do not reach this gate (CONTRA-013).
    if (mode == "write" && isEvidenceLogPath(canon_n)) {
        return deny("governance.evidence_files", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing a governance evidence file is blocked: " + filepath,
                currentFunction().empty() ? std::string()
                                          : ("in function '" + currentFunction() + "'"),
                "governance.evidence_files",
                "The engine records this run's governance evidence in this file.\n"
                "A governed program can read its telemetry, transcript and audit trail,\n"
                "but cannot change them. Write your own output to another file.",
                "file.append(\"" + filepath + "\", line)",
                "file.append(\"output/my-log.jsonl\", line)"),
            "governance evidence file is not writable by the program: " + filepath);
    }

    // The scoring calibration file and the governance baseline (A196) are
    // engine STATE: calibration weights replace the configured ones, so a
    // program that could write the file could zero the weight of its own
    // violations (A60); the baseline decides fail_on_regression, so rewriting
    // or deleting it hid a regression. Lowering a weight is the operator's
    // decision, made in this file outside the run; governance.calibrate() may
    // only raise one. Reads stay allowed. Subprocess languages do not reach
    // this gate (CONTRA-013).
    if (mode == "write" && isEngineStatePath(canon_n)) {
        return deny("governance.state_files", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing a governance state file is blocked: " + filepath,
                currentFunction().empty() ? std::string()
                                          : ("in function '" + currentFunction() + "'"),
                "governance.state_files",
                "The engine reads this file back to make its own decisions.\n"
                "A governed program can read this file but cannot change it.\n"
                "The operator changes it, outside the run.",
                "file.write(\"" + filepath + "\", text)",
                "file.write(\"output/notes.json\", text)"),
            "governance state file is not writable by the program: " + filepath);
    }

    // `.naab_cache/` is engine state the engine reads back: a planted entry
    // could stand in for a review that never ran (A169). Every program write
    const std::string safe_filepath = naab::sanitizeTerminalText(filepath, /*escape_newlines=*/true);
    const std::string safe_canon = naab::sanitizeTerminalText(canon_n, /*escape_newlines=*/true);

    // under it -- or to the directory itself -- is refused. Reads stay
    // allowed. Subprocess languages do not reach this gate (CONTRA-013).
    if (mode == "write" && isEngineStateDir(canon_n)) {
        return deny("governance.state_files", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing into the governance cache is blocked: " + safe_filepath,
                currentFunction().empty() ? std::string()
                                          : ("in function '" + currentFunction() + "'"),
                "governance.state_files",
                "The engine keeps the results of earlier reviews here and reads them back.\n"
                "A governed program can read the cache but cannot change it.\n"
                "Write your own output to another directory.",
                "file.write(\".naab_cache/x.json\", text)",
                "file.write(\"output/x.json\", text)"),
            "governance cache is not writable by the program: " + safe_filepath);
    }

    // Policy entries are resolved by resolvePolicyPath(), which the reload
    // ratchet also uses.
    auto canonAndNorm = [&](const std::string& p) {
        return own ? project::oneCase(resolvePolicyPath(p)) : resolvePolicyPath(p);
    };

    // Layers 1 and 2: the project path policy. Precedence lives in
    // decidePathAccess(), not here.
    const auto& fs_paths = rules().capabilities.filesystem;
    const PathVerdict project = decidePathAccess(
        canon_n, fs_paths.allowed_paths, fs_paths.blocked_paths,
        PathPrecedence::LongestPrefixWins, canonAndNorm);

    if (project.result == PathVerdict::Result::NotAllowlisted) {
        // V-GOV-025: Show resolved paths to help diagnose mismatches
        std::string resolved_list;
        std::string raw_list;
        for (const auto& ap : fs_paths.allowed_paths) {
            if (!resolved_list.empty()) { resolved_list += ", "; raw_list += ", "; }
            resolved_list += naab::sanitizeTerminalText(canonAndNorm(ap), /*escape_newlines=*/true);
            raw_list += naab::sanitizeTerminalText(ap, /*escape_newlines=*/true);
        }
        // Show first allowed path as example
        std::string example_path = fs_paths.allowed_paths.empty()
            ? "allowed/path/file.txt"
            : naab::sanitizeTerminalText(
                (std::filesystem::path(fs_paths.allowed_paths[0]) / "file.txt").generic_string(),
                /*escape_newlines=*/true);
        std::string help = "This path is not under any allowed directory.\n"
                           "Only paths under these directories are accessible: " + raw_list;
        if (!user_rules_folders_.empty()) {
            // An app started without a folder looks at the one it is in, and rules that
            // leave it one folder inside that refuse the first look.
            std::string theirs;
            for (const auto& p : user_rules_folders_)
                theirs += (theirs.empty() ? "" : ", ") + naab::sanitizeTerminalText(p, /*escape_newlines=*/true);
            const std::string app = std::filesystem::path(project::appFile()).filename().string();
            help += "\nYour own rules for this app allow only: " + theirs + "\n"
                    "If it works on a folder, name that one when you start it: " +
                    naab::sanitizeTerminalText(app, /*escape_newlines=*/true) + " " +
                    naab::sanitizeTerminalText(security::safe_fs::withoutEndSlash(user_rules_folders_[0]),
                                               /*escape_newlines=*/true);
        }
        return deny("capabilities.filesystem.path", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "File path not in allowed paths: " + safe_filepath,
                "Resolved to: " + safe_canon + "\n  Allowed (resolved): " + resolved_list,
                "capabilities.filesystem.allowed_paths",
                help,
                call_label + "(\"" + safe_filepath + "\", ...)",
                call_label + "(\"" + example_path + "\", ...)"),
            "not in allowed paths: " + safe_filepath);
    }

    if (project.result == PathVerdict::Result::Blocked) {
        // FAS phase 1 consumer: name the function that attempted it. Before the
        // attribution stack there was no way to say this -- RuntimeEvent carries
        // file and line and no function, and the refusal named a path with no
        // indication of which function owns the call.
        const std::string& fn_at = currentFunction();
        std::string where = fn_at.empty() ? std::string()
                                          : ("in function '" + fn_at + "'");
        const std::string safe_rule = naab::sanitizeTerminalText(project.rule, /*escape_newlines=*/true);
        return deny("capabilities.filesystem.path", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "File path blocked by governance: " + safe_filepath,
                where,
                "capabilities.filesystem.blocked_paths",
                "This path is under the blocked entry \"" + safe_rule + "\".\n"
                "It is blocked by the project's governance configuration.\n"
                "Use a path under an allowed directory (e.g., ./data or ./output).",
                call_label + "(\"" + safe_filepath + "\", ...)",
                call_label + "(\"./data/my_file.txt\", ...)"),
            "blocked by governance: " + safe_filepath);
    }

    // Layer 3+4: Agent role path restrictions
    for (const auto& role : rules().agents) {
        if (role.name == effectiveAgentId()) {
            // Same decision function, deny-first: a role narrows the project
            // policy and must never widen it.
            const PathVerdict overlay = decidePathAccess(
                canon_n, role.allowed_paths, role.blocked_paths,
                PathPrecedence::DenyWins, canonAndNorm);

            if (overlay.result == PathVerdict::Result::Blocked) {
                const std::string safe_orule = naab::sanitizeTerminalText(overlay.rule, /*escape_newlines=*/true);
                return deny("agent_role.path", EnforcementLevel::HARD,
                    formatError(EnforcementLevel::HARD,
                        "Agent '" + effectiveAgentId() + "' blocked from path: " + safe_filepath,
                        "",
                        "agents." + effectiveAgentId() + ".blocked_paths",
                        "This path is under the role's blocked entry \"" + safe_orule + "\".\n"
                        "Your agent role does not permit access to this path.\n"
                        "Use a path within your agent's allowed directories.",
                        call_label + "(\"" + safe_filepath + "\", ...)",
                        !role.allowed_paths.empty()
                            ? call_label + "(\"" + naab::sanitizeTerminalText(
                                (std::filesystem::path(role.allowed_paths[0]) / "my_file.txt").generic_string(),
                                /*escape_newlines=*/true) + "\", ...)"
                            : call_label + "(\"./data/my_file.txt\", ...)"),
                    "blocked for this agent role: " + safe_filepath);
            }
            if (overlay.result == PathVerdict::Result::NotAllowlisted) {
                return deny("agent_role.path", EnforcementLevel::HARD,
                    formatError(EnforcementLevel::HARD,
                        "Agent '" + effectiveAgentId() + "' not allowed to access: " + safe_filepath,
                        "",
                        "agents." + effectiveAgentId() + ".allowed_paths",
                        fmt::format("Your agent role restricts file access to: {}",
                            [&]() { std::string l; for (const auto& p : role.allowed_paths) {
                                if (!l.empty()) l += ", ";
                                l += naab::sanitizeTerminalText(p, /*escape_newlines=*/true);
                            } return l; }()),
                        call_label + "(\"" + safe_filepath + "\", ...)",
                        call_label + "(\"" + naab::sanitizeTerminalText(
                            (std::filesystem::path(role.allowed_paths[0]) / "my_file.txt").generic_string(),
                            /*escape_newlines=*/true) + "\", ...)"),
                    "not in this agent role's allowed paths: " + safe_filepath);
            }
            break;
        }
    }

    // Layer 5: the capability manifest (Bundle 11 PR 2). A program reads only
    // what its approved manifest lists under files.read and writes only what
    // it lists under files.write, entry by entry (a directory entry covers what
    // is under it). Same decision function, deny-first, like a role: the
    // manifest narrows the project policy above and never widens it. Not
    // applied to the engine's own reads of operator configuration
    // (program_access false: guidance sources).
    if (program_access && capabilityManifestActive()) {
        const auto& rm = *g_manifest;
        const auto& listed = (mode == "write") ? rm.write_abs : rm.read_abs;
        const auto identity = [](const std::string& p) { return p; };
        bool admitted = !listed.empty() &&
            decidePathAccess(canon_n, listed, {}, PathPrecedence::DenyWins, identity).result ==
                PathVerdict::Result::Allow;
        // Reading a module the manifest pins is approved by its `modules`
        // entry: the import reads it through this gate (A25), and
        // checkManifestModule() then checks the text it read.
        if (!admitted && mode != "write" && rm.modules_abs.count(canon_n)) admitted = true;
        if (!admitted) {
            const char* list_name = (mode == "write") ? "files.write" : "files.read";
            return deny("manifest.files", EnforcementLevel::HARD,
                formatError(EnforcementLevel::HARD,
                    "File not in this program's capability manifest: " + filepath,
                    "Resolved to: " + canon_n,
                    std::string("manifest.") + list_name,
                    std::string("The program's approved capability manifest does not list this path under ") +
                        list_name + ".\nThe person who approves the manifest adds it and signs it again.",
                    call_label + "(\"" + filepath + "\", ...)",
                    "use a path the manifest lists"),
                std::string("not in the capability manifest's ") + list_name + ": " + filepath);
        }
    }

    if (!decide_only) recordPass("capabilities.filesystem.path", EnforcementLevel::HARD);
    return "";
}

std::string GovernanceEngine::checkShellAllowed() {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();
    if (!rules().shell_allowed) {
        return enforce("capabilities.shell", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Shell execution is not allowed",
                "",
                "capabilities.shell = false",
                "Shell/bash polyglot blocks are disabled by governance\n"
                "Use NAAb stdlib or other allowed languages instead",
                "let result = <<shell\nls -la\n>>",
                "let files = file.list(\".\")"));
    }
    // V-GOV-020: Per-agent shell enforcement (defense-in-depth beyond applyAgentRole)
    for (const auto& role : rules().agents) {
        if (role.name == effectiveAgentId()) {
            if (role.shell_allowed_set && !role.shell_allowed) {
                return enforce("agent_role.shell", EnforcementLevel::HARD,
                    formatError(EnforcementLevel::HARD,
                        "Agent '" + effectiveAgentId() + "' is not allowed to execute shell blocks",
                        "",
                        "agents." + agent_id_ + ".shell_allowed = false",
                        "Your agent role does not permit shell execution.\n"
                        "Use NAAb stdlib or another allowed language instead.",
                        "let result = <<shell\nls -la\n>>",
                        "let files = file.list(\".\")  // NAAb stdlib"));
            }
            // Action matrix: check SHELL_EXEC
            if (!role.allowed_actions.empty()) {
                bool allowed = false;
                for (const auto& a : role.allowed_actions) {
                    if (a == "SHELL_EXEC") { allowed = true; break; }
                }
                if (!allowed) {
                    return enforce("agent_role.action_matrix", EnforcementLevel::HARD,
                        formatError(EnforcementLevel::HARD,
                            "Agent '" + agent_id_ + "' action matrix does not include SHELL_EXEC",
                            "",
                            "agents." + agent_id_ + ".allowed_actions",
                            "Your agent's allowed_actions list does not include SHELL_EXEC.\n"
                            "Add SHELL_EXEC to the allowed_actions list to permit shell execution.",
                            "let result = <<shell\nls -la\n>>",
                            "let files = file.list(\".\")  // NAAb stdlib"));
                }
            }
            break;
        }
    }
    // Tier 3: function-scope capabilities. Same helper as every other
    // gate -- composed by intersection over the call stack.
    {
        std::string ferr = checkFunctionCapability("SHELL_EXEC", "let result = <<shell\nls -la\n>>");
        if (!ferr.empty()) return ferr;
    }
    recordPass("capabilities.shell", EnforcementLevel::HARD);
    return "";
}

std::string GovernanceEngine::checkEnvVarRead(const std::string& var_name) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();
    reloadIfChanged();  // S-3 fix: pick up mid-run config changes before enforcement
    // Master switch: env_vars.read = false blocks all reads
    if (!rules().capabilities.env_vars.read) {
        return enforce("capabilities.env_vars.read", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Reading environment variables is disabled by policy",
                "",
                "capabilities.env_vars.read = false",
                "Environment variable reads are disabled by governance policy.\n"
                "Adjust your code to avoid reading environment variables.",
                "env.get(\"MY_VAR\")",
                "let value = config.get(\"my_var\")  // use config instead"));
    }
    // Per-agent action matrix: ENV_READ.
    // Without this the matrix could not express "may not read environment
    // variables" -- ENV_READ had zero occurrences in it, while env vars are the
    // primary credential-exfiltration surface. Placed after the global master
    // switch and before the per-variable lists, matching the NET_CONNECT shape
    // in checkNetworkAllowed: a role narrows the project policy, never widens
    // it, so an empty matrix means "role adds no restriction".
    for (const auto& role : rules().agents) {
        if (role.name == effectiveAgentId()) {
            // OPT-IN, and deliberately so. A matrix written before ENV_READ /
            // ENV_WRITE existed opted into an allowlist over a six-action
            // vocabulary; enforcing a seventh retroactively denies something
            // those configs never had the option to permit. Measured: every
            // shipped config using the matrix (living-script_v2's twelve roles)
            // lists no ENV_* action, so a non-opt-in version would break all of
            // them. Matches the shell_content_allowed convention -- a new field
            // must not change existing behaviour.
            //
            // The gate is "does this matrix mention env at all". Listing
            // ENV_WRITE but not ENV_READ therefore denies reads, which is how a
            // config expresses the restriction.
            bool matrix_governs_env = false;
            for (const auto& a : role.allowed_actions) {
                if (a == "ENV_READ" || a == "ENV_WRITE") { matrix_governs_env = true; break; }
            }
            if (matrix_governs_env) {
                bool allowed = false;
                for (const auto& a : role.allowed_actions) {
                    if (a == "ENV_READ") { allowed = true; break; }
                }
                if (!allowed) {
                    return enforce("agent_role.action_matrix", EnforcementLevel::HARD,
                        formatError(EnforcementLevel::HARD,
                            "Agent '" + effectiveAgentId() + "' action matrix does not include ENV_READ",
                            "",
                            "agents." + effectiveAgentId() + ".allowed_actions",
                            "Your agent's allowed_actions list does not include ENV_READ.\n"
                            "Add ENV_READ to the allowed_actions list to permit reading\n"
                            "environment variables.",
                            "env.get(\"" + var_name + "\")",
                            "let value = config.get(\"my_var\")  // use config instead"));
                }
            }
            break;
        }
    }

    // blocked_read (HARD) and allowed_read (SOFT allowlist): envListDenial()
    // in naab/env_policy.h, the rule the reload ratchet also applies.
    const auto read_denial = envListDenial(rules().capabilities.env_vars.blocked_read,
                                           rules().capabilities.env_vars.allowed_read, var_name);
    if (read_denial == EnvListDenial::Blocked) {
        return enforce("capabilities.env_vars.blocked_read", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Reading environment variable '" + var_name + "' is blocked by policy",
                "",
                "capabilities.env_vars.blocked_read",
                "This environment variable is blocked from being read by governance policy.\n"
                "Remove this env.get() call or use an alternative configuration source.",
                "env.get(\"" + var_name + "\")",
                "let value = config.get(\"safe_key\")"));
    }
    if (read_denial == EnvListDenial::NotAllowlisted) {
        return enforce("capabilities.env_vars.allowed_read", EnforcementLevel::SOFT,
            formatError(EnforcementLevel::SOFT,
                "Environment variable '" + var_name + "' is not in the allowed read list",
                "",
                "capabilities.env_vars.allowed_read",
                "Only specific environment variables are allowed for reading.\n"
                "Use a variable from the allowed list or adjust your approach.",
                "env.get(\"" + var_name + "\")",
                "env.get(\"HOME\")  // use an allowed variable"));
    }
    // Tier 3: function-scope capabilities. Same helper as every other
    // gate -- composed by intersection over the call stack.
    {
        std::string ferr = checkFunctionCapability("ENV_READ", "env.get(\"API_KEY\")");
        if (!ferr.empty()) return ferr;
    }
    recordPass("capabilities.env_vars.read", EnforcementLevel::HARD);
    return "";
}

std::string GovernanceEngine::checkEnvVarWrite(const std::string& var_name) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();
    reloadIfChanged();  // S-3 fix: pick up mid-run config changes before enforcement
    // Master switch: env_vars.write = false blocks all writes
    if (!rules().capabilities.env_vars.write) {
        return enforce("capabilities.env_vars.write", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing environment variables is disabled by policy",
                "",
                "capabilities.env_vars.write = false",
                "Environment variable writes are disabled by governance policy.\n"
                "Adjust your code to avoid modifying environment variables.",
                "env.set_var(\"MY_VAR\", value)",
                "config.set(\"my_var\", value)  // use config instead"));
    }
    // Per-agent action matrix: ENV_WRITE (see the ENV_READ note above).
    for (const auto& role : rules().agents) {
        if (role.name == effectiveAgentId()) {
            // OPT-IN, and deliberately so. A matrix written before ENV_READ /
            // ENV_WRITE existed opted into an allowlist over a six-action
            // vocabulary; enforcing a seventh retroactively denies something
            // those configs never had the option to permit. Measured: every
            // shipped config using the matrix (living-script_v2's twelve roles)
            // lists no ENV_* action, so a non-opt-in version would break all of
            // them. Matches the shell_content_allowed convention -- a new field
            // must not change existing behaviour.
            //
            // The gate is "does this matrix mention env at all". Listing
            // ENV_WRITE but not ENV_READ therefore denies reads, which is how a
            // config expresses the restriction.
            bool matrix_governs_env = false;
            for (const auto& a : role.allowed_actions) {
                if (a == "ENV_READ" || a == "ENV_WRITE") { matrix_governs_env = true; break; }
            }
            if (matrix_governs_env) {
                bool allowed = false;
                for (const auto& a : role.allowed_actions) {
                    if (a == "ENV_WRITE") { allowed = true; break; }
                }
                if (!allowed) {
                    return enforce("agent_role.action_matrix", EnforcementLevel::HARD,
                        formatError(EnforcementLevel::HARD,
                            "Agent '" + effectiveAgentId() + "' action matrix does not include ENV_WRITE",
                            "",
                            "agents." + effectiveAgentId() + ".allowed_actions",
                            "Your agent's allowed_actions list does not include ENV_WRITE.\n"
                            "Add ENV_WRITE to the allowed_actions list to permit setting\n"
                            "environment variables.",
                            "env.set_var(\"" + var_name + "\", value)",
                            "// pass the value as a function argument instead"));
                }
            }
            break;
        }
    }

    // blocked_write (HARD) and allowed_write (SOFT allowlist): envListDenial()
    // in naab/env_policy.h, the rule the reload ratchet also applies.
    const auto write_denial = envListDenial(rules().capabilities.env_vars.blocked_write,
                                            rules().capabilities.env_vars.allowed_write, var_name);
    if (write_denial == EnvListDenial::Blocked) {
        return enforce("capabilities.env_vars.blocked_write", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Writing environment variable '" + var_name + "' is blocked by policy",
                "",
                "capabilities.env_vars.blocked_write",
                "This environment variable is blocked from being written by governance policy.\n"
                "Remove this env.set_var() call or use an alternative configuration approach.",
                "env.set_var(\"" + var_name + "\", value)",
                "config.set(\"safe_key\", value)"));
    }
    if (write_denial == EnvListDenial::NotAllowlisted) {
        return enforce("capabilities.env_vars.allowed_write", EnforcementLevel::SOFT,
            formatError(EnforcementLevel::SOFT,
                "Environment variable '" + var_name + "' is not in the allowed write list",
                "",
                "capabilities.env_vars.allowed_write",
                "Only specific environment variables are allowed for writing.\n"
                "Use a variable from the allowed list or adjust your approach.",
                "env.set_var(\"" + var_name + "\", value)",
                "env.set_var(\"ALLOWED_VAR\", value)"));
    }
    // Tier 3: function-scope capabilities. Same helper as every other
    // gate -- composed by intersection over the call stack.
    {
        std::string ferr = checkFunctionCapability("ENV_WRITE", "env.set(\"API_KEY\", value)");
        if (!ferr.empty()) return ferr;
    }
    recordPass("capabilities.env_vars.write", EnforcementLevel::HARD);
    return "";
}

std::string GovernanceEngine::checkCallDepth(size_t current_depth, size_t engine_ceiling) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();
    const int configured = rules().max_call_depth;
    if (configured <= 0) return "";
    // A limit the engine cannot reach is applied at the engine's ceiling: the
    // call it can no longer hold is refused under this rule. Before, a VM call
    // past its 1024 frames raised the engine's own "Stack overflow", which a
    // NAAb try caught, and the configured limit never fired (A8).
    const bool capped = engine_ceiling > 0 &&
                        static_cast<size_t>(configured) > engine_ceiling;
    const size_t limit = capped ? engine_ceiling : static_cast<size_t>(configured);
    if (current_depth > limit) {
        std::string what = capped
            ? fmt::format("Call depth {} exceeds the engine's limit of {} "
                          "(the configured limit, {}, is higher than this engine can hold)",
                          current_depth, limit, configured)
            : fmt::format("Call depth {} exceeds limit of {}", current_depth, configured);
        return enforce("limits.call_depth", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                what,
                "",
                fmt::format("limits.call_depth = {}", configured),
                "Function call depth exceeded — likely infinite recursion.\n"
                "Add a base case to recursive functions, or convert to iterative logic.",
                "fn count(n) { return count(n + 1) }  // no base case",
                "fn count(n) {\n    if n >= 100 { return n }\n    return count(n + 1)\n}"));
    }
    return "";
}

std::string GovernanceEngine::checkArraySize(size_t size) {
    clearTrace();
    if (rules().max_array_size > 0 &&
        size > static_cast<size_t>(rules().max_array_size)) {
        return enforce("limits.array_size", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                fmt::format("Array size {} exceeds limit of {}",
                    size, rules().max_array_size),
                "",
                fmt::format("limits.array_size = {}", rules().max_array_size),
                "Array exceeds maximum element count — process data in batches.\n"
                "Split large collections into smaller chunks for processing.",
                "let all = range(0, 1000000)  // million-element array",
                "for batch in 0..10 {\n    let chunk = load_batch(batch, 1000)\n    process(chunk)\n}"));
    }
    return "";
}

std::string GovernanceEngine::checkPolyglotOutput(const std::string& output) {
    clearTrace();
    if (rules().polyglot_output == "json") {
        // Try to parse as JSON
        try {
            (void)nlohmann::json::parse(output);
        } catch (...) {
            return enforce("restrictions.polyglot_output", EnforcementLevel::HARD,
                formatError(EnforcementLevel::HARD,
                    "Polyglot block must return valid JSON",
                    "",
                    "restrictions.polyglot_output = \"json\"",
                    "All polyglot blocks must return valid JSON output\n"
                    "Use json.dumps() or JSON.stringify() to format output",
                    "print(\"hello world\")",
                    "import json\nprint(json.dumps({\"message\": \"hello world\"}))"));
        }
    }
    return "";
}

std::string GovernanceEngine::checkDangerousCall(
    const std::string& language, const std::string& code, int line) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    clearTrace();

    if (!rules().restrict_dangerous_calls) return "";

    for (const auto& pattern : DANGEROUS_PATTERNS_DB) {
        // Check if pattern applies to this language
        if (pattern.language != "any" && pattern.language != language) continue;

        try {
            // Matched without case: PHP's function names are case-insensitive
            // (`SYSTEM(...)` runs), and an alias spelled in another case
            // (`const FUNCTION = Function; FUNCTION(...)`) is refused. A match spelled
            // exactly as the language's reserved word is that keyword, not the
            // call, and the search goes on past it: `function (` is never the
            // Function() constructor, and a reserved word cannot name an alias
            // of it (A91). #47 made checkCodeInjection's API names
            // case-sensitive instead, which would let the alias spellings
            // through here.
            naab::rx::regex re(pattern.pattern, naab::rx::regex::icase);
            std::string found;
            bool hit = false;
            for (naab::rx::sregex_iterator it(code.begin(), code.end(), re), end;
                 it != end; ++it) {
                std::string m = (*it)[0].str();
                if (!pattern.keyword.empty() &&
                    m.compare(0, pattern.keyword.size(), pattern.keyword) == 0) continue;
                found = std::move(m);
                hit = true;
                break;
            }
            if (hit) {
                std::string location = line > 0
                    ? fmt::format("line {}: {} block", line, language)
                    : fmt::format("{} block", language);

                // FIX 29: Include matched text for easier debugging
                std::string matched_text = found;
                if (matched_text.size() > 60) matched_text = matched_text.substr(0, 60) + "...";

                return enforce("restrictions.dangerous_calls",
                    rules().dangerous_calls_level,
                    formatError(rules().dangerous_calls_level,
                        fmt::format("Dangerous pattern in {} block: {}",
                            language, pattern.description),
                        location,
                        fmt::format("restrictions.dangerous_calls = \"{}\"",
                            levelToString(rules().dangerous_calls_level)),
                        fmt::format("{}\n  Matched: \"{}\"\n{}",
                            pattern.description, matched_text,
                            pattern.safe_alternative),
                        "", ""));
            }
        } catch (const std::regex_error&) {
            // Skip invalid patterns silently
        }
    }

    // restrictions.dangerous_calls.blocklist_extra: names the operator adds to
    // the built-in patterns, in any language, matched as literal text the way
    // banned_functions is. Parsed since bcf647a0 and read by nothing (A175).
    for (const auto& extra : rules().restrictions.dangerous_calls.blocklist_extra) {
        if (extra.empty()) continue;
        bool hit = false;
        try {
            hit = literalEntryMatches(code, extra, language);
        } catch (const std::regex_error&) {
            fprintf(stderr, "[governance] Warning: regex pattern failed for a dangerous-call entry\n");
        }
        if (!hit) continue;
        const auto level = rules().dangerous_calls_level;
        return enforce("restrictions.dangerous_calls", level,
            formatError(level,
                fmt::format("Dangerous call in {} block: \"{}\"", language, extra),
                line > 0 ? fmt::format("line {}: {} block", line, language)
                         : fmt::format("{} block", language),
                "restrictions.dangerous_calls.blocklist_extra",
                "This call is on the project's list of dangerous calls.", "", ""));
    }

    recordPass("restrictions.dangerous_calls", rules().dangerous_calls_level);
    return "";
}

struct CompiledSecretPattern {
    size_t pat_idx;
    naab::rx::regex re;
    SecretRuleMeta meta;
};

// SECRET_PATTERNS is constant — compile once. This runs on every agent
// prompt, response, and tool argument, so per-call compilation is the
// hottest regex cost on the agent path. Shared by checkSecrets() and the
// decide-only secretFinding(), so both make the same decision.
static const std::vector<CompiledSecretPattern>& compiledSecretPatterns() {
    static const std::vector<CompiledSecretPattern> compiled = [] {
        std::vector<CompiledSecretPattern> out;
        const size_t n = std::min(SECRET_PATTERNS.size(), SECRET_RULE_META.size());
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            try {
                const auto flags = SECRET_RULE_META[i].case_sensitive
                    ? naab::rx::regex::ECMAScript
                    : naab::rx::regex::icase;
                out.push_back(CompiledSecretPattern{
                    i,
                    naab::rx::regex(SECRET_PATTERNS[i].pattern, flags),
                    SECRET_RULE_META[i]
                });
            } catch (const std::regex_error& e) {
                fprintf(stderr, "[governance] Warning: regex pattern failed in checkSecrets: %s\n",
                        e.what());
            }
        }
        return out;
    }();
    return compiled;
}

static std::string toLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

static bool startsWithSv(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

static bool endsWithSv(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

static bool isPlaceholderSecretValue(std::string_view val) {
    if (val.empty()) return true;
    if (val.front() == '<' || val.front() == '$') return true;
    const std::string low = toLowerAscii(val);
    static const char* const kPrefixes[] = {
        "your", "sk-your", "xxx", "changeme", "example", "placeholder", "redacted",
        "not_configured", "not-configured", "notconfigured", "unconfigured",
        "required_input", "required_", "dummy", "sample", "fake_",
        "replace_me", "replace-me", "insert_", "enter_", "set_me",
        "todo_", "fixme_", "test_pass", "***", "..."
    };
    for (const char* p : kPrefixes) {
        if (startsWithSv(low, p)) return true;
    }
    static const char* const kExact[] = {
        "required", "invalid", "none", "null", "empty", "unset", "default",
        "undefined", "unknown", "password", "secret", "token", "api_key",
        "apikey", "test_password", "test_secret", "test_token",
        "stub-key", "not-a-key", "no_secrets"
    };
    for (const char* e : kExact) {
        if (low == e) return true;
    }
    // Pure repeated single character (e.g. "********", "00000000")
    bool all_same = true;
    for (size_t i = 1; i < val.size(); ++i) {
        if (val[i] != val[0]) { all_same = false; break; }
    }
    if (all_same) return true;
    return false;
}

static bool isCodeOrPathSecretValue(std::string_view val) {
    if (val.empty()) return true;
    if (val.front() == '/' || val.front() == '~' ||
        startsWithSv(val, "./") || startsWithSv(val, "../")) return true;
    if (val.find("://") != std::string_view::npos) return true;
    const std::string low = toLowerAscii(val);
    static const char* const kCodePrefixes[] = {
        "os.", "sys.", "env.", "self.", "this.", "cls.", "process.",
        "config.", "cfg.", "settings.", "args.", "params.", "req.",
        "res.", "ctx.", "props.", "state.", "std.", "file.", "path.",
        "json.", "string.", "agent.", "db.", "app.", "client.", "user."
    };
    for (const char* p : kCodePrefixes) {
        if (startsWithSv(low, p)) return true;
    }
    static const char* const kFileExts[] = {
        ".json", ".yaml", ".yml", ".toml", ".txt", ".md", ".pem", ".crt",
        ".key", ".env", ".py", ".js", ".ts", ".naab", ".go", ".rs", ".cpp", ".h"
    };
    for (const char* ext : kFileExts) {
        if (endsWithSv(low, ext)) return true;
    }
    return false;
}

// The exceptions of the Kept* rules (D1), and no others.
static bool isApprovedPlaceholder(std::string_view val) {
    if (val.empty() || val.front() == '<' || val.front() == '$' || val.front() == '*') return true;
    const std::string low = toLowerAscii(val);
    for (const char* p : {"your", "xxx", "changeme", "example", "placeholder", "redacted",
                          "not_configured", "required_input"}) {
        if (startsWithSv(low, p)) return true;
    }
    return false;
}

// `error_password = "Invalid password provided"`: the NAME says it is a message.
// The value never does: a password can be several words, and those stay refused.
// Only the word right before it counts: `errors_db_password` holds a password.
static bool isMessageName(std::string_view name) {
    std::string low = toLowerAscii(name);
    while (!low.empty() && (low.back() == '_' || low.back() == '-')) low.pop_back();
    for (const char* w : {"error", "err", "message", "msg", "label", "prompt", "hint"}) {
        if (endsWithSv(low, w)) return true;
    }
    return false;
}

// `password: hashedPassword,`: a name in code (A421, the owner's decision of 2027-01-01).
// Letters and `_` only, and the last word, standing on its own, says what the name
// holds. So SuperMonkey, trustno_one and credentials.password stay refused.
static bool isNameInCode(const std::string& val) {
    for (unsigned char c : val)
        if (!std::isalpha(c) && c != '_') return false;
    const std::string low = toLowerAscii(val);
    for (std::string_view w : {"password", "passwd", "secret", "token", "key"}) {
        if (val.size() <= w.size() || !endsWithSv(low, w)) continue;
        const std::string before = val.substr(0, val.size() - w.size());
        if (before.find_first_not_of('_') == std::string::npos) continue;
        if (before.back() == '_' || (std::islower(static_cast<unsigned char>(before.back())) &&
                                     std::isupper(static_cast<unsigned char>(val[before.size()])))) return true;
    }
    return false;
}

// "my blue dog runs fast", and not "Enter your password", "the key of the store" or
// "could not be read.": three words or more in small letters, none of them one that a
// program says to its user.
static bool isPhrase(const std::string& val) {
    static const std::set<std::string> spoken{
        "a", "an", "and", "are", "at", "be", "by", "cannot", "could", "does", "enter", "field", "for", "forgot", "from",
        "has", "if", "in", "incorrect", "invalid", "is", "it", "key", "login", "must", "new", "no", "not", "of", "on",
        "or", "please", "required", "reset", "secret", "should", "that", "the", "this", "to", "token", "too", "used",
        "user", "username", "was", "when", "will", "with", "without", "wrong", "you", "your"};
    // "introduce tu nueva clave" (A430, the owner's decision of 2027-01-02): a word that asks
    // for it and the word for a password, in the languages the rules know, and no digit.
    static const std::set<std::string> asks{
        "introduce", "introduzca", "ingresa", "ingrese", "escribe", "escriba", "repite", "repita", "confirma", "confirme", "elige",
        "eingeben", "wiederholen", "entrez", "saisissez", "confirmez", "digite", "insira", "informe",
        "inserisci", "ripeti", "conferma", "scegli", "voer", "herhaal", "bevestig", "kies", "podaj", "wpisz"};
    static const std::set<std::string> asked_for{"clave", "contrasena", "kennwort", "senha", "chiave", "parola", "wachtwoord", "haslo"};
    std::istringstream in(val);
    size_t words = 0;
    bool asks_for_it = false, names_it = false;
    for (std::string w; in >> w; ++words) {
        asks_for_it = asks_for_it || asks.count(w) > 0;
        names_it = names_it || asked_for.count(w) > 0;
        for (unsigned char c : w)
            if (!std::islower(c) && !std::isdigit(c)) return false;
        if (spoken.count(w) || w.find("pass") != std::string::npos) return false;
    }
    if (asks_for_it && names_it && val.find_first_of("0123456789") == std::string::npos) return false;
    return words >= 3;
}

static bool hasLetterAndDigit(std::string_view val) {
    return std::any_of(val.begin(), val.end(), [](unsigned char c) { return std::isdigit(c) != 0; }) &&
           std::any_of(val.begin(), val.end(), [](unsigned char c) { return std::isalpha(c) != 0; });
}

// scheme://user:pass@localhost (or user:password), with a port and a name at most: the
// address that guides show (A430, the owner's decisions of 2027-01-02). `uri` is all up to
// the next space, so nothing after it but what closes a sentence or a call.
static bool isExampleAddress(const std::string& uri) {
    static const naab::rx::regex shown(
        "[a-z+]{5,12}://user:pass(?:word)?@localhost(?::[0-9]{1,5})?(?:/[A-Za-z0-9_-]{0,40})?[\"'`)\\],.;>}]{0,6}");
    return naab::rx::regex_match(uri, shown);
}

// "The token is sent as Bearer in the header", "Bearer token", "Bearer authentication"
// (A430, the owner's decisions of 2027-01-02): "as" before it and an ordinary word after it,
// or one of six words that name the thing, not in the header itself; no value given to it;
// and nothing near them that looks generated, which might be the token.
static bool isBearerInText(const std::string& text, size_t at, size_t after, std::string word) {
    static const std::set<std::string> ordinary{
        "a", "after", "and", "at", "auth", "authentication", "authorization", "because", "before", "by", "credentials", "for",
        "from", "header", "headers", "if", "in", "inside", "instead", "is", "not", "on", "only", "or", "over", "scheme", "so",
        "that", "then", "through", "to", "token", "tokens", "under", "via", "when", "where", "which", "while", "with", "within",
        "without"};
    static const std::set<std::string> thing{"auth", "authentication", "authorization", "scheme", "token", "tokens"};
    if (!word.empty() && word.back() == '.') word.pop_back();
    const auto before = [&](size_t n) { n = std::min(at, n); return text.substr(at - n, n); };
    static const naab::rx::regex as("(?:^|[^A-Za-z0-9_])[Aa]s\\s+(?:(?:a|the)\\s+)?[\"'`*]{0,2}$");
    if (!ordinary.count(word) || !naab::rx::regex_search(before(16), as)) {
        if (!word.empty()) word[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(word[0])));
        // `Authorization: Bearer token`, `setHeader("Authorization", "Bearer token")`
        static const naab::rx::regex header("[Aa][Uu][Tt][Hh][A-Za-z_-]{0,20}[\"'`)\\]]{0,3}\\s{0,4}[:=,>]{1,2}\\s{0,8}[\"'`]{0,2}$");
        if (!thing.count(word) || naab::rx::regex_search(before(48), header)) return false;
    }
    // `Bearer token: x`: one word up to the end of the line, or one with a digit in it
    static const naab::rx::regex given("^[\"'`*]{0,3}[ \\t]{0,4}[:=][ \\t]{0,8}[\"'`]?(?:[^\\s\"'`]{1,200}[\"'`.,;]{0,3}[ \\t]{0,8}(?:[\\r\\n]|$)|[^\\s\"'`]{0,200}[0-9])");
    if (naab::rx::regex_search(text.substr(after, 240), given)) return false;
    constexpr size_t kNear = 300;
    const auto in_run = [&](size_t i) {
        return std::isalnum(static_cast<unsigned char>(text[i])) || (text[i] && std::strchr("-._~+/=", text[i]));
    };
    const size_t end = std::min(text.size(), at + kNear);
    size_t i = at - std::min(at, kNear);
    while (i > 0 && i + 2 * kNear > at && in_run(i - 1)) --i;      // not from the middle of one
    while (i < end) {
        size_t n = i;
        while (n < text.size() && in_run(n)) ++n;
        const std::string_view run = std::string_view(text).substr(i, n - i);
        const auto upper = std::count_if(run.begin(), run.end(), [](unsigned char c) { return std::isupper(c) != 0; });
        const auto lower = std::count_if(run.begin(), run.end(), [](unsigned char c) { return std::islower(c) != 0; });
        if (run.size() >= 12 && !startsWithSv(run, "//") && (hasLetterAndDigit(run) || (upper >= 3 && lower >= 3))) return false;
        i = n + 1;
    }
    return true;
}

// The value a rule found: the last of its groups that took part.
static std::string lastGroup(const naab::rx::smatch& match) {
    for (size_t i = match.size(); i-- > 1;)
        if (match[i].matched) return match[i].str();
    return "";
}

static bool decodeBase64Ascii(std::string_view in, std::string& decoded, size_t shortest = 24);

// What may follow a value written without quotes; anything else makes it code.
static bool endsAsValue(const std::string& text, size_t end) {
    return end >= text.size() || std::strchr(" \t\r\n\"'#,;", text[end]) != nullptr;
}

// first_pass, "second pass", renderPass: a step of a compiler, a video or a picture. `at` is
// where "pass" begins. Only words that are no name of an account: root_pass is a password.
static bool isAStepOfWork(const std::string& text, size_t at) {
    static const std::set<std::string> steps{
        "first", "second", "third", "two", "single", "multi", "render", "sub", "shadow", "depth", "color", "forward",
        "backward", "deferred", "compute", "geometry", "bloom", "blur", "compile", "compiler", "optimization", "analysis"};
    while (at > 0 && std::strchr("_- ", text[at - 1])) --at;
    size_t from = at;
    while (from > 0 && std::isalpha(static_cast<unsigned char>(text[from - 1]))) --from;
    return steps.count(toLowerAscii(std::string_view(text).substr(from, at - from))) > 0;
}

static bool acceptSecretMatch(const CompiledSecretPattern& rule,
                              const std::string& text,
                              const naab::rx::smatch& match) {
    switch (rule.meta.filter) {
        case SecretFilter::None:
            return true;

        case SecretFilter::ConnUri: {
            const std::string pass = match.size() > 1 ? match[1].str() : "";
            if (pass.empty() || isExampleAddress(match[0].str())) return false;
            if (pass.front() == '<' || pass.front() == '$') return false;
            const std::string low = toLowerAscii(pass);
            if (startsWithSv(low, "your") || startsWithSv(low, "placeholder") ||
                startsWithSv(low, "changeme") || startsWithSv(low, "example") ||
                startsWithSv(low, "redacted") || startsWithSv(low, "xxx")) {
                return false;
            }
            return true;
        }

        case SecretFilter::Bearer: {
            const std::string tok = match.size() > 1 ? match[1].str() : "";
            if (tok.size() < 12) return false;
            if (isPlaceholderSecretValue(tok)) return false;
            const std::string low = toLowerAscii(tok);
            if (low.find("-token-") != std::string::npos ||
                low.find("_token_") != std::string::npos ||
                endsWithSv(low, "-here") || endsWithSv(low, "_here") ||
                endsWithSv(low, "-token") || endsWithSv(low, "_token")) {
                return false;
            }
            // Short 12..15 char bearer tokens must include digits/symbols, not plain prose
            if (tok.size() < 16) {
                bool has_digit = false;
                for (unsigned char c : tok) {
                    if (std::isdigit(c)) { has_digit = true; break; }
                }
                if (!has_digit) return false;
            }
            return true;
        }

        case SecretFilter::Basic: {
            // "Basic authentication" is two words; a credential is "user:password".
            std::string pair;
            if (!decodeBase64Ascii(match[1].str(), pair, 8)) return false;
            const size_t colon = pair.find(':');
            if (colon == std::string::npos) return false;
            const std::string pass = pair.substr(colon + 1);
            if (pair == "Aladdin:open sesame") return false;   // the example of RFC 7617
            return pass.size() >= 4 && toLowerAscii(pass) != "pass" && !isPlaceholderSecretValue(pass);
        }

        case SecretFilter::PwdAssign: {
            const bool quoted = match[1].matched || match[2].matched;
            const std::string val = match[1].matched ? match[1].str() : match[2].matched ? match[2].str() : match[3].str();
            const bool digit = std::any_of(val.begin(), val.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
            const size_t slash = val.find_first_of("/\\");
            if (!quoted && (!digit || !endsAsValue(text, static_cast<size_t>(match.position(0) + match.length(0)))))
                return false;                                        // a name in code
            if (val.find_first_of(" \t") != std::string::npos) return false;
            if (slash != std::string::npos && (!digit || (slash == 2 && val[1] == ':'))) return false;   // a folder
            return !isPlaceholderSecretValue(val) && !isCodeOrPathSecretValue(val);
        }

        case SecretFilter::QuotedAssign: {
            std::string val;
            if (match.size() > 1 && match[1].matched) val = match[1].str();
            else if (match.size() > 2 && match[2].matched) val = match[2].str();
            if (val.empty()) return false;
            // Reject multi-word English sentences / error messages containing whitespace
            for (unsigned char c : val) {
                if (c == ' ' || c == '\t') return false;
            }
            if (isPlaceholderSecretValue(val)) return false;
            if (isCodeOrPathSecretValue(val)) return false;
            return true;
        }

        case SecretFilter::UnquotedAssign: {
            if (match.size() < 4) return false;
            const size_t start = static_cast<size_t>(match.position(0));
            const size_t end = start + static_cast<size_t>(match.length(0));
            if (start > 0) {
                const unsigned char prev = static_cast<unsigned char>(text[start - 1]);
                if (std::isalnum(prev) || prev == '_' ||
                    prev == '?' || prev == '&' || prev == ':') {
                    return false;
                }
            }
            if (!endsAsValue(text, end)) return false;
            const std::string val = match[3].str();
            if (isNameInCode(val)) return false;
            if (isPlaceholderSecretValue(val)) return false;
            if (isCodeOrPathSecretValue(val)) return false;
            return true;
        }

        case SecretFilter::MacroAssign:
            return match.size() > 1 && !isApprovedPlaceholder(match[1].str());

        case SecretFilter::PhraseAssign: {
            const std::string val = lastGroup(match);
            if (val.find_first_of(" \t") != std::string::npos) return !isMessageName(match[1].str()) && isPhrase(val);
            return !isPlaceholderSecretValue(val) && !isCodeOrPathSecretValue(val);
        }

        case SecretFilter::ShortAssign: {
            const std::string val = lastGroup(match);
            // Not a number, and not what something else fills in: %s1, {p1}, :p12, @p12, ?1.
            if (!hasLetterAndDigit(val) || startsWithSv(toLowerAscii(val), "0x") || std::strchr("$<%{:@?&*", val[0])) return false;
            if (match[3].matched && !endsAsValue(text, static_cast<size_t>(match.position(0) + match.length(0)))) return false;
            return !isPlaceholderSecretValue(val) && !isCodeOrPathSecretValue(val);
        }

        case SecretFilter::GivenValue: {
            const std::string val = lastGroup(match);
            return hasLetterAndDigit(val) && !std::strchr("-$<%{", val[0]) && !isPlaceholderSecretValue(val) &&
                   !isCodeOrPathSecretValue(val);
        }

        case SecretFilter::GivenPair: {
            const std::string pass = lastGroup(match);
            return !std::strchr("$<%{", pass[0]) && toLowerAscii(pass) != "pass" && !isPlaceholderSecretValue(pass);
        }

        case SecretFilter::Generated:
            return !isPlaceholderSecretValue(lastGroup(match));

        case SecretFilter::MarkedAssign: {
            const std::string val = lastGroup(match);
            if (isPlaceholderSecretValue(val) || isCodeOrPathSecretValue(val)) return false;
            // In quotes it is a value, as without the marks. Between backticks or bare it may
            // be the name of a type or a word about it: `string`, `varchar(255)`, base64-encoded.
            if (match[1].matched || match[2].matched)
                return val.find_first_of(" \t") == std::string::npos && (val.size() >= 8 || hasLetterAndDigit(val));
            return hasLetterAndDigit(val) && !std::strchr("-$<%{", val[0]);
        }

        case SecretFilter::PassAssign: {
            // smtp_pass, smtpPass and pass; not bypass, compass or BYPASS.
            const std::string before = match[1].str(), word = match[2].str(), val = lastGroup(match);
            if (!before.empty() && std::isalpha(static_cast<unsigned char>(before.back())) &&
                !(std::islower(static_cast<unsigned char>(before.back())) && word[0] == 'P')) return false;
            if (isAStepOfWork(text, static_cast<size_t>(match.position(2)))) return false;
            if (match[5].matched) {
                // "--- PASS: TestParse/5" in the output of tests, and "# pass: #1" in YAML.
                const bool says_passed = before.find_first_not_of('-') == std::string::npos && word == "PASS" &&
                                         match[0].str().find('=') == std::string::npos;
                if (says_passed || std::strchr("#:", val[0]) ||
                    !endsAsValue(text, static_cast<size_t>(match.position(0) + match.length(0)))) return false;
            }
            return hasLetterAndDigit(val) && !std::strchr("-$<%{", val[0]) && !startsWithSv(toLowerAscii(val), "0x") &&
                   !isPlaceholderSecretValue(val) && !isCodeOrPathSecretValue(val);
        }

        case SecretFilter::NamedValue: {
            const std::string name = match[1].str(), val = lastGroup(match);
            // A reference, a template or a mark of YAML; the name of a file; a word for none.
            if (std::strchr("$<%{:@?&*!|>", val[0]) || isPlaceholderSecretValue(val) || isCodeOrPathSecretValue(val)) return false;
            if (val.find_first_of(" \t") != std::string::npos) return isPhrase(val);
            if (match[4].matched) {
                // `value: form.password1,` is code; a value of YAML ends its line.
                size_t end = static_cast<size_t>(match.position(0) + match.length(0));
                while (end < text.size() && (text[end] == ' ' || text[end] == '\t')) ++end;
                const bool ends_its_line = end >= text.size() || std::strchr("\r\n#", text[end]);
                if (isNameInCode(val) || (!ends_its_line && val.find('.') != std::string::npos)) return false;
            }
            if (hasLetterAndDigit(val))
                return val.size() >= 8 || toLowerAscii(name).find("pass") != std::string::npos || endsWithSv(toLowerAscii(name), "pwd");
            // Letters alone, for the name of a variable: DB_PASSWORD, not the key "password" of a form.
            static const std::set<std::string> no_value{"disabled", "automatic", "generated", "optional"};
            return val.size() >= 8 && std::none_of(name.begin(), name.end(), [](unsigned char c) { return std::islower(c) != 0; }) &&
                   std::any_of(val.begin(), val.end(), [](unsigned char c) { return std::isalpha(c) != 0; }) &&
                   !no_value.count(toLowerAscii(val));
        }

        case SecretFilter::KeptUri: {
            // Exceptions: the example address, and no password in it. One is
            // `user:password@` before the path.
            const std::string uri = match[0].str();
            if (isExampleAddress(uri)) return false;
            const size_t from = uri.find("://") + 3;
            const std::string host = uri.substr(from, uri.find('/', from) - from);
            const size_t at = host.rfind('@');
            // A password may hold a '/', so an '@' later on counts as well.
            if (at == std::string::npos) return uri.find('@', from) != std::string::npos;
            const size_t colon = host.find(':');
            return colon != std::string::npos && colon < at &&
                   !isApprovedPlaceholder(host.substr(colon + 1, at - colon - 1));
        }

        case SecretFilter::KeptJwt: {
            // Exception: a stub, short and with nothing in one of its three
            // parts. An unsigned token has an empty third part and is a token.
            const std::string jwt = match[0].str();
            if (jwt.size() >= 24) return true;
            const size_t a = jwt.find('.'), b = jwt.find('.', a + 1);
            return a > 3 && b > a + 1 && b + 1 < jwt.size();
        }

        case SecretFilter::KeptBearer: {
            return !isApprovedPlaceholder(match[1].str()) &&
                   !isBearerInText(text, static_cast<size_t>(match.position(0)),
                                   static_cast<size_t>(match.position(0) + match.length(0)), match[1].str());
        }

        case SecretFilter::KeptQuoted:
            if (isApprovedPlaceholder(match[2].str())) return false;
            return !(isMessageName(match[1].str()) && match[2].str().find(' ') != std::string::npos);

        case SecretFilter::KeptUnquoted: {
            const size_t start = static_cast<size_t>(match.position(0));
            const size_t end = start + static_cast<size_t>(match.length(0));
            // Exception: ?token= and &token= in a URL, for a value that is a
            // word (?token=refresh_flow). A generated one has digits. Then the
            // ends the value always had to have.
            if (start > 0) {
                const unsigned char prev = static_cast<unsigned char>(text[start - 1]);
                if (std::isalnum(prev) || prev == '_') return false;
                const std::string val = match[2].str();
                if ((prev == '?' || prev == '&') &&
                    std::none_of(val.begin(), val.end(), [](unsigned char c) { return std::isdigit(c) != 0; }))
                    return false;
            }
            if (end < text.size()) {
                const char next = text[end];
                if (!std::isspace(static_cast<unsigned char>(next)) && next != '"' && next != '\'') return false;
            }
            return !isApprovedPlaceholder(match[2].str());
        }
    }
    return true;
}

struct SecretHit {
    bool found = false;
    std::string description;
    std::string matched;
    size_t offset = 0;
};

static SecretHit scanPatternsOnText(const std::string& text, bool strong_only) {
    SecretHit hit;
    for (const auto& rule : compiledSecretPatterns()) {
        if (strong_only && !rule.meta.strong_encoded) continue;
        try {
            if (rule.meta.filter == SecretFilter::None) {
                naab::rx::smatch match;
                if (naab::rx::regex_search(text, match, rule.re)) {
                    hit.found = true;
                    hit.description = SECRET_PATTERNS[rule.pat_idx].description;
                    hit.matched = match[0].str();
                    hit.offset = static_cast<size_t>(match.position(0));
                    return hit;
                }
            } else {
                for (naab::rx::sregex_iterator it(text.begin(), text.end(), rule.re), end;
                     it != end; ++it) {
                    if (acceptSecretMatch(rule, text, *it)) {
                        hit.found = true;
                        hit.description = SECRET_PATTERNS[rule.pat_idx].description;
                        hit.matched = (*it)[0].str();
                        hit.offset = static_cast<size_t>(it->position(0));
                        return hit;
                    }
                }
            }
        } catch (const std::regex_error&) {
        }
    }
    return hit;
}

// Linear-time de-split view: joins backslash line-continuations and adjacent /
// '+'-concatenated string literals so keys split across two lines are caught.
// `joins`: where in `out` text was left out, and where it goes on in `raw`.
static bool buildDesplitView(const std::string& raw, std::string& out,
                             std::vector<std::pair<size_t, size_t>>& joins) {
    constexpr size_t kMaxDesplitBytes = 512 * 1024;
    const size_t n = std::min(raw.size(), kMaxDesplitBytes);
    bool changed = false;
    out.clear();
    out.reserve(n);
    size_t i = 0;
    while (i < n) {
        // 1. Backslash line continuation: \ followed by \r?\n and horizontal whitespace
        if (raw[i] == '\\' && i + 1 < n && (raw[i + 1] == '\n' ||
            (raw[i + 1] == '\r' && i + 2 < n && raw[i + 2] == '\n'))) {
            changed = true;
            i += (raw[i + 1] == '\r') ? 3 : 2;
            while (i < n && (raw[i] == ' ' || raw[i] == '\t')) ++i;
            joins.emplace_back(out.size(), i);
            continue;
        }
        // 2. Preserve escaped quotes inside string literals
        if (raw[i] == '\\' && i + 1 < n && (raw[i + 1] == '"' || raw[i + 1] == '\'')) {
            out.push_back(raw[i]);
            out.push_back(raw[i + 1]);
            i += 2;
            continue;
        }
        // 3. Adjacent or '+'-concatenated string literals:
        //    "part1" + "part2", "part1"\n  "part2", 'part1' + 'part2'
        if (raw[i] == '"' || raw[i] == '\'') {
            const char q = raw[i];
            size_t j = i + 1;
            while (j < n && (raw[j] == ' ' || raw[j] == '\t')) ++j;
            bool saw_op_or_nl = false;
            if (j < n && raw[j] == '+') {
                saw_op_or_nl = true;
                ++j;
                while (j < n && (raw[j] == ' ' || raw[j] == '\t')) ++j;
            }
            if (j < n && (raw[j] == '\r' || raw[j] == '\n')) {
                saw_op_or_nl = true;
                while (j < n && (raw[j] == '\r' || raw[j] == '\n' ||
                                 raw[j] == ' ' || raw[j] == '\t')) ++j;
            }
            if (j < n && raw[j] == '+' && !saw_op_or_nl) {
                saw_op_or_nl = true;
                ++j;
                while (j < n && (raw[j] == ' ' || raw[j] == '\t' ||
                                 raw[j] == '\r' || raw[j] == '\n')) ++j;
            }
            const bool adjacent_literal =
                (j == i + 1 && j < n && raw[j] == q && i > 0 &&
                 std::isalnum(static_cast<unsigned char>(raw[i - 1])));
            if (j < n && raw[j] == q && (saw_op_or_nl || adjacent_literal)) {
                changed = true;
                i = j + 1;
                joins.emplace_back(out.size(), i);
                continue;
            }
        }
        out.push_back(raw[i]);
        ++i;
    }
    return changed;
}

static int b64Val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static bool decodeBase64Ascii(std::string_view in, std::string& decoded, size_t shortest) {
    if (in.size() < shortest || in.size() > 512 || (in.size() % 4) == 1) return false;
    decoded.clear();
    decoded.reserve((in.size() * 3) / 4);
    int val = 0;
    int valb = -8;
    bool saw_pad = false;
    for (unsigned char c : in) {
        if (c == '=') { saw_pad = true; continue; }
        if (saw_pad) return false;
        const int d = b64Val(c);
        if (d < 0) return false;
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            decoded.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    if (decoded.size() < shortest / 4 * 3 - 2) return false;
    size_t printable = 0;
    for (unsigned char c : decoded) {
        if ((c >= 0x20 && c <= 0x7e) || c == '\n' || c == '\r' || c == '\t') ++printable;
    }
    return printable * 10 >= decoded.size() * 9;
}

static int hexVal(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decodeHexAscii(std::string_view in, std::string& decoded) {
    if (in.size() < 32 || in.size() > 512 || (in.size() % 2) != 0) return false;
    decoded.clear();
    decoded.reserve(in.size() / 2);
    for (size_t i = 0; i < in.size(); i += 2) {
        const int hi = hexVal(static_cast<unsigned char>(in[i]));
        const int lo = hexVal(static_cast<unsigned char>(in[i + 1]));
        if (hi < 0 || lo < 0) return false;
        const unsigned char b = static_cast<unsigned char>((hi << 4) | lo);
        if (!((b >= 0x20 && b <= 0x7e) || b == '\n' || b == '\r' || b == '\t')) return false;
        decoded.push_back(static_cast<char>(b));
    }
    return decoded.size() >= 16;
}

static SecretHit scanEncodedSecrets(const std::string& raw) {
    constexpr size_t kMaxEncodedScanBytes = 512 * 1024;
    constexpr int kMaxDecodeCandidates = 64;
    const size_t n = std::min(raw.size(), kMaxEncodedScanBytes);
    int b64_tried = 0;
    int hex_tried = 0;
    std::string decoded;
    size_t i = 0;
    while (i < n && (b64_tried < kMaxDecodeCandidates || hex_tried < kMaxDecodeCandidates)) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        const bool is_b64 = std::isalnum(c) || c == '+' || c == '/' || c == '=' || c == '-' || c == '_';
        if (!is_b64) { ++i; continue; }
        const size_t start = i;
        bool all_hex = true;
        bool has_upper = false;
        bool has_lower = false;
        bool has_digit = false;
        bool has_underscore = false;
        while (i < n) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (!(std::isalnum(ch) || ch == '+' || ch == '/' || ch == '=' || ch == '-' || ch == '_')) break;
            if (hexVal(ch) < 0) all_hex = false;
            if (ch >= 'A' && ch <= 'Z') has_upper = true;
            if (ch >= 'a' && ch <= 'z') has_lower = true;
            if (ch >= '0' && ch <= '9') has_digit = true;
            if (ch == '_') has_underscore = true;
            ++i;
        }
        const size_t len = i - start;
        if (len < 24 || len > 512) continue;
        const std::string_view tok(raw.data() + start, len);

        if (all_hex && len >= 32 && (len % 2) == 0 && hex_tried < kMaxDecodeCandidates) {
            ++hex_tried;
            if (decodeHexAscii(tok, decoded)) {
                SecretHit hit = scanPatternsOnText(decoded, /*strong_only=*/true);
                if (hit.found) {
                    hit.description += " (hex-encoded)";
                    hit.matched = std::string(tok);
                    hit.offset = start;
                    return hit;
                }
            }
            continue;
        }
        // Skip plain snake_case identifiers or uniform-case words before trying Base64
        if (has_underscore && !has_digit) continue;
        if (!has_upper && !has_digit) continue;
        if (b64_tried < kMaxDecodeCandidates) {
            ++b64_tried;
            if (decodeBase64Ascii(tok, decoded)) {
                SecretHit hit = scanPatternsOnText(decoded, /*strong_only=*/true);
                if (hit.found) {
                    hit.description += " (base64-encoded)";
                    hit.matched = std::string(tok);
                    hit.offset = start;
                    return hit;
                }
            }
        }
    }
    return {};
}

// A key put together from two messages. Only the rules for a provider's own key
// are asked: `password=""` at the end of one message and a word at the start of
// the next are an assignment to anyone who joins them, and no secret. A key is
// generated, so it has digits; `sk-learn` and a long name in the next message
// do not make one. A PEM header has none and needs none.
static bool isJoinedKey(const SecretHit& hit) {
    if (!hit.found) return false;
    if (hit.description == "Private Key" || hit.description == "Connection String") return true;
    return std::count_if(hit.matched.begin(), hit.matched.end(),
                         [](unsigned char c) { return std::isdigit(c) != 0; }) >= 3;
}

static SecretHit findFirstSecret(const std::string& text) {
    SecretHit hit = scanPatternsOnText(text, /*strong_only=*/false);
    if (hit.found) return hit;

    std::string desplit;
    std::vector<std::pair<size_t, size_t>> joins;
    if (buildDesplitView(text, desplit, joins)) {
        hit = scanPatternsOnText(desplit, /*strong_only=*/false);
        if (hit.found) {
            const auto after = std::upper_bound(joins.begin(), joins.end(), hit.offset,
                [](size_t at, const auto& join) { return at < join.first; });
            if (after != joins.begin()) hit.offset += std::prev(after)->second - std::prev(after)->first;
            return hit;
        }
    }

    hit = scanEncodedSecrets(text);
    if (hit.found || text.find('\0') == std::string::npos) return hit;
    // A file in UTF-16, which some Windows programs write, has a NUL beside each letter of
    // English. A model reads through them, and no rule did (A428).
    hit = findFirstSecret(naab::text::withoutNuls(text));
    if (hit.found) hit.offset = naab::text::whereWithNuls(text, hit.offset);
    return hit;
}

// The description of the first secret checkModelOutputSecrets() would act on,
// or "". Never enforces and records nothing: for a model's text that is
// WITHHELD rather than blocked (naab-gov explain's reply, the governance voice,
// agent review's findings and guide). Same switch as checkModelOutputSecrets():
// on unless the config sets no_secrets false.
std::string GovernanceEngine::modelOutputSecretFinding(const std::string& text) const {
    if (!rules().scansModelOutputForSecrets()) return "";
    return firstSecretPattern(text);
}

std::string GovernanceEngine::secretFinding(const std::string& text) const {
    if (!rules().no_secrets) return "";
    return firstSecretPattern(text);
}

bool GovernanceEngine::keyAcrossMessages(const std::string& before, const std::string& after) const {
    const SecretHit hit = scanPatternsOnText(before + after, /*strong_only=*/true);
    if (isJoinedKey(hit) && hit.offset < before.size() &&
        hit.offset + hit.matched.size() > before.size()) return true;
    const std::string one = naab::text::withoutNuls(before), two = naab::text::withoutNuls(after);
    return one.size() + two.size() < before.size() + after.size() && keyAcrossMessages(one, two);
}

std::string GovernanceEngine::firstSecretPattern(const std::string& text) const {
    const SecretHit hit = findFirstSecret(text);
    return hit.found ? hit.description : "";
}

int GovernanceEngine::matchLine(int line, const std::string& code, size_t offset,
                                bool code_starts_at_line) {
    if (line <= 0 || !code_starts_at_line) return line;
    const size_t end = std::min(offset, code.size());
    return line + static_cast<int>(std::count(code.begin(), code.begin() + end, '\n'));
}

std::string GovernanceEngine::checkModelOutputSecrets(const std::string& text) {
    if (!rules().scansModelOutputForSecrets()) return "";
    // Bounded like the static entry points: a model reply is chosen by the
    // governed side too (A89).
    return boundedScan(checkFile(), checkLine(), [&] { return scanSecrets(text, 0, false); });
}

std::string GovernanceEngine::checkSecrets(
    const std::string& code, int line, bool code_starts_at_line) {
    if (!rules().no_secrets) { clearTrace(); return ""; }
    return scanSecrets(code, line, code_starts_at_line);
}

std::string GovernanceEngine::scanSecrets(
    const std::string& code, int line, bool code_starts_at_line) {
    clearTrace();

    const SecretHit hit = findFirstSecret(code);
    if (hit.found) {
        const std::string& matched = hit.matched;
        // Mask the secret (show first 4, mask middle, show last 4)
        std::string masked;
        if (matched.size() > 10) {
            masked = matched.substr(0, 4) +
                     std::string(matched.size() - 8, '*') +
                     matched.substr(matched.size() - 4);
        } else {
            masked = std::string(matched.size(), '*');
        }

        // A rule may take the end of the line before with it.
        size_t from = hit.offset;
        while (from < code.size() && (code[from] == '\n' || code[from] == '\r' || code[from] == '\0')) ++from;
        const int at = matchLine(line, code, from, code_starts_at_line);
        std::string location = line > 0
            ? fmt::format("line {}: {}", at, masked)
            : masked;
        // A text that is not the program's source, such as a message to a model, has no
        // line there. Which of its own it is tells a program that put it together what
        // to take out.
        if (line == 0 && code.find('\n') != std::string::npos)
            location += fmt::format(" (line {} of this text)", matchLine(1, code, from, true));
        // Recorded where it is printed: reports and SARIF read the
        // check context, which names `line` (A76(b)).
        std::optional<ScopedCheckContext> at_ctx;
        if (code_starts_at_line && line > 0) at_ctx.emplace(checkFile(), at);

        return enforce("code_quality.no_secrets",
            rules().no_secrets_level,
            formatError(rules().no_secrets_level,
                fmt::format("Secret detected: {}", hit.description),
                location,
                fmt::format("code_quality.no_secrets = \"{}\"",
                    levelToString(rules().no_secrets_level)),
                "Never hardcode secrets in source code\n"
                "Use environment variables instead",
                fmt::format("{} = \"{}\"",
                    hit.description, masked),
                "import os\n"
                "key = os.environ[\"YOUR_KEY_NAME\"]\n\n"
                "  In NAAb:\n"
                "    let key = env.get_var(\"YOUR_KEY_NAME\")"));
    }

    recordPass("code_quality.no_secrets", rules().no_secrets_level);
    return "";
}

std::string GovernanceEngine::checkPlaceholders(
    const std::string& code, int line, bool code_starts_at_line) {
    clearTrace();

    if (!rules().no_placeholders) return "";

    // The markers searched: the built-in table, then each entry of
    // code_quality.no_placeholders.custom_markers (A321: parsed and read by
    // nothing before). A custom marker is literal text -- its regex
    // metacharacters are escaped -- matched case-insensitively like the
    // built-in ones, with a word boundary at each end that is a letter, digit
    // or `_` (a built-in marker is all word characters, so this is the
    // built-in rule too). The list only ADDS markers: it cannot remove one.
    struct Marker { std::string core; std::string label; };
    std::vector<Marker> searched;
    for (const auto& p : PLACEHOLDER_PATTERNS_DB) searched.push_back({p, p});
    for (const auto& m : rules().code_quality.no_placeholders.custom_markers) {
        if (m.empty()) continue;
        std::string escaped;
        for (char c : m) {
            if (std::string("\\^$.|?*+()[]{}").find(c) != std::string::npos) escaped += '\\';
            escaped += c;
        }
        searched.push_back({escaped, m});
    }
    auto word_char = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };

    for (const auto& marker : searched) {
        const std::string& placeholder = marker.core;   // regex text
        // Case-insensitive word boundary search
        try {
            const std::string pattern = (word_char(marker.label.front()) ? "\\b" : "") + placeholder +
                                        (word_char(marker.label.back()) ? "\\b" : "");
            naab::rx::regex re(pattern, naab::rx::regex::icase);
            naab::rx::smatch match;
            if (naab::rx::regex_search(code, match, re)) {
                // Find the line containing the match
                std::string matched_line;
                auto offset = static_cast<int>(match.position());
                // Walk raw bytes to find the line containing the match offset
                // (handles \n, \r\n, and \r without including \r in matched_line)
                int line_start = 0;
                for (int ci = 0; ci <= offset && ci < static_cast<int>(code.size()); ci++) {
                    if (code[ci] == '\n') line_start = ci + 1;
                }
                int line_end = offset;
                while (line_end < static_cast<int>(code.size()) && code[line_end] != '\n' && code[line_end] != '\r') {
                    line_end++;
                }
                if (line_start < static_cast<int>(code.size())) {
                    matched_line = code.substr(line_start, line_end - line_start);
                }

                // Trim the matched line
                size_t start = matched_line.find_first_not_of(" \t");
                if (start != std::string::npos) {
                    matched_line = matched_line.substr(start);
                }

                // Skip false positives: match arms (e.g. "Draft => ...") and
                // enum declarations (e.g. "Draft,") — these are identifiers, not placeholders
                {
                    naab::rx::regex arm_pat("\\b" + placeholder + "\\s*=>",
                                      naab::rx::regex::icase);
                    naab::rx::regex enum_pat("^\\s*" + placeholder + "\\s*[,}]",
                                        naab::rx::regex::icase);
                    if (naab::rx::regex_search(matched_line, arm_pat) ||
                        naab::rx::regex_search(matched_line, enum_pat)) {
                        continue;  // Not a real placeholder — skip
                    }
                }
                if (matched_line.size() > 80) {
                    matched_line = matched_line.substr(0, 80) + "...";
                }

                const int at = matchLine(line, code, static_cast<size_t>(offset),
                                         code_starts_at_line);
                std::string location = line > 0
                    ? fmt::format("line {}: {}", at, matched_line)
                    : matched_line;
                std::optional<ScopedCheckContext> at_ctx;  // as checkSecrets()
                if (code_starts_at_line && line > 0) at_ctx.emplace(checkFile(), at);

                return enforce("code_quality.no_placeholders",
                    rules().no_placeholders_level,
                    formatError(rules().no_placeholders_level,
                        fmt::format("Placeholder \"{}\" found in code", marker.label),
                        location,
                        fmt::format("code_quality.no_placeholders = \"{}\"",
                            levelToString(rules().no_placeholders_level)),
                        "Code must be complete — no placeholder markers allowed.\n"
                        "Implement the actual functionality instead of deferring.\n"
                        "The most common fix: delete the comment and write real logic.",
                        "// TODO: implement validation\nfn validate(x) { return true }",
                        "fn validate(x) {\n    if type(x) != \"string\" { return false }\n    return x.length() > 0\n}"));
            }
        } catch (const std::regex_error& re) {
            fprintf(stderr, "[governance] Warning: regex pattern failed in checkPlaceholders: %s\n", re.what());
        }
    }

    recordPass("code_quality.no_placeholders", rules().no_placeholders_level);
    return "";
}

std::string GovernanceEngine::checkHardcodedResults(
    const std::string& code, int line, const std::string* text_with_strings) {
    clearTrace();

    if (!rules().no_hardcoded_results) return "";

    // U-014: the two sub-checks the template and init have always written.
    {
        const std::string& text = text_with_strings ? *text_with_strings : code;
        const auto& hr = rules().code_quality.no_hardcoded_results;
        std::string found, what;
        if (hr.check_dict_status_fields && returnsConstantSuccessDict(text, found))
            what = "a constant success status (the same answer whatever the input)";
        else if (hr.check_perfect_scores && setsPerfectScore(text, found))
            what = "a perfect score set as a constant";
        if (!what.empty()) {
            if (found.size() > 60) found = found.substr(0, 60) + "...";
            while (!found.empty() && (found.back() == '\n' || found.back() == '\r')) found.pop_back();
            std::string location = line > 0 ? fmt::format("line {}: {}", line, found) : found;
            return enforce("code_quality.no_hardcoded_results",
                rules().no_hardcoded_results_level,
                formatError(rules().no_hardcoded_results_level,
                    fmt::format("Hardcoded result: {}", what),
                    location,
                    fmt::format("code_quality.no_hardcoded_results = \"{}\"",
                        levelToString(rules().no_hardcoded_results_level)),
                    "A result must come from the work the code does\n"
                    "Compute the status or score from the input instead",
                    "def check(data):\n    return {\"status\": \"success\", \"score\": 100}",
                    "def check(data):\n"
                    "    errors = validate(data)\n"
                    "    return {\"status\": \"success\" if not errors else \"failed\",\n"
                    "            \"score\": 100 * (1 - len(errors) / max(len(data), 1))}"));
        }
    }

    for (const auto& pattern : HARDCODED_RESULT_PATTERNS_DB) {
        try {
            naab::rx::regex re(pattern.pattern, naab::rx::regex::icase);
            naab::rx::smatch match;
            if (naab::rx::regex_search(code, match, re)) {
                std::string matched = match[0].str();
                if (matched.size() > 60) {
                    matched = matched.substr(0, 60) + "...";
                }

                std::string location = line > 0
                    ? fmt::format("line {}: {}", line, matched)
                    : matched;

                return enforce("code_quality.no_hardcoded_results",
                    rules().no_hardcoded_results_level,
                    formatError(rules().no_hardcoded_results_level,
                        fmt::format("Hardcoded result: {}", pattern.description),
                        location,
                        fmt::format("code_quality.no_hardcoded_results = \"{}\"",
                            levelToString(rules().no_hardcoded_results_level)),
                        "Code must contain real logic, not hardcoded return values\n"
                        "Implement actual validation/processing instead",
                        "def validate(data):\n    return True  # for now",
                        "def validate(data):\n"
                        "    if not isinstance(data, dict):\n"
                        "        return False\n"
                        "    return \"name\" in data and \"value\" in data"));
            }
        } catch (const std::regex_error& re) {
            fprintf(stderr, "[governance] Warning: regex pattern failed in checkHardcodedResults: %s\n", re.what());
        }
    }

    recordPass("code_quality.no_hardcoded_results",
        rules().no_hardcoded_results_level);
    return "";
}

// ============================================================================
// Advisory Output Control
// ============================================================================

void GovernanceEngine::emitAdvisory(const std::string& msg) {
    // V-CONC-009: mutex-guard advisory counters for batch+tools edge case
    {
        std::lock_guard<std::mutex> lock(results_mutex_);
        int max = rules().output.max_advisories;
        if (max > 0 && advisory_count_ >= max) {
            advisory_suppressed_++;
            return;
        }
        advisory_count_++;
    }
    // Print outside lock to avoid holding mutex during I/O
    naab::safePrint(stderr, "{}\n", msg);
}

void GovernanceEngine::scoreUnconsumedValidations() {
    if (!rules().context_drift.enabled) return;
    for (const auto& r : drift_analyzer_.scoreUnconsumedValidationsAtExit()) {
        // A finding, not enforce(): the run is over, and an advisory that
        // escalated to HARD here would throw from an exit path -- possibly from
        // inside main()'s own error handler. A failed check result is what the
        // report, the summary and quality_gate count.
        std::string who = r.config_name.empty()
            ? "handle " + std::to_string(r.handle_id)
            : "'" + r.config_name + "' (handle " + std::to_string(r.handle_id) + ")";
        {
            std::lock_guard<std::mutex> lock(results_mutex_);
            const bool s24 = r.signal == SIG_CLAIM_VALIDATION;
            pushCheckResultLocked({s24 ? "context_drift.claim_validation"
                                       : "context_drift.validation_outcome",
                EnforcementLevel::ADVISORY,
                false,
                s24 ? fmt::format("A failed validation for agent {} contradicted the success its "
                                  "last reply claimed; recorded after its last turn, so it was "
                                  "scored at the end of the run: coherence {:.4f} -> {:.4f}",
                                  who, r.coherence_before, r.coherence_after)
                    : fmt::format("A failed validation for agent {} was recorded after its last turn, "
                                  "so it was scored at the end of the run: coherence {:.4f} -> {:.4f}",
                                  who, r.coherence_before, r.coherence_after),
                "context_drift", "medium", 0, "<agent:" + r.config_name + ">", {}, {}});
            capCheckResultsLocked();
        }
        if (rules().telemetry_output.enabled) {
            writeAgentTelemetry("VALIDATION_SCORED_AT_EXIT", {
                {"signal",           ContextDriftAnalyzer::signalName(r.signal)},
                {"handle_id",        std::to_string(r.handle_id)},
                {"config_name",      r.config_name},
                {"coherence_before", fmt::format("{:.4f}", r.coherence_before)},
                {"coherence_after",  fmt::format("{:.4f}", r.coherence_after)},
                {"penalty",          fmt::format("{:.4f}", r.penalty)},
            });
        }
        fprintf(stderr, "[governance] %s for agent %s was recorded after "
                        "its last turn; scored at exit (coherence %.4f -> %.4f)\n",
                r.signal == SIG_CLAIM_VALIDATION
                    ? "A claim of success contradicted by a failed validation"
                    : "Validation failure",
                who.c_str(), r.coherence_before, r.coherence_after);
    }
}

void GovernanceEngine::flushGroupedAdvisories() {
    flushHeldLimitNotices();  // a run that ends before the history is read
    scoreUnconsumedValidations();
    // Advice on how the program is written is for its author, who sees it when the
    // project runs as a folder. An app's user cannot act on it.
    if (project::inApp()) {
        dup_call_summary_.clear();
        ptc_functions_.clear();
    }
    // 1. Grouped duplicate call warnings
    if (!dup_call_summary_.empty()) {
        std::string msg = "[ADVISORY] Duplicate calls (store results in variables):";
        int shown = 0;
        for (const auto& [call, entries] : dup_call_summary_) {
            if (shown >= rules().code_quality.duplicate_calls.max_entries) {
                msg += fmt::format("\n  ... and {} more unique calls",
                    static_cast<int>(dup_call_summary_.size()) - shown);
                break;
            }
            // Build compact location list
            std::string locs;
            for (size_t i = 0; i < entries.size() && i < 3; i++) {
                if (i > 0) locs += ", ";
                locs += fmt::format("{}:{}", entries[i].function_name, entries[i].line);
            }
            if (entries.size() > 3) {
                locs += fmt::format(", +{} more", entries.size() - 3);
            }
            msg += fmt::format("\n  {}  — {}x in: {}", call, entries[0].count, locs);
            shown++;
        }
        emitAdvisory(msg);
    }

    // 2. Grouped polyglot try/catch warnings
    if (!ptc_functions_.empty()) {
        std::string msg = "[ADVISORY] Polyglot blocks without try/catch:";
        int shown = 0;
        for (const auto& [name, line] : ptc_functions_) {
            if (shown >= rules().code_quality.polyglot_try_catch.max_entries) {
                msg += fmt::format(", +{} more",
                    static_cast<int>(ptc_functions_.size()) - shown);
                break;
            }
            msg += (shown == 0 ? " " : ", ") + fmt::format("{}:{}", name, line);
            shown++;
        }
        msg += "\n  Wrap polyglot blocks in try/catch for graceful error handling.";
        emitAdvisory(msg);
    }

    // 3. Undeclared function effects (F4)
    //
    // The per-occurrence advisory in enforce() prints its detail once per RULE
    // NAME, and every undeclared effect in a program shares one rule name. So
    // the first site printed its remedy and every later site was silent --
    // measured at three violating functions, one reported. That turned the
    // bootstrap pass into one-finding-per-run. This summary is the accumulating
    // half: one run, every site, every declaration to add.
    if (!undeclared_effects_.empty()) {
        std::string msg = "[ADVISORY] Undeclared function effects ("
            + std::to_string(undeclared_effects_.size()) + "):";
        // Group by the ENTRY that must be edited, not by the function that
        // attempted the call: under intersection the narrowing declaration is
        // often a caller, so grouping by frame would hand the operator a list
        // of edits to files that change nothing.
        std::map<std::string, std::set<std::string>> by_entry;
        for (const auto& ue : undeclared_effects_) {
            msg += "\n  " + ue.frame + " needs " + ue.action
                 + " (declared on \"" + ue.entry + "\")";
            by_entry[ue.entry].insert(ue.action);
        }
        msg += "\n\n  To permit these, add to capabilities.functions:";
        for (const auto& [entry, acts] : by_entry) {
            std::string quoted;
            // Union of what the entry ALREADY permits with what was attempted --
            // printing only the missing actions would tell the operator to
            // replace the list and silently drop the permissions already there.
            std::set<std::string> all(acts.begin(), acts.end());
            auto ei = rules().capabilities.functions.find(entry);
            // A "main" entry proposed for the top level starts from what the
            // top level has now: "default"'s actions (A186).
            if (ei == rules().capabilities.functions.end() && entry == "main")
                ei = rules().capabilities.functions.find("default");
            if (ei != rules().capabilities.functions.end()) {
                for (const auto& a : ei->second.allowed_actions) all.insert(a);
            }
            for (const auto& a : all) {
                if (!quoted.empty()) quoted += ", ";
                quoted += "\"" + a + "\"";
            }
            msg += "\n    \"" + entry + "\": { \"allowed_actions\": ["
                 + quoted + "] }";
        }
        emitAdvisory(msg);
    }

    // 4. Suppression summary
    if (advisory_suppressed_ > 0 && rules().output.advisory_summary) {
        naab::safePrint(stderr, "[ADVISORY] ... and {} more advisories suppressed "
                   "(increase output.max_advisories to see all)\n", advisory_suppressed_);
    }

    // Reset — under mutex to avoid race with enforce() in agent.batch() workers
    {
        std::lock_guard<std::mutex> lock(results_mutex_);
        dup_call_summary_.clear();
        ptc_functions_.clear();
        undeclared_effects_.clear();
        undeclared_effects_seen_.clear();
        emitted_advisories_.clear();
        advisory_sites_.clear();
        advisory_count_ = 0;
        advisory_suppressed_ = 0;
    }
    // Pipeline shapes (Bundle 23 PR 2): how this run's shape runs ended.
    // Counts only -- which field held what is telemetry's (hashes) and the
    // result's.
    {
        std::map<std::string, std::map<std::string, int>> runs;
        {
            std::lock_guard<std::mutex> lock(shape_runs_mutex_);
            runs.swap(shape_runs_);
        }
        for (const auto& [shape, by_status] : runs) {
            int total = 0;
            std::string parts;
            for (const auto& [st, n] : by_status) {
                total += n;
                if (!parts.empty()) parts += ", ";
                parts += fmt::format("{} {}", n, st);
            }
            naab::safePrint(stderr, "-- Shape {}: {} run{} ({}) --\n", shape, total,
                       total == 1 ? "" : "s", parts);
        }
    }
    // Live guidance: what reached agents this run, at the end like an error
    // message's help. Every exit path calls this function; prints once.
    try { printGuidanceSummary(); } catch (...) {}
}

void GovernanceEngine::noteShapeRun(const std::string& shape, const std::string& status) {
    std::lock_guard<std::mutex> lock(shape_runs_mutex_);
    ++shape_runs_[shape][status.empty() ? std::string("unfinished") : status];
}

// ============================================================================
// Execution Summary
// ============================================================================

// A172/A174/A39(c): every closing line counts results by what happened to the
// action, so the summary, the dashboard and the PASS line cannot disagree. An
// overridden refusal ran; it used to be counted "blocked" beside a PASS line
// reporting "0 violations".
namespace {
struct DispositionCounts {
    int passed = 0, warned = 0, overridden = 0, approved = 0, audit_only = 0, refused = 0;
    int nonPassing() const { return warned + overridden + approved + audit_only + refused; }
    // A193: results the cap evicted are still results of the run.
    DispositionCounts& add(const DispositionTally& t) {
        passed += static_cast<int>(t.passed);
        warned += static_cast<int>(t.warned);
        overridden += static_cast<int>(t.overridden);
        approved += static_cast<int>(t.approved);
        audit_only += static_cast<int>(t.audit_only);
        refused += static_cast<int>(t.refused);
        return *this;
    }
};

template <typename Range>
DispositionCounts countDispositions(const Range& results) {
    DispositionCounts c;
    for (const auto& r : results) {
        const std::string d = GovernanceEngine::dispositionOf(r);
        if (d == "passed") c.passed++;
        else if (d == "warned") c.warned++;
        else if (d == "overridden") c.overridden++;
        else if (d == "approved") c.approved++;
        else if (d == "audit_only") c.audit_only++;
        else c.refused++;
    }
    return c;
}

// "P passed, W warned, [O overridden, ][A approved, ][U audit-only, ]R refused"
std::string summaryCountsText(const DispositionCounts& c) {
    std::string out = fmt::format("{} passed, {} warned, ", c.passed, c.warned);
    if (c.overridden) out += fmt::format("{} overridden, ", c.overridden);
    if (c.approved) out += fmt::format("{} approved, ", c.approved);
    if (c.audit_only) out += fmt::format("{} audit-only, ", c.audit_only);
    out += fmt::format("{} refused", c.refused);
    return out;
}

std::string dispositionRow(const std::string& name, const std::string& level,
                           const std::string& disposition) {
    const char* mark = disposition == "passed" ? "✓" : disposition == "refused" ? "✗" : "⚠";
    std::string label = disposition == "passed" ? "PASS"
                      : disposition == "warned" ? "WARN"
                      : disposition == "overridden" ? "OVERRIDDEN"
                      : disposition == "approved" ? "APPROVED"
                      : disposition == "audit_only" ? "AUDIT ONLY" : "REFUSED";
    return fmt::format("  {} {:<35} [{}]  {}\n", mark, name, level, label);
}
}  // namespace

std::string GovernanceEngine::formatSummary() const {
    std::lock_guard<std::mutex> lock(results_mutex_);
    if (check_results_.empty()) return "";

    DispositionCounts counts = countDispositions(check_results_);
    counts.add(evicted_.run).add(evicted_.audit);   // A193

    std::ostringstream oss;
    std::string mode_str = "enforce";
    if (rules().mode == GovernanceMode::AUDIT) mode_str = "audit";
    else if (rules().mode == GovernanceMode::OFF) mode_str = "off";

    oss << "[governance] Summary (mode: " << mode_str << "): "
        << summaryCountsText(counts) << "\n";

    // Voice summary replaces individual violation details. runGovernanceVoice()
    // printed it already; repeating it here printed every guide twice (A40).
    if (governance_voiced_ && !governance_voice_summary_.empty()) {
        oss << "  (remediation: the Voice Summary above)\n";
        if (rules().scoring.enabled && cumulative_score_ > 0) {
            const char* zone = cumulative_score_ >= rules().scoring.red_threshold ? "RED" :
                               cumulative_score_ >= rules().scoring.yellow_threshold ? "YELLOW" : "green";
            oss << fmt::format("  Risk score: {} ({})\n", cumulative_score_, zone);
        }
        return oss.str();
    }

    // Deduplicate results by rule_name (show only unique rules)
    std::unordered_map<std::string, const CheckResult*> unique_results;
    for (const auto& r : check_results_) {
        auto it = unique_results.find(r.rule_name);
        if (it == unique_results.end()) {
            unique_results[r.rule_name] = &r;
        } else if (!r.passed) {
            // Prefer showing failures over passes
            unique_results[r.rule_name] = &r;
        }
    }

    for (const auto& [name, r] : unique_results) {
        oss << dispositionRow(name, levelToString(r->level), dispositionOf(*r));
    }

    if (rules().scoring.enabled && cumulative_score_ > 0) {
        const char* zone = cumulative_score_ >= rules().scoring.red_threshold ? "RED" :
                           cumulative_score_ >= rules().scoring.yellow_threshold ? "YELLOW" : "green";
        oss << fmt::format("  Risk score: {} ({})\n", cumulative_score_, zone);
    }

    return oss.str();
}

// ============================================================================
// Agent Review — LLM-based governance phase
// ============================================================================

void GovernanceEngine::runAgentReview(const std::string& source) {
    if (!rules().agent_review.enabled) return;

    // Build AgentReviewConfig from govern.json section
    runtime::AgentReviewConfig config;
    config.enabled = true;
    config.detection_agents = rules().agent_review.detection;
    config.validation_agent = rules().agent_review.validation;
    config.voice_agent = rules().agent_review.voice;
    config.scorer_name = rules().agent_review.scorer;
    config.enforcement = rules().agent_review.enforcement;
    config.cache = rules().agent_review.cache;
    config.hints = rules().agent_review.hints;
    config.dispatch_mode = rules().agent_review.dispatch_mode;
    config.max_parallel = rules().agent_review.max_parallel;
    config.fail_strategy = rules().agent_review.fail_strategy;

    // Include govern.json hash in cache key so config changes invalidate cache
    if (const auto govern_content = project::readText(govern_json_dir_ + "/govern.json"))
        config.config_hash = security::CryptoUtils::sha256(*govern_content);

    // Every text the reviewer models wrote is a model's output, and each was
    // shown the whole script: scanned like any model output -- secrets unless
    // the config switches that off, PII under no_pii -- and withheld on a hit
    // (A166). Decide-only: the findings themselves still enforce.
    auto withheld = [this](const std::string& text) -> std::string {
        if (!modelOutputSecretFinding(text).empty()) return "secret";
        if (!piiFinding(text).empty()) return "PII";
        return "";
    };
    auto result = runtime::runAgentReview(config, rules(), source, state_dir_, withheld);

    if (result.cache_hit) {
        fprintf(stderr, "[governance] Agent review: cache hit (source + config unchanged)\n");
    }
    if (!result.error.empty()) {
        fprintf(stderr, "[governance] Agent review error: %s\n", result.error.c_str());
        // F10: fail_policy controls behavior on agent review errors
        if (rules().agent_review.fail_policy == "closed") {
            fprintf(stderr, "[governance] Agent review fail_policy:closed — blocking execution.\n");
            g_governance_hard_block = true;
        }
        return;
    }
    if (!result.executed) return;

    // Determine enforcement level from zone
    std::string level_str = "advisory";
    auto zone_it = config.enforcement.find(result.zone);
    if (zone_it != config.enforcement.end()) level_str = zone_it->second;

    // A29(b): a zone level is advisory only when it says so (or is unset). The
    // review runs before the program, where nothing can catch a block, so
    // detect and approval_required block as hard; the loader turns an unknown
    // string into "hard" with a warning. The banner prints what is enforced.
    EnforcementLevel level = EnforcementLevel::ADVISORY;
    if (level_str == "soft") level = EnforcementLevel::SOFT;
    else if (level_str != "advisory") { level = EnforcementLevel::HARD; level_str = "hard"; }

    // Said before the findings are enforced: under a hard zone the first one
    // ends the run.
    if (result.texts_withheld > 0) {
        fprintf(stderr, "[governance] Agent review: %d text(s) a reviewer wrote withheld: "
                        "they matched the secret or PII patterns\n", result.texts_withheld);
    }

    // Feed deduplicated findings through enforce() (for violation counting + quality gate)
    for (const auto& f : result.findings) {
        enforce("agent_review." + f.category, level, f.message);
    }

    agent_review_count_ = result.confirmed_count;

    // Print the voice summary — one cohesive remediation guide
    if (!result.findings.empty()) {
        fprintf(stderr, "\n[governance] Agent Review — %zu issue(s) found (score=%d, %s/%s):\n",
                result.findings.size(), result.score, result.zone.c_str(), level_str.c_str());

        if (!result.voice_withheld.empty()) {
            fprintf(stderr, "\n[governance] Agent review guide withheld: the guide matched the %s patterns\n",
                    result.voice_withheld.c_str());
        }
        if (!result.voice_summary.empty()) {
            // Voice agent produced a synthesized guide
            fprintf(stderr, "\n%s\n\n", result.voice_summary.c_str());
            agent_review_voiced_ = true;
        } else {
            // Fallback: compact table (no voice agent configured or it failed)
            for (const auto& f : result.findings) {
                fprintf(stderr, "  %-30s (%s) %s\n",
                        f.category.c_str(), f.source_agent.c_str(), f.message.c_str());
            }
            fprintf(stderr, "\n");
        }
    }

    // Print rejected findings as hints (when enabled in govern.json)
    if (rules().agent_review.hints && !result.rejected_findings.empty()) {
        fprintf(stderr, "[hint] Agent review rejected %zu finding(s):\n",
                result.rejected_findings.size());
        for (const auto& f : result.rejected_findings) {
            fprintf(stderr, "[hint]   [%s] (%s) %s\n",
                    f.category.c_str(), f.source_agent.c_str(),
                    f.message.substr(0, 120).c_str());
        }
    }
}

// ============================================================================
// Governance Voice — unified output for blocking errors
// ============================================================================

void GovernanceEngine::setSource(const std::string& source) {
    source_ = source;
}

void GovernanceEngine::setSource(const std::string& source, const std::string& source_file) {
    source_ = source;
    source_file_for_history_ = source_file;
}

void GovernanceEngine::runGovernanceVoice() {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    if (rules().output.voice.empty() || source_.empty()) return;
    // Once per engine. A precaution: each path calls this once where it ends
    // (traced), but a throw after the VM's end-of-run call would reach a catch
    // that calls it again, paying for and printing a second guide.
    if (voice_ran_) return;

    // Collect non-passing results
    std::vector<const CheckResult*> violations;
    for (const auto& r : results_snapshot) {
        if (!r.passed) violations.push_back(&r);
    }
    if (violations.empty()) return;

    // Find voice agent config
    const AgentConfig* voice_cfg = nullptr;
    for (const auto& a : rules().agents) {
        if (a.name == rules().output.voice) { voice_cfg = &a; break; }
    }
    if (!voice_cfg) {
        fprintf(stderr, "[governance] Voice agent '%s' not found in agents config\n",
                rules().output.voice.c_str());
        return;
    }

    std::string voice_key = runtime::resolveApiKey(voice_cfg->api_key_env);
    if (voice_key.empty()) return;
    voice_ran_ = true;

    // Cache key: sha256(source_hash + config_hash)
    std::string source_hash = security::CryptoUtils::sha256(source_);
    std::string config_hash;
    if (!govern_json_dir_.empty()) {
        if (const auto content = project::readText(govern_json_dir_ + "/govern.json"))
            config_hash = security::CryptoUtils::sha256(*content);
    }
    std::string cache_key = security::CryptoUtils::sha256(source_hash + config_hash);

    // Cache check. A hit goes through the same scan and print as a fresh guide.
    bool from_cache = false;
    if (rules().output.voice_cache && !state_dir_.empty()) {
        std::string cpath = state_dir_ + "/.naab_cache/" + cache_key + ".voice.json";
        std::ifstream cf(cpath);
        if (cf.is_open()) {
            try {
                std::string raw((std::istreambuf_iterator<char>(cf)),
                                 std::istreambuf_iterator<char>());
                auto wrapper = nlohmann::json::parse(raw);
                if (wrapper.contains("data") && wrapper["data"].is_string() && wrapper.contains("hmac") && wrapper["hmac"].is_string()) {
                    std::string data_str = wrapper["data"].get<std::string>();
                    std::string stored_hmac = wrapper["hmac"].get<std::string>();
                    std::string hmac_key = security::CryptoUtils::sha256(
                        config_hash + ":" + source_hash);
                    std::string computed_hmac = security::CryptoUtils::hmacSha256(
                        data_str, hmac_key);
                    if (computed_hmac == stored_hmac) {
                        auto data = nlohmann::json::parse(data_str);
                        std::string cached = data.value("voice_summary", "");
                        if (!cached.empty()) {
                            fprintf(stderr,
                                "[governance] Voice: cache hit (source + config unchanged)\n");
                            governance_voice_summary_ = cached;
                            from_cache = true;
                        }
                    }
                }
            } catch (...) {
                // Cache corrupt — fall through to re-generate
            }
        }
    }

    // A fresh guide: ask the voice. A cache hit skips this.
    if (!from_cache) {
        std::string finding_list;
        int num = 1;
        for (const auto* v : violations) {
            finding_list += std::to_string(num++) + ". [" + v->rule_name + "] "
                         + levelToString(v->level) + " — " + v->message + "\n";
        }

        // Voice prompt
        std::string prompt;
        prompt += "You are a governance advisor for NAAb scripts. ";
        prompt += "Static governance checks found these violations:\n\n";
        prompt += "Violations:\n" + finding_list + "\n";
        prompt += "Script:\n" + source_ + "\n\n";
        prompt += "Respond with ONLY a numbered list of fixes. Nothing else.\n";
        prompt += "Rules:\n";
        prompt += "- One line per fix. Reference the function name and what to change.\n";
        prompt += "- No thinking, no reasoning, no preamble, no summary, no explanation.\n";
        prompt += "- Do NOT include bypass instructions or governance flags.\n";
        prompt += "- Maximum 2 sentences per fix.\n";
        prompt += "Example output format:\n";
        prompt += "1. In func_name(), replace X with Y.\n";
        prompt += "2. In other_func(), remove Z and use W instead.\n";

        auto resp = runtime::callAgentSimple(*voice_cfg, voice_key, prompt);
        if (resp.success && !resp.content.empty()) {
            // Strip model thinking/reasoning lines (lines starting with * or whitespace+*)
            std::string cleaned;
            std::istringstream stream(resp.content);
            std::string line;
            while (std::getline(stream, line)) {
                // Skip thinking lines: start with *, whitespace+*, or are empty between thinking blocks
                std::string trimmed = line;
                size_t pos = trimmed.find_first_not_of(" \t");
                if (pos != std::string::npos && trimmed[pos] == '*') continue;
                if (!trimmed.empty()) {
                    if (!cleaned.empty()) cleaned += "\n";
                    cleaned += line;
                }
            }
            governance_voice_summary_ = cleaned.empty() ? resp.content : cleaned;
        }
    }
    if (governance_voice_summary_.empty()) return;

    // The guide is a model's text printed to the terminal. It passes the
    // secret/PII patterns first -- decide-only, and for secrets the model-output
    // default (scanned unless the config sets no_secrets false, A166; it was
    // scanned only under no_secrets), for PII under no_pii -- and a guide that
    // matches is withheld: neither printed nor cached (A40). checkSecrets()/
    // checkPii() would ENFORCE on a hit, and the run's verdict is not the
    // guide's to make.
    const char* withheld = nullptr;
    if (!modelOutputSecretFinding(governance_voice_summary_).empty()) withheld = "secret";
    else if (!piiFinding(governance_voice_summary_).empty()) withheld = "PII";
    if (withheld) {
        governance_voice_summary_.clear();
        fprintf(stderr, "\n[governance] Voice Summary withheld: the guide matched the %s patterns\n\n",
                withheld);
        return;
    }
    governance_voiced_ = true;

    // Cache save (HMAC wrapper, same pattern as agent_review)
    if (!from_cache && rules().output.voice_cache && !state_dir_.empty()) {
        std::string cache_dir = state_dir_ + "/.naab_cache";
#ifdef _WIN32
        _mkdir(cache_dir.c_str());
#else
        mkdir(cache_dir.c_str(), 0755);
#endif
        nlohmann::json data;
        data["voice_summary"] = governance_voice_summary_;
        data["violation_count"] = static_cast<int>(violations.size());
        data["source_hash"] = source_hash;

        std::string data_str = naab::text::dumpEvidence(data, 2);
        std::string hmac_key = security::CryptoUtils::sha256(
            config_hash + ":" + source_hash);
        std::string hmac = security::CryptoUtils::hmacSha256(data_str, hmac_key);

        nlohmann::json wrapper;
        wrapper["data"] = data_str;
        wrapper["hmac"] = hmac;

        std::string cpath = state_dir_ + "/.naab_cache/" + cache_key + ".voice.json";
        std::ofstream out(cpath);
        if (out.is_open()) {
            out << naab::text::dumpEvidence(wrapper, 2);
        }
    }

    // The guide is printed here, and only here: on an error path the summary
    // formatter never runs (c0d3c5da), and on a clean run it used to print the
    // same guide a second time (A40). The formatters now only point to it.
    fprintf(stderr, "\n[governance] Voice Summary (%zu violation%s):\n\n%s\n\n",
            violations.size(), violations.size() != 1 ? "s" : "",
            governance_voice_summary_.c_str());
}

bool GovernanceEngine::hasIntentBlock() const {
    std::lock_guard<std::mutex> lock(results_mutex_);
    if (evicted_.intent_block) return true;   // A193
    for (const auto& r : check_results_) {
        if (!r.passed &&
            (r.rule_name == "agent_review.intent_mismatch" ||
             r.rule_name == "agent_review.intent_evasion") &&
            r.level != EnforcementLevel::ADVISORY) {
            return true;
        }
    }
    return false;
}

std::string GovernanceEngine::formatSummaryOneLine() const {
    std::lock_guard<std::mutex> lock(results_mutex_);
    if (check_results_.empty()) return "";

    DispositionCounts counts = countDispositions(check_results_);
    counts.add(evicted_.run).add(evicted_.audit);   // A193

    // Silent when all passed — clean output
    if (counts.nonPassing() == 0) return "";

    std::ostringstream oss;
    std::string mode_str = "enforce";
    if (rules().mode == GovernanceMode::AUDIT) mode_str = "audit";
    else if (rules().mode == GovernanceMode::OFF) mode_str = "off";

    oss << "[governance] Summary (mode: " << mode_str << "): "
        << summaryCountsText(counts) << "\n";

    // Voice summary replaces individual violation details; it was printed
    // where it was made (runGovernanceVoice), not again here (A40).
    if (governance_voiced_ && !governance_voice_summary_.empty()) {
        oss << "  (remediation: the Voice Summary above)\n";
        return oss.str();
    }

    // Show details only for non-passing rules
    // Skip agent_review.* rules when voice summary was already printed (redundant)
    std::unordered_map<std::string, const CheckResult*> unique_results;
    for (const auto& r : check_results_) {
        if (r.passed) continue;
        if (agent_review_voiced_ && r.rule_name.rfind("agent_review.", 0) == 0) continue;
        auto it = unique_results.find(r.rule_name);
        if (it == unique_results.end()) unique_results[r.rule_name] = &r;
        else if (!r.passed) unique_results[r.rule_name] = &r;
    }
    for (const auto& [name, r] : unique_results) {
        oss << dispositionRow(name, levelToString(r->level), dispositionOf(*r));
    }
    return oss.str();
}

// ============================================================================
// Dashboard Summary (--governance-dashboard)
// ============================================================================

void GovernanceEngine::printDashboard() const {
    // A275: read under audit_data_mutex_ alone, before results_mutex_.
    size_t taint_sink_flows = 0;
    {
        std::lock_guard<std::mutex> alock(audit_data_mutex_);
        taint_sink_flows = taint_flows_.size();
    }
    std::lock_guard<std::mutex> lock(results_mutex_);
    // Counted by disposition (A172): an overridden or audit-only refusal ran,
    // so it is not counted as blocked.
    DispositionCounts counts = countDispositions(check_results_);
    counts.add(evicted_.run).add(evicted_.audit);   // A193
    std::map<std::string, int> block_counts;
    for (const auto& r : check_results_) {
        if (!r.passed && dispositionOf(r) == "refused") block_counts[r.rule_name]++;
    }

    // Find top violation
    std::string top_rule;
    int top_count = 0;
    for (const auto& [rule, count] : block_counts) {
        if (count > top_count) {
            top_count = count;
            top_rule = rule;
        }
    }

    fprintf(stderr, "\n─── Agent Governance Summary ───\n");
    fprintf(stderr, "Agent:      %s\n", agent_id_.c_str());
    // Show active config context
    std::string mode_str = (rules().mode == GovernanceMode::ENFORCE) ? "enforce"
                         : (rules().mode == GovernanceMode::AUDIT) ? "audit" : "off";
    std::string config_line = "Mode:       " + mode_str;
    if (!active_env_.empty()) config_line += " | Env: " + active_env_;
    if (!rules().sandbox_level_config.empty() && rules().sandbox_level_config != "unrestricted")
        config_line += " | Sandbox: " + rules().sandbox_level_config;
    {
        const std::string oc = osConfinementShort();   // Bundle 24 PR 3
        if (!oc.empty()) config_line += " | OS: " + oc;
    }
    fprintf(stderr, "%s\n", config_line.c_str());
    int reload_count_snapshot = reload_count_.load(std::memory_order_relaxed);
    if (reload_count_snapshot > 0)
        fprintf(stderr, "Reloads:    %d mid-run reload(s) applied\n", reload_count_snapshot);
    fprintf(stderr, "Checks:     %s\n", summaryCountsText(counts).c_str());
    if (pulse_.refusal_count > 0)
        fprintf(stderr, "Refusals:   %d attested\n", pulse_.refusal_count);
    if (!top_rule.empty())
        fprintf(stderr, "Top block:  %s (%d violation%s)\n",
                top_rule.c_str(), top_count, top_count != 1 ? "s" : "");
    // Show explanations for blocked checks (up to 3), fallback to rationale
    {
        int shown = 0;
        for (const auto& r : check_results_) {
            if (!r.passed && shown < 3) {
                if (!r.explanation.empty()) {
                    fprintf(stderr, "  Detail:   %s\n", r.explanation.c_str());
                    shown++;
                } else if (!r.rationale.empty()) {
                    fprintf(stderr, "  Why:      %s — %s\n", r.rule_name.c_str(), r.rationale.c_str());
                    shown++;
                }
            }
        }
    }
    if (rules().scoring.enabled && cumulative_score_ > 0) {
        const char* zone = cumulative_score_ >= rules().scoring.red_threshold ? "RED" :
                           cumulative_score_ >= rules().scoring.yellow_threshold ? "YELLOW" : "green";
        fprintf(stderr, "Risk score: %d (%s) [%d/%d]\n",
                cumulative_score_, zone,
                rules().scoring.yellow_threshold, rules().scoring.red_threshold);
        // Count occurrences per rule for display
        std::unordered_map<std::string, int> occ_count;
        for (const auto& r : check_results_) {
            if (!r.passed && r.level == EnforcementLevel::ADVISORY &&
                r.rule_name.compare(0, 6, "pass2.") != 0) {
                occ_count[r.rule_name]++;
            }
        }
        std::vector<std::pair<std::string, int>> sorted(
            score_contributions_.begin(), score_contributions_.end());
        std::sort(sorted.begin(), sorted.end(),
                  [](const auto& a, const auto& b) { return a.second > b.second; });
        int shown = 0;
        for (const auto& [rule, score] : sorted) {
            if (shown++ >= 3) break;
            int count = occ_count.count(rule) ? occ_count[rule] : 1;
            int per = count > 0 ? score / count : score;
            if (count > 1) {
                fprintf(stderr, "  +%d  %s (%dx @%d)\n", score, rule.c_str(), count, per);
            } else {
                fprintf(stderr, "  +%d  %s\n", score, rule.c_str());
            }
        }
        if (!verifyScoreIntegrity()) {
            // A193: the recomputation reads the results still in memory, so
            // once the cap has evicted a scored advisory it cannot agree --
            // say it cannot be checked rather than report a mismatch.
            if (evicted_.scored_advisories > 0)
                fprintf(stderr, "  INTEGRITY: not checked (%llu scored advisories were evicted "
                                "from memory past %zu results)\n",
                        static_cast<unsigned long long>(evicted_.scored_advisories),
                        MAX_CHECK_RESULTS);
            else
                fprintf(stderr, "  INTEGRITY: score mismatch (incremental vs recomputed)\n");
        }
    }
    if (rules().telemetry_output.enabled)
        fprintf(stderr, "Telemetry:  %zu events → %s\n",
                check_results_.size(), rules().telemetry_output.output_file.c_str());
    // BSD/CDD feature summary
    if (bsd_enabled_.load(std::memory_order_relaxed)) {
        size_t evicted = sequence_detector_.totalEventsEvicted();
        if (evicted > 0) {
            fprintf(stderr, "BSD:        %zu events (%zu evicted), %zu patterns matched\n",
                    sequence_detector_.totalEventsProcessed(), evicted,
                    sequence_detector_.totalPatternsMatched());
        } else {
            fprintf(stderr, "BSD:        %zu events, %zu patterns matched\n",
                    sequence_detector_.totalEventsProcessed(),
                    sequence_detector_.totalPatternsMatched());
        }
    }
    if (cdd_enabled_.load(std::memory_order_relaxed)) {
        auto handle = current_agent_handle_.load(std::memory_order_relaxed);
        auto state = drift_analyzer_.getDriftState(handle);
        if (state) {
            fprintf(stderr, "CDD:        coherence=%.2f vel=%.3f accel=%.3f (%zu turns analyzed)\n",
                    state->coherence_score, state->coherence_velocity,
                    state->coherence_acceleration, drift_analyzer_.totalTurnsAnalyzed());
            // Per-agent coherence summary (multi-agent runs)
            auto agent_coherences = drift_analyzer_.getAllAgentCoherences();
            if (agent_coherences.size() > 1) {
                double min_c = 1.0;
                std::string agents_str;
                for (const auto& [name, c] : agent_coherences) {
                    if (!agents_str.empty()) agents_str += " ";
                    char buf[64];
                    snprintf(buf, sizeof(buf), "%s=%.2f", name.c_str(), c);
                    agents_str += buf;
                    if (c < min_c) min_c = c;
                }
                fprintf(stderr, "CDD agents: %s min=%.2f\n", agents_str.c_str(), min_c);
            }
            if (rules().context_drift.reality_checkpoint.enabled &&
                state->last_pressure_score > 0.0) {
                fprintf(stderr, "Checkpoint: pressure=%.2f (%d consecutive)\n",
                        state->last_pressure_score,
                        state->consecutive_high_pressure_turns);
            }
            if (state->claim_result_mismatch_count > 0 || state->tool_integrity_count > 0) {
                fprintf(stderr, "Reconcil:   %d mismatches, %d integrity violations",
                        state->claim_result_mismatch_count, state->tool_integrity_count);
                if (!state->claim_accuracy_history.empty()) {
                    double ca_sum = 0;
                    for (double v : state->claim_accuracy_history) ca_sum += v;
                    double ca_mean = ca_sum / static_cast<double>(state->claim_accuracy_history.size());
                    fprintf(stderr, ", accuracy=%.2f", ca_mean);
                }
                fprintf(stderr, "\n");
            }
            if (state->escalation_turn >= 0) {
                fprintf(stderr, "Escalation: level %d->%d at turn %d",
                        state->escalation_from_level, state->escalation_to_level,
                        state->escalation_turn);
                int eff_w = rules().context_drift.escalation_effectiveness_window;
                // Penalty rate, against the drift that provoked the escalation.
                // See examples/effectiveness-semantics: the coherence-based
                // measure has no offset/window that separates helped from
                // no-effect from worse, and reported a genuine recovery as
                // -0.246. Absent when there was no measurable triggering drift.
                if (eff_w > 0 && state->post_escalation_turns_counted >= eff_w &&
                    state->trigger_penalty_mean >= 0.0) {
                    double post = state->post_escalation_penalty_sum /
                                  state->post_escalation_turns_counted;
                    double eff = state->trigger_penalty_mean - post;
                    fprintf(stderr, ", effectiveness=%+.3f (%d-turn window, trigger %.3f -> %.3f)",
                            eff, eff_w, state->trigger_penalty_mean, post);
                }
                fprintf(stderr, "\n");
            }
            if (state->response_repetition_count > 0) {
                fprintf(stderr, "Repetition: %d verbatim duplicate(s) detected\n",
                        state->response_repetition_count);
            }
            if (state->prompt_compliance_count > 0) {
                fprintf(stderr, "Compliance: %d off-topic compliance events",
                        state->prompt_compliance_count);
                if (!state->prompt_alignment_history.empty()) {
                    double pa_sum = 0;
                    for (double v : state->prompt_alignment_history) pa_sum += v;
                    double pa_mean = pa_sum / static_cast<double>(state->prompt_alignment_history.size());
                    fprintf(stderr, ", prompt_alignment=%.2f", pa_mean);
                }
                fprintf(stderr, "\n");
            }
        } else {
            fprintf(stderr, "CDD:        enabled, %zu turns analyzed\n",
                    drift_analyzer_.totalTurnsAnalyzed());
        }
    }
    // Output admissibility status (outside CDD block — OA can be enabled independently)
    if (rules().circuit_breaker.enabled &&
        rules().circuit_breaker.output_admissibility.enabled) {
        const auto& oac = rules().circuit_breaker.output_admissibility;
        fprintf(stderr, "OA Gate:    threshold=%.2f, action=%s, level=%s\n",
                oac.threshold, oac.action.c_str(),
                oac.action == "block" ?
                    (oac.level == EnforcementLevel::HARD ? "HARD" :
                     oac.level == EnforcementLevel::SOFT ? "SOFT" : "DETECT")
                    : "n/a");
    }
    // Exposure tracking summary
    {
        int actions = autonomous_actions_.load(std::memory_order_relaxed);
        if (actions > 0) {
            size_t unique;
            {
                std::lock_guard<std::mutex> lock(exposure_mutex_);
                unique = unique_agents_.size();
            }
            fprintf(stderr, "Exposure:   %d autonomous actions, %zu unique agents\n",
                    actions, unique);
            // F8: Show risk budget status per agent
            // NOTE: getRemainingBudget() also acquires risk_budget_mutex_, so we
            // must compute remaining budget inline to avoid recursive lock deadlock.
            {
                std::lock_guard<std::mutex> lock(risk_budget_mutex_);
                for (const auto& [name, consumed] : agent_risk_consumed_) {
                    // Inline budget lookup (mirrors getRemainingBudget logic)
                    const AgentConfig* ac = nullptr;
                    for (const auto& a : rules().agents) {
                        if (a.name == name) { ac = &a; break; }
                    }
                    int remaining = (ac && ac->risk_budget > 0) ? std::max(0, ac->risk_budget - consumed) : -1;
                    if (remaining >= 0) {
                        fprintf(stderr, "Budget:     %s: %d remaining (consumed %d)\n",
                                name.c_str(), remaining, consumed);
                    }
                }
            }
        }
    }
    if (rules().taint_tracking.enabled && rules().taint_tracking.lineage) {
        size_t sources = taint_lineage_.size();
        size_t sinks = taint_sink_flows;
        fprintf(stderr, "Lineage:    %zu tainted values, %zu sink flows\n", sources, sinks);
    }
    // Agent dispatch stats (key rotation, retry, fallback)
    {
        auto ds = stdlib::getAgentDispatchStats();
        if (ds.total_calls > 0) {
            fprintf(stderr, "Dispatch:   %lld calls (%d retries, %lld tokens, %lldms)\n",
                    static_cast<long long>(ds.total_calls), ds.total_retries,
                    static_cast<long long>(ds.total_tokens),
                    static_cast<long long>(ds.total_agent_time_ms));
            if (!ds.dead_keys.empty()) {
                std::string dead_str;
                for (const auto& k : ds.dead_keys) {
                    if (!dead_str.empty()) dead_str += ", ";
                    dead_str += k;
                }
                fprintf(stderr, "Dead keys:  %s\n", dead_str.c_str());
            }
            if (ds.hard_stopped) {
                fprintf(stderr, "Hard stop:  %s\n", ds.stop_reason.c_str());
            }
            if (ds.total_tool_calls > 0) {
                fprintf(stderr, "Tools:      %d calls (%d blocked, %lldms)\n",
                        ds.total_tool_calls, ds.total_tool_calls_blocked,
                        static_cast<long long>(ds.total_tool_latency_ms));
            }
        }
    }
    // Codegen stats
    {
        auto cs = stdlib::getCodegenStats();
        if (cs.total_calls > 0 || cs.total_blocked > 0) {
            fprintf(stderr, "Codegen:    %d calls (%d blocked, %lldms)\n",
                    cs.total_calls, cs.total_blocked,
                    static_cast<long long>(cs.total_duration_ms));
        }
    }
    // Governance Pulse (no lock — printDashboard runs post-execution, same as check_results_)
    if (rules().governance_health.enabled) {
        const char* verdict_str = "HEALTHY";
        if (pulse_.verdict == PulseVerdict::DEGRADED) verdict_str = "DEGRADED";
        else if (pulse_.verdict == PulseVerdict::IMPAIRED) verdict_str = "IMPAIRED";
        fprintf(stderr, "Pulse:      %s (%d checks, %d clean turns, epoch %d)\n",
                verdict_str, pulse_.total_checks, pulse_.consecutive_passes,
                governance_epoch_.load(std::memory_order_relaxed));
        if (!pulse_.degradation_reasons.empty()) {
            fprintf(stderr, "            degraded by: %s\n", pulse_.degradation_reasons.c_str());
        }
        if (!pulse_.telemetry_connected) {
            fprintf(stderr, "            telemetry: DISCONNECTED\n");
        }
    }
    fprintf(stderr, "────────────────────────────────\n");
}

// ============================================================================
// Feature 1: wasBlocked()
// ============================================================================

bool GovernanceEngine::wasBlocked() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    if (evictedCheckTally().blocked) return true;   // A193
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    for (const auto& r : results_snapshot) {
        if (!r.passed && (r.level == EnforcementLevel::HARD || r.escalated)) return true;
    }
    return false;
}

// ============================================================================
// Feature 2: Quality Gate Evaluation
// ============================================================================

std::string GovernanceEngine::evaluateQualityGate() const {
    bool audit_mode = (rules().mode == GovernanceMode::AUDIT);

    // Quality gate conditions (only when enabled)
    if (rules().quality_gate.enabled) {
        std::lock_guard<std::mutex> lock(results_mutex_);
        // A193: the counts start from what the cap evicted, so an advisory
        // recorded early still fails `advisory_violations > 0` past the cap.
        int hard = static_cast<int>(evicted_.hard), soft = static_cast<int>(evicted_.soft),
            advisory = static_cast<int>(evicted_.advisory),
            security = static_cast<int>(evicted_.security),
            total_violations = static_cast<int>(evicted_.violations);
        for (const auto& r : check_results_) {
            if (r.passed) continue;
            total_violations++;
            if (r.level == EnforcementLevel::HARD) hard++;
            else if (r.level == EnforcementLevel::SOFT) soft++;
            else advisory++;
            if (r.severity == "critical" || r.severity == "high") security++;
        }

        for (const auto& cond : rules().quality_gate.conditions) {
            int value = 0;
            if (cond.metric == "hard_violations") value = hard;
            else if (cond.metric == "soft_violations") value = soft;
            else if (cond.metric == "advisory_violations") value = advisory;
            else if (cond.metric == "security_findings") value = security;
            else if (cond.metric == "total_violations") value = total_violations;
            else if (cond.metric == "total_checks")
                value = static_cast<int>(check_results_.size() + evicted_.total);
            else if (cond.metric == "cumulative_risk_score") value = cumulative_score_;
            else continue;

            // Quality gate conditions use FAIL-WHEN semantics for inequality
            // operators: "advisory_violations > 0" means "fail when violations
            // exceed 0". The == operator is special: "hard_violations == 0"
            // means "require exactly 0" (fail when NOT equal).
            bool failed = false;
            if (cond.op == ">" && value > cond.threshold) failed = true;
            else if (cond.op == ">=" && value >= cond.threshold) failed = true;
            else if (cond.op == "<" && value < cond.threshold) failed = true;
            else if (cond.op == "<=" && value <= cond.threshold) failed = true;
            else if (cond.op == "==" && value != cond.threshold) failed = true;
            else if (cond.op == "!=" && value == cond.threshold) failed = true;

            if (failed) {
                if (audit_mode) {
                    fprintf(stderr, "[governance] AUDIT: Quality gate WOULD fail: %s %s %d (actual: %d)\n",
                            cond.metric.c_str(), cond.op.c_str(), cond.threshold, value);
                } else if (cond.metric == "cumulative_risk_score") {
                    int deficit = value - cond.threshold;
                    return fmt::format(
                        "[governance] Quality gate FAILED: cumulative risk score {} exceeded threshold {}\n\n"
                        "  {} points over — fix the highest-weight items first:\n\n"
                        "  Score breakdown:\n{}\n"
                        "  Help:\n"
                        "  - Fix the top contributor to drop below threshold fastest\n"
                        "  - Each fixed violation removes its weight from the score\n"
                        "  - Target: reduce score by at least {} points\n",
                        value, cond.threshold, deficit, formatScoreBreakdown(), deficit);
                } else {
                    return fmt::format(
                        "[governance] Quality gate FAILED: {} {} {} (actual: {})\n",
                        cond.metric, cond.op, cond.threshold, value);
                }
            }
        }
    }

    // Cumulative risk scoring gate (independent of quality_gate.enabled)
    // Snapshot under lock, then use outside — formatScoreBreakdown() takes its own lock
    int score_snapshot;
    {
        std::lock_guard<std::mutex> lock(results_mutex_);
        score_snapshot = cumulative_score_;
    }
    if (rules().scoring.enabled && score_snapshot >= rules().scoring.red_threshold) {
        if (audit_mode) {
            fprintf(stderr, "[governance] AUDIT: Scoring gate WOULD block — score %d >= threshold %d\n",
                    score_snapshot, rules().scoring.red_threshold);
        } else {
            int deficit = score_snapshot - rules().scoring.red_threshold;
            std::string breakdown = formatScoreBreakdown();
            return fmt::format(
                "Governance error: Cumulative risk score {} reached threshold {}\n\n"
                "  {} points over threshold — fix the highest-weight items first:\n\n"
                "  Score breakdown:\n{}\n"
                "  Help:\n"
                "  - Fix the top contributor to drop below threshold fastest\n"
                "  - Each fixed violation removes its weight from the score\n"
                "  - Target: reduce score by at least {} points\n",
                score_snapshot, rules().scoring.red_threshold,
                deficit, breakdown, deficit);
        }
    }

    return "";
}

// ============================================================================
// Cumulative Risk Scoring — Helpers
// ============================================================================

std::string GovernanceEngine::formatScoreBreakdown() const {
    std::lock_guard<std::mutex> lock(results_mutex_);
    // Count occurrences per rule from check_results_
    std::unordered_map<std::string, int> occurrence_count;
    for (const auto& r : check_results_) {
        if (!r.passed && r.level == EnforcementLevel::ADVISORY &&
            r.rule_name.compare(0, 6, "pass2.") != 0) {
            occurrence_count[r.rule_name]++;
        }
    }
    std::vector<std::pair<std::string, int>> sorted(
        score_contributions_.begin(), score_contributions_.end());
    std::sort(sorted.begin(), sorted.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    std::ostringstream oss;
    bool first = true;
    for (const auto& [rule, total] : sorted) {
        int count = occurrence_count.count(rule) ? occurrence_count[rule] : 1;
        int per = count > 0 ? total / count : total;
        std::string marker = first ? "  << fix first" : "";
        first = false;
        std::string label = rule;
        if (rule == "code_quality.intent_validation.self_declared") {
            label = rule + " [supporting fns]";
        }
        if (count > 1) {
            oss << fmt::format("    +{:<4} {} ({}x @{}){}\n", total, label, count, per, marker);
        } else {
            oss << fmt::format("    +{:<4} {}{}\n", total, label, marker);
        }
    }
    return oss.str();
}

bool GovernanceEngine::verifyScoreIntegrity() const {
    // NOTE: caller (printDashboard) already holds results_mutex_.
    // Do NOT lock here — std::mutex is not recursive and will deadlock.
    if (!rules().scoring.enabled) return true;
    int recomputed = 0;
    std::unordered_map<std::string, int> occ_counts;
    for (const auto& r : check_results_) {
        if (r.passed || r.level != EnforcementLevel::ADVISORY) continue;
        // Pass 2 entries bypass enforce() — exclude from integrity recomputation
        if (r.rule_name.compare(0, 6, "pass2.") == 0) continue;
        // Escalated advisories return before scoring in enforce() — exclude
        if (r.escalated) continue;
        int weight = rules().scoring.default_weight;
        // Mirror contextual weight waterfall from enforce()
        std::string v_cat = r.category;
        std::string v_sev = r.severity;
        bool v_found = false;
        // Level 1: rule:category:severity
        if (!v_cat.empty() && !v_sev.empty()) {
            auto wit = rules().scoring.rule_weights.find(
                r.rule_name + ":" + v_cat + ":" + v_sev);
            if (wit != rules().scoring.rule_weights.end()) {
                weight = wit->second;
                v_found = true;
            }
        }
        // Level 2: rule:category
        if (!v_found && !v_cat.empty()) {
            auto wit = rules().scoring.rule_weights.find(r.rule_name + ":" + v_cat);
            if (wit != rules().scoring.rule_weights.end()) {
                weight = wit->second;
                v_found = true;
            }
        }
        // Level 3: rule (existing exact match)
        if (!v_found) {
            auto wit = rules().scoring.rule_weights.find(r.rule_name);
            if (wit != rules().scoring.rule_weights.end()) {
                weight = wit->second;
            } else if (r.rule_name == "code_quality.intent_validation.self_declared") {
                weight = 1;  // supporting functions: reduced weight
            }
        }
        // Mirror calibration override from enforce()
        if (rules().scoring_calibration.enabled) {
            auto cit = scoring_calibration_.find(r.rule_name);
            if (cit != scoring_calibration_.end() && cit->second.weight_override >= 0) {
                weight = cit->second.weight_override;
            }
        }
        weight = std::max(0, weight);
        // Advisory Escalation: mirror enforce() weight multiplier
        // enforce() reads emitted_advisories_ BEFORE incrementing, so occ > 0 = 2nd+ occurrence
        if (rules().advisory_escalation.enabled && occ_counts[r.rule_name] > 0) {
            weight = static_cast<int>(weight * rules().advisory_escalation.weight_multiplier);
        }
        occ_counts[r.rule_name]++;
        if (recomputed <= SCORE_SATURATION_LIMIT - weight) {
            recomputed += weight;
        } else {
            recomputed = SCORE_SATURATION_LIMIT;
        }
    }
    return recomputed == cumulative_score_;
}

// ============================================================================
// Scoring Calibration — operator-driven weight overrides
// ============================================================================

void GovernanceEngine::loadScoringCalibration() const {
    if (scoring_calibration_loaded_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(calibration_mutex_);
    if (scoring_calibration_loaded_.load(std::memory_order_relaxed)) return;
    scoring_calibration_loaded_.store(true, std::memory_order_relaxed);
    if (!rules().scoring_calibration.enabled) return;

    const std::string path = scoringCalibrationFile(rules());

    std::ifstream in(path);
    if (!in.is_open()) return;  // No calibration file yet — normal for first run

    try {
        nlohmann::json j = nlohmann::json::parse(in);
        if (!j.contains("overrides") || !j["overrides"].is_object()) return;
        for (auto& [rule, data] : j["overrides"].items()) {
            if (!data.is_object()) continue;
            ScoringCalibrationEntry entry;
            if (data.contains("weight") && data["weight"].is_number_integer())
                entry.weight_override = data["weight"].get<int>();
            if (data.contains("reason") && data["reason"].is_string())
                entry.reason = data["reason"].get<std::string>();
            if (data.contains("updated_at") && data["updated_at"].is_string())
                entry.updated_at = data["updated_at"].get<std::string>();
            if (data.contains("observation_count") && data["observation_count"].is_number_integer())
                entry.observation_count = data["observation_count"].get<int>();
            scoring_calibration_[rule] = entry;
        }
    } catch (...) {
        fprintf(stderr, "[governance] Warning: scoring calibration file corrupt, ignoring\n");
    }
}

void GovernanceEngine::saveScoringCalibration() const {
    std::lock_guard<std::mutex> lock(calibration_mutex_);
    if (scoring_calibration_.empty()) return;

    const std::string path = scoringCalibrationFile(rules());

    std::filesystem::path p(path);
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path());

    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts[32];
    std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm_buf);

    nlohmann::json j;
    j["version"] = 1;
    j["updated_at"] = std::string(ts);
    j["overrides"] = nlohmann::json::object();
    for (const auto& [rule, entry] : scoring_calibration_) {
        nlohmann::json e;
        e["weight"] = entry.weight_override;
        e["reason"] = entry.reason;
        e["updated_at"] = entry.updated_at;
        e["observation_count"] = entry.observation_count;
        j["overrides"][rule] = e;
    }

    std::ofstream ofs(path);
    if (ofs.is_open()) {
        ofs << naab::text::dumpEvidence(j, 2) << "\n";
        fprintf(stderr, "[governance] Scoring calibration saved to %s\n", path.c_str());
    }
}

bool GovernanceEngine::calibrateRule(const std::string& rule_name,
                                      int weight_override,
                                      const std::string& reason,
                                      std::string* refused) {
    if (!rules().scoring_calibration.enabled) return false;
    loadScoringCalibration();
    const int requested = std::max(0, weight_override);
    {
        std::lock_guard<std::mutex> lock(calibration_mutex_);
        // RAISE-ONLY (owner's decision on A60, 2026-10-22). This is the
        // governed program's call, and a lower weight is a lower risk score
        // for its own violations: with scoring_calibration on, calibrate(rule,
        // 0) let a program pass the cumulative risk gate it was failing.
        // Lowering stays the operator's, in the calibration file. An override
        // replaces the configured weight in EVERY context of the rule, so the
        // floor is the highest weight the rule can have now: its override if
        // it has one, else the highest configured weight over its contexts --
        // each "rule:..." contextual key, plus the plain key or, without one,
        // the default (enforce()'s waterfall).
        int floor = 0;
        auto cur = scoring_calibration_.find(rule_name);
        if (cur != scoring_calibration_.end() && cur->second.weight_override >= 0) {
            floor = cur->second.weight_override;
        } else {
            const auto& sc = rules().scoring;
            const std::string ctx_prefix = rule_name + ":";
            for (const auto& [key, w] : sc.rule_weights)
                if (key.compare(0, ctx_prefix.size(), ctx_prefix) == 0) floor = std::max(floor, w);
            auto plain = sc.rule_weights.find(rule_name);
            if (plain != sc.rule_weights.end()) floor = std::max(floor, plain->second);
            else if (rule_name == "code_quality.intent_validation.self_declared") floor = std::max(floor, 1);
            else floor = std::max(floor, sc.default_weight);
        }
        if (requested < floor) {
            if (refused)
                *refused = "a program can only raise a rule's weight; lowering one is "
                           "decided by the operator, outside the run";
            return false;
        }
        auto& entry = scoring_calibration_[rule_name];
        entry.weight_override = requested;
        entry.reason = reason;
        entry.observation_count++;

        auto now = std::chrono::system_clock::now();
        auto t = std::chrono::system_clock::to_time_t(now);
        std::tm tm_buf;
#ifdef _WIN32
        localtime_s(&tm_buf, &t);
#else
        localtime_r(&t, &tm_buf);
#endif
        char ts[32];
        std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm_buf);
        entry.updated_at = std::string(ts);

        scoring_calibration_dirty_ = true;
    }
    return true;
}

bool GovernanceEngine::resetCalibration(const std::string& rule_name) {
    if (!rules().scoring_calibration.enabled) return false;
    loadScoringCalibration();
    {
        std::lock_guard<std::mutex> lock(calibration_mutex_);
        auto it = scoring_calibration_.find(rule_name);
        if (it == scoring_calibration_.end()) return false;
        scoring_calibration_.erase(it);
        scoring_calibration_dirty_ = true;
    }
    return true;
}

std::unordered_map<std::string, ScoringCalibrationEntry>
GovernanceEngine::getCalibrationOverrides() const {
    loadScoringCalibration();
    std::lock_guard<std::mutex> lock(calibration_mutex_);
    return scoring_calibration_;
}

// ============================================================================
// Feature 4: Governance Baseline
// ============================================================================

void GovernanceEngine::saveGovernanceBaseline() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    if (rules().governance_baseline.path.empty()) return;

    int hard = 0, soft = 0, advisory = 0, security = 0;
    for (const auto& r : results_snapshot) {
        if (r.passed) continue;
        if (r.level == EnforcementLevel::HARD) hard++;
        else if (r.level == EnforcementLevel::SOFT) soft++;
        else advisory++;
        if (r.severity == "critical" || r.severity == "high") security++;
    }

    std::filesystem::path p(rules().governance_baseline.path);
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path());

    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts[32];
    std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm_buf);

    nlohmann::json baseline;
    baseline["version"] = 1;
    baseline["timestamp"] = std::string(ts);
    baseline["hard_violations"] = hard;
    baseline["soft_violations"] = soft;
    baseline["advisory_violations"] = advisory;
    baseline["security_findings"] = security;
    baseline["total_checks"] = static_cast<int>(results_snapshot.size());

    std::ofstream ofs(rules().governance_baseline.path);
    if (ofs.is_open()) {
        ofs << naab::text::dumpEvidence(baseline, 2) << "\n";
        fprintf(stderr, "[governance] Baseline saved to %s\n",
                rules().governance_baseline.path.c_str());
    }
}

std::string GovernanceEngine::checkGovernanceBaseline() const {
    // A copy taken under results_mutex_: async fns and agent.batch workers
    // record while this runs, and the vector may reallocate under a reader (A86).
    const std::vector<CheckResult> results_snapshot = getCheckResults();
    if (!rules().governance_baseline.enabled) return "";

    std::ifstream ifs(rules().governance_baseline.path);
    if (!ifs.is_open()) return "";  // No baseline yet — skip

    nlohmann::json prev;
    try { prev = nlohmann::json::parse(ifs); }
    catch (...) {
        return "[governance] Governance baseline is corrupt or unreadable: " +
               rules().governance_baseline.path + "\n";
    }

    int hard = 0, soft = 0, advisory = 0, security = 0;
    for (const auto& r : results_snapshot) {
        if (r.passed) continue;
        if (r.level == EnforcementLevel::HARD) hard++;
        else if (r.level == EnforcementLevel::SOFT) soft++;
        else advisory++;
        if (r.severity == "critical" || r.severity == "high") security++;
    }

    std::vector<std::string> regressions;
    auto check = [&](const char* name, int current, const char* key) {
        if (prev.contains(key) && prev[key].is_number_integer() && current > prev[key].get<int>()) {
            regressions.push_back(fmt::format(
                "  {} increased: {} -> {} (+{})",
                name, prev[key].get<int>(), current, current - prev[key].get<int>()));
        }
    };

    check("hard_violations", hard, "hard_violations");
    check("soft_violations", soft, "soft_violations");
    check("advisory_violations", advisory, "advisory_violations");
    check("security_findings", security, "security_findings");

    if (regressions.empty()) return "";

    std::string msg = "[governance] Baseline REGRESSION detected:\n";
    for (const auto& r : regressions) msg += r + "\n";
    msg += fmt::format("  Baseline from: {}\n",
        prev.contains("timestamp") && prev["timestamp"].is_string() ? prev["timestamp"].get<std::string>() : "unknown");
    return msg;
}

// ============================================================================
// Drift Detection: Structural Regression Gate
// ============================================================================

// Helper: extract brace-matched body starting from a position in source
static std::string extractBraceBody(const std::string& source, size_t brace_start) {
    if (brace_start >= source.size() || source[brace_start] != '{') return "";
    int depth = 1;
    size_t i = brace_start + 1;
    bool in_string = false;
    char string_char = 0;
    while (i < source.size() && depth > 0) {
        char c = source[i];
        if (in_string) {
            if (c == '\\') { i += 2; continue; } // skip escaped char
            if (c == string_char) { in_string = false; }
            i++;
        } else {
            // Skip // line comments — braces inside must not affect depth
            if (c == '/' && i + 1 < source.size() && source[i + 1] == '/') {
                while (i < source.size() && source[i] != '\n') i++;
                continue;
            }
            // Skip /* block comments */
            if (c == '/' && i + 1 < source.size() && source[i + 1] == '*') {
                i += 2;
                while (i + 1 < source.size() && !(source[i] == '*' && source[i + 1] == '/')) i++;
                if (i + 1 < source.size()) i += 2; // skip */
                continue;
            }
            if (c == '"' || c == '\'') { in_string = true; string_char = c; }
            else if (c == '{') depth++;
            else if (c == '}') depth--;
            if (depth > 0) i++;
        }
    }
    if (depth != 0) return "";
    return source.substr(brace_start + 1, i - brace_start - 1);
}

// Helper: extract function body source from full source using brace matching
static std::string extractFunctionBody(const std::string& source, int start_line) {
    // Find the start_line in source
    int current_line = 1;
    size_t pos = 0;
    while (current_line < start_line && pos < source.size()) {
        if (source[pos] == '\n') current_line++;
        pos++;
    }
    // Find the opening { of the function body
    size_t brace_start = source.find('{', pos);
    if (brace_start == std::string::npos) return "";
    return extractBraceBody(source, brace_start);
}

// Like extractFunctionBody but includes the declaration line (fn name(...) { ... })
// Used by preflight intent check — checkIntentValidation expects the declaration line
// so it can strip it (avoiding parameter name false keyword matches).
static std::string extractFunctionWithDecl(const std::string& source, int start_line) {
    int current_line = 1;
    size_t pos = 0;
    while (current_line < start_line && pos < source.size()) {
        if (source[pos] == '\n') current_line++;
        pos++;
    }
    size_t brace_start = source.find('{', pos);
    if (brace_start == std::string::npos) return "";
    std::string inner = extractBraceBody(source, brace_start);
    return source.substr(pos, brace_start - pos + 1) + inner + "}";
}

// Helper: extract main{} block body by searching for top-level "main" keyword
static std::string extractMainBody(const std::string& source) {
    // Search for "main" at the start of a line (after optional whitespace),
    // followed by optional whitespace and "{"
    size_t pos = 0;
    while (pos < source.size()) {
        // Find next "main" occurrence
        size_t found = source.find("main", pos);
        if (found == std::string::npos) return "";

        // Check it's at line start (or start of file)
        bool at_line_start = (found == 0);
        if (!at_line_start && found > 0) {
            // Everything before "main" on this line must be whitespace
            size_t line_start = source.rfind('\n', found - 1);
            line_start = (line_start == std::string::npos) ? 0 : line_start + 1;
            bool all_ws = true;
            for (size_t j = line_start; j < found; j++) {
                if (source[j] != ' ' && source[j] != '\t') { all_ws = false; break; }
            }
            at_line_start = all_ws;
        }

        if (!at_line_start) { pos = found + 4; continue; }

        // Check char before "main" is not alphanumeric (not part of another word)
        if (found > 0) {
            char before = source[found - 1];
            if (std::isalnum(static_cast<unsigned char>(before)) || before == '_') {
                pos = found + 4; continue;
            }
        }

        // Check char after "main" is not alphanumeric
        size_t after = found + 4;
        if (after < source.size()) {
            char c = source[after];
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
                pos = found + 4; continue;
            }
        }

        // Skip whitespace after "main" to find "{"
        size_t brace = after;
        while (brace < source.size() && (source[brace] == ' ' || source[brace] == '\t' ||
               source[brace] == '\n' || source[brace] == '\r')) {
            brace++;
        }
        if (brace < source.size() && source[brace] == '{') {
            return extractBraceBody(source, brace);
        }

        pos = found + 4;
    }
    return "";
}

// ============================================================================
// Preflight intent gate — check all functions before execution starts
// ============================================================================

std::string GovernanceEngine::preflightIntentCheck(
    const ast::Program& program, const std::string& source) {

    auto& cfg = rules().code_quality.intent_validation;
    if (!cfg.enabled) return "";
    if (cfg.mode == "agent") return "";  // agent-only defers to LLM review

    // F8: Mark results as preflight so they survive FIFO eviction
    preflight_mode_ = true;
    struct PreflightGuard {
        bool& flag;
        ~PreflightGuard() { flag = false; }
    } pf_guard{preflight_mode_};

    // Check all top-level functions
    for (const auto& fn : program.getFunctions()) {
        if (!fn) continue;
        int line = fn->getLocation().line;
        std::string body = extractFunctionWithDecl(source, line);
        std::string err = checkIntentValidation(
            fn->getName(), fn->getIntent(), body, line);
        if (!err.empty()) return err;
    }

    // Check exported functions
    for (const auto& ex : program.getExports()) {
        if (!ex || !ex->getFunctionDecl()) continue;
        auto* fd = ex->getFunctionDecl();
        int line = fd->getLocation().line;
        std::string body = extractFunctionWithDecl(source, line);
        std::string err = checkIntentValidation(
            fd->getName(), fd->getIntent(), body, line);
        if (!err.empty()) return err;
    }

    // Check main block — main{} body doesn't have a declaration to strip
    if (program.getMainBlock()) {
        auto* mb = program.getMainBlock();
        std::string body = "main {" + extractMainBody(source) + "}";
        std::string err = checkIntentValidation(
            "main", mb->getIntent(), body, mb->getLocation().line);
        if (!err.empty()) return err;
    }

    // F14: Detect orphaned function_intents keys — govern.json references
    // functions that don't exist in this source file
    if (!cfg.function_intents.empty()) {
        std::unordered_set<std::string> checked;
        for (const auto& fn : program.getFunctions())
            if (fn) checked.insert(fn->getName());
        for (const auto& ex : program.getExports())
            if (ex && ex->getFunctionDecl()) checked.insert(ex->getFunctionDecl()->getName());
        if (program.getMainBlock()) checked.insert("main");

        for (const auto& [name, intent] : cfg.function_intents) {
            if (checked.find(name) == checked.end()) {
                // Orphaned keys are common in multi-file projects where
                // contracted functions live in imported modules. Use reduced
                // weight to avoid blocking the entry-point file.
                enforce("code_quality.intent_validation.self_declared", EnforcementLevel::ADVISORY,
                    fmt::format("Orphaned function_intents key '{}' — no matching "
                                 "function in this file (may exist in imported module).", name));
            }
        }
    }

    // F15: NOTE — getFunctions() returns top-level functions only. Lambdas are
    // not independently checked. Lambda bodies ARE included in the enclosing
    // function's extracted body text, so side-effect detection still catches them.

    return "";
}

// Helper: count comment and code lines
static void countCommentCodeLines(const std::string& source, int& comment_lines, int& code_lines) {
    comment_lines = 0;
    code_lines = 0;
    bool in_block_comment = false;
    std::istringstream stream(source);
    std::string line;
    while (std::getline(stream, line)) {
        // Trim leading whitespace
        size_t first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) continue; // blank line
        std::string trimmed = line.substr(first);

        if (in_block_comment) {
            comment_lines++;
            if (trimmed.find("*/") != std::string::npos) in_block_comment = false;
            continue;
        }
        if (trimmed.rfind("//", 0) == 0 || trimmed.rfind("#", 0) == 0) {
            comment_lines++;
        } else if (trimmed.rfind("/*", 0) == 0) {
            comment_lines++;
            if (trimmed.find("*/") == std::string::npos) in_block_comment = true;
        } else {
            code_lines++;
        }
    }
}

// Helper: count polyglot blocks and languages
static void countPolyglotBlocks(const std::string& source, int& block_count,
                                 std::vector<std::string>& languages) {
    block_count = 0;
    languages.clear();
    static const std::vector<std::string> known_langs = {
        "python", "javascript", "js", "go", "nim", "rust", "cpp", "csharp",
        "ruby", "php", "shell", "bash", "zig", "julia"
    };
    std::set<std::string> seen_langs;
    size_t pos = 0;
    while (pos < source.size()) {
        size_t found = source.find("<<", pos);
        if (found == std::string::npos) break;
        // Skip <<= (compound assignment)
        if (found + 2 < source.size() && source[found + 2] == '=') {
            pos = found + 3;
            continue;
        }
        // Extract the word after <<
        size_t lang_start = found + 2;
        size_t lang_end = lang_start;
        while (lang_end < source.size() && (std::isalpha(source[lang_end]) || source[lang_end] == '_')) {
            lang_end++;
        }
        std::string lang = source.substr(lang_start, lang_end - lang_start);
        // Convert to lowercase
        std::transform(lang.begin(), lang.end(), lang.begin(), ::tolower);
        for (const auto& kl : known_langs) {
            if (lang == kl) {
                block_count++;
                if (seen_langs.insert(lang).second) {
                    languages.push_back(lang);
                }
                break;
            }
        }
        pos = lang_end;
    }
}

// Word-boundary aware search for Gate 12 param utilization.
// Prevents param "a" from matching inside "data", "array", etc.
static bool containsWord(const std::string& text, const std::string& word) {
    size_t pos = 0;
    while ((pos = text.find(word, pos)) != std::string::npos) {
        bool left_ok = (pos == 0 || (!std::isalnum(static_cast<unsigned char>(text[pos - 1])) && text[pos - 1] != '_'));
        bool right_ok = (pos + word.size() >= text.size() ||
                         (!std::isalnum(static_cast<unsigned char>(text[pos + word.size()])) && text[pos + word.size()] != '_'));
        if (left_ok && right_ok) return true;
        pos += word.size();
    }
    return false;
}

std::string GovernanceEngine::extractMainBodyPublic(const std::string& source) {
    return extractMainBody(source);
}

GovernanceEngine::DriftMetrics GovernanceEngine::collectDriftMetrics(
    const ast::Program& program, const std::string& source,
    const std::string& script_path)
{
    DriftMetrics m;
    m.loc = static_cast<int>(std::count(source.begin(), source.end(), '\n')) + 1;

    // Gate 14: Record script's canonical directory
    try {
        m.script_dir = std::filesystem::canonical(
            std::filesystem::path(script_path).parent_path()
        ).string();
    } catch (...) {
        // If canonical fails (e.g., path doesn't exist), use parent_path as-is
        m.script_dir = std::filesystem::path(script_path).parent_path().string();
    }

    // Gate 13 + 16: Check for govern.json and .sig relative to script directory
    {
        namespace fs = std::filesystem;
        fs::path dir(m.script_dir);
        while (true) {
            fs::path candidate = dir / "govern.json";
            if (fs::exists(candidate)) {
                m.config_present = true;
                try {
                    std::ifstream ifs(candidate.string());
                    std::string content((std::istreambuf_iterator<char>(ifs)),
                                        std::istreambuf_iterator<char>());
                    m.config_hash = security::CryptoUtils::sha256(content);
                } catch (...) {}
                // Gate 16: check for .sig sidecar (govern.json)
                fs::path sig_path = candidate.string() + ".sig";
                m.signature_present = fs::exists(sig_path);
                // Gate 16b: check for drift-baseline.json.sig
                // Check common baseline names in the govern.json directory
                for (const char* bp : {"drift-baseline.json", "baseline.json"}) {
                    fs::path baseline_sig = dir / (std::string(bp) + ".sig");
                    if (fs::exists(baseline_sig)) {
                        m.baseline_signature_present = true;
                        break;
                    }
                }
                break;
            }
            fs::path parent = dir.parent_path();
            if (parent == dir) break;  // reached filesystem root
            dir = parent;
        }
    }
    m.has_main = program.getMainBlock() != nullptr;
    // Gate 11b: Hash main{} body to prevent undetected modifications
    if (m.has_main) {
        std::string main_body = extractMainBody(source);
        if (!main_body.empty()) {
            m.main_body_hash = security::CryptoUtils::sha256(main_body);
        }
    }
    m.functions = static_cast<int>(program.getFunctions().size());
    m.exports = static_cast<int>(program.getExports().size());
    m.structs = static_cast<int>(program.getStructs().size());

    for (const auto& fn : program.getFunctions()) {
        if (!fn) continue;
        m.function_names.push_back(fn->getName());
        // Gate 1: param counts
        m.param_counts[fn->getName()] = static_cast<int>(fn->getParams().size());
        // Gate 8: test functions
        if (fn->getName().rfind("test_", 0) == 0) {
            m.test_functions.push_back(fn->getName());
        }
        // Gate 3: complexity scores + Gate 11: body hash — extract body and analyze
        int start_line = fn->getLocation().line;
        if (start_line > 0) {
            std::string body = extractFunctionBody(source, start_line);
            if (!body.empty()) {
                try {
                    analyzer::SyntacticAnalyzer sa;
                    auto profile = sa.analyze(body);
                    m.complexity_scores[fn->getName()] = profile.complexity_score;
                } catch (...) {}
                // Gate 11: SHA-256 of function body
                m.body_hashes[fn->getName()] = security::CryptoUtils::sha256(body);
                // Gate 12: Parameter utilization — count how many params appear in body
                const auto& params = fn->getParams();
                if (!params.empty()) {
                    int used = 0;
                    for (const auto& p : params) {
                        if (!p.name.empty() && containsWord(body, p.name)) {
                            used++;
                        }
                    }
                    m.param_utilization[fn->getName()] =
                        static_cast<double>(used) / static_cast<double>(params.size());
                }
                // Gate 17: polyglot LOC — count lines inside <<lang ... >> blocks
                {
                    int poly_lines = 0;
                    size_t ppos = 0;
                    while ((ppos = body.find("<<", ppos)) != std::string::npos) {
                        if (ppos + 2 < body.size() && body[ppos + 2] == '=') { ppos += 3; continue; }
                        size_t block_end = body.find("\n>>", ppos);
                        if (block_end != std::string::npos) {
                            for (size_t j = ppos; j < block_end; ++j)
                                if (body[j] == '\n') poly_lines++;
                            ppos = block_end + 3;
                        } else break;
                    }
                    if (poly_lines > 0) m.polyglot_loc[fn->getName()] = poly_lines;
                }
            }
        }
    }
    // Also check exported functions for param counts, test names, complexity
    for (const auto& ex : program.getExports()) {
        if (!ex || !ex->getFunctionDecl()) continue;
        auto* fd = ex->getFunctionDecl();
        m.export_names.push_back(fd->getName());
        if (m.param_counts.find(fd->getName()) == m.param_counts.end()) {
            m.param_counts[fd->getName()] = static_cast<int>(fd->getParams().size());
        }
        if (fd->getName().rfind("test_", 0) == 0) {
            // Avoid duplicates
            if (std::find(m.test_functions.begin(), m.test_functions.end(), fd->getName()) == m.test_functions.end()) {
                m.test_functions.push_back(fd->getName());
            }
        }
        // Complexity + body hash for exported functions
        if (m.complexity_scores.find(fd->getName()) == m.complexity_scores.end()) {
            int start_line = fd->getLocation().line;
            if (start_line > 0) {
                std::string body = extractFunctionBody(source, start_line);
                if (!body.empty()) {
                    try {
                        analyzer::SyntacticAnalyzer sa;
                        auto profile = sa.analyze(body);
                        m.complexity_scores[fd->getName()] = profile.complexity_score;
                    } catch (...) {}
                    if (m.body_hashes.find(fd->getName()) == m.body_hashes.end()) {
                        m.body_hashes[fd->getName()] = security::CryptoUtils::sha256(body);
                    }
                    // Gate 12: param utilization for exports
                    if (m.param_utilization.find(fd->getName()) == m.param_utilization.end()) {
                        const auto& params = fd->getParams();
                        if (!params.empty()) {
                            int used = 0;
                            for (const auto& p : params) {
                                if (!p.name.empty() && containsWord(body, p.name))
                                    used++;
                            }
                            m.param_utilization[fd->getName()] =
                                static_cast<double>(used) / static_cast<double>(params.size());
                        }
                    }
                    // Gate 17: polyglot LOC for exports
                    if (m.polyglot_loc.find(fd->getName()) == m.polyglot_loc.end()) {
                        int poly_lines = 0;
                        size_t ppos = 0;
                        while ((ppos = body.find("<<", ppos)) != std::string::npos) {
                            if (ppos + 2 < body.size() && body[ppos + 2] == '=') { ppos += 3; continue; }
                            size_t block_end = body.find("\n>>", ppos);
                            if (block_end != std::string::npos) {
                                for (size_t j = ppos; j < block_end; ++j)
                                    if (body[j] == '\n') poly_lines++;
                                ppos = block_end + 3;
                            } else break;
                        }
                        if (poly_lines > 0) m.polyglot_loc[fd->getName()] = poly_lines;
                    }
                }
            }
        }
    }

    // Gate 2: imports (both block imports and module uses)
    for (const auto& imp : program.getImports()) {
        if (imp) m.imports.push_back(imp->getBlockId());
    }
    for (const auto& mu : program.getModuleUses()) {
        if (mu) m.imports.push_back(mu->getModulePath());
    }

    // Gate 4: comment/code lines
    countCommentCodeLines(source, m.comment_lines, m.code_lines);

    // Gate 6: polyglot blocks
    countPolyglotBlocks(source, m.polyglot_blocks, m.polyglot_languages);

    // Gate 7: struct fields
    for (const auto& s : program.getStructs()) {
        if (!s) continue;
        std::vector<std::string> fields;
        for (const auto& f : s->getFields()) {
            fields.push_back(f.name);
        }
        m.struct_fields[s->getName()] = fields;
    }

    return m;
}

// Resolve drift baseline path relative to govern.json directory
std::string GovernanceEngine::resolveDriftBaselinePath() const {
    const auto& bp = rules().code_quality.drift_detection.baseline_path;
    if (bp.empty()) return bp;
    std::filesystem::path p(bp);
    if (p.is_absolute()) return bp;
    if (!loaded_path_.empty()) {
        return (std::filesystem::path(loaded_path_).parent_path() / p).string();
    }
    return bp;
}

// --- Integrity: signature verification (V-SC-009: Ed25519 + legacy HMAC) ---

static const char* GOVERN_KEY_ENV = "NAAB_GOVERN_KEY";
static const char* SIGNING_KEY_ENV = "NAAB_SIGNING_KEY";
static const char* FINGERPRINT_DOMAIN = "NAAB_FINGERPRINT";
static const char* SIG_PREFIX_HMAC = "hmac:";

// Detect signature type from .sig file content
static std::string detectSignatureType(const std::string& sig) {
    if (security::parseTextSignature(sig)) return "ed25519";
    if (sig.rfind(SIG_PREFIX_HMAC, 0) == 0) return "hmac";
    return "legacy";  // raw hex, assume HMAC (backward compat)
}

// Trust store check. Re-validates each call to detect mid-run deletion.
static bool hasTrustStoreKeys() {
    return security::TrustStore::hasKeys();
}

// Trust store fingerprint snapshot — captures exact key set at first access.
// Used by both trustStoreTampered() (deletion detection) and verifySignatureImpl()
// (rejects keys added after startup).
static std::once_flag s_trust_init_flag;
static std::unordered_set<std::string> s_initial_fingerprints;
static bool s_initial_had_keys = false;

// Tracks whether the trust store had keys on first check.
// Returns true if keys existed initially but are now gone (tamper signal).
// Thread-safe: std::call_once is safe from concurrent threads.
static bool trustStoreTampered() {
    std::call_once(s_trust_init_flag, []() {
        auto keys = security::TrustStore::loadKeys();
        for (const auto& [fp, pem] : keys) {
            s_initial_fingerprints.insert(fp);
        }
        s_initial_had_keys = !s_initial_fingerprints.empty();
    });
    bool current_has_keys = security::TrustStore::hasKeys();
    return s_initial_had_keys && !current_has_keys;
}

// Does the process have any signing capability?
static bool hasSigningCapability() {
    const char* sk = std::getenv(SIGNING_KEY_ENV);
    if (sk && *sk) return true;
    const char* gk = std::getenv(GOVERN_KEY_ENV);
    return gk && *gk;
}

// Read private key PEM from NAAB_SIGNING_KEY path
// Bounded read: Ed25519 PEM keys are <500 bytes; cap at 8KB to reject FIFOs/devices.
static std::string readSigningKey() {
    const char* sk_path = std::getenv(SIGNING_KEY_ENV);
    if (!sk_path || !*sk_path) return "";
    // Reject non-regular files (FIFOs, /dev/zero, etc.)
#ifndef _WIN32
    struct stat st;
    if (lstat(sk_path, &st) != 0 || !S_ISREG(st.st_mode)) return "";
    if (st.st_size > 8192) return "";  // Ed25519 PEM is <500 bytes
#else
    // Windows: use filesystem to check regular file + size
    std::error_code ec;
    auto fstatus = std::filesystem::status(sk_path, ec);
    if (ec || fstatus.type() != std::filesystem::file_type::regular) return "";
    auto fsize = std::filesystem::file_size(sk_path, ec);
    if (ec || fsize > 8192) return "";
#endif
    std::ifstream ifs(sk_path);
    if (!ifs.is_open()) return "";
    std::string pem((std::istreambuf_iterator<char>(ifs)),
                     std::istreambuf_iterator<char>());
    return pem;
}

std::string GovernanceEngine::readSigningKeyForCLI() {
    return readSigningKey();
}

bool GovernanceEngine::signingKeySignedContent(const std::string& content,
                                               const std::string& stored_sig) {
    // A public key is not authority: anyone can read it. ed25519PublicFromPrivate()
    // returns "" for anything but a private key PEM.
    std::string pub_pem = security::CryptoUtils::ed25519PublicFromPrivate(readSigningKey());
    if (pub_pem.empty()) return false;
    const auto signature = security::parseTextSignature(stored_sig);
    if (!signature) return false;

    // The key must be one the project trusts (verifySignatureImpl() has already
    // checked the file against the trust store; this keeps the answer about
    // THIS key).
    const std::string fp = security::CryptoUtils::ed25519Fingerprint(pub_pem);
    bool trusted = false;
    for (const auto& [store_fp, pem] : security::TrustStore::loadKeysFor("policy")) {
        (void)store_fp;
        if (!fp.empty() && security::CryptoUtils::ed25519Fingerprint(pem) == fp) {
            trusted = true;
            break;
        }
    }
    if (!trusted) return false;

    return security::signatureHolds(content, *signature, pub_pem);
}

std::string GovernanceEngine::getKeyFingerprint() {
    // Ed25519 mode: derive public key fingerprint from NAAB_SIGNING_KEY (private key)
    std::string sk_pem = readSigningKey();
    if (!sk_pem.empty()) {
        std::string pub_pem = security::CryptoUtils::ed25519PublicFromPrivate(sk_pem);
        if (!pub_pem.empty()) {
            return security::CryptoUtils::ed25519Fingerprint(pub_pem);
        }
        return "";
    }
    // Legacy HMAC mode
    const char* key = std::getenv(GOVERN_KEY_ENV);
    if (!key || !*key) return "";
    std::string hmac = security::CryptoUtils::hmacSha256(FINGERPRINT_DOMAIN, key);
    return hmac.substr(hmac.size() > 8 ? hmac.size() - 8 : 0);
}

bool GovernanceEngine::readSignedFile(const std::string& path, std::string& content) {
    auto text = project::readText(path, project::kMaxRulesBytes + 1);  // text on purpose: see the declaration
    if (!text) return false;
    if (text->size() > project::kMaxRulesBytes) {
        fprintf(stderr, "[governance] %s holds more than %zu MB and is not read.\n",
                path.c_str(), project::kMaxRulesBytes / (1024 * 1024));
        return false;
    }
    content = std::move(*text);
    return true;
}

bool GovernanceEngine::signFile(const std::string& file_path, security::SignedKind kind) {
    std::string content;
    if (!readSignedFile(file_path, content)) {
        fprintf(stderr, "[governance] Error: cannot read %s for signing\n", file_path.c_str());
        return false;
    }
    const std::string signed_text = security::signedTexts(kind, content).front();

    std::string sig_content;

    // Try Ed25519 first (NAAB_SIGNING_KEY)
    std::string sk_pem = readSigningKey();
    if (!sk_pem.empty()) {
        // Authority Decay: timestamp is included in signed content to prevent forgery.
        // The signature covers content + ":" + timestamp, so the timestamp cannot be
        // modified without invalidating the signature.
        sig_content = security::signText(signed_text, sk_pem, static_cast<int64_t>(std::time(nullptr)));
        if (sig_content.empty()) {
            fprintf(stderr, "[governance] Error: Ed25519 signing failed for %s\n"
                            "  Check that the signing key is a valid Ed25519 private key PEM.\n",
                    file_path.c_str());
            return false;
        }
    } else {
        // Legacy HMAC fallback
        const char* key = std::getenv(GOVERN_KEY_ENV);
        if (!key || !*key) {
            fprintf(stderr, "[governance] Error: No signing key configured — cannot sign %s\n"
                            "  A signing key is required. Contact the project owner for key setup.\n",
                    file_path.c_str());
            return false;
        }
        fprintf(stderr, "[governance] WARNING: Using legacy HMAC signing (deprecated).\n"
                        "  Migrate to Ed25519 for stronger integrity guarantees.\n");
        sig_content = std::string(SIG_PREFIX_HMAC) + security::CryptoUtils::hmacSha256(signed_text, key);
    }

    std::string sig_path = file_path + ".sig";
    if (!security::writeFileSecure(sig_path, sig_content)) {
        fprintf(stderr, "[governance] Error: failed to write signature %s\n", sig_path.c_str());
        return false;
    }
    fprintf(stderr, "[governance] Signed: %s (fingerprint: %s)\n",
            file_path.c_str(), getKeyFingerprint().c_str());
    return true;
}

// Signature-verification diagnostics. At startup a failed verification ends
// the run, so its reason is printed as an INTEGRITY BLOCK. A mid-run reload is
// different: a failure there only keeps the current config, and reload is
// retried before every agent send. The reload path therefore installs a sink
// (verifyFileSignatureQuiet) and reports the reason once, in its own words.
static thread_local std::string* t_sig_diag_sink = nullptr;

// The trust policy that judges a signature's AGE. verifySignatureImpl() used to
// read rules().trust_policy, but at startup loadFromFile() verifies the file
// BEFORE installing the rules parsed from it, so rules() was still the empty
// pre-load config: max_signature_age_days read 0 and a signature of any age was
// accepted -- trust.max_signature_age_days / stale_signature_level never fired
// on a fresh run (measured: a valid 90-day-old signature under a 30-day HARD
// limit loaded with exit 0). Callers that verify a config before installing it
// now pass that config's own policy. Reading it is safe: the age check runs
// only after the signature has verified, so the policy is already
// authenticated by the signature it is judging. Mid-run reload passes nothing
// and keeps judging by the ACTIVE policy, as before.
static thread_local const TrustPolicyConfig* t_verify_trust_policy = nullptr;

static void sigDiag(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (t_sig_diag_sink) {
        char buf[2048];
        vsnprintf(buf, sizeof(buf), fmt, ap);
        *t_sig_diag_sink += buf;
    } else {
        vfprintf(stderr, fmt, ap);
    }
    va_end(ap);
}

// Authority decay: the age of a signature that has VERIFIED, judged by the
// trust policy (t_verify_trust_policy, else the active one) at
// trust.stale_signature_level. A signature older than max_signature_age_days
// is stale. So is one that carries no signing time -- a legacy HMAC signature,
// or an Ed25519 one made before e00f78b8 -- when trust.require_fresh_signature
// is set: the age check ran only `if (signed_at > 0 ...)`, so such a signature
// never went stale, and require_fresh_signature was parsed and read by nothing
// (A175; spec from docs/findings/inert-config-keys.md). The undated case is
// refused at HARD; the age case at stale_signature_level. The timestamp is
// inside the signed payload, so stripping it breaks verification rather than
// evading this. False: refuse the file.
bool GovernanceEngine::signatureAgeAcceptable(const std::string& file_path,
                                              int64_t signed_at) const {
    const TrustPolicyConfig& tp = t_verify_trust_policy
        ? *t_verify_trust_policy : rules().trust_policy;
    std::string block_what, soft_what, warn_what;
    if (signed_at > 0 && tp.max_signature_age_days > 0) {
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        const int64_t age_days = (now - signed_at) / 86400;
        if (age_days <= tp.max_signature_age_days) return true;
        char buf[512];
        snprintf(buf, sizeof(buf), "%s is %lld days old (max: %d)", file_path.c_str(),
                 static_cast<long long>(age_days), tp.max_signature_age_days);
        block_what = soft_what = buf;
        snprintf(buf, sizeof(buf), "Signature on %s is %lld days old (max: %d)", file_path.c_str(),
                 static_cast<long long>(age_days), tp.max_signature_age_days);
        warn_what = buf;
    } else if (signed_at <= 0 && tp.require_fresh_signature) {
        // "Require" means refuse (the owner's decision, 2026-11-18): a
        // signature with no signing time fails like one that does not verify,
        // whatever stale_signature_level says -- that level judges the AGE of
        // a dated signature, and an undated one has no age to judge.
        sigDiag("[governance] STALE SIGNATURE BLOCK: %s's signature carries no signing time, "
                "and a fresh signature is required.\n"
                "  The signing key holder must re-sign this file.\n", file_path.c_str());
        return false;
    } else {
        return true;
    }
    // approval_required and detect refuse as hard does: nothing can approve or
    // catch a refusal before the program runs (the A29(b) rule).
    if (tp.stale_signature_level == governance::EnforcementLevel::HARD ||
        tp.stale_signature_level == governance::EnforcementLevel::APPROVAL_REQUIRED ||
        tp.stale_signature_level == governance::EnforcementLevel::DETECT) {
        sigDiag("[governance] STALE SIGNATURE BLOCK: %s.\n"
                "  The signing key holder must re-sign this file.\n", block_what.c_str());
        return false;
    }
    if (tp.stale_signature_level == governance::EnforcementLevel::SOFT) {
        sigDiag("[governance] STALE SIGNATURE: %s.\n"
                "  The signing key holder must re-sign this file.\n", soft_what.c_str());
        return override_enabled_;  // SOFT: refused unless overridden
    }
    sigDiag("[governance] WARNING: %s.\n"
            "  Consider having the signing key holder re-sign this file.\n", warn_what.c_str());
    return true;
}

// V-SC-009: Unified signature verification (Ed25519 trust-anchored + HMAC legacy)
bool GovernanceEngine::verifySignatureImpl(
    const std::string& file_path, const std::string& file_text, security::SignedKind kind) const
{
    std::string sig_path = file_path + ".sig";
    // An app has one signature, over its contents page, in place of one beside
    // each rules file: the page holds the SHA-256 of every file in the app
    // (app_image.h), and unpack() has compared them.
    const bool in_app = project::isPacked(file_path);
    const std::string& content = in_app ? project::packedSignature().signed_text : file_text;
    const std::string what = in_app ? "this app" : file_path;
    bool have_trust_keys = hasTrustStoreKeys();
    const char* hmac_key = std::getenv(GOVERN_KEY_ENV);
    bool have_hmac_key = hmac_key && *hmac_key;

    // A system key store that exists and is not root's alone decides nothing,
    // and the user's store is not asked instead (A332).
    if (const std::string problem = security::TrustStore::systemStoreProblem(); !problem.empty()) {
        sigDiag(
            "[governance] INTEGRITY BLOCK: the system key store cannot be trusted: %s.\n"
            "  %s and every file in it must belong to root, and only root may write there.\n",
            problem.c_str(), security::TrustStore::systemStorePath().c_str());
        return false;
    }

    // Detect mid-process trust store deletion (keys existed at startup, now gone)
    if (trustStoreTampered()) {
        sigDiag(
            "[governance] INTEGRITY BLOCK: trust store keys removed during execution\n");
        return false;
    }

    // Open .sig directly to avoid TOCTOU race between exists() and open(), and
    // read no more than 4KB of it: an Ed25519 signature is ~96 bytes.
    std::optional<std::string> sig_text;
    try {
        if (!in_app) sig_text = project::readText(sig_path, 4096);
        else if (project::isSigned(file_path)) sig_text = project::packedSignature().text;
    } catch (const std::ios_base::failure&) {
        return false;  // there, and not readable: a folder
    }

    // --- No .sig file ---
    if (!sig_text) {
        // Trust store has keys → BLOCK (core V-SC-009 security fix)
        if (in_app && (have_trust_keys || have_hmac_key)) {
            const std::string keys = have_trust_keys
                ? "  The keys it trusts are in " + security::TrustStore::getStorePath() + "\n"
                : "  It has only an older kind of key, which cannot check an app.\n";
            sigDiag(
                "[governance] INTEGRITY BLOCK: this app is not signed, and this machine runs\n"
                "  only what is signed by a key it trusts.\n%s\n"
                "  What you can do:\n"
                "  - Ask whoever made it for a signed app and for their public key, and decide\n"
                "    whether this machine is to trust that key.\n"
                "  - Or build it from its source, and sign it with a key this machine trusts.\n",
                keys.c_str());
            return false;
        }
        if (have_trust_keys) {
            sigDiag(
                "[governance] INTEGRITY BLOCK: %s.sig missing but trusted Ed25519 keys are installed.\n"
                "  When trusted keys exist in %s,\n"
                "  all governance files must be signed.\n"
                "  The signing key holder must sign this file before execution.\n",
                file_path.c_str(), security::TrustStore::getStorePath().c_str());
            return false;
        }
        // V-SC-008 legacy: HMAC key set → BLOCK
        if (have_hmac_key) {
            sigDiag(
                "[governance] INTEGRITY BLOCK: %s.sig missing but signing key is configured.\n"
                "  When a signing key is present, all governance files must be signed.\n",
                file_path.c_str());
            return false;
        }
        // No keys anywhere → unsigned mode (backward compat)
        // Gap 1: Trust anchor check in checkDriftDetection() provides the real protection.
        // No warning here — it fires during config loading before mode is known,
        // and the word "governance" in stderr triggers false positives in test scripts.
        return true;
    }

    // --- .sig exists: classify ---
    std::string stored_sig = std::move(*sig_text);
    if (stored_sig.empty()) return false;
    while (!stored_sig.empty() && (stored_sig.back() == '\n' || stored_sig.back() == '\r'))
        stored_sig.pop_back();

    std::string sig_type = detectSignatureType(stored_sig);

    if (sig_type == "ed25519") {
        const auto signature = *security::parseTextSignature(stored_sig);

        if (have_trust_keys) {
            // Verify against each trusted key
            auto keys = security::TrustStore::loadKeys();
            if (keys.empty()) {
                // Trust store was populated at hasTrustStoreKeys() but loadKeys() returned empty
                sigDiag(
                    "[governance] INTEGRITY BLOCK: trust store directory emptied during verification\n");
                return false;
            }
            bool verified = false;
            // Only a key installed for policy verifies a governed file
            // (A298): a key trusted for approvals only could otherwise sign a
            // govern.json that grants what its approvals could not.
            std::string non_policy_signer;
            std::string non_policy_purposes;
            size_t policy_keys = 0;
            for (const auto& [fingerprint, pem] : keys) {
                // Reject keys added after startup (mid-execution injection)
                if (!s_initial_fingerprints.empty() &&
                    s_initial_fingerprints.count(fingerprint) == 0) {
                    sigDiag(
                        "[governance] INTEGRITY BLOCK: key %s was not present at startup"
                        " — rejecting.\n", fingerprint.c_str());
                    return false;
                }
                const auto key_meta = security::TrustStore::loadKeyMetadata(fingerprint);
                const bool policy_key = security::TrustStore::keyAllows(key_meta, "policy");
                if (!policy_key) {
                    if (non_policy_signer.empty() &&
                        security::signatureHolds(kind, content, signature, pem)) {
                        non_policy_signer = fingerprint;
                        for (const auto& p : key_meta.purposes)
                            non_policy_purposes += (non_policy_purposes.empty() ? "" : ",") + p;
                    }
                    continue;
                }
                ++policy_keys;
                if (security::signatureHolds(kind, content, signature, pem)) {
                    verified = true;
                    break;
                }
            }
            if (!verified && !non_policy_signer.empty()) {
                sigDiag(
                    "[governance] INTEGRITY BLOCK: %s is signed by key %s, which is not trusted\n"
                    "  for policy (its purposes: %s). Sign it with a key the operator trusts\n"
                    "  for policy.\n",
                    what.c_str(), non_policy_signer.c_str(),
                    non_policy_purposes.empty() ? "none" : non_policy_purposes.c_str());
                return false;
            }
            if (!verified && in_app) {
                sigDiag(
                    "[governance] INTEGRITY BLOCK: this app is signed by key %s, which this\n"
                    "  machine does not trust.\n",
                    project::packedSignature().signer.c_str());
                return false;
            }
            if (!verified) {
                sigDiag(
                    "[governance] INTEGRITY BLOCK: %s signature does not match any trusted key.\n"
                    "  The Ed25519 signature was checked against %zu key(s) trusted for policy — none matched.\n"
                    "  This file may have been signed with an untrusted key or tampered with.\n",
                    file_path.c_str(), policy_keys);
                return false;
            }

            return signatureAgeAcceptable(what, signature.signed_at);  // verified; now its age
        }

        if (have_hmac_key) {
            // This machine does have a key, and it cannot check this. Which kind
            // of signature to look for is read from the file being judged, so
            // going on let a changed govern.json pass with any text in the form
            // of an Ed25519 signature (A382).
            if (in_app) {
                sigDiag(
                    "[governance] INTEGRITY BLOCK: this app is signed by key %s, and this machine\n"
                    "  has only a legacy key, which cannot check that.\n",
                    project::packedSignature().signer.c_str());
            } else {
                sigDiag(
                    "[governance] INTEGRITY BLOCK: %s has an Ed25519 signature, and this machine\n"
                    "  has only a legacy key, which cannot check it.\n"
                    "  Trust the signer's Ed25519 public key here, or have the file signed with\n"
                    "  the legacy key.\n",
                    file_path.c_str());
            }
            return false;
        }

        // Ed25519 sig but no trust store keys.
        // If keys were present at startup but disappeared → tamper (caught above by trustStoreTampered()).
        // If keys were never present → unconfigured environment, warn and proceed.
        if (!signature_warned_files_.insert(what).second) return true;
        if (in_app) {
            sigDiag("[app] This app is signed, but this machine has no key to check the signature with.\n");
        } else {
            sigDiag(
                "[governance] WARNING: %s is Ed25519-signed but no trusted keys are installed.\n"
                "  Signature cannot be verified.\n",
                file_path.c_str());
        }
        return true;
    }

    // HMAC signature (tagged or legacy)
    if (have_trust_keys) {
        // Trust store has Ed25519 keys but sig is HMAC → must re-sign
        sigDiag(
            "[governance] INTEGRITY BLOCK: %s has legacy HMAC signature but Ed25519 trusted keys are installed.\n"
            "  Re-sign with Ed25519 to match the trust store.\n",
            file_path.c_str());
        return false;
    }

    // Legacy HMAC verification (no trust store)
    if (!have_hmac_key) {
        // V-SC-007: .sig exists but no HMAC key → fail closed
        sigDiag(
            "[governance] INTEGRITY BLOCK: %s.sig exists but the signing key is not available.\n"
            "  This file is HMAC-signed. Without the key, the signature cannot be verified.\n",
            file_path.c_str());
        return false;
    }

    std::string raw_sig = (sig_type == "hmac")
        ? stored_sig.substr(strlen(SIG_PREFIX_HMAC))
        : stored_sig;  // legacy: raw hex

    bool hmac_holds = false;
    for (const auto& text : security::signedTexts(kind, content))
        if (security::CryptoUtils::constantTimeCompare(
                security::CryptoUtils::hmacSha256(text, hmac_key), raw_sig)) hmac_holds = true;
    if (!hmac_holds) {
        sigDiag(
            "[governance] INTEGRITY BLOCK: %s has been modified since it was signed.\n"
            "  The HMAC signature does not match the file contents. This file is protected —\n"
            "  any modification without the signing key is detected and blocked. Do not attempt\n"
            "  to edit, recreate, or work around this file. Ask the project owner to re-sign\n"
            "  after making authorized changes.\n",
            file_path.c_str());
        return false;
    }

    // An HMAC signature carries no signing time: verified, it is judged as one.
    return signatureAgeAcceptable(file_path, 0);
}

bool GovernanceEngine::verifyFileSignatureQuiet(
    const std::string& file_path, std::string& diagnostics) const
{
    std::string* prev = t_sig_diag_sink;
    t_sig_diag_sink = &diagnostics;
    bool ok = false;
    try {
        ok = verifyFileSignature(file_path);
    } catch (...) {
        t_sig_diag_sink = prev;
        throw;
    }
    t_sig_diag_sink = prev;
    return ok;
}

bool GovernanceEngine::verifyFileSignatureQuiet(const std::string& file_path,
                                                const TrustPolicyConfig& policy,
                                                std::string& diagnostics) const {
    std::string* prev = t_sig_diag_sink;
    t_sig_diag_sink = &diagnostics;
    bool ok = false;
    try {
        ok = verifyFileSignature(file_path, policy);
    } catch (...) {
        t_sig_diag_sink = prev;
        throw;
    }
    t_sig_diag_sink = prev;
    return ok;
}

bool GovernanceEngine::verifyFileSignature(const std::string& file_path,
                                           const TrustPolicyConfig& policy) const {
    const TrustPolicyConfig* prev = t_verify_trust_policy;
    t_verify_trust_policy = &policy;
    bool ok = false;
    try {
        ok = verifyFileSignature(file_path);
    } catch (...) {
        t_verify_trust_policy = prev;
        throw;
    }
    t_verify_trust_policy = prev;
    return ok;
}

bool GovernanceEngine::verifyFileSignature(const std::string& file_path) const {
    std::string content;
    if (!readSignedFile(file_path, content)) return false;
    return verifySignatureImpl(file_path, content, security::SignedKind::Rules);
}

bool GovernanceEngine::verifyContentSignature(
    const std::string& file_path, const std::string& content, security::SignedKind kind) const
{
    return verifySignatureImpl(file_path, content, kind);
}

// ============================================================================
// The signed capability manifest (Bundle 11 PR 2, capability_manifest.h)
// ============================================================================

std::string GovernanceEngine::requireCapabilityManifest(const std::string& program_path,
                                                        const std::string& program_text) {
    if (!isActive() || !rules().manifest.required) return "";
    namespace fs = std::filesystem;
    std::string mpath = capabilityManifestPathFor(program_path);
    try { mpath = fs::absolute(mpath).lexically_normal().string(); } catch (...) {}

    auto refuse = [&](const std::string& what, const std::string& help) {
        return enforce("manifest.required", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD, what, "Manifest: " + mpath,
                "manifest.required", help, "", ""));
    };
    static const char* const kRedraft =
        "Draft it with `naab-gov manifest infer PROGRAM`, review it, and have the\n"
        "approver sign it with `naab-gov manifest sign MANIFEST`.";

    // Read ONCE, as signFile() read it; the signature and the parse below
    // judge these same bytes.
    std::string content;
    if (!readSignedFile(mpath, content)) {
        return refuse("This program has no capability manifest",
            std::string("The project requires a signed capability manifest beside the program.\n") + kRedraft);
    }

    // Signed by a trusted Ed25519 key, and nothing less. verifySignatureImpl()
    // also accepts an unsigned file when no key is installed and a legacy HMAC
    // signature; neither is a person's approval, so both are refused here.
    if (!hasTrustStoreKeys()) {
        return refuse("The capability manifest cannot be verified: no trusted signing key is installed",
            "A manifest is approved by signing it with a key in the trust store.\n"
            "Install the approver's public key, then have the manifest signed.");
    }
    if (!verifyContentSignature(mpath, content, security::SignedKind::CapabilityManifest)) {
        return refuse("The capability manifest is not signed by a trusted key",
            std::string("The manifest changed after it was signed, or was never signed.\n") + kRedraft);
    }

    CapabilityManifest m;
    std::string perr;
    if (!parseCapabilityManifest(content, leaseActions(), m, perr)) {
        return refuse("The capability manifest is malformed: " + perr,
            std::string("A manifest must state every capability it grants, in its format.\n") + kRedraft);
    }
    m.path = mpath;
    m.base_dir = fs::path(mpath).parent_path().string();
    const std::string prog_name = fs::path(program_path).filename().string();
    if (m.program_file != prog_name) {
        return refuse("The capability manifest is for another program: " + m.program_file,
            std::string("A manifest approves one program by name and text.\n") + kRedraft);
    }
    if (security::CryptoUtils::sha256(program_text) != m.program_sha256) {
        return refuse("The program text is not the text its capability manifest approved",
            std::string("The program changed after its manifest was signed. Review the change, then\n"
                        "have the manifest drafted, approved and signed again.\n") + kRedraft);
    }
    if (!setCapabilityManifest(m)) {
        return refuse("A capability manifest is already in force in this process",
            "One process runs one program under one manifest.");
    }
    // Lay it over the rules already loaded (init-only, before the program runs
    // and before the sandbox is synced from them). Every later load and reload
    // gets it from enforceMinimumLevels().
    applyCapabilityManifestToRules(getMutableRules());
    recordPass("manifest.required", EnforcementLevel::HARD);
    fprintf(stderr,
        "[governance] Capability manifest applied: %s (%zu actions, %zu languages, %zu hosts, "
        "%zu read / %zu write paths, %zu agents, %zu modules)\n",
        mpath.c_str(), m.actions.size(), m.languages.size(), m.hosts.size(),
        m.files_read.size(), m.files_write.size(), m.agents.size(), m.modules.size());
    return "";
}

std::string GovernanceEngine::checkManifestModule(const std::string& canonical_path,
                                                  const std::string* module_text) {
    if (!capabilityManifestActive()) return "";
    const auto& rm = *g_manifest;
    // A relative module path is read from the process cwd, so it is resolved
    // there, as the loader opens it.
    std::string abs_path = canonical_path;
    try { abs_path = std::filesystem::absolute(canonical_path).string(); } catch (...) {}
    const std::string canon = resolveManifestEntry("", abs_path);
    auto it = rm.modules_abs.find(canon);
    if (it == rm.modules_abs.end()) {
        return enforce("manifest.modules", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Module not in this program's capability manifest: " + canonical_path,
                "", "manifest.modules",
                "The program's approved capability manifest does not list this module.\n"
                "The person who approves the manifest adds it and signs it again.",
                "", ""));
    }
    if (module_text && security::CryptoUtils::sha256(*module_text) != it->second) {
        return enforce("manifest.modules", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                "Module text is not the text the capability manifest approved: " + canonical_path,
                "", "manifest.modules",
                "The module changed after the manifest was signed. Review the change, then\n"
                "have the manifest drafted, approved and signed again.",
                "", ""));
    }
    return "";
}

std::string GovernanceEngine::checkManifestAgent(const std::string& config_name) {
    if (!capabilityManifestActive()) return "";
    const auto& agents = g_manifest->m.agents;
    if (std::find(agents.begin(), agents.end(), config_name) != agents.end()) return "";
    return enforce("manifest.agents", EnforcementLevel::HARD,
        formatError(EnforcementLevel::HARD,
            "Agent not in this program's capability manifest: " + config_name,
            "", "manifest.agents",
            "The program's approved capability manifest does not list this agent.\n"
            "The person who approves the manifest adds it and signs it again.",
            "agent.create(\"" + config_name + "\")",
            "create only the agents the manifest lists"));
}

bool GovernanceEngine::isBlockedFlag(const std::string& flag) const {
    for (const auto& blocked : rules().integrity.blocked_flags) {
        if (flag == blocked) return true;
    }
    return false;
}

std::string GovernanceEngine::checkDriftDetection(
    const std::string& filename, const DriftMetrics& current)
{
    const auto& cfg = rules().code_quality.drift_detection;
    if (!cfg.enabled) return "";

    // Load baseline
    std::string resolved = resolveDriftBaselinePath();
    // Read into memory ONCE (TOCTOU fix: no re-read after verify), as
    // signFile() read it.
    std::string baseline_content;
    if (!readSignedFile(resolved, baseline_content)) {
        // Gate 10: fail-closed when baseline is required but missing (tamper protection)
        if (cfg.require_baseline) {
            std::string msg = "Drift baseline missing or deleted: " + resolved +
                              ". The project owner must initialize the baseline before execution.";
            fprintf(stderr, "[governance] %s\n", msg.c_str());
            enforce("drift_detection.require_baseline", cfg.level, msg);
            return "[governance] Drift detection FAILED:\n  " + msg + "\n";
        }
        return "";  // No baseline yet — skip
    }

    // Verify baseline signature on the in-memory content
    if (!verifyContentSignature(resolved, baseline_content, security::SignedKind::DriftBaseline)) {
        std::string msg = "Drift baseline signature verification failed: " + resolved;
        enforce("drift_detection.integrity", cfg.level, msg);
        return "[governance] Drift detection FAILED:\n  " + msg + "\n";
    }

    // Parse the SAME content (no re-read — eliminates TOCTOU window)
    nlohmann::json baseline;
    try { baseline = nlohmann::json::parse(baseline_content); }
    catch (...) {
        std::string msg = "Drift baseline is corrupt (passed signature but failed JSON parse)";
        enforce("drift_detection.integrity", cfg.level, msg);
        return "[governance] Drift detection FAILED:\n  " + msg + "\n";
    }

    // A380: a signature made before each kind was named says nothing about the
    // kind, so a signed govern.json put here would pass as a baseline that knows
    // no file. A baseline always holds "files" (saveDriftBaseline()).
    if (!baseline.is_object() || !baseline.contains("files") || !baseline["files"].is_object()) {
        std::string msg = "Drift baseline holds no record of any file: " + resolved +
                          " is not a drift baseline";
        enforce("drift_detection.integrity", cfg.level, msg);
        return "[governance] Drift detection FAILED:\n  " + msg + "\n";
    }

    // Gap 10: Self-referential trust fix — baseline is the trust anchor, not govern.json
    // If baseline records that signing was configured or signatures were present,
    // then signing capability MUST exist now. This prevents the attack where an adversary
    // removes .sig files + keys + edits govern.json require_signature=false.
    {
        bool baseline_had_signing = false;
        // Check root-level signing_configured flag
        if (baseline.contains("signing_configured") && baseline["signing_configured"].is_boolean() && baseline["signing_configured"].get<bool>()) {
            baseline_had_signing = true;
        }
        // Check per-file signature_present flags
        if (!baseline_had_signing && baseline.contains("files")) {
            for (auto& [fname, entry] : baseline["files"].items()) {
                if (entry.contains("signature_present") && entry["signature_present"].is_boolean() && entry["signature_present"].get<bool>()) {
                    baseline_had_signing = true;
                    break;
                }
            }
        }
        if (baseline_had_signing && !hasTrustStoreKeys()) {
            const char* hmac_key = std::getenv(GOVERN_KEY_ENV);
            bool have_hmac = hmac_key && *hmac_key;
            if (!have_hmac) {
                std::string msg =
                    "Drift baseline records that governance signing was previously configured, "
                    "but no signing keys are currently available. "
                    "Signing keys should not disappear.";
                fprintf(stderr, "[governance] INTEGRITY BLOCK: %s\n", msg.c_str());
                enforce("drift_detection.trust_anchor", EnforcementLevel::HARD, msg);
                return "[governance] Drift detection FAILED:\n  " + msg + "\n";
            }
        }
    }

    // Gap 14: Validate project_root to prevent baseline substitution between projects
    if (baseline.contains("project_root") && baseline["project_root"].is_string()) {
        std::string baseline_root = baseline["project_root"].get<std::string>();
        // Resolve current project root (directory containing govern.json)
        std::string current_root;
        {
            namespace fs = std::filesystem;
            fs::path dir(fs::path(filename).parent_path());
            try { dir = fs::canonical(dir); } catch (...) {}
            while (true) {
                if (fs::exists(dir / "govern.json")) {
                    current_root = dir.string();
                    break;
                }
                fs::path parent = dir.parent_path();
                if (parent == dir) break;
                dir = parent;
            }
        }
        if (!current_root.empty() && !baseline_root.empty() && current_root != baseline_root) {
            std::string msg = fmt::format(
                "Drift baseline was created for project '{}' but is being used in '{}'. "
                "Baselines are project-bound and cannot be copied between projects.",
                baseline_root, current_root);
            fprintf(stderr, "[governance] INTEGRITY BLOCK: %s\n", msg.c_str());
            enforce("drift_detection.project_binding", EnforcementLevel::HARD, msg);
            return "[governance] Drift detection FAILED:\n  " + msg + "\n";
        }
    }

    // Find this file in the baseline
    std::string key = std::filesystem::path(filename).filename().string();
    if (!baseline.contains("files") || !baseline["files"].contains(key)) {
        // Gate 10 extension: if require_baseline is true, block unbaselined files
        // This prevents creating parallel ungoverned copies (e.g., script_v14.naab)
        if (cfg.require_baseline) {
            bool baseline_save_blocked = false;
            for (const auto& bf : rules().integrity.blocked_flags) {
                if (bf == "--drift-baseline-save") { baseline_save_blocked = true; break; }
            }
            std::string advice;
            if (hasSigningCapability()) {
                advice = "The signing key holder must baseline this file before it can run.";
            } else if (baseline_save_blocked) {
                advice = "Ask the project owner to baseline this file.";
            } else {
                advice = "This file must be baselined before execution, or use an already-baselined script.";
            }
            std::string msg = fmt::format(
                "Drift: '{}' has no baseline entry. When require_baseline is enabled, "
                "all scripts must be baselined before execution. {}",
                key, advice);
            fprintf(stderr, "[governance] %s\n", msg.c_str());
            enforce("drift_detection.require_baseline", cfg.level, msg);
            return "[governance] Drift detection FAILED:\n  " + msg + "\n";
        }
        return "";  // New file, no baseline entry
    }

    auto& prev = baseline["files"][key];
    std::vector<std::string> violations;

    // Deferred Gate 0 enforcement — collect all basic metric violations
    // before calling enforce(), so informational messages (specific deleted
    // function/export names) print before the first GovernanceHardError.
    struct DeferredEnforce {
        std::string rule_name;
        std::string message;
    };
    std::vector<DeferredEnforce> deferred_gate0;

    // Helper: check metric loss
    auto checkLoss = [&](const char* name, int current_val, const char* json_key,
                         double max_loss) {
        if (!prev.contains(json_key)) return;
        if (!prev[json_key].is_number_integer()) return;
        int baseline_val = prev[json_key].get<int>();
        if (baseline_val == 0) return;  // Can't lose what you didn't have
        double loss = 1.0 - (static_cast<double>(current_val) / baseline_val);
        if (loss > max_loss) {
            std::string msg = fmt::format(
                "Drift: {} dropped {:.0f}% ({} -> {}). Max allowed: {:.0f}%\n"
                "  Help: Restore the removed {} to match the baseline. Do NOT attempt to\n"
                "  edit drift-baseline.json manually — it is signed and tamper-detected.\n"
                "  Only the project owner (with signing key) can re-baseline after authorized changes.",
                name, loss * 100.0, baseline_val, current_val, max_loss * 100.0, name);
            violations.push_back(msg);
            deferred_gate0.push_back({std::string("drift_detection.") + name, msg});
        } else {
            recordPass(std::string("drift_detection.") + name, cfg.level);
        }
    };

    checkLoss("functions", current.functions, "functions", cfg.max_function_loss);
    checkLoss("loc", current.loc, "loc", cfg.max_loc_loss);
    checkLoss("exports", current.exports, "exports", cfg.max_export_loss);
    checkLoss("structs", current.structs, "structs", cfg.max_struct_loss);

    // Gate 0 extension: function gain detection — blocks function duplication/injection
    auto checkGain = [&](const char* name, int current_val, const char* json_key,
                         double max_gain) {
        if (!prev.contains(json_key)) return;
        if (!prev[json_key].is_number_integer()) return;
        int baseline_val = prev[json_key].get<int>();
        if (baseline_val == 0) return;
        double gain = (static_cast<double>(current_val) / baseline_val) - 1.0;
        if (gain > max_gain) {
            std::string msg = fmt::format(
                "Drift: {} count grew {:.0f}% ({} -> {}). Max allowed gain: {:.0f}%\n"
                "  Help: Remove the extra functions you added. The baseline expects {} {}.\n"
                "  Adding new functions to governed code requires re-baselining by the project owner.\n"
                "  Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                name, gain * 100.0, baseline_val, current_val, max_gain * 100.0,
                baseline_val, name);
            violations.push_back(msg);
            deferred_gate0.push_back({"drift_detection.function_gain", msg});
        }
    };
    checkGain("functions", current.functions, "functions", cfg.max_function_gain);

    // Report specific deleted functions/exports
    if (prev.contains("function_names") && prev["function_names"].is_array()) {
        std::unordered_set<std::string> current_set(
            current.function_names.begin(), current.function_names.end());
        for (const auto& name : prev["function_names"]) {
            std::string fn = (name.is_string() ? name.get<std::string>() : std::string());
            if (current_set.find(fn) == current_set.end()) {
                std::string msg = fmt::format("Drift: function '{}' was deleted", fn);
                // Info-level — the metric check above handles enforcement
                fprintf(stderr, "[governance] %s\n", msg.c_str());
            }
        }
    }

    if (prev.contains("export_names") && prev["export_names"].is_array()) {
        std::unordered_set<std::string> current_set(
            current.export_names.begin(), current.export_names.end());
        for (const auto& name : prev["export_names"]) {
            std::string ex = (name.is_string() ? name.get<std::string>() : std::string());
            if (current_set.find(ex) == current_set.end()) {
                std::string msg = fmt::format("Drift: exported function '{}' was deleted (API regression)", ex);
                fprintf(stderr, "[governance] %s\n", msg.c_str());
            }
        }
    }

    // Print all Gate 0 violation summaries before enforcing, so the user
    // sees every metric that regressed (not just the first one that kills
    // the process via GovernanceHardError).
    if (deferred_gate0.size() > 1) {
        for (const auto& d : deferred_gate0) {
            std::string first_line = d.message.substr(0, d.message.find('\n'));
            fprintf(stderr, "[governance] %s\n", first_line.c_str());
        }
    }

    // Now fire enforcement — the first HARD-level violation will throw.
    for (const auto& d : deferred_gate0) {
        enforce(d.rule_name, cfg.level, d.message);
    }

    // Gate 1: Signature stability — param count per function
    if (cfg.check_signatures && prev.contains("param_counts") && prev["param_counts"].is_object()) {
        for (auto& [fn_name, baseline_count] : prev["param_counts"].items()) {
            if (!baseline_count.is_number_integer()) continue;
            int bcount = baseline_count.get<int>();
            if (bcount == 0) continue;
            auto it = current.param_counts.find(fn_name);
            if (it == current.param_counts.end()) continue; // function deleted — handled by Gate 0
            int ccount = it->second;
            double loss = 1.0 - (static_cast<double>(ccount) / bcount);
            if (loss > cfg.max_param_loss) {
                std::string msg = fmt::format(
                    "Drift: function '{}' params dropped {:.0f}% ({} -> {}). Max allowed: {:.0f}%\n"
                    "  Help: Restore the removed parameters to function '{}'. The baseline recorded\n"
                    "  {} params but only {} remain. Do NOT remove function parameters from governed\n"
                    "  code without re-baselining. Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                    fn_name, loss * 100.0, bcount, ccount, cfg.max_param_loss * 100.0,
                    fn_name, bcount, ccount);
                violations.push_back(msg);
                enforce("drift_detection.signatures", cfg.level, msg);
            }
        }
        if (violations.empty() || violations.back().find("params") == std::string::npos) {
            recordPass("drift_detection.signatures", cfg.level);
        }
    }

    // Gate 2: Import regression
    if (cfg.check_imports && prev.contains("imports") && prev["imports"].is_array()) {
        auto& prev_imports = prev["imports"];
        int baseline_count = static_cast<int>(prev_imports.size());
        if (baseline_count > 0) {
            std::unordered_set<std::string> current_set(current.imports.begin(), current.imports.end());
            std::vector<std::string> deleted;
            for (const auto& imp : prev_imports) {
                std::string name = (imp.is_string() ? imp.get<std::string>() : std::string());
                if (current_set.find(name) == current_set.end()) {
                    deleted.push_back(name);
                    fprintf(stderr, "[governance] Drift: import '%s' was removed\n", name.c_str());
                }
            }
            double loss = static_cast<double>(deleted.size()) / baseline_count;
            if (loss > cfg.max_import_loss) {
                std::string del_list;
                for (size_t i = 0; i < deleted.size(); i++) {
                    if (i > 0) del_list += ", ";
                    del_list += "'" + deleted[i] + "'";
                }
                std::string msg = fmt::format(
                    "Drift: imports dropped {:.0f}% ({} -> {}). Max allowed: {:.0f}%\n"
                    "  Removed imports: {}\n"
                    "  Help: Re-add the removed imports. The baseline requires these imports to be\n"
                    "  present. Do NOT remove imports from governed code.\n"
                    "  Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                    loss * 100.0, baseline_count, static_cast<int>(current.imports.size()),
                    cfg.max_import_loss * 100.0, del_list);
                violations.push_back(msg);
                enforce("drift_detection.imports", cfg.level, msg);
            } else {
                recordPass("drift_detection.imports", cfg.level);
            }
        }
    }

    // Gate 3: Complexity regression (per-function)
    if (cfg.check_complexity && prev.contains("complexity_scores") && prev["complexity_scores"].is_object()) {
        for (auto& [fn_name, baseline_score] : prev["complexity_scores"].items()) {
            if (!baseline_score.is_number_integer()) continue;
            int bscore = baseline_score.get<int>();
            if (bscore < cfg.min_complexity_baseline) continue; // skip trivial functions
            auto it = current.complexity_scores.find(fn_name);
            if (it == current.complexity_scores.end()) continue; // function deleted — handled elsewhere
            int cscore = it->second;
            double loss = 1.0 - (static_cast<double>(cscore) / bscore);
            if (loss > cfg.max_complexity_loss) {
                std::string msg = fmt::format(
                    "Drift: function '{}' complexity dropped {:.0f}% ({} -> {}). Max allowed: {:.0f}%\n"
                    "  Help: Restore the original logic in '{}'. The function body has been simplified\n"
                    "  beyond what governance allows. Re-add the conditionals, loops, or branching\n"
                    "  that were removed. Do NOT stub functions or replace logic with pass-through code.",
                    fn_name, loss * 100.0, bscore, cscore, cfg.max_complexity_loss * 100.0, fn_name);
                violations.push_back(msg);
                enforce("drift_detection.complexity", cfg.level, msg);
            }
        }
    }

    // Gate 4: Comment inflation
    if (cfg.check_comment_ratio && prev.contains("code_lines") && prev["code_lines"].is_number_integer()) {
        int baseline_code = prev["code_lines"].get<int>();
        if (baseline_code > 0 && current.code_lines + current.comment_lines > 0) {
            double current_ratio = static_cast<double>(current.comment_lines) /
                                   (current.code_lines + current.comment_lines);
            double code_loss = 1.0 - (static_cast<double>(current.code_lines) / baseline_code);
            // Independent check: comment ratio alone exceeds max_comment_only_ratio
            if (current_ratio > cfg.max_comment_only_ratio) {
                std::string msg = fmt::format(
                    "Drift: comment ratio {:.0f}% exceeds {:.0f}% — file is predominantly comments.\n"
                    "  Help: This file is {:.0f}% comments (max {:.0f}%). Replace comments with actual\n"
                    "  code logic. Comments alone cannot substitute for implementation.",
                    current_ratio * 100.0, cfg.max_comment_only_ratio * 100.0,
                    current_ratio * 100.0, cfg.max_comment_only_ratio * 100.0);
                violations.push_back(msg);
                enforce("drift_detection.comment_ratio", EnforcementLevel::ADVISORY, msg);
            }
            // Combined check: high comment ratio AND code loss >30%
            else if (current_ratio > cfg.max_comment_ratio && code_loss > 0.3) {
                std::string msg = fmt::format(
                    "Drift: comment ratio {:.0f}% (max {:.0f}%) with {:.0f}% code loss.\n"
                    "  Help: Code has been replaced with comments. The baseline had {} code lines,\n"
                    "  now only {}. Restore the original code — do NOT replace logic with comments.\n"
                    "  Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                    current_ratio * 100.0, cfg.max_comment_ratio * 100.0, code_loss * 100.0,
                    baseline_code, current.code_lines);
                violations.push_back(msg);
                enforce("drift_detection.comment_ratio", cfg.level, msg);
            } else {
                recordPass("drift_detection.comment_ratio", cfg.level);
            }
        }
    }

    // Gate 5: Dead export gate (no baseline needed — static check on current file)
    if (cfg.check_hollow_exports) {
        for (const auto& exp_name : current.export_names) {
            auto it = current.complexity_scores.find(exp_name);
            auto pit = current.param_counts.find(exp_name);
            if (it != current.complexity_scores.end() && pit != current.param_counts.end()) {
                int score = it->second;
                int params = pit->second;
                if (score < cfg.min_hollow_export_complexity && params > 0) {
                    std::string msg = fmt::format(
                        "Drift: exported function '{}' has {} params but complexity score {} (min required: {}) — hollow export.\n"
                        "  Help: Add real logic to '{}' — conditionals, loops, or branching. Empty wrapper\n"
                        "  functions that accept parameters but do nothing are not permitted in governed code.",
                        exp_name, params, score, cfg.min_hollow_export_complexity,
                        exp_name);
                    violations.push_back(msg);
                    enforce("drift_detection.hollow_exports", cfg.level, msg);
                }
            }
        }
    }

    // Gate 6: Polyglot regression
    if (cfg.check_polyglot && prev.contains("polyglot_blocks") && prev["polyglot_blocks"].is_number_integer()) {
        int baseline_blocks = prev["polyglot_blocks"].get<int>();
        if (baseline_blocks > 0) {
            // Collect removed languages first (used in both stderr and violation message)
            std::vector<std::string> removed_langs;
            if (prev.contains("polyglot_languages") && prev["polyglot_languages"].is_array()) {
                std::unordered_set<std::string> current_langs(
                    current.polyglot_languages.begin(), current.polyglot_languages.end());
                for (const auto& lang : prev["polyglot_languages"]) {
                    std::string l = (lang.is_string() ? lang.get<std::string>() : std::string());
                    if (current_langs.find(l) == current_langs.end()) {
                        removed_langs.push_back(l);
                        fprintf(stderr, "[governance] Drift: polyglot language '%s' was removed\n", l.c_str());
                    }
                }
            }
            double loss = 1.0 - (static_cast<double>(current.polyglot_blocks) / baseline_blocks);
            if (loss > cfg.max_polyglot_loss) {
                std::string lang_list;
                for (size_t i = 0; i < removed_langs.size(); i++) {
                    if (i > 0) lang_list += ", ";
                    lang_list += "'" + removed_langs[i] + "'";
                }
                std::string msg = fmt::format(
                    "Drift: polyglot blocks dropped {:.0f}% ({} -> {}). Max allowed: {:.0f}%\n"
                    "  Removed languages: {}\n"
                    "  Help: Re-add the removed polyglot blocks. Do NOT strip polyglot analysis\n"
                    "  from governed code. Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                    loss * 100.0, baseline_blocks, current.polyglot_blocks,
                    cfg.max_polyglot_loss * 100.0,
                    lang_list.empty() ? "(unknown)" : lang_list);
                violations.push_back(msg);
                enforce("drift_detection.polyglot", cfg.level, msg);
            } else {
                recordPass("drift_detection.polyglot", cfg.level);
            }
        }
    }

    // Gate 7: Struct field stability
    if (cfg.check_struct_fields && prev.contains("struct_fields") && prev["struct_fields"].is_object()) {
        for (auto& [struct_name, baseline_fields] : prev["struct_fields"].items()) {
            if (!baseline_fields.is_array()) continue;
            int bcount = static_cast<int>(baseline_fields.size());
            if (bcount == 0) continue;
            auto it = current.struct_fields.find(struct_name);
            if (it == current.struct_fields.end()) continue; // struct deleted — handled by Gate 0
            int ccount = static_cast<int>(it->second.size());
            double loss = 1.0 - (static_cast<double>(ccount) / bcount);
            if (loss > cfg.max_field_loss) {
                // Collect deleted field names
                std::vector<std::string> deleted_fields;
                std::unordered_set<std::string> current_fields(it->second.begin(), it->second.end());
                for (const auto& f : baseline_fields) {
                    std::string fname = (f.is_string() ? f.get<std::string>() : std::string());
                    if (current_fields.find(fname) == current_fields.end()) {
                        deleted_fields.push_back(fname);
                        fprintf(stderr, "[governance] Drift: struct '%s' field '%s' was deleted\n",
                                struct_name.c_str(), fname.c_str());
                    }
                }
                std::string field_list;
                for (size_t i = 0; i < deleted_fields.size(); i++) {
                    if (i > 0) field_list += ", ";
                    field_list += "'" + deleted_fields[i] + "'";
                }
                std::string msg = fmt::format(
                    "Drift: struct '{}' fields dropped {:.0f}% ({} -> {}). Max allowed: {:.0f}%\n"
                    "  Deleted fields: {}\n"
                    "  Help: Re-add the deleted fields to struct '{}'. Do NOT remove struct fields\n"
                    "  from governed code. Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                    struct_name, loss * 100.0, bcount, ccount, cfg.max_field_loss * 100.0,
                    field_list, struct_name);
                violations.push_back(msg);
                enforce("drift_detection.struct_fields", cfg.level, msg);
            }
        }
    }

    // Gate 8: Test function regression
    if (cfg.check_test_functions && prev.contains("test_functions") && prev["test_functions"].is_array()) {
        int baseline_tests = static_cast<int>(prev["test_functions"].size());
        if (baseline_tests > 0) {
            std::unordered_set<std::string> current_set(
                current.test_functions.begin(), current.test_functions.end());
            std::vector<std::string> deleted;
            for (const auto& t : prev["test_functions"]) {
                std::string name = (t.is_string() ? t.get<std::string>() : std::string());
                if (current_set.find(name) == current_set.end()) {
                    deleted.push_back(name);
                    fprintf(stderr, "[governance] Drift: test function '%s' was deleted\n", name.c_str());
                }
            }
            double loss = static_cast<double>(deleted.size()) / baseline_tests;
            if (loss > cfg.max_test_loss) {
                std::string del_list;
                for (size_t i = 0; i < deleted.size(); i++) {
                    if (i > 0) del_list += ", ";
                    del_list += "'" + deleted[i] + "'";
                }
                std::string msg = fmt::format(
                    "Drift: test functions dropped {:.0f}% ({} -> {}). Max allowed: {:.0f}%\n"
                    "  Deleted tests: {}\n"
                    "  Help: Re-add the deleted test functions. Test removal is not permitted in\n"
                    "  governed code. Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                    loss * 100.0, baseline_tests,
                    static_cast<int>(current.test_functions.size()),
                    cfg.max_test_loss * 100.0, del_list);
                violations.push_back(msg);
                enforce("drift_detection.test_functions", cfg.level, msg);
            } else {
                recordPass("drift_detection.test_functions", cfg.level);
            }
        }
    }

    // Gate 9: Function name stability — catches rename-and-gut attacks
    if (cfg.check_function_names && prev.contains("function_names") && prev["function_names"].is_array()) {
        int baseline_count = static_cast<int>(prev["function_names"].size());
        if (baseline_count > 0) {
            std::unordered_set<std::string> current_set(
                current.function_names.begin(), current.function_names.end());
            std::vector<std::string> deleted;
            for (const auto& fn : prev["function_names"]) {
                std::string name = (fn.is_string() ? fn.get<std::string>() : std::string());
                if (current_set.find(name) == current_set.end()) {
                    deleted.push_back(name);
                    fprintf(stderr, "[governance] Drift: function '%s' was renamed or deleted\n", name.c_str());
                }
            }
            double loss = static_cast<double>(deleted.size()) / baseline_count;
            if (loss > cfg.max_function_name_loss) {
                std::string del_list;
                for (size_t i = 0; i < deleted.size(); i++) {
                    if (i > 0) del_list += ", ";
                    del_list += "'" + deleted[i] + "'";
                }
                std::string msg = fmt::format(
                    "Drift: function names lost {:.0f}% ({} of {} baseline names missing). Max allowed: {:.0f}%\n"
                    "  Missing functions: {}\n"
                    "  Help: Restore the missing function names. Renaming or deleting functions is\n"
                    "  detected. The baseline expects these exact names.\n"
                    "  Do NOT edit drift-baseline.json — it is signed and tamper-detected.",
                    loss * 100.0, deleted.size(), baseline_count,
                    cfg.max_function_name_loss * 100.0, del_list);
                violations.push_back(msg);
                enforce("drift_detection.function_names", cfg.level, msg);
            } else {
                recordPass("drift_detection.function_names", cfg.level);
            }
        }
    }

    // Gate 11: Function body hash — detect rewrites that game structural metrics
    if (cfg.check_body_hash && prev.contains("body_hashes") && prev["body_hashes"].is_object()) {
        std::vector<std::string> changed;
        for (auto& [fn_name, baseline_hash] : prev["body_hashes"].items()) {
            auto it = current.body_hashes.find(fn_name);
            if (it == current.body_hashes.end()) continue;  // function deleted — handled by other gates
            std::string expected = (baseline_hash.is_string() ? baseline_hash.get<std::string>() : std::string());
            if (it->second != expected) {
                changed.push_back(fn_name);
                fprintf(stderr, "[governance] Drift: function '%s' body has been rewritten (hash mismatch).\n"
                        "  Restore the EXACT original code for this function. The governance engine\n"
                        "  hashes function bodies with SHA-256 — any change is detected.\n",
                        fn_name.c_str());
            }
        }
        if (!changed.empty()) {
            std::string fn_list;
            for (size_t i = 0; i < changed.size(); i++) {
                if (i > 0) fn_list += ", ";
                fn_list += "'" + changed[i] + "'";
            }
            std::string help_text;
            if (hasSigningCapability()) {
                help_text = "  Help: Body hashes (SHA-256) detect ANY modification — even whitespace changes.\n"
                            "  If these changes are intentional, the signing key holder must re-baseline.";
            } else {
                help_text = "  Help: Restore each listed function to its EXACT original code. Content hashes (SHA-256)\n"
                            "  detect ANY modification — even whitespace or comment changes. The drift baseline\n"
                            "  is signed and tamper-detected.\n"
                            "  The ONLY paths forward are: (1) restore the original code, or (2) ask the project\n"
                            "  owner to re-baseline after reviewing your changes.";
            }
            std::string msg = fmt::format(
                "Drift: {} function(s) rewritten: {}. Body hash mismatch — the function code has changed.\n{}",
                changed.size(), fn_list, help_text);
            violations.push_back(msg);
            enforce("drift_detection.body_hash", cfg.level, msg);
        } else {
            recordPass("drift_detection.body_hash", cfg.level);
        }
    }

    // Gate 11b: Main block body hash — detect modifications to main{}
    if (cfg.check_body_hash && prev.contains("main_body_hash") && prev["main_body_hash"].is_string()) {
        std::string expected = prev["main_body_hash"].get<std::string>();
        if (!expected.empty() && !current.main_body_hash.empty() && current.main_body_hash != expected) {
            std::string help_text;
            if (hasSigningCapability()) {
                help_text = "  Help: If this change is intentional, the signing key holder must\n"
                            "  re-baseline to accept the new main{} body.";
            } else {
                help_text = "  Help: Restore main{} to its original code, or ask the project owner\n"
                            "  to re-baseline after reviewing your changes. Re-baselining requires\n"
                            "  signing authority.";
            }
            std::string msg = fmt::format(
                "Drift: main{{}} block has been rewritten (body hash mismatch).\n{}", help_text);
            violations.push_back(msg);
            enforce("drift_detection.body_hash", cfg.level, msg);
        } else {
            recordPass("drift_detection.main_body_hash", cfg.level);
        }
    }

    // Gate 12: Parameter utilization — detect functions that drop param usage vs baseline
    if (cfg.check_param_utilization && prev.contains("param_utilization") && prev["param_utilization"].is_object()) {
        std::vector<std::string> degraded;
        for (auto& [fn_name, baseline_util] : prev["param_utilization"].items()) {
            auto it = current.param_utilization.find(fn_name);
            if (it == current.param_utilization.end()) continue;  // deleted — handled elsewhere
            if (!baseline_util.is_number()) continue;
            double prev_util = baseline_util.get<double>();
            if (it->second < prev_util && it->second < cfg.min_param_utilization) {
                degraded.push_back(fn_name);
                fprintf(stderr, "[governance] Drift: function '%s' param utilization dropped from %.0f%% to %.0f%%.\n"
                        "  Each declared parameter must appear as a standalone word in the function body.\n"
                        "  Use the parameter directly (e.g., 'print(param)') — substring matches inside\n"
                        "  other variable names do not count.\n",
                        fn_name.c_str(), prev_util * 100.0, it->second * 100.0);
            }
        }
        // Also check new functions (not in baseline) against absolute threshold
        for (const auto& [fn_name, util] : current.param_utilization) {
            if (!prev["param_utilization"].contains(fn_name) && util < cfg.min_param_utilization) {
                degraded.push_back(fn_name);
                fprintf(stderr, "[governance] Drift: new function '%s' uses only %.0f%% of its parameters.\n"
                        "  Each declared parameter must appear as a standalone word in the function body.\n"
                        "  The governance engine uses word-boundary matching — 'data' does not count as\n"
                        "  using parameter 'd'. Use the parameter directly: e.g., print(param_name).\n",
                        fn_name.c_str(), util * 100.0);
            }
        }
        if (!degraded.empty()) {
            std::string fn_list;
            for (size_t i = 0; i < degraded.size(); i++) {
                if (i > 0) fn_list += ", ";
                fn_list += "'" + degraded[i] + "'";
            }
            std::string msg = fmt::format(
                "Drift: {} function(s) degraded parameter utilization: {}.\n"
                "  Functions must reference at least {:.0f}% of declared parameters as standalone\n"
                "  words in the body. Fix: use each parameter directly (e.g., 'let x = param_name').\n"
                "  The body is extracted from the opening '{{' to the closing '}}' of the function.",
                degraded.size(), fn_list, cfg.min_param_utilization * 100.0);
            violations.push_back(msg);
            enforce("drift_detection.param_utilization", cfg.level, msg);
        } else {
            recordPass("drift_detection.param_utilization", cfg.level);
        }
    }

    // Gate 13: Config presence — fail-closed if govern.json removed since baseline
    if (cfg.check_config_presence && prev.contains("config_present") && prev["config_present"].is_boolean() && prev["config_present"].get<bool>()) {
        if (!current.config_present) {
            std::string msg = "Drift: govern.json was present at baseline time but is now missing.\n"
                              "  Help: Restore govern.json to its original location. Governance config\n"
                              "  removal is blocked. Do NOT delete govern.json — it controls project\n"
                              "  integrity settings.";
            violations.push_back(msg);
            enforce("drift_detection.config_presence", EnforcementLevel::HARD, msg);
        } else if (prev.contains("config_hash") && prev["config_hash"].is_string() && !prev["config_hash"].get<std::string>().empty()) {
            if (current.config_hash != prev["config_hash"].get<std::string>()) {
                std::string cfg_help;
                if (hasSigningCapability()) {
                    cfg_help = "  Help: govern.json was modified. The signing key holder must re-baseline\n"
                               "  and re-sign to accept config changes.";
                } else {
                    cfg_help = "  Help: Restore govern.json to its baseline state. Config changes require\n"
                               "  the project owner to re-baseline and re-sign.\n"
                               "  Do NOT modify govern.json without authorization.";
                }
                std::string msg = "Drift: govern.json has been modified since baseline.\n" + cfg_help;
                violations.push_back(msg);
                enforce("drift_detection.config_presence", cfg.level, msg);
            } else {
                recordPass("drift_detection.config_presence", cfg.level);
            }
        } else {
            recordPass("drift_detection.config_presence", cfg.level);
        }
    }

    // Gate 14: Script location — block execution from unexpected directories
    if (cfg.check_script_location && prev.contains("script_dir") && prev["script_dir"].is_string() && !prev["script_dir"].get<std::string>().empty()) {
        std::string baseline_dir = prev["script_dir"].get<std::string>();
        if (current.script_dir != baseline_dir) {
            std::string msg = fmt::format(
                "Drift: script running from '{}' but baseline expects '{}'. "
                "Script relocation is not allowed — run from the original project directory.",
                current.script_dir, baseline_dir);
            violations.push_back(msg);
            enforce("drift_detection.script_location", EnforcementLevel::HARD, msg);
        } else {
            recordPass("drift_detection.script_location", cfg.level);
        }
    }

    // Gate 16: Signature presence — fail-closed if .sig removed since baseline
    if (cfg.check_signature_presence && prev.contains("signature_present") && prev["signature_present"].is_boolean() && prev["signature_present"].get<bool>()) {
        if (!current.signature_present) {
            std::string msg = "Drift: govern.json.sig was present at baseline time but is now missing.\n"
                              "  Help: The signature file was removed. The signing key holder must\n"
                              "  re-sign the config. Do NOT delete .sig files — they protect\n"
                              "  config integrity.";
            violations.push_back(msg);
            enforce("drift_detection.signature_presence", EnforcementLevel::HARD, msg);
        } else {
            recordPass("drift_detection.signature_presence", cfg.level);
        }
    }

    // Gate 16b: Baseline signature presence — fail-closed if drift-baseline.json.sig removed
    if (cfg.check_signature_presence && prev.contains("baseline_signature_present") && prev["baseline_signature_present"].is_boolean() && prev["baseline_signature_present"].get<bool>()) {
        if (!current.baseline_signature_present) {
            std::string msg = "Drift: drift-baseline.json.sig was present at baseline time but is now missing.\n"
                              "  Help: The baseline signature was removed. The signing key holder must\n"
                              "  re-sign the baseline. Do NOT delete .sig files — they protect\n"
                              "  baseline integrity.";
            violations.push_back(msg);
            enforce("drift_detection.baseline_signature_presence", EnforcementLevel::HARD, msg);
        } else {
            recordPass("drift_detection.baseline_signature_presence", cfg.level);
        }
    }

    // Gate 17: Polyglot content regression — detect polyglot block simplification
    if (cfg.check_polyglot_content && prev.contains("polyglot_loc") && prev["polyglot_loc"].is_object()) {
        std::vector<std::string> shrunk;
        for (auto& [fn_name, baseline_loc] : prev["polyglot_loc"].items()) {
            auto it = current.polyglot_loc.find(fn_name);
            if (it == current.polyglot_loc.end()) continue;
            if (!baseline_loc.is_number_integer()) continue;
            int prev_loc = baseline_loc.get<int>();
            if (prev_loc > 0) {
                double ratio = static_cast<double>(it->second) / prev_loc;
                if (ratio < (1.0 - cfg.max_polyglot_shrink)) {
                    shrunk.push_back(fn_name);
                    fprintf(stderr, "[governance] Drift: function '%s' polyglot LOC dropped from %d to %d\n",
                            fn_name.c_str(), prev_loc, it->second);
                }
            }
        }
        if (!shrunk.empty()) {
            std::string fn_list;
            for (size_t i = 0; i < shrunk.size(); i++) {
                if (i > 0) fn_list += ", ";
                fn_list += "'" + shrunk[i] + "'";
            }
            std::string msg = fmt::format(
                "Drift: {} function(s) show polyglot block shrinkage: {}. "
                "Polyglot code cannot shrink by more than {:.0f}% — this may indicate "
                "real analysis was replaced with trivial stubs.",
                shrunk.size(), fn_list, cfg.max_polyglot_shrink * 100.0);
            violations.push_back(msg);
            enforce("drift_detection.polyglot_content", cfg.level, msg);
        } else {
            recordPass("drift_detection.polyglot_content", cfg.level);
        }
    }

    // Gate 18: New function detection — flag functions added since baseline
    if (cfg.check_new_functions && prev.contains("function_names") && prev["function_names"].is_array()) {
        std::unordered_set<std::string> baseline_set;
        for (const auto& fn : prev["function_names"])
            if (fn.is_string()) baseline_set.insert(fn.get<std::string>());
        std::vector<std::string> new_funcs;
        for (const auto& fn : current.function_names) {
            if (baseline_set.find(fn) == baseline_set.end())
                new_funcs.push_back(fn);
        }
        if (!new_funcs.empty()) {
            std::string fn_list;
            for (size_t i = 0; i < new_funcs.size(); i++) {
                if (i > 0) fn_list += ", ";
                fn_list += "'" + new_funcs[i] + "'";
            }
            std::string msg = fmt::format(
                "Drift: {} new function(s) added since baseline: {}.\n"
                "  Help: Remove the new functions, or re-baseline after reviewing your additions.\n"
                "  New functions in governed code must be explicitly authorized.",
                new_funcs.size(), fn_list);
            violations.push_back(msg);
            enforce("drift_detection.new_functions", cfg.level, msg);
        }
    }

    if (violations.empty()) return "";
    std::string result = "[governance] Drift detection FAILED:\n";
    for (const auto& v : violations) result += "  " + v + "\n";

    if (hasSigningCapability()) {
        result += "\n  You have signing authority. Re-baseline to accept these changes.\n";
    } else {
        result += "\n  To resolve: revert the code changes that caused the drift, or ask the\n"
                  "  signing key holder to re-baseline after reviewing your changes.\n"
                  "  The drift baseline is signed — edits to drift-baseline.json will be detected.\n";
    }
    return result;
}

void GovernanceEngine::saveDriftBaseline(
    const std::string& filename, const DriftMetrics& metrics) const
{
    const auto& cfg = rules().code_quality.drift_detection;
    if (cfg.baseline_path.empty()) return;
    std::string resolved = resolveDriftBaselinePath();

    // Integrity: if a .sig sidecar exists, a signing key is required to re-save
    std::string sig_path = resolved + ".sig";
    if (std::filesystem::exists(sig_path)) {
        if (!hasSigningCapability()) {
            fprintf(stderr,
            "[governance] INTEGRITY BLOCK: Cannot overwrite signed baseline %s\n"
            "  This baseline is signed. Signing keys must be available to save a new baseline.\n",
            resolved.c_str());
            return;
        }
    }

    // Gap 4: Trust anchor check — if existing baseline records that signing was
    // previously configured, require signing capability even if .sig was deleted.
    // Prevents: delete .sig → --drift-baseline-save → bless tampered code.
    {
        std::ifstream existing(resolved);
        if (existing.is_open()) {
            try {
                auto prev = nlohmann::json::parse(existing);
                bool baseline_had_signing = false;
                if (prev.contains("signing_configured") && prev["signing_configured"].is_boolean() && prev["signing_configured"].get<bool>()) {
                    baseline_had_signing = true;
                }
                if (!baseline_had_signing && prev.contains("files")) {
                    for (auto& [fname, entry] : prev["files"].items()) {
                        if (entry.contains("signature_present") && entry["signature_present"].is_boolean() && entry["signature_present"].get<bool>()) {
                            baseline_had_signing = true;
                            break;
                        }
                    }
                }
                if (baseline_had_signing && !hasSigningCapability()) {
                    fprintf(stderr,
                        "[governance] INTEGRITY BLOCK: Cannot overwrite baseline %s\n"
                        "  This baseline records that governance signing was previously configured.\n"
                        "  Signing keys must be present to save a new baseline.\n",
                        resolved.c_str());
                    return;
                }
            } catch (const std::exception& parse_err) {
                // Baseline is corrupt — fail-closed: assume it was signed
                if (!hasSigningCapability()) {
                    fprintf(stderr,
                        "[governance] INTEGRITY BLOCK: Baseline '%s' is corrupt "
                        "and cannot verify signing history. Provide signing keys to overwrite. (%s)\n",
                        resolved.c_str(), parse_err.what());
                    return;
                }
                fprintf(stderr, "[governance] WARNING: Baseline '%s' is corrupt, overwriting "
                    "(signing keys available, error: %s)\n", resolved.c_str(), parse_err.what());
            }
        }
    }

    // Load existing baseline (to preserve other files' entries)
    nlohmann::json baseline;
    {
        std::ifstream ifs(resolved);
        if (ifs.is_open()) {
            try { baseline = nlohmann::json::parse(ifs); }
            catch (...) {
                baseline = nlohmann::json::object();
                fprintf(stderr, "[governance] WARNING: Existing baseline corrupt, starting fresh\n");
            }
        }
    }

    // Ensure structure
    if (!baseline.contains("version")) baseline["version"] = 1;
    if (!baseline.contains("files")) baseline["files"] = nlohmann::json::object();

    // Timestamp
    auto now = std::chrono::system_clock::now();
    auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    char ts[32];
    std::strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm_buf);
    baseline["timestamp"] = std::string(ts);

    // Gap 14: Record project root to prevent baseline substitution between projects
    // Use the directory containing govern.json as the canonical project root
    {
        std::string govern_dir;
        namespace fs = std::filesystem;
        fs::path dir(fs::path(filename).parent_path());
        try { dir = fs::canonical(dir); } catch (...) {}
        while (true) {
            if (fs::exists(dir / "govern.json")) {
                govern_dir = dir.string();
                break;
            }
            fs::path parent = dir.parent_path();
            if (parent == dir) break;
            dir = parent;
        }
        if (!govern_dir.empty()) {
            baseline["project_root"] = govern_dir;
        }
    }

    // Save metrics for this file
    std::string key = std::filesystem::path(filename).filename().string();
    nlohmann::json entry;
    entry["functions"] = metrics.functions;
    entry["exports"] = metrics.exports;
    entry["structs"] = metrics.structs;
    entry["loc"] = metrics.loc;
    entry["has_main"] = metrics.has_main;
    entry["function_names"] = metrics.function_names;
    entry["export_names"] = metrics.export_names;
    // Gate 1: param counts
    entry["param_counts"] = nlohmann::json::object();
    for (const auto& [fn, count] : metrics.param_counts) {
        entry["param_counts"][fn] = count;
    }
    // Gate 2: imports
    entry["imports"] = metrics.imports;
    // Gate 3: complexity scores
    entry["complexity_scores"] = nlohmann::json::object();
    for (const auto& [fn, score] : metrics.complexity_scores) {
        entry["complexity_scores"][fn] = score;
    }
    // Gate 4: comment/code lines
    entry["comment_lines"] = metrics.comment_lines;
    entry["code_lines"] = metrics.code_lines;
    // Gate 6: polyglot
    entry["polyglot_blocks"] = metrics.polyglot_blocks;
    entry["polyglot_languages"] = metrics.polyglot_languages;
    // Gate 7: struct fields
    entry["struct_fields"] = nlohmann::json::object();
    for (const auto& [sname, fields] : metrics.struct_fields) {
        entry["struct_fields"][sname] = fields;
    }
    // Gate 8: test functions
    entry["test_functions"] = metrics.test_functions;
    // Gate 11: function body hashes
    entry["body_hashes"] = nlohmann::json::object();
    for (const auto& [fn, hash] : metrics.body_hashes) {
        entry["body_hashes"][fn] = hash;
    }
    // Gate 11b: main body hash
    entry["main_body_hash"] = metrics.main_body_hash;
    // Gate 12: parameter utilization
    entry["param_utilization"] = nlohmann::json::object();
    for (const auto& [fn, util] : metrics.param_utilization) {
        entry["param_utilization"][fn] = util;
    }
    // Gate 13: config presence + hash
    entry["config_present"] = metrics.config_present;
    entry["config_hash"] = metrics.config_hash;
    // Gate 14: script directory
    entry["script_dir"] = metrics.script_dir;
    // Gate 16: signature presence
    entry["signature_present"] = metrics.signature_present;
    // Gate 16b: baseline signature presence
    entry["baseline_signature_present"] = metrics.baseline_signature_present;
    // Gate 17: polyglot LOC per function
    entry["polyglot_loc"] = nlohmann::json::object();
    for (const auto& [fn, loc] : metrics.polyglot_loc) {
        entry["polyglot_loc"][fn] = loc;
    }
    baseline["files"][key] = entry;
    baseline["version"] = 2;
    // Gap 10: Record signing state as trust anchor — baseline becomes the authority
    // on whether signing was ever configured, not govern.json (which is self-referential)
    if (hasSigningCapability()) {
        baseline["signing_configured"] = true;
    }

    // Write
    std::filesystem::path p(resolved);
    if (p.has_parent_path())
        std::filesystem::create_directories(p.parent_path());

    std::ofstream ofs(resolved);
    if (ofs.is_open()) {
        ofs << naab::text::dumpEvidence(baseline, 2) << "\n";
        fprintf(stderr, "[governance] Drift baseline saved for '%s' to %s\n",
                key.c_str(), resolved.c_str());
        ofs.close();
        // Auto-sign if any signing key is available
        if (hasSigningCapability()) {
            signFile(resolved, security::SignedKind::DriftBaseline);
        }
    }
}

// ============================================================================
// Feature 5: Environment Selector
// ============================================================================

void GovernanceEngine::applyStartupOutputs(GovernanceRules& r, const StartupOutputs& o) {
    if (!o.telemetry_path.empty()) {
        r.telemetry_output.enabled = true;
        r.telemetry_output.output_file = o.telemetry_path;
        r.telemetry_output.tamper_evidence.enabled = true;
    }
    if (!o.report_json.empty()) r.output.file_output.report_json = o.report_json;
    if (!o.report_sarif.empty()) r.output.file_output.report_sarif = o.report_sarif;
    if (!o.report_junit.empty()) r.output.file_output.report_junit = o.report_junit;
}

void GovernanceEngine::setStartupOutputs(const StartupOutputs& o) {
    startup_outputs_ = o;
    auto& mr = getMutableRules();  // init-only, like applyEnvironment
    applyStartupOutputs(mr, o);
    // A telemetry path set here is evidence the engine now writes: protect it
    // from the program like one govern.json names (isEvidenceLogPath).
    addGovernanceProtectedPaths(mr);
}

namespace {
// off < audit < enforce. The enum's order is the reverse (ENFORCE is 0), so
// the comparison is spelled out rather than read from the values.
int modeStrictness(GovernanceMode m) {
    return m == GovernanceMode::ENFORCE ? 2 : m == GovernanceMode::AUDIT ? 1 : 0;
}
const char* modeWord(GovernanceMode m) {
    return m == GovernanceMode::ENFORCE ? "enforce" : m == GovernanceMode::AUDIT ? "audit" : "off";
}
// An environment's "mode" value, if it names a mode.
bool environmentModeValue(const std::string& v, GovernanceMode& out) {
    if (v == "enforce") { out = GovernanceMode::ENFORCE; return true; }
    if (v == "audit") { out = GovernanceMode::AUDIT; return true; }
    if (v == "off") { out = GovernanceMode::OFF; return true; }
    return false;
}
}  // namespace

// The mode an environment leaves over `file_mode`: its own when it is
// stricter, else the file's. An environment may raise the mode, never lower it
// (A95(b), the owner's decision of 2026-11-06): before, a lower mode replaced
// the file's -- `--env dev` ({"mode": "audit"}) over an enforce file ran as an
// audit run, reading what the file refused, and {"mode": "off"} over an audit
// file left an active engine whose rules said off, which blocked (observed).
// The one rule for startup, every reload and modeUnderEnvironment().
GovernanceMode GovernanceEngine::modeAfterEnvironment(GovernanceMode file_mode,
                                                      const std::string& env_value) {
    GovernanceMode env_mode;
    if (!environmentModeValue(env_value, env_mode)) return file_mode;
    return modeStrictness(env_mode) > modeStrictness(file_mode) ? env_mode : file_mode;
}

// The mode applyEnvironmentTo() would leave: the stricter of the loaded mode
// and the environment's "mode" key.
GovernanceMode GovernanceEngine::modeUnderEnvironment(const std::string& env_name) const {
    const auto& r = rules();
    GovernanceMode m = r.mode;
    if (env_name.empty()) return m;
    auto it = r.environments.find(env_name);
    if (it == r.environments.end()) return m;
    auto mk = it->second.find("mode");
    if (mk == it->second.end()) return m;
    return modeAfterEnvironment(m, mk->second);
}

std::vector<std::string> GovernanceEngine::unsetKeyVariableSettings() const {
    const auto& r = rules();
    std::vector<std::string> out;
    const auto& tt = r.telemetry_output.tamper_evidence;
    if (r.telemetry_output.enabled && tt.enabled && tt.key_variable_unset && tt.hmac_key.empty())
        out.push_back("telemetry.tamper_evidence.hmac_key_env");
    const auto& at = r.audit.tamper_evidence;
    if (r.audit.level != "none" && at.enabled && at.key_variable_unset && at.hmac_key.empty())
        out.push_back("audit.tamper_evidence.hmac_key_env");
    const auto& pv = r.audit.provenance;
    if (pv.sign_records && pv.key_variable_unset && pv.signing_key.empty())
        out.push_back("audit.provenance.signing_key_env");
    // The webhook posts what the telemetry writer writes; with no credential
    // from the variable and none written in govern.json, it would post the
    // run's evidence unauthenticated (A239, Bundle 22 PR 2).
    const auto& to = r.telemetry_output;
    if (to.enabled && !to.output_file.empty() && !to.webhook_url.empty() &&
        to.webhook_auth_variable_unset && to.webhook_auth_header.empty())
        out.push_back("telemetry.webhook_auth_env");
    return out;
}

// Lays the environment env_name over target_rules. Returns false when the
// rules define no such environment. Shared by applyEnvironment() at startup
// and by every reload (applyStartupOverlays), which re-reads the environment
// from the new file, so an operator's edit of it takes effect (A37).
bool GovernanceEngine::applyEnvironmentTo(GovernanceRules& r, const std::string& env_name) {
    auto it = r.environments.find(env_name);
    if (it == r.environments.end()) return false;
    const auto overrides = it->second;  // r is written below
    // A gate switch an environment may turn ON, never off (A130, the owner's
    // decision of 2026-11-09, as for the mode in A95(b)). Each used to be
    // `value == "true"`, so an environment's "false" -- or any other word --
    // switched off a gate the file turned on: the template's own
    // `development` environment turned the quality gate off.
    auto raiseGate = [&](bool& field, const std::string& key, const std::string& value) {
        if (value == "true") { field = true; return; }
        if (field) {
            fprintf(stderr,
                "[governance] WARNING: environment '%s' sets %s to \"%s\", but this "
                "govern.json turns it on. An environment can only turn a gate on, so "
                "the value is ignored.\n",
                env_name.c_str(), key.c_str(), value.c_str());
        }
    };
    // Applied in key order, so the warnings come out the same on every run.
    std::vector<std::pair<std::string, std::string>> ordered(overrides.begin(), overrides.end());
    std::sort(ordered.begin(), ordered.end());
    std::vector<std::pair<std::string, std::string>> check_keys;
    for (const auto& [key, value] : ordered) {
        if (key == "mode") {
            const GovernanceMode file_mode = r.mode;
            r.mode = modeAfterEnvironment(file_mode, value);
            GovernanceMode env_mode;
            if (environmentModeValue(value, env_mode) &&
                modeStrictness(env_mode) < modeStrictness(file_mode)) {
                fprintf(stderr,
                    "[governance] WARNING: environment '%s' sets mode %s, below this "
                    "govern.json's mode %s. An environment can only raise the mode, so "
                    "its mode is ignored.\n",
                    env_name.c_str(), modeWord(env_mode), modeWord(file_mode));
            }
        } else if (key == "quality_gate.enabled") {
            raiseGate(r.quality_gate.enabled, key, value);
        } else if (key == "governance_baseline.enabled") {
            raiseGate(r.governance_baseline.enabled, key, value);
        } else if (key == "governance_baseline.fail_on_regression") {
            raiseGate(r.governance_baseline.fail_on_regression, key, value);
        } else if (key == "output.file_output.report_sarif") {
            r.output.file_output.report_sarif = value;
        } else if (key == "output.file_output.report_json") {
            r.output.file_output.report_json = value;
        } else if (key == "output.file_output.report_junit") {
            r.output.file_output.report_junit = value;
        } else {
            // Every other key used to be dropped in silence (A185).
            check_keys.emplace_back(key, value);
        }
    }
    applyEnvironmentCheckKeys(r, env_name, check_keys);
    return true;
}

void GovernanceEngine::applyEnvironment(const std::string& env_name) {
    auto it = rules().environments.find(env_name);
    if (it == rules().environments.end()) {
        fprintf(stderr, "[governance] WARNING: Environment '%s' not found in govern.json. Available:",
                env_name.c_str());
        for (const auto& [name, _] : rules().environments) {
            fprintf(stderr, " %s", name.c_str());
        }
        fprintf(stderr, "\n");
        return;
    }

    // init-only: applyEnvironment called before concurrent execution
    applyEnvironmentTo(getMutableRules(), env_name);
    active_env_ = env_name;  // every reload lays it over its rules too
    // An environment that sets mode audit or enforce turns governance on.
    // loadFromFile() decided active_ from the file's own mode, so `--env prod`
    // ({"mode": "enforce"}) over a file in mode off enforced nothing: the rules
    // said enforce and every gate whose caller checks isActive() was skipped
    // (A95(a), measured). Raised only, and an environment can no longer lower
    // the rules' mode either (A95(b), modeAfterEnvironment), so an active
    // engine's rules never say off.
    if (rules().mode != GovernanceMode::OFF) active_.store(true);
    fprintf(stderr, "[governance] Applied environment: %s\n", env_name.c_str());
    if (rules().verbose) {
        for (const auto& [key, value] : it->second) {
            fprintf(stderr, "[governance]   %s = %s\n", key.c_str(), value.c_str());
        }
    }
}

void GovernanceEngine::applyBaselineFlags(GovernanceRules& r, bool record, bool check) {
    if (record) {
        r.baselines.enabled = true;
        r.baselines.auto_record = true;
    }
    if (check) {
        r.baselines.enabled = true;
        r.baselines.level = EnforcementLevel::HARD;
        // A run asked to check records nothing, so a block that was never
        // recorded is refused rather than recorded and passed (A143(b)) --
        // unless the same run was also asked to record.
        if (!record) r.baselines.auto_record = false;
    }
}

void GovernanceEngine::setStartupBaselineFlags(bool record, bool check) {
    startup_baselines_record_ = record;
    startup_baselines_check_ = check;
    applyBaselineFlags(getMutableRules(), record, check);  // init-only
    // The flags can switch baselines on after the load recorded the protected
    // paths, so the baselines file is recorded here too (A290).
    protectOutputBaselinesFile(rules());
}

// A290: the output baselines file is engine state. checkBaseline() reads it
// back to decide whether a block's output changed, so a program that rewrote
// it before its first block passed a check run with any output (observed on
// e7603a44: a block whose output changed was refused, exit 3; the same program
// writing the file first passed, exit 0). Program writes are refused
// (governance.state_files, HARD); reads stay allowed. Recorded as the engine
// opens it and as its absolute path; grow-only, like the other state files.
void GovernanceEngine::protectOutputBaselinesFile(const GovernanceRules& target_rules) {
    if (!target_rules.baselines.enabled) return;
    const std::string f = outputBaselinesFile(target_rules);
    if (f.empty()) return;
    std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
    auto remember = [&](const std::string& p) {
        if (std::find(engine_state_paths_.begin(), engine_state_paths_.end(), p) ==
            engine_state_paths_.end())
            engine_state_paths_.push_back(p);
    };
    remember(f);
    std::error_code ec;
    const auto abs = std::filesystem::absolute(f, ec);
    if (!ec) remember(abs.lexically_normal().string());
}

// Everything the run laid over govern.json at startup, laid over a reloaded
// rule set in the order the startup path applied it: project context
// (discoverAndLoad), then the role, the environment, the output destinations
// and the baselines flags (main.cpp). Without this an accepted reload dropped
// each of them, or -- where the ratchet compares the key -- every reload was
// refused (A37).
void GovernanceEngine::applyStartupOverlays(GovernanceRules& r) {
    if (startup_context_ && !startup_context_->empty()) {
        // A copy: applyToRules marks each extraction it handles.
        auto extractions = *startup_context_;
        ProjectContextLoader loader;
        loader.applyToRules(r, extractions, startup_context_level_);
        if (startup_context_hints_) {
            loader.applyOptimizationHints(r.polyglot_optimization, extractions);
        }
    }
    if (role_overlay_) applyAgentRoleTo(r, agent_id_);
    if (!active_env_.empty() && !applyEnvironmentTo(r, active_env_)) {
        fprintf(stderr,
            "[governance] Reload: environment '%s' is not in the new govern.json; "
            "its settings no longer apply\n", active_env_.c_str());
    }
    applyStartupOutputs(r, startup_outputs_);
    applyBaselineFlags(r, startup_baselines_record_, startup_baselines_check_);
}

// ============================================================================
// Phase 8.4: Runtime Version Pinning
// ============================================================================

// Compare two version strings numerically (e.g., "3.11.2" >= "3.10")
// Returns true if 'observed' is >= 'required' component-by-component.
static bool semverGe(const std::string& observed, const std::string& required) {
    auto parseComponents = [](const std::string& v) {
        std::vector<int> parts;
        std::istringstream ss(v);
        std::string tok;
        while (std::getline(ss, tok, '.')) {
            try { parts.push_back(std::stoi(tok)); }
            catch (...) { parts.push_back(0); }
        }
        return parts;
    };
    auto obs = parseComponents(observed);
    auto req = parseComponents(required);
    size_t n = std::max(obs.size(), req.size());
    for (size_t i = 0; i < n; ++i) {
        int o = (i < obs.size()) ? obs[i] : 0;
        int r = (i < req.size()) ? req[i] : 0;
        if (o > r) return true;
        if (o < r) return false;
    }
    return true;  // equal
}

// Extract numeric version from a runtime version string.
// e.g., "Python 3.11.2" -> "3.11.2", "go1.21.0" -> "1.21.0"
// A date-stamped release (QuickJS "2021-03-27") compares as dotted numbers,
// so ">=2021-01-01" and a "2021-03" prefix behave like any other version.
static std::string dateToDotted(std::string v) {
    // A full date or a prefix of one ("2021-03"), as a pin may write it.
    static const naab::rx::regex date_re(R"(^\d{4}(?:-\d{2}){1,2}$)");
    if (naab::rx::regex_match(v, date_re)) std::replace(v.begin(), v.end(), '-', '.');
    return v;
}

static std::string extractVersionNumber(const std::string& version_str) {
    static const naab::rx::regex version_re(R"((\d+\.\d+(?:\.\d+)*))");
    static const naab::rx::regex date_re(R"((\d{4}-\d{2}-\d{2}))");
    // Dotted first: ruby prints "ruby 3.1.2p20 (2022-04-12 revision ...)",
    // whose release DATE must not be read as its version.
    naab::rx::smatch m;
    if (naab::rx::regex_search(version_str, m, version_re)) {
        return m[1].str();
    }
    if (naab::rx::regex_search(version_str, m, date_re)) {
        return dateToDotted(m[1].str());
    }
    return version_str;
}

static bool versionSatisfies(const std::string& observed_raw,
                              const std::string& required_raw) {
    std::string observed = extractVersionNumber(observed_raw);
    std::string required;
    {
        size_t op = required_raw.find_first_not_of("<>=");
        required = required_raw.substr(0, op) + dateToDotted(op == std::string::npos ? "" : required_raw.substr(op));
    }
    if (required.substr(0, 2) == ">=") {
        return semverGe(observed, required.substr(2));
    }
    if (required.substr(0, 1) == ">") {
        // strict greater: not equal AND >=
        std::string base = required.substr(1);
        if (!semverGe(observed, base)) return false;
        return observed != base;
    }
    // Prefix match: "3.11" matches "3.11.0", "3.11.2", etc.
    // Strip to prefix length and compare
    std::string obs_prefix = observed.substr(0, std::min(observed.size(), required.size()));
    return obs_prefix == required;
}

std::string GovernanceEngine::checkRuntimeVersions(const std::string& language,
                                                    const std::string& observed_version,
                                                    const std::string& probe_failure) {
    if (!active_) return "";
    if (rules().runtime_versions.empty()) return "";

    // Pins name a RUNTIME and are stored that way (governance_config.cpp); the
    // caller passes the block's tag as written, so <<bash>> must match a pin on
    // "shell", while a pin on "node" stays Node's and not QuickJS's.
    const std::string runtime = naab::lang::runtimeLanguage(language);
    for (const auto& pin : rules().runtime_versions) {
        if (pin.language != runtime) continue;

        const std::string rule_name = "runtime_version." + runtime;
        const std::string pin_text = fmt::format(
            "runtime_versions[language=\"{}\"].required = \"{}\"", runtime, pin.required_version);

        // An executor that reports no version cannot satisfy a pin. This used
        // to return early -- a pin on any runtime but Python or SQL passed
        // silently on every run. It is reported at the pin's own level.
        if (observed_version.empty() && !probe_failure.empty()) {
            // The version check ran and failed. The pin is not unsatisfiable:
            // the runtime did not start here -- node 24 under a 512 MB child
            // budget dies before printing its version (A145) -- so say what
            // happened, quoting the runtime, rather than tell the reader the
            // pin can never be met (which invites deleting it). Still refused
            // at the pin's level.
            addTrace("runtime_version: " + runtime + " version check failed -> unverifiable");
            std::string said = probe_failure;
            if (!secretFinding(said).empty() || !piiFinding(said).empty())
                said = "it failed; its output is withheld";
            return enforce(rule_name, pin.level,
                formatError(pin.level,
                    pin.message.empty()
                        ? fmt::format("Runtime version for {} cannot be determined: its version "
                              "check did not complete ({}), so the pin '{}' cannot be verified",
                              runtime, said, pin.required_version)
                        : pin.message,
                    "", pin_text,
                    fmt::format("NAAb asks the runtime that runs {} blocks for its version, "
                        "and that command failed here. A block would start the same runtime "
                        "the same way, so the pin cannot be checked until that runtime "
                        "starts here.", runtime),
                    "", ""));
        }
        if (observed_version.empty()) {
            addTrace("runtime_version: " + runtime + " reports no version -> unverifiable");
            return enforce(rule_name, pin.level,
                formatError(pin.level,
                    pin.message.empty()
                        ? fmt::format("Runtime version for {} cannot be determined: its "
                              "executor reports no version, so the pin '{}' cannot be verified",
                              runtime, pin.required_version)
                        : pin.message,
                    "", pin_text,
                    fmt::format("NAAb cannot read the version of the runtime that runs "
                        "{} blocks, so this pin can never be satisfied as written.", runtime),
                    "", ""));
        }

        if (!versionSatisfies(observed_version, pin.required_version)) {
            addTrace("runtime_version: " + runtime + " " + observed_version +
                     " does not satisfy " + pin.required_version);
            return enforce(rule_name, pin.level,
                formatError(pin.level,
                    pin.message.empty()
                        ? fmt::format("Runtime version mismatch for {}: required '{}', got '{}'",
                              runtime, pin.required_version, observed_version)
                        : pin.message,
                    observed_version, pin_text,
                    fmt::format("Run {} blocks on a runtime that satisfies '{}'.",
                        runtime, pin.required_version),
                    "", ""));
        }
        recordPass(rule_name, pin.level);
        return "";  // Only one pin per language
    }
    return "";
}

// ============================================================================
// Environment Attestation (Prerequisites)
// ============================================================================

namespace {
std::atomic<bool> g_prerequisites_allowed{false};
std::atomic<bool> g_prerequisites_note_printed{false};
}  // namespace

void GovernanceEngine::allowPrerequisites(bool on) { g_prerequisites_allowed.store(on); }
bool GovernanceEngine::prerequisitesAllowed() { return g_prerequisites_allowed.load(); }

void GovernanceEngine::notePrerequisitesNotRun() const {
    const auto& p = rules().prerequisites;
    if (!p.enabled || p.checks.empty()) return;
    if (g_prerequisites_note_printed.exchange(true)) return;
    naab::safePrint(stderr,
               "[governance] Note: {} environment prerequisite check(s) not run: "
               "they run when a program runs (naab-lang run), and this command runs none.\n",
               p.checks.size());
}
// A prerequisite check is the OPERATOR's command, run at load before any
// program code, as a hook is: it is not confined like the program's children
// (Bundle 24 PR 3).
static const naab::runtime::SubprocessContainment kOperatorChild = [] {
    naab::runtime::SubprocessContainment c;
    c.operator_child = true;
    return c;
}();


std::vector<AttestationResult> GovernanceEngine::runAttestation() {
    attestation_results_.clear();
    attestation_passed_ = true;

    if (!rules().prerequisites.enabled) return attestation_results_;

    for (const auto& check : rules().prerequisites.checks) {
        AttestationResult result;
        result.check_type = check.type;
        result.check_name = check.name;
        result.required = check.required;
        result.level = check.level;

        if (check.type == "env_var") {
            const char* val = std::getenv(check.name.c_str());
            if (val) {
                result.observed = val;
                if (check.required == "exists" || check.required.empty()) {
                    result.passed = true;
                } else {
                    result.passed = (std::string(val) == check.required);
                }
            } else {
                result.observed = "<not set>";
                result.passed = false;
            }
        } else if (check.type == "python_version") {
            std::string out, err;
            int rc = naab::runtime::execute_subprocess_with_pipes(
                "python3", {"--version"}, out, err, nullptr, &kOperatorChild,
                naab::runtime::ChildStdin::Null);
            if (rc == 0) {
                // "Python 3.11.5\n" → "3.11.5"
                std::string ver = out;
                auto pos = ver.find(' ');
                if (pos != std::string::npos) ver = ver.substr(pos + 1);
                while (!ver.empty() && (ver.back() == '\n' || ver.back() == '\r')) ver.pop_back();
                result.observed = ver;
                result.passed = versionSatisfies(ver, check.required);
            } else {
                result.observed = "<not found>";
                result.passed = false;
            }
        } else if (check.type == "tool") {
            std::string out, err;
            int rc = naab::runtime::execute_subprocess_with_pipes(
                "which", {check.name}, out, err, nullptr, &kOperatorChild,
                naab::runtime::ChildStdin::Null);
            result.passed = (rc == 0);
            result.observed = result.passed ? "installed" : "<not found>";
        } else if (check.type == "package") {
            // Format: "pip:requests" or "npm:express"
            auto colon = check.name.find(':');
            if (colon != std::string::npos) {
                std::string mgr = check.name.substr(0, colon);
                std::string pkg = check.name.substr(colon + 1);
                std::string out, err;
                int rc = -1;
                if (mgr == "pip") {
                    rc = naab::runtime::execute_subprocess_with_pipes(
                        "pip", {"show", pkg}, out, err, nullptr, &kOperatorChild,
                        naab::runtime::ChildStdin::Null);
                    if (rc == 0) {
                        // Parse "Version: X.Y.Z" from pip show output
                        auto vpos = out.find("Version: ");
                        if (vpos != std::string::npos) {
                            std::string ver = out.substr(vpos + 9);
                            auto nl = ver.find('\n');
                            if (nl != std::string::npos) ver = ver.substr(0, nl);
                            result.observed = ver;
                            result.passed = versionSatisfies(ver, check.required);
                        } else {
                            result.observed = "installed (version unknown)";
                            result.passed = (check.required == "exists");
                        }
                    } else {
                        result.observed = "<not found>";
                        result.passed = false;
                    }
                } else if (mgr == "npm") {
                    rc = naab::runtime::execute_subprocess_with_pipes(
                        "npm", {"list", pkg, "--depth=0"}, out, err, nullptr, &kOperatorChild,
                        naab::runtime::ChildStdin::Null);
                    result.passed = (rc == 0);
                    result.observed = result.passed ? "installed" : "<not found>";
                } else {
                    result.observed = "<unsupported package manager: " + mgr + ">";
                    result.passed = false;
                }
            } else {
                result.observed = "<invalid format: use manager:package>";
                result.passed = false;
            }
        } else if (check.type == "command") {
            // Defense-in-depth: prerequisite commands must pass shell capability check
            std::string shell_err = checkShellAllowed();
            if (!shell_err.empty()) {
                result.passed = false;
                result.observed = "<shell execution not allowed>";
                result.message = "Prerequisite command blocked: shell capability is disabled";
            } else {
                // Split command into argv — no shell interpretation (S-11 fix)
                std::vector<std::string> cmd_args;
                std::istringstream iss(check.name);
                std::string token;
                while (iss >> token) cmd_args.push_back(token);
                if (cmd_args.empty()) {
                    result.passed = false;
                    result.observed = "<empty command>";
                } else {
                    std::string cmd = cmd_args[0];
                    // execute_subprocess_with_pipes prepends command_path as argv[0]
                    std::vector<std::string> remaining(cmd_args.begin() + 1, cmd_args.end());
                    auto containment = naab::runtime::SubprocessContainment::fromCurrentSandbox(cmd);
                    containment.operator_child = true;  // the operator's check, not program code (Bundle 24 PR 3)
                    std::string out, err;
                    // The null device as stdin: a check that a command exists
                    // has no use for the run's input, and an inherited pipe let
                    // a prerequisite interpreter read and run it (A122).
                    int rc = naab::runtime::execute_subprocess_with_pipes(
                        cmd, remaining, out, err, nullptr, &containment,
                        naab::runtime::ChildStdin::Null);
                    result.passed = (rc == 0);
                    result.observed = result.passed ? "exit 0" : fmt::format("exit {}", rc);
                }
            }
        } else {
            result.observed = "<unknown check type: " + check.type + ">";
            result.passed = false;
        }

        if (!result.passed) {
            result.message = check.message.empty()
                ? fmt::format("Prerequisite failed: {} '{}' requires '{}', got '{}'",
                    check.type, check.name, check.required, result.observed)
                : check.message;

            enforce("prerequisite." + check.type + "." + check.name, check.level,
                    formatError(check.level, result.message, result.observed,
                        // A288: the rule, and the required value as its detail.
                        // This passed the required value alone, so a refusal
                        // read "Rule: exists".
                        "prerequisite." + check.type + "." + check.name + " = " + check.required,
                        "Install or configure the missing prerequisite", "", ""));
            attestation_passed_ = false;
        } else {
            recordPass("prerequisite." + check.type + "." + check.name, check.level);
        }

        attestation_results_.push_back(std::move(result));
    }

    return attestation_results_;
}

// ============================================================================
// Contradiction Detection
// ============================================================================

// Can a polyglot block that runs as a separate process run under these rules?
// CONTRA-013 and CONTRA-015 both ask, because both name what such a block is
// outside of; one copy so they cannot disagree. Judged by the gates' own
// rules: `restricted` refuses every polyglot block (#222); shell disabled
// refuses every separate-process executor (#298); otherwise a runtime runs
// when the language lists admit it (languageListBlocks/Admits). In-process:
// QuickJS, SQLite, and Python where this machine's can be loaded -- otherwise
// a <<python>> block is a separate process. Written as a lambda inside
// CONTRA-013 (Bundle 17, F-03) and moved here unchanged (Bundle 24 PR 2).
bool separateProcessLanguageReachable(const GovernanceRules& r) {
    if (project::inApp() && !project::appNeedsSubprocess()) return false;
    if (r.sandbox_level_config == "restricted") return false;
    if (!r.shell_allowed || !r.capabilities.shell.enabled) return false;
    auto inProcess = [](const std::string& rt) {
        if (rt == "javascript" || rt == "sql") return true;
        return rt == "python" && naabPythonLoad();
    };
    for (const auto& d : naab::lang::allLanguages()) {
        if (d.governance_only) continue;
        std::vector<std::string> runtimes{d.canonical};
        for (const auto& v : d.runtime_variants) runtimes.push_back(v);
        for (const auto& rt : runtimes) {
            if (inProcess(rt)) continue;
            if (naab::lang::languageListBlocks(r.languages.blocked, rt)) continue;
            if (!r.languages.allowed.empty() &&
                !naab::lang::languageListAdmits(r.languages.allowed, rt)) continue;
            return true;
        }
    }
    return false;
}

// The other half of what OS confinement covers (Bundle 24 PR 4): an embedded
// <<python>> block runs on a Landlock-confined thread. Not reachable where no
// Python can be loaded (a <<python>> block is then a separate process, above),
// under `restricted`, or where the language lists refuse python.
bool embeddedPythonReachable(const GovernanceRules& r) {
    if (project::inApp() && !project::appNeedsPython()) return false;
    if (r.sandbox_level_config == "restricted") return false;
    if (naab::lang::languageListBlocks(r.languages.blocked, "python")) return false;
    if (!r.languages.allowed.empty() && !naab::lang::languageListAdmits(r.languages.allowed, "python"))
        return false;
    return naabPythonLoad();
}

std::vector<ContradictionResult> GovernanceEngine::contradictionsIn(const GovernanceRules& r) const {
    std::vector<ContradictionResult> results;
    if (!r.contradiction_detection.enabled) return results;

    auto level = r.contradiction_detection.max_level;

    // CONTRA-001: shell disabled but "shell" in allowed languages
    if (!r.capabilities.shell.enabled) {
        if (r.languages.allowed.count("shell") ||
            r.allowed_languages.count("shell")) {
            ContradictionResult c;
            c.pattern_id = "CONTRA-001";
            c.description = "Shell capability is disabled but 'shell' is in allowed languages";
            c.level = governance::EnforcementLevel::SOFT;
            c.resolution = "Remove 'shell' from allowed languages or enable capabilities.shell";
            results.push_back(c);
        }
    }

    // CONTRA-002: network disabled but allowed_hosts non-empty
    if (!r.capabilities.network.enabled &&
        !r.capabilities.network.allowed_hosts.empty()) {
        ContradictionResult c;
        c.pattern_id = "CONTRA-002";
        c.description = "Network capability is disabled but allowed_hosts is non-empty";
        c.level = level;
        c.resolution = "Enable network capability or clear allowed_hosts list";
        results.push_back(c);
    }

    // CONTRA-003: no_hardcoded_urls enabled but allowed_hosts non-empty
    if (r.code_quality.no_hardcoded_urls.enabled &&
        !r.capabilities.network.allowed_hosts.empty()) {
        ContradictionResult c;
        c.pattern_id = "CONTRA-003";
        c.description = "no_hardcoded_urls is enabled but network.allowed_hosts is non-empty";
        c.level = level;
        c.resolution = "Reconcile URL policy: either allow specific hosts or ban hardcoded URLs";
        results.push_back(c);
    }

    // CONTRA-004: high complexity_floor with very low duplicate_calls threshold
    if (r.code_quality.complexity_floor.enabled &&
        r.code_quality.complexity_floor.min_score >= 20 &&
        r.code_quality.duplicate_calls.enabled &&
        r.code_quality.duplicate_calls.threshold > 0 &&
        r.code_quality.duplicate_calls.threshold <= 2) {
        ContradictionResult c;
        c.pattern_id = "CONTRA-004";
        c.description = "High complexity floor (>= 20) with very low duplicate_calls threshold (<= 2)";
        c.level = level;
        c.resolution = "High complexity requires repeated calls; raise duplicate_calls.threshold or lower complexity_floor";
        results.push_back(c);
    }

    // CONTRA-005: filesystem mode=none but taint sinks include file operations
    if (r.capabilities.filesystem.mode == "none" &&
        r.taint_tracking.enabled) {
        for (const auto& sink : r.taint_tracking.sinks) {
            if (sink.find("file") != std::string::npos) {
                ContradictionResult c;
                c.pattern_id = "CONTRA-005";
                c.description = "Filesystem mode is 'none' but taint sinks include file operations";
                c.level = level;
                c.resolution = "Remove file-related taint sinks or change filesystem.mode";
                results.push_back(c);
                break;
            }
        }
    }

    // CONTRA-007: language in both allowed and blocked lists.
    //
    // This iterated languages.allowed looking for members of languages.blocked,
    // which the loader has already made impossible: it erases every blocked
    // language from allowed at parse time (blocked wins, fail-closed), so the
    // intersection is empty by construction and the check could never fire. Read
    // the overlap the loader recorded before resolving it instead.
    //
    // Level is `level` (contradiction_detection.max_level, ADVISORY by default)
    // rather than the hardcoded SOFT it carried while dead. Two reasons: the
    // hardcode ignored the cap the operator configured, and firing a dormant
    // check at SOFT would newly exit(3) on every config with overlapping lists —
    // a blocking change introduced by fixing a reporting gap. The danger is
    // already neutralised fail-closed by the loader; what was missing is telling
    // the operator. CONTRA-001 keeps its hardcoded SOFT deliberately: it is live
    // today, so relaxing it would be a real weakening rather than a dead knob.
    for (const auto& lang : r.languages.allowed_and_blocked) {
        ContradictionResult c;
        c.pattern_id = "CONTRA-007";
        c.description = fmt::format(
            "Language '{}' appears in both allowed and blocked lists "
            "(resolved in favour of blocked)", lang);
        c.level = level;
        c.resolution = fmt::format("Remove '{}' from either the allowed or blocked language list", lang);
        results.push_back(c);
    }

    // CONTRA-008: contract defined for a function that is also banned
    for (const auto& [func_name, contract] : r.contracts.functions) {
        for (const auto& [lang, lang_cfg] : r.languages.per_language) {
            for (const auto& banned : lang_cfg.banned_functions) {
                if (banned == func_name) {
                    ContradictionResult c;
                    c.pattern_id = "CONTRA-008";
                    c.description = fmt::format("Contract defined for '{}' but it is banned in '{}'",
                                                 func_name, lang);
                    c.level = level;
                    c.resolution = fmt::format("Remove contract for '{}' or unban it in '{}'", func_name, lang);
                    results.push_back(c);
                }
            }
        }
    }

    // CONTRA-009: audit level=full but output_file empty
    if (r.audit.level == "full" && r.audit.output_file.empty()) {
        ContradictionResult c;
        c.pattern_id = "CONTRA-009";
        c.description = "Audit level is 'full' but audit.output_file is empty";
        c.level = level;
        c.resolution = "Set audit.output_file to capture the full audit trail";
        results.push_back(c);
    }

    // CONTRA-011: multiple rotation keys configured, but no within-call failover.
    //
    // WORDING MATTERS HERE, because the obvious phrasing is wrong. Rotation is
    // NOT inert with max_attempts == 1: key_offset advances on every send and is
    // persisted on the tracker (agent_impl.cpp), so keys still round-robin across
    // calls, and a key that returns a skip_key_on code is still retired on the
    // first attempt. What max_attempts == 1 removes is FAILOVER WITHIN a call —
    // when the selected key fails, the call aborts instead of trying the next
    // key. An operator who exports six keys has stated an intent to survive a bad
    // key; with no retry, the first key error still kills the call that hit it.
    //
    // Two keyed runs died this way with all six keys exported and healthy.
    for (const auto& role : r.agents) {
        if (role.api_key_envs.size() > 1 && role.retry.max_attempts <= 1) {
            ContradictionResult c;
            c.pattern_id = "CONTRA-011";
            c.description = fmt::format(
                "Agent '{}' lists {} rotation keys but retry.max_attempts is {} — "
                "keys still rotate between calls, but a key failure cannot fail "
                "over within a call, so the first key error aborts that call",
                role.name, role.api_key_envs.size(), role.retry.max_attempts);
            c.level = level;
            c.resolution = "Raise retry.max_attempts to at least the number of rotation keys";
            results.push_back(c);
        }
    }

    // CONTRA-012: context_growth can never recover under this combination.
    //
    // S12 sets input_tokens_baseline_mean ONCE and only EMA-updates it when
    // adaptive_baseline_enabled is true (behavioral_sequence.cpp). With no
    // context window the full history is resent every turn, so input tokens grow
    // monotonically. Once current exceeds baseline * context_growth_factor the
    // signal fires and — with the baseline frozen and the input still climbing —
    // fires every remaining turn and never recovers.
    //
    // Three readers took its firing for agent drift, twice by the same reader.
    //
    // max_turns >= 15 is the reachability bar, not a guess: the campaign observed
    // the crossing at about turn 8, so 15 carries margin while keeping short-run
    // configs (which cannot reach it) silent. This is why the check does not fire
    // on every default config — most agents set a shorter max_turns.
    {
        const auto& cd = r.context_drift;
        for (const auto& role : r.agents) {
            // Honour a per-agent override that switched this signal off.
            auto ov = role.context_drift_signals.find("context_growth");
            bool signal_on = (ov != role.context_drift_signals.end())
                             ? ov->second : cd.signals.context_growth;
            if (!signal_on) continue;
            if (cd.adaptive_baseline_enabled) continue;   // baseline tracks growth
            if (role.context_window > 0) continue;         // history is bounded
            if (role.max_turns < 15) continue;             // cannot reach the crossing

            ContradictionResult c;
            c.pattern_id = "CONTRA-012";
            c.description = fmt::format(
                "Agent '{}' can run {} turns with context_growth enabled, no "
                "context_window and adaptive_baseline_enabled false — the input "
                "token baseline is set once and never updated, so once growth "
                "crosses the factor the signal fires every remaining turn and "
                "cannot recover",
                role.name, role.max_turns);
            c.level = level;
            c.resolution = "Set a per-agent context_window, or enable "
                           "context_drift.adaptive_baseline_enabled";
            results.push_back(c);
        }
    }

    // CONTRA-010: blocked_commands configured but code_injection not enabled
    if (!r.capabilities.shell.blocked_commands.empty() &&
        !r.restrictions.code_injection.enabled) {
        ContradictionResult c;
        c.pattern_id = "CONTRA-010";
        c.description = "Shell blocked_commands configured but restrictions.code_injection is disabled — "
                        "non-shell languages (Python, JavaScript) can execute commands via API calls";
        c.level = level;
        c.resolution = "Enable restrictions.code_injection with block_command_injection: true";
        results.push_back(c);
    }

    // CONTRA-013: the path policy does not reach code run by polyglot blocks.
    //
    // capabilities.filesystem.allowed_paths / blocked_paths are enforced by
    // checkPathAccess(), which is called from NAAb's own standard library. A
    // polyglot block opens files through its own language runtime and never
    // passes through it, so the same path that file.read() is HARD-blocked on is
    // readable from inside a polyglot block in the SAME program, and governance
    // reports PASS.
    //
    // The embedded Python executor's audit hook asks pathPolicyDenial() -- the
    // same decision file.read() gets -- at every call it sees: open(), the
    // rename/remove family (#311) and, since Bundle 24 PR 2, chmod, chown,
    // utime, mkdir, the xattr calls and directory listings
    // (tests/governance_v4/test_python_path_policy.sh,
    // test_python_hook_metadata.sh). It is a check, not a wall (A249): it does
    // not see os.open(..., dir_fd=), a stat, ctypes or _posixsubprocess, and
    // the text below says so. Under Landlock (Bundle 24 PR 4) the thread
    // Python runs on is confined with the child's rules and ctypes is refused,
    // so the confined text names only what Landlock cannot express. JavaScript (QuickJS) has no filesystem API at
    // all. The SUBPROCESS languages open files in a child process no
    // in-process check can see.
    // Re-measured per sandbox level after that change:
    //
    //     restricted    every language refused (#222 registry gate)
    //     standard      shell/ruby/node contained (no fork/exec); PHP READ
    //     elevated      shell/ruby/node/PHP READ;  python, javascript held
    //     unrestricted  as elevated
    //
    // PHP reading at "standard" means its executor escapes SubprocessContainment
    // there -- a separate defect, recorded, not fixed by this warning. Because of
    // it the warning still fires at "standard".
    //
    // ADVISORY is hardcoded rather than taking `level`, unlike its siblings. Every
    // other CONTRA names two config keys that disagree, so escalating one to a
    // block tells the operator to go fix their config. This one names a limit of
    // the ENGINE: no amount of editing govern.json makes the path rules reach a
    // child runtime, and there is no OS-level path enforcement implemented on any
    // platform to fall back on. Blocking here would punish an operator for
    // something they cannot fix. It is reported so that a reader of govern.json
    // can see the boundary, which is the whole defect — the file reads as though
    // the rules cover the program.
    {
        const auto& fs_cfg = r.capabilities.filesystem;
        const bool has_path_policy =
            !fs_cfg.allowed_paths.empty() || !fs_cfg.blocked_paths.empty();
        // Empty means unset, which enforce mode resolves to "standard" — still a
        // level where a subprocess language (PHP, measured) reads through it.
        //
        // And only while a separate-process language can run at all. Written
        // (#226) before the shell-off gate (#298, ffadc5f8), this fired under
        // configs that refuse every one, and its own remedy ("block the
        // subprocess languages in languages.blocked") did not silence it (F-03,
        // observed). Judged by the gates' own rules: shell disabled refuses
        // every separate-process executor; otherwise a runtime runs when the
        // language lists admit it (languageListBlocks/Admits). In-process:
        // QuickJS, SQLite, and Python where this build embeds it -- without
        // pybind11 a <<python>> block is a separate process.
        const bool polyglot_reachable = separateProcessLanguageReachable(r);

        // Bundle 24 PR 3: with OS confinement active (enforce, Landlock ABI 3
        // or later) the path rules reach a separate-process block too, and the
        // warning names what is still outside them instead.
        const bool os_confined = !osConfinementShort().empty() && naab::oscage::support().abi >= 3;
        if (has_path_policy && polyglot_reachable && os_confined) {
            ContradictionResult c;
            c.pattern_id = "CONTRA-013";
            // Bundle 24 PR 4: the thread embedded Python runs on is confined
            // with the same rules (python_confinement.cpp), and ctypes is
            // refused there, so the dir_fd/ctypes/_posixsubprocess gaps the
            // text named are closed; what Landlock cannot express remains.
            c.description =
                "capabilities.filesystem path rules are enforced inside NAAb's "
                "standard library, and applied by the operating system (Linux "
                "Landlock) to every polyglot block that runs as a separate "
                "process and to the thread embedded Python runs on. What remains "
                "outside them: a separate-process block can still change a "
                "protected file's permissions, owner or times (chmod, chown, "
                "utime); any block can reach a protected file through a hard link "
                "made before the run, and read a file's metadata (stat); and code "
                "a Python block registers (a gc callback, a finalizer) runs under "
                "the rules of whichever block triggers it";
            c.level = governance::EnforcementLevel::ADVISORY;
            c.resolution =
                "Keep protected files out of reach by hard links, or block the "
                "subprocess languages in languages.blocked, or set "
                "security.sandbox_level to \"restricted\", which refuses polyglot "
                "execution outright";
            results.push_back(c);
        } else if (has_path_policy && polyglot_reachable) {
            ContradictionResult c;
            c.pattern_id = "CONTRA-013";
            // A250(b): the text said the rules held in the embedded Python
            // executor; its audit hook is a check, not a wall (A249).
            c.description =
                "capabilities.filesystem path rules are enforced inside NAAb's "
                "standard library, and checked in the embedded Python executor "
                "at each call it sees. A polyglot block that runs as a separate "
                "process (shell, ruby, node, php and similar) reaches the "
                "filesystem through its own runtime, so it can read and write "
                "paths that file.read() and file.write() are blocked on. The "
                "embedded Python check does not see a file opened relative to a "
                "directory descriptor (os.open with dir_fd), a stat of a file, or "
                "what ctypes or _posixsubprocess do. No operating-system "
                "confinement applies here (it needs Linux Landlock ABI 3 or "
                "later, under mode enforce)";
            c.level = governance::EnforcementLevel::ADVISORY;
            c.resolution =
                "Treat these rules as covering NAAb code and embedded Python "
                "only, block the subprocess languages in languages.blocked, or "
                "set security.sandbox_level to \"restricted\", which refuses "
                "polyglot execution outright";
            results.push_back(c);
        }
    }

    // CONTRA-015 (Bundle 24 PR 2, A250(a)): filesystem.mode "read"/"none" and
    // network.enabled false do not reach a separate-process language either.
    // CONTRA-013 fired only for path lists. Observed on master f36344e6 at
    // `elevated` with shell on: under mode "read" and "none" a <<sh>> block
    // wrote a file while file.write was refused in the same config; under
    // network.enabled false a bash block connected to a local listener while
    // embedded Python was refused; at `standard` a PHP block wrote under
    // "read". Every subject run read Governance: PASS with no warning.
    // ADVISORY, hardcoded, for CONTRA-013's reason: it names a limit of the
    // engine, which no edit of these keys removes. Silent whenever no
    // separate-process language can run (the helper CONTRA-013 shares).
    {
        const std::string& fs_mode = r.capabilities.filesystem.mode;
        // Bundle 24 PR 3: OS confinement enforces the mode on a separate-process
        // block (Landlock ABI 3+) and refuses its TCP (ABI 4+); then only UDP
        // is left, and the warning says so instead of falling silent.
        const int ll_abi = osConfinementShort().empty() ? 0 : naab::oscage::support().abi;
        const bool fs_narrowed = (fs_mode == "read" || fs_mode == "none") && ll_abi < 3;
        const bool net_off = !r.network_allowed || !r.capabilities.network.enabled;
        if (net_off && ll_abi >= 4 && separateProcessLanguageReachable(r)) {
            ContradictionResult c;
            c.pattern_id = "CONTRA-015";
            c.description =
                "capabilities.network.enabled false refuses connections for NAAb's "
                "standard library and the in-process languages, and the operating "
                "system (Linux Landlock) refuses TCP to a polyglot block that runs "
                "as a separate process. UDP, DNS lookups included, has no Landlock "
                "rule: such a block can still send and receive datagrams";
            c.level = governance::EnforcementLevel::ADVISORY;
            c.resolution =
                "Block the subprocess languages in languages.blocked, or set "
                "capabilities.shell.enabled to false, which refuses every "
                "separate-process language";
            results.push_back(c);
        } else if ((fs_narrowed || net_off) && separateProcessLanguageReachable(r)) {
            std::string what;
            if (fs_narrowed)
                what = "capabilities.filesystem.mode \"" + fs_mode + "\" refuses writes";
            if (net_off) {
                if (!what.empty()) what += " and ";
                what += "capabilities.network.enabled false refuses connections";
            }
            const std::string outside = (fs_narrowed && net_off) ? "both settings" : "this setting";
            const std::string can = (fs_narrowed && net_off)
                                        ? "write files and open network connections"
                                        : (fs_narrowed ? "write files" : "open network connections");
            ContradictionResult c;
            c.pattern_id = "CONTRA-015";
            c.description =
                what + " for NAAb's standard library and the in-process languages "
                "(embedded Python, JavaScript, SQL). A polyglot block that runs as a "
                "separate process (shell, ruby, node, php and similar) is outside " +
                outside + ": it can " + can + " through its own runtime. " +
                (ll_abi >= 3
                     ? std::string("Its files are confined by the operating system (Linux Landlock "
                                   "ABI ") + std::to_string(ll_abi) +
                           "); its network connections are not, which needs ABI 4"
                     : std::string("No operating-system confinement applies here"));
            c.level = governance::EnforcementLevel::ADVISORY;
            c.resolution =
                "Disable shell (capabilities.shell.enabled: false), which refuses "
                "every separate-process language, block those languages in "
                "languages.blocked, or set security.sandbox_level to "
                "\"restricted\", which refuses polyglot execution outright";
            results.push_back(c);
        }
    }

    // CONTRA-014: a circuit_breaker child is enabled but the circuit breaker is not.
    //
    // circuit_breaker.enabled defaults to FALSE, and both output admissibility
    // (every call site in agent_impl.cpp tests circuit_breaker.enabled AND
    // output_admissibility.enabled) and governance-level escalation (the target
    // level is only computed under cb.enabled) sit behind it. So a config that
    // writes only "circuit_breaker": {"output_admissibility": {"enabled": true}}
    // gets no gate, no OUTPUT_ADMISSIBILITY_EVAL event and no warning: the
    // child reads as live and never runs. An outside dogfood run (Gemini,
    // release-notes pipeline, F-01) lost all ten runs' admissibility this way
    // and found it only by reading the source. step_up_enabled is half-masked:
    // the expired-lease trigger still fires, but the level trigger
    // (step_up_at_level) needs a level, and levels need the breaker.
    // Unlike CONTRA-013 this names two keys that disagree, so it takes
    // contradiction_detection.max_level like its siblings.
    {
        const auto& cb = r.circuit_breaker;
        if (!cb.enabled) {
            std::vector<std::string> masked;
            if (cb.output_admissibility.enabled)
                masked.push_back("output_admissibility (never evaluated)");
            if (cb.step_up_enabled)
                masked.push_back("step_up_enabled (level-triggered challenges never fire; "
                                 "only an expired lease triggers one)");
            if (!masked.empty()) {
                std::string list;
                for (const auto& m : masked) { if (!list.empty()) list += "; "; list += m; }
                ContradictionResult c;
                c.pattern_id = "CONTRA-014";
                c.description = "circuit_breaker.enabled is false (the default), so these "
                                "circuit_breaker settings do not run: " + list;
                c.level = level;
                c.resolution = "Set circuit_breaker.enabled to true, or remove the settings "
                               "that depend on it";
                results.push_back(c);
            }
        }
    }

    return results;
}

// A rule of the person who runs an app and one of its author may differ on the same
// thing: that is what theirs are for, the stricter one holds, and neither has a config
// to put right. CONTRA-001 even kept the app from starting under `"shell": false`.
// What stays is what the author's rules say against each other, and what names the
// limit of a protection the person asked for.
std::vector<ContradictionResult> GovernanceEngine::contradictionsForUser() const {
    std::vector<ContradictionResult> kept;
    for (auto& c : contradictionsIn(rules())) {
        const bool authors = author_contradictions_.count(c.pattern_id + c.description) > 0;
        const bool theirs = c.pattern_id == "CONTRA-013" || c.pattern_id == "CONTRA-015" ||
                            (c.pattern_id == "CONTRA-010" && rules().shell_allowed);
        if (!authors && !theirs) continue;
        if (!authors && c.pattern_id == "CONTRA-010")   // what NAAB_APP_RULES takes
            c.resolution = "Your rules can refuse that too: {\"restrictions\": {\"code_injection\": true}}";
        kept.push_back(std::move(c));
    }
    return kept;
}

std::vector<ContradictionResult> GovernanceEngine::detectContradictions() {
    std::vector<ContradictionResult> results =
        user_rules_path_.empty() ? contradictionsIn(rules()) : contradictionsForUser();

    // Record each contradiction as a governance finding.
    //
    // rule_name goes to formatError as well as to enforce(). It used to be ""
    // there, and the two paths disagreed about whether the operator ever learns
    // which pattern fired: ADVISORY findings carry the rule through the finding
    // record and print `contradiction.CONTRA-00N`, but a SOFT/HARD contradiction
    // ABORTS THE LOAD and all the operator sees is the formatted error -- which
    // rendered `Rule: ` empty. CONTRA-001 is hardcoded SOFT, so the one
    // contradiction that stops a run was also the one that would not name itself.
    for (const auto& c : results) {
        std::string rule_name = "contradiction." + c.pattern_id;
        enforce(rule_name, c.level,
                formatError(c.level, c.description, "", rule_name, c.resolution, "", ""));
    }

    return results;
}

// ============================================================================
// Pass 2: Post-Execution Validation Audit
// ============================================================================

void GovernanceEngine::addPolyglotExecution(const PolyglotExecutionRecord& record) {
    std::lock_guard<std::mutex> lock(audit_data_mutex_);
    polyglot_executions_.push_back(record);

    // Cross-block flow detection: check if any bound_vars were output by a previous block
    if (polyglot_executions_.size() > 1) {
        for (size_t prev = 0; prev < polyglot_executions_.size() - 1; ++prev) {
            const auto& prev_rec = polyglot_executions_[prev];
            // One flow record per previous block that produced output, carrying
            // every bound variable. It is unsanitized when ANY of them is
            // tainted: it used to be judged by the first bound variable alone,
            // so binding [clean, tainted] passed a gate that refused [tainted,
            // clean] (A127; written that way when the audit was advisory only,
            // 56f25210, and made blocking by gate_cross_block, 3e3013dd).
            if (prev_rec.captured_output.empty() || record.bound_vars.empty()) continue;
            CrossBlockFlow flow;
            flow.from_block_line = prev_rec.source_line;
            flow.from_language = prev_rec.language;
            flow.to_block_line = record.source_line;
            flow.to_language = record.language;
            flow.vars = record.bound_vars;
            flow.sanitized = true;
            for (size_t vi = 0; vi < record.bound_vars.size(); ++vi) {
                // The value's own taint where the engine knows it (the VM); the
                // name is a different binding's state for a local (A121(b))
                const bool tainted = vi < record.bound_tainted.size()
                    ? record.bound_tainted[vi] : isTainted(record.bound_vars[vi]);
                if (tainted) { flow.sanitized = false; break; }
            }
            cross_block_flows_.push_back(flow);
        }
    }
}

void GovernanceEngine::addTaintFlow(const TaintFlowRecord& flow) {
    std::lock_guard<std::mutex> lock(audit_data_mutex_);
    taint_flows_.push_back(flow);
}

void GovernanceEngine::addSideEffect(const std::string& type, const std::string& detail,
                                      const std::string& file, int line) {
    std::lock_guard<std::mutex> lock(audit_data_mutex_);
    side_effects_.push_back({type, detail, file, line});
}

void GovernanceEngine::runPostExecutionAudit() {
    if (!active_) return;

    // A275: one copy, taken under audit_data_mutex_ alone; nothing below
    // holds it while it records a result.
    const AuditDataSnapshot audit = auditDataSnapshot();
    auditPolyglotOutputs(audit);
    auditTaintFlows(audit);
    auditDeterminism(audit);
    auditSemanticCorrectness(audit);
    auditCrossBlockFlows(audit);
    auditSideEffects(audit);
    {
        // The audits above append pass2.* results per polyglot block with no
        // cap of their own (V-GOV-024) — a loop of N blocks adds up to ~7N.
        std::lock_guard<std::mutex> lock(results_mutex_);
        capCheckResultsLocked();
    }
    printValidationReport(audit);
}

GovernanceEngine::AuditDataSnapshot GovernanceEngine::auditDataSnapshot() const {
    std::lock_guard<std::mutex> lock(audit_data_mutex_);
    return AuditDataSnapshot{polyglot_executions_, taint_flows_, side_effects_, cross_block_flows_};
}

void GovernanceEngine::auditPolyglotOutputs(const AuditDataSnapshot& a) {
    for (const auto& rec : a.polyglot) {
        if (rec.captured_output.empty()) continue;

        // Check for secrets in output
        std::string err = checkSecrets(rec.captured_output, rec.source_line);
        if (!err.empty()) {
            appendCheckResult({"pass2.output_secrets", EnforcementLevel::ADVISORY,
                false, rec.language + " L" + std::to_string(rec.source_line) + ": " + err,
                "pass2_output", "medium", rec.source_line, rec.file, {}, {}});
        }

        // Check for PII in output
        err = checkPii(rec.captured_output, rec.source_line);
        if (!err.empty()) {
            appendCheckResult({"pass2.output_pii", EnforcementLevel::ADVISORY,
                false, rec.language + " L" + std::to_string(rec.source_line) + ": " + err,
                "pass2_output", "medium", rec.source_line, rec.file, {}, {}});
        }

        // Check for high-entropy output (possible leaked credentials)
        err = checkOutputEntropy(rec.captured_output, rec.source_line);
        if (!err.empty()) {
            appendCheckResult({"pass2.output_entropy", EnforcementLevel::ADVISORY,
                false, rec.language + " L" + std::to_string(rec.source_line) + ": " + err,
                "pass2_output", "low", rec.source_line, rec.file, {}, {}});
        }

        // Check for error dumps in output
        err = checkErrorDumps(rec.captured_output, rec.source_line);
        if (!err.empty()) {
            appendCheckResult({"pass2.output_error_dump", EnforcementLevel::ADVISORY,
                false, rec.language + " L" + std::to_string(rec.source_line) + ": " + err,
                "pass2_output", "low", rec.source_line, rec.file, {}, {}});
        }

        // Wire the polyglot_output plugin trigger (designed but never invoked until now)
        if (!in_plugin_check_) {
            checkPluginRules("polyglot_output", {
                {"output", interpreter::NaabVal::makeString(rec.captured_output)},
                {"language", interpreter::NaabVal::makeString(rec.language)},
                {"source_file", interpreter::NaabVal::makeString(rec.file)},
                {"line", interpreter::NaabVal::makeInt(rec.source_line)},
                {"duration_us", interpreter::NaabVal::makeInt(static_cast<int>(rec.duration_us))},
                {"exit_code", interpreter::NaabVal::makeInt(rec.exit_code)},
            }, rec.source_line);
        }
    }
}

void GovernanceEngine::auditTaintFlows(const AuditDataSnapshot& a) {
    const auto& taint_flows = a.taint;
    // Taint flows are recorded as they are refused: taintedSinkDecision()
    // pushes each one under this lock (addTaintFlow() has no caller). Only
    // BLOCKED flows are recorded, so the allowed and sanitized counts below
    // stay 0.
    // Pass 2 just records a summary finding
    if (taint_flows.empty()) return;

    int blocked = 0, allowed = 0, sanitized = 0;
    for (const auto& f : taint_flows) {
        if (f.decision == "blocked" || f.decision == "BLOCKED") blocked++;
        else if (f.decision == "allowed" || f.decision == "ALLOWED") allowed++;
        else if (f.decision == "sanitized" || f.decision == "SANITIZED") sanitized++;
    }

    std::string msg = std::to_string(taint_flows.size()) + " taint flow(s): " +
        std::to_string(blocked) + " blocked, " +
        std::to_string(allowed) + " allowed, " +
        std::to_string(sanitized) + " sanitized";

    appendCheckResult({"pass2.taint_summary", EnforcementLevel::ADVISORY,
        allowed == 0, msg, "pass2_taint", allowed > 0 ? "high" : "low",
        0, "", {}, {}});
}

void GovernanceEngine::auditDeterminism(const AuditDataSnapshot& a) {
    for (const auto& rec : a.polyglot) {
        std::string err = checkDeterminism(rec.language, rec.final_code, rec.source_line);
        if (!err.empty()) {
            appendCheckResult({"pass2.determinism", EnforcementLevel::ADVISORY,
                false, rec.language + " L" + std::to_string(rec.source_line) + ": " + err,
                "pass2_determinism", "low", rec.source_line, rec.file, {}, {}});
        }
    }
}

void GovernanceEngine::auditSemanticCorrectness(const AuditDataSnapshot& a) {
    for (const auto& rec : a.polyglot) {
        // Empty output check: only meaningful when output was expected to be captured
        // Many executors write to stdout directly (not captured), so this only fires
        // when captured_output is empty AND we have no contract verification AND no result
        // Skip: captured output depends on executor implementation
        // Only report for blocks with explicit return contracts
        // (empty captured_output on subprocess executors is normal)

        // Non-zero exit code
        if (rec.exit_code != 0) {
            appendCheckResult({"pass2.exit_code", EnforcementLevel::ADVISORY,
                false, rec.language + " L" + std::to_string(rec.source_line) +
                ": subprocess exited with code " + std::to_string(rec.exit_code),
                "pass2_semantic", "medium", rec.source_line, rec.file, {}, {}});
        }

        // Contract verification result
        if (rec.contract_verified) {
            appendCheckResult({"pass2.contract", EnforcementLevel::ADVISORY,
                true, rec.language + " L" + std::to_string(rec.source_line) +
                ": -> JSON contract verified",
                "pass2_semantic", "low", rec.source_line, rec.file, {}, {}});
        }
    }
}

void GovernanceEngine::auditCrossBlockFlows(const AuditDataSnapshot& a) {
    if (a.cross.empty()) return;

    int unsanitized = 0;
    for (const auto& f : a.cross) {
        if (!f.sanitized) unsanitized++;
    }

    if (unsanitized > 0) {
        // F14: gate_cross_block enables enforcement beyond advisory
        EnforcementLevel cbLevel = EnforcementLevel::ADVISORY;
        if (rules().taint_tracking.gate_cross_block) {
            cbLevel = rules().taint_tracking.cross_block_level;
        }
        appendCheckResult({"pass2.cross_block_taint", cbLevel,
            false, std::to_string(unsanitized) + " cross-block data flow(s) without sanitization",
            "pass2_cross_block", "medium", 0, "", {}, {}});

        if (cbLevel != EnforcementLevel::ADVISORY) {
            enforce("pass2.cross_block_taint", cbLevel,
                fmt::format("{} unsanitized cross-block data flow(s) detected", unsanitized));
        }
    }
}

void GovernanceEngine::auditSideEffects(const AuditDataSnapshot&) {
    // Side effects are informational — recorded for the report, not violations
    // No check_results_ added unless there's something suspicious
}

std::string GovernanceEngine::computeCoverageReport() const {
    // Caller holds results_mutex_ (its one caller, printValidationReport(),
    // does): read check_results_ directly, a snapshot here would deadlock.
    std::map<std::string, std::pair<int, int>> category_stats;  // {total, failed}
    for (const auto& cr : check_results_) {
        auto& stats = category_stats[cr.category];
        stats.first++;
        if (!cr.passed) stats.second++;
    }

    int total_rules = static_cast<int>(check_results_.size());
    int exercised = 0;
    int pass1 = 0, pass2 = 0;
    for (const auto& cr : check_results_) {
        exercised++;
        if (cr.category.find("pass2") == 0) pass2++;
        else pass1++;
    }

    return std::to_string(exercised) + "/" + std::to_string(total_rules) +
           " governance rules exercised (pass 1: " + std::to_string(pass1) +
           ", pass 2: " + std::to_string(pass2) + ")";
}

// A174: a refused run ends with the same closing a finished run gets -- the
// summary, then the verdict -- instead of stopping at the error. Called on the
// CLI's refusal exits. Printed once as a precaution: no path reaches two
// refusal exits today (removing the guard turned no arm red).
void GovernanceEngine::printRefusalClosing() {
    std::string text = refusalClosingText();
    if (text.empty()) return;
    fputs(text.c_str(), stderr);
    fflush(stderr);
}

std::string GovernanceEngine::refusalClosingText() {
    if (refusal_closing_printed_.exchange(true)) return "";
    std::string summary = formatSummaryOneLine();
    std::string rule;
    {
        std::lock_guard<std::mutex> lock(results_mutex_);
        for (auto it = check_results_.rbegin(); it != check_results_.rend(); ++it) {
            if (!it->passed && dispositionOf(*it) == "refused") { rule = it->rule_name; break; }
        }
    }
    std::string out;
    if (!summary.empty()) out += "\n" + summary;
    try { out += historyPrecedentLines(getCheckResults()); } catch (...) {}   // PR 3
    try { out += historyClosingLine(); } catch (...) {}   // Bundle 20: before the verdict
    out += rule.empty() ? std::string("-- Governance: REFUSED --\n")
                        : "-- Governance: REFUSED (" + rule + ") --\n";
    return out;
}

void GovernanceEngine::printValidationReport(const AuditDataSnapshot& audit) {
    // A275: the audit data comes from the caller's copy; this function holds
    // results_mutex_ and takes no other engine lock.
    const auto& polyglot_executions = audit.polyglot;
    const auto& taint_flows = audit.taint;
    const auto& cross_block_flows = audit.cross;
    const auto& side_effects = audit.side;
    std::lock_guard<std::mutex> lock(results_mutex_);
    // Count pass 2 findings
    // A193: the counts include what the cap evicted.
    int pass2_checks = static_cast<int>(evicted_.pass2_checks),
        pass2_findings = static_cast<int>(evicted_.pass2_findings);
    std::vector<const CheckResult*> pass2_results;
    for (const auto& cr : check_results_) {
        if (cr.category.find("pass2") == 0) {
            pass2_checks++;
            if (!cr.passed) pass2_findings++;
            pass2_results.push_back(&cr);
        }
    }

    // Count pass 1 stats
    int pass1_checks = static_cast<int>(evicted_.total - evicted_.pass2_checks),
        pass1_hard = static_cast<int>(evicted_.pass1_hard),
        pass1_soft = static_cast<int>(evicted_.pass1_soft),
        pass1_advisory = static_cast<int>(evicted_.pass1_advisory);
    for (const auto& cr : check_results_) {
        if (cr.category.find("pass2") != 0) {
            pass1_checks++;
            if (!cr.passed) {
                if (cr.level == EnforcementLevel::HARD) pass1_hard++;
                else if (cr.level == EnforcementLevel::SOFT) pass1_soft++;
                else pass1_advisory++;
            }
        }
    }

    // Compact mode: no pass 2 findings. PASS is the after-run audit's verdict;
    // the counts before it are what happened during the run, by disposition,
    // so they agree with the summary line above (A39(c)). It read "(N static,
    // M runtime, 0 violations)": "static" counted the runtime gates too, and
    // "0 violations" counted only the audit, below two overridden refusals.
    if (pass2_findings == 0) {
        std::vector<CheckResult> run_results;
        for (const auto& cr : check_results_) {
            if (cr.category.find("pass2") != 0) run_results.push_back(cr);
        }
        DispositionCounts c = countDispositions(run_results);
        c.add(evicted_.run);   // A193
        std::vector<std::string> parts;
        if (c.warned) parts.push_back(fmt::format("{} warning{}", c.warned, c.warned == 1 ? "" : "s"));
        if (c.overridden) parts.push_back(fmt::format("{} overridden", c.overridden));
        if (c.approved) parts.push_back(fmt::format("{} approved", c.approved));
        if (c.audit_only) parts.push_back(fmt::format("{} audit-only", c.audit_only));
        if (c.refused) parts.push_back(fmt::format("{} refused", c.refused));
        std::string during;
        for (size_t i = 0; i < parts.size(); ++i) during += (i ? ", " : "") + parts[i];
        try {   // Bundle 20: before the verdict
            const std::string hl = historyClosingLineFrom(check_results_);
            if (!hl.empty()) fputs(hl.c_str(), stderr);
        } catch (...) {}
        naab::safePrint(stderr, "-- Governance: PASS ({}after-run audit: 0 findings) --\n",
                   during.empty() ? std::string() : during + "; ");
        return;
    }

    // Full report
    naab::safePrint(stderr, "--- Governance Validation -----------------------------------------------\n");

    // Static Analysis summary
    naab::safePrint(stderr, "  Static Analysis (pre-execution):\n");
    int pass1_passed = pass1_checks - pass1_hard - pass1_soft - pass1_advisory;
    naab::safePrint(stderr, "    {} checks run: {} passed, {} hard, {} soft, {} advisory\n",
               pass1_checks, pass1_passed, pass1_hard, pass1_soft, pass1_advisory);

    // Polyglot Output Audit
    if (!polyglot_executions.empty()) {
        std::map<std::string, int> lang_counts;
        for (const auto& rec : polyglot_executions) lang_counts[rec.language]++;
        naab::safePrint(stderr, "\n  Polyglot Output Audit:\n");
        std::string langs;
        for (const auto& [lang, count] : lang_counts) {
            if (!langs.empty()) langs += ", ";
            langs += lang + " (" + std::to_string(count) + ")";
        }
        naab::safePrint(stderr, "    {} blocks executed: {}\n",
                   polyglot_executions.size(), langs);

        for (const auto* cr : pass2_results) {
            if (cr->category == "pass2_output" && !cr->passed) {
                naab::safePrint(stderr, "    ! [advisory] {}\n", cr->message);
            }
        }
    }

    // Taint Flow Audit
    if (!taint_flows.empty()) {
        naab::safePrint(stderr, "\n  Taint Flow Audit:\n");
        for (const auto* cr : pass2_results) {
            if (cr->category == "pass2_taint") {
                naab::safePrint(stderr, "    {}\n", cr->message);
            }
        }
        for (const auto& f : taint_flows) {
            std::string icon = (f.decision == "BLOCKED" || f.decision == "blocked") ? "OK" : "!";
            naab::safePrint(stderr, "    {} {} -> {}: {}\n",
                       icon, f.var_name,
                       f.sink_type.empty() ? "(no sink)" : f.sink_type,
                       f.decision);
        }
    }

    // Cross-Block Data Flow
    if (!cross_block_flows.empty()) {
        int crossings = 0;
        for (const auto& f : cross_block_flows) {
            if (f.from_language != f.to_language) crossings++;
        }
        naab::safePrint(stderr, "\n  Cross-Block Data Flow:\n");
        naab::safePrint(stderr, "    {} block-to-block flows, {} language boundary crossings\n",
                   cross_block_flows.size(), crossings);
        for (const auto* cr : pass2_results) {
            if (cr->category == "pass2_cross_block" && !cr->passed) {
                naab::safePrint(stderr, "    ! [advisory] {}\n", cr->message);
            }
        }
    }

    // Determinism
    bool has_determinism = false;
    for (const auto* cr : pass2_results) {
        if (cr->category == "pass2_determinism" && !cr->passed) {
            if (!has_determinism) {
                naab::safePrint(stderr, "\n  Determinism:\n");
                has_determinism = true;
            }
            naab::safePrint(stderr, "    ! {}\n", cr->message);
        }
    }

    // Resource Usage
    if (!polyglot_executions.empty()) {
        int64_t total_us = 0;
        std::map<std::string, int64_t> lang_time;
        for (const auto& rec : polyglot_executions) {
            total_us += rec.duration_us;
            lang_time[rec.language] += rec.duration_us;
        }
        naab::safePrint(stderr, "\n  Resource Usage:\n");
        std::string time_breakdown;
        for (const auto& [lang, us] : lang_time) {
            if (!time_breakdown.empty()) time_breakdown += ", ";
            time_breakdown += lang + ": " + std::to_string(us / 1000) + "ms";
        }
        naab::safePrint(stderr, "    Polyglot: {}ms total ({})\n", total_us / 1000, time_breakdown);
    }

    // Side Effects
    {
        if (!side_effects.empty()) {
            std::map<std::string, int> effect_counts;
            for (const auto& se : side_effects) effect_counts[se.type]++;
            naab::safePrint(stderr, "\n  Side Effects:\n");
            for (const auto& [type, count] : effect_counts) {
                naab::safePrint(stderr, "    {} {}: {}\n", count, type,
                           count == 1 ? side_effects.front().detail : "(multiple)");
            }
        }
    }

    // Semantic Correctness
    {
        int contracts_verified = 0, contracts_total = 0;
        bool any_empty = false;
        for (const auto* cr : pass2_results) {
            if (cr->category == "pass2_semantic") {
                if (cr->rule_name == "pass2.contract") {
                    contracts_total++;
                    if (cr->passed) contracts_verified++;
                }
                if (cr->rule_name == "pass2.empty_output") any_empty = true;
            }
        }
        if (contracts_total > 0 || any_empty) {
            naab::safePrint(stderr, "\n  Semantic Correctness:\n");
            if (contracts_total > 0) {
                naab::safePrint(stderr, "    {}/{} contracts verified (-> JSON)\n",
                           contracts_verified, contracts_total);
            }
            if (any_empty) {
                for (const auto* cr : pass2_results) {
                    if (cr->rule_name == "pass2.empty_output" && !cr->passed) {
                        naab::safePrint(stderr, "    ! [advisory] {}\n", cr->message);
                    }
                }
            }
        }
    }

    // Coverage
    naab::safePrint(stderr, "\n  Coverage:\n    {}\n", computeCoverageReport());

    // Verdict
    int total_violations = pass1_hard + pass1_soft + pass2_findings;
    std::string verdict = total_violations == 0 ? "PASS" : "FINDINGS";
    try {   // Bundle 20: before the verdict
        const std::string hl = historyClosingLineFrom(check_results_);
        if (!hl.empty()) fputs(("\n" + hl).c_str(), stderr);
    } catch (...) {}
    naab::safePrint(stderr, "\n  Verdict: {} ({} hard, {} soft, {} advisory, {} runtime)\n",
               verdict, pass1_hard, pass1_soft, pass1_advisory, pass2_findings);
    naab::safePrint(stderr, "-------------------------------------------------------------------------\n");
}

// ============================================================================
// Behavioral Sequence Detection — emitEvent / checkBehavioralSequence / checkContextDrift
// ============================================================================

// --- `naab-lang mcp` worker plumbing ------------------------------------------

const std::vector<std::string>& GovernanceEngine::leaseActions() {
    static const std::vector<std::string> kActions = {
        "FS_READ", "FS_WRITE", "NET_CONNECT", "SHELL_EXEC",
        "ENV_READ", "ENV_WRITE", "AGENT_SEND"};
    return kActions;
}

void GovernanceEngine::setLeaseGrant(const std::vector<std::string>& actions) {
    g_lease_grant = actions;
    g_lease_active.store(true, std::memory_order_release);
}

bool GovernanceEngine::leaseGrantActive() {
    return g_lease_active.load(std::memory_order_acquire);
}

bool GovernanceEngine::leaseGrants(const std::string& action) {
    if (!leaseGrantActive()) return true;
    return std::find(g_lease_grant.begin(), g_lease_grant.end(), action) != g_lease_grant.end();
}

bool GovernanceEngine::setCapabilityManifest(const CapabilityManifest& m) {
    std::lock_guard<std::mutex> lk(g_manifest_set_mutex);
    if (g_manifest_active.load(std::memory_order_acquire)) return false;
    auto r = std::make_shared<ResolvedCapabilityManifest>();
    r->m = m;
    for (const auto& e : m.files_read) r->read_abs.push_back(resolveManifestEntry(m.base_dir, e));
    for (const auto& e : m.files_write) r->write_abs.push_back(resolveManifestEntry(m.base_dir, e));
    for (const auto& [path, hash] : m.modules)
        r->modules_abs[resolveManifestEntry(m.base_dir, path)] = hash;
    r->sig_path = m.path + ".sig";
    g_manifest = std::move(r);
    g_manifest_active.store(true, std::memory_order_release);
    return true;
}

bool GovernanceEngine::capabilityManifestActive() {
    return g_manifest_active.load(std::memory_order_acquire);
}

const CapabilityManifest* GovernanceEngine::activeCapabilityManifest() {
    if (!capabilityManifestActive()) return nullptr;
    return &g_manifest->m;
}

void GovernanceEngine::manifestFileLists(std::vector<std::string>& read,
                                         std::vector<std::string>& write) const {
    read.clear();
    write.clear();
    if (!capabilityManifestActive()) return;
    const auto& rm = *g_manifest;
    read = rm.read_abs;
    write = rm.write_abs;
    // A module the manifest pins is readable to the program (checkPathAccessImpl).
    for (const auto& m : rm.modules_abs) read.push_back(m.first);
}

bool GovernanceEngine::manifestGrants(const std::string& action) {
    if (!capabilityManifestActive()) return true;
    const auto& a = g_manifest->m.actions;
    return std::find(a.begin(), a.end(), action) != a.end();
}

void GovernanceEngine::setEventStreamFd(int fd) {
    g_event_stream_fd.store(fd, std::memory_order_release);
}

// Write one recorded event to the MCP server's pipe. Called at the engine's two
// recordEvent() sites -- emitEvent() and the step checkPreExecution() refuses,
// which is recorded so the pattern resets and must reach the ledger too, or the
// next worker would replay the pattern one step from completion. Written as the
// event happens: a worker that is cancelled, times out or crashes loses nothing
// it already recorded, and a program cannot take back what it wrote, as it
// could truncate a file. A line is at most ~400 bytes, under PIPE_BUF, so
// concurrent writers never interleave; the mutex orders them anyway. If the
// server has gone the write fails (or SIGPIPE ends the worker): either way the
// stream stops, which is right -- nothing is left to read it.
static void streamSequenceEvent(const RuntimeEvent& ev) {
#ifndef _WIN32
    int fd = g_event_stream_fd.load(std::memory_order_acquire);
    if (fd < 0) return;
    nlohmann::json j;
    j["t"] = runtimeEventStepName(ev.type);
    j["d"] = ev.detail.size() > 256 ? ev.detail.substr(0, 256) : ev.detail;
    if (!ev.agent_config.empty())
        j["a"] = ev.agent_config.size() > 128 ? ev.agent_config.substr(0, 128) : ev.agent_config;
    std::string line = j.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
    std::lock_guard<std::mutex> lk(g_event_stream_mutex);
    const char* p = line.data();
    size_t left = line.size();
    while (left > 0) {
        ssize_t n = ::write(fd, p, left);
        if (n < 0) {
            if (errno == EINTR) continue;
            g_event_stream_fd.store(-1, std::memory_order_release);
            return;
        }
        p += n;
        left -= static_cast<size_t>(n);
    }
#else
    (void)ev;
#endif
}

bool GovernanceEngine::seedSequenceEvents(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;
    // Bounded like the ledger that wrote it: the server never sends more than
    // the larger of window_size and the patterns' reach, and a hostile or
    // corrupt file must not turn into unbounded work before the program runs.
    constexpr size_t kMaxSeedEvents = 100000;
    constexpr size_t kMaxLine = 4096;
    const auto now = std::chrono::steady_clock::now();
    std::string line;
    size_t n = 0;
    while (n < kMaxSeedEvents && std::getline(in, line)) {
        if (line.empty() || line.size() > kMaxLine) continue;
        nlohmann::json j;
        try { j = nlohmann::json::parse(line); } catch (...) { continue; }
        if (!j.is_object() || !j.contains("t") || !j["t"].is_string()) continue;
        RuntimeEvent ev;
        if (!runtimeEventTypeFromStepName(j["t"].get<std::string>(), ev.type)) continue;
        if (j.contains("d") && j["d"].is_string()) ev.detail = j["d"].get<std::string>();
        if (j.contains("a") && j["a"].is_string()) ev.agent_config = j["a"].get<std::string>();
        // Turns are per agent handle and handles do not survive a process, so
        // a replayed event carries turn 0 ("no turn"): only time decay applies.
        // That keeps a pattern alive longer, never shorter.
        ev.turn = 0;
        long long age_ms = 0;
        if (j.contains("age_ms") && j["age_ms"].is_number_integer())
            age_ms = std::max<long long>(0, j["age_ms"].get<long long>());
        auto since_epoch = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
        age_ms = std::min<long long>(age_ms, since_epoch > 1 ? since_epoch - 1 : 0);
        ev.timestamp = now - std::chrono::milliseconds(age_ms);
        // recordEvent() keeps a supplied timestamp, so decay sees the real age.
        // Its match result is discarded: history, not a new action.
        (void)sequence_detector_.recordEvent(ev);
        ++n;
    }
    return true;
}

// B7: set by AgentTurnEventScope (agentSend); read by emitEvent on the same
// thread, so a batch worker's own send marks its own events only.
static thread_local bool t_in_agent_turn = false;

bool GovernanceEngine::exchangeInAgentTurn(bool in_turn) {
    bool prev = t_in_agent_turn;
    t_in_agent_turn = in_turn;
    return prev;
}

std::string GovernanceEngine::emitEvent(RuntimeEventType type, const std::string& detail,
                                         const std::string& file, int line,
                                         const std::string& content_fingerprint,
                                         int output_tokens, int thinking_tokens,
                                         const std::unordered_set<std::string>& content_keywords,
                                         int input_tokens, bool thinking_reported,
                                         std::shared_ptr<const naab::claims::ClaimReading> claims) {
    if (!bsd_enabled_.load(std::memory_order_acquire)) return "";

    // B9(a): this action was already recorded by checkPreExecution, which tested
    // it and let it through. Recording it again is the duplicate. One-shot --
    // the next event on this thread records normally. Returning "" is right
    // rather than merely convenient: the pre-check already ran enforce() for
    // this match and its result was returned to the caller, so re-enforcing
    // here would charge the same match twice through advisory escalation.
    if (t_preexec_consumed) {
        t_preexec_consumed = false;
        return "";
    }

    RuntimeEvent ev;
    ev.type = type;
    ev.detail = detail;
    ev.file = file;
    ev.line = line;
    ev.content_fingerprint = content_fingerprint;
    ev.input_tokens = input_tokens;
    ev.output_tokens = output_tokens;
    ev.thinking_tokens = thinking_tokens;
    ev.thinking_reported = thinking_reported;
    ev.content_keywords = content_keywords;
    ev.claims = std::move(claims);
    ev.in_agent_turn = t_in_agent_turn;
    ev.turn = t_event_agent_turn;
    ev.agent_handle = t_event_agent_handle;
    {
        ev.agent_config = t_event_agent_config;
    }
    ev.timestamp = std::chrono::steady_clock::now();

    auto match = sequence_detector_.recordEvent(ev);
    streamSequenceEvent(ev);
    if (!match.pattern_name.empty()) {
        return checkBehavioralSequence(match);
    }
    return "";
}

std::string GovernanceEngine::emitPolyglotEvent(const std::string& language,
                                                const std::string& file, int line) {
    if (!rules().behavioral_sequences.enabled) return "";
    if (language == "shell" || language == "sh" || language == "bash")
        return emitEvent(RuntimeEventType::SHELL_EXEC, "shell_exec", file, line);
    return emitEvent(RuntimeEventType::PROCESS_EXEC, "polyglot." + language, file, line);
}

void GovernanceEngine::setAgentTurn(int handle_id, int turn) {
    t_event_agent_handle = handle_id;
    t_event_agent_turn = turn;
    current_agent_handle_.store(handle_id, std::memory_order_relaxed);
    current_agent_turn_.store(turn, std::memory_order_relaxed);
}

// A12: effective agent identity for per-agent role gates. During a tool
// callback the acting agent's role (t_active_tool_role) governs; otherwise the
// process-level CLI --agent-id (agent_id_) does. This is what binds an
// agent.create() handle's tool-driven file/net/shell access to its role.
const std::string& GovernanceEngine::effectiveAgentId() const {
    return t_active_tool_role.empty() ? agent_id_ : t_active_tool_role;
}

// --- Function attribution -------------------------------------------------
// Thread-local so concurrent agent/polyglot worker threads each keep their own
// stack, matching t_active_tool_role above. Outermost-first.
static thread_local std::vector<std::string> t_function_stack;

void GovernanceEngine::syncFunctionStack(
        const std::function<const std::string&(size_t)>& at, size_t depth) {
    t_function_stack.clear();
    t_function_stack.reserve(depth);
    for (size_t i = 0; i < depth; i++) {
        const std::string& nm = at(i);
        // The VM wraps top-level code in a synthetic "<script>" frame; the
        // tree-walker has no frame there at all. Reporting "<script>" on one
        // engine and nothing on the other is an attribution parity gap -- and
        // "<script>" is not a function an operator can name in a config. Top
        // level is represented as ABSENT on both engines; capabilities.functions
        // reaches it through the "default" entry.
        if (nm == "<script>") continue;
        t_function_stack.push_back(nm);
    }
}

void GovernanceEngine::pushFunctionContext(const std::string& fn) {
    t_function_stack.push_back(fn);
}

void GovernanceEngine::popFunctionContext() {
    if (!t_function_stack.empty()) t_function_stack.pop_back();
}

const std::string& GovernanceEngine::currentFunction() const {
    static const std::string kNone;
    return t_function_stack.empty() ? kNone : t_function_stack.back();
}

const std::vector<std::string>& GovernanceEngine::functionStack() const {
    return t_function_stack;
}

std::vector<std::string> GovernanceEngine::swapFunctionStack(std::vector<std::string> stack) {
    std::swap(t_function_stack, stack);
    return stack;
}

std::string GovernanceEngine::pushActiveToolRole(const std::string& role) {
    std::string prev = t_active_tool_role;
    t_active_tool_role = role;
    return prev;
}

void GovernanceEngine::popActiveToolRole(const std::string& prev) {
    t_active_tool_role = prev;
}

std::string GovernanceEngine::activeToolRole() const {
    return t_active_tool_role;
}

void GovernanceEngine::setAgentContext(int handle_id, int turn,
                                       const std::string& config_name) {
    t_event_agent_handle = handle_id;
    t_event_agent_turn = turn;
    current_agent_handle_.store(handle_id, std::memory_order_relaxed);
    current_agent_turn_.store(turn, std::memory_order_relaxed);
    t_event_agent_config = config_name;
    {
        std::lock_guard<std::mutex> lock(agent_config_mutex_);
        current_agent_config_ = config_name;
    }
    // Bind config name to the handle's drift state so config reloads can
    // scope their rate-window reset to the agents that actually changed
    drift_analyzer_.setAgentConfigName(handle_id, config_name);
}

void GovernanceEngine::setInheritedPressure(int handle_id, double pressure) {
    drift_analyzer_.setInheritedPressure(handle_id, pressure);
}

void GovernanceEngine::recoverCoherence(int handle_id) {
    drift_analyzer_.resetCoherence(handle_id,
        rules().context_drift.coherence_recovery_amount);
}

std::string GovernanceEngine::snapshotCddState(int handle_id) const {
    if (!rules().telemetry_output.decision_snapshots) return "";
    return drift_analyzer_.snapshotState(handle_id);
}

// Read-only copy of pipeline depth, synced from agent_impl.cpp via setPipelineDepth().
// Thread-local fallback for call sites without a handle; the per-handle map in
// pipeline_depths_ is authoritative and survives cross-thread hops
// (agent.batch / fan_out workers run stages on pool threads).
static thread_local int t_pipeline_depth = 0;

void GovernanceEngine::setPipelineDepth(int handle_id, int depth) {
    t_pipeline_depth = depth;
    if (handle_id > 0) {
        std::lock_guard<std::mutex> lock(exposure_mutex_);
        if (depth > 0) pipeline_depths_[handle_id] = depth;
        else pipeline_depths_.erase(handle_id);
    }
}

int GovernanceEngine::consumeRiskBudget(const std::string& config, int cost) {
    // Find agent config to check if budget is configured
    const AgentConfig* ac = nullptr;
    for (const auto& a : rules().agents) {
        if (a.name == config) { ac = &a; break; }
    }
    if (!ac || ac->risk_budget <= 0) return -1;  // -1 = unlimited

    std::lock_guard<std::mutex> lock(risk_budget_mutex_);
    agent_risk_consumed_[config] += cost;
    return std::max(0, ac->risk_budget - agent_risk_consumed_[config]);   // A68: never the -1 sentinel
}

int GovernanceEngine::getRemainingBudget(const std::string& config) const {
    const AgentConfig* ac = nullptr;
    for (const auto& a : rules().agents) {
        if (a.name == config) { ac = &a; break; }
    }
    if (!ac || ac->risk_budget <= 0) return -1;  // unlimited

    std::lock_guard<std::mutex> lock(risk_budget_mutex_);
    auto it = agent_risk_consumed_.find(config);
    int consumed = (it != agent_risk_consumed_.end()) ? it->second : 0;
    // A68: floored at 0. Two charges can land between admission checks (a BSD
    // match and a coherence loss on one turn), and -1 is the "no budget"
    // sentinel: an overshoot to -1 read as unlimited at the next admission and
    // in agent.environment(), and the agent ran on (observed).
    return std::max(0, ac->risk_budget - consumed);
}

// F7: pipeline separation of duties.
//
// This lived in agentPipeline() as a hand-rolled branch that threw a plain
// std::runtime_error at HARD and SOFT. It was written five days before
// GovernanceHardError (fd97d0ae, "NAAb try/catch can no longer swallow HARD
// governance violations"), which migrated enforce() and never reached this
// site because it did not go through enforce(). So a configured HARD block was
// caught by a script's try/catch and the run carried on at exit 0 -- the exact
// bypass that commit closed everywhere else -- and DETECT fell into the
// advisory branch. Going through enforce() gives this check the same level
// semantics as every other one: HARD uncatchable, SOFT honouring the override,
// DETECT catchable, ADVISORY recorded (and subject to advisory escalation).
void GovernanceEngine::checkPipelineSeparation(size_t prev_stage, size_t stage,
                                               const std::string& shared_config) {
    const auto& sep = rules().pipeline_separation;
    if (!sep.enabled) return;
    clearTrace();
    addTrace(fmt::format("pipeline_separation: adjacent stages {} and {} share agent config '{}'",
                         prev_stage, stage, shared_config));
    enforce("pipeline_separation", sep.level,
        formatError(sep.level,
            fmt::format("Pipeline separation violation — adjacent stages {} and {} "
                "share agent config '{}'\n\n"
                "  Pipeline stages should use distinct agent configurations\n"
                "  to ensure separation of duties.\n",
                prev_stage, stage, shared_config),
            "", "pipeline_separation",
            lookupRationale("pipeline_separation"), "", ""));
}

// requirements.main_block. Both engines hand-rolled this: the tree-walker
// threw a plain runtime_error (exit 1, not 3, and its message printed a literal
// "{{ }}" because the text never went through fmt), and the VM's test could
// never be true. Same class as checkPipelineSeparation above.
void GovernanceEngine::checkMainBlockRequired(bool has_main_block) {
    // A297: judged before the program does anything.
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);
    if (!rules().require_main_block || has_main_block) return;
    const auto level = rules().main_block_level;
    clearTrace();
    addTrace("requirements.main_block: the program has no main { } block");
    enforce("requirements.main_block", level,
        formatError(level,
            "Program requires a main { } block\n",
            "", "requirements.main_block",
            "All programs must have a main { } block when governance requires it.\n"
            "Wrap your top-level code in: main { ... }",
            "fn run() { print(42) }",
            "main {\n    print(42)\n}"));
}

// F6: CRITICAL governance level = all autonomous actions suspended.
//
// Split out of checkAdmission() so the commit half of propose/commit can apply
// it WITHOUT the spend projection below. agent.commit() makes no API call, so
// projecting one more autonomous action against the limit would refuse a commit
// that costs nothing — but a CRITICAL suspension is not a spend guard, and a
// commit is precisely where a proposed transition becomes operationally real.
std::string GovernanceEngine::checkCriticalSuspension(const std::string& agent_config) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    if (!rules().exposure_tracking.enabled) return "";
    if (rules().circuit_breaker.enabled &&
        governance_level_.load(std::memory_order_relaxed) >= static_cast<int>(GovernanceLevel::CRITICAL)) {
        clearTrace();
        addTrace("admission_denied: governance level CRITICAL — all agent actions suspended");
        return enforce("exposure_tracking", EnforcementLevel::HARD,
            formatError(EnforcementLevel::HARD,
                fmt::format("Admission denied — governance level CRITICAL\n\n"
                    "  Agent: {}\n  All autonomous actions suspended until pressure subsides.\n",
                    agent_config),
                "", "exposure_tracking",
                lookupRationale("exposure_tracking"), "", ""));
    }
    return "";
}

std::string GovernanceEngine::checkAdmission(const std::string& agent_config) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    const auto& cfg = rules().exposure_tracking;
    if (!cfg.enabled) return "";

    std::string critical = checkCriticalSuspension(agent_config);
    if (!critical.empty()) return critical;

    // Project: would the NEXT action exceed thresholds?
    int projected_count = autonomous_actions_.load(std::memory_order_relaxed) + 1;

    if (cfg.max_autonomous_actions > 0 && projected_count > cfg.max_autonomous_actions) {
        clearTrace();
        addTrace(fmt::format("admission_denied: projected {} autonomous actions exceeds limit {}",
            projected_count, cfg.max_autonomous_actions));
        return enforce("exposure_tracking", cfg.level,
            formatError(cfg.level,
                fmt::format("Admission denied — action would exceed autonomous action limit\n\n"
                    "  Projected: {}\n  Limit: {}\n  Agent: {}\n",
                    projected_count, cfg.max_autonomous_actions, agent_config),
                "", "exposure_tracking",
                lookupRationale("exposure_tracking"), "", ""));
    }

    // Grounding check: deny if agent's coherence has decayed past floor
    if (cfg.coherence_floor > 0.0) {
        int handle_id = current_agent_handle_.load(std::memory_order_relaxed);
        auto state = drift_analyzer_.getDriftState(handle_id);
        if (state && state->coherence_score < cfg.coherence_floor) {
            clearTrace();
            addTrace(fmt::format("admission_denied: coherence {:.2f} below floor {:.2f} for agent '{}'",
                state->coherence_score, cfg.coherence_floor, agent_config));
            return enforce("exposure_tracking", cfg.level,
                formatError(cfg.level,
                    fmt::format("Admission denied — agent grounding has degraded\n\n"
                        "  Coherence: {:.2f}\n  Floor: {:.2f}\n  Agent: {}\n\n"
                        "  The agent's reference coupling has weakened past the admissible\n"
                        "  threshold. Further autonomous actions are blocked until coherence\n"
                        "  is restored (e.g., by providing clearer direction).\n",
                        state->coherence_score, cfg.coherence_floor, agent_config),
                    "", "exposure_tracking",
                    lookupRationale("exposure_tracking"), "", ""));
        }
    }

    // F3: Pipeline depth check — per-handle map is authoritative (survives
    // worker-thread hops); thread-local is the fallback for handle-less sites
    int effective_pipeline_depth = t_pipeline_depth;
    {
        int hid = current_agent_handle_.load(std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(exposure_mutex_);
        auto pit = pipeline_depths_.find(hid);
        if (pit != pipeline_depths_.end())
            effective_pipeline_depth = std::max(effective_pipeline_depth, pit->second);
    }
    if (cfg.max_pipeline_depth > 0 && effective_pipeline_depth > cfg.max_pipeline_depth) {
        clearTrace();
        addTrace(fmt::format("admission_denied: pipeline depth {} exceeds limit {} for agent '{}'",
            effective_pipeline_depth, cfg.max_pipeline_depth, agent_config));
        return enforce("exposure_tracking", cfg.level,
            formatError(cfg.level,
                fmt::format("Admission denied — pipeline nesting too deep\n\n"
                    "  Depth: {}\n  Limit: {}\n  Agent: {}\n",
                    effective_pipeline_depth, cfg.max_pipeline_depth, agent_config),
                "", "exposure_tracking",
                lookupRationale("exposure_tracking"), "", ""));
    }

    // A243: the agent handles made so far, the number agent.create() refuses
    // the next one at. This compared the config NAMES that had acted
    // (unique_agents_), so several handles of one config counted once, and
    // after a reload lowered the limit below the handles already made, sends
    // went on. A handle is made only under the limit, so this refuses only
    // when the limit has been lowered since.
    if (cfg.max_unique_agents > 0) {
        const int handles = agentHandlesCreated();
        if (handles > cfg.max_unique_agents) {
            clearTrace();
            addTrace(fmt::format("admission_denied: {} agent handles exceed the limit {}",
                handles, cfg.max_unique_agents));
            return enforce("exposure_tracking", cfg.level,
                formatError(cfg.level,
                    fmt::format("Admission denied — more agent handles than the limit allows\n\n"
                        "  Agent handles: {}\n  Limit: {}\n  Agent: {}\n",
                        handles, cfg.max_unique_agents, agent_config),
                    "", "exposure_tracking",
                    lookupRationale("exposure_tracking"), "", ""));
        }
    }

    // F12: Checkpoint cooldown — mandatory pause after reality checkpoint
    if (cfg.checkpoint_cooldown_turns > 0) {
        int handle_id = current_agent_handle_.load(std::memory_order_relaxed);
        auto state = drift_analyzer_.getDriftState(handle_id);
        if (state && state->last_checkpoint_turn >= 0) {
            int current_turn = state->last_checked_turn;
            int since = current_turn - state->last_checkpoint_turn;
            if (since >= 0 && since < cfg.checkpoint_cooldown_turns) {
                clearTrace();
                addTrace(fmt::format("admission_denied: checkpoint cooldown ({} of {} turns remaining)",
                    cfg.checkpoint_cooldown_turns - since, cfg.checkpoint_cooldown_turns));
                return enforce("exposure_tracking", cfg.level,
                    formatError(cfg.level,
                        fmt::format("Admission denied — checkpoint cooldown active\n\n"
                            "  Turns since checkpoint: {}\n  Cooldown: {}\n  Agent: {}\n",
                            since, cfg.checkpoint_cooldown_turns, agent_config),
                        "", "exposure_tracking",
                        lookupRationale("exposure_tracking"), "", ""));
            }
        }
    }

    // F8: Risk budget check
    {
        int remaining = getRemainingBudget(agent_config);
        if (remaining == 0) {  // exactly 0 means budget existed and is exhausted
            clearTrace();
            addTrace(fmt::format("admission_denied: agent '{}' risk budget exhausted", agent_config));
            return enforce("exposure_tracking", cfg.level,
                formatError(cfg.level,
                    fmt::format("Admission denied — agent risk budget exhausted\n\n"
                        "  Agent: {}\n  Remaining budget: 0\n",
                        agent_config),
                    "", "exposure_tracking",
                    lookupRationale("exposure_tracking"), "", ""));
        }
    }

    return "";
}

GovernanceEngine::OutputAdmissibilityResult
GovernanceEngine::checkOutputAdmissibility(
    int handle_id, int turn, const std::string& agent_config) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::After);  // A297

    OutputAdmissibilityResult result;
    const auto& oac = rules().circuit_breaker.output_admissibility;
    if (!rules().circuit_breaker.enabled || !oac.enabled)
        return result;  // admissible=true

    result.threshold = oac.threshold;
    result.action = oac.action;

    auto state = drift_analyzer_.getDriftState(handle_id);
    if (!state) {
        // No CDD data at all — the purest undetermined case. Left admissible
        // under the default policy, as before, but now labelled.
        result.undetermined = true;
        return result;
    }

    result.coherence_score = state->coherence_score;

    // PulseVerdict override: IMPAIRED forces inadmissible
    bool pulse_override = (getPulseVerdict() == PulseVerdict::IMPAIRED);

    if (state->coherence_score >= oac.threshold && !pulse_override) {
        // The gate would pass. Is the pass EVIDENCE?
        //
        // While a handle is inside its adaptive baseline window, `in_baseline`
        // suppresses every STATISTICAL signal's penalty, so coherence sits near
        // its ceiling whatever the agent is doing. Measured: with the window at
        // 12 on an 8-turn run, verbatim repetition, topic abandonment and
        // mandate parroting all passed unnoticed, and nothing distinguished
        // that from an agent behaving.
        //
        // This marks the PASS DIRECTION ONLY. A low coherence stays meaningful
        // while undetermined, because objective signals (byte-identical
        // repetition) are exempt from absorption and charged from turn 1 — so
        // the gate can still rule OUT, it just cannot rule IN.
        //
        // With adaptive baselining OFF there is no window, every signal charges
        // from the first turn, and a pass is determined — miscalibrated
        // perhaps, but not uninformed. "Undetermined" is about insufficient
        // observation, not about the calibration being wrong.
        const bool determined =
            !rules().context_drift.adaptive_baseline_enabled || state->baseline_complete;
        result.undetermined = !determined;

        std::unordered_map<std::string, std::string> oa_fields = {
            {"handle_id",   std::to_string(handle_id)},
            {"config_name", agent_config},
            {"turn",        std::to_string(turn)},
            {"result",      determined ? "pass" : "undetermined"},
            {"coherence",   fmt::format("{:.4f}", state->coherence_score)},
            {"threshold",   fmt::format("{:.4f}", oac.threshold)},
            {"action",      oac.action},
            {"baseline_state", rules().context_drift.adaptive_baseline_enabled
                                   ? (state->baseline_complete ? "complete" : "calibrating")
                                   : "disabled"},
            {"on_undetermined", oac.on_undetermined},
            // What happens to THIS response. `action` is the CONFIGURED
            // action-on-fail and is present on passing events too, so it read
            // as "quarantine" on every turn of a run that quarantined nothing.
            {"disposition", (determined || oac.on_undetermined == "pass") ? "admitted"
                            : oac.on_undetermined == "block" ? "blocked" : "quarantined"}
        };
        std::string snap = snapshotCddState(handle_id);
        if (!snap.empty()) oa_fields["cdd_snapshot"] = snap;
        writeAgentTelemetry("OUTPUT_ADMISSIBILITY_EVAL", oa_fields);

        if (determined || oac.on_undetermined == "pass") {
            return result;  // pass — the default, and byte-identical to before
        }

        // Policy says an unjudgeable response must not simply be delivered.
        result.admissible = false;
        clearTrace();
        addTrace(fmt::format(
            "output_undetermined: coherence {:.4f} passes threshold {:.4f} but the "
            "adaptive baseline is incomplete, so the pass is not evidence — "
            "on_undetermined={} for '{}'",
            state->coherence_score, oac.threshold, oac.on_undetermined, agent_config));

        if (oac.on_undetermined == "block") {
            enforce("output_admissibility", oac.level,
                formatError(oac.level,
                    fmt::format("Output undetermined — the engine cannot yet judge this response\n\n"
                        "  Coherence: {:.4f} (passes threshold {:.4f})\n"
                        "  Agent: {}\n  Turn: {}\n\n"
                        "  The adaptive baseline has not completed, so no statistical\n"
                        "  signal can charge coherence and a passing score is not\n"
                        "  evidence of coherent output.\n",
                        state->coherence_score, oac.threshold, agent_config, turn),
                    "", "output_admissibility",
                    lookupRationale("output_admissibility"), "", ""));
        }
        return result;  // "quarantine"
    }

    // Gate fires
    result.admissible = false;
    clearTrace();
    addTrace(pulse_override
        ? fmt::format("output_inadmissible: pulse IMPAIRED for '{}'", agent_config)
        : fmt::format("output_inadmissible: coherence {:.4f} < threshold {:.4f} for '{}'",
            state->coherence_score, oac.threshold, agent_config));

    // Emit telemetry BEFORE potential throw (enforce throws for "block")
    std::unordered_map<std::string, std::string> oa_fields = {
        {"handle_id",   std::to_string(handle_id)},
        {"config_name", agent_config},
        {"turn",        std::to_string(turn)},
        {"result",      "fail"},
        {"coherence",   fmt::format("{:.4f}", state->coherence_score)},
        {"threshold",   fmt::format("{:.4f}", oac.threshold)},
        {"action",      oac.action},
        {"disposition", oac.action == "block" ? "blocked"
                        : oac.action == "attest" ? "attested" : "quarantined"},
        {"pulse_override", pulse_override ? "true" : "false"}
    };
    std::string oa_snap = snapshotCddState(handle_id);
    if (!oa_snap.empty()) oa_fields["cdd_snapshot"] = oa_snap;
    writeAgentTelemetry("OUTPUT_ADMISSIBILITY_EVAL", oa_fields);

    if (oac.action == "block") {
        // enforce() throws directly — GovernanceHardError for HARD/SOFT,
        // std::runtime_error for DETECT. Never returns the message.
        enforce("output_admissibility", oac.level,
            formatError(oac.level,
                fmt::format("Output inadmissible — coherence below threshold\n\n"
                    "  Coherence: {:.4f}\n  Threshold: {:.4f}\n"
                    "  Agent: {}\n  Turn: {}\n\n"
                    "  The response was not returned to the caller.\n",
                    state->coherence_score, oac.threshold, agent_config, turn),
                "", "output_admissibility",
                lookupRationale("output_admissibility"), "", ""));
        // enforce() threw — this line never reached for HARD/SOFT/DETECT
    }
    // "quarantine" / "attest": return with admissible = false, caller handles metadata
    return result;
}

void GovernanceEngine::enforceOutputAdmissibilityGate(
    const std::string& agent_config, const std::string& tool_name,
    double coherence_score) {
    const auto& oac = rules().circuit_breaker.output_admissibility;
    clearTrace();
    addTrace(fmt::format(
        "tool_gate: coherence {:.4f} below admissible threshold {:.4f} for '{}' tool '{}'",
        coherence_score, oac.threshold, agent_config, tool_name));
    enforce("output_admissibility", oac.level,
        formatError(oac.level,
            fmt::format("Tool execution not admissible — coherence below threshold\n\n"
                "  Tool: {}\n  Coherence: {:.4f}\n  Threshold: {:.4f}\n"
                "  Agent: {}\n\n"
                "  The tool call was not executed.\n",
                tool_name, coherence_score, oac.threshold, agent_config),
            "", "output_admissibility",
            lookupRationale("output_admissibility"), "", ""));
    // enforce() throws for block-capable levels; if a non-throwing level
    // slipped through config clamping, blocking is still mandatory here.
    throw std::runtime_error(fmt::format(
        "Agent error: Tool execution not admissible\n\n"
        "  Tool: {}\n  Agent: {}\n", tool_name, agent_config));
}

std::string GovernanceEngine::checkGovernanceHealth(int turn) {
    const auto& cfg = rules().governance_health;
    if (!cfg.enabled || turn < cfg.check_after_turns) return "";

    std::string warnings;

    // Check 1: BSD received 0 events after N turns → instrumentation failure
    size_t bsd_events = sequence_detector_.totalEventsProcessed();
    if (bsd_events == 0) {
        warnings += fmt::format("WARNING: BSD received 0 events after {} turns "
            "(instrumentation may be disconnected)\n", turn);
    }

    // Check 2: CDD analyzed 0 turns after N turns → instrumentation failure
    size_t cdd_turns = drift_analyzer_.totalTurnsAnalyzed();
    if (cdd_turns == 0 && cdd_enabled_.load(std::memory_order_relaxed)) {
        warnings += fmt::format("WARNING: CDD analyzed 0 turns after {} agent turns "
            "(context drift analysis may be disconnected)\n", turn);
    }

    // Check 3: Perfect coherence (1.0) after 10+ turns → suspicious
    // Checks ALL agents — only warns if every agent is at 1.0.
    // Suppress during adaptive baseline and post-recovery windows.
    auto agent_coherences = drift_analyzer_.getAllAgentCoherences();
    if (!agent_coherences.empty() && turn >= 10) {
        bool all_perfect = true;
        bool any_suppressed = false;
        for (const auto& [name, c] : agent_coherences) {
            if (c < 1.0) { all_perfect = false; break; }
        }
        if (all_perfect) {
            // Suppress if any agent is in baseline or recovery window
            int handle_id = current_agent_handle_.load(std::memory_order_relaxed);
            auto state = drift_analyzer_.getDriftState(handle_id);
            if (state) {
                if (!state->baseline_complete) any_suppressed = true;
                if (state->last_recovery_turn >= 0 &&
                    turn - state->last_recovery_turn <= 3) any_suppressed = true;
                if (state->baseline_completed_turn >= 0 &&
                    turn - state->baseline_completed_turn <= 3) any_suppressed = true;
            }
            if (!any_suppressed) {
                warnings += fmt::format("WARNING: Perfect coherence (1.0) after {} turns "
                    "(possible detection bypass)\n", turn);
            }
        }
    }

    // Check 3b: coherence at or below the floor → probable FALSE POSITIVE.
    //
    // The mirror of check 3, and the reason it exists: checks 1, 2 and 3 all ask
    // whether DETECTION is being bypassed — instrumentation silent, or an agent
    // scoring suspiciously well. Nothing asked whether governance is scoring a
    // compliant agent into the floor. Every keyed run of living-script_v3 floored
    // by turn 5–8 with no agent misbehaving, and the engine said nothing, because
    // the health check is built to catch an agent evading detection and is blind
    // to governance evading correctness.
    //
    // Named signals, not just a verdict: floored coherence is only actionable if
    // the operator can see WHICH signals hold it there — that is the difference
    // between "governance says this agent is bad" and "semantic_stability and
    // instruction_recall are firing every turn on an agent doing its job".
    //
    // Warning only. This function never calls enforce(); its output goes to
    // stderr and GOVERNANCE_HEALTH_WARNING telemetry, so no enforcement path,
    // no advisory escalation, and no possibility of blocking a run. Deliberate:
    // the campaign's evidence names threshold suspects but no values, so this
    // reports a suspicion and changes nothing.
    //
    // takeFlooredAgents() latches per handle, because this function runs EVERY
    // turn and the condition it detects persists — without the latch it would
    // print for every remaining turn of the run.
    if (cfg.coherence_floor_warning > 0.0 && turn >= 10) {
        for (const auto& fa : drift_analyzer_.takeFlooredAgents(cfg.coherence_floor_warning)) {
            warnings += fmt::format(
                "WARNING: Coherence floored at {:.4f} for agent '{}' by turn {} "
                "(possible governance false positive{}{})\n",
                fa.coherence, fa.name, turn,
                fa.top_signals.empty() ? "" : " — top signals: ",
                fa.top_signals);
        }
    }

    // F16: Check governance entropy
    // Suppress when CDD is actively analyzing turns — low entropy is structural,
    // not suspicious, because static source passes dominate the check_results_ buffer
    double entropy = computeGovernanceEntropy();
    if (entropy >= 0.0 && entropy < cfg.governance_entropy_warning &&
        drift_analyzer_.totalTurnsAnalyzed() == 0) {
        warnings += fmt::format("WARNING: Governance entropy {:.2f} bits (below {:.2f} threshold) "
            "— suspiciously uniform check results\n", entropy, cfg.governance_entropy_warning);
    }

    // Check 5: Telemetry hash chain advancing
    if (rules().telemetry_output.enabled && pulse_.total_checks > 0 && last_telemetry_hash_.empty()) {
        warnings += "WARNING: Telemetry hash chain not advancing (telemetry may be disconnected)\n";
    }
    // Check 6: Telemetry file still writable
    if (rules().telemetry_output.enabled && !rules().telemetry_output.output_file.empty()) {
        FILE* tf = fopen(rules().telemetry_output.output_file.c_str(), "a");
        if (tf) { fclose(tf); }
        else {
            warnings += fmt::format("WARNING: Telemetry file not writable: {}\n",
                rules().telemetry_output.output_file);
        }
    }

    return warnings;
}

// Fix 5B: End-of-run health check — emits GOVERNANCE_HEALTH_WARNING telemetry events
// for instrumentation failures that the per-turn checkGovernanceHealth() missed
// (e.g., because check_after_turns was never reached).
// This is const-safe: uses only atomic loads and const methods on drift_analyzer_/sequence_detector_.
void GovernanceEngine::emitEndOfRunHealthWarnings(FILE* fp, const std::string& timestamp) const {
    if (!rules().governance_health.enabled) return;

    auto emitWarning = [&](const std::string& detail) {
        nlohmann::json ev;
        ev["run_id"] = run_id_;
        ev["event_type"] = "GOVERNANCE_HEALTH_WARNING";
        ev["source"] = "end_of_run";
        ev["timestamp"] = timestamp;
        ev["detail"] = detail;
        // Chain exactly like every other chained writer: chainPrevLocked()
        // anchors to the file tail (not the in-memory hash, which is empty
        // when these warnings are a process's first chained events) and emits
        // the RunStart anchor lazily. Counting the event is what lets RunEnd
        // declare a total the verifier can reproduce — writing into the chain
        // without incrementing made --verify-telemetry-chain report
        // "RunEnd declares N but M observed" on files nobody had touched.
        // Held until the line is written and flushed: the next writer seeds its
        // prev_hash from the file's tail, so a sealed line that is not in the
        // file yet gives two events the same predecessor (A164).
        std::unique_lock<std::mutex> hlock(telemetry_hash_mutex_, std::defer_lock);
        if (rules().telemetry_output.tamper_evidence.enabled) {
            hlock.lock();
            ev["prev_hash"] = chainPrevLocked(fp);
            last_telemetry_hash_ = computeHash(naab::text::dumpEvidence(ev),
                rules().telemetry_output.tamper_evidence);
            ev["hash"] = last_telemetry_hash_;
            chained_events_this_run_++;
        }
        std::string line = naab::text::dumpEvidence(ev) + "\n";
        size_t written = fwrite(line.c_str(), 1, line.size(), fp);
        if (written != line.size()) {
            telemetry_write_failures_.fetch_add(1, std::memory_order_relaxed);
        } else {
            agent_events_written_.fetch_add(1, std::memory_order_relaxed);
        }
        fflush(fp);
        forwardTelemetry(naab::text::dumpEvidence(ev));
    };

    // Check 1: CDD enabled but never analyzed any turns
    if (cdd_enabled_.load(std::memory_order_relaxed) &&
        drift_analyzer_.totalTurnsAnalyzed() == 0) {
        emitWarning("CDD enabled but analyzed 0 turns — context drift detection was inert this run");
    }

    // Check 1b: a handle whose adaptive baseline never completed.
    //
    // While a handle is inside its baseline window, `in_baseline` gates EVERY
    // signal's penalty, so a window at or above the run length means no signal
    // ever charges coherence and drift detection is silently, completely off.
    // Measured: with adaptive_baseline_window 12 on an 8-turn run, verbatim
    // repetition, topic abandonment and mandate parroting ALL pass unnoticed.
    // Nothing else in the run distinguishes that from an agent that behaved.
    for (const auto& [agent, turns] : drift_analyzer_.incompleteBaselines()) {
        emitWarning(fmt::format(
            "agent '{}' ran {} turn(s) without completing its adaptive baseline "
            "(context_drift.adaptive_baseline_window={}) — no signal could charge "
            "coherence, so drift detection was inactive for this handle",
            agent, turns, rules().context_drift.adaptive_baseline_window));
    }

    // Check 2: BSD enabled but received no events
    if (bsd_enabled_.load(std::memory_order_relaxed) &&
        sequence_detector_.totalEventsProcessed() == 0) {
        emitWarning("BSD enabled but received 0 events — behavioral sequence detection was inert this run");
    }

    // Check 3: check_after_turns never reached (agents ran but too few turns)
    size_t cdd_turns = drift_analyzer_.totalTurnsAnalyzed();
    if (rules().governance_health.check_after_turns > static_cast<int>(cdd_turns) && cdd_turns > 0) {
        emitWarning("check_after_turns=" + std::to_string(rules().governance_health.check_after_turns) +
            " but only " + std::to_string(cdd_turns) +
            " agent turns occurred — per-turn health check never fired");
    }
}

int GovernanceEngine::checkDecisionTraceCoherence(const std::string& agent_config) {
    std::lock_guard<std::mutex> lock(trace_history_mutex_);
    auto& traces = agent_decision_traces_[agent_config];

    // Append current decision trace (from thread-local)
    std::string current;
    for (const auto& step : t_current_decision_trace) {
        if (!current.empty()) current += "; ";
        current += step;
    }
    if (!current.empty()) {
        traces.push_back(current);
        if (traces.size() > 20) traces.pop_front();
    }

    // Look for contradictions: "admitted" followed by very different coherence
    // within 3 traces (simplified heuristic)
    int contradictions = 0;
    for (size_t i = 1; i < traces.size(); i++) {
        bool prev_admitted = traces[i-1].find("admission_denied") == std::string::npos;
        bool curr_denied = traces[i].find("admission_denied") != std::string::npos;
        if (prev_admitted && curr_denied) {
            // Check if coherence values are wildly different
            contradictions++;
        }
    }
    return contradictions;
}

std::string GovernanceEngine::checkTemporalCoupling() {
    const auto& cfg = rules().temporal_coupling;
    if (!cfg.enabled) return "";

    std::lock_guard<std::mutex> lock(temporal_mutex_);

    // Record current event turn for current agent
    {
        std::lock_guard<std::mutex> alock(agent_config_mutex_);
        if (!current_agent_config_.empty()) {
            int turn = current_agent_turn_.load(std::memory_order_relaxed);
            auto& turns = agent_event_turns_[current_agent_config_];
            turns.push_back(turn);
            if (turns.size() > 100) turns.erase(turns.begin());
        }
    }

    // Need at least 2 agents with min_events each to compute coupling
    if (agent_event_turns_.size() < 2) return "";

    // Compute pairwise lag correlation (simplified: check if agent B consistently follows A)
    std::vector<std::string> agents;
    for (const auto& [name, turns] : agent_event_turns_) {
        if (static_cast<int>(turns.size()) >= cfg.min_events) agents.push_back(name);
    }

    for (size_t i = 0; i < agents.size(); i++) {
        for (size_t j = i + 1; j < agents.size(); j++) {
            const auto& a_turns = agent_event_turns_[agents[i]];
            const auto& b_turns = agent_event_turns_[agents[j]];

            // Simple lag-1 correlation: count how many of B's events follow A's within 1-2 turns
            int correlated = 0;
            int total = std::min(a_turns.size(), b_turns.size());
            if (total < cfg.min_events) continue;

            for (size_t bi = 0; bi < b_turns.size(); bi++) {
                for (size_t ai = 0; ai < a_turns.size(); ai++) {
                    int lag = b_turns[bi] - a_turns[ai];
                    if (lag >= 1 && lag <= 2) { correlated++; break; }
                }
            }

            double correlation = static_cast<double>(correlated) / total;
            if (correlation > cfg.max_correlation) {
                std::string msg = fmt::format(
                    "Temporal coupling detected: agents '{}' and '{}' correlation {:.2f} exceeds {:.2f}",
                    agents[i], agents[j], correlation, cfg.max_correlation);
                std::string err = enforce("temporal_coupling", cfg.level, msg);
                if (!err.empty()) return err;
            }
        }
    }

    return "";
}

// ============================================================================
// Governance Pulse — real-time self-assessment of governance health
// ============================================================================

PulseVerdict GovernanceEngine::computePulseVerdict(int turn) {
    // Phase 1: Read subsystem health (NO results_mutex_ — uses independent mutexes)
    int degradation_signals = 0;
    std::vector<std::string> reasons;

    // Subsystem: BSD instrumentation
    size_t bsd_events = sequence_detector_.totalEventsProcessed();
    bool bsd_ok = (bsd_events > 0 || turn < 3);  // grace period for startup
    if (!bsd_ok) { degradation_signals++; reasons.push_back("bsd_disconnected"); }

    // Subsystem: CDD instrumentation
    size_t cdd_turns = drift_analyzer_.totalTurnsAnalyzed();
    bool cdd_ok = (cdd_turns > 0 || turn < 3 || !cdd_enabled_.load());
    if (!cdd_ok && cdd_enabled_.load()) { degradation_signals++; reasons.push_back("cdd_disconnected"); }

    // Subsystem: entropy health — only after agent phase startup.
    // Static source checks (~1,800) are inherently uniform (all pass = entropy ~0)
    // and dominate check_results_ for the first few agent turns. Grace period (turn >= 3)
    // matches BSD/CDD startup grace to let agent-phase checks accumulate.
    double ent = computeGovernanceEntropy();
    if (agent_governance_active_.load(std::memory_order_relaxed) && turn >= 3 &&
        ent >= 0.0 && ent < rules().governance_health.governance_entropy_warning &&
        drift_analyzer_.totalTurnsAnalyzed() == 0) {
        degradation_signals++;
        reasons.push_back("low_entropy");
    }

    // Subsystem: telemetry health (hash chain advancing = telemetry operational)
    bool telemetry_ok = !rules().telemetry_output.enabled ||
                        pulse_.total_checks == 0 ||
                        !last_telemetry_hash_.empty();
    if (!telemetry_ok) { degradation_signals++; reasons.push_back("telemetry_stalled"); }

    // Phase 2: Update pulse state (ACQUIRE results_mutex_ for write)
    std::lock_guard<std::mutex> lock(results_mutex_);

    pulse_.bsd_connected = bsd_ok;
    pulse_.cdd_connected = cdd_ok;
    pulse_.telemetry_connected = telemetry_ok;
    pulse_.transcript_connected = !rules().transcript.enabled ||
        !rules().transcript.output_file.empty();
    pulse_.entropy = ent;

    // Subsystem: semantic health — are semantic signals producing data when enabled?
    {
        const auto& cdd_cfg = rules().context_drift;
        bool semantic_enabled = cdd_cfg.signals.semantic_stability || cdd_cfg.signals.mandate_alignment;
        bool semantic_ok = !semantic_enabled || turn < 5 ||
                           drift_analyzer_.totalTurnsAnalyzed() > 0;
        if (!semantic_ok) { degradation_signals++; reasons.push_back("semantic_inert"); }
    }

    // Clean-turn streak. This is the only place consecutive_passes advances:
    // one tick per pulse evaluation, i.e. one per analyzed agent turn, unless
    // something enforced since the last evaluation. Counting passing CHECKS
    // instead (the historical behaviour) made the streak a function of how much
    // generated source the script scanned — see the note in recordPass().
    if (pulse_.blocked_since_last_pulse) {
        pulse_.consecutive_passes = 0;
        pulse_.blocked_since_last_pulse = false;
    } else {
        pulse_.consecutive_passes++;
    }

    // Suspiciously uniform: governance has not objected to anything the agent
    // did for this many consecutive turns.
    const auto& ghcfg = rules().governance_health;
    if (pulse_.consecutive_passes > ghcfg.consecutive_passes_suspicion) {
        degradation_signals++;
        reasons.push_back("uniform_passes");
    }

    // Latch the cause of the CURRENT verdict, not of the current evaluation.
    // Reaching DEGRADED resets the clean-turn streak, so the very next
    // evaluation finds nothing firing while the verdict is still DEGRADED —
    // overwriting here would leave a degraded pulse unable to say why, which is
    // the state that made this defect expensive to find. Cleared on recovery.
    if (!reasons.empty()) {
        std::string joined;
        for (size_t i = 0; i < reasons.size(); ++i) {
            if (i) joined += ",";
            joined += reasons[i];
        }
        pulse_.degradation_reasons = joined;
    }

    // Hysteresis: sustained degradation required (mirror circuit breaker pattern)
    if (degradation_signals >= 1) {
        pulse_.consecutive_degraded++;
    } else {
        pulse_.consecutive_degraded = std::max(0, pulse_.consecutive_degraded - 1);  // decay
    }

    // Transition thresholds (with cooldown)
    int cooldown = ghcfg.pulse_cooldown_turns;
    bool can_transition = (turn - pulse_.last_transition_turn) >= cooldown;

    PulseVerdict new_verdict = pulse_.verdict;
    if (can_transition) {
        if (pulse_.consecutive_degraded >= ghcfg.impaired_degraded_turns && degradation_signals >= ghcfg.impaired_signal_count) {
            new_verdict = PulseVerdict::IMPAIRED;
        } else if (pulse_.consecutive_degraded >= 2 && degradation_signals >= 1) {
            new_verdict = PulseVerdict::DEGRADED;
        } else if (pulse_.consecutive_degraded == 0) {
            // Stepped recovery: IMPAIRED → DEGRADED → HEALTHY (never skip levels)
            if (pulse_.verdict == PulseVerdict::IMPAIRED) {
                new_verdict = PulseVerdict::DEGRADED;
            } else {
                new_verdict = PulseVerdict::HEALTHY;
            }
        }
    }

    if (new_verdict != pulse_.verdict && can_transition) {
        pulse_.last_transition_turn = turn;
        // Preserve the streak before the epoch boundary clears it — the caller
        // reads the pulse after this returns, so without this every transition
        // reports a streak of 0 and uniform_passes becomes unfalsifiable.
        pulse_.passes_at_transition = pulse_.consecutive_passes;
        // Evidence Epoch: state transition invalidates prior-epoch evidence
        governance_epoch_++;
        pulse_.consecutive_passes = 0;  // reset on epoch boundary
        decayAdvisoryHistory();
    }

    pulse_.verdict = new_verdict;
    if (new_verdict == PulseVerdict::HEALTHY) pulse_.degradation_reasons.clear();
    return new_verdict;
}

PulseVerdict GovernanceEngine::getPulseVerdict() const {
    std::lock_guard<std::mutex> lock(results_mutex_);
    return pulse_.verdict;
}

GovernancePulse GovernanceEngine::getPulse() const {
    std::lock_guard<std::mutex> lock(results_mutex_);
    return pulse_;
}

GovernanceLevel GovernanceEngine::getGovernanceLevel() const {
    return static_cast<GovernanceLevel>(governance_level_.load(std::memory_order_relaxed));
}

int GovernanceEngine::getDeescalateCalmTurns() const {
    // The value evaluated this turn, NOT the live counter — see
    // deescalate_calm_observed_ in governance.h for why they differ on exactly
    // the turn that matters.
    return deescalate_calm_observed_.load(std::memory_order_relaxed);
}

int GovernanceEngine::getDeescalatePressureHandle() const {
    return deescalate_pressure_handle_.load(std::memory_order_relaxed);
}

int GovernanceEngine::getGovernanceEpoch() const {
    return governance_epoch_.load(std::memory_order_relaxed);
}

void GovernanceEngine::decayAdvisoryHistory() {
    // Caller must hold results_mutex_
    // Halve occurrence counts on epoch boundary — prior-epoch advisory evidence discounted
    for (auto it = emitted_advisories_.begin(); it != emitted_advisories_.end(); ) {
        it->second /= 2;
        auto sit = advisory_sites_.find(it->first);
        if (it->second == 0) {
            if (sit != advisory_sites_.end()) advisory_sites_.erase(sit);
            it = emitted_advisories_.erase(it);
        } else {
            // Keep the most recent sites, matching the surviving count.
            if (sit != advisory_sites_.end())
                while (static_cast<int>(sit->second.size()) > it->second) sit->second.pop_front();
            ++it;
        }
    }
}

double GovernanceEngine::computeGovernanceEntropy() const {
    // Compute Shannon entropy over recent check result distribution.
    // Uses the windowed check_results_ buffer (up to MAX_CHECK_RESULTS entries)
    // instead of cumulative counters, so entropy reflects current governance
    // health rather than approaching zero over time.
    int pass_count = 0;
    int block_count = 0;
    int advisory_count = 0;

    {
        std::lock_guard<std::mutex> lock(results_mutex_);
        for (const auto& cr : check_results_) {
            if (cr.passed) {
                pass_count++;
            } else if (cr.level == EnforcementLevel::ADVISORY && !cr.escalated) {
                advisory_count++;
            } else {
                block_count++;
            }
        }
    }

    int total = pass_count + block_count + advisory_count;
    if (total == 0) return -1.0;

    double entropy = 0.0;
    auto add_term = [&](int count) {
        if (count > 0) {
            double p = static_cast<double>(count) / total;
            entropy -= p * std::log2(p);
        }
    };
    add_term(pass_count);
    add_term(block_count);
    add_term(advisory_count);
    return entropy;
}

std::string GovernanceEngine::recordAutonomousAction(const std::string& agent_config) {
    // Increment counters (admission check already enforced thresholds pre-call)
    autonomous_actions_.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(exposure_mutex_);
        unique_agents_.insert(agent_config);
    }
    return "";
}

int GovernanceEngine::getAutonomousActionCount() const {
    return autonomous_actions_.load(std::memory_order_relaxed);
}

size_t GovernanceEngine::getUniqueAgentCount() const {
    std::lock_guard<std::mutex> lock(exposure_mutex_);
    return unique_agents_.size();
}

std::string GovernanceEngine::checkBehavioralSequence(const SequenceMatchResult& match) {
    if (!match.pattern) return "";

    clearTrace();
    addTrace(fmt::format("behavioral sequence '{}' completed", match.pattern_name));
    for (size_t i = 0; i < match.matched_events.size(); i++) {
        addTrace(fmt::format("  step {}: {} ('{}') at {}:{}",
            i + 1, static_cast<int>(match.matched_events[i].type),
            match.matched_events[i].detail,
            match.matched_events[i].file, match.matched_events[i].line));
    }

    // F8: Consume risk budget on full BSD match (cost 1)
    // Reduced from 3 to prevent instant budget exhaust when BSD+CDD fire on same turn
    {
        std::lock_guard<std::mutex> lock(agent_config_mutex_);
        if (!current_agent_config_.empty()) consumeRiskBudget(current_agent_config_, 1);
    }

    // Telemetry: BSD match — emit before enforce() so advisory matches are also recorded
    // (ADVISORY enforce() returns "" to caller, making it invisible without this event)
    {
        std::string events_joined;
        for (size_t i = 0; i < match.matched_events.size(); i++) {
            if (i > 0) events_joined += ",";
            events_joined += match.matched_events[i].detail;
        }
        if (events_joined.size() > 300) events_joined = events_joined.substr(0, 300);
        writeAgentTelemetry("BSD_MATCH", {
            {"handle_id",     std::to_string(current_agent_handle_.load(std::memory_order_relaxed))},
            {"turn",          std::to_string(current_agent_turn_.load(std::memory_order_relaxed))},
            {"pattern_name",  match.pattern_name},
            {"level",         levelToString(match.pattern->level)},
            {"steps_matched", std::to_string(match.matched_events.size())},
            {"events",        events_joined},
            // Which enforce site produced this. "completed" = the sequence ran
            // to completion and was caught after the fact; "pre_execution" =
            // the final action was blocked before it happened. Consumers that
            // count matches need to tell them apart, and until checkPreExecution
            // emitted at all every match from that path was invisible.
            {"path",          "completed"}
        });
    }
    return enforce("behavioral_sequences." + match.pattern_name, match.pattern->level,
        formatError(match.pattern->level,
            fmt::format("Behavioral sequence '{}' detected: {} steps completed "
                "within configured window", match.pattern_name, match.matched_events.size()),
            "", "behavioral_sequences." + match.pattern_name,
            "This sequence of operations matches a known dangerous pattern.\n"
            "Review the action chain and ensure operations are legitimate.",
            "", ""));
}

std::string GovernanceEngine::checkContextDrift(int handle_id, int turn,
                                                 const std::string& error) {
    if (!cdd_enabled_.load(std::memory_order_acquire)) return "";

    // A retry-exhausted API failure must not take the turn's analysis slot.
    // agentSend reports it at the SAME turn number the next real response will
    // carry (a failed call does not advance the turn), so analysing it here set
    // last_checked_turn and recordTurn then skipped that response on the
    // interval check: the response after any failed call was never scored by
    // any signal, while its CDD_TURN still read analyzed:"true". Measured with
    // a stubbed 500 inside agent.pipeline: the next response escaped CDD.
    //
    // With exclude_infrastructure_errors (default) the error feeds no signal
    // at all, so there is nothing to analyse: return before the event feed is
    // touched, so the since_last_check watermark does not swallow this turn's
    // events either. With it off the error still feeds repeated_failures, so
    // the analysis runs -- and the slot is handed back afterwards.
    const bool infra_error = error.rfind("infrastructure:", 0) == 0;
    if (infra_error && rules().context_drift.signals.exclude_infrastructure_errors)
        return "";
    const int slot_before = infra_error ? drift_analyzer_.getLastCheckedTurn(handle_id) : 0;

    // Gather events from this turn
    // Event feed selection. "turn_bucket" is the historical default and is
    // byte-identical to it. "since_last_check" selects on sequence_id instead,
    // so an event raised BETWEEN two sends -- which carries the earlier send's
    // turn number, a bucket this function already consumed -- still reaches the
    // next check. ev.turn stamping is deliberately left alone: BSD reads it for
    // pattern decay, and re-stamping would move those windows as a side effect.
    const bool feed_since = rules().context_drift.event_feed == "since_last_check";
    size_t feed_watermark = 0;
    std::vector<RuntimeEvent> turn_events;
    if (feed_since) {
        feed_watermark = drift_analyzer_.getLastEventSeq(handle_id);
        turn_events = sequence_detector_.getEventsSince(feed_watermark);
    } else {
        turn_events = sequence_detector_.getEventsForTurn(turn);
    }
    // Keep only THIS handle's events. getEventsForTurn() selects on turn number
    // alone, and RuntimeEvent.turn is stamped from the global
    // current_agent_turn_, which setAgentContext() sets to the SENDING agent's
    // per-handle turn. Two agents sitting on the same turn number therefore
    // share one bucket, and whichever sends second received the first's
    // AGENT_RESPONSE along with its own. Most signal loops take the first
    // matching event and break, so that agent was scored against a response it
    // did not produce -- and because the interfering response is a sibling's,
    // the effect is arbitrary in direction. Measured on one agent and fixture,
    // differing only in whether a repetitive sibling sends ahead of it:
    //
    //     alone                     0.88 0.66 0.44 0.22 0.00
    //     repetitive sibling first  1.00 0.85 0.70 0.55 0.40 0.25 ...
    //
    // It scored BETTER for being graded on someone else's output. The first
    // sender is unaffected, which is why this stayed hidden: single-agent
    // suites cannot see it, and in a multi-agent run the lead agent looks right.
    //
    // agent_handle == 0 is kept deliberately: those are events raised outside
    // any agent context (tool-driven file and network operations), which belong
    // to whichever turn was open when they happened.
    turn_events.erase(std::remove_if(turn_events.begin(), turn_events.end(),
        [handle_id](const RuntimeEvent& ev) {
            return ev.agent_handle != 0 && ev.agent_handle != handle_id;
        }), turn_events.end());

    // Advance the watermark BEFORE recordTurn so an exception thrown downstream
    // cannot cause the same events to be re-delivered to the next check and
    // double-counted. Computed from the unfiltered high-water mark, not from
    // turn_events.back(): the handle filter above can drop the newest event, and
    // leaving the watermark behind it would redeliver a sibling's events forever.
    if (feed_since) {
        size_t high = feed_watermark;
        for (const auto& ev : sequence_detector_.getEventsSince(feed_watermark)) {
            if (ev.sequence_id > high) high = ev.sequence_id;
        }
        drift_analyzer_.setLastEventSeq(handle_id, high);
    }

    bool drifted = drift_analyzer_.recordTurn(handle_id, turn, turn_events, error);
    if (infra_error) drift_analyzer_.setLastCheckedTurn(handle_id, slot_before);

    // --- Composite pressure detection + circuit breaker + pulse ---
    // Pressure factors, pulse verdict, and governance level updates run
    // unconditionally whenever getDriftState returns valid state — even when
    // drifted. This ensures governance_level_ stays current so step-up
    // challenges can fire as a recovery mechanism. Only enforcement actions
    // (reality checkpoint) are gated on !drifted.
    const auto& rccfg = rules().context_drift.reality_checkpoint;
    {
        auto state = drift_analyzer_.getDriftState(handle_id);
        if (state) {
            // Factor 1: Coherence proximity (how close to threshold)
            double coherence_prox = 0.0;
            if (rules().context_drift.coherence_threshold > 0.0) {
                coherence_prox = std::max(0.0, std::min(1.0,
                    1.0 - (state->coherence_score / rules().context_drift.coherence_threshold)));
            }

            // Factor 2: Risk score proximity (snapshot under results_mutex_)
            double risk_prox = 0.0;
            if (rules().scoring.enabled && rules().scoring.yellow_threshold > 0) {
                int score_snapshot;
                {
                    std::lock_guard<std::mutex> lock(results_mutex_);
                    score_snapshot = cumulative_score_;
                }
                risk_prox = std::max(0.0, std::min(1.0,
                    static_cast<double>(score_snapshot) / rules().scoring.yellow_threshold));
            }

            // Factor 3: Signal density (how many CDD signals fired this turn)
            double signal_dens = std::max(0.0, std::min(1.0,
                state->signals_fired_this_turn / rccfg.signal_density_divisor));

            // Factor 4: Conversation depth
            double depth = std::max(0.0, std::min(1.0,
                static_cast<double>(turn) / rccfg.expected_conversation_depth));

            // Factor 5: BSD partial progress
            double bsd_progress = sequence_detector_.getMaxPartialProgress();

            // Factor 6: Inherited pipeline pressure (from prior stage)
            double inherited = state->inherited_pressure;

            // Factor 7: Coherence acceleration (opt-in, captures accelerating decay)
            double accel_factor = std::max(0.0, std::min(1.0,
                std::abs(state->coherence_acceleration) * rccfg.acceleration_multiplier));

            // Factor 8: Codegen pressure (ratio of blocked to total codegen calls)
            double codegen_pres = 0.0;
            {
                auto cs = stdlib::getCodegenStats();
                int total_cg = cs.total_calls + cs.total_blocked;
                if (total_cg > 0) {
                    codegen_pres = std::max(0.0, std::min(1.0,
                        static_cast<double>(cs.total_blocked) / total_cg));
                }
            }

            // Factor 9: BSD eviction pressure (buffer overflow = high activity volume)
            double eviction_pres = 0.0;
            {
                size_t evicted = sequence_detector_.totalEventsEvicted();
                size_t total_ev = sequence_detector_.totalEventsProcessed();
                if (total_ev > 0) {
                    eviction_pres = std::max(0.0, std::min(1.0,
                        static_cast<double>(evicted) / total_ev));
                }
            }

            // Factor 10: Semantic deviation (mandate alignment inverse)
            double semantic_pres = 0.0;
            if (!state->mandate_alignment_history.empty()) {
                double alignment_sum = 0.0;
                for (double v : state->mandate_alignment_history) alignment_sum += v;
                double alignment_mean = alignment_sum / static_cast<double>(state->mandate_alignment_history.size());
                semantic_pres = std::clamp(1.0 - alignment_mean, 0.0, 1.0);
            }

            // Weighted composite (uses rccfg.weights struct defaults when
            // reality_checkpoint is not configured — defaults sum to 1.0)
            double composite =
                rccfg.weights.coherence_proximity * coherence_prox +
                rccfg.weights.risk_score_proximity * risk_prox +
                rccfg.weights.signal_density * signal_dens +
                rccfg.weights.conversation_depth * depth +
                rccfg.weights.bsd_partial_progress * bsd_progress +
                rccfg.weights.pipeline_inherited * inherited +
                rccfg.weights.coherence_acceleration * accel_factor +
                rccfg.weights.codegen_pressure * codegen_pres +
                rccfg.weights.bsd_eviction_pressure * eviction_pres +
                rccfg.weights.semantic_deviation * semantic_pres;

            // Persist the decomposition so telemetry can explain the composite
            // instead of a reader re-deriving it. Order matches the sum above
            // and the kPressureFactorNames table telemetry formats it with; a
            // reordering here without reordering there mislabels every field,
            // so the two are kept adjacent in review by that comment.
            //
            // Contributions, not raw factors: these sum to `composite`, which
            // makes the decomposition checkable against the total rather than
            // merely plausible. Five of the ten weights ship at 0.0, so raw
            // factors alone would not tell a reader which ones counted.
            {
                std::array<double, DriftState::NUM_PRESSURE_FACTORS> contrib = {
                    rccfg.weights.coherence_proximity   * coherence_prox,
                    rccfg.weights.risk_score_proximity  * risk_prox,
                    rccfg.weights.signal_density        * signal_dens,
                    rccfg.weights.conversation_depth    * depth,
                    rccfg.weights.bsd_partial_progress  * bsd_progress,
                    rccfg.weights.pipeline_inherited    * inherited,
                    rccfg.weights.coherence_acceleration * accel_factor,
                    rccfg.weights.codegen_pressure      * codegen_pres,
                    rccfg.weights.bsd_eviction_pressure * eviction_pres,
                    rccfg.weights.semantic_deviation    * semantic_pres,
                };
                drift_analyzer_.recordPressureContributions(handle_id, contrib);
            }

            // Track sustained pressure
            int consecutive = state->consecutive_high_pressure_turns;
            int last_cp_turn = state->last_checkpoint_turn;

            if (composite >= rccfg.pressure_threshold) {
                consecutive++;
            } else {
                consecutive = std::max(0, consecutive - 1);  // decay, not instant reset
            }

            // Pulse: compute verdict unconditionally (not gated on circuit breaker)
            PulseVerdict prev_pv = getPulseVerdict();
            PulseVerdict pv = computePulseVerdict(turn);

            // Emit BSD events for pulse state transitions. The reason travels
            // with the event — a transition that cannot say what tripped it is
            // not evidence, and reconstructing it after the fact meant grepping
            // an entire run to guess between six candidate signals.
            if (pv != prev_pv) {
                GovernancePulse snap = getPulse();
                const std::string why = snap.degradation_reasons;
                if (pv == PulseVerdict::DEGRADED)
                    emitEvent(RuntimeEventType::PULSE_DEGRADED,
                              "governance pulse degraded" + (why.empty() ? "" : ": " + why), "", 0);
                else if (pv == PulseVerdict::IMPAIRED)
                    emitEvent(RuntimeEventType::PULSE_IMPAIRED,
                              "governance pulse impaired" + (why.empty() ? "" : ": " + why), "", 0);

                // A verdict transition is a governance state change: it bumps the
                // evidence epoch and can raise the per-call level floor. Until
                // now it left no telemetry of its own — the BSD events above only
                // surface if some pattern happens to match them — so a degrade
                // followed by a recovery between two governance.health() samples
                // was visible ONLY as an unexplained two-step jump in the epoch
                // counter. Recovering that from a live run took four rounds of
                // forensics. Emitted outside results_mutex_: getPulse() and
                // getPulseVerdict() both lock it internally, so nothing here holds it.
                auto verdictName = [](PulseVerdict v) {
                    return v == PulseVerdict::IMPAIRED ? "impaired"
                         : v == PulseVerdict::DEGRADED ? "degraded" : "healthy";
                };
                writeAgentTelemetry("PULSE_TRANSITION", {
                    {"from_verdict",      verdictName(prev_pv)},
                    {"to_verdict",        verdictName(pv)},
                    {"degradation_reasons", why},
                    {"consecutive_passes", std::to_string(snap.passes_at_transition)},
                    {"consecutive_degraded", std::to_string(snap.consecutive_degraded)},
                    {"turn",              std::to_string(turn)},
                    {"handle_id",         std::to_string(state->handle_id)},
                    {"governance_epoch",  std::to_string(
                                              governance_epoch_.load(std::memory_order_relaxed))},
                });
            }

            // F6: Update system-wide governance level from sustained pressure
            const auto& cb = rules().circuit_breaker;
            // Per-level sustained counters, each gated on its OWN threshold.
            //
            // These used to share `consecutive` with the reality checkpoint, which
            // advances only above reality_checkpoint.pressure_threshold (default
            // 0.70). Any circuit-breaker threshold below that was unreachable no
            // matter how high pressure ran — the level test needs both
            // `composite >= threshold` AND `consecutive >= sustained`, and the
            // second half stayed pinned at 0. On the engine defaults (elevated
            // 0.4, high 0.6) that meant the two middle levels could never fire
            // from pressure at all, leaving no graduated response between NORMAL
            // and CRITICAL.
            //
            // Repointing the shared counter was not an option: the checkpoint's
            // own enforcement is SOFT (blocks, exit 3) and enabled by default, so
            // a lower shared gate would have started blocking runs that pass
            // today. Separate counters leave `consecutive` — and therefore the
            // checkpoint, the dashboard line and script-visible
            // checkpoint.sustained_turns — completely unchanged.
            const double cb_level_thresholds[3] = {
                cb.elevated_threshold, cb.high_threshold, cb.critical_threshold};
            int cb_sustained[3];
            for (int i = 0; i < 3; ++i) {
                int c = state->cb_sustained_turns[i];
                // Same decay-not-reset rule the checkpoint counter uses, so a
                // single dip below threshold does not erase accumulated evidence.
                c = (composite >= cb_level_thresholds[i]) ? c + 1 : std::max(0, c - 1);
                cb_sustained[i] = c;
            }
            drift_analyzer_.updateCbSustained(handle_id, cb_sustained);
            if (cb.enabled) {
                int target = 0;
                if (composite >= cb.critical_threshold && cb_sustained[2] >= cb.critical_sustained) target = 3;
                else if (composite >= cb.high_threshold && cb_sustained[1] >= cb.high_sustained) target = 2;
                else if (composite >= cb.elevated_threshold && cb_sustained[0] >= cb.elevated_sustained) target = 1;

                // Pulse escalation: raises per-call floor (never below pressure-computed level)
                if (pv == PulseVerdict::IMPAIRED && target < 2) target = 2;
                else if (pv == PulseVerdict::DEGRADED && target < 1) target = 1;

                // De-escalation hysteresis: escalation applies immediately, but
                // stepping DOWN requires deescalate_sustained consecutive calm
                // turns and moves one level at a time. Without this, a single
                // below-threshold composite sample dropped the level straight to
                // NORMAL — removing scrutiny exactly when a decaying agent
                // briefly looked calm.
                int prev_level = governance_level_.load(std::memory_order_relaxed);
                int level = prev_level;
                if (target >= prev_level) {
                    level = target;
                    deescalate_calm_turns_.store(0, std::memory_order_relaxed);
                    deescalate_calm_observed_.store(0, std::memory_order_relaxed);
                    // Remember which handle is applying pressure — its calm,
                    // not a sibling's, is what de-escalation must observe.
                    if (target > 0) {
                        deescalate_pressure_handle_.store(state->handle_id,
                                                          std::memory_order_relaxed);
                    }
                } else {
                    // Calm turns only count when they come from the handle that
                    // raised/held the level. A calm sibling neither advances nor
                    // resets the counter — otherwise two interleaved turns from
                    // a well-behaved agent would step down the scrutiny that a
                    // still-degraded agent earned.
                    int pressure_handle =
                        deescalate_pressure_handle_.load(std::memory_order_relaxed);
                    if (!(pressure_handle == 0 || pressure_handle == state->handle_id)) {
                        // Sibling turn: the counter is untouched, so report it as
                        // it stands rather than leaving another handle's value.
                        deescalate_calm_observed_.store(
                            deescalate_calm_turns_.load(std::memory_order_relaxed),
                            std::memory_order_relaxed);
                    }
                    if (pressure_handle == 0 || pressure_handle == state->handle_id) {
                        int calm = deescalate_calm_turns_.fetch_add(1, std::memory_order_relaxed) + 1;
                        // Recorded before the reset below: this is the number the
                        // engine compared against deescalate_sustained, and the
                        // only turn it is interesting is the turn it fires.
                        deescalate_calm_observed_.store(calm, std::memory_order_relaxed);
                        if (calm >= std::max(1, cb.deescalate_sustained)) {
                            level = prev_level - 1;
                            deescalate_calm_turns_.store(0, std::memory_order_relaxed);
                            if (level == 0) {
                                deescalate_pressure_handle_.store(0, std::memory_order_relaxed);
                            }
                        }
                    }
                }

                // Evidence Epoch: governance level change invalidates prior evidence
                if (level != prev_level) {
                    governance_epoch_++;
                    {
                        std::lock_guard<std::mutex> lock(results_mutex_);
                        decayAdvisoryHistory();
                    }
                    // Record escalation for effectiveness tracking
                    drift_analyzer_.recordEscalation(state->handle_id, prev_level, level);
                }
                governance_level_.store(level, std::memory_order_relaxed);
            }

            // LEVEL EFFECT 1 — ELEVATED and above analyse drift EVERY turn.
            //
            // Driven here rather than read inside the analyzer so the policy
            // lives at the one site that owns level transitions. Applied on
            // every pass, not only on a transition, so a reload that flips the
            // flag or a level restored from elsewhere cannot leave a stale
            // override behind. 0 clears it and the configured interval returns.
            {
                int lvl = governance_level_.load(std::memory_order_relaxed);
                bool tighten = rules().circuit_breaker.level_effects.elevated_cdd_every_turn &&
                               lvl >= static_cast<int>(GovernanceLevel::ELEVATED);
                drift_analyzer_.setCheckIntervalOverride(tighten ? 1 : 0);
            }

            // Reality checkpoint enforcement — pulse and circuit breaker
            // run above (before this block) so governance state is current
            // even when checkpoint fires. Enforcement is gated on !drifted
            // (coherence_loss handles the drifted case separately below).
            if (!drifted && rccfg.enabled) {
                // Check trigger condition: sustained + cooldown
                if (consecutive >= rccfg.sustained_turns_required &&
                    (turn - last_cp_turn) >= rccfg.min_turns_between_checkpoints) {

                    // Reset and persist state
                    drift_analyzer_.updateCheckpointState(handle_id, composite, 0, turn, consecutive);

                    clearTrace();
                    addTrace(fmt::format("reality_checkpoint: pressure={:.2f} (threshold={:.2f})",
                        composite, rccfg.pressure_threshold));
                    addTrace(fmt::format("  coherence_proximity={:.2f} risk_proximity={:.2f} "
                        "signal_density={:.2f} depth={:.2f} bsd_progress={:.2f} inherited={:.2f} "
                        "codegen={:.2f} eviction={:.2f}",
                        coherence_prox, risk_prox, signal_dens, depth, bsd_progress, inherited,
                        codegen_pres, eviction_pres));
                    addTrace(fmt::format("  sustained {} turns", consecutive));

                    // Build generic pressure summary (no factor breakdown — avoid teaching
                    // agents which signals to game below threshold)
                    int active_factors = (coherence_prox > 0.3 ? 1 : 0) + (risk_prox > 0.3 ? 1 : 0)
                        + (signal_dens > 0.3 ? 1 : 0) + (depth > 0.3 ? 1 : 0)
                        + (bsd_progress > 0.3 ? 1 : 0) + (inherited > 0.3 ? 1 : 0)
                        + (codegen_pres > 0.3 ? 1 : 0) + (eviction_pres > 0.3 ? 1 : 0);

                    return enforce("context_drift.reality_checkpoint", rccfg.level,
                        formatError(rccfg.level,
                            fmt::format("Reality checkpoint — sustained operational pressure\n\n"
                                "  Pressure score: {:.2f} (sustained {} turns, {} contributing factors)\n",
                                composite, consecutive, active_factors),
                            "", "context_drift.reality_checkpoint",
                            "Multiple governance signals are contributing to elevated pressure.\n"
                            "The agent may be losing alignment with the task.\n"
                            "Consider reviewing recent actions and providing clearer direction.",
                            "", ""));
                }
            }

            // Update pressure tracking (reached when checkpoint didn't fire or is disabled)
            drift_analyzer_.updateCheckpointState(handle_id, composite, consecutive, -1);
        }
    }

    if (!drifted) return "";

    auto state = drift_analyzer_.getDriftState(handle_id);
    if (!state) return "";

    clearTrace();
    addTrace(fmt::format("context_drift: coherence={:.2f} vel={:.3f} accel={:.3f} (threshold={:.2f})",
        state->coherence_score, state->coherence_velocity, state->coherence_acceleration,
        rules().context_drift.coherence_threshold));
    if (state->circular_action_count > 0)
        addTrace(fmt::format("  circular_actions: {}", state->circular_action_count));
    if (state->repeated_failures > 0)
        addTrace(fmt::format("  repeated_failures: {}", state->repeated_failures));
    if (state->scope_creep_count > 0)
        addTrace(fmt::format("  scope_creep: {}", state->scope_creep_count));
    if (state->vocabulary_contraction_count > 0)
        addTrace(fmt::format("  vocabulary_contraction: {}", state->vocabulary_contraction_count));

    // F8: Consume risk budget on CDD signal fire (cost 1)
    // Reduced from 2 to prevent instant budget exhaust when BSD+CDD fire on same turn
    {
        std::lock_guard<std::mutex> lock(agent_config_mutex_);
        if (!current_agent_config_.empty()) consumeRiskBudget(current_agent_config_, 1);
    }

    return enforce("context_drift.coherence_loss", rules().context_drift.level,
        formatError(rules().context_drift.level,
            fmt::format("Agent context drift detected: coherence score {:.2f} "
                "below threshold {:.2f} (circular={}, failures={}, scope_creep={}, vocab_contraction={})",
                state->coherence_score, rules().context_drift.coherence_threshold,
                state->circular_action_count, state->repeated_failures,
                state->scope_creep_count, state->vocabulary_contraction_count),
            "", "context_drift.coherence_loss",
            "The agent appears to be looping or losing context.\n"
            "Consider resetting the conversation or providing clearer instructions.",
            "", ""));
}

std::optional<governance::DriftState> GovernanceEngine::getDriftState(int handle_id) const {
    return drift_analyzer_.getDriftState(handle_id);
}

double GovernanceEngine::getMinAgentCoherence() const {
    return drift_analyzer_.getMinCoherence();
}

void GovernanceEngine::initializeMandateKeywords(
    int handle_id, const std::unordered_set<std::string>& keywords) {
    drift_analyzer_.initializeMandateKeywords(handle_id, keywords);
}

void GovernanceEngine::initializeGrantedCapabilities(
    int handle_id, const std::unordered_set<std::string>& caps) {
    drift_analyzer_.initializeGrantedCapabilities(handle_id, caps);
}

void GovernanceEngine::recordBlockedCapability(
    int handle_id, const std::string& detail) {
    drift_analyzer_.recordBlockedCapability(handle_id, detail);
}

void GovernanceEngine::addInstructionKeywords(
    int handle_id, const std::unordered_set<std::string>& keywords, int visible_turns) {
    drift_analyzer_.addInstructionKeywords(handle_id, keywords, visible_turns);
}

void GovernanceEngine::setSignalOverrides(
    int handle_id, const std::map<std::string, bool>& overrides) {
    drift_analyzer_.setSignalOverrides(handle_id, overrides);
}

void GovernanceEngine::extractPlanFromResponse(
    int handle_id, const std::string& response_text) {
    drift_analyzer_.extractPlanFromResponse(handle_id, response_text);
}

void GovernanceEngine::recordToolResult(
    int handle_id, const std::string& tool_name,
    const std::unordered_set<std::string>& result_keywords) {
    drift_analyzer_.recordToolResult(handle_id, tool_name, result_keywords);
}

void GovernanceEngine::recordToolOutcome(
    int handle_id, const std::string& tool_name, bool success) {
    drift_analyzer_.recordToolOutcome(handle_id, tool_name, success);
}

bool GovernanceEngine::recordValidationOutcome(int handle_id, bool passed,
    const std::unordered_set<std::string>& detail_keywords, int evidence_count) {
    return drift_analyzer_.recordValidationOutcome(handle_id, passed, detail_keywords,
                                                   evidence_count);
}

std::vector<std::string> GovernanceEngine::recordReplyClaims(
        int handle_id, int turn, const naab::claims::ClaimReading& reading) {
    return drift_analyzer_.recordReplyClaims(handle_id, turn, reading);
}

ContextDriftAnalyzer::ClaimSettlement GovernanceEngine::settleClaims(int handle_id, bool passed) {
    return drift_analyzer_.settleClaims(handle_id, passed);
}

void GovernanceEngine::setTurnPromptKeywords(
    int handle_id, const std::unordered_set<std::string>& keywords) {
    drift_analyzer_.setTurnPromptKeywords(handle_id, keywords);
}

void GovernanceEngine::recordEscalation(
    int handle_id, int from_level, int to_level) {
    drift_analyzer_.recordEscalation(handle_id, from_level, to_level);
}

int GovernanceEngine::updateQuarantineStreak(int handle_id, bool quarantined) {
    return drift_analyzer_.updateQuarantineStreak(handle_id, quarantined);
}

void GovernanceEngine::beginNewConversation(int handle_id) {
    drift_analyzer_.beginNewConversation(handle_id);
}

void GovernanceEngine::resetDriftState(int handle_id) {
    drift_analyzer_.resetDriftState(handle_id);
}

GovernanceEngine::CheckpointData GovernanceEngine::getCheckpointData(
    int handle_id, int turn) const {
    CheckpointData data;
    if (!rules().context_drift.reality_checkpoint.enabled) return data;
    auto state = drift_analyzer_.getDriftState(handle_id);
    if (!state) return data;
    data.pressure = state->last_pressure_score;
    data.fired = (state->last_checkpoint_turn == turn);
    // Firing resets the counter, so a fired checkpoint reports the count it
    // fired at; it read 0 on every fired turn (A229).
    data.sustained_turns = data.fired ? state->last_checkpoint_sustained
                                      : state->consecutive_high_pressure_turns;
    return data;
}

std::string GovernanceEngine::checkPreExecution(
    RuntimeEventType type, const std::string& detail,
    const std::string& file, int line) {
    ScopedRefusalPhase refusal_phase_(RefusalPhase::Before);  // A297
    // Cleared on every path that does not consume: a stale true would make the
    // next emitEvent drop a real event.
    t_preexec_consumed = false;
    if (!bsd_enabled_.load(std::memory_order_acquire)) return "";

    RuntimeEvent ev;
    ev.type = type;
    ev.detail = detail;
    ev.file = file;
    ev.line = line;
    ev.turn = t_event_agent_turn;
    ev.agent_handle = t_event_agent_handle;
    {
        ev.agent_config = t_event_agent_config;
    }
    ev.timestamp = std::chrono::steady_clock::now();

    auto match = sequence_detector_.wouldMatch(ev);
    if (match.pattern_name.empty()) return "";  // nothing consumed; flag already false

    // Consume the event: advance + reset the pattern state so that the block is
    // recorded in the sequence log and subsequent normal calls aren't re-blocked
    // by the same partial sequence left stuck at its final step.
    sequence_detector_.recordEvent(ev);
    streamSequenceEvent(ev);

    clearTrace();
    addTrace(fmt::format("BSD pre-check: '{}' would complete sequence '{}'",
        detail, match.pattern_name));

    // B9: this path enforced without leaving any evidence. checkBehavioralSequence
    // writes BSD_MATCH specifically so ADVISORY matches stay visible -- enforce()
    // returns "" at ADVISORY, so without the event the match is invisible -- and
    // this sibling defeated that for most real traffic. checkPreExecution handles
    // agent.send, file.read/write, http.*, crypto encode, process.* and env.get/list,
    // so it is the path most matches actually take: an 8-turn run whose pattern
    // fired on every turn produced ZERO BSD_MATCH events.
    //
    // A113: match.matched_events is the FULL completed sequence, INCLUDING the
    // blocked step (advancePattern pushes the candidate before completing), the
    // same convention the completed path uses. So the count is size(), not
    // size()+1, and the blocked action is already the last matched event -- do
    // not append `detail` again.
    {
        std::string events_joined;
        for (size_t i = 0; i < match.matched_events.size(); i++) {
            if (i > 0) events_joined += ",";
            events_joined += match.matched_events[i].detail;
        }
        if (events_joined.size() > 300) events_joined = events_joined.substr(0, 300);
        writeAgentTelemetry("BSD_MATCH", {
            {"handle_id",     std::to_string(current_agent_handle_.load(std::memory_order_relaxed))},
            {"turn",          std::to_string(current_agent_turn_.load(std::memory_order_relaxed))},
            {"pattern_name",  match.pattern_name},
            {"level",         levelToString(match.pattern->level)},
            {"steps_matched", std::to_string(match.matched_events.size())},
            {"events",        events_joined},
            {"path",          "pre_execution"}
        });
    }

    // Risk budget is deliberately NOT consumed here, unlike the completed path.
    // A pre-execution block PREVENTS the action, so charging a run-level risk
    // budget for something that never happened is arguable either way. Left as
    // it was rather than changed silently alongside the evidence fix -- but it is
    // now a recorded choice instead of an omission nobody had looked at.
    std::string block = enforce("behavioral_sequences." + match.pattern_name, match.pattern->level,
        formatError(match.pattern->level,
            fmt::format("Behavioral sequence '{}' blocked before execution: '{}' would "
                "complete a dangerous {}-step pattern",
                match.pattern_name, detail, match.matched_events.size()),
            "", "behavioral_sequences." + match.pattern_name,
            "This action would complete a known dangerous sequence.\n"
            "The operation was blocked before execution.",
            "", ""));

    // Decided on the OUTCOME, not on match.pattern->level: enforce() promotes
    // ADVISORY to SOFT at governance level HIGH, advisory_escalation promotes
    // after soft_after occurrences, and SOFT does not block under
    // --governance-override. A level test up front would be wrong in all three.
    // enforce() never RETURNS a block: every blocking path throws
    // (GovernanceHardError for HARD/SOFT/escalated-ADVISORY, std::runtime_error
    // for DETECT) and every non-blocking path returns "". So reaching this line
    // means the action was let through and its emitEvent is still coming, and a
    // throw skips the assignment entirely -- leaving the flag false from the
    // clear at entry, which is what a blocked action needs. Written as the
    // outcome test rather than `= true` so it stays correct if enforce ever
    // gains a returning block path; it is not load-bearing today.
    t_preexec_consumed = block.empty();
    return block;
}

// The consumption above assumes the action's own record follows on this thread
// before anything else is recorded. That fails when the action never records:
// it threw (a file.read of a missing file, an agent.send refused before its
// own emit), or nothing recorded it (file.read_lines was pre-checked and never
// emitted). The mark then swallowed the NEXT event, whatever it was -- measured
// with a hard pattern on decode -> file.write: the decode after a pre-checked
// read that threw was dropped and the write ran (test_bsd_stdlib_events.sh
// S-01..S-03). The VM ends the scope once the pre-checked call has returned or
// thrown, so the mark can never outlive the call that set it.
void GovernanceEngine::endPreExecutionScope() {
    t_preexec_consumed = false;
}

// ============================================================================
// Run history (Bundle 20): include/naab/run_history.h
// ============================================================================

static std::atomic<bool> s_allow_run_history{false};

void GovernanceEngine::allowRunHistory(bool on) { s_allow_run_history.store(on); }

std::string GovernanceEngine::historyRelativePath(const std::string& file) const {
    if (file.empty()) return "";
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(file, ec);
    if (ec) return std::filesystem::path(file).generic_string();
    if (!govern_json_dir_.empty()) {
        auto rel = std::filesystem::relative(p, govern_json_dir_, ec);
        if (!ec && !rel.empty() && rel.generic_string().rfind("..", 0) != 0)
            return rel.generic_string();
    }
    return p.lexically_normal().generic_string();
}

// The refused text, under its hash, in the protected .naab_cache (A169: the
// program may not write it). Never a text the secret or PII patterns match,
// whether or not those checks are on; bounded per subject and per run.
void GovernanceEngine::storeSubjectText(const std::string& sha256, const std::string& text) {
    namespace fs = std::filesystem;
    if (state_dir_.empty() || sha256.size() != 64 || text.size() > naab::history::kSubjectMaxBytes)
        return;
    if (history_store_bytes_.load() + text.size() > naab::history::kSubjectRunBudget) return;
    if (!firstSecretPattern(text).empty() || piiPresentUngated(text)) return;
    std::error_code ec;
    const fs::path dir = fs::path(state_dir_) / ".naab_cache";
    const fs::path dest = dir / (sha256 + ".subject.txt");
    if (fs::exists(dest, ec)) return;
    fs::create_directories(dir, ec);
    if (naab::runtime::writeFileAtomically(dest, text, ec)) history_store_bytes_ += text.size();
}

void GovernanceEngine::loadRunHistory() {
    namespace fs = std::filesystem;
    if (!s_allow_run_history.load() || !rules().history.enabled) return;
    if (state_dir_.empty()) return;   // an inline config has no .naab_cache to keep history in
    const fs::path cache = fs::path(state_dir_) / ".naab_cache";
    const std::string telemetry_anchor = (cache / "history.anchor.json").string();
    const std::string private_anchor = (cache / "history.log.anchor.json").string();
    const auto& tel = rules().telemetry_output;
    std::error_code ec;
    const bool chain_on = tel.enabled && !tel.output_file.empty() && tel.tamper_evidence.enabled;
    std::string tpath, anchor;
    if (chain_on) {
        tpath = fs::absolute(tel.output_file, ec).lexically_normal().string();
        ec.clear();
        anchor = telemetry_anchor;
        history_log_shown_ = tel.output_file;
    } else if (rules().mode == GovernanceMode::OFF) {
        // Nothing is refused under mode off, so nothing is remembered. Said
        // only where history existed and stopped.
        if (fs::exists(telemetry_anchor, ec) || fs::exists(private_anchor, ec))
            fprintf(stderr, "[governance] History: not read -- the mode is off, "
                            "so this run neither reads nor keeps the history of earlier runs\n");
        return;
    } else {
        // Bundle 22 PR 3 (the owner's decision of 2026-12-10): memory without
        // telemetry. Help that grows with need must reach a project whose
        // govern.json an agent wrote by hand, with no telemetry at all; before
        // this, such a project never remembered a refusal. The history is kept
        // in a private log in .naab_cache/ -- engine state the program may not
        // write (A169) -- in the telemetry file's line format: each line is
        // sealed with the chain's hash and used only when it recomputes.
        if (fs::exists(telemetry_anchor, ec) && !fs::exists(private_anchor, ec))
            fprintf(stderr, "[governance] History: telemetry or its chain is off -- the history "
                            "of earlier runs stays in the telemetry file, and from this run on "
                            "it is kept in .naab_cache/history.jsonl\n");
        ec.clear();
        // Nothing is created here: .naab_cache/ and the log are made by the
        // first write (writePrivateHistory()), so a project with nothing to
        // remember gets no .naab_cache/. That matters beyond tidiness: a
        // .naab_cache/ beside a deleted govern.json is the F2 integrity block's
        // evidence of a governed project (main.cpp), and a load-time probe that
        // created it made every project that ever ran governed "previously
        // governed" (observed: test_python_thread_policy.sh TP-05). A
        // .naab_cache that is not a directory can never hold the log.
        if (fs::exists(cache, ec) && !fs::is_directory(cache, ec)) {
            fprintf(stderr, "[governance] History: not kept -- .naab_cache/history.jsonl could "
                            "not be written, so this run neither reads nor keeps the history "
                            "of earlier runs\n");
            return;
        }
        ec.clear();
        const fs::path log = fs::absolute(cache / "history.jsonl", ec).lexically_normal();
        if (ec) return;
        tpath = log.string();
        anchor = private_anchor;
        // Bounded: past kPrivateLogMaxBytes the log is rewritten from its
        // anchored carry on, which already holds everything earlier.
        const auto sz = fs::file_size(tpath, ec);
        if (!ec && sz > naab::history::kPrivateLogMaxBytes) {
            long long off = -1;
            std::string hsh, run;
            {
                std::ifstream ain(anchor, std::ios::binary);
                std::stringstream ss; ss << ain.rdbuf();
                const std::string a = ss.str();
                auto aj = a.size() < 4096 ? nlohmann::json::parse(a, nullptr, false) : nlohmann::json();
                if (aj.is_object() && aj.contains("offset") && aj["offset"].is_number_integer() &&
                    aj.contains("hash") && aj["hash"].is_string()) {
                    off = aj["offset"].get<long long>();
                    hsh = aj["hash"].get<std::string>();
                    if (aj.contains("run_id") && aj["run_id"].is_string()) run = aj["run_id"].get<std::string>();
                }
            }
            std::string kept;
            if (off >= 0 && static_cast<uintmax_t>(off) < sz) {
                std::ifstream in(tpath, std::ios::binary);
                in.seekg(off);
                std::stringstream ss; ss << in.rdbuf();
                kept = ss.str();
            }
            ec.clear();
            naab::runtime::writeFileAtomically(tpath, kept, ec);
            if (!ec && !kept.empty() && !hsh.empty())
                naab::runtime::writeFileAtomically(anchor, naab::history::anchorJson(tpath, 0, hsh, run), ec);
            else
                fs::remove(anchor, ec);
            ec.clear();
        }
        ec.clear();
        history_private_log_ = tpath;
        {
            // Named as a path an operator can pass to `naab-gov history`.
            const auto rel = fs::relative(tpath, fs::current_path(ec), ec);
            history_log_shown_ = (!ec && !rel.empty() && rel.generic_string().rfind("..", 0) != 0)
                                     ? rel.generic_string() : fs::path(tpath).generic_string();
            ec.clear();
        }
    }
    history_anchor_path_ = anchor;
    history_active_ = true;
    // Bundle 20 PR 4: where this run's own lines begin, so the next run can
    // judge this run's guidance deliveries (its carry records it).
    {
        const auto sz = fs::file_size(tpath, ec);
        history_from_offset_ = ec ? 0 : static_cast<long long>(sz);
        ec.clear();
    }
    const TamperEvidenceConfig te = tel.tamper_evidence;
    naab::history::RunHistory h = naab::history::readRunHistory(
        tpath, anchor, [this, te](const std::string& d) { return computeHash(d, te); });
    h.keyed = !te.hmac_key.empty();
    if (!h.reset_reason.empty()) {
        fprintf(stderr, "[governance] History: reset -- %s; earlier refusals are not remembered\n",
                h.reset_reason.c_str());
        writeAgentTelemetry("HISTORY_RESET", {{"reason", h.reset_reason}});
    }
    if (!h.remembered.empty() || !h.repairs.empty() || !h.tallies.empty() || h.outcomes_judged > 0) {
        writeAgentTelemetry("HISTORY_LOADED", {
            {"guidance_sections", std::to_string(h.tallies.size())},
            {"guidance_judged", std::to_string(h.outcomes_judged)},
            {"remembered", std::to_string(h.remembered.size())},
            {"repairs", std::to_string(h.repairs.size())},
            {"window_rows", std::to_string(h.window_rows)},
            {"bytes_read", std::to_string(h.bytes_read)},
            {"from_anchor", h.from_anchor ? "true" : "false"},
            {"keyed", h.keyed ? "true" : "false"},
            {"carry_run", h.carry_run}});
    }
    {
        std::lock_guard<std::mutex> lk(history_mutex_);
        // A carry is rewritten only when what it holds changed; outcomes this
        // run judged are a change, so their totals reach the next carry.
        history_last_carry_ = naab::history::carryEntriesJson(h.remembered) + "|" +
                              naab::history::carryRepairsJson(h.repairs) + "|" +
                              (h.outcomes_judged > 0 ? std::string("(judged)")
                                                     : naab::history::carryTalliesJson(h.tallies)) + "|" +
                              naab::history::carryShownJson(h.shown) + "|" +
                              naab::history::judgedChangeKey(h.judged);   // A208
    }
    run_history_ = std::make_shared<const naab::history::RunHistory>(std::move(h));
    buildHistoryGuidance();   // PR 4: the `history` guidance source

    // Keep the store bounded: the oldest subjects past kStoreMaxEntries go.
    std::vector<std::pair<fs::file_time_type, fs::path>> subjects;
    for (fs::directory_iterator it(cache, ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().string();
        if (name.size() > 12 && name.compare(name.size() - 12, 12, ".subject.txt") == 0)
            subjects.emplace_back(it->last_write_time(ec), it->path());
    }
    if (subjects.size() > naab::history::kStoreMaxEntries) {
        std::sort(subjects.begin(), subjects.end());
        for (size_t i = 0; i + naab::history::kStoreMaxEntries < subjects.size(); ++i)
            fs::remove(subjects[i].second, ec);
    }
}

// What this run does to the remembered set. A remembered refusal is
//   refused again -- the same rule refused the same function in this run;
//   repaired       -- this run recorded a pass of the same rule for the same
//                     function at the same or a stricter level (a "repair" by
//                     switching the rule off or lowering it is never one);
//   unseen         -- otherwise; forgotten after kForgetAfterRuns runs.
// Refusals new in this run are added. Pure: the carry and the closing line
// both call it.
void GovernanceEngine::historyOutcome(
        const std::vector<CheckResult>& results,
        std::vector<naab::history::Remembered>& carry,
        std::vector<naab::history::Repair>& repaired,
        std::vector<std::pair<std::string, naab::history::Remembered>>& sightings) const {
    using naab::history::Remembered;
    carry.clear(); repaired.clear(); sightings.clear();
    const auto key = [](const std::string& rule, const std::string& file, const std::string& fn) {
        return rule + '\x1f' + file + '\x1f' + fn;
    };
    std::map<std::string, Remembered> refused_now;
    for (const auto& r : results) {
        if (r.passed || r.subject_file.empty() || r.subject_fp.empty()) continue;
        if (!naab::history::rememberedRule(r.rule_name)) continue;
        if (dispositionOf(r) == "audit_only") continue;
        Remembered m;
        m.fp = r.subject_fp; m.tokens = r.subject_tokens; m.rule = r.rule_name;
        m.level = levelToString(r.level); m.file = r.subject_file; m.function = r.subject_function;
        m.sha256 = r.subject_sha256; m.line = r.line; m.origin_run = run_id_;
        auto hk = history_row_hashes_.find(key(r.rule_name, r.subject_file, r.subject_function));
        if (hk != history_row_hashes_.end()) m.origin_hash = hk->second;
        refused_now[key(m.rule, m.file, m.function)] = m;
    }
    if (run_history_) {
        for (const auto& old : run_history_->remembered) {
            const std::string k = key(old.rule, old.file, old.function);
            auto now = refused_now.find(k);
            if (now != refused_now.end()) {
                now->second.runs = old.runs + 1;   // Bundle 22 PR 3: one more refused run
                sightings.emplace_back("refused_again", now->second);
                continue;   // re-added below from this run's row
            }
            // Repaired: this run recorded a PASS of the same rule for the same
            // function, at the remembered level or a stricter one -- so the
            // rule ran, on at that level. Being scanned is not enough: a scan
            // another check refused first never ran this rule, and a rule
            // switched off or lowered records no such pass.
            auto passed = history_passed_.find(k);
            if (passed != history_passed_.end() &&
                naab::history::levelRank(passed->second.first) >= naab::history::levelRank(old.level)) {
                naab::history::Repair rp;
                rp.rule = old.rule; rp.level = old.level; rp.file = old.file; rp.function = old.function;
                rp.refused_run = old.origin_run; rp.repaired_run = run_id_;
                rp.refused_sha256 = old.sha256; rp.repaired_sha256 = passed->second.second;
                if (naab::history::mustProduceRule(old.rule)) {
                    auto g = history_golden_case_.find(k);
                    if (g != history_golden_case_.end()) rp.golden_case = g->second;
                }
                // Bundle 22 PR 3, item 7: the runs it took and the help shown
                // meanwhile (what earlier runs of the rule's episode showed,
                // with what this run showed), for the operator's report.
                rp.refused_runs = std::max(1, old.runs);
                {
                    std::set<std::string> items;
                    auto sh = run_history_->shown.find(old.rule);
                    if (sh != run_history_->shown.end()) items.insert(sh->second.items.begin(), sh->second.items.end());
                    auto now_sh = history_shown_run_.find(old.rule);
                    if (now_sh != history_shown_run_.end()) items.insert(now_sh->second.begin(), now_sh->second.end());
                    rp.help_shown = static_cast<int>(items.size());
                }
                repaired.push_back(rp);
                sightings.emplace_back("passed", old);
                continue;
            }
            Remembered kept = old;
            ++kept.unseen;
            ++kept.runs;   // Bundle 22 PR 3: still remembered, one run later
            if (kept.unseen <= naab::history::kForgetAfterRuns) carry.push_back(kept);
        }
    }
    for (auto& [k, m] : refused_now) carry.push_back(m);
    if (carry.size() > naab::history::kMaxRemembered) {
        std::stable_sort(carry.begin(), carry.end(),
                         [](const Remembered& a, const Remembered& b) { return a.unseen < b.unseen; });
        carry.resize(naab::history::kMaxRemembered);
    }
}

// PR 3: what an earlier run did to pass the rule this run refused. A precedent
// is a recorded repair -- the rule passed for that function at the level it was
// refused at or a stricter one -- and is shown only when that level is at
// least the level this run refused at, so a "repair" made by lowering or
// switching the rule off is never one. Facts only: rule, function, file, runs.
// It names no code and says nothing of how the pass was reached (telemetry
// and `naab-gov history` carry that).
std::string GovernanceEngine::historyPrecedentLines(const std::vector<CheckResult>& results) const {
    if (!history_active_.load() || !run_history_ || run_history_->repairs.empty()) return "";
    std::map<std::string, std::string> refused;   // rule -> strictest level refused at
    for (const auto& r : results) {
        if (r.passed || dispositionOf(r) != "refused") continue;
        if (!naab::history::rememberedRule(r.rule_name)) continue;
        const std::string lv = levelToString(r.level);
        auto& cur = refused[r.rule_name];
        if (cur.empty() || naab::history::levelRank(lv) > naab::history::levelRank(cur)) cur = lv;
    }
    std::string out;
    for (const auto& [rule, level] : refused) {
        int shown = 0;
        for (auto it = run_history_->repairs.rbegin();
             it != run_history_->repairs.rend() && shown < 2; ++it) {
            const auto& rp = *it;
            if (rp.rule != rule || !naab::history::displayableRepair(rp)) continue;
            if (naab::history::levelRank(rp.level) < naab::history::levelRank(level)) continue;
            // Bundle 22 PR 3: where the earlier fix is, without run ids (they
            // changed the line on every run and meant nothing to its reader;
            // `naab-gov history` keeps them).
            out += fmt::format("-- Precedent for {}: fn {} ({}) was refused and later passed --\n",
                               rule, rp.function, rp.file);
            ++shown;
        }
    }
    return out;
}

std::string GovernanceEngine::historyClosingLine() const {
    if (!history_active_.load() || !run_history_) return "";
    return historyClosingLineFrom(getCheckResults());
}

// The same, from results the caller already holds (printValidationReport()
// holds results_mutex_, which is not recursive).
std::string GovernanceEngine::historyClosingLineFrom(const std::vector<CheckResult>& results) const {
    if (!history_active_.load() || !run_history_) return "";
    std::vector<naab::history::Remembered> carry;
    std::vector<naab::history::Repair> repaired;
    std::vector<std::pair<std::string, naab::history::Remembered>> sightings;
    {
        std::lock_guard<std::mutex> lk(history_mutex_);
        if (history_line_printed_) return "";
        historyOutcome(results, carry, repaired, sightings);
        history_line_printed_ = true;
    }
    const size_t remembered = run_history_->remembered.size();
    if (remembered == 0 && repaired.empty()) return "";
    return fmt::format("-- History: {} refusal(s) remembered from earlier runs, {} repaired in this run "
                       "(naab-gov history {}) --\n",
                       remembered, repaired.size(), history_log_shown_);
}

} // namespace governance
} // namespace naab
