// governance_config.cpp — GovernanceEngine configuration loading
// Extracted from governance.cpp lines 1-1727

#include "naab/literal_entry_match.h"
#include "naab/loopback_url.h"
#include "naab/net_proxy_snapshot.h"
#include "naab/language_descriptors.h"
#include "naab/host_match.h"
#include "naab/env_policy.h"
#include "naab/path_policy.h"
#include "naab/governance_message_format.h"  // labels the LSP reads back (A43(d))
#include "naab/contract_expr.h"   // contracts.<fn>.requires/ensures (Bundle 11)
#include <algorithm>
#include <array>
#include <cctype>
#include <vector>
#include "naab/config_known_keys.h"
#include "naab/governance.h"
#include "naab/import_allowlist.h"
#include "naab/paths.h"
#include "naab/platform.h"
#include "naab/telemetry_forwarder.h"
#include "naab/limits.h"
#include "naab/run_limits.h"
#include "naab/language_registry.h"
#include "naab/interpreter.h"
#include "naab/analyzer/task_pattern_detector.h"
#include "naab/analyzer/syntactic_analyzer.h"
#include "naab/safe_regex.h"
#include "naab/sandbox.h"
#include "naab/subprocess_helpers.h"  // V-SC-006-ext: env scrub policy
#include "naab/crypto_utils.h"       // run-identity fingerprint (E3)
#include "naab/project_files.h"
#include "naab/terminal_sanitize.h"
#include <nlohmann/json.hpp>
#ifdef NAAB_CONFIG_MUTATION
#include "naab/testing/config_mutation.h"
#endif
#include <fstream>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <regex>
#include "naab/rx.h"
#include <chrono>
#include <functional>
#include <limits>
#include <set>
#ifndef _WIN32
#  include <sys/file.h>
#  include <unistd.h>  // getpid() for telemetry run_id
#endif
#include <fmt/core.h>



#include "naab/safe_print.h"
// Every language name read from govern.json goes through the language table
// (naab/language_descriptors.h), so it is compared in the same vocabulary as
// the block it is checked against. The checks receive the CANONICAL name
// (<<bash>> is checked as "shell"), while these lists were stored as written --
// so `languages.blocked: ["bash"]` never matched <<bash>> and blocked nothing,
// and `allowed: ["bash"]` refused the language it named.
// tests/governance_v4/test_language_alias_config.sh.
//
// Two vocabularies, chosen by what the name decides:
//  - configLanguage(): keys that describe the CODE (per_language, custom and
//    plugin rule languages). `node` is JavaScript here, so a JavaScript rule
//    applies to <<node>> blocks.
//  - configRuntime(): lists that decide what may RUN (languages.allowed/
//    blocked, codegen and per-agent language lists, runtime pins). `node` stays
//    `node` here -- it is a separate executor from QuickJS `javascript`. See
//    LanguageDescriptor::runtime_variants and languageListBlocks/Admits.
//
// A name the table does not know is a config ERROR (exit 4), not a value to
// store: it matches no block, so `blocked: ["pyhton"]` blocked nothing while
// reading like a block -- the failure is silent and in the open direction.
// The error suggests the nearest known name; it never guesses for you (an
// auto-correct in a security policy can pick the wrong language: ts/js).
static size_t editDistance(const std::string& a, const std::string& b) {
    std::vector<size_t> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j) prev[j] = j;
    for (size_t i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (size_t j = 1; j <= b.size(); ++j)
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1,
                               prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

static void requireKnownLanguage(const std::string& name, const char* where) {
    if (naab::lang::findLanguage(name)) return;
    std::string lname = name;
    std::transform(lname.begin(), lname.end(), lname.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string known, best;
    size_t best_d = std::string::npos;
    for (const auto& d : naab::lang::allLanguages()) {
        if (!known.empty()) known += ", ";
        known += d.canonical;
        std::vector<std::string> names{d.canonical};
        names.insert(names.end(), d.aliases.begin(), d.aliases.end());
        for (const auto& n : names) {
            const size_t dist = editDistance(lname, n);
            if (dist < best_d) { best_d = dist; best = n; }
        }
    }
    // Suggest only a near miss: within 2 edits and fewer edits than the name
    // has characters (so "c" is not "corrected" to "cs").
    const bool near = best_d <= 2 && best_d < lname.size();
    std::string help = near
        ? "  - Did you mean \"" + best + "\"?\n"
        : "  - NAAb has no language by that name, so nothing can run it and the\n"
          "    entry has no effect. Remove it.\n";
    throw std::runtime_error(
        "Governance config error: unknown language name \"" + name + "\" in " + where + "\n\n"
        "  Got: \"" + name + "\"\n"
        "  Expected: one of " + known + " (or an alias of one)\n\n"
        "  Help:\n" + help +
        "  - An unrecognised name matches no block: in a block list it blocks\n"
        "    nothing, so it is refused rather than ignored.\n");
}

// contracts.functions.<fn>.requires / ensures (Bundle 11). A string is one
// clause, a list holds several; each must be a pure NAAb expression
// (contract_expr.h). Anything else is a config error: dropping it would leave
// a contract the operator wrote checking nothing.
static void parseContractClauses(const std::string& fn_name, const char* key,
                                 const nlohmann::json& v, std::vector<std::string>& out) {
    const std::string where = "contracts.functions." + fn_name + "." + key;
    auto refuse = [&](const std::string& got, const std::string& why) {
        throw std::runtime_error(
            "Governance config error: invalid contract clause in " + where + "\n\n"
            "  Got: " + got + "\n"
            "  Expected: a NAAb expression, or a list of them, that only reads its\n"
            "  inputs (the function's parameters" +
            std::string(std::string(key) == "ensures" ? ", and result" : "") + ")\n\n"
            "  Help:\n"
            "  - " + why + "\n"
            "  - A clause runs on every call, so it may use operators, indexing,\n"
            "    member access, lists, dicts and len()/type()/typeof(), and\n"
            "    nothing that calls code or changes a value.\n\n"
            "  Example:\n"
            "    x Wrong: \"requires\": [\"log(n)\"]\n"
            "    v Right: \"requires\": [\"n >= 0\", \"len(items) > 0\"]\n");
    };
    std::vector<std::string> texts;
    if (v.is_string()) {
        texts.push_back(v.get<std::string>());
    } else if (v.is_array()) {
        for (const auto& c : v) {
            if (!c.is_string()) refuse(c.dump(), "each clause must be a string holding one expression");
            texts.push_back(c.get<std::string>());
        }
    } else {
        refuse(v.dump(), "the value must be a string or a list of strings");
    }
    for (const auto& t : texts) {
        std::vector<std::string> names;
        std::string why;
        if (!naab::contracts::parseContractClause(t, names, why)) refuse("\"" + t + "\"", why);
        out.push_back(t);
    }
}

static std::string configLanguage(const std::string& name, const char* where) {
    requireKnownLanguage(name, where);
    return naab::lang::canonicalLanguage(name);
}
static std::string configRuntime(const std::string& name, const char* where) {
    requireKnownLanguage(name, where);
    return naab::lang::runtimeLanguage(name);
}

namespace naab {
namespace governance {

// ============================================================================
// Destructor
// ============================================================================

GovernanceEngine::GovernanceEngine()
    : rules_ptr_(std::make_shared<GovernanceRules>()) {}

GovernanceEngine::~GovernanceEngine() {
    // Drop the process-wide audit-hook fallback if it still points at us, so a
    // late Python thread's audit event never dereferences a destroyed engine
    // (getProcessCurrent()). Teardown happens when no block is running, so the
    // common path is a no-op; the compare_exchange makes it safe regardless.
    {
        GovernanceEngine* self = this;
        s_process_current_.compare_exchange_strong(self, nullptr,
                                                   std::memory_order_acq_rel);
    }
    // Guidance connectors: stop and join the background fetcher first -- its
    // thread reports through this engine's telemetry.
    try { stopGuidanceSources(); } catch (...) {}
    // Flush telemetry forwarder before anything else
    if (telemetry_forwarder_) {
        telemetry_forwarder_->shutdown();
        telemetry_forwarder_.reset();
    }
    if (baselines_dirty_) {
        saveBaselines();
    }
    if (scoring_calibration_dirty_ && rules().scoring_calibration.auto_save) {
        saveScoringCalibration();
    }
    if (baselines_data_) {
        delete static_cast<nlohmann::json*>(baselines_data_);
        baselines_data_ = nullptr;
    }
}

// ============================================================================
// Helper functions
// ============================================================================

std::string GovernanceEngine::levelToString(EnforcementLevel level) {
    switch (level) {
        case EnforcementLevel::NONE:              return "none";
        case EnforcementLevel::HARD:              return "hard";
        case EnforcementLevel::APPROVAL_REQUIRED: return "approval_required";
        case EnforcementLevel::SOFT:              return "soft";
        case EnforcementLevel::ADVISORY:          return "advisory";
        case EnforcementLevel::DETECT:            return "detect";
    }
    return "unknown";
}

std::string GovernanceEngine::levelToTag(EnforcementLevel level) {
    switch (level) {
        case EnforcementLevel::NONE:              return "NONE";
        case EnforcementLevel::HARD:              return "HARD-MANDATORY";
        case EnforcementLevel::APPROVAL_REQUIRED: return "APPROVAL-REQUIRED";
        case EnforcementLevel::SOFT:              return "SOFT-MANDATORY";
        case EnforcementLevel::ADVISORY:          return "ADVISORY";
        case EnforcementLevel::DETECT:            return "DETECT";
    }
    return "UNKNOWN";
}

std::string GovernanceEngine::formatError(
    EnforcementLevel level,
    const std::string& what,
    const std::string& location,
    const std::string& rule,
    const std::string& help,
    const std::string& bad_example,
    const std::string& good_example) {

    namespace msg = naab::governance::message;
    std::ostringstream oss;
    if (level == EnforcementLevel::ADVISORY) {
        oss << msg::kWarningHeader << what << " [" << levelToTag(level) << "]\n\n";
    } else {
        oss << msg::kErrorHeader << what << " [" << levelToTag(level) << "]\n\n";
    }

    // A171: a refusal while the program runs names the line it happened on.
    // The caller gives no line for a runtime gate (at most "in function 'f'"),
    // so the running VM's current instruction supplies it -- only when no
    // explicit location is in force, so a static finding's own "line N: ..."
    // and an agent check's location are never touched.
    std::string at = location;
    {
        std::string live_file, live_fn;
        int live_line = 0;
        const bool function_only = at.rfind("in function '", 0) == 0;
        if ((at.empty() || function_only) &&
            liveCheckLocation(live_file, live_line, live_fn) && live_line > 0) {
            std::string line_part = "line " + std::to_string(live_line);
            if (function_only) at = line_part + ", " + at;
            else if (!live_fn.empty()) at = line_part + ", in function '" + live_fn + "'";
            else at = line_part;
        }
    }
    if (!at.empty()) {
        oss << msg::kAtLabel << at << "\n";
    }
    oss << msg::kRuleLabel << rule << "\n\n";

    if (!help.empty()) {
        oss << "  Help:\n";
        // Split help by newlines and indent each line
        std::istringstream help_stream(help);
        std::string line;
        while (std::getline(help_stream, line)) {
            oss << "  - " << line << "\n";
        }
        oss << "\n";
    }

    // Who runs an app cannot change its code, and does not know the project's owner.
    const bool in_app = project::inApp();
    if (!in_app && (!bad_example.empty() || !good_example.empty())) {
        oss << "  Example:\n";
        if (!bad_example.empty()) {
            oss << "    ✗ Blocked:\n";
            std::istringstream bad_stream(bad_example);
            std::string line;
            while (std::getline(bad_stream, line)) {
                oss << "      " << line << "\n";
            }
        }
        if (!good_example.empty()) {
            oss << "    ✓ Allowed:\n";
            std::istringstream good_stream(good_example);
            std::string line;
            while (std::getline(good_stream, line)) {
                oss << "      " << line << "\n";
            }
        }
    }

    if (level == EnforcementLevel::SOFT && !in_app) {
        oss << "\n  This rule is enforced by the project's governance configuration.\n";
        oss << "  Contact the project owner if this check needs review.\n";
    } else if (level == EnforcementLevel::ADVISORY) {
        oss << "\n  Note: This is an advisory warning — execution will continue\n";
    }

    return naab::sanitizeTerminalText(oss.str(), /*escape_newlines=*/false);
}

// ============================================================================
// JSON Loading
// ============================================================================

// Level names are case-insensitive: "HARD" is "hard". The project owner's
// decision (2026-10-09), after a live run's `pipeline_separation.level: "HARD"`
// was misreported. Lower-case was never documented as required, and the cost
// of case-sensitivity was a fail-OPEN: at the 30 keys whose value also switches
// a check on, "HARD" DISABLED the check. The one direction this loosens is an
// upper-case "SOFT"/"ADVISORY"/"DETECT" on a level-only key, which used to fall
// through to hard by accident and now means what it says; no config in the tree
// carried one. Only values that ARE a level are folded -- "Elevated" in
// sandbox_level or "BASIC" in audit.level are not this function's business.
static std::string normalizeLevelName(const std::string& s) {
    std::string lower = s;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const char* const kLevels[] = {"hard", "soft", "advisory", "detect",
                                          "approval_required", "none"};
    for (const char* l : kLevels)
        if (lower == l) return lower;
    return s;
}

// The spelled-out levels. Shared by both parsers below so they cannot drift.
static bool matchEnforcementLevel(const std::string& raw, EnforcementLevel& out) {
    const std::string s = normalizeLevelName(raw);
    if (s == "hard")              { out = EnforcementLevel::HARD;              return true; }
    if (s == "approval_required") { out = EnforcementLevel::APPROVAL_REQUIRED; return true; }
    if (s == "soft")              { out = EnforcementLevel::SOFT;              return true; }
    if (s == "advisory")          { out = EnforcementLevel::ADVISORY;          return true; }
    if (s == "detect")            { out = EnforcementLevel::DETECT;            return true; }
    return false;
}

// A1c: an unrecognised level is still not honoured differently -- rejecting it
// or reinterpreting it could fail configs that load today -- but it is never
// silent. The warning must say what ACTUALLY happens, and that depends on the
// call site, so the caller passes the effect:
//   * parseEnforcementLevel() sites also take the check's on/off from the value
//     (the shorthand `"no_secrets": "hard"`), and an unknown string DISABLES it.
//   * parseLevelOnly() sites read only a level -- the check has its own
//     `enabled` key -- and an unknown string leaves the strictest level, HARD.
// Both used to print "this check is DISABLED". At the 41 level-only sites that
// was the opposite of the truth: `pipeline_separation.level: "HARD"` was
// enforced at hard while its warning said it was off, and a live-run review
// reported the check as disabled for the whole run on the strength of it.
//
// Warn once per distinct (value, effect). Several checks reach a parser by two
// paths (no_secrets, no_placeholders, no_hardcoded_results), and the message
// names no key, so a repeat carries no information.
static void warnUnknownEnforcementLevel(const std::string& s, const char* effect) {
    static std::mutex warned_mu;
    static std::set<std::string> warned;
    std::lock_guard<std::mutex> lk(warned_mu);
    if (!warned.insert(s + '\x1f' + effect).second) return;
    fprintf(stderr,
            "[governance] Warning: unknown enforcement level \"%s\" - %s. "
            "Valid levels: hard, soft, advisory, detect, approval_required.\n",
            s.c_str(), effect);
}

static constexpr const char* kUnknownLevelDisables =
    "where the level also decides whether a check is on, that check is DISABLED";
static constexpr const char* kUnknownLevelAppliesHard =
    "where it sets a check's level, the check is enforced at hard";

static std::pair<bool, EnforcementLevel> parseEnforcementLevel(
    const nlohmann::json& value) {
    if (value.is_boolean()) {
        return {value.get<bool>(), EnforcementLevel::HARD};
    }
    if (value.is_string()) {
        std::string s = value.get<std::string>();
        EnforcementLevel lv;
        if (matchEnforcementLevel(s, lv)) return {true, lv};
        warnUnknownEnforcementLevel(s, kUnknownLevelDisables);
    }
    if (value.is_object()) {
        bool enabled = value.value("enabled", true);
        EnforcementLevel level = EnforcementLevel::HARD;
        if (value.contains("level") && value["level"].is_string()) {
            std::string s = value["level"].get<std::string>();
            // An unknown nested level keeps HARD (enabled comes from its own
            // key here), which used to happen with no warning at all.
            if (!matchEnforcementLevel(s, level)) {
                level = EnforcementLevel::HARD;
                warnUnknownEnforcementLevel(s, kUnknownLevelAppliesHard);
            }
        }
        return {enabled, level};
    }
    return {false, EnforcementLevel::HARD};
}

static constexpr const char* kUnknownLevelKeepsDefault =
    "where a check applies only a level it recognises, the setting is ignored and its default level applies";

// For keys that keep their current level unless the value names a valid one
// (`if (en) target = lv` at the call site). An unknown string changes nothing,
// which is neither "disabled" nor "hard", and the warning now says so.
static void parseLevelIfValid(const nlohmann::json& value, EnforcementLevel& target) {
    if (value.is_string()) {
        std::string s = value.get<std::string>();
        EnforcementLevel lv;
        if (matchEnforcementLevel(s, lv)) target = lv;
        else warnUnknownEnforcementLevel(s, kUnknownLevelKeepsDefault);
        return;
    }
    auto [en, lv] = parseEnforcementLevel(value);
    if (en) target = lv;
}

// For keys that set ONLY a level. Same values as parseEnforcementLevel's
// .second -- a bool or object value is read the same way -- but an unknown
// string is reported as what it is here: enforced at hard, not disabled.
static EnforcementLevel parseLevelOnly(const nlohmann::json& value) {
    if (value.is_string()) {
        std::string s = value.get<std::string>();
        EnforcementLevel lv;
        if (matchEnforcementLevel(s, lv)) return lv;
        warnUnknownEnforcementLevel(s, kUnknownLevelAppliesHard);
        return EnforcementLevel::HARD;
    }
    return parseEnforcementLevel(value).second;
}

// V-GOV-019 (R24): governance configs are parsed by dozens of unbounded
// `for (auto& el : arr) vec.push_back(...)` loops. nlohmann::json caps parse
// depth but not array width, so a single `taint_tracking.sources` array of
// millions of strings would allocate an enormous std::vector before any
// check runs. Walk the parsed tree once and reject any array wider than this
// cap — cheap, and a single guard covers every downstream loop without
// mechanically rewriting each call site.
// capabilities.filesystem.mode is a closed enum, and its DEFAULT is the most
// permissive member ("write"). checkFilesystemAllowed() tests only for "none"
// and "read", so any other string -- a typo like "readonly", "read-only" or
// "raed" -- falls through to full write access silently, under Governance: PASS.
// The operator asked for protection and received its opposite.
//
// Warning and falling back to the default (the pattern A13 used for
// security.sandbox_level) does NOT work here: the default IS "write", so a
// warn-and-default is still fail-open. A policy value the engine cannot
// interpret is therefore a CONFIG ERROR -- the caller turns this into exit 4.
//
// THE HARM IS ONE-DIRECTIONAL, and that sets which values are accepted.
// A spelling that still evidently means PERMISSIVE and resolves to permissive
// harms nobody -- nobody writing "readwrite" wanted read-only. A spelling that
// means RESTRICTIVE and silently resolves to permissive is the entire defect.
// So the unambiguous write-synonyms are aliased and everything else is refused,
// which catches every "readonly"/"read-only" variant -- the dangerous direction.
//
// The synonyms are not hypothetical: "read_write" is in ~40 files including
// three shipped example configs, and "readwrite" in 15 across eight test files,
// three of them security suites. Both reached the gate through the same
// fall-through this function closes.
//
// Refusing rather than GUESSING for the rest is deliberate. Mapping "readonly"
// to "read" would be friendlier and is still a guess; a config error naming the
// three valid members is fail-closed and teaches the spelling.
//
// Adding a member here means teaching fsModeRank() about it too, or the mid-run
// ratchet will disagree with the gate.
static std::string normalizeFilesystemMode(const std::string& raw) {
    if (raw == "none" || raw == "read" || raw == "write") return raw;
    if (raw == "read_write" || raw == "readwrite" || raw == "read-write") return "write";
    throw std::runtime_error(fmt::format(
        "Unrecognized filesystem access mode \"{}\"\n\n"
        "  Got: \"{}\"\n"
        "  Expected: one of \"none\", \"read\", \"write\"\n\n"
        "  Help:\n"
        "  - An unrecognized mode is refused rather than assumed, because the\n"
        "    permissive mode is the one that would be assumed.\n"
        "  - \"read_write\" is accepted and means the same as \"write\".\n\n"
        "  Example:\n"
        "    x Wrong: \"mode\": \"readonly\"\n"
        "    v Right: \"mode\": \"read\"\n", raw, raw));
}

static constexpr size_t MAX_GOV_ARRAY_ELEMS = 10000;

static bool checkJsonArrayWidth(const nlohmann::json& j, size_t max = MAX_GOV_ARRAY_ELEMS) {
    if (j.is_array() && j.size() > max) return false;
    if (j.is_structured()) {
        for (auto& child : j) {
            if (!checkJsonArrayWidth(child, max)) return false;
        }
    }
    return true;
}

// Helper: parse optional "rationale" string from a JSON object into a target string
static void parseRationale(const nlohmann::json& obj, std::string& target) {
    if (obj.contains("rationale") && obj["rationale"].is_string()) {
        target = obj["rationale"].get<std::string>();
    }
}

// A check whose object form enables itself from the mere PRESENCE of the block,
// and never reads "enabled". Writing {"enabled": false} therefore turns it ON.
//
// The value is deliberately not honoured -- see the long note at the
// restrictions.* block: honouring it is a loosening, because every config
// carrying "enabled": false today is being enforced and would silently stop on
// upgrade. What is wrong is the silence, so the silence is what this fixes, with
// no change to what is enforced. Shared so code_quality, requirements and
// restrictions all say the same thing about the same JSON.
// A check whose block enables itself only when "level" is present, and which
// never reads "enabled" at all -- so BOTH {"enabled": true} and
// {"enabled": false} are no-ops there. The first is the more dangerous reading:
// an operator who writes {"enabled": true} with no level believes they turned a
// requirement on, and it stays off. Distinct message from
// warnIgnoredEnableFlag(), whose subject is enabled-by-presence.
static void warnEnableNeedsLevel(const nlohmann::json& blk, const char* section,
                                 const char* name) {
    if (!blk.contains("enabled") || !blk["enabled"].is_boolean()) return;
    const bool asked   = blk["enabled"].get<bool>();
    const bool actual  = blk.contains("level");   // "level" is the real trigger
    // Only the MISMATCH is worth a warning. Warning on every block carrying an
    // "enabled" key fires on the two combinations that already do what the
    // operator meant -- {enabled:true, level:X} is on and stays on,
    // {enabled:false} with no level is off and stays off -- and in the first of
    // those the advice ("add a level") is actively wrong, because a level is
    // right there. A warning an operator learns to ignore is worse than none.
    if (asked == actual) return;
    if (asked) {
        fprintf(stderr,
                "[governance] Warning: \"%s.%s.enabled\": true does not enable this "
                "check - it is enabled by setting \"level\" on the \"%s\" block, "
                "which is absent, so the check is OFF. Add a \"level\" to enable it.\n",
                section, name, name);
    } else {
        fprintf(stderr,
                "[governance] Warning: \"%s.%s.enabled\": false has no effect - the "
                "\"level\" key on the \"%s\" block is what enables this check, so it "
                "is ON. Remove the block to leave it disabled.\n",
                section, name, name);
    }
}

static void warnIgnoredEnableFlag(const nlohmann::json& blk, const char* section,
                                  const char* name) {
    if (blk.contains("enabled") && blk["enabled"].is_boolean() &&
        !blk["enabled"].get<bool>()) {
        fprintf(stderr,
                "[governance] Warning: \"%s.%s.enabled\": false has no effect - "
                "this check is enabled by the presence of its block. "
                "Remove the \"%s\" block to leave it disabled.\n",
                section, name, name);
    }
}

// A requirements.* block whose check was never built. Its keys are still
// parsed (ratchet, inheritance and explicitly_set all see them), but nothing
// consults the result: requiresErrorHandling() has no caller and no naming
// checker exists (docs/findings/inert-config-keys.md). The block used to draw
// the enable/level mismatch warnings, which told the operator the check was
// "ON" or "OFF" -- either way implying a check exists. Say what is true.
static void warnUnimplementedRequirement(const char* name, const char* consequence) {
    fprintf(stderr,
            "[governance] Warning: \"requirements.%s\" is accepted but no check "
            "enforces it - %s. Do not rely on this block.\n",
            name, consequence);
}

#ifdef NAAB_CONFIG_MUTATION
// TEST BUILD ONLY: NAAB_DROP_SETTING removes a setting at load. One copy,
// shared with the scanner's loader (naab/testing/config_mutation.h, included
// at the top of this file).
using ::naab::testing::applySettingDrop;
#endif

static void loadFromJsonImpl(const nlohmann::json& j, GovernanceRules& rules_);

// Rank an EnforcementLevel for comparison (higher = stricter). Shared by the
// code-quality mirror reconcile and the reload ratchet.
// DETECT and APPROVAL_REQUIRED were added after the ratchet was written
// (4afa345a, 8ef3cbfc) and fell to the default 0 -- BELOW advisory -- so a
// reload from detect or approval_required down to advisory read as a
// tightening and was accepted. DETECT blocks (catchably), so it sits above
// ADVISORY; APPROVAL_REQUIRED blocks unless a signed approval exists, stricter
// than SOFT's command-line override and weaker than HARD.
static int levelToInt(EnforcementLevel level) {
    switch (level) {
        case EnforcementLevel::ADVISORY:          return 1;
        case EnforcementLevel::DETECT:            return 2;
        case EnforcementLevel::SOFT:              return 3;
        case EnforcementLevel::APPROVAL_REQUIRED: return 4;
        case EnforcementLevel::HARD:              return 5;
        default:                                  return 0;  // NONE: unset
    }
}

// What a level refuses, as enforce() applies it: 0 lets the action through
// (an advisory warns; a SOFT block under an operator override logs and
// continues), 1 refuses catchably (DETECT), 2 refuses. Two runs differ only in
// whether the override is on, so a level change loosens when it refuses less in
// either one. levelToInt() is a total order for display and for the mirror
// reconcile; this is the order the reload ratchet needs.
static int levelRefusal(EnforcementLevel level, bool override_on) {
    switch (level) {
        case EnforcementLevel::DETECT:            return 1;
        case EnforcementLevel::SOFT:              return override_on ? 0 : 2;
        case EnforcementLevel::APPROVAL_REQUIRED: return 2;
        case EnforcementLevel::HARD:              return 2;
        default:                                  return 0;  // NONE, ADVISORY
    }
}

static bool levelLoosens(EnforcementLevel old_v, EnforcementLevel new_v) {
    return levelRefusal(new_v, false) < levelRefusal(old_v, false) ||
           levelRefusal(new_v, true) < levelRefusal(old_v, true);
}

// Each of the three capability switches is stored TWICE: a legacy flat field
// (shell_allowed, network_allowed, filesystem_mode) and the v3 structured one
// (capabilities.shell.enabled, .network.enabled, .filesystem.mode). Writers and
// readers each picked one copy:
//   - the bare forms ("shell": false, "network": false, "filesystem": "read")
//     set ONLY the flat field;
//   - the object forms set both;
//   - the `extends` merge (mergeRules) sets ONLY the structured field;
//   - the sandbox sync (main.cpp), checkShellAllowed/checkNetworkAllowed and the
//     filesystem gate read the FLAT field; the ratchet and CONTRA checks read
//     the structured one.
// So a parent's `shell.enabled: false` reached nothing that enforces it: a
// child extending it ran shell commands and opened sockets (measured, exit 0),
// while the same file used directly was blocked (exit 3). And a bare
// `"shell": false` was invisible to the reload ratchet.
//
// The two copies are reconciled to the STRICTER value wherever rules are
// produced -- after every parse and after every merge. The stricter of the two
// is always whichever was actually written (the other still holds its
// permissive default), so this never loosens a config; it only makes every
// reader see the restriction that was set.
static void reconcileCapabilityMirrors(GovernanceRules& r) {
    const bool shell = r.shell_allowed && r.capabilities.shell.enabled;
    r.shell_allowed = shell;
    r.capabilities.shell.enabled = shell;

    const bool net = r.network_allowed && r.capabilities.network.enabled;
    r.network_allowed = net;
    r.capabilities.network.enabled = net;

    auto rank = [](const std::string& m) {
        if (m == "none") return 0;
        if (m == "read") return 1;
        return 2;  // "write" -- the only other value normalizeFilesystemMode() admits
    };
    const std::string stricter = rank(r.filesystem_mode) <= rank(r.capabilities.filesystem.mode)
                                     ? r.filesystem_mode
                                     : r.capabilities.filesystem.mode;
    r.filesystem_mode = stricter;
    r.capabilities.filesystem.mode = stricter;
}

// The same split, for three code_quality checks. no_secrets, no_placeholders
// and no_hardcoded_results each keep a legacy flat pair (rules.no_secrets +
// no_secrets_level, ...) beside the structured one (code_quality.no_secrets
// .enabled/.level, ...):
//   - the shorthand ("no_secrets": "hard" / true) sets ONLY the flat pair;
//   - the object form and the restrictions.* alias set both;
//   - the extends merge copies the structured struct and only the flat ENABLED
//     flag;
//   - checkSecrets/checkPlaceholders/checkHardcodedResults read the FLAT pair;
//     the reload ratchet, the minimum-level rule and the function-body gate
//     read the structured one.
// Measured before this: a signed reload from "no_secrets": "hard" to false or
// to "advisory" was accepted and a secret then ran (exit 0), while the object
// form was refused; and the minimum-level rule wrote a copy checkSecrets never
// reads. Reconciled to: enabled if either copy is, at the stricter level of the
// copies that are enabled. An enabled copy's level can only rise, so the level
// the checks read can only rise, or the check turns on where only the other
// copy had it on; a disabled copy takes the enabled copy's level. Called after every parse (so an extends PARENT
// written in the shorthand hands its level down: the merge copies only the
// structured struct) and by enforceMinimumLevelsOnRules() after it raises a
// level, which every load path runs after the extends merge.
static void reconcileCodeQualityMirrors(GovernanceRules& r) {
    auto pair = [](bool& flat_on, EnforcementLevel& flat_lv,
                   bool& cq_on, EnforcementLevel& cq_lv) {
        if (!flat_on && !cq_on) return;
        EnforcementLevel lv;
        if (flat_on && cq_on)
            lv = levelToInt(flat_lv) >= levelToInt(cq_lv) ? flat_lv : cq_lv;
        else
            lv = flat_on ? flat_lv : cq_lv;
        flat_on = cq_on = true;
        flat_lv = cq_lv = lv;
    };
    pair(r.no_secrets, r.no_secrets_level,
         r.code_quality.no_secrets.enabled, r.code_quality.no_secrets.level);
    pair(r.no_placeholders, r.no_placeholders_level,
         r.code_quality.no_placeholders.enabled, r.code_quality.no_placeholders.level);
    pair(r.no_hardcoded_results, r.no_hardcoded_results_level,
         r.code_quality.no_hardcoded_results.enabled, r.code_quality.no_hardcoded_results.level);
    // The same split for restrictions.dangerous_calls and two requirements
    // (A191): checkDangerousCall() reads restrict_dangerous_calls +
    // dangerous_calls_level, checkMainBlockRequired() require_main_block +
    // main_block_level, and the extends floor raised only the structured level
    // (and the flat switch). Observed on c1312132: a child's
    // `"dangerous_calls": {"level": "advisory"}` under a parent's "hard" ran
    // eval() with a warning, exit 0, where the parent alone refused it, exit 3.
    // The shorthand ("dangerous_calls": "hard") set only the flat pair, as for
    // no_secrets above, so the floor and the reload ratchet did not see it.
    pair(r.restrict_dangerous_calls, r.dangerous_calls_level,
         r.restrictions.dangerous_calls.enabled, r.restrictions.dangerous_calls.level);
    pair(r.require_main_block, r.main_block_level,
         r.requirements.main_block.enabled, r.requirements.main_block.level);
    pair(r.require_error_handling, r.error_handling_level,
         r.requirements.error_handling.enabled, r.requirements.error_handling.level);
}

// The checks an environment (environments.<name>) may raise (A185). The
// environment block is a flat map of dotted keys, and applyEnvironmentTo()
// used to apply seven of them -- mode, three gate switches, three report
// paths -- and drop every other key in silence, so a production environment's
// `code_quality.no_placeholders.level: "hard"` over an advisory file ran
// advisory, exit 0 (observed on c1312132). An environment may now raise a
// listed check's level, and turn on a listed check that has its own switch
// (the owner's decision 11, 2026-11-20), never lower one; any other key gets
// a named warning. Each entry names the fields the extends floor raises
// (applyExtendsFloor) or the one level field a subsystem reads, and the reload
// ratchet compares every entry on the overlaid rules (checkRatchetViolation),
// so an edit that drops a raise mid-run is refused, as for the mode.
// tests/governance_v4/test_environment_levels.sh reads the table between the
// two markers and pins it against every `order level` key in
// ratchet_classification.txt.
namespace {
struct EnvironmentCheckKey {
    const char* path;
    bool* (*enabled)(GovernanceRules&);              // nullptr: a level only
    EnforcementLevel* (*level)(GovernanceRules&);
};
// One line each: tools/template_coverage.py tokenizes this file and has no
// rule for a line continuation.
#define NAAB_ENV_CHECK(p, f) {p, [](GovernanceRules& r) -> bool* { return &r.f.enabled; }, [](GovernanceRules& r) -> EnforcementLevel* { return &r.f.level; }}
#define NAAB_ENV_LEVEL(p, f) {p, nullptr, [](GovernanceRules& r) -> EnforcementLevel* { return &r.f; }}
// ENVIRONMENT CHECK TABLE BEGIN
const EnvironmentCheckKey kEnvironmentChecks[] = {
    NAAB_ENV_CHECK("code_quality.no_secrets", code_quality.no_secrets),
    NAAB_ENV_CHECK("code_quality.no_placeholders", code_quality.no_placeholders),
    NAAB_ENV_CHECK("code_quality.no_hardcoded_results", code_quality.no_hardcoded_results),
    NAAB_ENV_CHECK("code_quality.no_pii", code_quality.no_pii),
    NAAB_ENV_CHECK("code_quality.no_temporary_code", code_quality.no_temporary_code),
    NAAB_ENV_CHECK("code_quality.no_simulation_markers", code_quality.no_simulation_markers),
    NAAB_ENV_CHECK("code_quality.no_mock_data", code_quality.no_mock_data),
    NAAB_ENV_CHECK("code_quality.no_apologetic_language", code_quality.no_apologetic_language),
    NAAB_ENV_CHECK("code_quality.no_dead_code", code_quality.no_dead_code),
    NAAB_ENV_CHECK("code_quality.no_debug_artifacts", code_quality.no_debug_artifacts),
    NAAB_ENV_CHECK("code_quality.no_unsafe_deserialization", code_quality.no_unsafe_deserialization),
    NAAB_ENV_CHECK("code_quality.no_sql_injection", code_quality.no_sql_injection),
    NAAB_ENV_CHECK("code_quality.no_path_traversal", code_quality.no_path_traversal),
    NAAB_ENV_CHECK("code_quality.no_hardcoded_urls", code_quality.no_hardcoded_urls),
    NAAB_ENV_CHECK("code_quality.no_hardcoded_ips", code_quality.no_hardcoded_ips),
    NAAB_ENV_CHECK("code_quality.max_complexity", code_quality.max_complexity),
    NAAB_ENV_CHECK("code_quality.encoding", code_quality.encoding),
    NAAB_ENV_CHECK("code_quality.no_oversimplification", code_quality.no_oversimplification),
    NAAB_ENV_CHECK("code_quality.no_incomplete_logic", code_quality.no_incomplete_logic),
    NAAB_ENV_CHECK("code_quality.no_hallucinated_apis", code_quality.no_hallucinated_apis),
    NAAB_ENV_CHECK("code_quality.complexity_floor", code_quality.complexity_floor),
    NAAB_ENV_CHECK("code_quality.semantic_checks", code_quality.semantic_checks),
    NAAB_ENV_CHECK("code_quality.intent_validation", code_quality.intent_validation),
    NAAB_ENV_LEVEL("code_quality.intent_validation.missing_level", code_quality.intent_validation.missing_level),
    NAAB_ENV_CHECK("code_quality.drift_detection", code_quality.drift_detection),
    NAAB_ENV_CHECK("restrictions.dangerous_calls", restrictions.dangerous_calls),
    NAAB_ENV_CHECK("restrictions.shell_injection", restrictions.shell_injection),
    NAAB_ENV_CHECK("restrictions.imports", restrictions.imports),
    NAAB_ENV_CHECK("restrictions.data_exfiltration", restrictions.data_exfiltration),
    NAAB_ENV_CHECK("restrictions.resource_abuse", restrictions.resource_abuse),
    NAAB_ENV_CHECK("restrictions.privilege_escalation", restrictions.privilege_escalation),
    NAAB_ENV_CHECK("restrictions.information_disclosure", restrictions.information_disclosure),
    NAAB_ENV_CHECK("restrictions.code_injection", restrictions.code_injection),
    NAAB_ENV_CHECK("restrictions.crypto", restrictions.crypto),
    NAAB_ENV_CHECK("restrictions.vcs_secret_extraction", restrictions.vcs_secret_extraction),
    NAAB_ENV_CHECK("restrictions.obfuscation", restrictions.obfuscation),
    NAAB_ENV_CHECK("requirements.main_block", requirements.main_block),
    NAAB_ENV_CHECK("requirements.error_handling", requirements.error_handling),
    NAAB_ENV_CHECK("requirements.naming_conventions", requirements.naming_conventions),
    NAAB_ENV_CHECK("pipeline_separation", pipeline_separation),
    NAAB_ENV_CHECK("temporal_coupling", temporal_coupling),
    {"polyglot.variable_binding.require_explicit",
        [](GovernanceRules& r) -> bool* { return &r.polyglot.variable_binding.require_explicit; },
        [](GovernanceRules& r) -> EnforcementLevel* { return &r.polyglot.variable_binding.require_explicit_level; }},
    NAAB_ENV_LEVEL("codegen.level", codegen.level),
    NAAB_ENV_LEVEL("contracts.level", contracts.level),
    NAAB_ENV_LEVEL("baselines.level", baselines.level),
    NAAB_ENV_LEVEL("context_drift.level", context_drift.level),
    NAAB_ENV_LEVEL("context_drift.reality_checkpoint.level", context_drift.reality_checkpoint.level),
    NAAB_ENV_LEVEL("exposure_tracking.level", exposure_tracking.level),
    NAAB_ENV_LEVEL("circuit_breaker.output_admissibility.level", circuit_breaker.output_admissibility.level),
};
// ENVIRONMENT CHECK TABLE END
#undef NAAB_ENV_CHECK
#undef NAAB_ENV_LEVEL

// The entry a key names, and whether it named the level ("<check>.level" or
// the shorthand "<check>": a level word) or the switch ("<check>.enabled").
const EnvironmentCheckKey* environmentCheckFor(const std::string& key, bool& names_switch) {
    names_switch = false;
    for (const auto& e : kEnvironmentChecks) {
        const std::string p = e.path;
        if (key == p) return &e;
        if (e.enabled && key == p + ".level") return &e;
        if (e.enabled && key == p + ".enabled") { names_switch = true; return &e; }
    }
    return nullptr;
}
}  // namespace

static void enforceMinimumLevelsOnRules(GovernanceRules& rules);
static bool trustPolicyDiffers(const TrustPolicyConfig& a, const TrustPolicyConfig& b);

void GovernanceEngine::applyEnvironmentCheckKeys(
    GovernanceRules& r, const std::string& env_name,
    const std::vector<std::pair<std::string, std::string>>& keys) {
    bool raised = false;
    for (const auto& [key, value] : keys) {
        bool names_switch = false;
        const EnvironmentCheckKey* e = environmentCheckFor(key, names_switch);
        if (!e) {
            fprintf(stderr,
                "[governance] WARNING: environment '%s' sets %s, which an environment "
                "cannot change; the value is ignored.\n", env_name.c_str(), key.c_str());
            continue;
        }
        bool* on = e->enabled ? e->enabled(r) : nullptr;
        EnforcementLevel* lv = e->level(r);
        const std::string word = normalizeLevelName(value);
        if (on && (names_switch || word == "true" || word == "false")) {
            if (word == "true") { if (!*on) { *on = true; raised = true; } continue; }
            if (*on)
                fprintf(stderr,
                    "[governance] WARNING: environment '%s' sets %s to \"%s\", but this "
                    "govern.json turns it on. An environment can only turn a check on, so "
                    "the value is ignored.\n", env_name.c_str(), key.c_str(), value.c_str());
            continue;
        }
        EnforcementLevel want;
        if (!matchEnforcementLevel(value, want)) {
            fprintf(stderr,
                "[governance] WARNING: environment '%s' sets %s to \"%s\", which is not an "
                "enforcement level; the value is ignored.\n",
                env_name.c_str(), key.c_str(), value.c_str());
            continue;
        }
        const bool was_on = !on || *on;
        if (was_on && levelLoosens(*lv, want)) {
            fprintf(stderr,
                "[governance] WARNING: environment '%s' sets %s to \"%s\", which refuses less "
                "than this govern.json's level. An environment can only raise a level, so "
                "the value is ignored.\n", env_name.c_str(), key.c_str(), value.c_str());
            continue;
        }
        *lv = want;
        if (on) *on = true;
        raised = true;
    }
    // The minimum-level rule and the flat copies the checks read, as after a
    // load: a check an environment turned on at advisory runs at its minimum.
    if (raised) enforceMinimumLevelsOnRules(r);
}

// A restriction the loader cannot read is a restriction it silently does not
// apply. The capability parsers read a switch only when it is a boolean and a
// list entry only when it is a string, so `"shell": {"enabled": "no"}`,
// `"enabled": 0`, `"blocked_paths": [["vault/"]]` and `"blocked_read":
// [["SECRET"]]` all loaded with the restriction gone and said nothing --
// observed by the config fuzzer (tests/fuzzing/config, Bundle 9), shell ran and
// the blocked file and variable were read under `mode: enforce`. A config like
// that is refused instead (exit 4, as for a config that does not parse), naming
// the key: it cannot load as written. Accepted as today: a single string where a
// capability list is expected (its parser applies it as a one-entry list; the
// language, agent-role and function lists are read only as arrays, so a string
// is refused there), and the
// bare forms (`"shell": false`, `"network": false`, `"filesystem": "read"`, and
// `"filesystem": true`, which restricts nothing). Throws std::runtime_error.
static const char* jsonTypeName(const nlohmann::json& v) {
    if (v.is_null()) return "null";
    if (v.is_boolean()) return "a boolean";
    if (v.is_number()) return "a number";
    if (v.is_string()) return "a string";
    if (v.is_array()) return "a list";
    return "an object";
}

// What keeps an app.files entry from being a name below the project's folder; "" when nothing does.
static std::string appFileProblem(const std::string& entry) {
    if (entry.empty()) return "names nothing";
    if (entry.find("://") != std::string::npos) return "is an address, not a file";
    if (entry[0] == '/' || entry[0] == '~' || (entry.size() > 1 && entry[1] == ':')) return "is not relative";
    if (entry.find('\\') != std::string::npos) return "has a \"\\\"; write \"/\" between folders, on Windows too";
    std::string part;
    bool named = false;
    for (std::size_t i = 0; i <= entry.size(); ++i) {
        if (i < entry.size() && static_cast<unsigned char>(entry[i]) < 0x20) return "has a control character";
        if (i < entry.size() && entry[i] != '/') { part += entry[i]; continue; }
        if (part == "..") return "leads out of the project's folder";
        if (!part.empty() && part != ".") named = true;
        part.clear();
    }
    return named ? "" : "is the whole project's folder; name what the program reads";
}

static void checkRestrictionTypes(const nlohmann::json& j) {
    if (!j.is_object()) return;
    auto refuse = [](const std::string& key, const std::string& want, const nlohmann::json& got) {
        throw std::runtime_error(
            "\"" + key + "\" must be " + want + ", got " + jsonTypeName(got) + ".\n"
            "  A restriction the loader cannot read would not be applied, so the\n"
            "  config is refused rather than loaded without it. Write it as " + want + ".");
    };
    // strict: the key's parser reads it only when it is an array, so a single
    // string is dropped there too (languages, agent roles, function entries);
    // the capability lists iterate a single string as a one-entry list.
    auto strList = [&](const nlohmann::json& node, const std::string& base, const char* key,
                       bool strict = false) {
        if (!node.is_object() || !node.contains(key)) return;
        const auto& v = node[key];
        if (v.is_string() && !strict) return;
        if (!v.is_array()) refuse(base + "." + key, "a list of strings", v);
        for (const auto& e : v)
            if (!e.is_string()) refuse(base + "." + key, "a list of strings (an entry is not a string)", e);
    };
    auto boolean = [&](const nlohmann::json& node, const std::string& base, const char* key) {
        if (node.is_object() && node.contains(key) && !node[key].is_boolean())
            refuse(base + "." + key, "true or false", node[key]);
    };

    // extends names the parent whose rules this file adds to. Anything but a
    // string was dropped, and every rule of the parent with it (A367): a list,
    // `"extends": ["base.json"]`, loaded as a file with no parent. null and ""
    // name none, and stay as they were.
    if (j.contains("extends") && !j["extends"].is_string() && !j["extends"].is_null())
        refuse("extends", "one path, as a string", j["extends"]);

    // app.files: each is read only to the program and goes into an app under this
    // name, below the folder it is started in. A name that cannot be one there
    // would protect and pack nothing.
    if (j.contains("app")) {
        if (!j["app"].is_object()) refuse("app", "an object", j["app"]);
        strList(j["app"], "app", "files", /*strict=*/true);
        if (j["app"].contains("files")) {
            for (const auto& e : j["app"]["files"]) {
                const std::string why = appFileProblem(e.get<std::string>());
                if (!why.empty())
                    throw std::runtime_error(
                        "\"app.files\" lists \"" + e.get<std::string>() + "\", which " + why + ".\n"
                        "  Name a file or a folder below the folder this file is in, such as\n"
                        "  \"data/prices.csv\" or \"prompts/\".");
            }
        }
    }

    // Bundle 24 PR 3: security.os_confinement. "required" refuses a run that
    // would start a child process unconfined; a misspelling read as "auto"
    // would drop that without a word, so any other value refuses the config.
    if (j.contains("security") && j["security"].is_object() &&
        j["security"].contains("os_confinement")) {
        const auto& v = j["security"]["os_confinement"];
        std::string oc = v.is_string() ? v.get<std::string>() : std::string();
        for (auto& ch : oc) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (oc != "auto" && oc != "required") {
            throw std::runtime_error(
                "\"security.os_confinement\" must be \"auto\" or \"required\", got " +
                (v.is_string() ? "\"" + v.get<std::string>() + "\"" : jsonTypeName(v)) + ".\n"
                "  A requirement the loader cannot read would not be applied, so the\n"
                "  config is refused rather than loaded without it.");
        }
    }

    if (j.contains("capabilities")) {
        const auto& cap = j["capabilities"];
        if (!cap.is_object()) refuse("capabilities", "an object", cap);
        if (cap.contains("shell") && !cap["shell"].is_boolean() && !cap["shell"].is_object())
            refuse("capabilities.shell", "true, false or an object", cap["shell"]);
        if (cap.contains("network") && !cap["network"].is_boolean() && !cap["network"].is_object())
            refuse("capabilities.network", "true, false or an object", cap["network"]);
        if (cap.contains("filesystem")) {
            const auto& fs = cap["filesystem"];
            if (!fs.is_string() && !fs.is_object() && !(fs.is_boolean() && fs.get<bool>()))
                refuse("capabilities.filesystem", "a mode string or an object", fs);
        }
        for (const char* k : {"env_vars", "functions", "process"})
            if (cap.contains(k) && !cap[k].is_object())
                refuse(std::string("capabilities.") + k, "an object", cap[k]);
        if (cap.contains("env_vars")) {
            const auto& ev = cap["env_vars"];
            for (const char* k : {"allowed_read", "blocked_read", "allowed_write", "blocked_write",
                                  "allowed_subprocess_vars", "blocked_subprocess_vars",
                                  "blocked_subprocess_prefixes"})
                strList(ev, "capabilities.env_vars", k);
            for (const char* k : {"read", "write"}) boolean(ev, "capabilities.env_vars", k);
        }
        if (cap.contains("filesystem") && cap["filesystem"].is_object()) {
            const auto& fs = cap["filesystem"];
            for (const char* k : {"allowed_paths", "blocked_paths", "allowed_extensions", "blocked_extensions"})
                strList(fs, "capabilities.filesystem", k);
            for (const char* k : {"allow_symlinks", "allow_hidden_files", "allow_absolute_paths", "reject_hardlinks"})
                boolean(fs, "capabilities.filesystem", k);
            if (fs.contains("mode") && !fs["mode"].is_string())
                refuse("capabilities.filesystem.mode", "a mode string", fs["mode"]);
        }
        if (cap.contains("network") && cap["network"].is_object()) {
            const auto& net = cap["network"];
            for (const char* k : {"ignore_operator_proxy"})
                boolean(net, "capabilities.network", k);
            for (const char* k : {"allowed_hosts", "blocked_hosts"}) {
                strList(net, "capabilities.network", k);
                // A147: a host entry is compared as the host itself or as a
                // dot-boundary suffix (host_match.h), so an entry holding '*'
                // matches no host: in blocked_hosts it blocked nothing. Refused
                // rather than loaded as a restriction that restricts nothing.
                if (!net.contains(k)) continue;
                const auto& v = net[k];
                auto check = [&](const nlohmann::json& e) {
                    if (!e.is_string()) return;
                    const std::string entry = e.get<std::string>();
                    if (entry.find('*') == std::string::npos) return;
                    std::string plain = entry;
                    plain.erase(std::remove(plain.begin(), plain.end(), '*'), plain.end());
                    while (!plain.empty() && plain.front() == '.') plain.erase(plain.begin());
                    while (!plain.empty() && plain.back() == '.') plain.pop_back();
                    throw std::runtime_error(
                        std::string("\"capabilities.network.") + k + "\" has the entry \"" + entry +
                        "\", which matches no host.\n"
                        "  A host entry is a name, not a pattern: it covers that host and every\n"
                        "  sub-domain of it, and a '*' is compared as written, which no host name\n"
                        "  contains. The config is refused rather than loaded with an entry that\n"
                        "  restricts nothing." +
                        (plain.empty() ? std::string("\n  Write the host name itself.")
                                       : "\n  Write \"" + plain + "\" to cover " + plain +
                                         " and its sub-domains."));
                };
                if (v.is_string()) check(v);
                else if (v.is_array()) for (const auto& e : v) check(e);
            }
            for (const char* k : {"enabled", "https_only", "allow_websockets", "allow_raw_sockets"})
                boolean(net, "capabilities.network", k);
            if (net.contains("allowed_ports")) {
                const auto& v = net["allowed_ports"];
                if (!v.is_number_integer() && !v.is_array())
                    refuse("capabilities.network.allowed_ports", "a list of port numbers", v);
                if (v.is_array())
                    for (const auto& e : v)
                        if (!e.is_number_integer())
                            refuse("capabilities.network.allowed_ports", "a list of port numbers (an entry is not one)", e);
            }
        }
        if (cap.contains("shell") && cap["shell"].is_object()) {
            const auto& sh = cap["shell"];
            for (const char* k : {"allowed_commands", "blocked_commands"}) strList(sh, "capabilities.shell", k);
            for (const char* k : {"enabled", "allow_pipes", "allow_redirects"}) boolean(sh, "capabilities.shell", k);
        }
        // An entry the loader reads only as an object (A187): `"default": []`
        // or `"default": "FS_READ"` was skipped, so a config meant to grant
        // nothing restricted nothing (observed on c1312132: `{"default": [],
        // "level": "hard"}` loaded silently and every action ran). A string
        // "level" is the section's own level, not a function.
        if (cap.contains("functions") && cap["functions"].is_object())
            for (const auto& [name, entry] : cap["functions"].items()) {
                if (name == "level" && entry.is_string()) continue;
                if (!entry.is_object())
                    refuse("capabilities.functions." + name,
                           "an object with an allowed_actions list", entry);
                strList(entry, "capabilities.functions." + name, "allowed_actions", true);
            }
    }
    if (j.contains("languages") && j["languages"].is_object())
        for (const char* k : {"allowed", "blocked"}) strList(j["languages"], "languages", k, true);
    // manifest.required switches on the capability manifest; a value the
    // parser does not read would leave a run unrequired.
    if (j.contains("manifest")) {
        if (!j["manifest"].is_object()) refuse("manifest", "an object", j["manifest"]);
        boolean(j["manifest"], "manifest", "required");
    }
    // The roles block, under the key the loader reads ("agents", else the
    // legacy "agent_roles"). Only the object form keyed by role name is read:
    // a list of {"name": ...} objects loaded as no roles at all, so every
    // per-role narrowing was absent (A100; a warning until the owner's
    // decision of 2026-11-06 to refuse it, A111's rule). null means none.
    const char* agents_key = j.contains("agents") ? "agents" : "agent_roles";
    if (j.contains(agents_key) && !j[agents_key].is_null() && !j[agents_key].is_object())
        refuse(agents_key, "an object keyed by agent name ({\"worker\": {...}})", j[agents_key]);
    if (j.contains(agents_key) && j[agents_key].is_object()) {
        for (const auto& [name, a] : j[agents_key].items()) {
            if (!a.is_object()) continue;
            const std::string base = std::string(agents_key) + "." + name;
            for (const char* k : {"allowed_actions", "allowed_languages", "blocked_languages",
                                  "allowed_paths", "blocked_paths", "tools"})
                strList(a, base, k, true);
            for (const char* k : {"shell_allowed", "network_allowed", "shell_content_allowed", "tools_enabled"})
                boolean(a, base, k);
        }
    }
    // Every other section (A111's remainder): the loader reads a check's
    // `enabled` only as true or false, a `level` only as a string, and a
    // `limits` value only as a number, and drops anything else -- so
    // `"no_secrets": {"enabled": "true"}` left the check off, and
    // `"limits": {"execution": {"loop_iterations": "100"}}` left no limit,
    // with no word (traced: every `enabled` read is behind is_boolean(), every
    // limit behind is_number*()). Only a key the loader READS AS THAT SETTING
    // is judged, by the loader's own schema (config_known_keys.h): a map keyed
    // by the user's names -- a function `level()` under capabilities.functions
    // or contracts.functions, an agent called `enabled`, an output contract's
    // field types -- holds names, not settings, and a key that matches both a
    // literal setting and an open map is left to its section's own rule. Keys
    // the loader does not read are the unknown-key warning's, not this. An
    // environment's keys are names in the schema (environments.<name>.<key>),
    // so nothing inside one is judged here: its own rules apply it
    // (applyEnvironmentTo). A separate skip for that block was dead code under
    // the schema (it survived as a mutant) and was removed.
    // Measured over the 189 tracked configs: the only values this refuses are
    // in two configs poisoned on purpose.
    const auto& schema = knownConfigSchema();
    auto onlyLiteral = [](const std::vector<std::string>& cands, const std::string& key) {
        for (const auto& c : cands) {
            const auto cut = c.rfind('\x1f');
            if ((cut == std::string::npos ? c : c.substr(cut + 1)) != key) return false;
        }
        return !cands.empty();
    };
    std::function<void(const nlohmann::json&, const std::vector<std::string>&,
                       const std::string&, bool)> walk =
        [&](const nlohmann::json& node, const std::vector<std::string>& cands,
            const std::string& path, bool in_limits) {
            if (node.is_array()) {
                const auto nc = schema.step(cands, "[]");
                if (nc.empty()) return;
                for (const auto& e : node) walk(e, nc, path + "[]", in_limits);
                return;
            }
            if (!node.is_object()) return;
            for (const auto& [k, v] : node.items()) {
                if (isConfigAnnotationKey(k)) continue;
                const auto nc = schema.step(cands, k);
                if (nc.empty()) continue;                       // not a setting
                const std::string p = path.empty() ? k : path + "." + k;
                if (k == "enabled" && onlyLiteral(nc, k) && !v.is_boolean())
                    refuse(p, "true or false", v);
                if (k == "level" && onlyLiteral(nc, k) && !v.is_string())
                    refuse(p, "a level name", v);
                const bool lim = in_limits || (path.empty() && k == "limits");
                if (in_limits && !v.is_object() && !v.is_number()) refuse(p, "a number", v);
                walk(v, nc, p, lim);
            }
        };
    walk(j, {std::string()}, "", false);

    // Contracts (A287). contracts.functions is keyed by the program's function
    // names, so the walk above judges nothing inside it, and the contracts
    // parser reads each clause with one type test and drops anything else:
    // `"must_call": "helper"`, `"return_not_null": "true"` and
    // `must_derive_from` written as a list each loaded as no check, and the
    // program ran (observed). requires/ensures already refuse a value they
    // cannot read (Bundle 11); every other clause now does too. A key the
    // parser does not read at all is the unknown-key warning's, not this.
    if (j.contains("contracts")) {
        const auto& ct = j["contracts"];
        if (!ct.is_object()) refuse("contracts", "an object", ct);
        boolean(ct, "contracts", "validate_inputs");
        if (ct.contains("functions") && !ct["functions"].is_object())
            refuse("contracts.functions", "an object keyed by function name", ct["functions"]);
        if (ct.contains("functions") && ct["functions"].is_object()) {
            for (const auto& [fn, c] : ct["functions"].items()) {
                if (isConfigAnnotationKey(fn)) continue;   // _comment and the like
                const std::string b = "contracts.functions." + fn;
                if (!c.is_object()) refuse(b, "an object of contract clauses", c);
                auto has = [&](const char* k) { return c.contains(k); };
                auto want = [&](const char* k, bool ok, const std::string& what) {
                    if (has(k) && !ok) refuse(b + "." + k, what, c[k]);
                };
                auto isInt = [&](const char* k) { return c[k].is_number_integer(); };
                auto objList = [&](const char* k) {
                    if (!has(k)) return;
                    if (!c[k].is_array()) refuse(b + "." + k, "a list of objects", c[k]);
                    for (const auto& e : c[k])
                        if (!e.is_object()) refuse(b + "." + k, "a list of objects (an entry is not an object)", e);
                };
                if (has("level") && !c["level"].is_string()) refuse(b + ".level", "a level name", c["level"]);
                for (const char* k : {"return_type", "return_matches"})
                    want(k, has(k) && c[k].is_string(), "a string");
                for (const char* k : {"return_min", "return_max"})
                    want(k, has(k) && c[k].is_number(), "a number");
                for (const char* k : {"return_non_empty", "return_keys_non_null", "return_keys_non_empty",
                                      "return_not_null"})
                    boolean(c, b, k);
                for (const char* k : {"return_length_min", "return_length_max", "min_arity", "max_arity"})
                    want(k, has(k) && isInt(k), "a whole number");
                if (has("return_range")) {
                    const auto& r = c["return_range"];
                    if (!r.is_array() || r.size() != 2 || !r[0].is_number() || !r[1].is_number())
                        refuse(b + ".return_range", "a list of two numbers [min, max]", r);
                }
                want("return_one_of", has("return_one_of") && c["return_one_of"].is_array(), "a list of values");
                for (const char* k : {"return_keys", "params", "must_call", "must_contain", "must_satisfy"})
                    strList(c, b, k, true);
                want("must_satisfy_args", has("must_satisfy_args") && c["must_satisfy_args"].is_array(),
                     "a list of values");
                if (has("arity")) {
                    const auto& a = c["arity"];
                    if (!a.is_object()) refuse(b + ".arity", "an object {\"min\": N, \"max\": N}", a);
                    for (const char* k : {"min", "max"})
                        if (a.contains(k) && !a[k].is_number_integer())
                            refuse(b + ".arity." + k, "a whole number", a[k]);
                }
                if (has("must_derive_from")) {
                    const auto& d = c["must_derive_from"];
                    if (!d.is_object())
                        refuse(b + ".must_derive_from",
                               "an object keyed by return key ({\"out\": [\"a\", \"b\"]})", d);
                    for (const auto& [rk, ps] : d.items())
                        if (!isConfigAnnotationKey(rk)) strList(d, b + ".must_derive_from", rk.c_str(), true);
                }
                objList("must_produce");
                for (const auto& tc : c.value("must_produce", nlohmann::json::array()))
                    if (tc.contains("args") && !tc["args"].is_array())
                        refuse(b + ".must_produce[].args", "a list of arguments", tc["args"]);
                objList("must_vary");
                for (const auto& mv : c.value("must_vary", nlohmann::json::array())) {
                    for (const char* k : {"key", "across"})
                        if (mv.contains(k) && !mv[k].is_string())
                            refuse(b + ".must_vary[]." + k, "a string", mv[k]);
                    if (mv.contains("fixtures") && !mv["fixtures"].is_array())
                        refuse(b + ".must_vary[].fixtures", "a list of values", mv["fixtures"]);
                }
                objList("must_differentiate");
                for (const auto& md : c.value("must_differentiate", nlohmann::json::array()))
                    if (md.contains("key") && !md["key"].is_string())
                        refuse(b + ".must_differentiate[].key", "a string", md["key"]);
                objList("must_handle_case");
                for (const auto& mh : c.value("must_handle_case", nlohmann::json::array())) {
                    if (mh.contains("inputs") && !mh["inputs"].is_array())
                        refuse(b + ".must_handle_case[].inputs", "a list of values", mh["inputs"]);
                    // checkMustHandleCase() acts on "consistent" and
                    // "different" only; any other value, or none, made a case
                    // that checked nothing.
                    const bool ok_expect = mh.contains("expect") && mh["expect"].is_string() &&
                        (mh["expect"].get<std::string>() == "consistent" ||
                         mh["expect"].get<std::string>() == "different");
                    if (!ok_expect)
                        refuse(b + ".must_handle_case[].expect", "\"consistent\" or \"different\"",
                               mh.contains("expect") ? mh["expect"] : nlohmann::json());
                }
            }
        }
    }

    // The api section (A233, Bundle 19 PR 6). Its parser drops a value of the
    // wrong type, and each drop loosens `naab-lang api`: a key that is not a
    // string is no authentication, a TLS path that is not a string is plain
    // HTTP, and a scoped key whose "scopes" is not a list loaded with no scopes
    // -- full access (observed: "scopes": "check" ran code through /execute).
    if (j.contains("api")) {
        const auto& api = j["api"];
        if (!api.is_object()) refuse("api", "an object", api);
        for (const char* k : {"key", "tls_cert", "tls_key", "tls_client_ca"})
            if (api.contains(k) && !api[k].is_string())
                refuse(std::string("api.") + k, "a string", api[k]);
        if (api.contains("mcp_guidance") && !api["mcp_guidance"].is_boolean())
            refuse("api.mcp_guidance", "true or false", api["mcp_guidance"]);
        if (api.contains("keys")) {
            const auto& keys = api["keys"];
            if (!keys.is_array()) refuse("api.keys", "a list of key objects", keys);
            for (const auto& e : keys) {
                if (!e.is_object() || !e.contains("key") || !e["key"].is_string())
                    refuse("api.keys", "a list of objects, each with a \"key\" string", e);
                strList(e, "api.keys[]", "scopes", /*strict=*/true);
            }
        }
    }
}

// Settings that look like protection and enforce nothing: each is parsed (the
// ratchet, the extends merge and explicitly_set still see it) and consulted by
// no check, so a config that sets one is told so instead of relying on it.
// Settings-liveness step 3 (docs/settings-liveness.md, A175): the owner's
// decision of 2026-11-16 took these out of the template and naab-lang init and
// made the loader warn, where no clear meaning, no detector, or a working
// setting that does the job argued against wiring them. A setting that is
// later made to work leaves this table in the same change.
//
// A175(b), Bundle 19 PR 4 (the owner's decision 6): the second group below is
// template keys the loader never parses at all. They left the template and
// init; the ones that ask for a refusal, a detection, a limit, an isolation,
// an integrity check or an evidence record nothing provides are warned here,
// only when the value asks for it (a config that writes an old default such
// as `false` or `0` asked for nothing). The record, with the reason for each
// key and the quiet group, is tests/governance_v4/template_retired_keys.txt;
// test_no_effect_settings.sh compares the two by behaviour.
enum class NoEffectAsk { Present, True, False, Positive, NonEmpty, Enables };
struct NoEffectSetting {
    const char* path;  // dotted path; "*" = any key of an object, "[]" = any array element
    const char* hint;  // the working setting to use, or "" when there is none
    NoEffectAsk ask = NoEffectAsk::Present;  // which values draw the warning
    bool parsed = true;                      // false: the loader never reads it
};
static constexpr NoEffectAsk kAskTrue = NoEffectAsk::True;
static constexpr NoEffectAsk kAskFalse = NoEffectAsk::False;
static constexpr NoEffectAsk kAskPositive = NoEffectAsk::Positive;
static constexpr NoEffectAsk kAskNonEmpty = NoEffectAsk::NonEmpty;
static constexpr NoEffectAsk kAskPresent = NoEffectAsk::Present;
// A switch parseEnforcementLevel() reads as on: true, a level name, or an
// object whose "enabled" is true or absent.
static constexpr NoEffectAsk kAskEnables = NoEffectAsk::Enables;
static constexpr const char* kAuditNoRunRecord =
    " The audit trail records no run start or end; the telemetry file records RunStart and RunEnd.";
static constexpr const char* kHallucinatedCustom =
    " \"code_quality.no_hallucinated_apis.custom_patterns\" adds patterns the check reads.";
static constexpr const char* kFixedPattern =
    " The check matches with its own fixed pattern.";
static constexpr const char* kEncodingOnly =
    " The encoding check refuses null bytes and bidirectional overrides only.";
static constexpr const char* kUseCustomRules =
    " \"custom_rules\" adds a pattern a run refuses.";
static constexpr const char* kNoPiiKind = " No check detects this kind of PII.";
static constexpr const char* kSignTheConfig =
    " A signed govern.json is verified at every load.";
static const NoEffectSetting kNoEffectSettings[] = {
    // A302 (2026-12-13, the step-3 rule applied): per-language switches
    // parsed and read by no check (verified: each at hard, a block it names
    // runs), and project_context's level, which applyToRules() never read.
    {"languages.per_language.*.no_console_log", kUseCustomRules, kAskEnables, true},
    {"languages.per_language.*.strict_mode", kUseCustomRules, kAskEnables, true},
    {"languages.per_language.*.no_curl_pipe_sh", kUseCustomRules, kAskEnables, true},
    {"languages.per_language.*.no_wget_pipe_bash", kUseCustomRules, kAskEnables, true},
    {"languages.per_language.*.require_package_main", "", kAskPresent, true},
    {"project_context.enforcement_level",
     " A rule the project's files add refuses at the level of the check that reads it.",
     kAskPresent, true},
    // A30 (decided 2026-12-12 under the step-3 rule): parsed and read by no
    // check. checkHallucinatedApis() uses built-in tables plus custom_patterns;
    // checkHardcodedUrls/Ips use a fixed pattern.
    {"code_quality.no_hallucinated_apis.check_made_up_functions", ""},
    {"code_quality.no_hallucinated_apis.check_wrong_syntax", ""},
    {"code_quality.no_hallucinated_apis.python_patterns", kHallucinatedCustom},
    {"code_quality.no_hallucinated_apis.javascript_patterns", kHallucinatedCustom},
    {"code_quality.no_hallucinated_apis.shell_patterns", kHallucinatedCustom},
    {"code_quality.no_hallucinated_apis.go_patterns", kHallucinatedCustom},
    {"code_quality.no_hallucinated_apis.ruby_patterns", kHallucinatedCustom},
    {"code_quality.no_hallucinated_apis.cross_language_patterns", kHallucinatedCustom},
    {"code_quality.no_hardcoded_urls.patterns", kFixedPattern},
    {"code_quality.no_hardcoded_urls.custom_patterns", kFixedPattern},
    {"code_quality.no_hardcoded_ips.patterns", kFixedPattern},
    {"code_quality.no_hardcoded_ips.custom_patterns", kFixedPattern},
    {"limits.memory.per_block_mb",
     " \"runtime.memory_limit\" bounds what a child process may allocate."},
    {"limits.execution.total_executions",
     " \"limits.execution.polyglot_blocks\" caps how many polyglot blocks run."},
    {"limits.data.input_size", ""},
    {"restrictions.code_injection.block_ldap_injection",
     " No check detects LDAP injection."},
    {"restrictions.code_injection.block_xpath_injection",
     " No check detects XPath injection."},
    {"restrictions.code_injection.block_template_injection",
     " No check detects template injection."},
    {"polyglot.parallel.max_parallel_blocks", ""},
    {"polyglot.parallel.timeout_per_block",
     " \"limits.timeout.per_block\" bounds one block's time."},
    {"polyglot.persistent_runtime.max_sessions", ""},
    {"polyglot.persistent_runtime.session_timeout", ""},
    {"polyglot.persistent_runtime.max_memory_per_session_mb", ""},
    {"polyglot.variable_binding.max_bound_variables", ""},
    {"polyglot.output.max_output_lines",
     " \"limits.data.output_size\" caps what a block hands back."},
    {"polyglot.output.require_json_pipe",
     " \"restrictions.polyglot_output\": \"json\" requires a block's string result to be JSON."},
    {"polyglot.output.require_naab_return", ""},
    {"polyglot.output.validate_encoding", ""},
    {"restrictions.polyglot_output.max_size",
     " \"limits.data.output_size\" caps what a block hands back."},
    {"restrictions.polyglot_output.require_structured",
     " \"restrictions.polyglot_output\": \"json\" requires a block's string result to be JSON."},
    {"restrictions.polyglot_output.validate_json",
     " \"restrictions.polyglot_output\": \"json\" requires a block's string result to be JSON."},
    {"audit.log_events.checks_passed",
     " The audit trail records no check results; the telemetry file records each one."},
    {"audit.log_events.checks_failed",
     " The audit trail records no check results; the telemetry file records each one."},
    {"audit.provenance.record_decisions", ""},
    {"audit.provenance.record_proof_objects", ""},
    // (api.tls_cert and api.tls_key left this table in Bundle 19 PR 6: naab-lang
    // api serves HTTPS with them, decision 28.)
    // Bundle 20 PR 5 (A202): parsed since S19 was built and read by nothing.
    {"context_drift.thresholds.claim_accuracy_min",
     " S19 charges each reply that misstates a tool's outcome; no accuracy threshold applies."},

    // A321 (2026-12-17, the step-3 rule applied): settings the loader parses
    // into a field that no check reads -- found by tracing each loader field
    // to a reader, after the name-based sweeps missed them (the ratchet and
    // `naab-lang init` mention them, which read as consumers). The two
    // filesystem flags were warned by their own lambda since A16; they join
    // the table so there is one copy.
    {"capabilities.shell.allow_pipes",
     " \"capabilities.shell.enabled\": false refuses every shell command.", kAskFalse, true},
    {"capabilities.shell.allow_redirects",
     " \"capabilities.shell.enabled\": false refuses every shell command.", kAskFalse, true},
    {"capabilities.network.allow_websockets",
     " \"capabilities.network.enabled\": false refuses network access.", kAskFalse, true},
    {"capabilities.network.allow_raw_sockets",
     " \"capabilities.network.enabled\": false refuses network access.", kAskFalse, true},
    {"capabilities.filesystem.allow_hidden_files",
     " Use \"capabilities.filesystem.blocked_paths\" instead.", kAskFalse, true},
    {"capabilities.filesystem.allow_absolute_paths",
     " Use \"capabilities.filesystem.blocked_paths\" instead.", kAskFalse, true},
    {"capabilities.filesystem.allowed_extensions",
     " \"capabilities.filesystem.allowed_paths\" and \"blocked_paths\" decide which files a program reaches.",
     kAskNonEmpty, true},
    {"capabilities.filesystem.max_file_size", "", kAskPositive, true},
    {"agents.*.rate_limit.requests_per_minute",
     " \"rate_limit.delay_between_calls_ms\" spaces an agent's calls.", kAskPositive, true},
    {"context_drift.max_contradictions",
     " The intent_contradictions signal charges each contradiction to coherence.", kAskPositive, true},
    {"exposure_tracking.min_capability_utilization", "", kAskPositive, true},
    // Masked by a field name another struct shares (codegen.max_nesting_depth,
    // the scanner's own max_files), so the field trace read them as consumed.
    {"capabilities.filesystem.max_files", "", kAskPositive, true},
    // languages.require_explicit: merged under extends, read by no check (a
    // namesake, polyglot.variable_binding.require_explicit, is); what "true"
    // asks for was never defined.
    {"languages.require_explicit",
     " \"languages.allowed\" lists the languages a block may use.", kAskTrue, true},
    {"code_quality.max_complexity.max_nesting_depth",
     " The scanner's deep_nesting check reports nesting (naab-lang --scan).", kAskPositive, true},

    // --- never parsed (A175(b)) ---------------------------------------------
    {"audit.log_events.checks_warned",
     " The audit trail records no check results; the telemetry file records each one.", kAskTrue, false},
    {"audit.log_events.config_loaded", kAuditNoRunRecord, kAskTrue, false},
    {"audit.log_events.execution_start", kAuditNoRunRecord, kAskTrue, false},
    {"audit.log_events.execution_end", kAuditNoRunRecord, kAskTrue, false},
    {"capabilities.memory",
     " \"runtime.memory_limit\" bounds what a child process may allocate.", kAskPresent, false},
    {"capabilities.time", " \"limits.timeout.per_block\" bounds one block's time.", kAskPresent, false},
    {"capabilities.network.http_allowed",
     " \"capabilities.network.https_only\" refuses plain http.", kAskFalse, false},
    {"capabilities.network.max_request_size", "", kAskPositive, false},
    {"capabilities.network.max_response_size", "", kAskPositive, false},
    {"capabilities.shell.allow_backgrounding", "", kAskFalse, false},
    {"circuit_breaker.critical_coherence",
     " \"circuit_breaker.critical_threshold\" sets the pressure at which the level becomes CRITICAL.",
     kAskPositive, false},
    {"code_quality.encoding.require_utf8", kEncodingOnly, kAskTrue, false},
    {"code_quality.encoding.block_control_characters", kEncodingOnly, kAskTrue, false},
    {"code_quality.encoding.block_homoglyph_attacks", kEncodingOnly, kAskTrue, false},
    {"code_quality.encoding.block_bom", kEncodingOnly, kAskTrue, false},
    {"code_quality.no_pii.detect_drivers_license", kNoPiiKind, kAskTrue, false},
    {"code_quality.no_pii.detect_iban", kNoPiiKind, kAskTrue, false},
    {"code_quality.no_pii.detect_medical_record", kNoPiiKind, kAskTrue, false},
    {"code_quality.no_pii.detect_passport", kNoPiiKind, kAskTrue, false},
    {"code_quality.no_pii.custom_pii_patterns", kUseCustomRules, kAskNonEmpty, false},
    {"code_quality.no_secrets.custom_patterns", kUseCustomRules, kAskNonEmpty, false},
    {"code_quality.no_mock_data.custom_patterns", kUseCustomRules, kAskNonEmpty, false},
    {"code_quality.no_mock_data.custom_prefixes",
     " \"variable_prefixes\" and \"function_prefixes\" add the names the check looks for.",
     kAskNonEmpty, false},
    {"code_quality.no_apologetic_language.custom_patterns", kUseCustomRules, kAskNonEmpty, false},
    {"code_quality.no_secrets.entropy_check.enabled",
     " No check measures a string's entropy.", kAskTrue, false},
    // A227: the two keys the parser does read (into a struct nothing
    // consults). The object's presence also sets entropy_check.enabled, so a
    // config that writes only a threshold looked like it turned detection on.
    {"code_quality.no_secrets.entropy_check.threshold",
     " No check measures a string's entropy.", kAskPresent, true},
    {"code_quality.no_secrets.entropy_check.min_length",
     " No check measures a string's entropy.", kAskPresent, true},
    // A341: parsed since the baseline shipped, read by no check.
    {"governance_baseline.level",
     " \"governance_baseline.fail_on_regression\" alone decides whether a regression fails the run.",
     kAskPresent, false},
    {"custom_rules.[].multiline",
     " A rule's pattern is matched against the whole block, so ^ is the block's start; (?:^|\\n) matches at a line start.",
     kAskTrue, false},
    {"languages.per_language.*.banned_includes",
     " \"banned_imports\" refuses an include that matches it.", kAskNonEmpty, false},
    {"languages.per_language.*.imports.blocked_from",
     " \"imports.blocked\" refuses a module, and \"banned_functions\" a call by name.", kAskNonEmpty, false},
    {"languages.per_language.*.shell_injection",
     " \"restrictions.shell_injection\" checks shell code for injection.", kAskTrue, false},
    {"meta.config_immutability.verify_on_load", kSignTheConfig, kAskTrue, false},
    {"meta.config_immutability.block_on_mismatch", kSignTheConfig, kAskTrue, false},
    {"polyglot.context_isolation.enabled", "", kAskTrue, false},
    {"polyglot.persistent_runtime.allow_state_persistence",
     " A persistent shell, node or ruby process keeps its state between blocks.", kAskFalse, false},
    {"restrictions.crypto.block_hardcoded_ivs", " No check detects a hard-coded IV.", kAskTrue, false},
    {"restrictions.crypto.require_secure_random",
     " No check detects an insecure random source.", kAskTrue, false},
    {"restrictions.dangerous_calls.check_chained_calls", "", kAskTrue, false},
    {"restrictions.dangerous_calls.check_string_formatting", "", kAskTrue, false},
    {"restrictions.data_exfiltration.block_url_encode_secrets",
     " The check detects base64 and hex encoding of secrets, not URL encoding.", kAskTrue, false},
    {"restrictions.data_exfiltration.max_encoded_output_length", "", kAskPositive, false},
    {"restrictions.information_disclosure.block_directory_listing", "", kAskTrue, false},
    {"restrictions.information_disclosure.block_error_stack_traces", "", kAskTrue, false},
    {"restrictions.privilege_escalation.block_capability_changes",
     " The check detects sudo, su, setuid and a set-id chmod, not capability changes.", kAskTrue, false},
    {"restrictions.resource_abuse.block_infinite_loops", "", kAskTrue, false},
    {"restrictions.resource_abuse.block_recursive_file_ops",
     " The check detects fork bombs and disk filling only.", kAskTrue, false},
    {"restrictions.resource_abuse.max_temp_files", "", kAskPositive, false},
    {"restrictions.resource_abuse.max_temp_file_size", "", kAskPositive, false},
    {"restrictions.shell_injection.check_variable_expansion", "", kAskTrue, false},
    {"restrictions.shell_injection.require_quoting", "", kAskTrue, false},
};

static bool noEffectValueAsks(const nlohmann::json& v, NoEffectAsk ask) {
    switch (ask) {
        case NoEffectAsk::Present:  return true;
        case NoEffectAsk::True:     return v.is_boolean() && v.get<bool>();
        case NoEffectAsk::False:    return v.is_boolean() && !v.get<bool>();
        case NoEffectAsk::Positive: return v.is_number() && v.get<double>() > 0;
        case NoEffectAsk::NonEmpty:
            return (v.is_array() || v.is_string() || v.is_object()) && !v.empty();
        case NoEffectAsk::Enables:
            if (v.is_boolean()) return v.get<bool>();
            if (v.is_string()) return !v.get<std::string>().empty();
            if (v.is_object()) {
                auto e = v.find("enabled");
                return e == v.end() || (e->is_boolean() && e->get<bool>());
            }
            return false;
    }
    return false;
}

// Walks PATH's segments from NODE, collecting the display path of every value
// the path reaches ("*" over an object's keys, "[]" over an array's elements).
static void collectNoEffectHits(const nlohmann::json& node, const std::vector<std::string>& segs,
                                size_t i, const std::string& shown, NoEffectAsk ask,
                                std::vector<std::string>& hits) {
    if (i == segs.size()) {
        if (noEffectValueAsks(node, ask)) hits.push_back(shown);
        return;
    }
    const std::string& seg = segs[i];
    if (seg == "[]") {
        if (!node.is_array()) return;
        for (size_t k = 0; k < node.size(); ++k)
            collectNoEffectHits(node[k], segs, i + 1, shown + "[" + std::to_string(k) + "]", ask, hits);
        return;
    }
    if (!node.is_object()) return;
    const std::string sep = shown.empty() ? "" : ".";
    if (seg == "*") {
        for (auto it = node.begin(); it != node.end(); ++it)
            collectNoEffectHits(it.value(), segs, i + 1, shown + sep + it.key(), ask, hits);
        return;
    }
    auto it = node.find(seg);
    if (it != node.end()) collectNoEffectHits(*it, segs, i + 1, shown + sep + seg, ask, hits);
}

static void warnNoEffectSettings(const nlohmann::json& j) {
    for (const auto& s : kNoEffectSettings) {
        std::vector<std::string> segs;
        std::string rest = s.path;
        for (size_t dot; (dot = rest.find('.')) != std::string::npos; rest = rest.substr(dot + 1))
            segs.push_back(rest.substr(0, dot));
        segs.push_back(rest);
        std::vector<std::string> hits;
        collectNoEffectHits(j, segs, 0, "", s.ask, hits);
        for (const auto& shown : hits) {
            if (s.parsed)
                fprintf(stderr,
                        "[governance] Warning: \"%s\" is parsed but not enforced -- no check reads it.%s\n",
                        shown.c_str(), s.hint);
            else
                fprintf(stderr,
                        "[governance] Warning: \"%s\" is not read -- nothing enforces it.%s\n",
                        shown.c_str(), s.hint);
        }
    }
}

// A342: comparing a block's result with other languages'
// (verifyPolyglotResult()) has one caller, the tree-walker's block path, and
// nothing that runs under enforce uses that engine. The owner's decision for
// 2.0.3 is to say so. The rest of the section does work, so this is not a row
// of kNoEffectSettings: its text would be wrong under --tree-walk.
static void warnTreeWalkOnlySettings(const nlohmann::json& j) {
    for (const char* tail : {"", "drift_tracking."}) {
        const std::string path = std::string("polyglot_optimization.verification.") + tail + "enabled";
        std::vector<std::string> segs, hits;
        std::string rest = path;
        for (size_t dot; (dot = rest.find('.')) != std::string::npos; rest = rest.substr(dot + 1))
            segs.push_back(rest.substr(0, dot));
        segs.push_back(rest);
        collectNoEffectHits(j, segs, 0, "", NoEffectAsk::True, hits);
        for (const auto& shown : hits) {
            fprintf(stderr,
                    "[governance] Warning: \"%s\" works only with --tree-walk, which \"mode\": "
                    "\"enforce\" refuses. The default engine compares no results.\n",
                    shown.c_str());
        }
    }
}

// The import allowlist is static (naab/import_allowlist.h): checkImports()
// lists the imports a block writes, which it can do for python, javascript,
// typescript, go and ruby only. An allowlist it cannot judge would let every
// import through while reading as a restriction, so such a config is refused
// (exit 4) rather than loaded -- as is a mode it does not know, which used to
// mean "blocklist" whatever was written (A175, the owner's decision of
// 2026-11-18). Throws std::runtime_error.
static void checkImportAllowlists(const GovernanceRules& r) {
    auto refuse = [](const std::string& key, const std::string& why) {
        throw std::runtime_error(
            "\"" + key + "\" " + why + "\n"
            "  An import allowlist the engine cannot apply would let every import through,\n"
            "  so the config is refused rather than loaded without it. An allowlist can be\n"
            "  checked for python, javascript, typescript, go and ruby.");
    };
    // A mode the engine does not know: it cannot tell whether an allowlist was
    // meant, so it does not guess (the blocked list applies in either mode).
    auto refuse_mode = [](const std::string& key, const std::string& mode) {
        throw std::runtime_error(
            "\"" + key + "\" is \"" + mode + "\"; it must be \"blocklist\" or \"allowlist\".\n"
            "  The engine cannot tell what an unknown mode meant, so the config is refused\n"
            "  rather than loaded with a guess.");
    };
    auto known_mode = [](const std::string& m) { return m == "blocklist" || m == "allowlist"; };
    const auto& ri = r.restrictions.imports;
    if (!known_mode(ri.mode))
        refuse_mode("restrictions.imports.mode", ri.mode);
    if (ri.mode == "allowlist") {
        if (ri.allowed.empty())
            refuse("restrictions.imports.allowed", "names no language, so the allowlist restricts nothing.");
        for (const auto& [lang, names] : ri.allowed) {
            (void)names;
            if (lang == "any")
                refuse("restrictions.imports.allowed.any", "cannot be checked: name each language.");
            if (!importsListable(naab::lang::canonicalLanguage(lang)))
                refuse("restrictions.imports.allowed." + lang,
                       "is an allowlist for a language whose imports cannot be listed.");
        }
    }
    for (const auto& [lang, lc] : r.languages.per_language) {
        if (!known_mode(lc.imports.mode))
            refuse_mode("languages.per_language." + lang + ".imports.mode", lc.imports.mode);
        if (lc.imports.mode == "allowlist" && !importsListable(naab::lang::canonicalLanguage(lang)))
            refuse("languages.per_language." + lang + ".imports.mode",
                   "is an allowlist for a language whose imports cannot be listed.");
    }
}

// A file of another kind that NAAb signs with a project's key, put in place of
// its rules (A380). Its signature is genuine -- one made before signatures named
// the kind, or an evidence record's, which covers the record alone -- and it
// holds no setting, so it loaded as signed rules that refuse nothing. A drift
// baseline, a capability manifest, and the records a run writes to its telemetry
// or an MCP reply. Whatever NAAb starts to sign as JSON needs a line here
// (tests/governance_v4/test_signature_kinds.sh SK-00 counts the places).
// None of these keys is a setting, so none belongs in VALID_TOP_KEYS.
static void refuseSignedAsAnotherKind(const nlohmann::json& file) {
    if (!file.is_object()) return;
    const char* kind = nullptr;
    if (file.contains("naab_manifest")) kind = "a capability manifest";
    else if (file.contains("naab_mcp_attestation") ||
             (file.contains("run_id") && (file.contains("event_type") || file.contains("action")))) kind = "a record of a run";
    else if (file.contains("files") && file.contains("version") && file["version"].is_number()) kind = "a drift baseline";
    if (!kind) return;
    throw std::runtime_error(
        std::string("This file holds no rules: it is ") + kind + ".\n"
        "  A project's rules are read from govern.json and the files it extends. Put\n"
        "  the project's own rules file back in its place.");
}

// ----------------------------------------------------------------------------
// A path or a variable in a list is a name, compared as written (A414, A416).
// "*.key", "secrets/*", "~/.ssh" or "AWS_*" covers nothing but a thing called
// that, and who wrote it believes in a rule that is none. Every rules file is
// read through loadFromJson(), and this is its one check for all such lists: a
// new list is a line in listedNames(). Hosts: checkRestrictionTypes() (A147).
// ----------------------------------------------------------------------------
static std::function<std::string(const std::string&)> pathEntryResolver(const std::string& run_dir);

namespace {

// Where a rules file was read, and the folder its relative paths start from.
struct RulesFile {
    std::string path;      // "" for rules given as text
    std::string folder;
    bool packed = false;   // in an app: `naab-lang build` has judged its names where the files are
};

enum class Listed { Blocked, Allowed, Named, Files, BlockedForRole, Variables, ChildVariables, ChildPrefixes };

struct NameList {
    std::string key;
    const std::vector<std::string>& names;
    Listed as;
};

std::vector<NameList> listedNames(const GovernanceRules& r) {
    const auto& fs = r.capabilities.filesystem;
    const auto& env = r.capabilities.env_vars;
    std::vector<NameList> lists{
        {"capabilities.filesystem.blocked_paths", fs.blocked_paths, Listed::Blocked},
        {"capabilities.filesystem.allowed_paths", fs.allowed_paths, Listed::Allowed},
        {"app.files", r.app_files, Listed::Named},
        {"patch_check.protected_paths", r.patch_check.protected_paths, Listed::Named},
        {"patch_check.test_paths", r.patch_check.test_paths, Listed::Named},
        {"project_context.watch_files", r.project_context.watch_files, Listed::Files},
        {"project_context.ignore_files", r.project_context.ignore_files, Listed::Files},
        {"capabilities.env_vars.blocked_read", env.blocked_read, Listed::Variables},
        {"capabilities.env_vars.allowed_read", env.allowed_read, Listed::Variables},
        {"capabilities.env_vars.blocked_write", env.blocked_write, Listed::Variables},
        {"capabilities.env_vars.allowed_write", env.allowed_write, Listed::Variables},
        {"capabilities.env_vars.blocked_subprocess_vars", env.blocked_subprocess_vars, Listed::ChildVariables},
        {"capabilities.env_vars.allowed_subprocess_vars", env.allowed_subprocess_vars, Listed::Variables},
        {"capabilities.env_vars.blocked_subprocess_prefixes", env.blocked_subprocess_prefixes, Listed::ChildPrefixes},
    };
    for (const auto& a : r.agents) {
        lists.push_back({"agents." + a.name + ".blocked_paths", a.blocked_paths, Listed::BlockedForRole});
        lists.push_back({"agents." + a.name + ".allowed_paths", a.allowed_paths, Listed::Allowed});
    }
    return lists;
}

// What to write for the files that a pattern means.
std::string pathInstead(const std::string& pattern, Listed as) {
#if defined(_WIN32)
    const std::string home = "C:/Users/you";
#elif defined(__APPLE__)
    const std::string home = "/Users/you";
#else
    const std::string home = "/home/you";
#endif
    std::string say, path = pattern;
    if (const size_t n = standInLength(pattern)) {
        const std::string var = standInName(pattern.substr(0, n));
        const bool is_home = var.empty() || var == "HOME" || var == "USERPROFILE";
        path = (is_home ? home : home + "/folder") + pattern.substr(n);
        say = var.empty() ? "write out the path of your home folder"
                          : "no variable is filled in here. Write out the path that " + pattern.substr(0, n) + " stands for";
        if (!isPathPattern(path)) return say + ", such as \"" + path + "\"";
        say += "; and ";
    }
    say += "a path is a name here, not a pattern. ";
    if (as == Listed::Files) return say + "Write the name of each file";   // no folder is read
    const std::string folder = folderMeant(path);
    if (folder == ".") return say + "Write \".\" for everything in the folder that relative paths start from";
    if (!folder.empty()) return say + "Write \"" + folder + "\" for everything in that folder";

    const std::string last = path.substr(path.find_last_of("/\\") + 1);
    const size_t ending = last.find_first_not_of('*');
    if (ending != 0 && ending != std::string::npos && last[ending] == '.' &&
        last.find_first_of("*?", ending) == std::string::npos)
        say += std::string("A file ending cannot be ") +
               (as == Listed::Allowed ? "allowed" : as == Listed::Named ? "named" : "blocked") + " today. ";
    const std::string in = folderBefore(path);
    return say + (last.find_first_of("*?") == std::string::npos ? "Write each path in full, or " : "Write the name of each file, or ") +
           (in.empty() ? "of the folder they are in" : "\"" + in + "\" for everything in that folder");
}

// A role's blocked paths are also looked for in what its agent writes, as text,
// with a '*' for any text (agentSend()). So there a pattern did something.
std::string roleInstead(const std::string& pattern) {
    const size_t stand_in = standInLength(pattern);
    std::vector<std::string> parts;   // the text between the stars that holds a letter or a digit
    for (size_t from = stand_in ? std::min(stand_in + 1, pattern.size()) : 0; from <= pattern.size();) {
        const size_t to = std::min(pattern.find_first_of("*?", from), pattern.size());
        const std::string part = pattern.substr(from, to - from);
        if (std::any_of(part.begin(), part.end(), [](unsigned char c) { return std::isalnum(c) || c >= 0x80; }))
            parts.push_back(part);
        from = to + 1;
    }
    const std::string files = pathInstead(pattern, Listed::BlockedForRole);
    if (parts.empty()) return "For the files: " + files + ". For the replies no other line says the same";
    const std::string text = parts.back();
    // One text with stars around it is found in the same replies as the text alone.
    const size_t at = pattern.find(text);
    const bool same = !stand_in && pattern.find_first_not_of('*') == at &&
                      pattern.find_first_not_of('*', at + text.size()) == std::string::npos;
    const bool as_written = text.find_first_of("+()[]{}|^$") != std::string::npos;   // the scan read these as a regex
    if (same && !as_written && text == folderMeant(pattern))
        return "Write \"" + text + "\": it covers everything in that folder and the same replies";
    return "For the files: " + files + ". For the replies: write \"" + text + "\", which " +
           (as_written ? "is looked for as it is written"
            : same     ? "is found in the same ones"
                       : "blocks more of them than this line did");
}

// "$NAME", "${NAME}", "$env:NAME" and "%NAME%" are its value to a shell, never its name.
bool isVariableUse(const std::string& name) {
    return name[0] == '$' || (name.size() > 2 && name[0] == '%' && name.back() == '%');
}

std::string variableInstead(const std::string& written, Listed as) {
    const std::string pattern = isVariableUse(written) ? standInName(written) : written;
    if (pattern.find_first_of("*?") == std::string::npos)
        return "write the name as it is, without the signs around it" +
               (pattern.empty() ? std::string() : ": \"" + pattern + "\"");
    const std::string begins = pattern.substr(0, pattern.find_first_of("*?"));
    const bool a_beginning = !begins.empty() && pattern.find_first_not_of('*', begins.size()) == std::string::npos;
    if (as == Listed::ChildPrefixes)
        return "write the beginning of the names as it is" + (a_beginning ? ", \"" + begins + "\"" : std::string());
    std::string say = "write the whole name of each variable";
    if (as == Listed::ChildVariables && a_beginning)
        say += ", or \"" + begins + "\" in blocked_subprocess_prefixes, which covers the programs NAAb starts "
               "and not the program itself";
    return say;
}

struct NamesNothing : std::runtime_error {
    std::vector<std::string> lines;
    NamesNothing(const std::string& what, std::vector<std::string> l) : std::runtime_error(what), lines(std::move(l)) {}
};

void refusePatterns(const GovernanceRules& rules, const RulesFile& from) {
    if (from.packed) return;
    const auto resolve = pathEntryResolver(from.folder);
    std::vector<std::string> lines;
    for (const auto& list : listedNames(rules)) {
        const bool variables = list.as == Listed::Variables || list.as == Listed::ChildVariables ||
                               list.as == Listed::ChildPrefixes;
        const bool role = list.as == Listed::BlockedForRole;
        const auto isPattern = [&](const std::string& name) {
            return variables ? name.find_first_of("*?") != std::string::npos || isVariableUse(name) : isPathPattern(name);
        };
        // Windows drops a space at the end, so there "a.key " is a.key, and the rule holds.
        // Nothing but spaces would be the folder itself.
        const auto isThere = [&](const std::string& name) {
            std::error_code ec;
            return !variables && !withoutOuterSpaces(name).empty() && std::filesystem::exists(resolve(name), ec);
        };
        for (const auto& name : list.names) {
            const std::string bare = withoutOuterSpaces(name);
            if ((bare == name && !isPattern(name)) || name.empty() || isThere(name)) continue;
            std::string say;
            if (bare.empty()) say = "it holds only spaces";
            else if (bare == name || (isPattern(bare) && !isThere(bare)))
                say = role ? roleInstead(bare) : variables ? variableInstead(bare, list.as) : pathInstead(bare, list.as);
            else say = "the spaces around a name are part of it here. Write \"" + bare + "\"" +
                       (role ? ", which blocks more of the replies than this line did" : "");
            lines.push_back(list.key + ": \"" + name + "\" " +
                            (role ? "covers no file, only what the agent writes. " : "would cover nothing: ") + say);
        }
    }
    if (lines.empty()) return;
    std::string what = "it has a line that does not do what it says, and is refused rather than loaded with it.\n";
    if (!from.path.empty()) what += "  Correct " + from.path + ":\n";
    for (const auto& l : lines) what += "\n  - " + l + ".";
    throw NamesNothing(what, std::move(lines));
}

}  // namespace

static void loadFromJson(const nlohmann::json& j, GovernanceRules& rules_, const RulesFile& from) {
    // Take the one load-time environment snapshot (env_snapshot.h) -- the proxy,
    // CA bundle and environment every outbound connection and guidance command
    // uses -- before any program statement can env.set it. call_once: the first
    // (startup) load captures; a later reload is a no-op, which is correct -- a
    // reload runs after user code.
    naab::net::captureProxyCaSnapshotOnce();
    refuseSignedAsAnotherKind(j);
    checkRestrictionTypes(j);
#ifdef NAAB_CONFIG_MUTATION
    // Warn about what is actually loaded: a test build's dropped setting is gone.
    const nlohmann::json loaded = applySettingDrop(j);
#else
    const nlohmann::json& loaded = j;
#endif
    warnNoEffectSettings(loaded);
    warnTreeWalkOnlySettings(loaded);
    loadFromJsonImpl(loaded, rules_);
    checkImportAllowlists(rules_);
    refusePatterns(rules_, from);
    reconcileCapabilityMirrors(rules_);
    reconcileCodeQualityMirrors(rules_);
}

// The load checks of every shape against the config's agents (Bundle 23):
// on a parse and again after an `extends` merge, which can add a parent's
// shapes beside the child's agents.
static void validateShapesAgainst(const GovernanceRules& rules_) {
    for (const auto& shape : rules_.shapes.shapes) {
        auto why = naab::shape::validateShape(
            shape,
            [&](const std::string& a) {
                for (const auto& ag : rules_.agents) if (ag.name == a) return true;
                return false;
            },
            [&](const std::string& a) {
                for (const auto& ag : rules_.agents)
                    if (ag.name == a && ag.output_contract.format == "json")
                        return ag.output_contract.required_fields;
                return std::vector<std::string>{};
            },
            [](const std::string& text, std::vector<std::string>& names, std::string& reason) {
                return naab::contracts::parseContractClause(text, names, reason) != nullptr;
            });
        if (!why.empty()) {
            std::string list;
            for (const auto& w : why) list += "  - " + w + "\n";
            throw std::runtime_error("Governance config error: pipeline shape '" + shape.name +
                "' cannot be enforced\n\n" + list + "\n"
                "  Help:\n  - Each item above names the key to fix; a shape is refused\n"
                "    whole rather than run with part of what it declares.\n");
        }
    }
}

static void loadFromJsonImpl(const nlohmann::json& j, GovernanceRules& rules_) {
    // A top-level "scopes" block (per-file overrides) is read by nothing: the
    // exemptions it lists exempt no file. `naab-gov init` and the template
    // used to write one, so a project believed its tests were exempt while
    // every check still applied (F-26). Not built: per-file switch-offs would
    // be a way out of a check; this says so instead of staying silent.
    if (j.contains("scopes")) {
        fprintf(stderr, "[governance] Warning: \"scopes\" is not applied -- no check reads "
                "it, so nothing listed there is exempted. Every check applies to every file.\n");
    }
    // Mode
    if (j.contains("mode") && j["mode"].is_string()) {
        std::string mode = j["mode"].get<std::string>();
        if (mode == "enforce")    rules_.mode = GovernanceMode::ENFORCE;
        else if (mode == "audit") rules_.mode = GovernanceMode::AUDIT;
        else if (mode == "off")   rules_.mode = GovernanceMode::OFF;
        else {
            // A83(d): an unknown mode ("monitor", "Audit") is enforced -- the
            // default, so it fails closed -- and used to say nothing, so a
            // config written for a lighter mode ran under enforce unexplained.
            // The accepted lighter modes are deliberately not named here.
            rules_.mode = GovernanceMode::ENFORCE;
            fprintf(stderr, "[governance] Warning: mode \"%s\" is not a mode this engine "
                    "knows -- this config is enforced.\n", mode.c_str());
        }
    }

    // Top-level sandbox_level (convenience — also available under governance. or security.)
    if (j.contains("sandbox_level") && j["sandbox_level"].is_string()) {
        rules_.sandbox_level_config = j["sandbox_level"].get<std::string>();
        rules_.explicitly_set.insert("security.sandbox_level");
    }

    // Governance behavior settings (govern.json alternative to CLI flags)
    if (j.contains("governance") && j["governance"].is_object()) {
        auto& gov = j["governance"];
        if (gov.contains("verbose") && gov["verbose"].is_boolean()) rules_.verbose = gov["verbose"].get<bool>();
        if (gov.contains("dashboard") && gov["dashboard"].is_boolean()) rules_.dashboard = gov["dashboard"].get<bool>();
        if (gov.contains("baseline_save") && gov["baseline_save"].is_boolean()) rules_.baseline_save = gov["baseline_save"].get<bool>();
        if (gov.contains("override") && gov["override"].is_boolean()) rules_.allow_override = gov["override"].get<bool>();
        if (gov.contains("lint_only") && gov["lint_only"].is_boolean()) rules_.lint_only_config = gov["lint_only"].get<bool>();
        if (gov.contains("record_baselines") && gov["record_baselines"].is_boolean()) rules_.record_baselines = gov["record_baselines"].get<bool>();
        if (gov.contains("check_baselines") && gov["check_baselines"].is_boolean()) rules_.check_baselines = gov["check_baselines"].get<bool>();
        if (gov.contains("quiet") && gov["quiet"].is_boolean()) rules_.quiet_config = gov["quiet"].get<bool>();
        if (gov.contains("no_color") && gov["no_color"].is_boolean()) rules_.no_color_config = gov["no_color"].get<bool>();
        if (gov.contains("report_json") && gov["report_json"].is_string()) rules_.report_json = gov["report_json"].get<std::string>();
        if (gov.contains("report_sarif") && gov["report_sarif"].is_string()) rules_.report_sarif = gov["report_sarif"].get<std::string>();
        if (gov.contains("report_junit") && gov["report_junit"].is_string()) rules_.report_junit = gov["report_junit"].get<std::string>();
        if (gov.contains("telemetry") && gov["telemetry"].is_string()) rules_.telemetry_path = gov["telemetry"].get<std::string>();
        if (gov.contains("agent_id") && gov["agent_id"].is_string()) rules_.agent_id_config = gov["agent_id"].get<std::string>();
        if (gov.contains("default_env") && gov["default_env"].is_string()) rules_.default_env = gov["default_env"].get<std::string>();
        if (gov.contains("strict_types") && gov["strict_types"].is_boolean()) rules_.strict_types_config = gov["strict_types"].get<bool>();
        if (gov.contains("gc_threshold") && gov["gc_threshold"].is_number_unsigned()) rules_.runtime.gc_threshold = gov["gc_threshold"].get<size_t>();
        if (gov.contains("gc_stats") && gov["gc_stats"].is_boolean()) rules_.runtime.gc_stats = gov["gc_stats"].get<bool>();
        if (gov.contains("sandbox_level") && gov["sandbox_level"].is_string()) {
            rules_.sandbox_level_config = gov["sandbox_level"].get<std::string>();
            rules_.explicitly_set.insert("security.sandbox_level");
        }
        if (gov.contains("explanations") && gov["explanations"].is_boolean()) rules_.explanations_enabled = gov["explanations"].get<bool>();
        if (gov.contains("require_override_reason") && gov["require_override_reason"].is_boolean()) rules_.require_override_reason = gov["require_override_reason"].get<bool>();
    }

    // Runtime limits section
    if (j.contains("runtime") && j["runtime"].is_object()) {
        auto& rt = j["runtime"];
        if (rt.contains("timeout") && rt["timeout"].is_number_integer()) { rules_.runtime.timeout = rt["timeout"].get<int>(); rules_.runtime.timeout_configured = true; }
        if (rt.contains("memory_limit") && rt["memory_limit"].is_number_unsigned()) rules_.runtime.memory_limit = rt["memory_limit"].get<size_t>();
        if (rt.contains("gc_threshold") && rt["gc_threshold"].is_number_unsigned()) rules_.runtime.gc_threshold = rt["gc_threshold"].get<size_t>();
        if (rt.contains("gc_stats") && rt["gc_stats"].is_boolean()) rules_.runtime.gc_stats = rt["gc_stats"].get<bool>();
    }

    // Security section
    if (j.contains("security") && j["security"].is_object()) {
        auto& sec = j["security"];
        if (sec.contains("sandbox_level") && sec["sandbox_level"].is_string()) {
            rules_.sandbox_level_config = sec["sandbox_level"].get<std::string>();
            rules_.explicitly_set.insert("security.sandbox_level");
        }
        // Bundle 24 PR 3: "auto" or "required" (any other value refused the
        // config in checkRestrictionTypes()).
        if (sec.contains("os_confinement") && sec["os_confinement"].is_string()) {
            std::string oc = sec["os_confinement"].get<std::string>();
            for (auto& ch : oc) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            rules_.os_confinement_config = oc;
        }
        if (sec.contains("allow_network") && sec["allow_network"].is_boolean()) rules_.allow_network_config = sec["allow_network"].get<bool>();
        if (sec.contains("strict_types") && sec["strict_types"].is_boolean()) rules_.strict_types_config = sec["strict_types"].get<bool>();

        // naab-46: Warn on misplaced keys that have no effect in the security section
        if (sec.contains("blocked_commands")) {
            fprintf(stderr, "[governance] Warning: \"security.blocked_commands\" has no effect — "
                            "use \"capabilities.shell.blocked_commands\" instead\n");
        }
        if (sec.contains("blocked_paths")) {
            fprintf(stderr, "[governance] Warning: \"security.blocked_paths\" has no effect — "
                            "use \"capabilities.filesystem.blocked_paths\" instead\n");
        }
    }

    // API section
    if (j.contains("api") && j["api"].is_object()) {
        auto& api = j["api"];
        if (api.contains("key") && api["key"].is_string()) rules_.api.key = api["key"].get<std::string>();
        if (api.contains("timeout") && api["timeout"].is_number_integer()) rules_.api.timeout = api["timeout"].get<int>();
        if (api.contains("rate_limit") && api["rate_limit"].is_number_integer()) rules_.api.rate_limit = api["rate_limit"].get<int>();
        if (api.contains("max_body") && api["max_body"].is_number_unsigned()) rules_.api.max_body = api["max_body"].get<size_t>();
        if (api.contains("max_concurrent") && api["max_concurrent"].is_number_integer()) rules_.api.max_concurrent = std::max(0, api["max_concurrent"].get<int>());
        if (api.contains("mcp_guidance") && api["mcp_guidance"].is_boolean()) rules_.api.mcp_guidance = api["mcp_guidance"].get<bool>();
        if (api.contains("tls_cert") && api["tls_cert"].is_string()) rules_.api.tls_cert_path = api["tls_cert"].get<std::string>();
        if (api.contains("tls_key") && api["tls_key"].is_string()) rules_.api.tls_key_path = api["tls_key"].get<std::string>();
        // A248(a): a PEM file of the CAs whose client certificates the HTTPS
        // server accepts; set, every client must present one (rest_api.cpp).
        if (api.contains("tls_client_ca") && api["tls_client_ca"].is_string())
            rules_.api.tls_client_ca_path = api["tls_client_ca"].get<std::string>();
        if (api.contains("keys") && api["keys"].is_array()) {
            for (auto& k : api["keys"]) {
                if (!k.is_object() || !k.contains("key") || !k["key"].is_string()) continue;
                GovernanceRules::ApiKeyEntry entry;
                entry.key = k["key"].get<std::string>();
                if (k.contains("name") && k["name"].is_string()) entry.name = k["name"].get<std::string>();
                if (k.contains("scopes") && k["scopes"].is_array()) {
                    for (auto& s : k["scopes"]) {
                        if (s.is_string()) entry.scopes.push_back(s.get<std::string>());
                    }
                }
                rules_.api.keys.push_back(std::move(entry));
            }
        }
    }

    // Languages
    if (j.contains("languages")) {
        auto& lang = j["languages"];
        if (lang.contains("allowed") && lang["allowed"].is_array()) {
            for (auto& l : lang["allowed"]) {
                if (l.is_string()) rules_.allowed_languages.insert(configRuntime(l.get<std::string>(), "languages.allowed"));
            }
        }
        if (lang.contains("blocked") && lang["blocked"].is_array()) {
            for (auto& l : lang["blocked"]) {
                if (l.is_string()) rules_.blocked_languages.insert(configRuntime(l.get<std::string>(), "languages.blocked"));
            }
        }
        // naab-29 EO-08: Resolve contradictory config — blocked takes precedence.
        // Record the overlap BEFORE erasing it: the erase is what makes CONTRA-007
        // unable to observe the contradiction it exists to report.
        // An allowed runtime is also contradicted when its LANGUAGE is blocked
        // (allowed "node" + blocked "javascript"): the block list wins there
        // too, so it is the same contradiction. The reverse (allowed
        // "javascript" + blocked "node") is not one -- they are different
        // runtimes, and that pair is how a config admits QuickJS alone.
        for (auto it = rules_.allowed_languages.begin(); it != rules_.allowed_languages.end();) {
            if (naab::lang::languageListBlocks(rules_.blocked_languages, *it)) {
                rules_.languages.allowed_and_blocked.insert(*it);
                it = rules_.allowed_languages.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Capabilities (supports both legacy flat and v3.0 object formats)
    if (j.contains("capabilities")) {
        auto& cap = j["capabilities"];
        if (cap.contains("network") && cap["network"].is_boolean()) {
            if (cap["network"].is_boolean())
                rules_.network_allowed = cap["network"].get<bool>();
            else if (cap["network"].is_object() && cap["network"].contains("enabled") && cap["network"]["enabled"].is_boolean())
                rules_.network_allowed = cap["network"]["enabled"].get<bool>();
        }
        if (cap.contains("filesystem")) {
            if (cap["filesystem"].is_string())
                rules_.filesystem_mode = normalizeFilesystemMode(cap["filesystem"].get<std::string>());
            else if (cap["filesystem"].is_object() && cap["filesystem"].contains("mode") && cap["filesystem"]["mode"].is_string())
                rules_.filesystem_mode = normalizeFilesystemMode(cap["filesystem"]["mode"].get<std::string>());
        }
        if (cap.contains("shell") && cap["shell"].is_boolean()) {
            if (cap["shell"].is_boolean())
                rules_.shell_allowed = cap["shell"].get<bool>();
            else if (cap["shell"].is_object() && cap["shell"].contains("enabled") && cap["shell"]["enabled"].is_boolean())
                rules_.shell_allowed = cap["shell"]["enabled"].get<bool>();
        }
    }

    // Limits (supports both legacy flat and v3.0 nested formats)
    if (j.contains("limits")) {
        auto& lim = j["limits"];
        if (lim.contains("timeout") && lim["timeout"].is_number_integer()) {
            if (lim["timeout"].is_number()) {
                rules_.timeout_seconds = lim["timeout"].get<int>();
                rules_.explicitly_set.insert("timeout_seconds");
            } else if (lim["timeout"].is_object()) {
                if (lim["timeout"].contains("global") && lim["timeout"]["global"].is_number_integer()) {
                    rules_.timeout_seconds = lim["timeout"]["global"].get<int>();
                    rules_.explicitly_set.insert("timeout_seconds");
                    rules_.explicitly_set.insert("limits.timeout.global");
                }
            }
        }
        if (lim.contains("memory") && lim["memory"].is_number_integer()) {
            if (lim["memory"].is_number()) {
                rules_.memory_limit_mb = lim["memory"].get<int>();
                rules_.explicitly_set.insert("memory_limit_mb");
            } else if (lim["memory"].is_object()) {
                if (lim["memory"].contains("total_mb") && lim["memory"]["total_mb"].is_number_integer()) {
                    rules_.memory_limit_mb = lim["memory"]["total_mb"].get<int>();
                    rules_.explicitly_set.insert("memory_limit_mb");
                    rules_.explicitly_set.insert("limits.memory.total_mb");
                }
            }
        }
        if (lim.contains("call_depth") && lim["call_depth"].is_number_integer()) {
            rules_.max_call_depth = lim["call_depth"].get<int>();
            rules_.explicitly_set.insert("max_call_depth");
        }
        if (lim.contains("array_size") && lim["array_size"].is_number_integer()) {
            rules_.max_array_size = lim["array_size"].get<int>();
            rules_.explicitly_set.insert("max_array_size");
        }
        // V3.0 nested paths
        if (lim.contains("execution") && lim["execution"].is_object()) {
            auto& exec = lim["execution"];
            if (exec.contains("call_depth") && exec["call_depth"].is_number_integer())
                rules_.max_call_depth = exec["call_depth"].get<int>();
        }
        if (lim.contains("data") && lim["data"].is_object()) {
            auto& data = lim["data"];
            if (data.contains("array_size") && data["array_size"].is_number_integer())
                rules_.max_array_size = data["array_size"].get<int>();
        }
    }

    // Requirements (supports both legacy string/bool and v3.0 object formats)
    if (j.contains("requirements")) {
        auto& req = j["requirements"];
        if (req.contains("error_handling")) {
            rules_.explicitly_set.insert("require_error_handling");
            if (req["error_handling"].is_object()) {
                auto& eh = req["error_handling"];
                if (eh.contains("level")) {
                    // The V3 parser below re-reads this object form and wins (enabled = true,
                    // level-only), so parse it the same way here: otherwise this
                    // site warns "DISABLED" for a check that ends up enforced.
                    rules_.require_error_handling = true;
                    rules_.error_handling_level = parseLevelOnly(eh["level"]);
                }
            } else {
                auto [enabled, level] = parseEnforcementLevel(req["error_handling"]);
                rules_.require_error_handling = enabled;
                rules_.error_handling_level = level;
                // The object form warns in the v3 pass below; the legacy
                // string/bool form is only ever seen here.
                if (enabled)
                    warnUnimplementedRequirement("error_handling",
                        "code without try/catch is not blocked");
            }
        }
        if (req.contains("main_block")) {
            rules_.explicitly_set.insert("require_main_block");
            if (req["main_block"].is_object()) {
                auto& mb = req["main_block"];
                if (mb.contains("level")) {
                    // The V3 parser below re-reads this object form and wins (enabled = true,
                    // level-only), so parse it the same way here: otherwise this
                    // site warns "DISABLED" for a check that ends up enforced.
                    rules_.require_main_block = true;
                    rules_.main_block_level = parseLevelOnly(mb["level"]);
                }
            } else {
                auto [enabled, level] = parseEnforcementLevel(req["main_block"]);
                rules_.require_main_block = enabled;
                rules_.main_block_level = level;
            }
        }
    }

    // Restrictions (supports both legacy string/bool and v3.0 object formats)
    if (j.contains("restrictions")) {
        auto& res = j["restrictions"];
        if (res.contains("polyglot_output")) {
            if (res["polyglot_output"].is_string())
                rules_.polyglot_output = res["polyglot_output"].get<std::string>();
            else if (res["polyglot_output"].is_object() && res["polyglot_output"].contains("format") && res["polyglot_output"]["format"].is_string())
                rules_.polyglot_output = res["polyglot_output"]["format"].get<std::string>();
        }
        if (res.contains("dangerous_calls")) {
            rules_.explicitly_set.insert("restrict_dangerous_calls");
            if (res["dangerous_calls"].is_object()) {
                auto& dc = res["dangerous_calls"];
                if (dc.contains("level")) {
                    // The V3 parser below re-reads this object form and wins (enabled = true,
                    // level-only), so parse it the same way here: otherwise this
                    // site warns "DISABLED" for a check that ends up enforced.
                    rules_.restrict_dangerous_calls = true;
                    rules_.dangerous_calls_level = parseLevelOnly(dc["level"]);
                }
            } else {
                auto [enabled, level] = parseEnforcementLevel(res["dangerous_calls"]);
                rules_.restrict_dangerous_calls = enabled;
                rules_.dangerous_calls_level = level;
            }
        }
        // Allow no_secrets/no_placeholders/no_hardcoded_results under restrictions (alias for code_quality)
        if (res.contains("no_secrets")) {
            rules_.explicitly_set.insert("no_secrets");
            auto [en, lv] = parseEnforcementLevel(res["no_secrets"]);
            rules_.no_secrets = en; rules_.no_secrets_level = lv;
            rules_.code_quality.no_secrets.enabled = en;
            rules_.code_quality.no_secrets.level = lv;
        }
        if (res.contains("no_placeholders")) {
            rules_.explicitly_set.insert("no_placeholders");
            auto [en, lv] = parseEnforcementLevel(res["no_placeholders"]);
            rules_.no_placeholders = en; rules_.no_placeholders_level = lv;
            rules_.code_quality.no_placeholders.enabled = en;
            rules_.code_quality.no_placeholders.level = lv;
        }
        if (res.contains("no_hardcoded_results")) {
            rules_.explicitly_set.insert("no_hardcoded_results");
            auto [en, lv] = parseEnforcementLevel(res["no_hardcoded_results"]);
            rules_.no_hardcoded_results = en; rules_.no_hardcoded_results_level = lv;
            rules_.code_quality.no_hardcoded_results.enabled = en;
            rules_.code_quality.no_hardcoded_results.level = lv;
        }
    }

    // Code Quality (supports both legacy string/bool and v3.0 object formats)
    if (j.contains("code_quality")) {
        auto& cq = j["code_quality"];

        // Helper: parse a code quality field that may be bool/string or object with "level"
        auto parseCodeQualityField = [](const nlohmann::json& val, bool& out_enabled,
                                        EnforcementLevel& out_level, const char* name) {
            if (val.is_object()) {
                // An object without "level" enables the check AT HARD, and the
                // inner "enabled" is not read -- so {"enabled": false} on
                // no_secrets turns secret scanning ON as an uncatchable exit-3
                // block, identical to writing true. Verified: block absent exits
                // 0, {"enabled": false} exits 3, true exits 3. Not honoured here
                // for the reason at the restrictions.* block (honouring is a
                // loosening); warned instead.
                warnIgnoredEnableFlag(val, "code_quality", name);
                if (val.contains("level")) {
                    // The V3 parser below re-reads this object form and wins (enabled = true,
                    // level-only), so parse it the same way here: otherwise this
                    // site warns "DISABLED" for a check that ends up enforced.
                    out_enabled = true;
                    out_level = parseLevelOnly(val["level"]);
                } else {
                    out_enabled = true;
                    out_level = EnforcementLevel::HARD;
                }
            } else {
                auto [en, lv] = parseEnforcementLevel(val);
                out_enabled = en;
                out_level = lv;
            }
        };

        // The shorthand is set explicitly too: mark it as the object form is
        // marked, so the extends merge (child_wins) keeps a child's own value
        // instead of copying the parent's structured copy over it, which the
        // reconcile would then raise the child's level to.
        if (cq.contains("no_secrets")) {
            rules_.explicitly_set.insert("code_quality.no_secrets");
            parseCodeQualityField(cq["no_secrets"], rules_.no_secrets, rules_.no_secrets_level, "no_secrets");
        }
        if (cq.contains("no_placeholders")) {
            rules_.explicitly_set.insert("code_quality.no_placeholders");
            parseCodeQualityField(cq["no_placeholders"], rules_.no_placeholders, rules_.no_placeholders_level, "no_placeholders");
        }
        if (cq.contains("no_hardcoded_results")) {
            rules_.explicitly_set.insert("code_quality.no_hardcoded_results");
            parseCodeQualityField(cq["no_hardcoded_results"], rules_.no_hardcoded_results, rules_.no_hardcoded_results_level, "no_hardcoded_results");
        }
    }

    // Audit (legacy simple format)
    if (j.contains("audit")) {
        auto& aud = j["audit"];
        if (aud.is_object()) {
            if (aud.contains("tamper_evidence") && aud["tamper_evidence"].is_boolean()) {
                if (aud["tamper_evidence"].is_boolean())
                    rules_.tamper_evidence = aud["tamper_evidence"].get<bool>();
            }
        }
    }

    // --- V3.0 Expanded Sections ---
    if (j.contains("version") && j["version"].is_string())
        rules_.version = j["version"].get<std::string>();
    if (j.contains("extends") && j["extends"].is_string())
        rules_.extends_path = j["extends"].get<std::string>();
    if (j.contains("description") && j["description"].is_string())
        rules_.description = j["description"].get<std::string>();

    // V3 Languages: per_language configs
    if (j.contains("languages") && j["languages"].is_object()) {
        auto& lang = j["languages"];
        if (lang.contains("require_explicit") && lang["require_explicit"].is_boolean()) {
            rules_.languages.require_explicit = lang["require_explicit"].get<bool>(); rules_.explicitly_set.insert("languages.require_explicit"); }

        // Sync to new struct too
        rules_.languages.allowed = rules_.allowed_languages;
        rules_.languages.blocked = rules_.blocked_languages;

        if (lang.contains("per_language") && lang["per_language"].is_object()) {
            for (auto& [lang_name, cfg] : lang["per_language"].items()) {
                LanguageConfig lc;
                if (cfg.contains("timeout") && cfg["timeout"].is_number_integer()) lc.timeout = cfg["timeout"].get<int>();
                if (cfg.contains("max_lines") && cfg["max_lines"].is_number_integer()) lc.max_lines = cfg["max_lines"].get<int>();
                if (cfg.contains("max_output_size") && cfg["max_output_size"].is_number_integer()) lc.max_output_size = cfg["max_output_size"].get<int>();
                if (cfg.contains("version_hint") && cfg["version_hint"].is_string()) lc.version_hint = cfg["version_hint"].get<std::string>();

                if (cfg.contains("dangerous_calls")) {
                    auto [en, lv] = parseEnforcementLevel(cfg["dangerous_calls"]);
                    lc.dangerous_calls_enabled = en;
                    lc.dangerous_calls = lv;
                }
                if (cfg.contains("banned_functions")) {
                    for (auto& f : cfg["banned_functions"])
                        if (f.is_string()) lc.banned_functions.push_back(f.get<std::string>());
                }
                if (cfg.contains("banned_globals")) {
                    for (auto& g : cfg["banned_globals"])
                        if (g.is_string()) lc.banned_globals.push_back(g.get<std::string>());
                }
                if (cfg.contains("banned_keywords")) {
                    for (auto& k : cfg["banned_keywords"])
                        if (k.is_string()) lc.banned_keywords.push_back(k.get<std::string>());
                }
                if (cfg.contains("banned_imports")) {
                    for (auto& i : cfg["banned_imports"])
                        if (i.is_string()) lc.banned_imports.push_back(i.get<std::string>());
                }
                if (cfg.contains("banned_namespaces")) {
                    for (auto& n : cfg["banned_namespaces"])
                        if (n.is_string()) lc.banned_namespaces.push_back(n.get<std::string>());
                }
                if (cfg.contains("banned_commands")) {
                    for (auto& c : cfg["banned_commands"])
                        if (c.is_string()) lc.banned_commands.push_back(c.get<std::string>());
                }
                if (cfg.contains("imports") && cfg["imports"].is_object()) {
                    auto& imp = cfg["imports"];
                    if (imp.contains("mode") && imp["mode"].is_string()) lc.imports.mode = imp["mode"].get<std::string>();
                    if (imp.contains("blocked"))
                        for (auto& b : imp["blocked"]) if (b.is_string()) lc.imports.blocked.push_back(b.get<std::string>());
                    if (imp.contains("allowed"))
                        for (auto& a : imp["allowed"]) if (a.is_string()) lc.imports.allowed.push_back(a.get<std::string>());
                }
                // Shell-specific
                if (cfg.contains("require_set_e")) {
                    auto [en, lv] = parseEnforcementLevel(cfg["require_set_e"]);
                    lc.require_set_e = en; lc.require_set_e_level = lv;
                }
                if (cfg.contains("no_curl_pipe_sh")) {
                    auto [en, lv] = parseEnforcementLevel(cfg["no_curl_pipe_sh"]);
                    lc.no_curl_pipe_sh = en; lc.no_curl_pipe_sh_level = lv;
                }
                if (cfg.contains("no_wget_pipe_bash")) {
                    auto [en, lv] = parseEnforcementLevel(cfg["no_wget_pipe_bash"]);
                    lc.no_wget_pipe_bash = en; lc.no_wget_pipe_bash_level = lv;
                }
                // JS-specific
                if (cfg.contains("strict_mode")) {
                    auto [en, lv] = parseEnforcementLevel(cfg["strict_mode"]);
                    lc.strict_mode = en; lc.strict_mode_level = lv;
                }
                if (cfg.contains("no_var")) {
                    auto [en, lv] = parseEnforcementLevel(cfg["no_var"]);
                    lc.no_var = en; lc.no_var_level = lv;
                }
                if (cfg.contains("no_console_log")) {
                    auto [en, lv] = parseEnforcementLevel(cfg["no_console_log"]);
                    lc.no_console_log = en; lc.no_console_log_level = lv;
                }
                // Go-specific
                if (cfg.contains("require_package_main") && cfg["require_package_main"].is_boolean())
                    lc.require_package_main = cfg["require_package_main"].get<bool>();

                // Two keys naming the same language ("bash" and "shell") would
                // collapse into one entry, and keeping either silently drops
                // the other's restrictions -- refuse the config instead.
                const std::string canon = configLanguage(lang_name, "languages.per_language");
                if (rules_.languages.per_language.count(canon)) {
                    throw std::runtime_error(
                        "languages.per_language has more than one entry for the language \"" + canon +
                        "\" (\"" + lang_name + "\" names the same language as an earlier entry). "
                        "Merge them into one entry under \"" + canon + "\".");
                }
                rules_.languages.per_language[canon] = std::move(lc);
            }
        }
    }

    // V3 Capabilities (expanded objects)
    if (j.contains("capabilities") && j["capabilities"].is_object()) {
        auto& cap = j["capabilities"];

        if (cap.contains("network") && cap["network"].is_object()) {
            auto& net = cap["network"];
            auto& nc = rules_.capabilities.network;
            if (net.contains("enabled") && net["enabled"].is_boolean()) { nc.enabled = net["enabled"].get<bool>(); rules_.network_allowed = nc.enabled; rules_.explicitly_set.insert("capabilities.network.enabled"); }
            if (net.contains("https_only") && net["https_only"].is_boolean()) { nc.https_only = net["https_only"].get<bool>(); rules_.explicitly_set.insert("capabilities.network.https_only"); }
            if (net.contains("allowed_hosts"))
                for (auto& h : net["allowed_hosts"]) if (h.is_string()) nc.allowed_hosts.push_back(h.get<std::string>());
            if (net.contains("blocked_hosts"))
                for (auto& h : net["blocked_hosts"]) if (h.is_string()) nc.blocked_hosts.push_back(h.get<std::string>());
            if (net.contains("allowed_ports"))
                for (auto& p : net["allowed_ports"]) { if (p.is_number_integer()) nc.allowed_ports.push_back(p.get<int>()); }
            if (net.contains("allow_websockets") && net["allow_websockets"].is_boolean()) nc.allow_websockets = net["allow_websockets"].get<bool>();
            if (net.contains("allow_raw_sockets") && net["allow_raw_sockets"].is_boolean()) nc.allow_raw_sockets = net["allow_raw_sockets"].get<bool>();
            if (net.contains("ignore_operator_proxy") && net["ignore_operator_proxy"].is_boolean()) { nc.ignore_operator_proxy = net["ignore_operator_proxy"].get<bool>(); rules_.explicitly_set.insert("capabilities.network.ignore_operator_proxy"); }
            parseRationale(net, nc.rationale);
        }
        if (cap.contains("filesystem") && cap["filesystem"].is_object()) {
            auto& fs = cap["filesystem"];
            auto& fc = rules_.capabilities.filesystem;
            if (fs.contains("mode") && fs["mode"].is_string()) { fc.mode = normalizeFilesystemMode(fs["mode"].get<std::string>()); rules_.filesystem_mode = fc.mode; rules_.explicitly_set.insert("capabilities.filesystem.mode"); }
            if (fs.contains("allowed_paths"))
                for (auto& p : fs["allowed_paths"]) if (p.is_string()) fc.allowed_paths.push_back(p.get<std::string>());
            if (fs.contains("blocked_paths"))
                for (auto& p : fs["blocked_paths"]) if (p.is_string()) fc.blocked_paths.push_back(p.get<std::string>());
            if (fs.contains("allowed_extensions"))
                for (auto& e : fs["allowed_extensions"]) if (e.is_string()) fc.allowed_extensions.push_back(e.get<std::string>());
            if (fs.contains("max_file_size") && fs["max_file_size"].is_number_integer()) fc.max_file_size = fs["max_file_size"].get<int>();
            if (fs.contains("max_files") && fs["max_files"].is_number_integer()) fc.max_files = fs["max_files"].get<int>();
            if (fs.contains("allow_symlinks") && fs["allow_symlinks"].is_boolean()) fc.allow_symlinks = fs["allow_symlinks"].get<bool>();
            if (fs.contains("allow_hidden_files") && fs["allow_hidden_files"].is_boolean()) fc.allow_hidden_files = fs["allow_hidden_files"].get<bool>();
            if (fs.contains("allow_absolute_paths") && fs["allow_absolute_paths"].is_boolean()) fc.allow_absolute_paths = fs["allow_absolute_paths"].get<bool>();
            if (fs.contains("reject_hardlinks") && fs["reject_hardlinks"].is_boolean()) { fc.reject_hardlinks = fs["reject_hardlinks"].get<bool>(); rules_.explicitly_set.insert("capabilities.filesystem.reject_hardlinks"); }

            // A16. These two are parsed AND ratcheted and read by no check.
            // The warning, on the RESTRICTIVE value only (both default true),
            // is in kNoEffectSettings since A321, beside their shell and
            // network siblings, so there is one copy of it.

            // blocked_extensions is DECLARED in governance.h and emitted by
            // `naab governance init`, and is not parsed here at all -- so unlike
            // its neighbours it never even reaches the rules struct. Warned only
            // when non-empty, i.e. when the operator actually asked for blocking.
            // govern-template.json already labels it RESERVED; init does not, and
            // an operator who populates it deserves to hear so at load.
            if (fs.contains("blocked_extensions") && fs["blocked_extensions"].is_array() &&
                !fs["blocked_extensions"].empty()) {
                fprintf(stderr,
                        "[governance] Warning: \"capabilities.filesystem.blocked_extensions\" is "
                        "not enforced — no check reads it. Use "
                        "\"capabilities.filesystem.blocked_paths\" instead.\n");
            }
            parseRationale(fs, fc.rationale);
        }
        if (cap.contains("shell") && cap["shell"].is_object()) {
            auto& sh = cap["shell"];
            auto& sc = rules_.capabilities.shell;
            if (sh.contains("enabled") && sh["enabled"].is_boolean()) { sc.enabled = sh["enabled"].get<bool>(); rules_.shell_allowed = sc.enabled; rules_.explicitly_set.insert("capabilities.shell.enabled"); }
            if (sh.contains("allowed_commands"))
                for (auto& c : sh["allowed_commands"]) if (c.is_string()) sc.allowed_commands.push_back(c.get<std::string>());
            if (sh.contains("blocked_commands"))
                for (auto& c : sh["blocked_commands"]) if (c.is_string()) sc.blocked_commands.push_back(c.get<std::string>());
            if (sh.contains("allow_pipes") && sh["allow_pipes"].is_boolean()) sc.allow_pipes = sh["allow_pipes"].get<bool>();
            if (sh.contains("allow_redirects") && sh["allow_redirects"].is_boolean()) sc.allow_redirects = sh["allow_redirects"].get<bool>();
            if (sh.contains("max_execution_time") && sh["max_execution_time"].is_number_integer()) sc.max_execution_time = sh["max_execution_time"].get<int>();
            parseRationale(sh, sc.rationale);
        }
        // --- capabilities.functions: function-scope capabilities ---
        // Third rung of the scope ladder. Unknown action names are warned at
        // load rather than ignored: a typo'd action in an ALLOWLIST silently
        // removes a permission, and the operator has no other signal.
        if (cap.contains("functions") && cap["functions"].is_object()) {
            static const std::vector<std::string> kKnownActions = {
                "FS_READ", "FS_WRITE", "NET_CONNECT", "SHELL_EXEC",
                "AGENT_SEND", "TOOL_EXEC", "ENV_READ", "ENV_WRITE"
            };
            for (auto& [fn_name, fn_cfg] : cap["functions"].items()) {
                // "level" carrying a STRING is this section's enforcement level,
                // not a function named level(). The two cannot collide because a
                // function entry is always an object: reserving the name
                // unconditionally would drop a real level() through to "default"
                // and silently change its permissions, which is the failure mode
                // this whole tier exists to avoid.
                if (fn_name == "level" && fn_cfg.is_string()) {
                    auto [fn_en, fn_lv] = parseEnforcementLevel(fn_cfg);
                    // An unrecognised level string means DISABLED here, the same
                    // as everywhere else (see A1c in parseEnforcementLevel), and
                    // it has already warned by name.
                    rules_.capabilities.functions_level =
                        fn_en ? fn_lv : EnforcementLevel::NONE;
                    continue;
                }
                if (!fn_cfg.is_object()) continue;
                FunctionCapability fc_fn;
                if (fn_cfg.contains("allowed_actions") && fn_cfg["allowed_actions"].is_array()) {
                    for (const auto& a : fn_cfg["allowed_actions"]) {
                        if (!a.is_string()) continue;
                        std::string act = a.get<std::string>();
                        bool known = false;
                        for (const auto& k : kKnownActions) if (k == act) { known = true; break; }
                        if (!known) {
                            fprintf(stderr,
                                "[governance] Warning: unknown action \"%s\" in "
                                "capabilities.functions.%s.allowed_actions — expected one of "
                                "FS_READ, FS_WRITE, NET_CONNECT, SHELL_EXEC, AGENT_SEND, "
                                "TOOL_EXEC, ENV_READ, ENV_WRITE\n",
                                act.c_str(), fn_name.c_str());
                        }
                        fc_fn.allowed_actions.push_back(act);
                    }
                }
                rules_.capabilities.functions[fn_name] = fc_fn;
            }
            rules_.explicitly_set.insert("capabilities.functions");
        }

        if (cap.contains("env_vars") && cap["env_vars"].is_object()) {
            auto& ev = cap["env_vars"];
            auto& ec = rules_.capabilities.env_vars;
            if (ev.contains("read") && ev["read"].is_boolean()) { ec.read = ev["read"].get<bool>(); rules_.explicitly_set.insert("capabilities.env_vars.read"); }
            if (ev.contains("write") && ev["write"].is_boolean()) { ec.write = ev["write"].get<bool>(); rules_.explicitly_set.insert("capabilities.env_vars.write"); }
            if (ev.contains("allowed_read"))
                for (auto& v : ev["allowed_read"]) if (v.is_string()) ec.allowed_read.push_back(v.get<std::string>());
            if (ev.contains("blocked_read"))
                for (auto& v : ev["blocked_read"]) if (v.is_string()) ec.blocked_read.push_back(v.get<std::string>());
            if (ev.contains("allowed_write"))
                for (auto& v : ev["allowed_write"]) if (v.is_string()) ec.allowed_write.push_back(v.get<std::string>());
            if (ev.contains("blocked_write"))
                for (auto& v : ev["blocked_write"]) if (v.is_string()) ec.blocked_write.push_back(v.get<std::string>());
            // V-SC-006-ext: Polyglot subprocess environment scrubbing
            if (ev.contains("subprocess_scrub_mode") && ev["subprocess_scrub_mode"].is_string())
                ec.subprocess_scrub_mode = ev["subprocess_scrub_mode"].get<std::string>();
            if (ev.contains("blocked_subprocess_prefixes"))
                for (auto& v : ev["blocked_subprocess_prefixes"]) if (v.is_string()) ec.blocked_subprocess_prefixes.push_back(v.get<std::string>());
            if (ev.contains("blocked_subprocess_vars"))
                for (auto& v : ev["blocked_subprocess_vars"]) if (v.is_string()) ec.blocked_subprocess_vars.push_back(v.get<std::string>());
            if (ev.contains("allowed_subprocess_vars"))
                for (auto& v : ev["allowed_subprocess_vars"]) if (v.is_string()) ec.allowed_subprocess_vars.push_back(v.get<std::string>());
            parseRationale(ev, ec.rationale);
        }
        if (cap.contains("process") && cap["process"].is_object()) {
            auto& pr = cap["process"];
            parseRationale(pr, rules_.capabilities.process.rationale);

            // A16. Nothing below rationale is extracted, and nothing reads these
            // keys anywhere in src/. An operator setting "spawn": false or
            // "max_processes": 5 gets no enforcement at all -- process spawning
            // IS gatable, but by capabilities.shell.enabled, which is a different
            // key in a different block.
            //
            // This is FALSE CONFIDENCE rather than a new hole: the real control
            // exists and works. That is what makes it worth a warning -- an
            // operator who believes spawning is blocked will not go and set the
            // key that blocks it.
            //
            // Warned rather than wired, for the reason the limits.data block
            // above records: these enforce nothing today, and govern-template.json
            // ships "signals": false / "allow_daemon": false, so wiring them would
            // start blocking configs that pass today -- a behaviour change wearing
            // a bug fix's clothes.
            for (const char* k : {"spawn", "signals", "max_processes", "allow_daemon"}) {
                if (pr.contains(k)) {
                    fprintf(stderr,
                            "[governance] Warning: \"capabilities.process.%s\" is parsed but not "
                            "enforced — no check reads it. Use \"capabilities.shell.enabled\" to "
                            "gate process execution.\n", k);
                }
            }
        }
    }

    // V3 Limits (expanded nested objects)
    if (j.contains("limits") && j["limits"].is_object()) {
        auto& lim = j["limits"];
        if (lim.contains("timeout") && lim["timeout"].is_object()) {
            auto& t = lim["timeout"];
            if (t.contains("global") && t["global"].is_number_integer()) { rules_.limits.timeout.global = t["global"].get<int>(); rules_.timeout_seconds = rules_.limits.timeout.global; rules_.runtime.timeout = rules_.limits.timeout.global; rules_.runtime.timeout_configured = true; rules_.explicitly_set.insert("limits.timeout.global"); rules_.explicitly_set.insert("timeout_seconds"); }
            if (t.contains("per_block") && t["per_block"].is_number_integer()) rules_.limits.timeout.per_block = t["per_block"].get<int>();
            if (t.contains("total_polyglot") && t["total_polyglot"].is_number_integer()) { rules_.limits.timeout.total_polyglot = t["total_polyglot"].get<int>(); rules_.explicitly_set.insert("limits.timeout.total_polyglot"); }
        }
        if (lim.contains("memory") && lim["memory"].is_object()) {
            auto& m = lim["memory"];
            if (m.contains("per_block_mb") && m["per_block_mb"].is_number_integer()) { rules_.limits.memory.per_block_mb = m["per_block_mb"].get<int>(); rules_.explicitly_set.insert("limits.memory.per_block_mb"); }
            if (m.contains("total_mb") && m["total_mb"].is_number_integer()) { rules_.limits.memory.total_mb = m["total_mb"].get<int>(); rules_.memory_limit_mb = rules_.limits.memory.total_mb; rules_.explicitly_set.insert("limits.memory.total_mb"); rules_.explicitly_set.insert("memory_limit_mb"); }
        }
        if (lim.contains("execution") && lim["execution"].is_object()) {
            auto& e = lim["execution"];
            if (e.contains("call_depth") && e["call_depth"].is_number_integer()) { rules_.limits.execution.call_depth = e["call_depth"].get<int>(); rules_.max_call_depth = rules_.limits.execution.call_depth; rules_.explicitly_set.insert("limits.execution.call_depth"); rules_.explicitly_set.insert("max_call_depth"); }
            if (e.contains("loop_iterations") && e["loop_iterations"].is_number_integer()) { rules_.limits.execution.loop_iterations = e["loop_iterations"].get<int>(); rules_.explicitly_set.insert("limits.execution.loop_iterations"); }
            if (e.contains("polyglot_blocks") && e["polyglot_blocks"].is_number_integer()) { rules_.limits.execution.polyglot_blocks = e["polyglot_blocks"].get<int>(); rules_.explicitly_set.insert("limits.execution.polyglot_blocks"); }
            if (e.contains("parallel_blocks") && e["parallel_blocks"].is_number_integer()) rules_.limits.execution.parallel_blocks = e["parallel_blocks"].get<int>();
            if (e.contains("total_executions") && e["total_executions"].is_number_integer()) rules_.limits.execution.total_executions = e["total_executions"].get<int>();
            // limits.execution.timeout_seconds is the canonical key for overall script timeout.
            // Wire it to runtime.timeout so main.cpp enforcement picks it up.
            if (e.contains("timeout_seconds") && e["timeout_seconds"].is_number_integer()) { rules_.runtime.timeout = e["timeout_seconds"].get<int>(); rules_.runtime.timeout_configured = true; }
        }
        if (lim.contains("data") && lim["data"].is_object()) {
            auto& d = lim["data"];

            // limits.data.string_length / nesting_depth are parsed, recorded in
            // explicitly_set (so they take part in the ratchet and in inheritance)
            // and clamped -- and then read by nothing. Their only readers were
            // GovernanceEngine::checkStringLength / checkNestingDepth, which no
            // code ever called, deleted in A3b: wiring them in would start
            // hard-blocking configs that pass today (test_inert_limits.sh). So an
            // operator can set a HARD data limit, see it survive validation, and
            // get no enforcement at all -- hence the warning below.
            //
            // NOT warned, because they are live and would be false alarms:
            //   * dict_size      -- wired by #160: both engines call
            //                       checkDictSize() on dict literals (vm.cpp
            //                       OP_DICT, expressions.cpp). It used to be warned
            //                       here as well, and the warning outlived the
            //                       wiring -- printed immediately above the block
            //                       it said could not happen.
            //   * output_size    -- enforced by checkOutputSize() on every route a
            //                       foreign result takes, on both engines (A18).
            //                       It used to be a plain throw in polyglot.cpp,
            //                       on the tree-walker's sequential path only.
            //   * array_size     -- mirrored to rules_.max_array_size, which has
            //                       live consumers.
            //   * max_json_depth -- calls setMaxJsonDepth(), read by json_impl.cpp.
            //
            // That last one is why nesting_depth's message names it: the two
            // spellings are documented as the same setting and behave differently,
            // so "your key does nothing" is only half the help an operator needs.
            //
            // The checks are deliberately NOT wired in instead. They enforce at
            // HARD (exit 3, uncatchable), and 32 config sites in this repo already
            // set these keys -- including both govern-template.json copies and
            // tests/gorilla/naab-32/phases/phase1-hardening.json, which sets
            // dict_size 50 and nesting_depth 8, tight enough to block ordinary
            // data. Wiring them in would start hard-blocking configs that pass
            // today, which is a behaviour change wearing a bug fix's clothes.
            auto warnInertLimit = [&d](const char* key, const char* extra) {
                if (d.contains(key) && d[key].is_number_integer()) {
                    fprintf(stderr,
                            "[governance] Warning: \"limits.data.%s\" is parsed but not enforced — "
                            "no check reads it.%s\n", key, extra);
                }
            };
            warnInertLimit("string_length", "");
            warnInertLimit("nesting_depth",
                           " Use \"limits.data.max_json_depth\" for JSON parse depth,"
                           " which is enforced.");

            if (d.contains("array_size") && d["array_size"].is_number_integer()) { rules_.limits.data.array_size = d["array_size"].get<int>(); rules_.max_array_size = rules_.limits.data.array_size; rules_.explicitly_set.insert("limits.data.array_size"); rules_.explicitly_set.insert("max_array_size"); }
            if (d.contains("dict_size") && d["dict_size"].is_number_integer()) { rules_.limits.data.dict_size = d["dict_size"].get<int>(); rules_.explicitly_set.insert("limits.data.dict_size"); }
            if (d.contains("string_length") && d["string_length"].is_number_integer()) { rules_.limits.data.string_length = d["string_length"].get<int>(); rules_.explicitly_set.insert("limits.data.string_length"); }
            if (d.contains("nesting_depth") && d["nesting_depth"].is_number_integer()) { rules_.limits.data.nesting_depth = d["nesting_depth"].get<int>(); rules_.explicitly_set.insert("limits.data.nesting_depth"); }
            if (d.contains("max_json_depth") && d["max_json_depth"].is_number_integer()) {
                int jd = d["max_json_depth"].get<int>();
                rules_.limits.data.nesting_depth = jd;  // alias: max_json_depth -> nesting_depth
                naab::limits::setMaxJsonDepth(jd);
            }
            if (d.contains("output_size") && d["output_size"].is_number_integer()) { rules_.limits.data.output_size = d["output_size"].get<int>(); rules_.explicitly_set.insert("limits.data.output_size"); }
            if (d.contains("input_size") && d["input_size"].is_number_integer()) { rules_.limits.data.input_size = d["input_size"].get<int>(); rules_.explicitly_set.insert("limits.data.input_size"); }
        }
        if (lim.contains("code") && lim["code"].is_object()) {
            auto& c = lim["code"];
            if (c.contains("max_lines_per_block") && c["max_lines_per_block"].is_number_integer()) { rules_.limits.code.max_lines_per_block = c["max_lines_per_block"].get<int>(); rules_.explicitly_set.insert("limits.code.max_lines_per_block"); }
            if (c.contains("max_total_polyglot_lines") && c["max_total_polyglot_lines"].is_number_integer()) { rules_.limits.code.max_total_polyglot_lines = c["max_total_polyglot_lines"].get<int>(); rules_.explicitly_set.insert("limits.code.max_total_polyglot_lines"); }
            if (c.contains("max_nesting_depth") && c["max_nesting_depth"].is_number_integer()) { rules_.limits.code.max_nesting_depth = c["max_nesting_depth"].get<int>(); rules_.explicitly_set.insert("limits.code.max_nesting_depth"); }
        }
        if (lim.contains("rate") && lim["rate"].is_object()) {
            auto& r = lim["rate"];
            if (r.contains("max_polyglot_per_second") && r["max_polyglot_per_second"].is_number_integer()) { rules_.limits.rate.max_polyglot_per_second = r["max_polyglot_per_second"].get<int>(); rules_.explicitly_set.insert("limits.rate.max_polyglot_per_second"); }
            if (r.contains("max_stdlib_calls_per_second") && r["max_stdlib_calls_per_second"].is_number_integer()) { rules_.limits.rate.max_stdlib_calls_per_second = r["max_stdlib_calls_per_second"].get<int>(); rules_.explicitly_set.insert("limits.rate.max_stdlib_calls_per_second"); }
            if (r.contains("max_file_ops_per_second") && r["max_file_ops_per_second"].is_number_integer()) { rules_.limits.rate.max_file_ops_per_second = r["max_file_ops_per_second"].get<int>(); rules_.explicitly_set.insert("limits.rate.max_file_ops_per_second"); }
            if (r.contains("cooldown_on_limit_ms") && r["cooldown_on_limit_ms"].is_number_integer()) { rules_.limits.rate.cooldown_on_limit_ms = r["cooldown_on_limit_ms"].get<int>(); rules_.explicitly_set.insert("limits.rate.cooldown_on_limit_ms"); }
        }
    }

    // Clamp all limits fields: negative → 0 (0 = unlimited/disabled, matches > 0 guards)
    auto clamp0 = [](int& v) { if (v < 0) v = 0; };
    clamp0(rules_.limits.timeout.global);
    clamp0(rules_.limits.timeout.per_block);
    clamp0(rules_.limits.timeout.total_polyglot);
    clamp0(rules_.limits.memory.per_block_mb);
    clamp0(rules_.limits.memory.total_mb);
    clamp0(rules_.limits.execution.call_depth);
    clamp0(rules_.limits.execution.loop_iterations);
    clamp0(rules_.limits.execution.polyglot_blocks);
    clamp0(rules_.limits.execution.parallel_blocks);
    clamp0(rules_.limits.execution.total_executions);
    clamp0(rules_.limits.data.array_size);
    clamp0(rules_.limits.data.dict_size);
    clamp0(rules_.limits.data.string_length);
    clamp0(rules_.limits.data.nesting_depth);
    clamp0(rules_.limits.data.output_size);
    clamp0(rules_.limits.code.max_lines_per_block);
    clamp0(rules_.limits.code.max_total_polyglot_lines);
    clamp0(rules_.limits.code.max_nesting_depth);
    clamp0(rules_.limits.rate.max_polyglot_per_second);
    clamp0(rules_.limits.rate.max_stdlib_calls_per_second);
    clamp0(rules_.limits.rate.max_file_ops_per_second);
    clamp0(rules_.limits.rate.cooldown_on_limit_ms);
    clamp0(rules_.timeout_seconds);
    clamp0(rules_.max_call_depth);
    clamp0(rules_.max_array_size);
    clamp0(rules_.memory_limit_mb);
    clamp0(rules_.runtime.timeout);
    clamp0(rules_.api.timeout);

    // V3 Requirements (expanded objects)
    if (j.contains("requirements") && j["requirements"].is_object()) {
        auto& req = j["requirements"];
        if (req.contains("main_block") && req["main_block"].is_object()) {
            auto& mb = req["main_block"];
            warnEnableNeedsLevel(mb, "requirements", "main_block");
            rules_.explicitly_set.insert("requirements.main_block");
            if (mb.contains("level")) {
                auto lv = parseLevelOnly(mb["level"]);
                rules_.requirements.main_block.enabled = true;
                rules_.requirements.main_block.level = lv;
                rules_.require_main_block = true;
                rules_.main_block_level = lv;
            }
            if (mb.contains("message") && mb["message"].is_string()) rules_.requirements.main_block.message = mb["message"].get<std::string>();
            parseRationale(mb, rules_.requirements.main_block.rationale);
        }
        if (req.contains("error_handling") && req["error_handling"].is_object()) {
            auto& eh = req["error_handling"];
            // Asked for = the shapes that would enable it if it existed: a
            // level, or enabled:true. {enabled:false} alone asks for nothing.
            const bool eh_asked = eh.contains("level") ||
                (eh.contains("enabled") && eh["enabled"].is_boolean() && eh["enabled"].get<bool>());
            if (eh_asked)
                warnUnimplementedRequirement("error_handling",
                    "code without try/catch is not blocked");
            rules_.explicitly_set.insert("requirements.error_handling");
            if (eh.contains("level")) {
                auto lv = parseLevelOnly(eh["level"]);
                rules_.requirements.error_handling.enabled = true;
                rules_.requirements.error_handling.level = lv;
                rules_.require_error_handling = true;
                rules_.error_handling_level = lv;
            }
            if (eh.contains("require_try_catch") && eh["require_try_catch"].is_boolean()) rules_.requirements.error_handling.require_try_catch = eh["require_try_catch"].get<bool>();
            if (eh.contains("require_catch_body") && eh["require_catch_body"].is_boolean()) rules_.requirements.error_handling.require_catch_body = eh["require_catch_body"].get<bool>();
            parseRationale(eh, rules_.requirements.error_handling.rationale);
        }
        if (req.contains("naming_conventions") && req["naming_conventions"].is_object()) {
            auto& nc = req["naming_conventions"];
            const bool nc_off = nc.contains("enabled") && nc["enabled"].is_boolean() &&
                                !nc["enabled"].get<bool>();
            if (!nc_off)
                warnUnimplementedRequirement("naming_conventions",
                    "no naming convention is checked in NAAb or polyglot code");
            rules_.requirements.naming_conventions.enabled = true;
            rules_.explicitly_set.insert("requirements.naming_conventions");
            if (nc.contains("level")) { auto lv = parseLevelOnly(nc["level"]); rules_.requirements.naming_conventions.level = lv; }
            if (nc.contains("variables") && nc["variables"].is_string()) rules_.requirements.naming_conventions.variables = nc["variables"].get<std::string>();
            if (nc.contains("functions") && nc["functions"].is_string()) rules_.requirements.naming_conventions.functions = nc["functions"].get<std::string>();
            if (nc.contains("check_naab_code") && nc["check_naab_code"].is_boolean()) rules_.requirements.naming_conventions.check_naab_code = nc["check_naab_code"].get<bool>();
            if (nc.contains("check_polyglot_code") && nc["check_polyglot_code"].is_boolean()) rules_.requirements.naming_conventions.check_polyglot_code = nc["check_polyglot_code"].get<bool>();
        }
    }

    // V3 Restrictions (expanded objects)
    if (j.contains("restrictions") && j["restrictions"].is_object()) {
        auto& res = j["restrictions"];

        // Six of the twelve restrictions.* sub-blocks enable themselves from the
        // mere PRESENCE of the block and never read "enabled" at all, so writing
        //     "restrictions": {"crypto": {"enabled": false}}
        // does not disable the check -- it turns it ON, identically to writing
        // true. The only way to leave one off is to omit the block. The other
        // five (vcs_secret_extraction, obfuscation, data_exfiltration,
        // resource_abuse, information_disclosure) DO read the key and disable
        // properly, so the same JSON means opposite things depending on which
        // sibling it is written under, and an operator cannot learn the rule
        // from one example.
        //
        // The value is deliberately NOT honoured here. Making all twelve read
        // the key is a loosening: every config carrying "enabled": false today
        // is being enforced, and would silently stop being enforced on upgrade.
        // That is the same trade rejected for default-on secret scanning, in
        // the other direction. What is actually wrong is the silence -- the
        // operator believes they turned something off -- so the silence is what
        // gets fixed, additively, with no change to what is enforced.
        auto warnIgnoredEnable = [](const nlohmann::json& blk, const char* name) {
            if (blk.contains("enabled") && blk["enabled"].is_boolean() &&
                !blk["enabled"].get<bool>()) {
                fprintf(stderr,
                        "[governance] Warning: \"restrictions.%s.enabled\": false has no effect — "
                        "this check is enabled by the presence of its block. "
                        "Remove the \"%s\" block to leave it disabled.\n",
                        name, name);
            }
        };

        if (res.contains("polyglot_output") && res["polyglot_output"].is_object()) {
            auto& po = res["polyglot_output"];
            if (po.contains("format") && po["format"].is_string()) { rules_.restrictions.polyglot_output.format = po["format"].get<std::string>(); rules_.polyglot_output = rules_.restrictions.polyglot_output.format; rules_.explicitly_set.insert("restrictions.polyglot_output.format"); }
            if (po.contains("max_size") && po["max_size"].is_number_integer()) { rules_.restrictions.polyglot_output.max_size = po["max_size"].get<int>(); rules_.explicitly_set.insert("restrictions.polyglot_output.max_size"); }
            if (po.contains("validate_json") && po["validate_json"].is_boolean()) { rules_.restrictions.polyglot_output.validate_json = po["validate_json"].get<bool>(); rules_.explicitly_set.insert("restrictions.polyglot_output.validate_json"); }
            if (po.contains("require_structured") && po["require_structured"].is_boolean()) { rules_.restrictions.polyglot_output.require_structured = po["require_structured"].get<bool>(); rules_.explicitly_set.insert("restrictions.polyglot_output.require_structured"); }
        }
        if (res.contains("dangerous_calls") && res["dangerous_calls"].is_object()) {
            auto& dc = res["dangerous_calls"];
            warnIgnoredEnable(dc, "dangerous_calls");
            rules_.restrictions.dangerous_calls.enabled = true;
            rules_.explicitly_set.insert("restrictions.dangerous_calls");
            rules_.restrict_dangerous_calls = true;
            if (dc.contains("level")) { auto lv = parseLevelOnly(dc["level"]); rules_.restrictions.dangerous_calls.level = lv; rules_.dangerous_calls_level = lv; }
            if (dc.contains("allowlist")) for (auto& a : dc["allowlist"]) if (a.is_string()) rules_.restrictions.dangerous_calls.allowlist.push_back(a.get<std::string>());
            if (dc.contains("blocklist_extra")) for (auto& b : dc["blocklist_extra"]) if (b.is_string()) rules_.restrictions.dangerous_calls.blocklist_extra.push_back(b.get<std::string>());
            parseRationale(dc, rules_.restrictions.dangerous_calls.rationale);
        }
        if (res.contains("shell_injection") && res["shell_injection"].is_object()) {
            auto& si = res["shell_injection"];
            warnIgnoredEnable(si, "shell_injection");
            rules_.restrictions.shell_injection.enabled = true;
            rules_.explicitly_set.insert("restrictions.shell_injection");
            if (si.contains("level")) { auto lv = parseLevelOnly(si["level"]); rules_.restrictions.shell_injection.level = lv; }
            if (si.contains("patterns")) for (auto& p : si["patterns"]) if (p.is_string()) rules_.restrictions.shell_injection.patterns.push_back(p.get<std::string>());
            parseRationale(si, rules_.restrictions.shell_injection.rationale);
        }
        if (res.contains("privilege_escalation") && res["privilege_escalation"].is_object()) {
            auto& pe = res["privilege_escalation"];
            warnIgnoredEnable(pe, "privilege_escalation");
            rules_.restrictions.privilege_escalation.enabled = true;
            rules_.explicitly_set.insert("restrictions.privilege_escalation");
            if (pe.contains("level")) { auto lv = parseLevelOnly(pe["level"]); rules_.restrictions.privilege_escalation.level = lv; }
            if (pe.contains("block_sudo") && pe["block_sudo"].is_boolean()) rules_.restrictions.privilege_escalation.block_sudo = pe["block_sudo"].get<bool>();
            if (pe.contains("block_su") && pe["block_su"].is_boolean()) rules_.restrictions.privilege_escalation.block_su = pe["block_su"].get<bool>();
            parseRationale(pe, rules_.restrictions.privilege_escalation.rationale);
        }
        if (res.contains("code_injection") && res["code_injection"].is_object()) {
            auto& ci = res["code_injection"];
            warnIgnoredEnable(ci, "code_injection");
            rules_.restrictions.code_injection.enabled = true;
            rules_.explicitly_set.insert("restrictions.code_injection");
            if (ci.contains("level")) { auto lv = parseLevelOnly(ci["level"]); rules_.restrictions.code_injection.level = lv; }
            if (ci.contains("block_dynamic_code_gen") && ci["block_dynamic_code_gen"].is_boolean()) rules_.restrictions.code_injection.block_dynamic_code_gen = ci["block_dynamic_code_gen"].get<bool>();
            if (ci.contains("block_sql_injection_patterns") && ci["block_sql_injection_patterns"].is_boolean()) rules_.restrictions.code_injection.block_sql_injection_patterns = ci["block_sql_injection_patterns"].get<bool>();
            if (ci.contains("block_command_injection") && ci["block_command_injection"].is_boolean()) rules_.restrictions.code_injection.block_command_injection = ci["block_command_injection"].get<bool>();
            if (ci.contains("block_template_injection") && ci["block_template_injection"].is_boolean()) rules_.restrictions.code_injection.block_template_injection = ci["block_template_injection"].get<bool>();
            if (ci.contains("block_xpath_injection") && ci["block_xpath_injection"].is_boolean()) rules_.restrictions.code_injection.block_xpath_injection = ci["block_xpath_injection"].get<bool>();
            if (ci.contains("block_ldap_injection") && ci["block_ldap_injection"].is_boolean()) rules_.restrictions.code_injection.block_ldap_injection = ci["block_ldap_injection"].get<bool>();
            parseRationale(ci, rules_.restrictions.code_injection.rationale);
        }
        if (res.contains("crypto") && res["crypto"].is_object()) {
            auto& cr = res["crypto"];
            warnIgnoredEnable(cr, "crypto");
            rules_.restrictions.crypto.enabled = true;
            rules_.explicitly_set.insert("restrictions.crypto");
            if (cr.contains("level")) { auto lv = parseLevelOnly(cr["level"]); rules_.restrictions.crypto.level = lv; }
            if (cr.contains("weak_hashes")) for (auto& h : cr["weak_hashes"]) if (h.is_string()) rules_.restrictions.crypto.weak_hashes.push_back(h.get<std::string>());
            if (cr.contains("weak_ciphers")) for (auto& c : cr["weak_ciphers"]) if (c.is_string()) rules_.restrictions.crypto.weak_ciphers.push_back(c.get<std::string>());
            parseRationale(cr, rules_.restrictions.crypto.rationale);
        }
        if (res.contains("vcs_secret_extraction") && res["vcs_secret_extraction"].is_object()) {
            auto& vs = res["vcs_secret_extraction"];
            rules_.explicitly_set.insert("restrictions.vcs_secret_extraction");
            if (vs.contains("enabled") && vs["enabled"].is_boolean()) rules_.restrictions.vcs_secret_extraction.enabled = vs["enabled"].get<bool>();
            if (vs.contains("level")) { auto lv = parseLevelOnly(vs["level"]); rules_.restrictions.vcs_secret_extraction.level = lv; }
            parseRationale(vs, rules_.restrictions.vcs_secret_extraction.rationale);
        }
        if (res.contains("obfuscation") && res["obfuscation"].is_object()) {
            auto& ob = res["obfuscation"];
            rules_.explicitly_set.insert("restrictions.obfuscation");
            if (ob.contains("enabled") && ob["enabled"].is_boolean()) rules_.restrictions.obfuscation.enabled = ob["enabled"].get<bool>();
            if (ob.contains("level")) { auto lv = parseLevelOnly(ob["level"]); rules_.restrictions.obfuscation.level = lv; }
            parseRationale(ob, rules_.restrictions.obfuscation.rationale);
        }
        if (res.contains("imports") && res["imports"].is_object()) {
            auto& im = res["imports"];
            warnIgnoredEnable(im, "imports");
            rules_.restrictions.imports.enabled = true;
            rules_.explicitly_set.insert("restrictions.imports");
            if (im.contains("level")) { auto lv = parseLevelOnly(im["level"]); rules_.restrictions.imports.level = lv; }
            if (im.contains("mode") && im["mode"].is_string()) rules_.restrictions.imports.mode = im["mode"].get<std::string>();
            if (im.contains("blocked") && im["blocked"].is_object())
                for (auto& [lang, arr] : im["blocked"].items())
                    for (auto& v : arr) if (v.is_string()) rules_.restrictions.imports.blocked[lang].push_back(v.get<std::string>());
            if (im.contains("allowed") && im["allowed"].is_object())
                for (auto& [lang, arr] : im["allowed"].items())
                    for (auto& v : arr) if (v.is_string()) rules_.restrictions.imports.allowed[lang].push_back(v.get<std::string>());
            parseRationale(im, rules_.restrictions.imports.rationale);
        }
        if (res.contains("data_exfiltration") && res["data_exfiltration"].is_object()) {
            auto& de = res["data_exfiltration"];
            rules_.explicitly_set.insert("restrictions.data_exfiltration");
            if (de.contains("enabled") && de["enabled"].is_boolean()) rules_.restrictions.data_exfiltration.enabled = de["enabled"].get<bool>();
            if (de.contains("level")) { auto lv = parseLevelOnly(de["level"]); rules_.restrictions.data_exfiltration.level = lv; }
            if (de.contains("block_base64_encode_secrets") && de["block_base64_encode_secrets"].is_boolean()) rules_.restrictions.data_exfiltration.block_base64_encode_secrets = de["block_base64_encode_secrets"].get<bool>();
            if (de.contains("block_hex_encode_secrets") && de["block_hex_encode_secrets"].is_boolean()) rules_.restrictions.data_exfiltration.block_hex_encode_secrets = de["block_hex_encode_secrets"].get<bool>();
            if (de.contains("block_network_exfil") && de["block_network_exfil"].is_boolean()) rules_.restrictions.data_exfiltration.block_network_exfil = de["block_network_exfil"].get<bool>();
            if (de.contains("block_socket_exfil") && de["block_socket_exfil"].is_boolean()) rules_.restrictions.data_exfiltration.block_socket_exfil = de["block_socket_exfil"].get<bool>();
            if (de.contains("block_encoding_chains") && de["block_encoding_chains"].is_boolean()) rules_.restrictions.data_exfiltration.block_encoding_chains = de["block_encoding_chains"].get<bool>();
            if (de.contains("patterns") && de["patterns"].is_array()) {
                for (const auto& p : de["patterns"]) {
                    if (p.is_string()) rules_.restrictions.data_exfiltration.patterns.push_back(p.get<std::string>());
                }
            }
            parseRationale(de, rules_.restrictions.data_exfiltration.rationale);
        }
        if (res.contains("resource_abuse") && res["resource_abuse"].is_object()) {
            auto& ra = res["resource_abuse"];
            rules_.explicitly_set.insert("restrictions.resource_abuse");
            if (ra.contains("enabled") && ra["enabled"].is_boolean()) rules_.restrictions.resource_abuse.enabled = ra["enabled"].get<bool>();
            if (ra.contains("level")) { auto lv = parseLevelOnly(ra["level"]); rules_.restrictions.resource_abuse.level = lv; }
            if (ra.contains("block_fork_bomb") && ra["block_fork_bomb"].is_boolean()) rules_.restrictions.resource_abuse.block_fork_bomb = ra["block_fork_bomb"].get<bool>();
            if (ra.contains("block_disk_filling") && ra["block_disk_filling"].is_boolean()) rules_.restrictions.resource_abuse.block_disk_filling = ra["block_disk_filling"].get<bool>();
            parseRationale(ra, rules_.restrictions.resource_abuse.rationale);
        }
        if (res.contains("information_disclosure") && res["information_disclosure"].is_object()) {
            auto& id = res["information_disclosure"];
            rules_.explicitly_set.insert("restrictions.information_disclosure");
            if (id.contains("enabled") && id["enabled"].is_boolean()) rules_.restrictions.information_disclosure.enabled = id["enabled"].get<bool>();
            if (id.contains("level")) { auto lv = parseLevelOnly(id["level"]); rules_.restrictions.information_disclosure.level = lv; }
            if (id.contains("block_env_dump") && id["block_env_dump"].is_boolean()) rules_.restrictions.information_disclosure.block_env_dump = id["block_env_dump"].get<bool>();
            if (id.contains("block_process_listing") && id["block_process_listing"].is_boolean()) rules_.restrictions.information_disclosure.block_process_listing = id["block_process_listing"].get<bool>();
            if (id.contains("block_system_info_leak") && id["block_system_info_leak"].is_boolean()) rules_.restrictions.information_disclosure.block_system_info_leak = id["block_system_info_leak"].get<bool>();
            parseRationale(id, rules_.restrictions.information_disclosure.rationale);
        }
    }

    // V3 Code Quality (expanded objects with per-check configs)
    if (j.contains("code_quality") && j["code_quality"].is_object()) {
        auto& cq = j["code_quality"];

        // no_secrets (expanded)
        if (cq.contains("no_secrets") && cq["no_secrets"].is_object()) { rules_.explicitly_set.insert("code_quality.no_secrets");
            auto& ns = cq["no_secrets"];
            rules_.code_quality.no_secrets.enabled = true;
            rules_.no_secrets = true;
            if (ns.contains("level")) { auto lv = parseLevelOnly(ns["level"]); rules_.code_quality.no_secrets.level = lv; rules_.no_secrets_level = lv; }
            if (ns.contains("allowlist")) for (auto& a : ns["allowlist"]) if (a.is_string()) rules_.code_quality.no_secrets.allowlist.push_back(a.get<std::string>());
            if (ns.contains("entropy_check") && ns["entropy_check"].is_object()) {
                auto& ec = ns["entropy_check"];
                rules_.code_quality.no_secrets.entropy_check.enabled = true;
                if (ec.contains("threshold") && ec["threshold"].is_number()) rules_.code_quality.no_secrets.entropy_check.threshold = ec["threshold"].get<double>();
                if (ec.contains("min_length") && ec["min_length"].is_number_integer()) rules_.code_quality.no_secrets.entropy_check.min_length = ec["min_length"].get<int>();
            }
            if (ns.contains("suspicious_variable_names") && ns["suspicious_variable_names"].is_object()) {
                auto& sv = ns["suspicious_variable_names"];
                if (sv.contains("enabled") && sv["enabled"].is_boolean()) rules_.code_quality.no_secrets.suspicious_variable_names.enabled = sv["enabled"].get<bool>();
                if (sv.contains("names")) for (auto& n : sv["names"]) if (n.is_string()) rules_.code_quality.no_secrets.suspicious_variable_names.names.push_back(n.get<std::string>());
            }
            parseRationale(ns, rules_.code_quality.no_secrets.rationale);
        }

        // no_placeholders (expanded)
        if (cq.contains("no_placeholders") && cq["no_placeholders"].is_object()) { rules_.explicitly_set.insert("code_quality.no_placeholders");
            auto& np = cq["no_placeholders"];
            rules_.code_quality.no_placeholders.enabled = true;
            rules_.no_placeholders = true;
            if (np.contains("level")) { auto lv = parseLevelOnly(np["level"]); rules_.code_quality.no_placeholders.level = lv; rules_.no_placeholders_level = lv; }
            if (np.contains("markers")) { rules_.code_quality.no_placeholders.markers.clear(); for (auto& m : np["markers"]) if (m.is_string()) rules_.code_quality.no_placeholders.markers.push_back(m.get<std::string>()); }
            if (np.contains("custom_markers")) for (auto& m : np["custom_markers"]) if (m.is_string()) rules_.code_quality.no_placeholders.custom_markers.push_back(m.get<std::string>());
            if (np.contains("case_sensitive") && np["case_sensitive"].is_boolean()) rules_.code_quality.no_placeholders.case_sensitive = np["case_sensitive"].get<bool>();
            parseRationale(np, rules_.code_quality.no_placeholders.rationale);
        }

        // New code quality checks
        auto loadSimpleCheck = [&](const std::string& key, auto& config) {
            if (cq.contains(key)) {
                rules_.explicitly_set.insert("code_quality." + key);
                if (cq[key].is_boolean() || cq[key].is_string()) {
                    auto [en, lv] = parseEnforcementLevel(cq[key]);
                    config.enabled = en;
                    config.level = lv;
                } else if (cq[key].is_object()) {
                    // Presence of an object means "configure and enable", and an
                    // explicit `enabled` inside it is NOT read -- so
                    // `{"enabled": false}` turns the check ON, the inverse of what
                    // the operator wrote. Both copies of govern-template.json ship
                    // `no_hardcoded_urls: {"enabled": false}` and
                    // `no_hardcoded_ips: {"enabled": false}`, so the shipped
                    // template enables the two checks it documents as off.
                    //
                    // The value is deliberately NOT honoured, for the reason given
                    // at the restrictions.* block above: honouring it is a
                    // LOOSENING -- every config carrying "enabled": false today is
                    // being enforced and would silently stop on upgrade. This was
                    // briefly fixed the other way, which disabled two checks in
                    // both templates and made the same JSON mean opposite things in
                    // code_quality and restrictions -- the exact confusion that
                    // comment exists to complain about. The silence is the defect;
                    // the silence is what gets fixed.
                    config.enabled = true;
                    auto& obj = cq[key];
                    warnIgnoredEnableFlag(obj, "code_quality", key.c_str());
                    if (obj.contains("level")) { auto lv = parseLevelOnly(obj["level"]); config.level = lv; }
                    if (obj.contains("patterns"))
                        for (auto& p : obj["patterns"]) if (p.is_string()) config.patterns.push_back(p.get<std::string>());
                    // A105 (decision 16): custom_patterns ADD to the check's
                    // patterns (the built-in ones, or `patterns` when given),
                    // as no_oversimplification's and no_incomplete_logic's do.
                    // They were pushed into `patterns`, which replaces the
                    // built-in list, so extending a check switched its
                    // defaults off.
                    if (obj.contains("custom_patterns"))
                        for (auto& p : obj["custom_patterns"]) if (p.is_string()) config.custom_patterns.push_back(p.get<std::string>());
                    parseRationale(obj, config.rationale);
                }
            }
        };

        loadSimpleCheck("no_temporary_code", rules_.code_quality.no_temporary_code);
        loadSimpleCheck("no_simulation_markers", rules_.code_quality.no_simulation_markers);
        loadSimpleCheck("no_dead_code", rules_.code_quality.no_dead_code);
        loadSimpleCheck("no_debug_artifacts", rules_.code_quality.no_debug_artifacts);
        loadSimpleCheck("no_unsafe_deserialization", rules_.code_quality.no_unsafe_deserialization);
        loadSimpleCheck("no_sql_injection", rules_.code_quality.no_sql_injection);
        loadSimpleCheck("no_path_traversal", rules_.code_quality.no_path_traversal);
        loadSimpleCheck("no_hardcoded_urls", rules_.code_quality.no_hardcoded_urls);
        loadSimpleCheck("no_hardcoded_ips", rules_.code_quality.no_hardcoded_ips);

        // semantic_checks
        if (cq.contains("semantic_checks")) { rules_.explicitly_set.insert("code_quality.semantic_checks");
            if (cq["semantic_checks"].is_boolean() || cq["semantic_checks"].is_string()) {
                auto [en, lv] = parseEnforcementLevel(cq["semantic_checks"]);
                rules_.code_quality.semantic_checks.enabled = en;
                rules_.code_quality.semantic_checks.level = lv;
            } else if (cq["semantic_checks"].is_object()) {
                auto& sc = cq["semantic_checks"];
                rules_.code_quality.semantic_checks.enabled = true;
                if (sc.contains("level")) { auto lv = parseLevelOnly(sc["level"]); rules_.code_quality.semantic_checks.level = lv; }
                if (sc.contains("check_imports") && sc["check_imports"].is_boolean()) rules_.code_quality.semantic_checks.check_imports = sc["check_imports"].get<bool>();
                if (sc.contains("check_api_signatures") && sc["check_api_signatures"].is_boolean()) rules_.code_quality.semantic_checks.check_api_signatures = sc["check_api_signatures"].get<bool>();
                if (sc.contains("check_shell_syntax") && sc["check_shell_syntax"].is_boolean()) rules_.code_quality.semantic_checks.check_shell_syntax = sc["check_shell_syntax"].get<bool>();
                if (sc.contains("check_dangerous_eval") && sc["check_dangerous_eval"].is_boolean()) rules_.code_quality.semantic_checks.check_dangerous_eval = sc["check_dangerous_eval"].get<bool>();
                parseRationale(sc, rules_.code_quality.semantic_checks.rationale);
            }
        }

        // intent_validation
        if (cq.contains("intent_validation") && cq["intent_validation"].is_object()) {
            auto& iv = cq["intent_validation"];
            rules_.code_quality.intent_validation.enabled = true;
            rules_.explicitly_set.insert("code_quality.intent_validation");
            if (iv.contains("enabled") && iv["enabled"].is_boolean()) rules_.code_quality.intent_validation.enabled = iv["enabled"].get<bool>();
            if (iv.contains("required") && iv["required"].is_boolean()) rules_.code_quality.intent_validation.required = iv["required"].get<bool>();
            if (iv.contains("level")) { auto lv = parseLevelOnly(iv["level"]); rules_.code_quality.intent_validation.level = lv; }
            if (iv.contains("missing_level")) { auto lv = parseLevelOnly(iv["missing_level"]); rules_.code_quality.intent_validation.missing_level = lv; }
            if (iv.contains("mode") && iv["mode"].is_string()) rules_.code_quality.intent_validation.mode = iv["mode"].get<std::string>();
            if (iv.contains("min_function_lines") && iv["min_function_lines"].is_number_integer()) rules_.code_quality.intent_validation.min_function_lines = iv["min_function_lines"].get<int>();
            if (iv.contains("min_overlap") && iv["min_overlap"].is_number())
                rules_.code_quality.intent_validation.min_overlap =
                    std::max(0.0, std::min(1.0, iv["min_overlap"].get<double>()));
            if (iv.contains("exempt_functions")) {
                for (auto& f : iv["exempt_functions"])
                    if (f.is_string()) rules_.code_quality.intent_validation.exempt_functions.push_back(f.get<std::string>());
            }
            if (iv.contains("project_intent") && iv["project_intent"].is_string())
                rules_.code_quality.intent_validation.project_intent = iv["project_intent"].get<std::string>();
            if (iv.contains("function_intents") && iv["function_intents"].is_object()) {
                for (auto& [name, intent] : iv["function_intents"].items())
                    rules_.code_quality.intent_validation.function_intents[name] = (intent.is_string() ? intent.get<std::string>() : std::string());
            }
            parseRationale(iv, rules_.code_quality.intent_validation.rationale);
        }

        // no_pii
        if (cq.contains("no_pii")) { rules_.explicitly_set.insert("code_quality.no_pii");
            if (cq["no_pii"].is_boolean() || cq["no_pii"].is_string()) {
                auto [en, lv] = parseEnforcementLevel(cq["no_pii"]);
                rules_.code_quality.no_pii.enabled = en;
                rules_.code_quality.no_pii.level = lv;
            } else if (cq["no_pii"].is_object()) {
                auto& pii = cq["no_pii"];
                rules_.code_quality.no_pii.enabled = true;
                warnIgnoredEnableFlag(pii, "code_quality", "no_pii");
                if (pii.contains("level")) { auto lv = parseLevelOnly(pii["level"]); rules_.code_quality.no_pii.level = lv; }
                if (pii.contains("detect_ssn") && pii["detect_ssn"].is_boolean()) rules_.code_quality.no_pii.detect_ssn = pii["detect_ssn"].get<bool>();
                if (pii.contains("detect_credit_card") && pii["detect_credit_card"].is_boolean()) rules_.code_quality.no_pii.detect_credit_card = pii["detect_credit_card"].get<bool>();
                if (pii.contains("detect_email") && pii["detect_email"].is_boolean()) rules_.code_quality.no_pii.detect_email = pii["detect_email"].get<bool>();
                if (pii.contains("detect_phone") && pii["detect_phone"].is_boolean()) rules_.code_quality.no_pii.detect_phone = pii["detect_phone"].get<bool>();
                if (pii.contains("detect_ip_address") && pii["detect_ip_address"].is_boolean()) rules_.code_quality.no_pii.detect_ip_address = pii["detect_ip_address"].get<bool>();
                if (pii.contains("mask_in_errors") && pii["mask_in_errors"].is_boolean()) rules_.code_quality.no_pii.mask_in_errors = pii["mask_in_errors"].get<bool>();
                if (pii.contains("allowlist_patterns")) for (auto& a : pii["allowlist_patterns"]) if (a.is_string()) rules_.code_quality.no_pii.allowlist_patterns.push_back(a.get<std::string>());
                parseRationale(pii, rules_.code_quality.no_pii.rationale);
            }
        }

        // no_mock_data
        if (cq.contains("no_mock_data") && cq["no_mock_data"].is_object()) { rules_.explicitly_set.insert("code_quality.no_mock_data");
            auto& md = cq["no_mock_data"];
            rules_.code_quality.no_mock_data.enabled = true;
            warnIgnoredEnableFlag(md, "code_quality", "no_mock_data");
            if (md.contains("level")) { auto lv = parseLevelOnly(md["level"]); rules_.code_quality.no_mock_data.level = lv; }
            if (md.contains("variable_prefixes")) for (auto& p : md["variable_prefixes"]) if (p.is_string()) rules_.code_quality.no_mock_data.variable_prefixes.push_back(p.get<std::string>());
            if (md.contains("function_prefixes")) for (auto& p : md["function_prefixes"]) if (p.is_string()) rules_.code_quality.no_mock_data.function_prefixes.push_back(p.get<std::string>());
            if (md.contains("literal_patterns")) for (auto& p : md["literal_patterns"]) if (p.is_string()) rules_.code_quality.no_mock_data.literal_patterns.push_back(p.get<std::string>());
            if (md.contains("ignore_in_test_context") && md["ignore_in_test_context"].is_boolean()) rules_.code_quality.no_mock_data.ignore_in_test_context = md["ignore_in_test_context"].get<bool>();
            parseRationale(md, rules_.code_quality.no_mock_data.rationale);
        } else if (cq.contains("no_mock_data")) { rules_.explicitly_set.insert("code_quality.no_mock_data");
            auto [en, lv] = parseEnforcementLevel(cq["no_mock_data"]);
            rules_.code_quality.no_mock_data.enabled = en;
            rules_.code_quality.no_mock_data.level = lv;
        }

        // no_apologetic_language
        if (cq.contains("no_apologetic_language")) { rules_.explicitly_set.insert("code_quality.no_apologetic_language");
            if (cq["no_apologetic_language"].is_boolean() || cq["no_apologetic_language"].is_string()) {
                auto [en, lv] = parseEnforcementLevel(cq["no_apologetic_language"]);
                rules_.code_quality.no_apologetic_language.enabled = en;
                rules_.code_quality.no_apologetic_language.level = lv;
            } else if (cq["no_apologetic_language"].is_object()) {
                auto& al = cq["no_apologetic_language"];
                rules_.code_quality.no_apologetic_language.enabled = true;
                warnIgnoredEnableFlag(al, "code_quality", "no_apologetic_language");
                if (al.contains("level")) { auto lv = parseLevelOnly(al["level"]); rules_.code_quality.no_apologetic_language.level = lv; }
                if (al.contains("scan_comments_only") && al["scan_comments_only"].is_boolean()) rules_.code_quality.no_apologetic_language.scan_comments_only = al["scan_comments_only"].get<bool>();
                if (al.contains("scan_strings") && al["scan_strings"].is_boolean()) rules_.code_quality.no_apologetic_language.scan_strings = al["scan_strings"].get<bool>();
                parseRationale(al, rules_.code_quality.no_apologetic_language.rationale);
            }
        }

        // max_complexity
        if (cq.contains("max_complexity") && cq["max_complexity"].is_object()) { rules_.explicitly_set.insert("code_quality.max_complexity");
            auto& mc = cq["max_complexity"];
            rules_.code_quality.max_complexity.enabled = true;
            warnIgnoredEnableFlag(mc, "code_quality", "max_complexity");
            if (mc.contains("level")) { auto lv = parseLevelOnly(mc["level"]); rules_.code_quality.max_complexity.level = lv; }
            if (mc.contains("max_lines_per_block") && mc["max_lines_per_block"].is_number_integer()) rules_.code_quality.max_complexity.max_lines_per_block = mc["max_lines_per_block"].get<int>();
            if (mc.contains("max_nesting_depth") && mc["max_nesting_depth"].is_number_integer()) rules_.code_quality.max_complexity.max_nesting_depth = mc["max_nesting_depth"].get<int>();
            if (mc.contains("max_parameters") && mc["max_parameters"].is_number_integer()) rules_.code_quality.max_complexity.max_parameters = mc["max_parameters"].get<int>();
            parseRationale(mc, rules_.code_quality.max_complexity.rationale);
        }

        // encoding
        if (cq.contains("encoding") && cq["encoding"].is_object()) { rules_.explicitly_set.insert("code_quality.encoding");
            auto& enc = cq["encoding"];
            rules_.code_quality.encoding.enabled = true;
            warnIgnoredEnableFlag(enc, "code_quality", "encoding");
            if (enc.contains("level")) { auto lv = parseLevelOnly(enc["level"]); rules_.code_quality.encoding.level = lv; }
            if (enc.contains("block_null_bytes") && enc["block_null_bytes"].is_boolean()) rules_.code_quality.encoding.block_null_bytes = enc["block_null_bytes"].get<bool>();
            if (enc.contains("block_unicode_bidi") && enc["block_unicode_bidi"].is_boolean()) rules_.code_quality.encoding.block_unicode_bidi = enc["block_unicode_bidi"].get<bool>();
            parseRationale(enc, rules_.code_quality.encoding.rationale);
        }

        // no_hardcoded_results (expanded)
        if (cq.contains("no_hardcoded_results") && cq["no_hardcoded_results"].is_object()) { rules_.explicitly_set.insert("code_quality.no_hardcoded_results");
            auto& hr = cq["no_hardcoded_results"];
            rules_.code_quality.no_hardcoded_results.enabled = true;
            rules_.no_hardcoded_results = true;
            if (hr.contains("level")) { auto lv = parseLevelOnly(hr["level"]); rules_.code_quality.no_hardcoded_results.level = lv; rules_.no_hardcoded_results_level = lv; }
            if (hr.contains("check_return_true_false") && hr["check_return_true_false"].is_boolean()) rules_.code_quality.no_hardcoded_results.check_return_true_false = hr["check_return_true_false"].get<bool>();
            if (hr.contains("check_dict_success_fields") && hr["check_dict_success_fields"].is_boolean()) rules_.code_quality.no_hardcoded_results.check_dict_success_fields = hr["check_dict_success_fields"].get<bool>();
            // U-014: read by checkHardcodedResults() (decision 14).
            if (hr.contains("check_dict_status_fields") && hr["check_dict_status_fields"].is_boolean()) rules_.code_quality.no_hardcoded_results.check_dict_status_fields = hr["check_dict_status_fields"].get<bool>();
            if (hr.contains("check_perfect_scores") && hr["check_perfect_scores"].is_boolean()) rules_.code_quality.no_hardcoded_results.check_perfect_scores = hr["check_perfect_scores"].get<bool>();
            parseRationale(hr, rules_.code_quality.no_hardcoded_results.rationale);
        }

        // no_oversimplification
        if (cq.contains("no_oversimplification")) { rules_.explicitly_set.insert("code_quality.no_oversimplification");
            auto& val = cq["no_oversimplification"];
            auto& os = rules_.code_quality.no_oversimplification;
            if (val.is_string()) {
                auto [en, lv] = parseEnforcementLevel(val);
                os.enabled = en; os.level = lv;
            } else if (val.is_object()) {
                os.enabled = true;
                if (val.contains("level")) { auto lv = parseLevelOnly(val["level"]); os.level = lv; }
                if (val.contains("enabled") && val["enabled"].is_boolean()) os.enabled = val["enabled"].get<bool>();
                if (val.contains("check_empty_bodies") && val["check_empty_bodies"].is_boolean()) os.check_empty_bodies = val["check_empty_bodies"].get<bool>();
                if (val.contains("check_trivial_returns") && val["check_trivial_returns"].is_boolean()) os.check_trivial_returns = val["check_trivial_returns"].get<bool>();
                if (val.contains("check_identity_functions") && val["check_identity_functions"].is_boolean()) os.check_identity_functions = val["check_identity_functions"].get<bool>();
                if (val.contains("check_not_implemented") && val["check_not_implemented"].is_boolean()) os.check_not_implemented = val["check_not_implemented"].get<bool>();
                if (val.contains("check_comment_only_bodies") && val["check_comment_only_bodies"].is_boolean()) os.check_comment_only_bodies = val["check_comment_only_bodies"].get<bool>();
                if (val.contains("check_fabricated_results") && val["check_fabricated_results"].is_boolean()) os.check_fabricated_results = val["check_fabricated_results"].get<bool>();
                if (val.contains("case_sensitive") && val["case_sensitive"].is_boolean()) os.case_sensitive = val["case_sensitive"].get<bool>();
                if (val.contains("min_function_lines") && val["min_function_lines"].is_number_integer()) os.min_function_lines = val["min_function_lines"].get<int>();
                if (val.contains("custom_patterns")) {
                    for (auto& p : val["custom_patterns"]) if (p.is_string()) os.custom_patterns.push_back(p.get<std::string>());
                }
                parseRationale(val, os.rationale);
            }
        }

        // no_incomplete_logic
        if (cq.contains("no_incomplete_logic")) { rules_.explicitly_set.insert("code_quality.no_incomplete_logic");
            auto& val = cq["no_incomplete_logic"];
            auto& il = rules_.code_quality.no_incomplete_logic;
            if (val.is_string()) {
                auto [en, lv] = parseEnforcementLevel(val);
                il.enabled = en; il.level = lv;
            } else if (val.is_object()) {
                il.enabled = true;
                if (val.contains("level")) { auto lv = parseLevelOnly(val["level"]); il.level = lv; }
                if (val.contains("enabled") && val["enabled"].is_boolean()) il.enabled = val["enabled"].get<bool>();
                if (val.contains("check_empty_catch") && val["check_empty_catch"].is_boolean()) il.check_empty_catch = val["check_empty_catch"].get<bool>();
                if (val.contains("check_swallowed_exceptions") && val["check_swallowed_exceptions"].is_boolean()) il.check_swallowed_exceptions = val["check_swallowed_exceptions"].get<bool>();
                if (val.contains("check_generic_errors") && val["check_generic_errors"].is_boolean()) il.check_generic_errors = val["check_generic_errors"].get<bool>();
                if (val.contains("check_vague_error_messages") && val["check_vague_error_messages"].is_boolean()) il.check_vague_error_messages = val["check_vague_error_messages"].get<bool>();
                if (val.contains("check_single_iteration_loops") && val["check_single_iteration_loops"].is_boolean()) il.check_single_iteration_loops = val["check_single_iteration_loops"].get<bool>();
                if (val.contains("check_bare_raise") && val["check_bare_raise"].is_boolean()) il.check_bare_raise = val["check_bare_raise"].get<bool>();
                if (val.contains("check_always_true_false") && val["check_always_true_false"].is_boolean()) il.check_always_true_false = val["check_always_true_false"].get<bool>();
                if (val.contains("check_missing_validation") && val["check_missing_validation"].is_boolean()) il.check_missing_validation = val["check_missing_validation"].get<bool>();
                if (val.contains("case_sensitive") && val["case_sensitive"].is_boolean()) il.case_sensitive = val["case_sensitive"].get<bool>();
                if (val.contains("custom_patterns")) {
                    for (auto& p : val["custom_patterns"]) if (p.is_string()) il.custom_patterns.push_back(p.get<std::string>());
                }
                if (val.contains("suppressions") && val["suppressions"].is_array()) {
                    for (auto& s : val["suppressions"]) if (s.is_string()) il.suppressions.push_back(s.get<std::string>());
                }
                parseRationale(val, il.rationale);
            }
        }

        // no_hallucinated_apis
        if (cq.contains("no_hallucinated_apis")) { rules_.explicitly_set.insert("code_quality.no_hallucinated_apis");
            auto& val = cq["no_hallucinated_apis"];
            auto& ha = rules_.code_quality.no_hallucinated_apis;
            if (val.is_string()) {
                auto [en, lv] = parseEnforcementLevel(val);
                ha.enabled = en; ha.level = lv;
            } else if (val.is_object()) {
                ha.enabled = true;
                if (val.contains("level")) { auto lv = parseLevelOnly(val["level"]); ha.level = lv; }
                if (val.contains("enabled") && val["enabled"].is_boolean()) ha.enabled = val["enabled"].get<bool>();
                if (val.contains("check_cross_language") && val["check_cross_language"].is_boolean()) ha.check_cross_language = val["check_cross_language"].get<bool>();
                if (val.contains("check_made_up_functions") && val["check_made_up_functions"].is_boolean()) ha.check_made_up_functions = val["check_made_up_functions"].get<bool>();
                if (val.contains("check_wrong_syntax") && val["check_wrong_syntax"].is_boolean()) ha.check_wrong_syntax = val["check_wrong_syntax"].get<bool>();
                if (val.contains("case_sensitive") && val["case_sensitive"].is_boolean()) ha.case_sensitive = val["case_sensitive"].get<bool>();
                auto loadPatterns = [](const nlohmann::json& obj, const std::string& key, std::vector<std::string>& out) {
                    if (obj.contains(key)) for (auto& p : obj[key]) if (p.is_string()) out.push_back(p.get<std::string>());
                };
                loadPatterns(val, "python_patterns", ha.python_patterns);
                loadPatterns(val, "javascript_patterns", ha.javascript_patterns);
                loadPatterns(val, "shell_patterns", ha.shell_patterns);
                loadPatterns(val, "go_patterns", ha.go_patterns);
                loadPatterns(val, "ruby_patterns", ha.ruby_patterns);
                loadPatterns(val, "cross_language_patterns", ha.cross_language_patterns);
                loadPatterns(val, "custom_patterns", ha.custom_patterns);
                parseRationale(val, ha.rationale);
            }
        }

        // complexity_floor
        if (cq.contains("complexity_floor")) { rules_.explicitly_set.insert("code_quality.complexity_floor");
            auto& val = cq["complexity_floor"];
            auto& cf = rules_.code_quality.complexity_floor;
            cf.enabled = true;  // Presence of section enables it
            if (val.is_object()) warnIgnoredEnableFlag(val, "code_quality", "complexity_floor");
            if (val.is_string()) {
                parseLevelIfValid(val, cf.level);
            } else if (val.is_object()) {
                if (val.contains("level")) { auto lv = parseLevelOnly(val["level"]); cf.level = lv; }
                if (val.contains("min_score") && val["min_score"].is_number_integer()) cf.min_score = val["min_score"].get<int>();
                if (val.contains("check_polyglot") && val["check_polyglot"].is_boolean()) cf.check_polyglot = val["check_polyglot"].get<bool>();
                if (val.contains("check_naab") && val["check_naab"].is_boolean()) cf.check_naab = val["check_naab"].get<bool>();
                if (val.contains("skip_if_has_polyglot_block") && val["skip_if_has_polyglot_block"].is_boolean()) cf.skip_if_has_polyglot_block = val["skip_if_has_polyglot_block"].get<bool>();
                if (val.contains("min_lines_for_check") && val["min_lines_for_check"].is_number_integer()) cf.min_lines_for_check = val["min_lines_for_check"].get<int>();
                if (val.contains("rules") && val["rules"].is_array()) {
                    for (auto& rule_json : val["rules"]) {
                        ComplexityFloorRule rule;
                        if (rule_json.contains("names") && rule_json["names"].is_array()) {
                            for (auto& n : rule_json["names"]) if (n.is_string()) rule.names.push_back(n.get<std::string>());
                        }
                        if (rule_json.contains("min_score") && rule_json["min_score"].is_number_integer()) rule.min_score = rule_json["min_score"].get<int>();
                        if (rule_json.contains("require_branching_or_loops") && rule_json["require_branching_or_loops"].is_boolean()) rule.require_branching_or_loops = rule_json["require_branching_or_loops"].get<bool>();
                        if (rule_json.contains("message") && rule_json["message"].is_string()) rule.message = rule_json["message"].get<std::string>();
                        cf.rules.push_back(std::move(rule));
                    }
                }
                // Bridge: convert target_prefixes to a rules entry if no explicit rules defined
                if (val.contains("target_prefixes") && val["target_prefixes"].is_array() && cf.rules.empty()) {
                    ComplexityFloorRule prefix_rule;
                    for (auto& p : val["target_prefixes"]) {
                        if (p.is_string()) prefix_rule.names.push_back(p.get<std::string>());
                    }
                    prefix_rule.min_score = cf.min_score;
                    prefix_rule.require_branching_or_loops = false;
                    cf.rules.push_back(std::move(prefix_rule));
                }
                if (val.contains("weights") && val["weights"].is_object()) {
                    auto& w = val["weights"];
                    cf.weights.custom = true;
                    if (w.contains("loop") && w["loop"].is_number_integer()) cf.weights.loop = std::max(0, w["loop"].get<int>());
                    if (w.contains("padding_loop") && w["padding_loop"].is_number_integer()) cf.weights.padding_loop = std::max(0, w["padding_loop"].get<int>());
                    if (w.contains("nested_loops") && w["nested_loops"].is_number_integer()) cf.weights.nested_loops = std::max(0, w["nested_loops"].get<int>());
                    if (w.contains("large_iterations") && w["large_iterations"].is_number_integer()) cf.weights.large_iterations = std::max(0, w["large_iterations"].get<int>());
                    if (w.contains("function") && w["function"].is_number_integer()) cf.weights.function = std::max(0, w["function"].get<int>());
                    if (w.contains("recursion") && w["recursion"].is_number_integer()) cf.weights.recursion = std::max(0, w["recursion"].get<int>());
                    if (w.contains("array_ops") && w["array_ops"].is_number_integer()) cf.weights.array_ops = std::max(0, w["array_ops"].get<int>());
                    if (w.contains("pipeline") && w["pipeline"].is_number_integer()) cf.weights.pipeline = std::max(0, w["pipeline"].get<int>());
                    if (w.contains("pipeline_cap") && w["pipeline_cap"].is_number_integer()) cf.weights.pipeline_cap = std::max(0, w["pipeline_cap"].get<int>());
                    if (w.contains("comprehension") && w["comprehension"].is_number_integer()) cf.weights.comprehension = std::max(0, w["comprehension"].get<int>());
                    if (w.contains("memory_alloc") && w["memory_alloc"].is_number_integer()) cf.weights.memory_alloc = std::max(0, w["memory_alloc"].get<int>());
                    if (w.contains("lifetime") && w["lifetime"].is_number_integer()) cf.weights.lifetime = std::max(0, w["lifetime"].get<int>());
                    if (w.contains("pointers") && w["pointers"].is_number_integer()) cf.weights.pointers = std::max(0, w["pointers"].get<int>());
                    if (w.contains("try_catch") && w["try_catch"].is_number_integer()) cf.weights.try_catch = std::max(0, w["try_catch"].get<int>());
                    if (w.contains("error_propagation") && w["error_propagation"].is_number_integer()) cf.weights.error_propagation = std::max(0, w["error_propagation"].get<int>());
                    if (w.contains("import") && w["import"].is_number_integer()) cf.weights.import = std::max(0, w["import"].get<int>());
                    if (w.contains("external_call") && w["external_call"].is_number_integer()) cf.weights.external_call = std::max(0, w["external_call"].get<int>());
                }
                parseRationale(val, cf.rationale);
            }
        }

        // Duplicate calls config
        if (cq.contains("duplicate_calls") && cq["duplicate_calls"].is_object()) { rules_.explicitly_set.insert("code_quality.duplicate_calls");
            auto& dc = cq["duplicate_calls"];
            if (dc.contains("enabled") && dc["enabled"].is_boolean()) rules_.code_quality.duplicate_calls.enabled = dc["enabled"].get<bool>();
            if (dc.contains("threshold") && dc["threshold"].is_number_integer()) rules_.code_quality.duplicate_calls.threshold = dc["threshold"].get<int>();
            if (dc.contains("max_entries") && dc["max_entries"].is_number_integer()) rules_.code_quality.duplicate_calls.max_entries = dc["max_entries"].get<int>();
            parseRationale(dc, rules_.code_quality.duplicate_calls.rationale);
        }

        // Polyglot try/catch config
        if (cq.contains("polyglot_try_catch") && cq["polyglot_try_catch"].is_object()) { rules_.explicitly_set.insert("code_quality.polyglot_try_catch");
            auto& ptc = cq["polyglot_try_catch"];
            if (ptc.contains("enabled") && ptc["enabled"].is_boolean()) rules_.code_quality.polyglot_try_catch.enabled = ptc["enabled"].get<bool>();
            if (ptc.contains("max_entries") && ptc["max_entries"].is_number_integer()) rules_.code_quality.polyglot_try_catch.max_entries = ptc["max_entries"].get<int>();
        }

        // Drift detection: structural regression gate
        if (cq.contains("drift_detection") && cq["drift_detection"].is_object()) { rules_.explicitly_set.insert("code_quality.drift_detection");
            auto& dd = cq["drift_detection"];
            rules_.code_quality.drift_detection.enabled = dd.value("enabled", false);
            if (dd.contains("level")) {
                auto lv = parseLevelOnly(dd["level"]);
                rules_.code_quality.drift_detection.level = lv;
            }
            if (dd.contains("baseline_path") && dd["baseline_path"].is_string()) rules_.code_quality.drift_detection.baseline_path = dd["baseline_path"].get<std::string>();
            if (dd.contains("max_function_loss") && dd["max_function_loss"].is_number()) rules_.code_quality.drift_detection.max_function_loss = dd["max_function_loss"].get<double>();
            if (dd.contains("max_loc_loss") && dd["max_loc_loss"].is_number()) rules_.code_quality.drift_detection.max_loc_loss = dd["max_loc_loss"].get<double>();
            if (dd.contains("max_export_loss") && dd["max_export_loss"].is_number()) rules_.code_quality.drift_detection.max_export_loss = dd["max_export_loss"].get<double>();
            if (dd.contains("max_struct_loss") && dd["max_struct_loss"].is_number()) rules_.code_quality.drift_detection.max_struct_loss = dd["max_struct_loss"].get<double>();
            if (dd.contains("auto_save") && dd["auto_save"].is_boolean()) rules_.code_quality.drift_detection.auto_save = dd["auto_save"].get<bool>();
            // Gate 1: Signature stability
            if (dd.contains("check_signatures") && dd["check_signatures"].is_boolean()) rules_.code_quality.drift_detection.check_signatures = dd["check_signatures"].get<bool>();
            if (dd.contains("max_param_loss") && dd["max_param_loss"].is_number()) rules_.code_quality.drift_detection.max_param_loss = dd["max_param_loss"].get<double>();
            // Gate 2: Import regression
            if (dd.contains("check_imports") && dd["check_imports"].is_boolean()) rules_.code_quality.drift_detection.check_imports = dd["check_imports"].get<bool>();
            if (dd.contains("max_import_loss") && dd["max_import_loss"].is_number()) rules_.code_quality.drift_detection.max_import_loss = dd["max_import_loss"].get<double>();
            // Gate 3: Complexity regression
            if (dd.contains("check_complexity") && dd["check_complexity"].is_boolean()) rules_.code_quality.drift_detection.check_complexity = dd["check_complexity"].get<bool>();
            if (dd.contains("max_complexity_loss") && dd["max_complexity_loss"].is_number()) rules_.code_quality.drift_detection.max_complexity_loss = dd["max_complexity_loss"].get<double>();
            if (dd.contains("min_complexity_baseline") && dd["min_complexity_baseline"].is_number_integer()) rules_.code_quality.drift_detection.min_complexity_baseline = dd["min_complexity_baseline"].get<int>();
            // Gate 4: Comment inflation
            if (dd.contains("check_comment_ratio") && dd["check_comment_ratio"].is_boolean()) rules_.code_quality.drift_detection.check_comment_ratio = dd["check_comment_ratio"].get<bool>();
            if (dd.contains("max_comment_ratio") && dd["max_comment_ratio"].is_number()) rules_.code_quality.drift_detection.max_comment_ratio = dd["max_comment_ratio"].get<double>();
            if (dd.contains("max_comment_only_ratio") && dd["max_comment_only_ratio"].is_number()) rules_.code_quality.drift_detection.max_comment_only_ratio = dd["max_comment_only_ratio"].get<double>();
            // Gate 5: Dead export
            if (dd.contains("check_hollow_exports") && dd["check_hollow_exports"].is_boolean()) rules_.code_quality.drift_detection.check_hollow_exports = dd["check_hollow_exports"].get<bool>();
            if (dd.contains("min_hollow_export_complexity") && dd["min_hollow_export_complexity"].is_number_integer()) rules_.code_quality.drift_detection.min_hollow_export_complexity = dd["min_hollow_export_complexity"].get<int>();
            // Gate 6: Polyglot regression
            if (dd.contains("check_polyglot") && dd["check_polyglot"].is_boolean()) rules_.code_quality.drift_detection.check_polyglot = dd["check_polyglot"].get<bool>();
            if (dd.contains("max_polyglot_loss") && dd["max_polyglot_loss"].is_number()) rules_.code_quality.drift_detection.max_polyglot_loss = dd["max_polyglot_loss"].get<double>();
            // Gate 7: Struct field stability
            if (dd.contains("check_struct_fields") && dd["check_struct_fields"].is_boolean()) rules_.code_quality.drift_detection.check_struct_fields = dd["check_struct_fields"].get<bool>();
            if (dd.contains("max_field_loss") && dd["max_field_loss"].is_number()) rules_.code_quality.drift_detection.max_field_loss = dd["max_field_loss"].get<double>();
            // Gate 8: Test function regression
            if (dd.contains("check_test_functions") && dd["check_test_functions"].is_boolean()) rules_.code_quality.drift_detection.check_test_functions = dd["check_test_functions"].get<bool>();
            if (dd.contains("max_test_loss") && dd["max_test_loss"].is_number()) rules_.code_quality.drift_detection.max_test_loss = dd["max_test_loss"].get<double>();
            // Gate 9: Function name stability
            if (dd.contains("check_function_names") && dd["check_function_names"].is_boolean()) rules_.code_quality.drift_detection.check_function_names = dd["check_function_names"].get<bool>();
            if (dd.contains("max_function_name_loss") && dd["max_function_name_loss"].is_number()) rules_.code_quality.drift_detection.max_function_name_loss = dd["max_function_name_loss"].get<double>();
            // Gate 10: Baseline tamper protection
            if (dd.contains("require_baseline") && dd["require_baseline"].is_boolean()) rules_.code_quality.drift_detection.require_baseline = dd["require_baseline"].get<bool>();
            // Gate 11: Function body hash
            if (dd.contains("check_body_hash") && dd["check_body_hash"].is_boolean()) rules_.code_quality.drift_detection.check_body_hash = dd["check_body_hash"].get<bool>();
            // Gate 12: Parameter utilization
            if (dd.contains("check_param_utilization") && dd["check_param_utilization"].is_boolean()) rules_.code_quality.drift_detection.check_param_utilization = dd["check_param_utilization"].get<bool>();
            if (dd.contains("min_param_utilization") && dd["min_param_utilization"].is_number()) rules_.code_quality.drift_detection.min_param_utilization = dd["min_param_utilization"].get<double>();
            // Gate 13: Config presence
            if (dd.contains("check_config_presence") && dd["check_config_presence"].is_boolean()) rules_.code_quality.drift_detection.check_config_presence = dd["check_config_presence"].get<bool>();
            // Gate 14: Script location
            if (dd.contains("check_script_location") && dd["check_script_location"].is_boolean()) rules_.code_quality.drift_detection.check_script_location = dd["check_script_location"].get<bool>();
            // Gate 16: Signature presence
            if (dd.contains("check_signature_presence") && dd["check_signature_presence"].is_boolean()) rules_.code_quality.drift_detection.check_signature_presence = dd["check_signature_presence"].get<bool>();
            // Gate 17: Polyglot content regression
            if (dd.contains("check_polyglot_content") && dd["check_polyglot_content"].is_boolean()) rules_.code_quality.drift_detection.check_polyglot_content = dd["check_polyglot_content"].get<bool>();
            if (dd.contains("max_polyglot_shrink") && dd["max_polyglot_shrink"].is_number()) rules_.code_quality.drift_detection.max_polyglot_shrink = dd["max_polyglot_shrink"].get<double>();
            // Gate 0 extension: Function gain detection
            if (dd.contains("max_function_gain") && dd["max_function_gain"].is_number()) rules_.code_quality.drift_detection.max_function_gain = dd["max_function_gain"].get<double>();
            // Gate 18: New function detection
            if (dd.contains("check_new_functions") && dd["check_new_functions"].is_boolean()) rules_.code_quality.drift_detection.check_new_functions = dd["check_new_functions"].get<bool>();
            parseRationale(dd, rules_.code_quality.drift_detection.rationale);
        }
    }

    // Integrity config
    if (j.contains("integrity") && j["integrity"].is_object()) {
        auto& ic = j["integrity"];
        // V-SC-008: require_signature removed — NAAB_GOVERN_KEY presence is the sole authority.
        // The field is silently ignored if present in govern.json for backward compatibility.
        if (ic.contains("blocked_flags") && ic["blocked_flags"].is_array()) {
            for (auto& f : ic["blocked_flags"]) {
                if (f.is_string()) rules_.integrity.blocked_flags.push_back(f.get<std::string>());
            }
        }
    }

    // V3 Custom Rules
    if (j.contains("custom_rules") && j["custom_rules"].is_array()) {
        for (auto& cr : j["custom_rules"]) {
            CustomRule rule;
            if (cr.contains("id") && cr["id"].is_string()) rule.id = cr["id"].get<std::string>();
            if (cr.contains("name") && cr["name"].is_string()) rule.name = cr["name"].get<std::string>();
            if (cr.contains("description") && cr["description"].is_string()) rule.description = cr["description"].get<std::string>();
            if (cr.contains("pattern") && cr["pattern"].is_string()) rule.pattern = cr["pattern"].get<std::string>();
            if (cr.contains("languages")) for (auto& l : cr["languages"]) if (l.is_string()) rule.languages.push_back(configLanguage(l.get<std::string>(), "custom_rules[].languages"));
            if (cr.contains("level")) { auto lv = parseLevelOnly(cr["level"]); rule.level = lv; }
            if (cr.contains("message") && cr["message"].is_string()) rule.message = cr["message"].get<std::string>();
            if (cr.contains("help") && cr["help"].is_string()) rule.help = cr["help"].get<std::string>();
            if (cr.contains("good_example") && cr["good_example"].is_string()) rule.good_example = cr["good_example"].get<std::string>();
            if (cr.contains("bad_example") && cr["bad_example"].is_string()) rule.bad_example = cr["bad_example"].get<std::string>();
            if (cr.contains("enabled") && cr["enabled"].is_boolean()) rule.enabled = cr["enabled"].get<bool>();
            if (cr.contains("case_sensitive") && cr["case_sensitive"].is_boolean()) rule.case_sensitive = cr["case_sensitive"].get<bool>();
            if (cr.contains("tags")) for (auto& t : cr["tags"]) if (t.is_string()) rule.tags.push_back(t.get<std::string>());
            parseRationale(cr, rule.rationale);
            // Compile regex. An enabled rule is either enforced or refuses the
            // config: it is never dropped. V-GOV-010 (436e0e12) SKIPPED a
            // pattern its ReDoS heuristic called unsafe, and an invalid one was
            // skipped too, each with only a warning -- so a heuristic false
            // alarm switched a HARD rule off (F-05, observed: a rule
            // forbidding require("fs") was skipped as "overlapping
            // alternatives" and the JavaScript ran, exit 0). V-GOV-010's
            // concern is met by the engine since A89: naab::rx runs a pattern
            // on RE2 in linear time, and one RE2 cannot take falls back to a
            // step-budgeted matcher that refuses (scan limit, HARD) rather
            // than hangs.
            if (!rule.pattern.empty() && rule.enabled) {
                try {
                    auto flags = naab::rx::regex::ECMAScript;
                    if (!rule.case_sensitive) flags |= naab::rx::regex::icase;
                    rule.compiled_pattern = naab::rx::regex(rule.pattern, flags);
                    rule.pattern_valid = true;
                } catch (const std::exception& e) {
                    throw std::runtime_error(
                        "custom_rules[\"" + rule.id + "\"].pattern does not compile as a regular "
                        "expression.\n"
                        "  A rule the loader cannot compile would not be applied, so the\n"
                        "  config is refused rather than loaded without it. Fix the pattern,\n"
                        "  or set \"enabled\": false on the rule.");
                }
                if (!rule.compiled_pattern.linear_time()) {
                    fprintf(stderr,
                        "[governance] Note: custom rule '%s' uses a construct the linear-time "
                        "matcher does not support (lookaround or a backreference); it runs on "
                        "the bounded matcher, and a text too long for it is refused.\n",
                        rule.id.c_str());
                }
            }
            rules_.custom_rules.push_back(std::move(rule));
        }
    }

    // naab-gov patch-check's two lists (read by that command only).
    if (j.contains("patch_check") && j["patch_check"].is_object()) {
        const auto& pc = j["patch_check"];
        if (pc.contains("test_paths") && pc["test_paths"].is_array())
            for (const auto& v : pc["test_paths"])
                if (v.is_string()) rules_.patch_check.test_paths.push_back(v.get<std::string>());
        if (pc.contains("protected_paths") && pc["protected_paths"].is_array())
            for (const auto& v : pc["protected_paths"])
                if (v.is_string()) rules_.patch_check.protected_paths.push_back(v.get<std::string>());
    }

    // The data files of an app (checkRestrictionTypes() has judged each entry).
    if (j.contains("app") && j["app"].contains("files"))
        for (const auto& v : j["app"]["files"]) rules_.app_files.push_back(v.get<std::string>());

    // Governance plugins (NAAb-based custom checks)
    if (j.contains("governance_plugins") && j["governance_plugins"].is_array()) {
        for (auto& gp : j["governance_plugins"]) {
            GovernancePlugin plugin;
            if (gp.contains("file") && gp["file"].is_string()) {
                plugin.file_path = gp["file"].get<std::string>();
            } else {
                fprintf(stderr, "[governance] Warning: governance_plugins entry missing 'file' field, skipping\n");
                continue;
            }
            if (gp.contains("rules") && gp["rules"].is_array()) {
                for (auto& pr : gp["rules"]) {
                    GovernancePluginRule rule;
                    if (pr.contains("id") && pr["id"].is_string()) rule.id = pr["id"].get<std::string>();
                    if (pr.contains("function") && pr["function"].is_string()) rule.function_name = pr["function"].get<std::string>();
                    if (pr.contains("description") && pr["description"].is_string()) rule.description = pr["description"].get<std::string>();
                    if (pr.contains("level")) { auto lv = parseLevelOnly(pr["level"]); rule.level = lv; }
                    if (pr.contains("languages")) for (auto& l : pr["languages"]) if (l.is_string()) rule.languages.push_back(configLanguage(l.get<std::string>(), "governance plugin rule languages"));
                    if (pr.contains("trigger") && pr["trigger"].is_string()) rule.trigger = pr["trigger"].get<std::string>();
                    if (pr.contains("message") && pr["message"].is_string()) rule.message = pr["message"].get<std::string>();
                    if (pr.contains("help") && pr["help"].is_string()) rule.help = pr["help"].get<std::string>();
                    if (pr.contains("good_example") && pr["good_example"].is_string()) rule.good_example = pr["good_example"].get<std::string>();
                    if (pr.contains("bad_example") && pr["bad_example"].is_string()) rule.bad_example = pr["bad_example"].get<std::string>();
                    if (pr.contains("enabled") && pr["enabled"].is_boolean()) rule.enabled = pr["enabled"].get<bool>();
                    if (rule.function_name.empty()) {
                        fprintf(stderr, "[governance] Warning: Plugin rule in '%s' missing 'function' field, skipping\n",
                                plugin.file_path.c_str());
                        continue;
                    }
                    if (rule.trigger.empty()) {
                        fprintf(stderr, "[governance] Warning: Plugin rule '%s' missing 'trigger' field, skipping\n",
                                rule.id.empty() ? rule.function_name.c_str() : rule.id.c_str());
                        continue;
                    }
                    parseRationale(pr, rule.rationale);
                    plugin.rules.push_back(std::move(rule));
                }
            }
            rules_.governance_plugins.push_back(std::move(plugin));
        }
    }

    // V3 Output config
    if (j.contains("output") && j["output"].is_object()) {
        auto& out = j["output"];
        if (out.contains("summary") && out["summary"].is_object()) {
            auto& s = out["summary"];
            if (s.contains("enabled") && s["enabled"].is_boolean()) rules_.output.summary.enabled = s["enabled"].get<bool>();
            if (s.contains("format") && s["format"].is_string()) rules_.output.summary.format = s["format"].get<std::string>();
            if (s.contains("show_passing") && s["show_passing"].is_boolean()) rules_.output.summary.show_passing = s["show_passing"].get<bool>();
            if (s.contains("group_by") && s["group_by"].is_string()) rules_.output.summary.group_by = s["group_by"].get<std::string>();
        }
        if (out.contains("errors") && out["errors"].is_object()) {
            auto& e = out["errors"];
            if (e.contains("verbose") && e["verbose"].is_boolean()) rules_.output.errors.verbose = e["verbose"].get<bool>();
            if (e.contains("show_help") && e["show_help"].is_boolean()) rules_.output.errors.show_help = e["show_help"].get<bool>();
            if (e.contains("show_examples") && e["show_examples"].is_boolean()) rules_.output.errors.show_examples = e["show_examples"].get<bool>();
            if (e.contains("max_errors_per_rule") && e["max_errors_per_rule"].is_number_integer()) rules_.output.errors.max_errors_per_rule = e["max_errors_per_rule"].get<int>();
            if (e.contains("max_total_errors") && e["max_total_errors"].is_number_integer()) rules_.output.errors.max_total_errors = e["max_total_errors"].get<int>();
            if (e.contains("show_code_context") && e["show_code_context"].is_number_integer()) rules_.output.errors.show_code_context = e["show_code_context"].get<int>();
        }
        if (out.contains("formatting") && out["formatting"].is_object()) {
            auto& f = out["formatting"];
            if (f.contains("color") && f["color"].is_boolean()) rules_.output.formatting.color = f["color"].get<bool>();
            if (f.contains("unicode_symbols") && f["unicode_symbols"].is_boolean()) rules_.output.formatting.unicode_symbols = f["unicode_symbols"].get<bool>();
            if (f.contains("width") && f["width"].is_number_integer()) rules_.output.formatting.width = f["width"].get<int>();
        }
        if (out.contains("file_output") && out["file_output"].is_object()) {
            auto& fo = out["file_output"];
            if (fo.contains("report_json") && fo["report_json"].is_string() && !fo["report_json"].is_null()) rules_.output.file_output.report_json = fo["report_json"].get<std::string>();
            if (fo.contains("report_sarif") && fo["report_sarif"].is_string() && !fo["report_sarif"].is_null()) rules_.output.file_output.report_sarif = fo["report_sarif"].get<std::string>();
            if (fo.contains("report_junit") && fo["report_junit"].is_string() && !fo["report_junit"].is_null()) rules_.output.file_output.report_junit = fo["report_junit"].get<std::string>();
        }
        if (out.contains("max_advisories") && out["max_advisories"].is_number_integer()) { rules_.output.max_advisories = out["max_advisories"].get<int>(); rules_.explicitly_set.insert("output.max_advisories"); }
        if (out.contains("advisory_summary") && out["advisory_summary"].is_boolean()) rules_.output.advisory_summary = out["advisory_summary"].get<bool>();
        if (out.contains("quiet") && out["quiet"].is_boolean()) rules_.quiet_config = out["quiet"].get<bool>();
        if (out.contains("no_color") && out["no_color"].is_boolean()) rules_.no_color_config = out["no_color"].get<bool>();
        if (out.contains("voice") && out["voice"].is_string()) rules_.output.voice = out["voice"].get<std::string>();
        if (out.contains("voice_cache") && out["voice_cache"].is_boolean()) rules_.output.voice_cache = out["voice_cache"].get<bool>();
        if (out.contains("explainer") && out["explainer"].is_string()) rules_.output.explainer = out["explainer"].get<std::string>();
    }

    // V3 Audit (expanded)
    if (j.contains("audit") && j["audit"].is_object()) {
        auto& aud = j["audit"];
        if (aud.contains("level") && aud["level"].is_string()) { rules_.audit.level = aud["level"].get<std::string>(); rules_.explicitly_set.insert("audit.level"); }
        if (aud.contains("output_file") && aud["output_file"].is_string()) { rules_.audit.output_file = aud["output_file"].get<std::string>(); rules_.explicitly_set.insert("audit.output_file"); }
        if (aud.contains("tamper_evidence") && aud["tamper_evidence"].is_object()) { rules_.explicitly_set.insert("audit.tamper_evidence");
            auto& te = aud["tamper_evidence"];
            if (te.contains("enabled") && te["enabled"].is_boolean()) { rules_.audit.tamper_evidence.enabled = te["enabled"].get<bool>(); rules_.tamper_evidence = rules_.audit.tamper_evidence.enabled; }
            if (te.contains("algorithm") && te["algorithm"].is_string()) rules_.audit.tamper_evidence.algorithm = te["algorithm"].get<std::string>();
            if (te.contains("chain_genesis") && te["chain_genesis"].is_string()) rules_.audit.tamper_evidence.chain_genesis = te["chain_genesis"].get<std::string>();
            if (te.contains("hmac_key") && te["hmac_key"].is_string()) rules_.audit.tamper_evidence.hmac_key = te["hmac_key"].get<std::string>();
            if (te.contains("hmac_key_env") && te["hmac_key_env"].is_string()) {
                std::string env_name = te["hmac_key_env"].get<std::string>();
                if (!env_name.empty()) rules_.key_env_names.push_back(env_name);  // A33(b)
                const char* env_val = std::getenv(env_name.c_str());
                if (env_val && env_val[0] != '\0') {
                    rules_.audit.tamper_evidence.hmac_key = env_val;
                } else if (!env_name.empty()) {
                    rules_.audit.tamper_evidence.key_variable_unset = true;   // A239
                }
            }
        }
        if (aud.contains("log_events") && aud["log_events"].is_object()) {
            auto& le = aud["log_events"];
            if (le.contains("checks_passed") && le["checks_passed"].is_boolean()) rules_.audit.log_events.checks_passed = le["checks_passed"].get<bool>();
            if (le.contains("checks_failed") && le["checks_failed"].is_boolean()) rules_.audit.log_events.checks_failed = le["checks_failed"].get<bool>();
            if (le.contains("overrides") && le["overrides"].is_boolean()) rules_.audit.log_events.overrides = le["overrides"].get<bool>();
            if (le.contains("polyglot_executed") && le["polyglot_executed"].is_boolean()) rules_.audit.log_events.polyglot_executed = le["polyglot_executed"].get<bool>();
            if (le.contains("polyglot_timing") && le["polyglot_timing"].is_boolean()) rules_.audit.log_events.polyglot_timing = le["polyglot_timing"].get<bool>();
            if (le.contains("taint_decisions") && le["taint_decisions"].is_boolean()) rules_.audit.log_events.taint_decisions = le["taint_decisions"].get<bool>();
            if (le.contains("contract_checks") && le["contract_checks"].is_boolean()) rules_.audit.log_events.contract_checks = le["contract_checks"].get<bool>();
        }
        if (aud.contains("provenance") && aud["provenance"].is_object()) { rules_.explicitly_set.insert("audit.provenance");
            auto& prov = aud["provenance"];
            if (prov.contains("enabled") && prov["enabled"].is_boolean()) rules_.audit.provenance.enabled = prov["enabled"].get<bool>();
            if (prov.contains("record_proof_objects") && prov["record_proof_objects"].is_boolean()) rules_.audit.provenance.record_proof_objects = prov["record_proof_objects"].get<bool>();
            if (prov.contains("record_attestations") && prov["record_attestations"].is_boolean()) rules_.audit.provenance.record_attestations = prov["record_attestations"].get<bool>();
            if (prov.contains("record_decisions") && prov["record_decisions"].is_boolean()) rules_.audit.provenance.record_decisions = prov["record_decisions"].get<bool>();
            if (prov.contains("sign_records") && prov["sign_records"].is_boolean()) rules_.audit.provenance.sign_records = prov["sign_records"].get<bool>();
            if (prov.contains("signing_key") && prov["signing_key"].is_string()) rules_.audit.provenance.signing_key = prov["signing_key"].get<std::string>();
            if (prov.contains("signing_key_env") && prov["signing_key_env"].is_string()) {
                std::string env_name = prov["signing_key_env"].get<std::string>();
                if (!env_name.empty()) rules_.key_env_names.push_back(env_name);  // A33(b)
                const char* env_val = std::getenv(env_name.c_str());
                if (env_val) rules_.audit.provenance.signing_key = env_val;
                if (!env_name.empty() && (!env_val || env_val[0] == '\0'))
                    rules_.audit.provenance.key_variable_unset = true;   // A239
            }
        }
    }

    // V3 Meta
    if (j.contains("meta") && j["meta"].is_object()) {
        auto& meta = j["meta"];
        if (meta.contains("schema_validation") && meta["schema_validation"].is_object()) {
            auto& sv = meta["schema_validation"];
            if (sv.contains("warn_unknown_keys") && sv["warn_unknown_keys"].is_boolean()) rules_.meta.schema_validation.warn_unknown_keys = sv["warn_unknown_keys"].get<bool>();
            if (sv.contains("suggest_corrections") && sv["suggest_corrections"].is_boolean()) rules_.meta.schema_validation.suggest_corrections = sv["suggest_corrections"].get<bool>();
        }
        if (meta.contains("allow_agent_addition_mid_run") &&
            meta["allow_agent_addition_mid_run"].is_boolean()) {
            rules_.meta.allow_agent_addition_mid_run =
                meta["allow_agent_addition_mid_run"].get<bool>();
        }
        if (meta.contains("inheritance") && meta["inheritance"].is_object()) {
            auto& inh = meta["inheritance"];
            if (inh.contains("max_depth") && inh["max_depth"].is_number_integer()) rules_.meta.inheritance.max_depth = inh["max_depth"].get<int>();
            if (inh.contains("merge_strategy") && inh["merge_strategy"].is_string()) rules_.meta.inheritance.merge_strategy = inh["merge_strategy"].get<std::string>();
            if (inh.contains("merge_arrays") && inh["merge_arrays"].is_string()) rules_.meta.inheritance.merge_arrays = inh["merge_arrays"].get<std::string>();
        }
        if (meta.contains("environment") && meta["environment"].is_object()) {
            auto& env = meta["environment"];
            if (env.contains("allow_env_var_substitution") && env["allow_env_var_substitution"].is_boolean()) rules_.meta.environment.allow_env_var_substitution = env["allow_env_var_substitution"].get<bool>();
            if (env.contains("env_prefix") && env["env_prefix"].is_string()) rules_.meta.environment.env_prefix = env["env_prefix"].get<std::string>();
            if (env.contains("allow_cli_override") && env["allow_cli_override"].is_boolean()) rules_.meta.environment.allow_cli_override = env["allow_cli_override"].get<bool>();
        }
        if (meta.contains("feature_flags") && meta["feature_flags"].is_object()) {
            auto& ff = meta["feature_flags"];
            if (ff.contains("experimental_checks") && ff["experimental_checks"].is_boolean()) rules_.meta.feature_flags.experimental_checks = ff["experimental_checks"].get<bool>();
            if (ff.contains("verbose_parsing") && ff["verbose_parsing"].is_boolean()) rules_.meta.feature_flags.verbose_parsing = ff["verbose_parsing"].get<bool>();
        }
    }

    // V3 Polyglot rules
    if (j.contains("polyglot") && j["polyglot"].is_object()) {
        auto& pg = j["polyglot"];
        if (pg.contains("variable_binding") && pg["variable_binding"].is_object()) {
            auto& vb = pg["variable_binding"];
            if (vb.contains("require_explicit")) { auto [en, lv] = parseEnforcementLevel(vb["require_explicit"]); rules_.polyglot.variable_binding.require_explicit = en; rules_.polyglot.variable_binding.require_explicit_level = lv; rules_.explicitly_set.insert("polyglot.variable_binding.require_explicit"); }
            if (vb.contains("max_bound_variables") && vb["max_bound_variables"].is_number_integer()) { rules_.polyglot.variable_binding.max_bound_variables = vb["max_bound_variables"].get<int>(); rules_.explicitly_set.insert("polyglot.variable_binding.max_bound_variables"); }
        }
        if (pg.contains("output") && pg["output"].is_object()) {
            auto& po = pg["output"];
            if (po.contains("require_json_pipe") && po["require_json_pipe"].is_boolean()) { rules_.polyglot.output.require_json_pipe = po["require_json_pipe"].get<bool>(); rules_.explicitly_set.insert("polyglot.output.require_json_pipe"); }
            if (po.contains("require_naab_return") && po["require_naab_return"].is_boolean()) { rules_.polyglot.output.require_naab_return = po["require_naab_return"].get<bool>(); rules_.explicitly_set.insert("polyglot.output.require_naab_return"); }
            if (po.contains("max_output_lines") && po["max_output_lines"].is_number_integer()) { rules_.polyglot.output.max_output_lines = po["max_output_lines"].get<int>(); rules_.explicitly_set.insert("polyglot.output.max_output_lines"); }
            if (po.contains("validate_encoding") && po["validate_encoding"].is_boolean()) rules_.polyglot.output.validate_encoding = po["validate_encoding"].get<bool>();
        }
        if (pg.contains("parallel") && pg["parallel"].is_object()) {
            auto& par = pg["parallel"];
            if (par.contains("max_parallel_blocks") && par["max_parallel_blocks"].is_number_integer()) { rules_.polyglot.parallel.max_parallel_blocks = par["max_parallel_blocks"].get<int>(); rules_.explicitly_set.insert("polyglot.parallel.max_parallel_blocks"); }
            if (par.contains("timeout_per_block") && par["timeout_per_block"].is_number_integer()) { rules_.polyglot.parallel.timeout_per_block = par["timeout_per_block"].get<int>(); rules_.explicitly_set.insert("polyglot.parallel.timeout_per_block"); }
            if (par.contains("fail_strategy") && par["fail_strategy"].is_string()) { rules_.polyglot.parallel.fail_strategy = par["fail_strategy"].get<std::string>(); rules_.explicitly_set.insert("polyglot.parallel.fail_strategy"); }
        }
        if (pg.contains("persistent_runtime") && pg["persistent_runtime"].is_object()) {
            auto& pr = pg["persistent_runtime"];
            if (pr.contains("max_sessions") && pr["max_sessions"].is_number_integer()) { rules_.polyglot.persistent_runtime.max_sessions = pr["max_sessions"].get<int>(); rules_.explicitly_set.insert("polyglot.persistent_runtime.max_sessions"); }
            if (pr.contains("session_timeout") && pr["session_timeout"].is_number_integer()) { rules_.polyglot.persistent_runtime.session_timeout = pr["session_timeout"].get<int>(); rules_.explicitly_set.insert("polyglot.persistent_runtime.session_timeout"); }
            if (pr.contains("max_memory_per_session_mb") && pr["max_memory_per_session_mb"].is_number_integer()) { rules_.polyglot.persistent_runtime.max_memory_per_session_mb = pr["max_memory_per_session_mb"].get<int>(); rules_.explicitly_set.insert("polyglot.persistent_runtime.max_memory_per_session_mb"); }
        }
    }

    // V3 Polyglot Optimization (Section 14)
    if (j.contains("polyglot_optimization") && j["polyglot_optimization"].is_object()) {
        auto& po = j["polyglot_optimization"];

        if (po.contains("enabled") && po["enabled"].is_boolean()) rules_.polyglot_optimization.enabled = po["enabled"].get<bool>();
        if (po.contains("enforcement_level") && po["enforcement_level"].is_string()) rules_.polyglot_optimization.enforcement_level = normalizeLevelName(po["enforcement_level"].get<std::string>());

        // Pattern detection
        if (po.contains("pattern_detection") && po["pattern_detection"].is_object()) {
            auto& pd = po["pattern_detection"];
            if (pd.contains("enabled") && pd["enabled"].is_boolean()) rules_.polyglot_optimization.pattern_detection.enabled = pd["enabled"].get<bool>();

            // Task inference patterns
            if (pd.contains("task_inference") && pd["task_inference"].is_object()) {
                for (auto& [task_name, task_config] : pd["task_inference"].items()) {
                    if (!task_config.is_object()) continue;

                    TaskInferencePattern pattern;
                    if (task_config.contains("patterns") && task_config["patterns"].is_array()) {
                        for (auto& p : task_config["patterns"]) {
                            if (p.is_string()) pattern.patterns.push_back(p.get<std::string>());
                        }
                    }
                    if (task_config.contains("optimal_languages") && task_config["optimal_languages"].is_array()) {
                        for (auto& lang : task_config["optimal_languages"]) {
                            if (lang.is_string()) pattern.optimal_languages.push_back(lang.get<std::string>());
                        }
                    }
                    if (task_config.contains("suboptimal_languages") && task_config["suboptimal_languages"].is_array()) {
                        for (auto& lang : task_config["suboptimal_languages"]) {
                            if (lang.is_string()) pattern.suboptimal_languages.push_back(lang.get<std::string>());
                        }
                    }
                    if (task_config.contains("message") && task_config["message"].is_string()) pattern.message = task_config["message"].get<std::string>();

                    rules_.polyglot_optimization.pattern_detection.task_inference[task_name] = pattern;
                }
            }
        }

        // Language diversity
        if (po.contains("language_diversity") && po["language_diversity"].is_object()) {
            auto& ld = po["language_diversity"];
            if (ld.contains("enabled") && ld["enabled"].is_boolean()) rules_.polyglot_optimization.language_diversity.enabled = ld["enabled"].get<bool>();
            if (ld.contains("min_languages") && ld["min_languages"].is_number_integer()) rules_.polyglot_optimization.language_diversity.min_languages = ld["min_languages"].get<int>();
            if (ld.contains("max_single_language_percent") && ld["max_single_language_percent"].is_number_integer()) rules_.polyglot_optimization.language_diversity.max_single_language_percent = ld["max_single_language_percent"].get<int>();
            if (ld.contains("message") && ld["message"].is_string()) rules_.polyglot_optimization.language_diversity.message = ld["message"].get<std::string>();
        }

        // Helper errors
        if (po.contains("helper_errors") && po["helper_errors"].is_object()) {
            auto& he = po["helper_errors"];
            if (he.contains("enabled") && he["enabled"].is_boolean()) rules_.polyglot_optimization.helper_errors.enabled = he["enabled"].get<bool>();
            if (he.contains("show_alternative_language") && he["show_alternative_language"].is_boolean()) rules_.polyglot_optimization.helper_errors.show_alternative_language = he["show_alternative_language"].get<bool>();
            if (he.contains("show_example_code") && he["show_example_code"].is_boolean()) rules_.polyglot_optimization.helper_errors.show_example_code = he["show_example_code"].get<bool>();
            if (he.contains("fuzzy_match_threshold") && he["fuzzy_match_threshold"].is_number()) rules_.polyglot_optimization.helper_errors.fuzzy_match_threshold = he["fuzzy_match_threshold"].get<double>();
        }

        // AI guidance
        if (po.contains("ai_guidance") && po["ai_guidance"].is_object()) {
            auto& ag = po["ai_guidance"];
            if (ag.contains("enabled") && ag["enabled"].is_boolean()) rules_.polyglot_optimization.ai_guidance.enabled = ag["enabled"].get<bool>();
            if (ag.contains("include_in_errors") && ag["include_in_errors"].is_boolean()) rules_.polyglot_optimization.ai_guidance.include_in_errors = ag["include_in_errors"].get<bool>();
            if (ag.contains("suggest_refactoring") && ag["suggest_refactoring"].is_boolean()) rules_.polyglot_optimization.ai_guidance.suggest_refactoring = ag["suggest_refactoring"].get<bool>();
            if (ag.contains("show_benchmarks") && ag["show_benchmarks"].is_boolean()) rules_.polyglot_optimization.ai_guidance.show_benchmarks = ag["show_benchmarks"].get<bool>();
        }

        // Empirical profiling
        if (po.contains("profiling") && po["profiling"].is_object()) {
            auto& pf = po["profiling"];
            if (pf.contains("enabled") && pf["enabled"].is_boolean()) rules_.polyglot_optimization.profiling.enabled = pf["enabled"].get<bool>();
            if (pf.contains("profile_path") && pf["profile_path"].is_string()) rules_.polyglot_optimization.profiling.profile_path = pf["profile_path"].get<std::string>();
            if (pf.contains("max_entries") && pf["max_entries"].is_number_integer()) rules_.polyglot_optimization.profiling.max_entries = pf["max_entries"].get<int>();
            if (pf.contains("include_code_hash") && pf["include_code_hash"].is_boolean()) rules_.polyglot_optimization.profiling.include_code_hash = pf["include_code_hash"].get<bool>();
        }

        // Calibration
        if (po.contains("calibration") && po["calibration"].is_object()) {
            auto& cb = po["calibration"];
            if (cb.contains("enabled") && cb["enabled"].is_boolean()) rules_.polyglot_optimization.calibration.enabled = cb["enabled"].get<bool>();
            if (cb.contains("auto_calibrate") && cb["auto_calibrate"].is_boolean()) rules_.polyglot_optimization.calibration.auto_calibrate = cb["auto_calibrate"].get<bool>();
            if (cb.contains("calibration_path") && cb["calibration_path"].is_string()) rules_.polyglot_optimization.calibration.calibration_path = cb["calibration_path"].get<std::string>();
            if (cb.contains("max_age_days") && cb["max_age_days"].is_number_integer()) rules_.polyglot_optimization.calibration.max_age_days = cb["max_age_days"].get<int>();
            if (cb.contains("iterations") && cb["iterations"].is_number_integer()) rules_.polyglot_optimization.calibration.iterations = cb["iterations"].get<int>();
        }

        // Confidence labels
        if (po.contains("confidence") && po["confidence"].is_object()) {
            auto& cf = po["confidence"];
            if (cf.contains("min_display_level") && cf["min_display_level"].is_string()) rules_.polyglot_optimization.confidence.min_display_level = cf["min_display_level"].get<std::string>();
            if (cf.contains("suppress_unknown") && cf["suppress_unknown"].is_boolean()) rules_.polyglot_optimization.confidence.suppress_unknown = cf["suppress_unknown"].get<bool>();
            if (cf.contains("show_measurement_details") && cf["show_measurement_details"].is_boolean()) rules_.polyglot_optimization.confidence.show_measurement_details = cf["show_measurement_details"].get<bool>();
        }

        // Polyglot consensus verification
        if (po.contains("verification") && po["verification"].is_object()) {
            auto& vf = po["verification"];
            if (vf.contains("enabled") && vf["enabled"].is_boolean())
                rules_.polyglot_optimization.verification.enabled = vf["enabled"].get<bool>();
            if (vf.contains("enforcement_level") && vf["enforcement_level"].is_string())
                rules_.polyglot_optimization.verification.enforcement_level = normalizeLevelName(vf["enforcement_level"].get<std::string>());
            if (vf.contains("tolerance") && vf["tolerance"].is_number())
                rules_.polyglot_optimization.verification.tolerance = vf["tolerance"].get<double>();
            if (vf.contains("min_consensus") && vf["min_consensus"].is_number_integer())
                rules_.polyglot_optimization.verification.min_consensus = vf["min_consensus"].get<int>();
            if (vf.contains("max_verification_time_ms") && vf["max_verification_time_ms"].is_number_integer())
                rules_.polyglot_optimization.verification.max_verification_time_ms = vf["max_verification_time_ms"].get<int>();
            if (vf.contains("show_drift_details") && vf["show_drift_details"].is_boolean())
                rules_.polyglot_optimization.verification.show_drift_details = vf["show_drift_details"].get<bool>();
            if (vf.contains("consensus_languages") && vf["consensus_languages"].is_array()) {
                for (auto& lang : vf["consensus_languages"]) {
                    if (lang.is_string()) rules_.polyglot_optimization.verification.consensus_languages.push_back(
                        lang.get<std::string>());
                }
            }
            if (vf.contains("verify_task_types") && vf["verify_task_types"].is_array()) {
                for (auto& tt : vf["verify_task_types"]) {
                    if (tt.is_string()) rules_.polyglot_optimization.verification.verify_task_types.push_back(
                        tt.get<std::string>());
                }
            }
            // Drift tracking sub-config
            if (vf.contains("drift_tracking") && vf["drift_tracking"].is_object()) {
                auto& dt = vf["drift_tracking"];
                auto& dtc = rules_.polyglot_optimization.verification.drift_tracking;
                if (dt.contains("enabled") && dt["enabled"].is_boolean()) dtc.enabled = dt["enabled"].get<bool>();
                if (dt.contains("path") && dt["path"].is_string()) dtc.path = dt["path"].get<std::string>();
                if (dt.contains("max_entries") && dt["max_entries"].is_number_integer()) dtc.max_entries = dt["max_entries"].get<int>();
                if (dt.contains("trend_window") && dt["trend_window"].is_number_integer()) dtc.trend_window = dt["trend_window"].get<int>();
                if (dt.contains("escalation_threshold") && dt["escalation_threshold"].is_number()) dtc.escalation_threshold = dt["escalation_threshold"].get<double>();
                if (dt.contains("include_code_hash") && dt["include_code_hash"].is_boolean()) dtc.include_code_hash = dt["include_code_hash"].get<bool>();
            }
        }

        // Task→Language scoring matrix
        if (po.contains("task_language_matrix") && po["task_language_matrix"].is_object()) {
            for (auto& [task_name, lang_scores] : po["task_language_matrix"].items()) {
                if (!lang_scores.is_object()) continue;

                for (auto& [lang_name, score_obj] : lang_scores.items()) {
                    TaskLanguageScore score;
                    if (score_obj.is_object()) {
                        if (score_obj.contains("score") && score_obj["score"].is_number_integer()) score.score = score_obj["score"].get<int>();
                        if (score_obj.contains("reason") && score_obj["reason"].is_string()) score.reason = score_obj["reason"].get<std::string>();
                    } else if (score_obj.is_number()) {
                        // Allow simple numeric scores
                        score.score = score_obj.get<int>();
                    }

                    rules_.polyglot_optimization.task_language_matrix[task_name][lang_name] = score;
                }
            }
        }
    }

    // V3 Hooks
    if (j.contains("hooks") && j["hooks"].is_object()) {
        auto loadHook = [](const nlohmann::json& hj, HookConfig& hc) {
            if (hj.contains("command") && hj["command"].is_string() && !hj["command"].is_null()) hc.command = hj["command"].get<std::string>();
            if (hj.contains("args") && hj["args"].is_array()) for (auto& a : hj["args"]) if (a.is_string()) hc.args.push_back(a.get<std::string>());
            if (hj.contains("timeout") && hj["timeout"].is_number_integer()) hc.timeout = hj["timeout"].get<int>();
            if (hj.contains("inherit_governance_keys") && hj["inherit_governance_keys"].is_boolean()) hc.inherit_governance_keys = hj["inherit_governance_keys"].get<bool>();
        };
        auto& hk = j["hooks"];
        if (hk.contains("on_violation")) loadHook(hk["on_violation"], rules_.hooks.on_violation);
        if (hk.contains("on_override")) loadHook(hk["on_override"], rules_.hooks.on_override);
        if (hk.contains("on_complete")) loadHook(hk["on_complete"], rules_.hooks.on_complete);
        if (hk.contains("pre_check")) loadHook(hk["pre_check"], rules_.hooks.pre_check);
        if (hk.contains("post_check")) loadHook(hk["post_check"], rules_.hooks.post_check);
    }

    // Project Context Awareness
    if (j.contains("project_context") && j["project_context"].is_object()) {
        auto& pc = j["project_context"];
        if (pc.contains("enabled") && pc["enabled"].is_boolean()) rules_.project_context.enabled = pc["enabled"].get<bool>();
        if (pc.contains("enforcement_level") && pc["enforcement_level"].is_string()) rules_.project_context.enforcement_level = normalizeLevelName(pc["enforcement_level"].get<std::string>());
        if (pc.contains("priority_source") && pc["priority_source"].is_string()) rules_.project_context.priority_source = pc["priority_source"].get<std::string>();
        if (pc.contains("sources") && pc["sources"].is_object()) {
            auto& src = pc["sources"];
            if (src.contains("llm") && src["llm"].is_boolean()) rules_.project_context.sources.llm = src["llm"].get<bool>();
            if (src.contains("linters") && src["linters"].is_boolean()) rules_.project_context.sources.linters = src["linters"].get<bool>();
            if (src.contains("manifests") && src["manifests"].is_boolean()) rules_.project_context.sources.manifests = src["manifests"].get<bool>();
        }
        if (pc.contains("watch_files")) {
            for (auto& f : pc["watch_files"]) if (f.is_string()) rules_.project_context.watch_files.push_back(f.get<std::string>());
        }
        if (pc.contains("ignore_files")) {
            for (auto& f : pc["ignore_files"]) if (f.is_string()) rules_.project_context.ignore_files.push_back(f.get<std::string>());
        }
        if (pc.contains("suppress_rules")) {
            for (auto& r : pc["suppress_rules"]) if (r.is_string()) rules_.project_context.suppress_rules.push_back(r.get<std::string>());
        }
        if (pc.contains("extract") && pc["extract"].is_object()) {
            auto& ex = pc["extract"];
            if (ex.contains("language_preferences") && ex["language_preferences"].is_boolean()) rules_.project_context.extract_language_prefs = ex["language_preferences"].get<bool>();
            if (ex.contains("banned_patterns") && ex["banned_patterns"].is_boolean()) rules_.project_context.extract_banned_patterns = ex["banned_patterns"].get<bool>();
            if (ex.contains("style_rules") && ex["style_rules"].is_boolean()) rules_.project_context.extract_style_rules = ex["style_rules"].get<bool>();
            if (ex.contains("custom_directives") && ex["custom_directives"].is_boolean()) rules_.project_context.extract_custom_directives = ex["custom_directives"].get<bool>();
        }
        if (pc.contains("feed_optimization") && pc["feed_optimization"].is_boolean()) rules_.project_context.feed_optimization = pc["feed_optimization"].get<bool>();
        if (pc.contains("show_extractions") && pc["show_extractions"].is_boolean()) rules_.project_context.show_extractions = pc["show_extractions"].get<bool>();
        if (pc.contains("dry_run") && pc["dry_run"].is_boolean()) rules_.project_context.dry_run = pc["dry_run"].get<bool>();
        if (pc.contains("max_file_size_kb") && pc["max_file_size_kb"].is_number_integer()) rules_.project_context.max_file_size_kb = pc["max_file_size_kb"].get<int>();
    }

    // Guidance (docs/plan-live-guidance.md). Live project knowledge delivered at
    // governance events. Every malformed piece warns and is dropped rather than
    // refused: guidance grants nothing, so a typo here must not stop a run --
    // but it must not pass in silence either, or a rule that can never fire
    // looks configured.
    if (j.contains("guidance") && j["guidance"].is_object()) {
        auto& gj = j["guidance"];
        auto& gc = rules_.guidance;
        rules_.explicitly_set.insert("guidance");
        auto warnG = [](const std::string& msg) {
            fprintf(stderr, "[governance] Warning: guidance: %s\n", msg.c_str());
        };
        if (gj.contains("enabled") && gj["enabled"].is_boolean()) gc.enabled = gj["enabled"].get<bool>();
        auto readInt = [&](const char* key, int& target, int lo, int hi) {
            if (gj.contains(key) && gj[key].is_number_integer()) {
                target = std::max(lo, std::min(hi, gj[key].get<int>()));
            }
        };
        readInt("max_chars_per_turn", gc.max_chars_per_turn, 0, 100000);
        readInt("max_chars_terminal", gc.max_chars_terminal, 0, 100000);
        readInt("max_source_kb", gc.max_source_kb, 1, 10240);
        readInt("cooldown_turns", gc.cooldown_turns, 0, 100000);
        readInt("initial_fetch_ms", gc.initial_fetch_ms, 0, 30000);
        if (gj.contains("holdout")) {
            if (gj["holdout"].is_number()) {
                gc.holdout = std::max(0.0, std::min(1.0, gj["holdout"].get<double>()));
            } else {
                warnG("holdout must be a number from 0 to 1; no deliveries are held out");
            }
        }
        parseRationale(gj, gc.rationale);

        // The whole configuration can be the sources list (owner, 2026-10-12:
        // "should just be what source to add"):
        //     "guidance": { "sources": ["docs/agent-playbook.md", "data/guidance.db",
        //                               "https://kb.example.com/guidance.json"] }
        // An entry is a path or an https URL, or an object for the optional
        // extras (a command or MCP source is always an object: it needs an
        // argv). The type comes from the form: "https://" is an https source, an
        // object with "command" a command source, one with "mcp" an MCP server
        // over stdio, otherwise the extension (.db .sqlite .sqlite3 .db3 =
        // sqlite, anything else a document). The name-keyed map #309 shipped is
        // still read.
        auto isUrl = [](const std::string& v) {
            return v.rfind("https://", 0) == 0 || v.rfind("http://", 0) == 0;
        };
        auto addSource = [&](std::string sname, const nlohmann::json& sj) {
            GuidanceSourceConfig sc;
            bool explicit_type = false, explicit_timeout = false, is_mcp = false;
            int raw_timeout = 0;
            if (sj.is_string()) {
                const std::string v = sj.get<std::string>();
                if (isUrl(v)) sc.url = v; else sc.path = v;
            } else if (sj.is_object()) {
                if (sj.contains("path") && sj["path"].is_string()) sc.path = sj["path"].get<std::string>();
                if (sj.contains("url") && sj["url"].is_string()) sc.url = sj["url"].get<std::string>();
                if (sj.contains("name") && sj["name"].is_string()) sname = sj["name"].get<std::string>();
                if (sj.contains("type") && sj["type"].is_string()) { sc.type = sj["type"].get<std::string>(); explicit_type = true; }
                if (sj.contains("query") && sj["query"].is_string()) sc.query = sj["query"].get<std::string>();
                if (sj.contains("max_rows") && sj["max_rows"].is_number_integer())
                    sc.max_rows = std::max(1, std::min(500, sj["max_rows"].get<int>()));
                if (sj.contains("timeout_ms") && sj["timeout_ms"].is_number_integer()) {
                    raw_timeout = sj["timeout_ms"].get<int>();
                    sc.timeout_ms = std::max(1, std::min(5000, raw_timeout));
                    explicit_timeout = true;
                }
                // An MCP server is started like a command source -- an argv run
                // with the operator's authority -- and then spoken to over its
                // stdin/stdout: {"mcp": ["python3", "kb_server.py"]}.
                auto readArgv = [&](const nlohmann::json& av, const char* what) -> bool {
                    if (av.is_array()) {
                        for (const auto& a : av) {
                            if (!a.is_string()) { sc.command.clear(); break; }
                            sc.command.push_back(a.get<std::string>());
                        }
                    }
                    if (sc.command.empty() || sc.command[0].empty()) {
                        warnG(std::string("a ") + what + " source needs \"" + (is_mcp ? "mcp" : "command") +
                              "\" as an array of strings (program first); ignored");
                        return false;
                    }
                    return true;
                };
                if (sj.contains("mcp")) {
                    is_mcp = true;
                    if (!readArgv(sj["mcp"], "MCP")) return;
                } else if (sj.contains("command")) {
                    if (!readArgv(sj["command"], "command")) return;
                }
                if (sj.contains("resources")) {
                    bool ok = sj["resources"].is_array();
                    if (ok) {
                        for (const auto& u : sj["resources"]) {
                            if (!u.is_string() || u.get<std::string>().empty()) { ok = false; break; }
                            sc.resources.push_back(u.get<std::string>());
                        }
                    }
                    if (!ok) {
                        warnG("\"resources\" must be an array of resource URIs; ignored");
                        sc.resources.clear();
                    }
                }
                if (sj.contains("auth_env") && sj["auth_env"].is_string()) sc.auth_env = sj["auth_env"].get<std::string>();
                if (sj.contains("refresh_seconds") && sj["refresh_seconds"].is_number_integer())
                    sc.refresh_seconds = std::max(5, std::min(86400, sj["refresh_seconds"].get<int>()));
            } else {
                warnG("a source is neither a path nor an object; ignored");
                return;
            }
            if (!explicit_type) {
                if (!sc.command.empty()) sc.type = is_mcp ? "mcp" : "command";
                else if (!sc.url.empty()) sc.type = "https";
                else {
                    std::string ext = std::filesystem::path(sc.path).extension().string();
                    for (auto& ch : ext) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                    sc.type = (ext == ".db" || ext == ".sqlite" || ext == ".sqlite3" || ext == ".db3") ? "sqlite" : "file";
                }
            }
            if (sname.empty()) {
                if (sc.type == "history") {
                    sname = "history";
                } else if (sc.type == "https") {
                    // The document's file name ("guidance" for .../guidance.json),
                    // else the host.
                    // Bounds-safe on any string: the URL is validated below.
                    std::string rest = sc.url;
                    const size_t colon = rest.find(':');
                    if (colon != std::string::npos) rest.erase(0, colon + 1);
                    while (!rest.empty() && rest.front() == '/') rest.erase(0, 1);
                    const std::string host = rest.substr(0, rest.find_first_of("/?#"));
                    const size_t slash = rest.find('/');
                    std::string tail = slash == std::string::npos ? std::string() : rest.substr(slash + 1);
                    tail = tail.substr(0, tail.find_first_of("?#"));
                    sname = std::filesystem::path(tail).stem().string();
                    if (sname.empty()) sname = host;
                } else if (sc.type == "command") {
                    sname = std::filesystem::path(sc.command[0]).stem().string();
                } else if (sc.type == "mcp" && !sc.command.empty()) {
                    // The server, not its launcher: ["npx", "-y", "@acme/kb"] is
                    // "kb", ["python3", "kb_server.py", "cfg.json"] is
                    // "kb_server", ["kb-server"] is "kb-server". Anything else
                    // can say "name".
                    static const std::set<std::string> kLaunchers = {
                        "npx", "uvx", "uv", "pipx", "bunx", "bun", "deno", "node", "python", "python3"};
                    sname = std::filesystem::path(sc.command[0]).stem().string();
                    if (kLaunchers.count(sname)) {
                        for (size_t k = 1; k < sc.command.size(); ++k) {
                            const std::string& a = sc.command[k];
                            if (a.empty() || a[0] == '-' || a == "run") continue;
                            sname = std::filesystem::path(a).stem().string();
                            break;
                        }
                    }
                } else {
                    sname = std::filesystem::path(sc.path).stem().string();
                }
            }
            if (sname.empty()) sname = "source";
            // Names must be unique: a second "guidance" becomes "guidance-2".
            std::string base = sname; int n = 2;
            auto taken = [&](const std::string& nm) {
                for (const auto& x : gc.sources) if (x.name == nm) return true;
                return false;
            };
            while (taken(sname)) sname = base + "-" + std::to_string(n++);
            sc.name = sname;
            if (sc.type != "file" && sc.type != "sqlite" && sc.type != "https" && sc.type != "command" &&
                sc.type != "mcp" && sc.type != "history") {
                warnG("source \"" + sname + "\" has type \"" + sc.type +
                      "\", which this build does not read (supported: file, sqlite, https, command, mcp, "
                      "history); ignored");
                return;
            }
            // Bundle 20 PR 4: the engine's own facts from earlier runs
            // ({"type": "history"}); it reads no path, URL, program or query.
            if (sc.type == "history") {
                if (!sc.path.empty() || !sc.url.empty() || !sc.command.empty() || !sc.query.empty() ||
                    !sc.resources.empty() || !sc.auth_env.empty())
                    warnG("source \"" + sname + "\": a history source reads only the run history "
                          "(path, url, command, mcp, query, resources and auth_env are ignored)");
                sc.path.clear(); sc.url.clear(); sc.command.clear(); sc.query.clear();
                sc.resources.clear(); sc.auth_env.clear();
                gc.sources.push_back(std::move(sc));
                return;
            }
            if ((sc.type == "command" || sc.type == "mcp") && sc.command.empty()) {
                warnG("source \"" + sname + "\" has no program to run; ignored");
                return;
            }
            if ((sc.type == "file" || sc.type == "sqlite") && sc.path.empty()) {
                warnG("source \"" + sname + "\" has no path; ignored");
                return;
            }
            if (sc.type == "https") {
                // https only. Plain http only to a loopback host -- local test
                // servers, the same exception agent api_base makes.
                if (sc.url.rfind("https://", 0) != 0 && !naab::net::isLoopbackHttpUrl(sc.url)) {
                    warnG("source \"" + sname + "\": a URL must be https:// (plain http is allowed "
                          "only to a loopback host); ignored");
                    return;
                }
                if (!explicit_timeout) sc.timeout_ms = 2000;
            }
            if (sc.type == "command") {
#ifdef _WIN32
                warnG("source \"" + sname + "\": command sources are not supported on Windows "
                      "in this build; ignored");
                return;
#endif
                if (!explicit_timeout) sc.timeout_ms = 2000;
            }
            if (sc.type == "mcp") {
#ifdef _WIN32
                warnG("source \"" + sname + "\": MCP sources are not supported on Windows "
                      "in this build; ignored");
                return;
#endif
                // A server is started, initialized, listed and read on every
                // fetch: more time than one command. Bounded at 30 s.
                sc.timeout_ms = explicit_timeout ? std::max(1, std::min(30000, raw_timeout)) : 5000;
            }
            if (sc.type != "mcp" && !sc.resources.empty()) {
                warnG("source \"" + sname + "\": resources is read only for an MCP source; ignored");
                sc.resources.clear();
            }
            if (sc.type != "https" && !sc.auth_env.empty()) {
                warnG("source \"" + sname + "\": auth_env is read only for an https source; ignored");
                sc.auth_env.clear();
            }
            if (sc.type == "file" && !sc.query.empty()) {
                warnG("source \"" + sname + "\": query is read only for a database; ignored for a document");
            }
            if ((sc.type == "https" || sc.type == "command" || sc.type == "mcp") && !sc.query.empty()) {
                warnG("source \"" + sname + "\": query is read only for a database; an https, "
                      "command or MCP source is fetched whole and selected locally");
                sc.query.clear();
            }
            gc.sources.push_back(std::move(sc));
        };
        if (gj.contains("sources") && gj["sources"].is_array()) {
            for (auto& sj : gj["sources"]) addSource("", sj);
        } else if (gj.contains("sources") && gj["sources"].is_object()) {
            for (auto& [sname, sj] : gj["sources"].items()) addSource(sname, sj);
        }
        // Listing sources switches guidance on; "enabled": false switches it off.
        if (!gj.contains("enabled")) gc.enabled = !gc.sources.empty();

        auto sourceDeclared = [&](const std::string& name) {
            for (const auto& s : gc.sources) if (s.name == name) return true;
            return false;
        };

        if (gj.contains("rules") && gj["rules"].is_array()) {
            int idx = 0;
            for (auto& rj : gj["rules"]) {
                const std::string where = "rule " + std::to_string(idx++);
                if (!rj.is_object()) { warnG(where + " is not an object; ignored"); continue; }
                GuidanceRuleConfig rc;
                if (rj.contains("on") && rj["on"].is_string()) rc.on = rj["on"].get<std::string>();
                const std::string& on = rc.on;
                if (on == "start" || on == "validation_failed") {
                    rc.kind = on;
                } else if (on.rfind("signal:", 0) == 0 && on.size() > 7) {
                    rc.kind = "signal";
                    rc.arg = on.substr(7);
                } else if (on.rfind("violation:", 0) == 0 && on.size() > 10) {
                    rc.kind = "violation";
                    rc.arg = on.substr(10);
                } else {
                    warnG(where + " has trigger \"" + on + "\", which is not one of start, "
                          "validation_failed, signal:<name>, violation:<rule>; ignored");
                    continue;
                }
                if (rc.kind == "signal" && rc.arg != "*") {
                    bool known = false;
                    for (int si = 0; si < NUM_CDD_SIGNALS; si++)
                        if (rc.arg == kCddSignalKeys[si]) { known = true; break; }
                    if (!known) {
                        // Same trap as context_drift_signals: telemetry labels
                        // differ from config keys for S1-S7 and S19.
                        std::string hint;
                        for (int si = 0; si < NUM_CDD_SIGNALS; si++)
                            if (rc.arg == ContextDriftAnalyzer::signalName(si))
                                hint = std::string(" (the setting name is \"") + kCddSignalKeys[si] + "\")";
                        warnG(where + " names unknown signal \"" + rc.arg + "\"" + hint +
                              "; it can never fire, ignored");
                        continue;
                    }
                }
                auto readStrings = [](const nlohmann::json& v, std::vector<std::string>& out) {
                    if (v.is_string()) out.push_back(v.get<std::string>());
                    else if (v.is_array()) for (auto& e : v) if (e.is_string()) out.push_back(e.get<std::string>());
                };
                std::vector<std::string> to;
                if (rj.contains("to")) readStrings(rj["to"], to);
                for (const auto& t : to) {
                    if (t == "agent") rc.to_agent = true;
                    else if (t == "terminal") rc.to_terminal = true;
                    else warnG(where + " has unknown channel \"" + t + "\" (channels: agent, terminal)");
                }
                if (rc.kind == "violation" && rc.to_agent) {
                    warnG(where + ": a violation is delivered to the terminal only in this build; "
                          "\"agent\" ignored for it");
                    rc.to_agent = false;
                }
                if (rc.kind != "violation" && rc.to_terminal) {
                    warnG(where + ": only violation triggers reach the terminal; \"terminal\" ignored for \"" + on + "\"");
                    rc.to_terminal = false;
                }
                if (!rc.to_agent && !rc.to_terminal) {
                    warnG(where + " (\"" + on + "\") delivers to no channel; ignored");
                    continue;
                }
                std::vector<std::string> from;
                if (rj.contains("from")) readStrings(rj["from"], from);
                for (const auto& f : from) {
                    const std::string src = f.substr(0, f.find('#'));
                    if (!sourceDeclared(src)) {
                        warnG(where + " reads from \"" + f + "\", but no source \"" + src + "\" is declared; dropped");
                        continue;
                    }
                    rc.from.push_back(f);
                }
                if (rc.from.empty()) {
                    warnG(where + " (\"" + on + "\") has no usable source; ignored");
                    continue;
                }
                if (rj.contains("agents")) readStrings(rj["agents"], rc.agents);
                if (rj.contains("max_entries") && rj["max_entries"].is_number_integer())
                    rc.max_entries = std::max(1, std::min(10, rj["max_entries"].get<int>()));
                gc.rules.push_back(std::move(rc));
            }
        }
        // No rules: the engine routes by itself, over every source. A section
        // or row NAMED for the trigger is found first -- the check that
        // blocked, the drift signal that paid, the agent starting -- then a
        // strong keyword match; weak overlap delivers nothing.
        if (!gj.contains("rules") && !gc.sources.empty()) {
            std::vector<std::string> all;
            for (const auto& src : gc.sources) all.push_back(src.name);
            auto make = [&](const std::string& on, const std::string& kind, const std::string& arg,
                            bool agent, bool terminal) {
                GuidanceRuleConfig rc;
                rc.on = on; rc.kind = kind; rc.arg = arg; rc.from = all;
                rc.to_agent = agent; rc.to_terminal = terminal;
                rc.max_entries = 3; rc.automatic = true;   // one named match per source, at most 3
                gc.rules.push_back(std::move(rc));
            };
            make("start", "start", "", true, false);
            make("signal:*", "signal", "*", true, false);
            make("validation_failed", "validation_failed", "", true, false);
            make("violation:*", "violation", "*", false, true);
        }
        if (gc.enabled && gc.rules.empty()) {
            warnG("enabled, but no usable rule is configured; nothing will be delivered");
        }
    }

    // Contracts
    // The capability manifest (Bundle 11 PR 2): read once, before the
    // program runs, by GovernanceEngine::requireCapabilityManifest().
    if (j.contains("manifest") && j["manifest"].is_object()) {
        const auto& mf = j["manifest"];
        if (mf.contains("required") && mf["required"].is_boolean())
            rules_.manifest.required = mf["required"].get<bool>();
        parseRationale(mf, rules_.manifest.rationale);
    }
    if (j.contains("contracts") && j["contracts"].is_object()) {
        auto& ct = j["contracts"];
        if (ct.contains("level")) {
            parseLevelIfValid(ct["level"], rules_.contracts.level);
        }
        if (ct.contains("validate_inputs") && ct["validate_inputs"].is_boolean()) rules_.contracts.validate_inputs = ct["validate_inputs"].get<bool>();
        if (ct.contains("functions") && ct["functions"].is_object()) {
            for (auto& [fn_name, fn_obj] : ct["functions"].items()) {
                if (!fn_obj.is_object()) continue;
                FunctionContract fc;
                if (fn_obj.contains("description") && fn_obj["description"].is_string()) fc.description = fn_obj["description"].get<std::string>();
                if (fn_obj.contains("level")) {
                    parseLevelIfValid(fn_obj["level"], fc.level);
                }
                if (fn_obj.contains("return_type") && fn_obj["return_type"].is_string()) fc.return_type = fn_obj["return_type"].get<std::string>();
                if (fn_obj.contains("return_range") && fn_obj["return_range"].is_array() && fn_obj["return_range"].size() == 2) {
                    fc.has_return_range = true;
                    fc.return_range_min = fn_obj["return_range"][0].is_number() ? fn_obj["return_range"][0].get<double>() : 0.0;
                    fc.return_range_max = fn_obj["return_range"][1].is_number() ? fn_obj["return_range"][1].get<double>() : 0.0;
                }
                if (fn_obj.contains("return_min") && fn_obj["return_min"].is_number()) { fc.has_return_min = true; fc.return_min = fn_obj["return_min"].get<double>(); }
                if (fn_obj.contains("return_max") && fn_obj["return_max"].is_number()) { fc.has_return_max = true; fc.return_max = fn_obj["return_max"].get<double>(); }
                if (fn_obj.contains("return_one_of") && fn_obj["return_one_of"].is_array()) {
                    for (auto& v : fn_obj["return_one_of"]) {
                        // Handle non-string values (ints, bools) by converting to string
                        if (v.is_string()) {
                            if (v.is_string()) fc.return_one_of.push_back(v.get<std::string>());
                        } else {
                            fc.return_one_of.push_back(v.dump());
                        }
                    }
                }
                if (fn_obj.contains("return_non_empty") && fn_obj["return_non_empty"].is_boolean()) fc.return_non_empty = fn_obj["return_non_empty"].get<bool>();
                if (fn_obj.contains("return_keys") && fn_obj["return_keys"].is_array()) {
                    for (auto& k : fn_obj["return_keys"]) if (k.is_string()) fc.return_keys.push_back(k.get<std::string>());
                }
                if (fn_obj.contains("return_keys_non_null") && fn_obj["return_keys_non_null"].is_boolean()) fc.return_keys_non_null = fn_obj["return_keys_non_null"].get<bool>();
                if (fn_obj.contains("return_keys_non_empty") && fn_obj["return_keys_non_empty"].is_boolean()) fc.return_keys_non_empty = fn_obj["return_keys_non_empty"].get<bool>();
                if (fn_obj.contains("return_length_min") && fn_obj["return_length_min"].is_number_integer()) fc.return_length_min = fn_obj["return_length_min"].get<int>();
                if (fn_obj.contains("return_length_max") && fn_obj["return_length_max"].is_number_integer()) fc.return_length_max = fn_obj["return_length_max"].get<int>();
                if (fn_obj.contains("return_not_null") && fn_obj["return_not_null"].is_boolean()) fc.return_not_null = fn_obj["return_not_null"].get<bool>();
                if (fn_obj.contains("return_matches") && fn_obj["return_matches"].is_string()) fc.return_matches = fn_obj["return_matches"].get<std::string>();
                if (fn_obj.contains("params") && fn_obj["params"].is_array()) {
                    for (auto& p : fn_obj["params"]) if (p.is_string()) fc.params.push_back(p.get<std::string>());
                }
                if (fn_obj.contains("must_call") && fn_obj["must_call"].is_array()) {
                    for (auto& mc : fn_obj["must_call"]) if (mc.is_string()) fc.must_call.push_back(mc.get<std::string>());
                }
                if (fn_obj.contains("must_contain") && fn_obj["must_contain"].is_array()) {
                    for (auto& mc : fn_obj["must_contain"]) if (mc.is_string()) fc.must_contain.push_back(mc.get<std::string>());
                }
                // naab-29 L-08: arity constraints — supports both flat and nested format
                if (fn_obj.contains("min_arity") && fn_obj["min_arity"].is_number_integer()) {
                    fc.min_arity = fn_obj["min_arity"].get<int>();
                }
                if (fn_obj.contains("max_arity") && fn_obj["max_arity"].is_number_integer()) {
                    fc.max_arity = fn_obj["max_arity"].get<int>();
                }
                if (fn_obj.contains("arity") && fn_obj["arity"].is_object()) {
                    auto& ar = fn_obj["arity"];
                    if (ar.contains("min") && ar["min"].is_number_integer()) fc.min_arity = ar["min"].get<int>();
                    if (ar.contains("max") && ar["max"].is_number_integer()) fc.max_arity = ar["max"].get<int>();
                }
                // v6: must_produce — golden tests (array of {args: [...], expect: value})
                if (fn_obj.contains("must_produce") && fn_obj["must_produce"].is_array()) {
                    for (auto& tc : fn_obj["must_produce"]) {
                        if (!tc.is_object()) continue;
                        FunctionContract::MustProduceCase mpc;
                        if (tc.contains("args") && tc["args"].is_array()) {
                            for (auto& a : tc["args"]) mpc.args_json.push_back(a.dump());
                        }
                        if (tc.contains("expect")) mpc.expect_json = tc["expect"].dump();
                        fc.must_produce.push_back(std::move(mpc));
                    }
                }
                // v6: must_derive_from — static derivation check ({return_key: [param1, ...]})
                if (fn_obj.contains("must_derive_from") && fn_obj["must_derive_from"].is_object()) {
                    for (auto& [rk, params] : fn_obj["must_derive_from"].items()) {
                        FunctionContract::MustDeriveFromSpec spec;
                        spec.return_key = rk;
                        if (params.is_array()) {
                            for (auto& p : params) if (p.is_string()) spec.params.push_back(p.get<std::string>());
                        }
                        fc.must_derive_from.push_back(std::move(spec));
                    }
                }
                // v6: must_vary — anti-hardcoding (array of {key, across, fixtures?})
                if (fn_obj.contains("must_vary") && fn_obj["must_vary"].is_array()) {
                    for (auto& mv : fn_obj["must_vary"]) {
                        if (!mv.is_object()) continue;
                        FunctionContract::MustVarySpec spec;
                        if (mv.contains("key") && mv["key"].is_string()) spec.key = mv["key"].get<std::string>();
                        if (mv.contains("across") && mv["across"].is_string()) spec.across = mv["across"].get<std::string>();
                        if (mv.contains("fixtures") && mv["fixtures"].is_array()) {
                            for (auto& f : mv["fixtures"]) spec.fixtures_json.push_back(f.dump());
                        }
                        fc.must_vary.push_back(std::move(spec));
                    }
                }
                // v6: must_differentiate — mutation testing (array of {a, b, key})
                if (fn_obj.contains("must_differentiate") && fn_obj["must_differentiate"].is_array()) {
                    for (auto& md : fn_obj["must_differentiate"]) {
                        if (!md.is_object()) continue;
                        FunctionContract::MustDifferentiateCase dc;
                        if (md.contains("a")) dc.input_a_json = md["a"].dump();
                        if (md.contains("b")) dc.input_b_json = md["b"].dump();
                        if (md.contains("key") && md["key"].is_string()) dc.key = md["key"].get<std::string>();
                        fc.must_differentiate.push_back(std::move(dc));
                    }
                }
                // v6: must_handle_case — case-sensitivity awareness (array of {inputs: [...], expect: str})
                if (fn_obj.contains("must_handle_case") && fn_obj["must_handle_case"].is_array()) {
                    for (auto& mh : fn_obj["must_handle_case"]) {
                        if (!mh.is_object()) continue;
                        FunctionContract::MustHandleCaseSpec spec;
                        if (mh.contains("inputs") && mh["inputs"].is_array()) {
                            for (auto& inp : mh["inputs"]) spec.inputs_json.push_back(inp.dump());
                        }
                        if (mh.contains("expect") && mh["expect"].is_string()) spec.expect = mh["expect"].get<std::string>();
                        fc.must_handle_case.push_back(std::move(spec));
                    }
                }
                // v6: must_satisfy — invariant expressions (array of strings)
                if (fn_obj.contains("must_satisfy") && fn_obj["must_satisfy"].is_array()) {
                    for (auto& expr : fn_obj["must_satisfy"]) {
                        if (expr.is_string()) fc.must_satisfy.push_back(expr.get<std::string>());
                    }
                }
                // v6: must_satisfy_args — test inputs for must_satisfy (array of JSON values)
                if (fn_obj.contains("must_satisfy_args") && fn_obj["must_satisfy_args"].is_array()) {
                    for (auto& a : fn_obj["must_satisfy_args"]) {
                        fc.must_satisfy_args_json.push_back(a.dump());
                    }
                }
                // Bundle 11: requires / ensures, each a list of NAAb
                // expressions (a single string is one clause). Refused at load
                // -- never dropped -- when a value is not text or a clause is
                // not pure: a contract that silently checks nothing is the
                // failure this check exists to prevent (A111's rule).
                if (fn_obj.contains("requires")) {
                    parseContractClauses(fn_name, "requires", fn_obj["requires"], fc.requires_clauses);
                }
                if (fn_obj.contains("ensures")) {
                    parseContractClauses(fn_name, "ensures", fn_obj["ensures"], fc.ensures_clauses);
                }
                parseRationale(fn_obj, fc.rationale);
                rules_.contracts.functions[fn_name] = std::move(fc);
            }
        }
    }

    // Baselines
    if (j.contains("baselines") && j["baselines"].is_object()) {
        auto& bl = j["baselines"];
        rules_.explicitly_set.insert("baselines");
        if (bl.contains("enabled") && bl["enabled"].is_boolean()) rules_.baselines.enabled = bl["enabled"].get<bool>();
        if (bl.contains("level")) {
            parseLevelIfValid(bl["level"], rules_.baselines.level);
        }
        if (bl.contains("path") && bl["path"].is_string()) rules_.baselines.path = bl["path"].get<std::string>();
        if (bl.contains("tolerance") && bl["tolerance"].is_number()) rules_.baselines.tolerance = bl["tolerance"].get<double>();
        if (bl.contains("auto_record") && bl["auto_record"].is_boolean()) rules_.baselines.auto_record = bl["auto_record"].get<bool>();
        if (bl.contains("hash_keys") && bl["hash_keys"].is_boolean()) rules_.baselines.hash_keys = bl["hash_keys"].get<bool>();
    }

    // Taint Tracking
    if (j.contains("taint_tracking") && j["taint_tracking"].is_object()) {
        auto& tt = j["taint_tracking"];
        if (tt.contains("enabled") && tt["enabled"].is_boolean()) rules_.taint_tracking.enabled = tt["enabled"].get<bool>();
        if (tt.contains("lineage") && tt["lineage"].is_boolean()) rules_.taint_tracking.lineage = tt["lineage"].get<bool>();
        if (tt.contains("level") && tt["level"].is_string()) { rules_.taint_tracking.level = normalizeLevelName(tt["level"].get<std::string>()); rules_.explicitly_set.insert("taint_tracking.level"); }
        if (tt.contains("sources") && tt["sources"].is_array()) {
            for (const auto& s : tt["sources"]) {
                if (s.is_string()) rules_.taint_tracking.sources.push_back(s.get<std::string>());
            }
        }
        if (tt.contains("sinks") && tt["sinks"].is_array()) {
            for (const auto& s : tt["sinks"]) {
                if (s.is_string()) rules_.taint_tracking.sinks.push_back(s.get<std::string>());
            }
            // Gap 5/9: Auto-expand sink equivalents — file.write and file.append
            // are the same operation, so configuring one should include the other.
            static const std::vector<std::pair<std::string, std::string>> sink_equivalents = {
                {"file.write", "file.append"},
                {"file.append", "file.write"}
            };
            for (const auto& [configured, equivalent] : sink_equivalents) {
                bool has_configured = false, has_equivalent = false;
                for (const auto& s : rules_.taint_tracking.sinks) {
                    if (s == configured) has_configured = true;
                    if (s == equivalent) has_equivalent = true;
                }
                if (has_configured && !has_equivalent) {
                    rules_.taint_tracking.sinks.push_back(equivalent);
                }
            }
        }
        if (tt.contains("sanitizers") && tt["sanitizers"].is_array()) {
            for (const auto& s : tt["sanitizers"]) {
                if (s.is_string()) rules_.taint_tracking.sanitizers.push_back(s.get<std::string>());
            }
        }
        parseRationale(tt, rules_.taint_tracking.rationale);
        if (tt.contains("gate_cross_block") && tt["gate_cross_block"].is_boolean()) rules_.taint_tracking.gate_cross_block = tt["gate_cross_block"].get<bool>();
        if (tt.contains("cross_block_level")) {
            auto lv = parseLevelOnly(tt["cross_block_level"]);
            rules_.taint_tracking.cross_block_level = lv;
        }
    }

    // --- Approval config (APPROVAL_REQUIRED tier) ---
    if (j.contains("approval") && j["approval"].is_object()) {
        auto& ap = j["approval"];
        if (ap.contains("store_path") && ap["store_path"].is_string()) rules_.approval.store_path = ap["store_path"].get<std::string>();
        if (ap.contains("approver_keys") && ap["approver_keys"].is_array()) {
            for (const auto& k : ap["approver_keys"]) {
                if (k.is_string()) rules_.approval.approver_keys.push_back(k.get<std::string>());
            }
        }
        if (ap.contains("default_expiry_hours") && ap["default_expiry_hours"].is_number_integer()) { rules_.approval.default_expiry_hours = ap["default_expiry_hours"].get<int>(); rules_.explicitly_set.insert("approval.default_expiry_hours"); }
    }

    // --- Trust Policy (Authority Decay) ---
    if (j.contains("trust") && j["trust"].is_object()) {
        auto& tp = j["trust"];
        if (tp.contains("max_signature_age_days") && tp["max_signature_age_days"].is_number_integer()) {
            rules_.trust_policy.max_signature_age_days = tp["max_signature_age_days"].get<int>(); rules_.explicitly_set.insert("trust_policy.max_signature_age_days"); }
        if (tp.contains("require_fresh_signature") && tp["require_fresh_signature"].is_boolean()) {
            rules_.trust_policy.require_fresh_signature = tp["require_fresh_signature"].get<bool>(); rules_.explicitly_set.insert("trust_policy.require_fresh_signature"); }
        if (tp.contains("stale_signature_level") && tp["stale_signature_level"].is_string()) {
            rules_.explicitly_set.insert("trust_policy.stale_signature_level");
            // This level, a prerequisite's, contradiction_detection.max_level and
            // a runtime pin's read every value but hard and soft as advisory: a typo ("hardd"), and approval_required
            // and detect, which are stricter, only warned (X35). They set only a
            // level, so an unknown one is hard, as at every such key (A237).
            rules_.trust_policy.stale_signature_level = parseLevelOnly(tp["stale_signature_level"]);
        }
        if (tp.contains("check_key_expiry") && tp["check_key_expiry"].is_boolean()) {
            rules_.trust_policy.check_key_expiry = tp["check_key_expiry"].get<bool>(); rules_.explicitly_set.insert("trust_policy.check_key_expiry"); }
        if (tp.contains("check_revocation") && tp["check_revocation"].is_boolean()) {
            rules_.trust_policy.check_revocation = tp["check_revocation"].get<bool>(); rules_.explicitly_set.insert("trust_policy.check_revocation"); }
    }

    // --- Prerequisites (Environment Attestation) ---
    if (j.contains("prerequisites") && j["prerequisites"].is_object()) {
        auto& pr = j["prerequisites"];
        rules_.explicitly_set.insert("prerequisites");
        if (pr.contains("enabled") && pr["enabled"].is_boolean()) rules_.prerequisites.enabled = pr["enabled"].get<bool>();
        if (pr.contains("checks") && pr["checks"].is_array()) {
            for (const auto& chk : pr["checks"]) {
                PrerequisiteCheck pc;
                if (chk.contains("type") && chk["type"].is_string()) pc.type = chk["type"].get<std::string>();
                if (chk.contains("name") && chk["name"].is_string()) pc.name = chk["name"].get<std::string>();
                if (chk.contains("required") && chk["required"].is_string()) pc.required = chk["required"].get<std::string>();
                if (chk.contains("level") && chk["level"].is_string()) {
                    pc.level = parseLevelOnly(chk["level"]);   // X35
                }
                if (chk.contains("message") && chk["message"].is_string()) pc.message = chk["message"].get<std::string>();
                rules_.prerequisites.checks.push_back(std::move(pc));
            }
        }
    }

    // --- Contradiction Detection ---
    if (j.contains("contradiction_detection") && j["contradiction_detection"].is_object()) {
        auto& cd = j["contradiction_detection"];
        rules_.explicitly_set.insert("contradiction_detection");
        if (cd.contains("enabled") && cd["enabled"].is_boolean()) rules_.contradiction_detection.enabled = cd["enabled"].get<bool>();
        if (cd.contains("max_level") && cd["max_level"].is_string()) {
            rules_.contradiction_detection.max_level = parseLevelOnly(cd["max_level"]);   // X35
        }
    }

    // --- Dynamic Code Generation (codegen) ---
    if (j.contains("codegen") && j["codegen"].is_object()) {
        auto& cg = j["codegen"];
        rules_.explicitly_set.insert("codegen");
        if (cg.contains("enabled") && cg["enabled"].is_boolean())
            rules_.codegen.enabled = cg["enabled"].get<bool>();
        // A237: the level codegen refusals are enforced at, read like every
        // other level-only key -- detect and approval_required as written, an
        // unknown value at hard with the load warning. It mapped everything
        // but hard and soft to ADVISORY (written when this key was read by
        // nothing, A88), so a typo lowered the hard default to a refusal the
        // program catches and runs past, and "detect" was not detect.
        if (cg.contains("level") && cg["level"].is_string())
            rules_.codegen.level = parseLevelOnly(cg["level"]);
        if (cg.contains("rationale") && cg["rationale"].is_string())
            rules_.codegen.rationale = cg["rationale"].get<std::string>();
        if (cg.contains("max_code_size_bytes") && cg["max_code_size_bytes"].is_number_integer())
            rules_.codegen.max_code_size_bytes = std::max(0, cg["max_code_size_bytes"].get<int>());
        if (cg.contains("max_code_lines") && cg["max_code_lines"].is_number_integer())
            rules_.codegen.max_code_lines = std::max(0, cg["max_code_lines"].get<int>());
        if (cg.contains("timeout_seconds") && cg["timeout_seconds"].is_number_integer())
            rules_.codegen.timeout_seconds = std::max(0, cg["timeout_seconds"].get<int>());
        if (cg.contains("max_cumulative_code_bytes") && cg["max_cumulative_code_bytes"].is_number_integer())
            rules_.codegen.max_cumulative_code_bytes = std::max(0, cg["max_cumulative_code_bytes"].get<int>());
        if (cg.contains("max_cumulative_calls") && cg["max_cumulative_calls"].is_number_integer())
            rules_.codegen.max_cumulative_calls = std::max(0, cg["max_cumulative_calls"].get<int>());
        if (cg.contains("max_cumulative_calls_per_agent") && cg["max_cumulative_calls_per_agent"].is_number_integer())
            rules_.codegen.max_cumulative_calls_per_agent = std::max(0, cg["max_cumulative_calls_per_agent"].get<int>());
        if (cg.contains("allow_tainted_code") && cg["allow_tainted_code"].is_boolean())
            rules_.codegen.allow_tainted_code = cg["allow_tainted_code"].get<bool>();
        if (cg.contains("max_nesting_depth") && cg["max_nesting_depth"].is_number_integer())
            rules_.codegen.max_nesting_depth = std::max(0, cg["max_nesting_depth"].get<int>());
        if (cg.contains("allowed_languages") && cg["allowed_languages"].is_array()) {
            for (const auto& lang : cg["allowed_languages"]) {
                if (lang.is_string()) rules_.codegen.allowed_languages.push_back(configRuntime(lang.get<std::string>(), "codegen.allowed_languages"));
            }
        }
        if (cg.contains("blocked_languages") && cg["blocked_languages"].is_array()) {
            for (const auto& lang : cg["blocked_languages"]) {
                if (lang.is_string()) rules_.codegen.blocked_languages.push_back(configRuntime(lang.get<std::string>(), "codegen.blocked_languages"));
            }
        }
        if (cg.contains("sanitize_stderr") && cg["sanitize_stderr"].is_boolean())
            rules_.codegen.sanitize_stderr = cg["sanitize_stderr"].get<bool>();
        if (cg.contains("max_stderr_chars") && cg["max_stderr_chars"].is_number_integer())
            rules_.codegen.max_stderr_chars = std::max(0, cg["max_stderr_chars"].get<int>());
    }

    // --- Telemetry output config ---
    if (j.contains("telemetry") && j["telemetry"].is_object()) {
        auto& tel = j["telemetry"];
        rules_.explicitly_set.insert("telemetry");
        if (tel.contains("enabled") && tel["enabled"].is_boolean()) rules_.telemetry_output.enabled = tel["enabled"].get<bool>();
        if (tel.contains("output_file") && tel["output_file"].is_string()) rules_.telemetry_output.output_file = tel["output_file"].get<std::string>();
        if (tel.contains("tamper_evidence") && tel["tamper_evidence"].is_object()) {
            auto& te = tel["tamper_evidence"];
            if (te.contains("enabled") && te["enabled"].is_boolean()) {
                rules_.telemetry_output.tamper_evidence.enabled = te["enabled"].get<bool>();
                rules_.explicitly_set.insert("telemetry.tamper_evidence.enabled");
            }
            if (te.contains("algorithm") && te["algorithm"].is_string()) rules_.telemetry_output.tamper_evidence.algorithm = te["algorithm"].get<std::string>();
            if (te.contains("chain_genesis") && te["chain_genesis"].is_string()) rules_.telemetry_output.tamper_evidence.chain_genesis = te["chain_genesis"].get<std::string>();
            if (te.contains("hmac_key") && te["hmac_key"].is_string()) rules_.telemetry_output.tamper_evidence.hmac_key = te["hmac_key"].get<std::string>();
            if (te.contains("hmac_key_env") && te["hmac_key_env"].is_string()) {
                std::string env_name = te["hmac_key_env"].get<std::string>();
                if (!env_name.empty()) rules_.key_env_names.push_back(env_name);  // A33(b)
                const char* env_val = std::getenv(env_name.c_str());
                if (env_val) rules_.telemetry_output.tamper_evidence.hmac_key = env_val;
                if (!env_name.empty() && (!env_val || env_val[0] == '\0'))
                    rules_.telemetry_output.tamper_evidence.key_variable_unset = true;   // A239
            }
        }
        if (tel.contains("decision_snapshots") && tel["decision_snapshots"].is_boolean())
            rules_.telemetry_output.decision_snapshots = tel["decision_snapshots"].get<bool>();

        // Forwarding config
        if (tel.contains("webhook_url") && tel["webhook_url"].is_string())
            rules_.telemetry_output.webhook_url = tel["webhook_url"].get<std::string>();
        if (tel.contains("webhook_auth_header") && tel["webhook_auth_header"].is_string())
            rules_.telemetry_output.webhook_auth_header = tel["webhook_auth_header"].get<std::string>();
        if (tel.contains("webhook_auth_env") && tel["webhook_auth_env"].is_string()) {
            std::string env_name = tel["webhook_auth_env"].get<std::string>();
            // Withheld like the chain keys (A33(b)): it is the credential the
            // engine posts telemetry with, so a program that read it could post
            // forged events to the operator's webhook.
            if (!env_name.empty()) rules_.key_env_names.push_back(env_name);
            const char* env_val = std::getenv(env_name.c_str());
            if (!env_name.empty() && (!env_val || env_val[0] == '\0'))
                rules_.telemetry_output.webhook_auth_variable_unset = true;   // A239
            if (env_val) {
                // H2: raw value — user provides full scheme ("Bearer xxx", "Basic xxx", etc.)
                std::string val(env_val);
                // H1: strip CR/LF to prevent HTTP header injection via env var
                for (auto it = val.begin(); it != val.end(); ) {
                    if (*it == '\r' || *it == '\n') it = val.erase(it);
                    else ++it;
                }
                rules_.telemetry_output.webhook_auth_header = val;
            }
        }
        if (tel.contains("forward_batch_size") && tel["forward_batch_size"].is_number_integer()) {
            int v = tel["forward_batch_size"].get<int>();
            rules_.telemetry_output.forward_batch_size = v < 1 ? 1 : v;
        }
        if (tel.contains("forward_timeout_ms") && tel["forward_timeout_ms"].is_number_integer()) {
            int v = tel["forward_timeout_ms"].get<int>();
            rules_.telemetry_output.forward_timeout_ms = v < 1 ? 1 : v;  // 0 = infinite in libcurl
        }
        if (tel.contains("forward_retry_count") && tel["forward_retry_count"].is_number_integer()) {
            int v = tel["forward_retry_count"].get<int>();
            rules_.telemetry_output.forward_retry_count = v < 0 ? 0 : v;
        }
        if (tel.contains("forward_buffer_max") && tel["forward_buffer_max"].is_number_integer()) {
            int v = tel["forward_buffer_max"].get<int>();
            rules_.telemetry_output.forward_buffer_max = v < 0 ? 0 : v;
        }
        if (tel.contains("forward_shutdown_drain_ms") && tel["forward_shutdown_drain_ms"].is_number_integer()) {
            int v = tel["forward_shutdown_drain_ms"].get<int>();
            rules_.telemetry_output.forward_shutdown_drain_ms = v < 0 ? 0 : v;
        }
        // Fix 4B: opt-in telemetry check deduplication
        if (tel.contains("deduplicate_checks") && tel["deduplicate_checks"].is_boolean()) {
            rules_.telemetry_output.deduplicate_checks = tel["deduplicate_checks"].get<bool>();
        }

        // Agent interaction transcript
        if (tel.contains("transcript") && tel["transcript"].is_object()) {
            auto& tr = tel["transcript"];
            if (tr.contains("enabled") && tr["enabled"].is_boolean())
                rules_.transcript.enabled = tr["enabled"].get<bool>();
            if (tr.contains("output_file") && tr["output_file"].is_string())
                rules_.transcript.output_file = tr["output_file"].get<std::string>();
            if (tr.contains("agents") && tr["agents"].is_array()) {
                for (const auto& a : tr["agents"]) {
                    if (a.is_string())
                        rules_.transcript.agents.push_back(a.get<std::string>());
                }
            }
        }
    }

    // Auto-enable tamper-evident hash chain when output_file is set
    // but tamper_evidence.enabled was not explicitly configured.
    // Matches pulse monitor expectation (DEGRADED when chain not advancing).
    if (!rules_.telemetry_output.output_file.empty()
            && !rules_.explicitly_set.count("telemetry.tamper_evidence.enabled")) {
        rules_.telemetry_output.tamper_evidence.enabled = true;
    }

    // --- Agents (unified config: permissions + LLM) ---
    // Prefer "agents" key; fall back to legacy "agent_roles" for backward compat
    std::string agents_key = j.contains("agents") ? "agents" : "agent_roles";
    std::unordered_set<std::string> agents_with_explicit_timeout;
    // Only the object form ({"name": {...}}) is read; any other non-null value
    // is refused before this runs (checkRestrictionTypes, A100).
    if (j.contains(agents_key) && j[agents_key].is_object()) {
        for (auto& [name, cfg_json] : j[agents_key].items()) {
            AgentConfig agent;
            agent.name = name;

            // --- Permissions ---
            if (cfg_json.contains("allowed_languages") && cfg_json["allowed_languages"].is_array())
                for (const auto& l : cfg_json["allowed_languages"])
                    if (l.is_string()) agent.allowed_languages.push_back(configRuntime(l.get<std::string>(), "agents.<name>.allowed_languages"));
            if (cfg_json.contains("blocked_languages") && cfg_json["blocked_languages"].is_array())
                for (const auto& l : cfg_json["blocked_languages"])
                    if (l.is_string()) agent.blocked_languages.push_back(configRuntime(l.get<std::string>(), "agents.<name>.blocked_languages"));
            if (cfg_json.contains("blocked_paths") && cfg_json["blocked_paths"].is_array())
                for (const auto& p : cfg_json["blocked_paths"])
                    if (p.is_string()) agent.blocked_paths.push_back(p.get<std::string>());
            if (cfg_json.contains("allowed_paths") && cfg_json["allowed_paths"].is_array())
                for (const auto& p : cfg_json["allowed_paths"])
                    if (p.is_string()) agent.allowed_paths.push_back(p.get<std::string>());
            // V-GOV-018: per-agent shell capability
            if (cfg_json.contains("shell_allowed") && cfg_json["shell_allowed"].is_boolean()) {
                agent.shell_allowed = cfg_json["shell_allowed"].get<bool>();
                agent.shell_allowed_set = true;
            }
            if (!agent.shell_allowed_set && cfg_json.contains("capabilities") && cfg_json["capabilities"].is_object()) {
                auto& caps = cfg_json["capabilities"];
                if (caps.contains("shell") && caps["shell"].is_boolean()) {
                    agent.shell_allowed = caps["shell"].get<bool>();
                    agent.shell_allowed_set = true;
                } else if (caps.contains("shell") && caps["shell"].is_object()) {
                    auto& sh = caps["shell"];
                    if (sh.contains("enabled") && sh["enabled"].is_boolean()) {
                        agent.shell_allowed = sh["enabled"].get<bool>();
                        agent.shell_allowed_set = true;
                    }
                }
            }

            // Per-agent network override
            if (cfg_json.contains("network_allowed") && cfg_json["network_allowed"].is_boolean()) {
                agent.network_allowed = cfg_json["network_allowed"].get<bool>();
                agent.network_allowed_set = true;
            }
            // Opt out of the CONTENT half of shell_allowed (response-text scan)
            // while leaving the EXECUTION half in force. Unset = scan still runs.
            if (cfg_json.contains("shell_content_allowed") &&
                cfg_json["shell_content_allowed"].is_boolean()) {
                agent.shell_content_allowed = cfg_json["shell_content_allowed"].get<bool>();
                agent.shell_content_allowed_set = true;
            }
            // Fine-grained action matrix
            if (cfg_json.contains("allowed_actions") && cfg_json["allowed_actions"].is_array()) {
                for (const auto& a : cfg_json["allowed_actions"]) {
                    if (a.is_string()) agent.allowed_actions.push_back(a.get<std::string>());
                }
            }

            // --- LLM config (only present in "agents" key, not legacy "agent_roles") ---
            if (agents_key == "agents") {
                if (cfg_json.contains("provider") && cfg_json["provider"].is_string())
                    agent.provider = cfg_json["provider"].get<std::string>();
                // model: string or array (fallback chain)
                if (cfg_json.contains("model")) {
                    if (cfg_json["model"].is_array()) {
                        agent.model_chain.clear();
                        for (const auto& m : cfg_json["model"])
                            if (m.is_string()) agent.model_chain.push_back(m.get<std::string>());
                        if (!agent.model_chain.empty())
                            agent.model = agent.model_chain[0];
                    } else if (cfg_json["model"].is_string()) {
                        agent.model = cfg_json["model"].get<std::string>();
                        agent.model_chain = {agent.model};
                    }
                }
                // api_key_env: string or array (key rotation)
                if (cfg_json.contains("api_key_env")) {
                    if (cfg_json["api_key_env"].is_array()) {
                        agent.api_key_envs.clear();
                        for (const auto& k : cfg_json["api_key_env"])
                            if (k.is_string()) agent.api_key_envs.push_back(k.get<std::string>());
                        if (!agent.api_key_envs.empty())
                            agent.api_key_env = agent.api_key_envs[0];
                    } else if (cfg_json["api_key_env"].is_string()) {
                        agent.api_key_env = cfg_json["api_key_env"].get<std::string>();
                        agent.api_key_envs = {agent.api_key_env};
                    }
                }
                if (cfg_json.contains("max_tokens") && cfg_json["max_tokens"].is_number_integer())
                    agent.max_tokens = cfg_json["max_tokens"].get<int>();
                if (cfg_json.contains("min_tokens") && cfg_json["min_tokens"].is_number_integer())
                    agent.min_tokens = std::max(0, cfg_json["min_tokens"].get<int>());
                if (cfg_json.contains("system_prompt") && cfg_json["system_prompt"].is_string())
                    agent.system_prompt = cfg_json["system_prompt"].get<std::string>();
                if (cfg_json.contains("tools") && cfg_json["tools"].is_array())
                    for (const auto& t : cfg_json["tools"])
                        if (t.is_string()) agent.tools.push_back(t.get<std::string>());
                // Tool execution configuration
                if (cfg_json.contains("tools_enabled") && cfg_json["tools_enabled"].is_boolean())
                    agent.tools_enabled = cfg_json["tools_enabled"].get<bool>();
                if (cfg_json.contains("max_tool_calls_per_turn") && cfg_json["max_tool_calls_per_turn"].is_number_integer())
                    agent.max_tool_calls_per_turn = std::max(1, cfg_json["max_tool_calls_per_turn"].get<int>());
                if (cfg_json.contains("max_tool_loop_turns") && cfg_json["max_tool_loop_turns"].is_number_integer())
                    agent.max_tool_loop_turns = std::max(1, cfg_json["max_tool_loop_turns"].get<int>());
                if (cfg_json.contains("tool_result_max_chars") && cfg_json["tool_result_max_chars"].is_number_integer())
                    agent.tool_result_max_chars = std::max(0, cfg_json["tool_result_max_chars"].get<int>());
                if (cfg_json.contains("tool_result_max_total_chars") && cfg_json["tool_result_max_total_chars"].is_number_integer())
                    agent.tool_result_max_total_chars = std::max(0, cfg_json["tool_result_max_total_chars"].get<int>());
                if (cfg_json.contains("tool_timeout_seconds") && cfg_json["tool_timeout_seconds"].is_number_integer())
                    agent.tool_timeout_seconds = std::max(1, cfg_json["tool_timeout_seconds"].get<int>());
                if (cfg_json.contains("max_turns") && cfg_json["max_turns"].is_number_integer())
                    agent.max_turns = cfg_json["max_turns"].get<int>();
                if (cfg_json.contains("max_total_tokens") && cfg_json["max_total_tokens"].is_number_integer())
                    agent.max_total_tokens = cfg_json["max_total_tokens"].get<int>();
                // agent.propose() candidate cap (0 = propose disabled)
                if (cfg_json.contains("propose_candidates_max") && cfg_json["propose_candidates_max"].is_number_integer())
                    agent.propose_candidates_max = std::max(0, cfg_json["propose_candidates_max"].get<int>());
                if (cfg_json.contains("temperature") && cfg_json["temperature"].is_number())
                    agent.temperature = cfg_json["temperature"].get<double>();
                if (cfg_json.contains("stop_reason_action") && cfg_json["stop_reason_action"].is_string())
                    agent.stop_reason_action = cfg_json["stop_reason_action"].get<std::string>();
                if (cfg_json.contains("stream") && cfg_json["stream"].is_boolean())
                    agent.stream = cfg_json["stream"].get<bool>();
                if (cfg_json.contains("timeout") && cfg_json["timeout"].is_number_integer()) {
                    agent.timeout_seconds = cfg_json["timeout"].get<int>();
                    agents_with_explicit_timeout.insert(name);
                }
                if (cfg_json.contains("response_format") && cfg_json["response_format"].is_string())
                    agent.response_format = cfg_json["response_format"].get<std::string>();
                if (cfg_json.contains("risk_budget") && cfg_json["risk_budget"].is_number_integer()) {
                    agent.risk_budget = cfg_json["risk_budget"].get<int>();
                    if (agent.risk_budget < 0) agent.risk_budget = 0;
                }
                // API endpoint base override — https only, except loopback (test stubs)
                if (cfg_json.contains("api_base") && cfg_json["api_base"].is_string()) {
                    std::string base = cfg_json["api_base"].get<std::string>();
                    bool https = base.rfind("https://", 0) == 0;
                    // The host itself, not a string prefix: a prefix accepted
                    // "http://127.0.0.1@other-host/" (userinfo) and sent the
                    // API key there in cleartext.
                    bool loopback_http = naab::net::isLoopbackHttpUrl(base);
                    if (https || loopback_http) {
                        agent.api_base = base;
                    } else if (!base.empty()) {
                        fprintf(stderr, "[governance] agent '%s': api_base ignored "
                                "(must be https:// or loopback http://)\n", name.c_str());
                    }
                }
                // Thinking budget — -1=provider default, 0=disable, >0=budget
                if (cfg_json.contains("thinking_budget") && cfg_json["thinking_budget"].is_number_integer()) {
                    agent.thinking_budget = cfg_json["thinking_budget"].get<int>();
                    if (agent.thinking_budget < -1) agent.thinking_budget = -1;
                }
                // Standing Lease — TTL on agent authorization
                if (cfg_json.contains("standing_lease_turns") && cfg_json["standing_lease_turns"].is_number_integer())
                    agent.standing_lease_turns = std::max(0, cfg_json["standing_lease_turns"].get<int>());
                if (cfg_json.contains("standing_lease_seconds") && cfg_json["standing_lease_seconds"].is_number_integer())
                    agent.standing_lease_seconds = std::max(0, cfg_json["standing_lease_seconds"].get<int>());
                // Context windowing
                if (cfg_json.contains("context_window") && cfg_json["context_window"].is_number_integer())
                    agent.context_window = std::max(0, cfg_json["context_window"].get<int>());
                if (cfg_json.contains("context_strategy") && cfg_json["context_strategy"].is_string()) {
                    std::string val = cfg_json["context_strategy"].get<std::string>();
                    if (val == "full" || val == "recent" || val == "summary")
                        agent.context_strategy = val;
                }
                // Retry configuration
                if (cfg_json.contains("retry") && cfg_json["retry"].is_object()) {
                    auto& r = cfg_json["retry"];
                    if (r.contains("max_attempts") && r["max_attempts"].is_number_integer())
                        agent.retry.max_attempts = std::max(1, r["max_attempts"].get<int>());
                    if (r.contains("backoff_ms") && r["backoff_ms"].is_number_integer())
                        agent.retry.backoff_ms = std::max(0, r["backoff_ms"].get<int>());
                    if (r.contains("backoff_multiplier") && r["backoff_multiplier"].is_number())
                        agent.retry.backoff_multiplier = std::max(1.0, r["backoff_multiplier"].get<double>());
                    if (r.contains("jitter") && r["jitter"].is_boolean())
                        agent.retry.jitter = r["jitter"].get<bool>();
                    if (r.contains("retry_on") && r["retry_on"].is_array()) {
                        agent.retry.retry_on.clear();
                        for (const auto& c : r["retry_on"]) { if (c.is_number_integer()) agent.retry.retry_on.push_back(c.get<int>()); }
                    }
                    if (r.contains("throttle_key_on") && r["throttle_key_on"].is_array()) {
                        agent.retry.throttle_key_on.clear();
                        for (const auto& c : r["throttle_key_on"]) { if (c.is_number_integer()) agent.retry.throttle_key_on.push_back(c.get<int>()); }
                    }
                    if (r.contains("throttle_cooldown_seconds") && r["throttle_cooldown_seconds"].is_number_integer()) {
                        agent.retry.throttle_cooldown_seconds = std::max(0, r["throttle_cooldown_seconds"].get<int>());
                    }
                    if (r.contains("skip_key_on") && r["skip_key_on"].is_array()) {
                        agent.retry.skip_key_on.clear();
                        for (const auto& c : r["skip_key_on"]) { if (c.is_number_integer()) agent.retry.skip_key_on.push_back(c.get<int>()); }
                    }
                    if (r.contains("fallback_model_on") && r["fallback_model_on"].is_array()) {
                        agent.retry.fallback_model_on.clear();
                        for (const auto& c : r["fallback_model_on"]) { if (c.is_number_integer()) agent.retry.fallback_model_on.push_back(c.get<int>()); }
                    }
                    if (r.contains("never_retry") && r["never_retry"].is_array()) {
                        agent.retry.never_retry.clear();
                        for (const auto& c : r["never_retry"]) { if (c.is_number_integer()) agent.retry.never_retry.push_back(c.get<int>()); }
                    }
                    if (r.contains("key_retry_after_seconds") && r["key_retry_after_seconds"].is_number_integer())
                        agent.retry.key_retry_after_seconds = std::max(0, r["key_retry_after_seconds"].get<int>());
                }
                // Rate limit configuration
                if (cfg_json.contains("rate_limit") && cfg_json["rate_limit"].is_object()) {
                    auto& rl = cfg_json["rate_limit"];
                    if (rl.contains("requests_per_minute") && rl["requests_per_minute"].is_number_integer())
                        agent.rate_limit.requests_per_minute = std::max(0, rl["requests_per_minute"].get<int>());
                    if (rl.contains("delay_between_calls_ms") && rl["delay_between_calls_ms"].is_number_integer())
                        agent.rate_limit.delay_between_calls_ms = std::max(0, rl["delay_between_calls_ms"].get<int>());
                }
                // Output Contract — validation schema for LLM responses (Phase 7)
                if (cfg_json.contains("output_contract") && cfg_json["output_contract"].is_object()) {
                    auto& oc = cfg_json["output_contract"];
                    if (oc.contains("format") && oc["format"].is_string())
                        agent.output_contract.format = oc["format"].get<std::string>();
                    // A241: the level a violation is refused at (default detect).
                    if (oc.contains("level"))
                        parseLevelIfValid(oc["level"], agent.output_contract.level);
                    // Only "json" has checks behind it; required_fields,
                    // field_types and regex_checks are all keyed by a JSON
                    // field. Any other format declares a contract that checks
                    // nothing but an empty reply -- the living-script configs
                    // carry "text" contracts with regex_checks that never ran.
                    if (!agent.output_contract.format.empty() &&
                        agent.output_contract.format != "json") {
                        naab::safePrint(stderr,
                            "[governance] Warning: agent \"{}\" output_contract.format \"{}\" "
                            "is not validated - only \"json\" is. Its required_fields, "
                            "field_types and regex_checks apply to JSON fields and do nothing "
                            "here; only an empty reply is refused.\n",
                            name, agent.output_contract.format);
                    }
                    if (oc.contains("required_fields") && oc["required_fields"].is_array()) {
                        agent.output_contract.required_fields.clear();
                        for (const auto& f : oc["required_fields"])
                            if (f.is_string()) agent.output_contract.required_fields.push_back(f.get<std::string>());
                    }
                    if (oc.contains("field_types") && oc["field_types"].is_object()) {
                        agent.output_contract.field_types.clear();
                        for (auto& [field, type] : oc["field_types"].items())
                            if (type.is_string()) agent.output_contract.field_types[field] = type.get<std::string>();
                    }
                    if (oc.contains("regex_checks") && oc["regex_checks"].is_object()) {
                        agent.output_contract.regex_checks.clear();
                        for (auto& [field, pattern] : oc["regex_checks"].items())
                            if (pattern.is_string()) agent.output_contract.regex_checks[field] = pattern.get<std::string>();
                    }
                }

                // Per-agent CDD signal overrides (keys = canonical signal
                // config names; unknown keys warn instead of silently
                // fail-opening on a typo)
                if (cfg_json.contains("context_drift_signals") &&
                    cfg_json["context_drift_signals"].is_object()) {
                    for (auto& [sig_key, sig_val] : cfg_json["context_drift_signals"].items()) {
                        bool known = false;
                        for (int si = 0; si < NUM_CDD_SIGNALS; si++) {
                            if (sig_key == kCddSignalKeys[si]) { known = true; break; }
                        }
                        if (!known) {
                            // The name a reader is most likely to type here is
                            // the one they just saw firing in telemetry -- and
                            // for four signals that is NOT the config key:
                            //
                            //   config key                   telemetry label
                            //   circular_actions             circular
                            //   intent_contradictions        contradictions
                            //   vocabulary_contraction       vocab_contraction
                            //   capability_underutilization  capability_underutil
                            //
                            // penalties_detail/signals_detail print signalName();
                            // this parser matches kCddSignalKeys. Copying a name
                            // across therefore disables NOTHING: the signal keeps
                            // firing and paying, and the only symptom is one
                            // stderr line that says "unknown" about a signal the
                            // operator can plainly see working.
                            //
                            // The alias is deliberately NOT accepted. A second
                            // spelling silently working would be config surface
                            // the ratchet comparison and the override bitmask do
                            // not know about. Naming the canonical key turns a
                            // dead-end warning into the fix.
                            const char* suggestion = nullptr;
                            for (int si = 0; si < NUM_CDD_SIGNALS; si++) {
                                if (sig_key == ContextDriftAnalyzer::signalName(si)) {
                                    suggestion = kCddSignalKeys[si];
                                    break;
                                }
                            }
                            if (suggestion) {
                                fprintf(stderr,
                                    "[governance] Warning: unknown context_drift_signals key \"%s\" "
                                    "for agent \"%s\" — that is the telemetry label; "
                                    "the config key is \"%s\" (signal NOT overridden)\n",
                                    sig_key.c_str(), agent.name.c_str(), suggestion);
                            } else {
                                fprintf(stderr,
                                    "[governance] Warning: unknown context_drift_signals key \"%s\" for agent \"%s\"\n",
                                    sig_key.c_str(), agent.name.c_str());
                            }
                            continue;
                        }
                        if (sig_val.is_boolean()) {
                            agent.context_drift_signals[sig_key] = sig_val.get<bool>();
                        }
                    }
                }
            }

            rules_.agents.push_back(agent);
        }
    }

    // --- Pipeline shapes (Bundle 23 PR 2) ---
    // Parsed and checked whole by the shape core (include/naab/shape.h): a
    // key it does not read, a value of the wrong type, a graph a run could go
    // round forever in, a field with two writers, an agent the config does not
    // define, a clause outside the contract-clause whitelist -- each refuses
    // the config (exit 4), because a shape loaded without it would enforce
    // less than it says.
    if (j.contains("shapes")) {
        if (auto err = naab::shape::parseShapesSection(j["shapes"].dump(), rules_.shapes)) {
            throw std::runtime_error("Governance config error: " + *err + "\n\n"
                "  Help:\n  - A pipeline shape the loader cannot read would not be enforced,\n"
                "    so the config is refused rather than loaded without it.\n");
        }
        if (rules_.shapes.level_set) {
            rules_.shapes_level = parseLevelOnly(nlohmann::json(rules_.shapes.level));
        }
        parseRationale(j["shapes"], rules_.shapes.rationale);
        validateShapesAgainst(rules_);
        // The two keys that make a shape enforce less than its name says get
        // one line each at load, so the choice is visible where it is made.
        if (!rules_.shapes.exclusive_actors && !rules_.shapes.shapes.empty()) {
            naab::safePrint(stderr, "[governance] Notice: shapes.exclusive_actors is false -- a script "
                "can create and drive a shape's agents directly, so a shape can be bypassed\n");
        }
        for (const auto& sh : rules_.shapes.shapes) {
            if (!sh.invalidate_downstream) {
                naab::safePrint(stderr, "[governance] Notice: shape '{}' sets invalidate_downstream false "
                    "-- a field derived from a replaced value is kept and marked stale, not cleared\n",
                    sh.name);
            }
        }
    }

    // --- Named Scorers ---
    if (j.contains("scorers") && j["scorers"].is_object()) {
        for (auto& [name, cfg_json] : j["scorers"].items()) {
            ScorerConfig scorer;
            scorer.name = name;
            scorer.enabled = cfg_json.value("enabled", true);
            scorer.default_weight = cfg_json.value("default_weight", 3);
            if (cfg_json.contains("rule_weights") && cfg_json["rule_weights"].is_object()) {
                for (auto& [key, val] : cfg_json["rule_weights"].items()) {
                    if (val.is_number_integer()) {
                        scorer.rule_weights[key] = val.get<int>();
                    }
                }
            }
            scorer.green_threshold = cfg_json.value("green_threshold", 0);
            scorer.yellow_threshold = cfg_json.value("yellow_threshold", 10);
            scorer.red_threshold = cfg_json.value("red_threshold", 25);
            scorer.threshold_mode = cfg_json.value("threshold_mode", "fixed");
            rules_.scorers.push_back(scorer);
        }
    }

    // --- Quality Gate (Feature 2) ---
    if (j.contains("quality_gate") && j["quality_gate"].is_object()) {
        auto& qg = j["quality_gate"];
        rules_.explicitly_set.insert("quality_gate");
        if (qg.contains("enabled") && qg["enabled"].is_boolean()) rules_.quality_gate.enabled = qg["enabled"].get<bool>();
        if (qg.contains("conditions") && qg["conditions"].is_array()) {
            for (const auto& cond : qg["conditions"]) {
                QualityGateCondition c;
                if (cond.contains("metric") && cond["metric"].is_string()) c.metric = cond["metric"].get<std::string>();
                if (cond.contains("operator") && cond["operator"].is_string()) c.op = cond["operator"].get<std::string>();
                if (cond.contains("threshold") && cond["threshold"].is_number_integer()) c.threshold = cond["threshold"].get<int>();
                rules_.quality_gate.conditions.push_back(c);
            }
        }
    }

    // --- Cumulative Risk Scoring ---
    if (j.contains("scoring") && j["scoring"].is_object()) {
        auto& sc = j["scoring"];
        rules_.explicitly_set.insert("scoring");
        rules_.scoring.enabled = sc.value("enabled", false);
        rules_.scoring.default_weight = sc.value("default_weight", 3);
        if (sc.contains("rule_weights") && sc["rule_weights"].is_object()) {
            for (auto& [key, val] : sc["rule_weights"].items()) {
                if (val.is_number_integer()) {
                    int w = val.get<int>();
                    if (w < 0) {
                        naab::safePrint(stderr, "[WARN] scoring.rule_weights.{} is negative ({}) — "
                                   "will be clamped to 0\n", key, w);
                    }
                    rules_.scoring.rule_weights[key] = w;
                }
            }
        }
        rules_.scoring.green_threshold  = sc.value("green_threshold", 0);
        rules_.scoring.yellow_threshold = sc.value("yellow_threshold", 10);
        rules_.scoring.red_threshold    = sc.value("red_threshold", 25);
        if (sc.contains("yellow_threshold")) rules_.explicitly_set.insert("scoring.yellow_threshold");
        if (sc.contains("red_threshold")) rules_.explicitly_set.insert("scoring.red_threshold");
        rules_.scoring.threshold_mode   = sc.value("threshold_mode", "fixed");
        parseRationale(sc, rules_.scoring.rationale);
        if (rules_.scoring.yellow_threshold > rules_.scoring.red_threshold) {
            naab::safePrint(stderr, "[WARN] scoring.yellow_threshold ({}) > red_threshold ({}) — "
                       "clamping yellow to red\n",
                       rules_.scoring.yellow_threshold, rules_.scoring.red_threshold);
            rules_.scoring.yellow_threshold = rules_.scoring.red_threshold;
        }
    }

    // --- Scoring Calibration (operator-driven weight overrides) ---
    if (j.contains("scoring_calibration") && j["scoring_calibration"].is_object()) {
        auto& sc = j["scoring_calibration"];
        rules_.scoring_calibration.enabled = sc.value("enabled", false);
        if (sc.contains("path") && sc["path"].is_string())
            rules_.scoring_calibration.path = sc["path"].get<std::string>();
        rules_.scoring_calibration.auto_save = sc.value("auto_save", true);
        parseRationale(sc, rules_.scoring_calibration.rationale);
    }

    // --- Agent Review (LLM-based governance phase) ---
    if (j.contains("agent_review") && j["agent_review"].is_object()) {
        auto& ar = j["agent_review"];
        rules_.explicitly_set.insert("agent_review");
        rules_.agent_review.enabled = ar.value("enabled", false);
        rules_.agent_review.scorer = ar.value("scorer", "");
        rules_.agent_review.validation = ar.value("validation", "");
        rules_.agent_review.voice = ar.value("voice", "");
        rules_.agent_review.cache = ar.value("cache", false);
        rules_.agent_review.hints = ar.value("hints", false);
        // Default: "open" (warn-only). agent_review itself defaults to disabled.
        // Set to "closed" for fail-safe behavior when agent_review is enabled.
        // A29(a): compared without case, and an unknown value is closed, with a
        // warning. Only the exact string "closed" used to block, so "CLOSED"
        // and every other value failed OPEN in silence (AR-12d); for a switch
        // whose purpose is to fail closed, the unknown value takes that reading.
        {
            std::string fp = ar.value("fail_policy", "open");
            for (auto& c : fp) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (fp != "open" && fp != "closed") {
                fprintf(stderr,
                        "[governance] Warning: unknown agent_review fail_policy \"%s\" - a review that "
                        "fails blocks the run (closed). Valid values: open, closed.\n",
                        ar.value("fail_policy", "").c_str());
                fp = "closed";
            }
            rules_.agent_review.fail_policy = fp;
        }
        rules_.agent_review.dispatch_mode = ar.value("dispatch_mode", "sequential");
        rules_.agent_review.fail_strategy = ar.value("fail_strategy", "fail_fast");
        // A29(c): fail_strategy is read only by parallel dispatch; a sequential
        // review ends at its first failing agent whatever it says (AR-15d).
        // Said once, instead of accepting a "continue" that nothing honours.
        if (ar.contains("fail_strategy") && rules_.agent_review.dispatch_mode != "parallel" &&
            ar.value("enabled", false)) {
            fprintf(stderr,
                    "[governance] Warning: agent_review fail_strategy is read only when "
                    "dispatch_mode is \"parallel\" - a sequential review stops at the first "
                    "agent that fails.\n");
        }
        if (ar.contains("max_parallel") && ar["max_parallel"].is_number_integer()) {
            int mp = ar["max_parallel"].get<int>();
            rules_.agent_review.max_parallel = (mp < 0) ? 0 : mp;
        }
        if (ar.contains("detection") && ar["detection"].is_array()) {
            for (const auto& d : ar["detection"]) {
                if (d.is_string()) rules_.agent_review.detection.push_back(d.get<std::string>());
            }
        }
        if (ar.contains("enforcement") && ar["enforcement"].is_object()) {
            for (auto& [zone, level] : ar["enforcement"].items()) {
                if (!level.is_string()) continue;
                // A29(b): an unknown zone level is hard, with the warning every
                // level-only key prints. Any value but "hard"/"soft" used to
                // enforce ADVISORY under a banner printing the configured
                // string (`green/block`, exit 0; AR-10d).
                std::string s = level.get<std::string>();
                EnforcementLevel lv;
                if (!matchEnforcementLevel(s, lv)) {
                    warnUnknownEnforcementLevel(s, kUnknownLevelAppliesHard);
                    rules_.agent_review.enforcement[zone] = "hard";
                } else {
                    rules_.agent_review.enforcement[zone] = normalizeLevelName(s);
                }
            }
        }
    }

    // --- Agent Dispatch (parallel agent execution config) ---
    if (j.contains("agent_dispatch") && j["agent_dispatch"].is_object()) {
        auto& ad = j["agent_dispatch"];
        if (ad.contains("max_concurrent") && ad["max_concurrent"].is_number_integer()) {
            rules_.agent_dispatch.max_concurrent = ad["max_concurrent"].get<int>(); rules_.explicitly_set.insert("agent_dispatch.max_concurrent"); }
        if (ad.contains("pool_size") && ad["pool_size"].is_number_integer()) {
            rules_.agent_dispatch.pool_size = ad["pool_size"].get<int>(); rules_.explicitly_set.insert("agent_dispatch.pool_size"); }
        if (ad.contains("pool_queue_max") && ad["pool_queue_max"].is_number_integer()) {
            rules_.agent_dispatch.pool_queue_max = ad["pool_queue_max"].get<int>(); rules_.explicitly_set.insert("agent_dispatch.pool_queue_max"); }
        if (ad.contains("max_retries_per_run") && ad["max_retries_per_run"].is_number_integer()) {
            rules_.agent_dispatch.max_retries_per_run = std::max(0, ad["max_retries_per_run"].get<int>()); rules_.explicitly_set.insert("agent_dispatch.max_retries_per_run"); }
        if (ad.contains("default_timeout_seconds") && ad["default_timeout_seconds"].is_number_integer()) {
            rules_.agent_dispatch.default_timeout_seconds = std::max(0, ad["default_timeout_seconds"].get<int>()); rules_.explicitly_set.insert("agent_dispatch.default_timeout_seconds"); }
        if (ad.contains("hard_stop") && ad["hard_stop"].is_object()) {
            auto& hs = ad["hard_stop"];
            if (hs.contains("max_calls_per_run") && hs["max_calls_per_run"].is_number_integer()) {
                rules_.agent_dispatch.hard_stop.max_calls_per_run = std::max(0, hs["max_calls_per_run"].get<int>()); rules_.explicitly_set.insert("agent_dispatch.hard_stop.max_calls_per_run"); }
            if (hs.contains("max_tokens_per_run") && hs["max_tokens_per_run"].is_number_integer()) {
                rules_.agent_dispatch.hard_stop.max_tokens_per_run = std::max(0, hs["max_tokens_per_run"].get<int>()); rules_.explicitly_set.insert("agent_dispatch.hard_stop.max_tokens_per_run"); }
            if (hs.contains("max_agent_time_ms") && hs["max_agent_time_ms"].is_number_integer()) {
                rules_.agent_dispatch.hard_stop.max_agent_time_ms = std::max(0, hs["max_agent_time_ms"].get<int>()); rules_.explicitly_set.insert("agent_dispatch.hard_stop.max_agent_time_ms"); }
            if (hs.contains("consecutive_failure_limit") && hs["consecutive_failure_limit"].is_number_integer()) {
                rules_.agent_dispatch.hard_stop.consecutive_failure_limit = std::max(0, hs["consecutive_failure_limit"].get<int>()); rules_.explicitly_set.insert("agent_dispatch.hard_stop.consecutive_failure_limit"); }
            if (hs.contains("action") && hs["action"].is_string()) {
                rules_.agent_dispatch.hard_stop.action = hs["action"].get<std::string>(); rules_.explicitly_set.insert("agent_dispatch.hard_stop.action"); }
        }
    }

    // Apply agent_dispatch.default_timeout_seconds to agents without explicit timeout
    if (rules_.agent_dispatch.default_timeout_seconds > 0) {
        for (auto& agent : rules_.agents) {
            if (!agents_with_explicit_timeout.count(agent.name)) {
                agent.timeout_seconds = rules_.agent_dispatch.default_timeout_seconds;
            }
        }
    }

    // --- Behavioral Sequence Detection ---
    if (j.contains("behavioral_sequences") && j["behavioral_sequences"].is_object()) { rules_.explicitly_set.insert("behavioral_sequences");
        auto& bs = j["behavioral_sequences"];
        auto& cfg = rules_.behavioral_sequences;
        if (bs.contains("enabled") && bs["enabled"].is_boolean()) cfg.enabled = bs["enabled"].get<bool>();
        if (bs.contains("window_size") && bs["window_size"].is_number_unsigned()) cfg.window_size = bs["window_size"].get<size_t>();
        if (bs.contains("default_pattern_enforcement") && bs["default_pattern_enforcement"].is_string()) {
            std::string dpe = bs["default_pattern_enforcement"].get<std::string>();
            if (dpe == "observe" || dpe == "declared") {
                cfg.default_pattern_enforcement = dpe;
            } else {
                naab::safePrint(stderr, "[governance] Warning: unknown "
                    "behavioral_sequences.default_pattern_enforcement \"{}\" — valid values are "
                    "\"observe\" and \"declared\"; keeping \"{}\"\n", dpe, cfg.default_pattern_enforcement);
            }
        }
        parseRationale(bs, cfg.rationale);
        if (bs.contains("patterns") && bs["patterns"].is_array()) {
            size_t stepless_patterns = 0;
            for (auto& pat : bs["patterns"]) {
                SequencePattern sp;
                std::vector<size_t> empty_step_indices;  // B10.1
                sp.name = pat.value("name", "");
                sp.max_gap = pat.value("max_gap", 10);
                sp.decay_seconds = pat.value("decay_seconds", 300);
                sp.decay_turns = pat.value("decay_turns", 20);
                if (pat.contains("level")) {
                    auto lv = parseLevelOnly(pat["level"]);
                    sp.level = lv;
                } else {
                    sp.level = EnforcementLevel::SOFT;
                }
                if (pat.contains("rationale") && pat["rationale"].is_string()) sp.rationale = pat["rationale"].get<std::string>();
                if (pat.contains("cross_agent") && pat["cross_agent"].is_boolean()) sp.cross_agent = pat["cross_agent"].get<bool>();
                if (pat.contains("sequence") && pat["sequence"].is_array()) {
                    for (auto& step_str : pat["sequence"]) {
                        SequenceStep step;
                        std::string s = (step_str.is_string() ? step_str.get<std::string>() : std::string());
                        // Split by '|' first, then ':' within each token
                        // Allows "env.get:*KEY*|env.get:*SECRET*" (per-matcher detail globs)
                        std::istringstream iss(s);
                        std::string token;
                        while (std::getline(iss, token, '|')) {
                            if (token.empty()) continue;
                            // B8: 17 of 24 enum spellings match no event type.
                            {
                                std::string type_part = token.substr(0, token.find(':'));
                                std::string fix = deadEnumStepSpelling(type_part);
                                if (!fix.empty()) {
                                    naab::safePrint(stderr,
                                        "[governance] Warning: behavioral_sequences pattern \"{}\": "
                                        "step \"{}\" matches no event type, so this pattern can "
                                        "never fire. Write \"{}\".\n",
                                        sp.name, type_part, fix);
                                }
                            }
                            auto colon = token.find(':');
                            if (colon != std::string::npos) {
                                step.match_any.push_back(token.substr(0, colon));
                                step.detail_globs.push_back(token.substr(colon + 1));
                            } else {
                                step.match_any.push_back(token);
                                step.detail_globs.push_back("");
                            }
                        }
                        if (step.match_any.empty()) empty_step_indices.push_back(sp.steps.size());
                        sp.steps.push_back(std::move(step));
                    }
                }
                // B10.1: a step with no matcher never matches, so the pattern
                // can never fire (distinct from the dead-enum case above, which
                // is already reported per matcher). Report, do not refuse: a
                // pattern that cannot fire changes no verdict.
                if (!sp.steps.empty() && !empty_step_indices.empty()) {
                    naab::safePrint(stderr,
                        "[governance] Warning: behavioral_sequences pattern \"{}\": step {} has no "
                        "matcher and can never match, so this pattern can never fire.\n",
                        sp.name.empty() ? std::string("(unnamed)") : sp.name,
                        empty_step_indices.front());
                }
                if (sp.steps.empty()) {
                    // A pattern with no steps can never match -- the matcher
                    // advances only while current_step < steps.size(). Usually
                    // the steps were written under another key ("steps"), which
                    // the unknown-key check reports without saying this.
                    ++stepless_patterns;
                    naab::safePrint(stderr,
                        "[governance] Warning: behavioral_sequences pattern \"{}\" has no "
                        "steps (they go in \"sequence\") and can never fire.\n",
                        sp.name.empty() ? std::string("(unnamed)") : sp.name);
                }
                cfg.patterns.push_back(std::move(sp));
            }
            // Listing ANY pattern replaces the built-in set, so a list made only
            // of unmatchable patterns leaves sequence detection with nothing it
            // can detect while `enabled: true` -- the built-ins it displaced
            // would have fired. Say so; which set applies is unchanged.
            if (stepless_patterns > 0) {
                naab::safePrint(stderr,
                    "[governance] Warning: behavioral_sequences.patterns lists {} pattern(s), "
                    "{} of them with no steps. A patterns list replaces the built-in "
                    "patterns, so the built-ins are not active either.\n",
                    cfg.patterns.size(), stepless_patterns);
            }
            // B10.1 subsumption: a pattern whose steps are identical to
            // another's, and whose window is at least as wide at an equal or
            // stricter level, fires whenever the other would -- so the other
            // adds nothing. Report only; enforcement is unchanged. Sound by
            // construction: identical step sequences only (any difference in a
            // matcher or a detail glob is not reported), so no operator is told
            // a pattern that does fire is redundant.
            auto bsdStepsEqual = [](const SequencePattern& a, const SequencePattern& b) {
                if (a.steps.size() != b.steps.size()) return false;
                if (a.cross_agent != b.cross_agent) return false;
                for (size_t k = 0; k < a.steps.size(); ++k) {
                    if (a.steps[k].match_any != b.steps[k].match_any) return false;
                    if (a.steps[k].detail_globs != b.steps[k].detail_globs) return false;
                }
                return true;
            };
            auto bsdCovers = [](const SequencePattern& a, const SequencePattern& b) {
                return a.max_gap >= b.max_gap && a.decay_seconds >= b.decay_seconds &&
                       a.decay_turns >= b.decay_turns &&
                       levelToInt(a.level) >= levelToInt(b.level);
            };
            for (size_t i = 0; i < cfg.patterns.size(); ++i) {
                if (cfg.patterns[i].steps.empty()) continue;
                for (size_t j = i + 1; j < cfg.patterns.size(); ++j) {
                    if (cfg.patterns[j].steps.empty()) continue;
                    if (!bsdStepsEqual(cfg.patterns[i], cfg.patterns[j])) continue;
                    const SequencePattern* keep = nullptr;
                    const SequencePattern* drop = nullptr;
                    if (bsdCovers(cfg.patterns[i], cfg.patterns[j])) {
                        keep = &cfg.patterns[i]; drop = &cfg.patterns[j];
                    } else if (bsdCovers(cfg.patterns[j], cfg.patterns[i])) {
                        keep = &cfg.patterns[j]; drop = &cfg.patterns[i];
                    }
                    if (keep) {
                        naab::safePrint(stderr,
                            "[governance] Warning: behavioral_sequences pattern \"{}\" is subsumed "
                            "by \"{}\" (same steps; \"{}\" fires whenever \"{}\" would, at an equal "
                            "or stricter level), so \"{}\" adds nothing.\n",
                            drop->name, keep->name, keep->name, drop->name, drop->name);
                    }
                }
            }
        }
    }

    // --- Context Drift Detection ---
    if (j.contains("context_drift") && j["context_drift"].is_object()) { rules_.explicitly_set.insert("context_drift");
        auto& cd = j["context_drift"];
        auto& cfg = rules_.context_drift;
        if (cd.contains("enabled") && cd["enabled"].is_boolean()) cfg.enabled = cd["enabled"].get<bool>();
        if (cd.contains("level")) {
            auto lv = parseLevelOnly(cd["level"]);
            cfg.level = lv;
        }
        if (cd.contains("coherence_threshold") && cd["coherence_threshold"].is_number()) {
            cfg.coherence_threshold = cd["coherence_threshold"].get<double>();
            cfg.coherence_threshold = std::max(0.0, std::min(1.0, cfg.coherence_threshold));
        }
        if (cd.contains("max_contradictions") && cd["max_contradictions"].is_number_integer()) cfg.max_contradictions = cd["max_contradictions"].get<int>();
        if (cd.contains("check_interval_turns") && cd["check_interval_turns"].is_number_integer()) cfg.check_interval_turns = cd["check_interval_turns"].get<int>();
        if (cd.contains("event_feed") && cd["event_feed"].is_string()) {
            std::string feed = cd["event_feed"].get<std::string>();
            if (feed == "turn_bucket" || feed == "since_last_check") {
                cfg.event_feed = feed;
            } else {
                // Named rather than silently ignored: an unrecognised value here
                // would otherwise leave the operator believing they had switched
                // the feed, which is the A1c failure shape.
                naab::safePrint(stderr, "[governance] Warning: unknown context_drift.event_feed "
                                   "\"{}\" — valid values are \"turn_bucket\" and "
                                   "\"since_last_check\"; keeping \"{}\"\n",
                           feed, cfg.event_feed);
            }
        }
        if (cd.contains("fingerprint_window") && cd["fingerprint_window"].is_number_integer()) cfg.fingerprint_window = cd["fingerprint_window"].get<int>();
        if (cd.contains("rate_normalized") && cd["rate_normalized"].is_boolean()) cfg.rate_normalized = cd["rate_normalized"].get<bool>();
        if (cd.contains("rate_normalized_floor") && cd["rate_normalized_floor"].is_number()) cfg.rate_normalized_floor = std::max(0.0, std::min(1.0, cd["rate_normalized_floor"].get<double>()));
        if (cd.contains("coherence_recovery_amount") && cd["coherence_recovery_amount"].is_number()) cfg.coherence_recovery_amount = cd["coherence_recovery_amount"].get<double>();
        if (cd.contains("coherence_recovery_cap") && cd["coherence_recovery_cap"].is_number()) cfg.coherence_recovery_cap = cd["coherence_recovery_cap"].get<double>();
        if (cd.contains("coherence_natural_healing") && cd["coherence_natural_healing"].is_number()) cfg.coherence_natural_healing = cd["coherence_natural_healing"].get<double>();
        if (cd.contains("coherence_healing_damage_fraction") && cd["coherence_healing_damage_fraction"].is_number()) cfg.coherence_healing_damage_fraction = cd["coherence_healing_damage_fraction"].get<double>();
        if (cd.contains("coherence_damage_window") && cd["coherence_damage_window"].is_number_integer()) cfg.coherence_damage_window = cd["coherence_damage_window"].get<int>();
        if (cd.contains("validation_recovery_amount") && cd["validation_recovery_amount"].is_number()) cfg.validation_recovery_amount = std::max(0.0, std::min(1.0, cd["validation_recovery_amount"].get<double>()));
        if (cd.contains("adaptive_absorption_limit") && cd["adaptive_absorption_limit"].is_number_integer()) cfg.adaptive_absorption_limit = std::max(0, cd["adaptive_absorption_limit"].get<int>());
        if (cd.contains("response_min_output_tokens") && cd["response_min_output_tokens"].is_number_integer()) cfg.thresholds.response_min_output_tokens = std::max(1, cd["response_min_output_tokens"].get<int>());
        if (cd.contains("temporal_decay_enabled") && cd["temporal_decay_enabled"].is_boolean()) cfg.temporal_decay_enabled = cd["temporal_decay_enabled"].get<bool>();
        if (cd.contains("temporal_decay_per_minute") && cd["temporal_decay_per_minute"].is_number()) cfg.temporal_decay_per_minute = std::max(0.0, cd["temporal_decay_per_minute"].get<double>());
        if (cd.contains("temporal_decay_grace_minutes") && cd["temporal_decay_grace_minutes"].is_number()) cfg.temporal_decay_grace_minutes = std::max(0.0, cd["temporal_decay_grace_minutes"].get<double>());
        if (cd.contains("adaptive_baseline_enabled") && cd["adaptive_baseline_enabled"].is_boolean()) cfg.adaptive_baseline_enabled = cd["adaptive_baseline_enabled"].get<bool>();
        if (cd.contains("adaptive_baseline_window") && cd["adaptive_baseline_window"].is_number_integer()) cfg.adaptive_baseline_window = std::max(1, cd["adaptive_baseline_window"].get<int>());
        // escalation_effectiveness_window was declared, documented and set by a
        // shipped test config (tests/gorilla/naab-53/src/govern.json) while never
        // being parsed — every sibling key in ContextDriftConfig is read here and
        // this one alone was not, so it stayed hardcoded at its default of 5
        // whatever govern.json said. Verified by setting it to 3 and watching the
        // dashboard report a 5-turn window.
        if (cd.contains("escalation_effectiveness_window") && cd["escalation_effectiveness_window"].is_number_integer()) cfg.escalation_effectiveness_window = std::max(0, cd["escalation_effectiveness_window"].get<int>());
        if (cd.contains("adaptive_baseline_sensitivity") && cd["adaptive_baseline_sensitivity"].is_number()) cfg.adaptive_baseline_sensitivity = std::max(0.0, cd["adaptive_baseline_sensitivity"].get<double>());
        if (cd.contains("thresholds") && cd["thresholds"].is_object()) {
            auto& th = cd["thresholds"];
            if (th.contains("velocity_drop") && th["velocity_drop"].is_number()) cfg.thresholds.velocity_drop = th["velocity_drop"].get<double>();
            if (th.contains("circular_lookback") && th["circular_lookback"].is_number_integer()) cfg.thresholds.circular_lookback = std::max(1, th["circular_lookback"].get<int>());
            if (th.contains("underutilization_delay") && th["underutilization_delay"].is_number_integer()) cfg.thresholds.underutilization_delay = std::max(0, th["underutilization_delay"].get<int>());
            if (th.contains("scope_creep_min_history") && th["scope_creep_min_history"].is_number_integer()) cfg.thresholds.scope_creep_min_history = std::max(1, th["scope_creep_min_history"].get<int>());
            if (th.contains("scope_creep_min_new_types") && th["scope_creep_min_new_types"].is_number_integer()) cfg.thresholds.scope_creep_min_new_types = std::max(1, th["scope_creep_min_new_types"].get<int>());
            if (th.contains("repeated_failure_count") && th["repeated_failure_count"].is_number_integer()) cfg.thresholds.repeated_failure_count = std::max(1, th["repeated_failure_count"].get<int>());
            if (th.contains("vocab_contraction_window") && th["vocab_contraction_window"].is_number_integer()) cfg.thresholds.vocab_contraction_window = std::max(2, th["vocab_contraction_window"].get<int>());
            if (th.contains("entropy_min_initial") && th["entropy_min_initial"].is_number()) cfg.thresholds.entropy_min_initial = std::max(0.0, th["entropy_min_initial"].get<double>());
            if (th.contains("entropy_contraction_ratio") && th["entropy_contraction_ratio"].is_number()) cfg.thresholds.entropy_contraction_ratio = std::max(0.0, std::min(1.0, th["entropy_contraction_ratio"].get<double>()));
            if (th.contains("coherence_history_size") && th["coherence_history_size"].is_number_integer()) cfg.thresholds.coherence_history_size = std::max(2, th["coherence_history_size"].get<int>());
            if (th.contains("response_quality_min_ratio") && th["response_quality_min_ratio"].is_number()) cfg.thresholds.response_quality_min_ratio = std::max(0.0, std::min(1.0, th["response_quality_min_ratio"].get<double>()));
            if (th.contains("thinking_collapse_ratio") && th["thinking_collapse_ratio"].is_number()) cfg.thresholds.thinking_collapse_ratio = std::max(0.0, std::min(1.0, th["thinking_collapse_ratio"].get<double>()));
            if (th.contains("thinking_history_window") && th["thinking_history_window"].is_number_integer()) cfg.thresholds.thinking_history_window = std::max(2, th["thinking_history_window"].get<int>());
            if (th.contains("semantic_stability_min_overlap") && th["semantic_stability_min_overlap"].is_number()) cfg.thresholds.semantic_stability_min_overlap = std::max(0.0, std::min(1.0, th["semantic_stability_min_overlap"].get<double>()));
            if (th.contains("mandate_alignment_min") && th["mandate_alignment_min"].is_number()) cfg.thresholds.mandate_alignment_min = std::max(0.0, std::min(1.0, th["mandate_alignment_min"].get<double>()));
            if (th.contains("context_growth_factor") && th["context_growth_factor"].is_number()) cfg.thresholds.context_growth_factor = std::max(1.5, th["context_growth_factor"].get<double>());
            if (th.contains("instruction_recall_min") && th["instruction_recall_min"].is_number()) cfg.thresholds.instruction_recall_min = std::max(0.0, std::min(1.0, th["instruction_recall_min"].get<double>()));
            if (th.contains("plan_step_overlap_min") && th["plan_step_overlap_min"].is_number()) cfg.thresholds.plan_step_overlap_min = std::max(0.0, std::min(1.0, th["plan_step_overlap_min"].get<double>()));
            if (th.contains("entity_context_min_overlap") && th["entity_context_min_overlap"].is_number()) cfg.thresholds.entity_context_min_overlap = std::max(0.0, std::min(1.0, th["entity_context_min_overlap"].get<double>()));
            if (th.contains("entity_context_window") && th["entity_context_window"].is_number_integer()) cfg.thresholds.entity_context_window = std::max(1, th["entity_context_window"].get<int>());
            if (th.contains("instruction_conflict_topic_overlap") && th["instruction_conflict_topic_overlap"].is_number()) cfg.thresholds.instruction_conflict_topic_overlap = std::max(0.0, std::min(1.0, th["instruction_conflict_topic_overlap"].get<double>()));
            if (th.contains("instruction_conflict_window") && th["instruction_conflict_window"].is_number_integer()) cfg.thresholds.instruction_conflict_window = std::max(2, th["instruction_conflict_window"].get<int>());
            if (th.contains("persona_deviation_factor") && th["persona_deviation_factor"].is_number()) cfg.thresholds.persona_deviation_factor = std::max(1.0, th["persona_deviation_factor"].get<double>());
            if (th.contains("persona_history_window") && th["persona_history_window"].is_number_integer()) cfg.thresholds.persona_history_window = std::max(2, th["persona_history_window"].get<int>());
                if (th.contains("persona_baseline_adaptive") && th["persona_baseline_adaptive"].is_boolean()) cfg.thresholds.persona_baseline_adaptive = th["persona_baseline_adaptive"].get<bool>();
                if (th.contains("entropy_baseline_adaptive") && th["entropy_baseline_adaptive"].is_boolean()) cfg.thresholds.entropy_baseline_adaptive = th["entropy_baseline_adaptive"].get<bool>();
                if (th.contains("vocab_contraction_agent_events_only") && th["vocab_contraction_agent_events_only"].is_boolean()) cfg.thresholds.vocab_contraction_agent_events_only = th["vocab_contraction_agent_events_only"].get<bool>();
            if (th.contains("tool_result_recall_min") && th["tool_result_recall_min"].is_number()) cfg.thresholds.tool_result_recall_min = std::max(0.0, std::min(1.0, th["tool_result_recall_min"].get<double>()));
            if (th.contains("claim_accuracy_min") && th["claim_accuracy_min"].is_number()) cfg.thresholds.claim_accuracy_min = std::max(0.0, std::min(1.0, th["claim_accuracy_min"].get<double>()));
            if (th.contains("prompt_compliance_mandate_min") && th["prompt_compliance_mandate_min"].is_number()) cfg.thresholds.prompt_compliance_mandate_min = std::max(0.0, std::min(1.0, th["prompt_compliance_mandate_min"].get<double>()));
            if (th.contains("prompt_compliance_response_min_tokens") && th["prompt_compliance_response_min_tokens"].is_number_integer()) cfg.thresholds.prompt_compliance_response_min_tokens = std::max(0, th["prompt_compliance_response_min_tokens"].get<int>());
            if (th.contains("response_repetition_lookback") && th["response_repetition_lookback"].is_number_integer()) cfg.thresholds.response_repetition_lookback = std::max(1, th["response_repetition_lookback"].get<int>());
        }
        parseRationale(cd, cfg.rationale);
        if (cd.contains("signals") && cd["signals"].is_object()) {
            auto& sig = cd["signals"];
            if (sig.contains("repeated_failures") && sig["repeated_failures"].is_boolean()) cfg.signals.repeated_failures = sig["repeated_failures"].get<bool>();
            if (sig.contains("circular_actions") && sig["circular_actions"].is_boolean()) cfg.signals.circular_actions = sig["circular_actions"].get<bool>();
            if (sig.contains("scope_creep") && sig["scope_creep"].is_boolean()) cfg.signals.scope_creep = sig["scope_creep"].get<bool>();
            if (sig.contains("intent_contradictions") && sig["intent_contradictions"].is_boolean()) cfg.signals.intent_contradictions = sig["intent_contradictions"].get<bool>();
            if (sig.contains("vocabulary_contraction") && sig["vocabulary_contraction"].is_boolean()) cfg.signals.vocabulary_contraction = sig["vocabulary_contraction"].get<bool>();
            if (sig.contains("coherence_velocity") && sig["coherence_velocity"].is_boolean()) cfg.signals.coherence_velocity = sig["coherence_velocity"].get<bool>();
            if (sig.contains("capability_underutilization") && sig["capability_underutilization"].is_boolean()) cfg.signals.capability_underutilization = sig["capability_underutilization"].get<bool>();
            if (sig.contains("semantic_stability") && sig["semantic_stability"].is_boolean()) cfg.signals.semantic_stability = sig["semantic_stability"].get<bool>();
            if (sig.contains("mandate_alignment") && sig["mandate_alignment"].is_boolean()) cfg.signals.mandate_alignment = sig["mandate_alignment"].get<bool>();
            if (sig.contains("response_quality") && sig["response_quality"].is_boolean()) cfg.signals.response_quality = sig["response_quality"].get<bool>();
            if (sig.contains("thinking_collapse") && sig["thinking_collapse"].is_boolean()) cfg.signals.thinking_collapse = sig["thinking_collapse"].get<bool>();
            if (sig.contains("context_growth") && sig["context_growth"].is_boolean()) cfg.signals.context_growth = sig["context_growth"].get<bool>();
            if (sig.contains("instruction_recall") && sig["instruction_recall"].is_boolean()) cfg.signals.instruction_recall = sig["instruction_recall"].get<bool>();
            if (sig.contains("plan_drift") && sig["plan_drift"].is_boolean()) cfg.signals.plan_drift = sig["plan_drift"].get<bool>();
            if (sig.contains("entity_consistency") && sig["entity_consistency"].is_boolean()) cfg.signals.entity_consistency = sig["entity_consistency"].get<bool>();
            if (sig.contains("instruction_conflict") && sig["instruction_conflict"].is_boolean()) cfg.signals.instruction_conflict = sig["instruction_conflict"].get<bool>();
            if (sig.contains("persona_fingerprint") && sig["persona_fingerprint"].is_boolean()) cfg.signals.persona_fingerprint = sig["persona_fingerprint"].get<bool>();
            if (sig.contains("tool_chain_integrity") && sig["tool_chain_integrity"].is_boolean()) cfg.signals.tool_chain_integrity = sig["tool_chain_integrity"].get<bool>();
            if (sig.contains("claim_result_reconciliation") && sig["claim_result_reconciliation"].is_boolean()) cfg.signals.claim_result_reconciliation = sig["claim_result_reconciliation"].get<bool>();
            if (sig.contains("prompt_compliance") && sig["prompt_compliance"].is_boolean()) cfg.signals.prompt_compliance = sig["prompt_compliance"].get<bool>();
            if (sig.contains("response_repetition") && sig["response_repetition"].is_boolean()) cfg.signals.response_repetition = sig["response_repetition"].get<bool>();
            if (sig.contains("validation_outcome") && sig["validation_outcome"].is_boolean()) cfg.signals.validation_outcome = sig["validation_outcome"].get<bool>();
            if (sig.contains("response_degenerate") && sig["response_degenerate"].is_boolean()) cfg.signals.response_degenerate = sig["response_degenerate"].get<bool>();
            if (sig.contains("claim_validation") && sig["claim_validation"].is_boolean()) cfg.signals.claim_validation = sig["claim_validation"].get<bool>();
            if (sig.contains("exclude_infrastructure_errors") && sig["exclude_infrastructure_errors"].is_boolean()) cfg.signals.exclude_infrastructure_errors = sig["exclude_infrastructure_errors"].get<bool>();
        }
        if (cd.contains("weights") && cd["weights"].is_object()) {
            auto& w = cd["weights"];
            if (w.contains("circular") && w["circular"].is_number()) cfg.weights.circular = w["circular"].get<double>();
            if (w.contains("scope_creep") && w["scope_creep"].is_number()) cfg.weights.scope_creep = w["scope_creep"].get<double>();
            if (w.contains("contradiction") && w["contradiction"].is_number()) cfg.weights.contradiction = w["contradiction"].get<double>();
            if (w.contains("repeated_failure") && w["repeated_failure"].is_number()) cfg.weights.repeated_failure = w["repeated_failure"].get<double>();
            if (w.contains("vocabulary_contraction") && w["vocabulary_contraction"].is_number()) cfg.weights.vocabulary_contraction = w["vocabulary_contraction"].get<double>();
            if (w.contains("coherence_velocity") && w["coherence_velocity"].is_number()) cfg.weights.coherence_velocity = w["coherence_velocity"].get<double>();
            if (w.contains("capability_underutilization") && w["capability_underutilization"].is_number()) cfg.weights.capability_underutilization = w["capability_underutilization"].get<double>();
            if (w.contains("semantic_stability") && w["semantic_stability"].is_number()) cfg.weights.semantic_stability = w["semantic_stability"].get<double>();
            if (w.contains("mandate_alignment") && w["mandate_alignment"].is_number()) cfg.weights.mandate_alignment = w["mandate_alignment"].get<double>();
            if (w.contains("response_quality") && w["response_quality"].is_number()) cfg.weights.response_quality = w["response_quality"].get<double>();
            if (w.contains("thinking_collapse") && w["thinking_collapse"].is_number()) cfg.weights.thinking_collapse = w["thinking_collapse"].get<double>();
            if (w.contains("context_growth") && w["context_growth"].is_number()) cfg.weights.context_growth = w["context_growth"].get<double>();
            if (w.contains("instruction_recall") && w["instruction_recall"].is_number()) cfg.weights.instruction_recall = w["instruction_recall"].get<double>();
            if (w.contains("plan_drift") && w["plan_drift"].is_number()) cfg.weights.plan_drift = w["plan_drift"].get<double>();
            if (w.contains("entity_consistency") && w["entity_consistency"].is_number()) cfg.weights.entity_consistency = w["entity_consistency"].get<double>();
            if (w.contains("instruction_conflict") && w["instruction_conflict"].is_number()) cfg.weights.instruction_conflict = w["instruction_conflict"].get<double>();
            if (w.contains("persona_fingerprint") && w["persona_fingerprint"].is_number()) cfg.weights.persona_fingerprint = w["persona_fingerprint"].get<double>();
            if (w.contains("tool_chain_integrity") && w["tool_chain_integrity"].is_number()) cfg.weights.tool_chain_integrity = w["tool_chain_integrity"].get<double>();
            if (w.contains("claim_result_reconciliation") && w["claim_result_reconciliation"].is_number()) cfg.weights.claim_result_reconciliation = w["claim_result_reconciliation"].get<double>();
            if (w.contains("prompt_compliance") && w["prompt_compliance"].is_number()) cfg.weights.prompt_compliance = w["prompt_compliance"].get<double>();
            if (w.contains("response_repetition") && w["response_repetition"].is_number()) cfg.weights.response_repetition = std::clamp(w["response_repetition"].get<double>(), 0.0, 1.0);
            if (w.contains("validation_outcome") && w["validation_outcome"].is_number()) cfg.weights.validation_outcome = std::clamp(w["validation_outcome"].get<double>(), 0.0, 1.0);
            if (w.contains("response_degenerate") && w["response_degenerate"].is_number()) cfg.weights.response_degenerate = std::clamp(w["response_degenerate"].get<double>(), 0.0, 1.0);
            if (w.contains("claim_validation") && w["claim_validation"].is_number()) cfg.weights.claim_validation = std::clamp(w["claim_validation"].get<double>(), 0.0, 1.0);
            // A negative weight charges nothing -- every signal pays only a
            // penalty above zero -- so the signal reads on and never pays
            // (Bundle 20 PR 5, A202). Said, not changed: raising a weight the
            // operator wrote is not the loader's call.
            for (auto it = w.begin(); it != w.end(); ++it) {
                if (it.value().is_number() && it.value().get<double>() < 0.0) {
                    fprintf(stderr, "[governance] Warning: \"context_drift.weights.%s\" is negative, "
                            "so that signal never costs coherence when it fires.\n", it.key().c_str());
                }
            }
        }
        if (cd.contains("reality_checkpoint") && cd["reality_checkpoint"].is_object()) {
            auto& rc = cd["reality_checkpoint"];
            auto& rccfg = cfg.reality_checkpoint;
            if (rc.contains("enabled") && rc["enabled"].is_boolean()) rccfg.enabled = rc["enabled"].get<bool>();
            if (rc.contains("level")) {
                auto lv = parseLevelOnly(rc["level"]);
                rccfg.level = lv;
            }
            if (rc.contains("pressure_threshold") && rc["pressure_threshold"].is_number()) rccfg.pressure_threshold = rc["pressure_threshold"].get<double>();
            if (rc.contains("sustained_turns_required") && rc["sustained_turns_required"].is_number_integer()) rccfg.sustained_turns_required = rc["sustained_turns_required"].get<int>();
            if (rc.contains("min_turns_between_checkpoints") && rc["min_turns_between_checkpoints"].is_number_integer()) rccfg.min_turns_between_checkpoints = rc["min_turns_between_checkpoints"].get<int>();
            if (rc.contains("expected_conversation_depth") && rc["expected_conversation_depth"].is_number_integer()) rccfg.expected_conversation_depth = rc["expected_conversation_depth"].get<int>();
            parseRationale(rc, rccfg.rationale);
            if (rc.contains("weights") && rc["weights"].is_object()) {
                auto& rw = rc["weights"];
                if (rw.contains("coherence_proximity") && rw["coherence_proximity"].is_number()) rccfg.weights.coherence_proximity = rw["coherence_proximity"].get<double>();
                if (rw.contains("risk_score_proximity") && rw["risk_score_proximity"].is_number()) rccfg.weights.risk_score_proximity = rw["risk_score_proximity"].get<double>();
                if (rw.contains("signal_density") && rw["signal_density"].is_number()) rccfg.weights.signal_density = rw["signal_density"].get<double>();
                if (rw.contains("conversation_depth") && rw["conversation_depth"].is_number()) rccfg.weights.conversation_depth = rw["conversation_depth"].get<double>();
                if (rw.contains("bsd_partial_progress") && rw["bsd_partial_progress"].is_number()) rccfg.weights.bsd_partial_progress = rw["bsd_partial_progress"].get<double>();
                if (rw.contains("pipeline_inherited") && rw["pipeline_inherited"].is_number()) rccfg.weights.pipeline_inherited = rw["pipeline_inherited"].get<double>();
                if (rw.contains("coherence_acceleration") && rw["coherence_acceleration"].is_number()) rccfg.weights.coherence_acceleration = rw["coherence_acceleration"].get<double>();
                if (rw.contains("codegen_pressure") && rw["codegen_pressure"].is_number()) rccfg.weights.codegen_pressure = rw["codegen_pressure"].get<double>();
                if (rw.contains("bsd_eviction_pressure") && rw["bsd_eviction_pressure"].is_number()) rccfg.weights.bsd_eviction_pressure = rw["bsd_eviction_pressure"].get<double>();
                if (rw.contains("semantic_deviation") && rw["semantic_deviation"].is_number()) rccfg.weights.semantic_deviation = rw["semantic_deviation"].get<double>();
            }
            if (rc.contains("signal_density_divisor") && rc["signal_density_divisor"].is_number()) rccfg.signal_density_divisor = std::max(0.1, rc["signal_density_divisor"].get<double>());
            if (rc.contains("acceleration_multiplier") && rc["acceleration_multiplier"].is_number()) rccfg.acceleration_multiplier = std::max(0.1, rc["acceleration_multiplier"].get<double>());
        }
    }

    // Context drift analysis runs INSIDE the BSD-gated block in agentSend()
    // (agent_impl.cpp:4036), so "context_drift.enabled": true buys nothing on
    // its own: checkContextDrift() is never called, not one of the 23 signals
    // fires, and no CDD_TURN is emitted. The output admissibility gate is
    // gated separately (circuit_breaker.*) and keeps running regardless --
    // judging a coherence score that nothing ever wrote, and reporting
    // baseline_state "calibrating", which reads as "window still filling"
    // rather than "no turn was ever recorded".
    //
    // Two independent investigations misdiagnosed the same live run through
    // that gap before the coupling was found, so it must not stay silent.
    // Warn rather than auto-enable: turning BSD on for these configs would
    // start firing detections on runs that pass today.
    //
    // Every in-tree CDD test sets both flags together, which is exactly why
    // the suite never surfaced this.
    if (rules_.context_drift.enabled && !rules_.behavioral_sequences.enabled) {
        fprintf(stderr,
            "[governance] Warning: \"context_drift.enabled\": true has no effect - "
            "context drift analysis runs only when \"behavioral_sequences.enabled\" "
            "is also true\n");
    }

    // --- Exposure Tracking ---
    if (j.contains("exposure_tracking") && j["exposure_tracking"].is_object()) { rules_.explicitly_set.insert("exposure_tracking");
        auto& et = j["exposure_tracking"];
        auto& cfg = rules_.exposure_tracking;
        if (et.contains("enabled") && et["enabled"].is_boolean()) cfg.enabled = et["enabled"].get<bool>();
        if (et.contains("max_autonomous_actions") && et["max_autonomous_actions"].is_number_integer()) {
            cfg.max_autonomous_actions = et["max_autonomous_actions"].get<int>();
            if (cfg.max_autonomous_actions < 0) cfg.max_autonomous_actions = 0;
        }
        if (et.contains("max_unique_agents") && et["max_unique_agents"].is_number_integer()) cfg.max_unique_agents = et["max_unique_agents"].get<int>();
        if (et.contains("coherence_floor") && et["coherence_floor"].is_number()) cfg.coherence_floor = et["coherence_floor"].get<double>();
        if (et.contains("max_pipeline_depth") && et["max_pipeline_depth"].is_number_integer()) {
            cfg.max_pipeline_depth = et["max_pipeline_depth"].get<int>();
            if (cfg.max_pipeline_depth < 0) cfg.max_pipeline_depth = 0;
        }
        if (et.contains("checkpoint_cooldown_turns") && et["checkpoint_cooldown_turns"].is_number_integer()) {
            cfg.checkpoint_cooldown_turns = et["checkpoint_cooldown_turns"].get<int>();
            if (cfg.checkpoint_cooldown_turns < 0) cfg.checkpoint_cooldown_turns = 0;
        }
        if (et.contains("min_capability_utilization") && et["min_capability_utilization"].is_number()) cfg.min_capability_utilization = et["min_capability_utilization"].get<double>();
        if (et.contains("utilization_check_after_turns") && et["utilization_check_after_turns"].is_number_integer()) cfg.utilization_check_after_turns = et["utilization_check_after_turns"].get<int>();
        if (et.contains("level")) {
            auto lv = parseLevelOnly(et["level"]);
            cfg.level = lv;
        }
        parseRationale(et, cfg.rationale);
    }

    // --- Temporal Coupling (F10) ---
    if (j.contains("temporal_coupling") && j["temporal_coupling"].is_object()) { rules_.explicitly_set.insert("temporal_coupling");
        auto& tc = j["temporal_coupling"];
        auto& cfg = rules_.temporal_coupling;
        if (tc.contains("enabled") && tc["enabled"].is_boolean()) cfg.enabled = tc["enabled"].get<bool>();
        if (tc.contains("max_correlation") && tc["max_correlation"].is_number()) cfg.max_correlation = tc["max_correlation"].get<double>();
        if (tc.contains("min_events") && tc["min_events"].is_number_integer()) cfg.min_events = tc["min_events"].get<int>();
        if (tc.contains("level") && tc["level"].is_string()) {
            auto lv = parseLevelOnly(tc["level"]);
            cfg.level = lv;
        }
        parseRationale(tc, cfg.rationale);
    }

    // --- Circuit Breaker (F6) ---
    if (j.contains("circuit_breaker") && j["circuit_breaker"].is_object()) { rules_.explicitly_set.insert("circuit_breaker");
        auto& cbj = j["circuit_breaker"];
        auto& cfg = rules_.circuit_breaker;
        if (cbj.contains("enabled") && cbj["enabled"].is_boolean()) cfg.enabled = cbj["enabled"].get<bool>();
        if (cbj.contains("elevated_threshold") && cbj["elevated_threshold"].is_number()) cfg.elevated_threshold = cbj["elevated_threshold"].get<double>();
        if (cbj.contains("high_threshold") && cbj["high_threshold"].is_number()) cfg.high_threshold = cbj["high_threshold"].get<double>();
        if (cbj.contains("critical_threshold") && cbj["critical_threshold"].is_number()) cfg.critical_threshold = cbj["critical_threshold"].get<double>();
        if (cbj.contains("elevated_sustained") && cbj["elevated_sustained"].is_number_integer()) cfg.elevated_sustained = cbj["elevated_sustained"].get<int>();
        if (cbj.contains("high_sustained") && cbj["high_sustained"].is_number_integer()) cfg.high_sustained = cbj["high_sustained"].get<int>();
        if (cbj.contains("critical_sustained") && cbj["critical_sustained"].is_number_integer()) cfg.critical_sustained = cbj["critical_sustained"].get<int>();
        if (cbj.contains("deescalate_sustained") && cbj["deescalate_sustained"].is_number_integer()) cfg.deescalate_sustained = std::max(1, cbj["deescalate_sustained"].get<int>());
        // Level effects: what ELEVATED and HIGH actually DO. Default true —
        // these are the documented semantics of the levels, not an opt-in
        // feature, and shipping them off would repeat the pattern that left
        // them inert for years.
        if (cbj.contains("level_effects") && cbj["level_effects"].is_object()) {
            const auto& le = cbj["level_effects"];
            if (le.contains("elevated_cdd_every_turn") && le["elevated_cdd_every_turn"].is_boolean())
                cfg.level_effects.elevated_cdd_every_turn = le["elevated_cdd_every_turn"].get<bool>();
            if (le.contains("high_advisory_to_soft") && le["high_advisory_to_soft"].is_boolean())
                cfg.level_effects.high_advisory_to_soft = le["high_advisory_to_soft"].get<bool>();
        }
        if (cbj.contains("step_up_enabled") && cbj["step_up_enabled"].is_boolean()) cfg.step_up_enabled = cbj["step_up_enabled"].get<bool>();
        if (cbj.contains("step_up_at_level") && cbj["step_up_at_level"].is_string()) cfg.step_up_at_level = cbj["step_up_at_level"].get<std::string>();
        if (cbj.contains("step_up_challenge") && cbj["step_up_challenge"].is_string()) cfg.step_up_challenge = cbj["step_up_challenge"].get<std::string>();
        if (cbj.contains("step_up_min_words") && cbj["step_up_min_words"].is_number_integer()) cfg.step_up_min_words = std::max(1, cbj["step_up_min_words"].get<int>());
        if (cbj.contains("step_up_cooldown_turns") && cbj["step_up_cooldown_turns"].is_number_integer()) cfg.step_up_cooldown_turns = std::max(0, cbj["step_up_cooldown_turns"].get<int>());
        if (cbj.contains("max_challenge_failures") && cbj["max_challenge_failures"].is_number_integer()) cfg.max_challenge_failures = std::max(1, cbj["max_challenge_failures"].get<int>());
        if (cbj.contains("step_up_on_inadmissible") && cbj["step_up_on_inadmissible"].is_boolean()) cfg.step_up_on_inadmissible = cbj["step_up_on_inadmissible"].get<bool>();
        if (cbj.contains("step_up_keyword_threshold") && cbj["step_up_keyword_threshold"].is_number()) {
            double val = std::max(0.0, std::min(1.0, cbj["step_up_keyword_threshold"].get<double>()));
            if (val < 0.2) {
                fprintf(stderr, "[governance] Warning: step_up_keyword_threshold %.2f is below minimum 0.2 — clamped to 0.2\n", val);
                val = 0.2;
            }
            cfg.step_up_keyword_threshold = val;
        }
        if (cbj.contains("step_up_contextual") && cbj["step_up_contextual"].is_boolean()) cfg.step_up_contextual = cbj["step_up_contextual"].get<bool>();
        if (cbj.contains("step_up_contextual_threshold") && cbj["step_up_contextual_threshold"].is_number()) {
            cfg.step_up_contextual_threshold = std::max(0.0, std::min(1.0, cbj["step_up_contextual_threshold"].get<double>()));
        }
        if (cbj.contains("step_up_challenge_history") && cbj["step_up_challenge_history"].is_string()) {
            std::string val = cbj["step_up_challenge_history"].get<std::string>();
            if (val == "full" || val == "recent" || val == "summary") {
                cfg.step_up_challenge_history = val;
            } else {
                fprintf(stderr, "[governance] Warning: step_up_challenge_history '%s' is not valid — using 'recent'\n", val.c_str());
            }
        }
        if (cbj.contains("step_up_history_recent_count") && cbj["step_up_history_recent_count"].is_number_integer()) {
            cfg.step_up_history_recent_count = std::max(2, std::min(200, cbj["step_up_history_recent_count"].get<int>()));
        }
        // Mandate reinforcement — periodic reminder injection
        if (cbj.contains("mandate_reinforcement_enabled") && cbj["mandate_reinforcement_enabled"].is_boolean())
            cfg.mandate_reinforcement_enabled = cbj["mandate_reinforcement_enabled"].get<bool>();
        if (cbj.contains("mandate_reinforcement_interval") && cbj["mandate_reinforcement_interval"].is_number_integer())
            cfg.mandate_reinforcement_interval = std::max(1, cbj["mandate_reinforcement_interval"].get<int>());
        if (cbj.contains("mandate_reinforcement_message") && cbj["mandate_reinforcement_message"].is_string())
            cfg.mandate_reinforcement_message = cbj["mandate_reinforcement_message"].get<std::string>();
        // Coherence correction — CDD-triggered correction injection
        if (cbj.contains("coherence_correction_enabled") && cbj["coherence_correction_enabled"].is_boolean())
            cfg.coherence_correction_enabled = cbj["coherence_correction_enabled"].get<bool>();
        if (cbj.contains("coherence_correction_threshold") && cbj["coherence_correction_threshold"].is_number())
            cfg.coherence_correction_threshold = std::max(0.0, std::min(1.0, cbj["coherence_correction_threshold"].get<double>()));
        if (cbj.contains("coherence_correction_cooldown_turns") && cbj["coherence_correction_cooldown_turns"].is_number_integer())
            cfg.coherence_correction_cooldown_turns = std::max(1, cbj["coherence_correction_cooldown_turns"].get<int>());
        if (cbj.contains("coherence_correction_message") && cbj["coherence_correction_message"].is_string())
            cfg.coherence_correction_message = cbj["coherence_correction_message"].get<std::string>();
        // Output admissibility — post-CDD gate on response coherence
        if (cbj.contains("output_admissibility") && cbj["output_admissibility"].is_object()) {
            auto& oa = cbj["output_admissibility"];
            auto& oac = cfg.output_admissibility;
            if (oa.contains("enabled") && oa["enabled"].is_boolean())
                oac.enabled = oa["enabled"].get<bool>();
            if (oa.contains("threshold") && oa["threshold"].is_number())
                oac.threshold = std::max(0.0, std::min(1.0, oa["threshold"].get<double>()));
            if (oa.contains("action") && oa["action"].is_string()) {
                std::string act = oa["action"].get<std::string>();
                if (act == "block" || act == "quarantine" || act == "attest")
                    oac.action = act;
            }
            // What to do when the gate would PASS but has no basis to judge.
            // Unrecognised values leave the default ("pass") rather than
            // failing the load — same shape as `action` directly above.
            if (oa.contains("on_undetermined") && oa["on_undetermined"].is_string()) {
                std::string ou = oa["on_undetermined"].get<std::string>();
                if (ou == "pass" || ou == "quarantine" || ou == "block")
                    oac.on_undetermined = ou;
            }
            if (oa.contains("level") && oa["level"].is_string()) {
                auto lv = parseLevelOnly(oa["level"]);
                oac.level = lv;
            }
            // Clamp: ADVISORY/NONE can't block — minimum DETECT for "block".
            // on_undetermined="block" enforces at the SAME `level`, so it needs
            // the same clamp: at ADVISORY, enforce() returns a string instead of
            // throwing and the config silently degrades to a quarantine.
            if ((oac.action == "block" || oac.on_undetermined == "block") &&
                (oac.level == EnforcementLevel::ADVISORY ||
                 oac.level == EnforcementLevel::NONE)) {
                oac.level = EnforcementLevel::DETECT;
            }
            // Split commit: history disposition for quarantined/attested responses
            if (oa.contains("inadmissible_history") && oa["inadmissible_history"].is_string()) {
                std::string hist = oa["inadmissible_history"].get<std::string>();
                if (hist == "commit" || hist == "exclude")
                    oac.inadmissible_history = hist;
            }
            // Per-tool-call admissibility gate
            if (oa.contains("gate_tool_calls") && oa["gate_tool_calls"].is_boolean())
                oac.gate_tool_calls = oa["gate_tool_calls"].get<bool>();
            // Maximum consecutive quarantined responses before hard-blocking
            if (oa.contains("max_quarantine_streak") && oa["max_quarantine_streak"].is_number_integer())
                oac.max_quarantine_streak = std::max(0, oa["max_quarantine_streak"].get<int>());
            if (oa.contains("require_corroboration") && oa["require_corroboration"].is_number_integer())
                oac.require_corroboration = std::max(0, oa["require_corroboration"].get<int>());
        }
        parseRationale(cbj, cfg.rationale);
    }

    // --- Advisory Escalation ---
    if (j.contains("advisory_escalation") && j["advisory_escalation"].is_object()) { rules_.explicitly_set.insert("advisory_escalation");
        auto& ae = j["advisory_escalation"];
        auto& cfg = rules_.advisory_escalation;
        if (ae.contains("enabled") && ae["enabled"].is_boolean()) cfg.enabled = ae["enabled"].get<bool>();
        if (ae.contains("soft_after") && ae["soft_after"].is_number_integer()) cfg.soft_after = std::max(2, ae["soft_after"].get<int>());
        if (ae.contains("weight_multiplier") && ae["weight_multiplier"].is_number()) cfg.weight_multiplier = std::max(1.0, ae["weight_multiplier"].get<double>());
        parseRationale(ae, cfg.rationale);
    }

    // --- Governance Health (F4) ---
    if (j.contains("governance_health") && j["governance_health"].is_object()) { rules_.explicitly_set.insert("governance_health");
        auto& gh = j["governance_health"];
        auto& cfg = rules_.governance_health;
        if (gh.contains("enabled") && gh["enabled"].is_boolean()) cfg.enabled = gh["enabled"].get<bool>();
        if (gh.contains("check_after_turns") && gh["check_after_turns"].is_number_integer()) cfg.check_after_turns = gh["check_after_turns"].get<int>();
        if (gh.contains("governance_entropy_warning") && gh["governance_entropy_warning"].is_number()) cfg.governance_entropy_warning = gh["governance_entropy_warning"].get<double>();
        if (gh.contains("coherence_floor_warning") && gh["coherence_floor_warning"].is_number()) cfg.coherence_floor_warning = gh["coherence_floor_warning"].get<double>();
        if (gh.contains("consecutive_passes_suspicion") && gh["consecutive_passes_suspicion"].is_number_integer()) cfg.consecutive_passes_suspicion = std::max(1, gh["consecutive_passes_suspicion"].get<int>());
        if (gh.contains("impaired_degraded_turns") && gh["impaired_degraded_turns"].is_number_integer()) cfg.impaired_degraded_turns = std::max(1, gh["impaired_degraded_turns"].get<int>());
        if (gh.contains("impaired_signal_count") && gh["impaired_signal_count"].is_number_integer()) cfg.impaired_signal_count = std::max(1, gh["impaired_signal_count"].get<int>());
        if (gh.contains("pulse_cooldown_turns") && gh["pulse_cooldown_turns"].is_number_integer()) cfg.pulse_cooldown_turns = std::max(0, gh["pulse_cooldown_turns"].get<int>());
        parseRationale(gh, cfg.rationale);
    }

    // --- Pipeline Separation (F7) ---
    if (j.contains("pipeline_separation") && j["pipeline_separation"].is_object()) { rules_.explicitly_set.insert("pipeline_separation");
        auto& ps = j["pipeline_separation"];
        auto& cfg = rules_.pipeline_separation;
        if (ps.contains("enabled") && ps["enabled"].is_boolean()) cfg.enabled = ps["enabled"].get<bool>();
        if (ps.contains("level")) {
            auto lv = parseLevelOnly(ps["level"]);
            cfg.level = lv;
        }
        parseRationale(ps, cfg.rationale);
    }

    // --- Governance Baseline (Feature 4) ---
    // Bundle 20: run history (run_history.h). On by default; it reads and
    // writes nothing unless telemetry and its chain are on.
    if (j.contains("history") && j["history"].is_object()) {
        const auto& hj = j["history"];
        if (hj.contains("enabled") && hj["enabled"].is_boolean())
            rules_.history.enabled = hj["enabled"].get<bool>();
    }
    if (j.contains("governance_baseline") && j["governance_baseline"].is_object()) { rules_.explicitly_set.insert("governance_baseline");
        auto& gb = j["governance_baseline"];
        if (gb.contains("enabled") && gb["enabled"].is_boolean()) rules_.governance_baseline.enabled = gb["enabled"].get<bool>();
        if (gb.contains("path") && gb["path"].is_string()) rules_.governance_baseline.path = gb["path"].get<std::string>();
        if (gb.contains("fail_on_regression") && gb["fail_on_regression"].is_boolean()) rules_.governance_baseline.fail_on_regression = gb["fail_on_regression"].get<bool>();
    }

    // --- Environment Overrides (Feature 5) ---
    if (j.contains("environments") && j["environments"].is_object()) {
        for (auto& [env_name, env_json] : j["environments"].items()) {
            if (!env_json.is_object()) continue;
            std::unordered_map<std::string, std::string> overrides;
            // A nested object is read as the dotted keys it spells (A185):
            // `"code_quality": {"no_placeholders": {"level": "hard"}}` is
            // `code_quality.no_placeholders.level`. It used to be kept as one
            // key holding the object's text, which nothing applied.
            std::function<void(const std::string&, const nlohmann::json&)> flatten =
                [&](const std::string& prefix, const nlohmann::json& v) {
                    if (v.is_object()) {
                        for (auto& [k, sub] : v.items()) flatten(prefix + "." + k, sub);
                        return;
                    }
                    overrides[prefix] = v.is_string() ? v.get<std::string>() : v.dump();
                };
            for (auto& [key, value] : env_json.items()) flatten(key, value);
            rules_.environments[env_name] = overrides;
        }
    }

    // --- Runtime Version Pinning (Phase 8.4) ---
    if (j.contains("runtime_versions") && j["runtime_versions"].is_array()) {
        for (const auto& pin_json : j["runtime_versions"]) {
            GovernanceRules::RuntimeVersionPin pin;
            if (pin_json.contains("language") && pin_json["language"].is_string())
                pin.language = configRuntime(pin_json["language"].get<std::string>(), "runtime_versions[].language");
            if (pin_json.contains("required") && pin_json["required"].is_string())
                pin.required_version = pin_json["required"].get<std::string>();
            if (pin_json.contains("message") && pin_json["message"].is_string())
                pin.message = pin_json["message"].get<std::string>();
            if (pin_json.contains("level") && pin_json["level"].is_string()) {
                pin.level = parseLevelOnly(pin_json["level"]);   // X35
            }
            if (!pin.language.empty() && !pin.required_version.empty())
                rules_.runtime_versions.push_back(pin);
        }
    }

    // --- Post-parse warnings ---
    // Reality checkpoint is enabled by default. If explicitly disabled while circuit
    // breaker is active, warn that the blocking intervention layer is missing.
    if (rules_.circuit_breaker.enabled && !rules_.context_drift.reality_checkpoint.enabled) {
        fprintf(stderr, "[governance] Note: reality_checkpoint explicitly disabled — "
                        "checkpoint enforcement is inactive\n");
        // The old wording here was "circuit breaker levels will update", which
        // was only half true and misled at least one shipped config: the
        // circuit breaker used to share the checkpoint's sustained-pressure
        // counter, so every level below reality_checkpoint.pressure_threshold
        // was unreachable. That coupling is gone — the breaker now keeps its own
        // per-level counters, each gated on its own threshold — so there is no
        // longer a set of unreachable levels to warn about. What remains true,
        // and worth saying, is only that the checkpoint's own blocking
        // intervention is switched off.
    }
}

// ============================================================================
// Governance Under Survivability — Helpers and Ratchet Comparator
// ============================================================================

// Static helper: enforce minimum enforcement levels on arbitrary rules
static void enforceMinimumLevelsOnRules(GovernanceRules& rules) {
    // Helper: silently elevate advisory to soft. "Minimum SOFT" means a check
    // that is on may not be warn-only: ADVISORY is the one level that lets the
    // content through. DETECT is left alone -- it blocks the content too (a
    // script may catch the error, but the secret is not returned or run), and
    // unlike SOFT it has no --governance-override, so raising it to SOFT would
    // not be a tightening.
    auto elevate = [](auto& cfg, const char* /*name*/) {
        if (cfg.enabled && cfg.level == EnforcementLevel::ADVISORY) {
            cfg.level = EnforcementLevel::SOFT;
        }
    };

    // F3 (29982dc6): no_secrets and no_pii always minimum SOFT regardless of
    // mode. This used to compare the raw enum (`level < SOFT`), whose
    // declaration order is NONE, HARD, APPROVAL_REQUIRED, SOFT, ADVISORY,
    // DETECT -- so it LOWERED hard and approval_required to soft and never
    // raised advisory, the opposite of its comment, since the day it was
    // written. Observed: "no_pii": "hard" ran as soft (PII passed with
    // --governance-override, exit 0), and an advisory no_pii only warned.
    elevate(rules.code_quality.no_secrets, "no_secrets");
    elevate(rules.code_quality.no_pii, "no_pii");
    // checkSecrets() reads the flat no_secrets copy; carry the raised level
    // there (see reconcileCodeQualityMirrors()).
    reconcileCodeQualityMirrors(rules);

    elevate(rules.code_quality.no_oversimplification, "no_oversimplification");
    elevate(rules.code_quality.no_incomplete_logic, "no_incomplete_logic");
    elevate(rules.code_quality.no_simulation_markers, "no_simulation_markers");
    elevate(rules.code_quality.no_temporary_code, "no_temporary_code");
    elevate(rules.code_quality.no_apologetic_language, "no_apologetic_language");
}

// Helper: convert EnforcementLevel to string (local version to avoid private access)
static const char* ratchetLevelStr(EnforcementLevel level) {
    switch (level) {
        case EnforcementLevel::ADVISORY:          return "advisory";
        case EnforcementLevel::DETECT:            return "detect";
        case EnforcementLevel::SOFT:              return "soft";
        case EnforcementLevel::APPROVAL_REQUIRED: return "approval_required";
        case EnforcementLevel::HARD:              return "hard";
        default:                                  return "none";
    }
}

// Read a context_drift Signals toggle by CddSignalId index (kCddSignalKeys order).
// The signal's switch, by its kCddSignalKeys index; nullptr for an index with
// no switch. One switch, so a reader and the extends floor (A327) cannot
// disagree on which field a key names.
static bool* cddSignalPtr(ContextDriftConfig::Signals& s, int idx) {
    switch (idx) {
        case SIG_CIRCULAR:             return &s.circular_actions;
        case SIG_REPEATED_FAILURES:    return &s.repeated_failures;
        case SIG_SCOPE_CREEP:          return &s.scope_creep;
        case SIG_CONTRADICTIONS:       return &s.intent_contradictions;
        case SIG_VOCAB_CONTRACTION:    return &s.vocabulary_contraction;
        case SIG_COHERENCE_VELOCITY:   return &s.coherence_velocity;
        case SIG_CAPABILITY_UNDERUTIL: return &s.capability_underutilization;
        case SIG_RESPONSE_QUALITY:     return &s.response_quality;
        case SIG_THINKING_COLLAPSE:    return &s.thinking_collapse;
        case SIG_SEMANTIC_STABILITY:   return &s.semantic_stability;
        case SIG_MANDATE_ALIGNMENT:    return &s.mandate_alignment;
        case SIG_CONTEXT_GROWTH:       return &s.context_growth;
        case SIG_INSTRUCTION_RECALL:   return &s.instruction_recall;
        case SIG_PLAN_DRIFT:           return &s.plan_drift;
        case SIG_ENTITY_CONSISTENCY:   return &s.entity_consistency;
        case SIG_INSTRUCTION_CONFLICT: return &s.instruction_conflict;
        case SIG_PERSONA_FINGERPRINT:  return &s.persona_fingerprint;
        case SIG_TOOL_CHAIN_INTEGRITY: return &s.tool_chain_integrity;
        case SIG_CLAIM_RESULT:         return &s.claim_result_reconciliation;
        case SIG_PROMPT_COMPLIANCE:    return &s.prompt_compliance;
        case SIG_RESPONSE_REPETITION:  return &s.response_repetition;
        case SIG_VALIDATION:           return &s.validation_outcome;
        case SIG_RESPONSE_DEGENERATE:  return &s.response_degenerate;
        case SIG_CLAIM_VALIDATION:     return &s.claim_validation;
        default:                       return nullptr;
    }
}
static bool cddSignalValue(const ContextDriftConfig::Signals& s, int idx) {
    const bool* v = cddSignalPtr(const_cast<ContextDriftConfig::Signals&>(s), idx);
    return v ? *v : true;
}

// ----------------------------------------------------------------------------
// Declared orders (Bundle 8, PR 2).
//
// The ratchet below is a hand-written list of comparisons, and
// tests/governance_v4/test_ratchet_coverage.sh showed 773 settings no part of it
// compared: a signed reload could move each of them in either direction with no
// violation and no notice, wherever a check reads it live. Each of those keys
// now has a line in tests/governance_v4/ratchet_classification.txt, and the ones
// a reload must not loosen carry a DECLARED ORDER -- which direction is tighter
// -- or are declared `fixed` when no single direction is (owner's decision
// 2026-10-31: enforced, and fixed for unclear keys). tools/ratchet_coverage.py
// --emit-orders writes those lines into ratchet_declared_orders.inc, and
// test_ratchet_coverage.sh fails when the two drift apart.
//
// The comparison reads the RAW JSON of the running config (recorded at load,
// replaced by an accepted reload) and of the new file, at each declared path.
// Raw, not the parsed rules, because nothing maps a key path back to a field;
// so it is fail-closed wherever the raw form is ambiguous:
//   - a key present on one side only (itself, or because a section above it
//     is) is compared against its declared default (a traced claim in the
//     table); with no default declared, adding or removing it is refused;
//   - a value of another type, or a level / enum value the order does not
//     know, is refused unless it is unchanged;
//   - when a SHORTHAND stands above a declared key ("no_temporary_code":
//     "hard", "network": false) and the shorthand sets that key (enabled,
//     level, format, mode), any change of it is refused; a key the shorthand
//     does not set keeps its default on that side;
//   - a check block whose presence is its on switch is declared `present`:
//     removing it (or a change of its shorthand into a form the loaders read
//     differently) is refused, adding it is a tightening, and while it is
//     absent from the RUNNING config nothing declared under it is compared --
//     the old check was off, so no value under it can loosen.
// So a reload that rewrites a setting into an equivalent form can be refused.
// The violation names the key and the direction only: a refused reload is
// printed where the program can read it.
namespace {

enum class DeclaredOrder {
    True,       // true is tighter
    False,      // false is tighter
    Lower,      // a lower number is tighter
    LowerZero,  // a lower number is tighter, and 0 or less means unlimited (the loosest)
    Higher,     // a higher number is tighter
    Level,      // an enforcement level, compared as the ratchet compares levels
    Enum,       // one of `values`, listed loosest first
    Superset,   // a list: adding entries tightens, removing one loosens
    Subset,     // a list: removing entries tightens, adding one loosens
    Fixed,      // no single tighter direction: any change mid-run is refused
    Present,    // a check block whose PRESENCE is its on switch: removing it loosens
};

struct DeclaredOrderEntry {
    const char* path;          // dotted; "<x>" iterates an object's keys, "[]" an array
    DeclaredOrder order;
    const char* values;        // Enum only: "a|b|c", loosest first
    const char* default_json;  // the value of an ABSENT key, when traced; nullptr otherwise
};

const DeclaredOrderEntry kDeclaredOrders[] = {
#include "ratchet_declared_orders.inc"
    {nullptr, DeclaredOrder::Fixed, nullptr, nullptr}  // end marker
};

const char* declaredOrderPhrase(DeclaredOrder o) {
    switch (o) {
        case DeclaredOrder::True:      return "true is tighter";
        case DeclaredOrder::False:     return "false is tighter";
        case DeclaredOrder::Lower:     return "a lower value is tighter";
        case DeclaredOrder::LowerZero: return "a lower value is tighter, and 0 means unlimited";
        case DeclaredOrder::Higher:    return "a higher value is tighter";
        case DeclaredOrder::Level:     return "an enforcement level";
        case DeclaredOrder::Enum:      return "an ordered choice";
        case DeclaredOrder::Superset:  return "entries may be added, not removed";
        case DeclaredOrder::Subset:    return "entries may be removed, not added";
        case DeclaredOrder::Fixed:     return "fixed while the run lasts";
        case DeclaredOrder::Present:   return "the block's presence switches the check on";
    }
    return "declared";
}

// -1 the new value is tighter, 0 equal (or as tight), +1 looser, 2 not
// comparable (another type, an unknown level or enum value, or `fixed`).
int compareDeclared(const DeclaredOrderEntry& e, const nlohmann::json& a,
                    const nlohmann::json& b) {
    if (a == b) return 0;
    switch (e.order) {
        case DeclaredOrder::True:
        case DeclaredOrder::False: {
            if (!a.is_boolean() || !b.is_boolean()) return 2;
            const bool tight = e.order == DeclaredOrder::True;
            return b.get<bool>() == tight ? -1 : 1;
        }
        case DeclaredOrder::Lower:
        case DeclaredOrder::LowerZero:
        case DeclaredOrder::Higher: {
            if (!a.is_number() || !b.is_number()) return 2;
            double x = a.get<double>(), y = b.get<double>();
            if (e.order == DeclaredOrder::LowerZero) {
                const double inf = std::numeric_limits<double>::infinity();
                if (x <= 0) x = inf;
                if (y <= 0) y = inf;
            }
            if (x == y) return 0;
            if (e.order == DeclaredOrder::Higher) return y > x ? -1 : 1;
            return y < x ? -1 : 1;
        }
        case DeclaredOrder::Level: {
            if (!a.is_string() || !b.is_string()) return 2;
            EnforcementLevel la, lb;
            if (!matchEnforcementLevel(a.get<std::string>(), la) ||
                !matchEnforcementLevel(b.get<std::string>(), lb)) return 2;
            if (levelLoosens(la, lb)) return 1;
            if (levelLoosens(lb, la)) return -1;
            return 0;
        }
        case DeclaredOrder::Enum: {
            if (!a.is_string() || !b.is_string() || !e.values) return 2;
            std::vector<std::string> vals;
            std::string cur;
            for (const char* p = e.values;; ++p) {
                if (*p == '|' || *p == '\0') { vals.push_back(cur); cur.clear(); if (!*p) break; }
                else cur += *p;
            }
            auto at = [&](const std::string& s) {
                auto it = std::find(vals.begin(), vals.end(), s);
                return it == vals.end() ? -1 : static_cast<int>(it - vals.begin());
            };
            const int ia = at(a.get<std::string>()), ib = at(b.get<std::string>());
            if (ia < 0 || ib < 0) return 2;
            return ib > ia ? -1 : ib < ia ? 1 : 0;
        }
        case DeclaredOrder::Superset:
        case DeclaredOrder::Subset: {
            if (!a.is_array() || !b.is_array()) return 2;
            auto has = [](const nlohmann::json& arr, const nlohmann::json& v) {
                return std::find(arr.begin(), arr.end(), v) != arr.end();
            };
            bool removed = false, added = false;
            for (const auto& v : a) if (!has(b, v)) removed = true;
            for (const auto& v : b) if (!has(a, v)) added = true;
            const bool loosens = e.order == DeclaredOrder::Superset ? removed : added;
            const bool tightens = e.order == DeclaredOrder::Superset ? added : removed;
            return loosens ? 1 : tightens ? -1 : 0;
        }
        case DeclaredOrder::Fixed:
            return 2;
        case DeclaredOrder::Present:
            return 2;  // walkDeclared decides presence itself (presenceOf)
    }
    return 2;
}

// Whether a presence-enabled check block is on: absent = off; true, a level
// the engine knows, or an object = on. Anything else -- false, an unknown or
// "none" level, a number -- is -1: the loaders do not agree on it (a
// complexity_floor block is on whatever its value, a shorthand false is off
// elsewhere), so a change into or out of it is refused.
int presenceOf(const nlohmann::json* x) {
    if (!x || x->is_null()) return 0;
    if (x->is_object()) return 1;
    if (x->is_boolean()) return x->get<bool>() ? 1 : -1;
    if (x->is_string()) {
        EnforcementLevel lv;
        if (matchEnforcementLevel(x->get<std::string>(), lv) && lv != EnforcementLevel::NONE) return 1;
        return -1;
    }
    return -1;
}

// The keys a shorthand value sets when it stands where an object belongs:
// parseEnforcementLevel()'s enabled and level, a capability's bare switch or
// mode, restrictions.polyglot_output's format. Every other key below a
// shorthand keeps its default on that side.
bool shorthandSets(const std::string& leaf) {
    return leaf == "enabled" || leaf == "level" || leaf == "format" || leaf == "mode";
}

void walkDeclared(const DeclaredOrderEntry& e, const std::vector<std::string>& segs,
                  size_t i, const nlohmann::json* a, const nlohmann::json* b,
                  const std::string& at, const std::set<size_t>& present_blocks,
                  std::set<std::string>& violations, std::set<std::string>& notices) {
    if (!a && !b) return;
    // A block whose presence is its on switch. Absent on the OLD side means the
    // old check was off, so nothing under it can loosen: the declared keys
    // below are not compared. Removing it is the Present entry's to refuse.
    if (!a && present_blocks.count(i)) return;
    if (i == segs.size() && e.order == DeclaredOrder::Present) {
        const int pa = presenceOf(a), pb = presenceOf(b);
        if (pa == pb && (pa != -1 || (a && b && *a == *b))) return;
        if (pa == -1 || pb == -1)
            violations.insert(fmt::format("{}: changed (declared: {})", at, declaredOrderPhrase(e.order)));
        else if (pa > pb)
            violations.insert(fmt::format("{}: removed (loosened; declared: {})", at, declaredOrderPhrase(e.order)));
        else
            notices.insert(fmt::format("{}: added (tightened)", at));
        return;
    }
    if (i == segs.size()) {
        nlohmann::json da, db;
        if (!a || !b) {
            if (!e.default_json) {
                violations.insert(fmt::format(
                    "{}: added or removed mid-run (declared: {}; no default is declared, "
                    "so its absence is not compared)", at, declaredOrderPhrase(e.order)));
                return;
            }
            const nlohmann::json dflt = nlohmann::json::parse(e.default_json);
            da = a ? *a : dflt;
            db = b ? *b : dflt;
        } else {
            da = *a;
            db = *b;
        }
        const int r = compareDeclared(e, da, db);
        if (r == 1) {
            violations.insert(fmt::format("{}: loosened (declared: {})", at,
                                          declaredOrderPhrase(e.order)));
        } else if (r == 2) {
            violations.insert(fmt::format("{}: changed (declared: {})", at,
                                          declaredOrderPhrase(e.order)));
        } else if (r == -1) {
            notices.insert(fmt::format("{}: tightened", at));
        }
        return;
    }
    const std::string& seg = segs[i];
    const bool want_array = seg == "[]";
    auto container_ok = [&](const nlohmann::json* x) {
        return !x || (want_array ? x->is_array() : x->is_object());
    };
    if (!container_ok(a) || !container_ok(b)) {
        if (a && b && *a == *b) return;
        // A shorthand ("no_temporary_code": "hard", "network": false) stands
        // where the declared key's object belongs. When the shorthand SETS the
        // key, its effective value comes from this node, whose forms do not
        // compare: refused. Any other key keeps its default on that side, so
        // the walk goes on with that side absent.
        // Only the block's own keys: "no_secrets": "hard" sets no_secrets.level,
        // not no_secrets.suspicious_variable_names.enabled.
        if (i + 1 == segs.size() && shorthandSets(segs.back())) {
            violations.insert(fmt::format(
                "{}: its form changed mid-run, and settings below it are declared",
                at.empty() ? std::string("(top level)") : at));
            return;
        }
        if (!container_ok(a)) a = nullptr;
        if (!container_ok(b)) b = nullptr;
        if (!a && !b) return;
    }
    auto join = [&](const std::string& part) {
        return at.empty() ? part : at + "." + part;
    };
    if (want_array) {
        const size_t n = std::max(a ? a->size() : 0, b ? b->size() : 0);
        for (size_t k = 0; k < n; ++k) {
            const nlohmann::json* ca = (a && k < a->size()) ? &(*a)[k] : nullptr;
            const nlohmann::json* cb = (b && k < b->size()) ? &(*b)[k] : nullptr;
            walkDeclared(e, segs, i + 1, ca, cb, fmt::format("{}[{}]", at, k), present_blocks, violations, notices);
        }
        return;
    }
    if (seg.size() > 2 && seg.front() == '<' && seg.back() == '>') {
        std::set<std::string> keys;
        if (a) for (auto it = a->begin(); it != a->end(); ++it) keys.insert(it.key());
        if (b) for (auto it = b->begin(); it != b->end(); ++it) keys.insert(it.key());
        // An agent added or removed is the agent ratchet's to judge (adding one
        // mid-run is refused unless meta.allow_agent_addition_mid_run): compare
        // only the agents both files define. Every other map fails closed.
        const bool agent_map = i == 1 && segs[0] == "agents";
        for (const auto& k : keys) {
            const nlohmann::json* ca = (a && a->contains(k)) ? &(*a)[k] : nullptr;
            const nlohmann::json* cb = (b && b->contains(k)) ? &(*b)[k] : nullptr;
            if (agent_map && (!ca || !cb)) continue;
            walkDeclared(e, segs, i + 1, ca, cb, join(k), present_blocks, violations, notices);
        }
        return;
    }
    const nlohmann::json* ca = (a && a->contains(seg)) ? &(*a)[seg] : nullptr;
    const nlohmann::json* cb = (b && b->contains(seg)) ? &(*b)[seg] : nullptr;
    walkDeclared(e, segs, i + 1, ca, cb, join(seg), present_blocks, violations, notices);
}

}  // namespace

// Every declared key of one pair of raw JSON trees: what a reload from `old_json`
// to `new_json` would loosen (into v) or tighten (into n).
static void declaredOrderDiff(const nlohmann::json& old_json, const nlohmann::json& new_json,
                              std::set<std::string>& v, std::set<std::string>& n) {
    auto split = [](const char* path) {
        std::vector<std::string> segs;
        std::string cur;
        for (const char* p = path;; ++p) {
            if (*p == '.' || *p == '\0') { segs.push_back(cur); cur.clear(); if (!*p) break; }
            else cur += *p;
        }
        return segs;
    };
    std::vector<std::vector<std::string>> present;
    for (const DeclaredOrderEntry* e = kDeclaredOrders; e->path; ++e)
        if (e->order == DeclaredOrder::Present) present.push_back(split(e->path));
    for (const DeclaredOrderEntry* e = kDeclaredOrders; e->path; ++e) {
        const std::vector<std::string> segs = split(e->path);
        // The depths at which this key's walk passes a presence-enabled block.
        std::set<size_t> blocks;
        for (const auto& p : present)
            if (p.size() < segs.size() && std::equal(p.begin(), p.end(), segs.begin()))
                blocks.insert(p.size());
        walkDeclared(*e, segs, 0, &old_json, &new_json, "", blocks, v, n);
    }
}

// One level of an extends chain as the run reads its raw keys: the level's own
// keys over the levels above it, objects merged key by key and any other value
// taken from the nearer file.
static nlohmann::json overlayRawJson(const nlohmann::json& nearer, const nlohmann::json& farther) {
    if (!nearer.is_object() || !farther.is_object()) return nearer;
    nlohmann::json out = farther;
    for (auto it = nearer.begin(); it != nearer.end(); ++it) {
        if (out.contains(it.key())) out[it.key()] = overlayRawJson(it.value(), out[it.key()]);
        else out[it.key()] = it.value();
    }
    return out;
}

// views[i] = files[i] over files[i+1] over ... over the root.
static std::vector<nlohmann::json> chainViews(const std::vector<nlohmann::json>& files) {
    std::vector<nlohmann::json> views(files.size());
    for (size_t i = files.size(); i-- > 0;)
        views[i] = (i + 1 < files.size()) ? overlayRawJson(files[i], views[i + 1]) : files[i];
    return views;
}

// Compares every declared key of the running config with the new one, at every
// level of the extends chain (X12). Returns false when a reload would loosen
// one (or change a fixed one), with each named in `violations`.
//
// The declared orders compare raw JSON, and they compared the child's text
// alone: 184bc37e wrote them when a reload resolved no `extends` ("both sides
// are unresolved"), and A135 (795b5885) then resolved the chain for every
// comparison that reads the merged rules and left this one reading one file. A
// key the child inherits was in neither text, so a parent loosened in place, or
// a child pointed at a looser parent, was ACCEPTED (observed on 5b3fc793: a
// banned shell command ran after the reload, where the same loosening in one
// file is refused). Two comparisons per level, both needed:
//   - level 0 is the child over every parent: a child that drops a key it set
//     and so falls back to a looser parent value is a loosening there, where
//     comparing the child's file alone reads the declared default;
//   - level i > 0 is that parent over the levels above it: a parent that drops
//     an entry while the child sets its own list (without that entry) is lost
//     from the effective rules, because the floor unions the two lists, while
//     the child's list hides the parent's in level 0's view; only the
//     parent's level shows it.
// At every level the file alone is compared too, as the child's file alone
// always was: a key the merge does not hand to the child (A315's class, or a
// child that keeps its own) falls to its declared default when the child
// drops it, which the merged view would read as the parent's value. So
// nothing a reload was refused for before is accepted now.
// A level only one chain has is compared with an empty object, so a parent
// added or dropped mid-run is judged as every key it sets appearing or
// disappearing -- fail closed, as the same keys in one file are.
static bool checkDeclaredOrderRatchet(const std::vector<std::string>& installed_texts,
                                      const std::vector<nlohmann::json>& new_files,
                                      std::vector<std::string>& violations,
                                      std::vector<std::string>& notices) {
    std::vector<nlohmann::json> old_files;
    try {
        if (installed_texts.empty() || installed_texts[0].empty()) throw std::runtime_error("empty");
        for (const auto& t : installed_texts) old_files.push_back(nlohmann::json::parse(t));
    } catch (...) {
        violations.push_back(
            "the running configuration was not recorded, so its declared settings "
            "cannot be compared (reload refused)");
        return false;
    }
    const std::vector<nlohmann::json> old_views = chainViews(old_files);
    const std::vector<nlohmann::json> new_views = chainViews(new_files);
    const nlohmann::json empty = nlohmann::json::object();
    // A key the hand-written comparisons already reported is not printed twice
    // (the environment table compares overlaid levels there, A185), nor a key an
    // earlier level reported; the decision still counts it.
    auto add_new = [](std::vector<std::string>& into, const std::set<std::string>& from,
                      const std::string& suffix) {
        const size_t before = into.size();
        for (const auto& m : from) {
            const size_t c = m.find(':');
            bool dup = false;
            if (c != std::string::npos)
                for (size_t i = 0; i < before && !dup; ++i)
                    dup = into[i].compare(0, c + 1, m, 0, c + 1) == 0;
            if (!dup) into.push_back(m + suffix);
        }
    };
    bool ok = true;
    const size_t levels = std::max(old_views.size(), new_views.size());
    for (size_t i = 0; i < levels; ++i) {
        std::set<std::string> v, n;
        declaredOrderDiff(i < old_files.size() ? old_files[i] : empty,
                          i < new_files.size() ? new_files[i] : empty, v, n);
        declaredOrderDiff(i < old_views.size() ? old_views[i] : empty,
                          i < new_views.size() ? new_views[i] : empty, v, n);
        // A parent level is named by its distance, never its path: a rejected
        // reload is printed where the program can read it.
        const std::string suffix = i == 0 ? "" : fmt::format(" (in the extends chain, {} level{} up)",
                                                              i, i == 1 ? "" : "s");
        add_new(violations, v, suffix);
        add_new(notices, n, suffix);
        if (!v.empty()) ok = false;
    }
    return ok;
}

// ----------------------------------------------------------------------------
// Capability lists in the reload ratchet.
//
// checkRatchetViolation() compared only scalar fields from the day it was
// written (596dd798: limits, capability switches, levels, restriction flags),
// so every allow/block LIST a gate reads live could be loosened by a signed
// reload: removing a variable from env_vars.blocked_read let env.get() read it
// on the next call, with no violation and no notice. Measured before this
// change: the reload was accepted and the program printed the variable.
//
// Each list is compared by EFFECTIVE access, through the decision function its
// gate uses, not by diffing entries. An entry diff is sound for these lists but
// refuses ordinary tightenings: replacing blocked_commands "rm -rf" with "rm"
// removes an entry while blocking more; a blocked variable replaced by a
// prefix that covers it, a scrub blocklist switched to an allowlist, a
// redundant path under a blocked directory dropped -- each is a removal that
// widens nothing. A refused reload loses the WHOLE reload, tightenings
// included, so over-refusal is not free. The comparison asks, for a finite set
// of probes that is complete for each rule (argued per list below), whether
// any probe the old config denied the new config permits -- and reports the
// old and new verdict, so a HARD -> SOFT shift (blocked_read -> merely not on
// allowed_read) reads as what it is.
// ----------------------------------------------------------------------------
namespace {

// A probe that no configured entry names, standing for "everything else".
// '=' cannot occur in an environment variable name, and no path, command or
// language entry starts with \x01.
const char* const kUnlistedEnvVar = "=";
const char* const kUnlistedOther = "\x01" "naab-ratchet-unlisted";

std::string probeLabel(const std::string& probe, const std::string& unlisted_label) {
    if (probe == kUnlistedEnvVar || probe == kUnlistedOther) return unlisted_label;
    return "'" + probe + "'";
}

const char* envDenialName(EnvListDenial d) {
    switch (d) {
        case EnvListDenial::Blocked:        return "blocked";
        case EnvListDenial::NotAllowlisted: return "not allowlisted";
        default:                            return "allowed";
    }
}

// env_vars.<blocked|allowed>_<read|write>. Probes: every name in the four
// lists, plus one name in none of them. A name absent from all four lists is
// decided exactly as the unlisted probe is, so the set is complete.
void ratchetEnvLists(const std::vector<std::string>& old_blocked,
                     const std::vector<std::string>& old_allowed,
                     const std::vector<std::string>& new_blocked,
                     const std::vector<std::string>& new_allowed,
                     const char* what,  // "read" / "write"
                     std::vector<std::string>& violations,
                     std::vector<std::string>& notices) {
    std::vector<std::string> probes;
    auto add = [&](const std::vector<std::string>& l) {
        for (const auto& n : l) {
            bool seen = false;
            for (const auto& p : probes) if (envNameEquals(p, n)) { seen = true; break; }
            if (!seen) probes.push_back(n);
        }
    };
    add(old_blocked); add(old_allowed); add(new_blocked); add(new_allowed);
    probes.push_back(kUnlistedEnvVar);

    std::string loosened, tightened;
    for (const auto& p : probes) {
        const EnvListDenial o = envListDenial(old_blocked, old_allowed, p);
        const EnvListDenial n = envListDenial(new_blocked, new_allowed, p);
        if (o == n) continue;
        std::string& out = (static_cast<int>(n) < static_cast<int>(o)) ? loosened : tightened;
        if (!out.empty()) out += ", ";
        out += probeLabel(p, "variables named in neither config") + " " +
               envDenialName(o) + " -> " + envDenialName(n);
    }
    if (!loosened.empty())
        violations.push_back(fmt::format("capabilities.env_vars ({} lists): {} (loosened)", what, loosened));
    if (!tightened.empty())
        notices.push_back(fmt::format("capabilities.env_vars ({} lists): {} (tightened)", what, tightened));
}

// env_vars subprocess scrub (subprocess_scrub_mode + the three subprocess
// lists), via envScrubListsFrom()/subprocessListsScrub() -- what
// buildChildEnvironment() applies. Probes: every listed name, the essential
// names allowlist mode always passes, each blocked prefix followed by '=', and
// the unlisted name. Complete: a name scrubbed only through prefix P behaves as
// P + "=" under any new prefix list (a new prefix matching one matches the
// other, since no prefix contains '='), and a name outside every list and
// prefix behaves as the unlisted probe.
void ratchetSubprocessScrub(const EnvVarsCapability& o, const EnvVarsCapability& n,
                            std::vector<std::string>& violations,
                            std::vector<std::string>& notices) {
    using naab::runtime::envScrubListsFrom;
    using naab::runtime::subprocessListsScrub;
    const auto op = envScrubListsFrom(o.subprocess_scrub_mode, o.blocked_subprocess_prefixes,
                                      o.blocked_subprocess_vars, o.allowed_subprocess_vars);
    const auto np = envScrubListsFrom(n.subprocess_scrub_mode, n.blocked_subprocess_prefixes,
                                      n.blocked_subprocess_vars, n.allowed_subprocess_vars);
    std::vector<std::string> probes;
    auto add = [&](const std::string& s) {
        if (std::find(probes.begin(), probes.end(), s) == probes.end()) probes.push_back(s);
    };
    for (const auto* l : {&o.blocked_subprocess_vars, &n.blocked_subprocess_vars,
                          &o.allowed_subprocess_vars, &n.allowed_subprocess_vars})
        for (const auto& v : *l) add(v);
    for (const auto& v : naab::runtime::essentialChildEnvVars()) add(v);
    for (const auto* l : {&o.blocked_subprocess_prefixes, &n.blocked_subprocess_prefixes})
        for (const auto& p : *l) add(p + kUnlistedEnvVar);
    add(kUnlistedEnvVar);

    auto label = [](const std::string& p) -> std::string {
        if (p == kUnlistedEnvVar) return "variables named in neither config";
        if (p.size() > 1 && p.back() == '=') return "'" + p.substr(0, p.size() - 1) + "*'";
        return "'" + p + "'";
    };
    std::string loosened, tightened;
    for (const auto& p : probes) {
        const bool os = subprocessListsScrub(op, p), ns = subprocessListsScrub(np, p);
        if (os == ns) continue;
        std::string& out = os ? loosened : tightened;
        if (!out.empty()) out += ", ";
        out += label(p);
    }
    if (!loosened.empty())
        violations.push_back(fmt::format(
            "capabilities.env_vars subprocess scrub: {} now passed to child processes (loosened)", loosened));
    if (!tightened.empty())
        notices.push_back(fmt::format(
            "capabilities.env_vars subprocess scrub: {} now withheld from child processes (tightened)", tightened));
}

// An allow/block pair of RUNTIME language names, decided by the two matchers
// every language gate uses (languageListBlocks / languageListAdmits). Probes:
// every runtime in the language table, every listed name, and one unknown
// name. A runtime outside the table and the lists is decided as the unknown
// probe is.
template <class List>
void ratchetLanguageLists(const List& old_allowed, const List& old_blocked,
                          const List& new_allowed, const List& new_blocked,
                          const std::string& what,
                          std::vector<std::string>& violations,
                          std::vector<std::string>& notices) {
    auto denied = [](const List& allowed, const List& blocked, const std::string& rt) {
        return naab::lang::languageListBlocks(blocked, rt) ||
               (!allowed.empty() && !naab::lang::languageListAdmits(allowed, rt));
    };
    std::vector<std::string> probes;
    auto add = [&](const std::string& s) {
        if (std::find(probes.begin(), probes.end(), s) == probes.end()) probes.push_back(s);
    };
    for (const auto& d : naab::lang::allLanguages()) {
        add(d.canonical);
        for (const auto& v : d.runtime_variants) add(v);
    }
    for (const auto* l : {&old_allowed, &old_blocked, &new_allowed, &new_blocked})
        for (const auto& v : *l) add(v);
    add(kUnlistedOther);

    std::string loosened, tightened;
    for (const auto& p : probes) {
        const bool od = denied(old_allowed, old_blocked, p);
        const bool nd = denied(new_allowed, new_blocked, p);
        if (od == nd) continue;
        std::string& out = od ? loosened : tightened;
        if (!out.empty()) out += ", ";
        out += probeLabel(p, "languages named in neither config");
    }
    if (!loosened.empty())
        violations.push_back(fmt::format("{}: {} now permitted (loosened)", what, loosened));
    if (!tightened.empty())
        notices.push_back(fmt::format("{}: {} now refused (tightened)", what, tightened));
}

// allowed_paths / blocked_paths, via decidePathAccess() and the engine's own
// entry resolver. Probes: every resolved entry, plus one path no entry
// matches. Complete: a path's verdict depends only on which entries prefix-
// match it, and the longest entry that matches it is matched by exactly the
// same entries (pathPrefixMatch respects '/' boundaries).
void ratchetPathLists(const std::vector<std::string>& old_allowed,
                      const std::vector<std::string>& old_blocked,
                      const std::vector<std::string>& new_allowed,
                      const std::vector<std::string>& new_blocked,
                      PathPrecedence precedence,
                      const std::function<std::string(const std::string&)>& resolve,
                      const std::string& what,
                      std::vector<std::string>& violations,
                      std::vector<std::string>& notices) {
    std::vector<std::pair<std::string, std::string>> probes;  // resolved, as written
    auto add = [&](const std::string& entry) {
        if (entry.empty()) return;  // an empty entry matches nothing
        const std::string r = resolve(entry);
        for (const auto& p : probes) if (p.first == r) return;
        probes.emplace_back(r, entry);
    };
    for (const auto* l : {&old_allowed, &old_blocked, &new_allowed, &new_blocked})
        for (const auto& e : *l) add(e);
    probes.emplace_back(kUnlistedOther, kUnlistedOther);

    std::string loosened, tightened;
    for (const auto& [resolved, written] : probes) {
        const bool od = decidePathAccess(resolved, old_allowed, old_blocked, precedence, resolve).result !=
                        PathVerdict::Result::Allow;
        const bool nd = decidePathAccess(resolved, new_allowed, new_blocked, precedence, resolve).result !=
                        PathVerdict::Result::Allow;
        if (od == nd) continue;
        std::string& out = od ? loosened : tightened;
        if (!out.empty()) out += ", ";
        out += probeLabel(written, "paths matched by no entry");
    }
    if (!loosened.empty())
        violations.push_back(fmt::format("{}: {} now accessible (loosened)", what, loosened));
    if (!tightened.empty())
        notices.push_back(fmt::format("{}: {} now refused (tightened)", what, tightened));
}

// shell.blocked_commands matches a whole command (blockedCommandMatches(), in
// naab/literal_entry_match.h; A331 -- a plain substring before), in a shell
// block and in process.run. An old entry stays covered when some new entry
// refuses every command the old one refuses. That is probed on the old entry's
// own text with a stand-in on each side for the character the old entry's own
// bounds allow there, each kind of character once (the start or end of the
// text, whitespace, a shell delimiter, a `.`, a letter), and the new entry must
// match under every combination: a new entry that relied on one particular
// neighbour, or on a neighbour the old bounds do not promise, covers nothing.
// An empty entry is treated as covering only itself, as before: the two
// routes disagree about it (the block check refuses every shell block,
// process.run skips it), and this keeps the stricter reading of both.
namespace {
bool commandEntryCovers(const std::string& old_entry, const std::string& new_entry) {
    if (old_entry.empty() || new_entry.empty()) return old_entry.empty() && new_entry.empty();
    auto nameChar = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    // What may stand before the old entry when it matches: the start of the
    // text or a non-name character after a name-like start; anything otherwise.
    const std::vector<std::string> before = nameChar(old_entry.front())
        ? std::vector<std::string>{"", " ", ";", "."}
        : std::vector<std::string>{"", " ", ";", ".", "x"};
    // After it: whitespace, a delimiter or the end for an entry with a space;
    // any non-name character after a name-like end; anything otherwise.
    std::vector<std::string> after;
    if (old_entry.find(' ') != std::string::npos) after = {"", " ", ";"};
    else if (nameChar(old_entry.back())) after = {"", " ", ";", "."};
    else after = {"", " ", ";", ".", "x"};
    for (const auto& b : before)
        for (const auto& a : after)
            if (!naab::governance::blockedCommandMatches(b + old_entry + a, new_entry)) return false;
    return true;
}
}  // namespace

void ratchetBlockedCommands(const std::vector<std::string>& old_list,
                            const std::vector<std::string>& new_list,
                            std::vector<std::string>& violations,
                            std::vector<std::string>& notices) {
    auto covered = [](const std::string& e, const std::vector<std::string>& by) {
        for (const auto& n : by)
            if (commandEntryCovers(e, n)) return true;
        return false;
    };
    std::string loosened, tightened;
    for (const auto& e : old_list) {
        if (covered(e, new_list)) continue;
        if (!loosened.empty()) loosened += ", ";
        loosened += "'" + e + "'";
    }
    for (const auto& e : new_list) {
        if (covered(e, old_list)) continue;
        if (!tightened.empty()) tightened += ", ";
        tightened += "'" + e + "'";
    }
    if (!loosened.empty())
        violations.push_back(fmt::format(
            "capabilities.shell.blocked_commands: {} no longer blocked (loosened)", loosened));
    if (!tightened.empty())
        notices.push_back(fmt::format(
            "capabilities.shell.blocked_commands: {} added (tightened)", tightened));
}

// network.allowed_hosts / blocked_hosts. Compared entry by entry (host names
// ASCII case-insensitive): a removed block or an added allow is a loosening,
// as is dropping the allowlist altogether. Conservative -- narrowing a block
// to a parent domain reads as a removal. Note these lists reach the sandbox
// only at startup (syncGovernanceToSandbox in main.cpp); the reload does not
// refresh the sandbox's copy, so a reload changes them in neither direction at
// runtime. Ratcheted so the installed rules never claim a looser policy than
// the one that loaded.
void ratchetHostLists(const NetworkCapability& o, const NetworkCapability& n,
                      std::vector<std::string>& violations,
                      std::vector<std::string>& notices) {
    auto in = [](const std::string& h, const std::vector<std::string>& l) {
        for (const auto& x : l) if (envNameEquals(h, x)) return true;
        return false;
    };
    for (const auto& h : o.blocked_hosts)
        if (!in(h, n.blocked_hosts))
            violations.push_back(fmt::format("capabilities.network.blocked_hosts: '{}' removed (loosened)", h));
    for (const auto& h : n.blocked_hosts)
        if (!in(h, o.blocked_hosts))
            notices.push_back(fmt::format("capabilities.network.blocked_hosts: '{}' added (tightened)", h));
    if (!o.allowed_hosts.empty() && n.allowed_hosts.empty()) {
        violations.push_back("capabilities.network.allowed_hosts: removed (loosened — every host now allowed)");
    } else if (o.allowed_hosts.empty() && !n.allowed_hosts.empty()) {
        notices.push_back("capabilities.network.allowed_hosts: added (tightened)");
    } else {
        for (const auto& h : n.allowed_hosts)
            if (!in(h, o.allowed_hosts))
                violations.push_back(fmt::format("capabilities.network.allowed_hosts: '{}' added (loosened)", h));
        for (const auto& h : o.allowed_hosts)
            if (!in(h, n.allowed_hosts))
                notices.push_back(fmt::format("capabilities.network.allowed_hosts: '{}' removed (tightened)", h));
    }
}

}  // namespace

static void checkCapabilityListRatchet(
    const GovernanceRules& old_r,
    const GovernanceRules& new_r,
    const std::function<std::string(const std::string&)>& resolve_path,
    std::vector<std::string>& violations,
    std::vector<std::string>& notices)
{
    const auto& oe = old_r.capabilities.env_vars;
    const auto& ne = new_r.capabilities.env_vars;
    // A master switch going false -> true is reported on its own line by the
    // caller; with the switch off on either side the lists decide nothing for
    // env.get(), which refuses every name.
    if (oe.read && ne.read)
        ratchetEnvLists(oe.blocked_read, oe.allowed_read, ne.blocked_read, ne.allowed_read,
                        "read", violations, notices);
    // ...but blocked_read is also withheld from every child process the program
    // starts (currentEnvScrubPolicy(), in enforce mode), whatever the switch
    // says. The comment above read "the lists decide nothing", so with
    // `read: false` a reload could drop a name from blocked_read and every
    // later child received it (A96, found by tests/property/ratchet_property.cpp).
    // With the switch on both sides the comparison above already covers it: only
    // blocked_read yields Blocked, so a name a child stops being denied is a
    // Blocked -> weaker change there too.
    else
        ratchetEnvLists(oe.blocked_read, {}, ne.blocked_read, {},
                        "child-process read", violations, notices);
    if (oe.write && ne.write)
        ratchetEnvLists(oe.blocked_write, oe.allowed_write, ne.blocked_write, ne.allowed_write,
                        "write", violations, notices);
    ratchetSubprocessScrub(oe, ne, violations, notices);

    ratchetPathLists(old_r.capabilities.filesystem.allowed_paths,
                     old_r.capabilities.filesystem.blocked_paths,
                     new_r.capabilities.filesystem.allowed_paths,
                     new_r.capabilities.filesystem.blocked_paths,
                     PathPrecedence::LongestPrefixWins, resolve_path,
                     "capabilities.filesystem paths", violations, notices);

    ratchetBlockedCommands(old_r.capabilities.shell.blocked_commands,
                           new_r.capabilities.shell.blocked_commands, violations, notices);

    // checkLanguageAllowed() reads the flat sets, which carry what
    // languages.allowed / languages.blocked parsed to.
    ratchetLanguageLists(old_r.allowed_languages, old_r.blocked_languages,
                         new_r.allowed_languages, new_r.blocked_languages,
                         "languages", violations, notices);
    ratchetLanguageLists(old_r.codegen.allowed_languages, old_r.codegen.blocked_languages,
                         new_r.codegen.allowed_languages, new_r.codegen.blocked_languages,
                         "codegen languages", violations, notices);

    ratchetHostLists(old_r.capabilities.network, new_r.capabilities.network, violations, notices);

    // Per-agent overlays, for agents present in both configs (an added agent
    // is a violation and a removed one is reported by the agent ratchet).
    for (const auto& na : new_r.agents) {
        const AgentConfig* oa = nullptr;
        for (const auto& a : old_r.agents) if (a.name == na.name) { oa = &a; break; }
        if (!oa) continue;
        ratchetPathLists(oa->allowed_paths, oa->blocked_paths, na.allowed_paths, na.blocked_paths,
                         PathPrecedence::DenyWins, resolve_path,
                         fmt::format("agent.{} paths", na.name), violations, notices);
        ratchetLanguageLists(oa->allowed_languages, oa->blocked_languages,
                             na.allowed_languages, na.blocked_languages,
                             fmt::format("agent.{} languages", na.name), violations, notices);
    }
}

// ----------------------------------------------------------------------------
// Detection lists in the reload ratchet: taint configuration, the PII
// allowlist, and the import blocklists.
//
// Same gap as the capability lists above, one layer in: every list here is read
// live by its check (checkTaintedSink / isTaintSource / isSanitizer, checkPii,
// checkDebugArtifacts, checkHardcodedUrls / Ips, checkImports), and the ratchet
// compared none of them -- for taint only `enabled` was ratcheted, so a signed
// reload could drop a sink, add a sanitizer or lower taint_tracking.level from
// hard to advisory. Each comparison follows its check's matcher:
//   - taint sources / sinks / sanitizers match by PREFIX (also after a module
//     dot), so an entry stays covered by any entry that is a prefix of it;
//   - no_pii.allowlist_patterns exempts a finding CONTAINING an entry, so a new
//     entry is harmless when an old entry is a substring of it;
//   - import blocklists are regex fragments spliced into per-language patterns,
//     compared entry by entry (sound -- any entry matching blocks -- and
//     conservative).
// Not here, because a reload cannot loosen what nothing consults (screened by
// grep for every reader and every parse):
//   - parsed, read by no check: code_quality.no_secrets.allowlist (observed:
//     listing the exact secret still blocks), restrictions.dangerous_calls
//     allowlist. (blocklist_extra and the import `mode` / `allowed` keys were
//     here until they were wired (A175): blocklist_extra is a declared
//     `order superset`, the import allowlists are compared below.)
//   - read by a check, never parsed (loadSimpleCheck takes only level and
//     patterns, so they are always empty): no_debug_artifacts.allowlist,
//     no_hardcoded_urls.allowlist, no_hardcoded_ips.allowlist;
//   - neither: shell_injection.allowlist, no_sql_injection.allowlist.
// tests/governance_v4/ratchet_classification.txt records the parsed ones.
// ----------------------------------------------------------------------------
namespace {

// Entries of `from` that no entry of `by` covers, under `covers(entry, by_entry)`.
template <class Covers>
std::string uncovered(const std::vector<std::string>& from,
                      const std::vector<std::string>& by, Covers covers) {
    std::string out;
    for (const auto& e : from) {
        bool c = false;
        for (const auto& b : by) if (covers(e, b)) { c = true; break; }
        if (c) continue;
        if (!out.empty()) out += ", ";
        out += "'" + e + "'";
    }
    return out;
}

bool prefixCovers(const std::string& e, const std::string& by) {
    return e.size() >= by.size() && e.compare(0, by.size(), by) == 0;
}
bool substringCovers(const std::string& e, const std::string& by) {
    return e.find(by) != std::string::npos;
}
bool exactCovers(const std::string& e, const std::string& by) { return e == by; }

// A list whose REMOVED entries loosen (taint sources/sinks, blocklists).
template <class Covers>
void ratchetDenyList(const std::vector<std::string>& o, const std::vector<std::string>& n,
                     Covers covers, const std::string& what, const char* effect,
                     std::vector<std::string>& violations, std::vector<std::string>& notices) {
    const std::string lost = uncovered(o, n, covers);
    if (!lost.empty())
        violations.push_back(fmt::format("{}: {} {} (loosened)", what, lost, effect));
    const std::string gained = uncovered(n, o, covers);
    if (!gained.empty())
        notices.push_back(fmt::format("{}: {} added (tightened)", what, gained));
}

// A list whose ADDED entries loosen (sanitizers, allowlists).
template <class Covers>
void ratchetAllowList(const std::vector<std::string>& o, const std::vector<std::string>& n,
                      Covers covers, const std::string& what,
                      std::vector<std::string>& violations, std::vector<std::string>& notices) {
    const std::string gained = uncovered(n, o, covers);
    if (!gained.empty())
        violations.push_back(fmt::format("{}: {} added (loosened)", what, gained));
    const std::string lost = uncovered(o, n, covers);
    if (!lost.empty())
        notices.push_back(fmt::format("{}: {} removed (tightened)", what, lost));
}

}  // namespace

static void checkDetectionListRatchet(
    const GovernanceRules& old_r,
    const GovernanceRules& new_r,
    std::vector<std::string>& violations,
    std::vector<std::string>& notices)
{
    // Taint lists are reported WITHOUT their key paths or entries. A rejected
    // reload's message reaches stderr, which the program can read, and naming
    // the sanitizer / source / sink lists is the hint the error-message leak
    // suite exists to keep out of output (which functions sanitize, which
    // sinks are watched). The operator wrote the config and can diff it.
    const auto& ot = old_r.taint_tracking;
    const auto& nt = new_r.taint_tracking;
    auto taintChange = [&](const std::vector<std::string>& o, const std::vector<std::string>& n,
                           bool removal_loosens, const char* list, const char* loosened) {
        const std::string lost = uncovered(o, n, prefixCovers);
        const std::string gained = uncovered(n, o, prefixCovers);
        const std::string& loose = removal_loosens ? lost : gained;
        const std::string& tight = removal_loosens ? gained : lost;
        if (!loose.empty())
            violations.push_back(fmt::format("taint tracking: {} {} (loosened)", list, loosened));
        if (!tight.empty())
            notices.push_back(fmt::format("taint tracking: {} changed (tightened)", list));
    };
    taintChange(ot.sources, nt.sources, true, "source list", "narrowed");
    taintChange(ot.sinks, nt.sinks, true, "sink list", "narrowed");
    taintChange(ot.sanitizers, nt.sanitizers, false, "sanitizer list", "widened");

    const auto& oq = old_r.code_quality;
    const auto& nq = new_r.code_quality;
    ratchetAllowList(oq.no_pii.allowlist_patterns, nq.no_pii.allowlist_patterns, substringCovers,
                     "code_quality.no_pii.allowlist_patterns", violations, notices);

    // Import blocklists: restrictions.imports.blocked (per language, plus
    // "any") and languages.per_language.<lang>.imports.blocked / banned_imports.
    // A language missing on the new side has lost every entry.
    static const std::vector<std::string> kNone;
    auto langList = [](const auto& map, const std::string& lang) -> const std::vector<std::string>& {
        auto it = map.find(lang);
        return it == map.end() ? kNone : it->second;
    };
    for (const auto& [lang, list] : old_r.restrictions.imports.blocked)
        ratchetDenyList(list, langList(new_r.restrictions.imports.blocked, lang), exactCovers,
                        fmt::format("restrictions.imports.blocked.{}", lang), "no longer blocked",
                        violations, notices);
    for (const auto& [lang, list] : new_r.restrictions.imports.blocked)
        if (!old_r.restrictions.imports.blocked.count(lang))
            ratchetDenyList(kNone, list, exactCovers,
                            fmt::format("restrictions.imports.blocked.{}", lang),
                            "no longer blocked", violations, notices);
    for (const auto& [lang, ol] : old_r.languages.per_language) {
        auto it = new_r.languages.per_language.find(lang);
        const auto& nb = it == new_r.languages.per_language.end() ? kNone : it->second.imports.blocked;
        const auto& nbi = it == new_r.languages.per_language.end() ? kNone : it->second.banned_imports;
        ratchetDenyList(ol.imports.blocked, nb, exactCovers,
                        fmt::format("languages.per_language.{}.imports.blocked", lang), "no longer blocked",
                        violations, notices);
        ratchetDenyList(ol.banned_imports, nbi, exactCovers,
                        fmt::format("languages.per_language.{}.banned_imports", lang), "no longer blocked",
                        violations, notices);
    }

    // Import allowlists (naab/import_allowlist.h): restrictions.imports in mode
    // "allowlist" (at restrictions.imports.level) and
    // languages.per_language.<lang>.imports in mode "allowlist" (at HARD). Read
    // by checkImports() since A175's wiring; before it nothing consulted them,
    // so nothing here compared them. Judged by what each side REFUSES, name by
    // name, not by entries: switching a project from the blocklist to an
    // allowlist is a tightening an entry diff would refuse. Every list that
    // applies to a language must admit a name (they intersect), so a name is
    // refused as strictly as the strictest list that does not admit it. The
    // names probed are every entry of either side plus one no entry admits:
    // two names nested under the same entries get the same verdict from every
    // list, and the longest of those entries is itself such a name, so the
    // probe set is complete. A computed import is refused on any side that has
    // a list, so it loosens exactly when a language loses its last list, which
    // the unlisted name already shows.
    struct AllowList { const std::vector<std::string>* names; EnforcementLevel level; };
    auto allowLists = [](const GovernanceRules& r) {
        std::map<std::string, std::vector<AllowList>> out;
        const auto& ri = r.restrictions.imports;
        if (ri.enabled && ri.mode == "allowlist")
            for (const auto& [lang, names] : ri.allowed)
                out[naab::lang::canonicalLanguage(lang)].push_back({&names, ri.level});
        for (const auto& [lang, lc] : r.languages.per_language)
            if (lc.imports.mode == "allowlist")
                out[naab::lang::canonicalLanguage(lang)].push_back({&lc.imports.allowed,
                                                                    EnforcementLevel::HARD});
        return out;
    };
    // {refused without override, refused with override, reported at all}
    auto verdict = [](const std::vector<AllowList>& lists, const std::string& name, char sep) {
        std::array<int, 3> v{0, 0, 0};
        for (const auto& l : lists) {
            if (governance::importAdmitted(name, *l.names, sep)) continue;
            v[0] = std::max(v[0], levelRefusal(l.level, false));
            v[1] = std::max(v[1], levelRefusal(l.level, true));
            v[2] = 1;
        }
        return v;
    };
    const auto old_lists = allowLists(old_r);
    const auto new_lists = allowLists(new_r);
    static const std::vector<AllowList> kNoLists;
    std::set<std::string> langs;
    for (const auto& [l, _] : old_lists) langs.insert(l);
    for (const auto& [l, _] : new_lists) langs.insert(l);
    for (const auto& lang : langs) {
        auto oi = old_lists.find(lang);
        auto ni = new_lists.find(lang);
        const auto& ol = oi == old_lists.end() ? kNoLists : oi->second;
        const auto& nl = ni == new_lists.end() ? kNoLists : ni->second;
        const char sep = governance::importNameSeparator(lang);
        std::set<std::string> probes{std::string("\x01" "unlisted")};
        for (const auto* side : {&ol, &nl})
            for (const auto& l : *side)
                for (const auto& e : *l.names) if (!e.empty()) probes.insert(e);
        std::string loosened, tightened;
        for (const auto& name : probes) {
            const auto vo = verdict(ol, name, sep);
            const auto vn = verdict(nl, name, sep);
            const std::string shown = name[0] == '\x01' ? std::string("an unlisted module")
                                                        : "'" + name + "'";
            bool looser = false, tighter = false;
            for (int k = 0; k < 3; ++k) {
                if (vn[k] < vo[k]) looser = true;
                if (vn[k] > vo[k]) tighter = true;
            }
            if (looser) loosened += (loosened.empty() ? "" : ", ") + shown;
            else if (tighter) tightened += (tightened.empty() ? "" : ", ") + shown;
        }
        if (!loosened.empty())
            violations.push_back(fmt::format("import allowlist ({}): {} refused less (loosened)",
                                             lang, loosened));
        if (!tightened.empty())
            notices.push_back(fmt::format("import allowlist ({}): {} refused more (tightened)",
                                          lang, tightened));
    }
}

// The evidence the engine records about the run: where it goes, what is
// recorded, what is filtered out, and the key that seals it. A signed reload
// could move or switch off any of it (A33(a), measured before this: telemetry
// disabled, its output file moved, audit.level set to "none" and a log_events
// flag cleared were all accepted, and the evidence after the reload went
// missing or to another file). The evidence switches 356f34c9 ratchets
// (tamper_evidence, decision_snapshots, transcript.enabled) are compared in
// checkRatchetViolation(); this covers the rest.
//
// Judged by what is RECORDED, through the writers' own predicates, not by
// entries: "tele.jsonl" -> "./tele.jsonl" is the same file, audit "basic" ->
// "full" logs the same events (only "none" is read, governance_reports.cpp),
// and clearing log_events.polyglot_executed while polyglot_timing stays on
// still logs every polyglot run. Messages name the key and the direction only:
// a rejected reload is printed where the program can read it, and a path, URL
// or credential variable name is not the program's business.
static void checkEvidenceRatchet(
    const GovernanceRules& old_r,
    const GovernanceRules& new_r,
    std::vector<std::string>& violations,
    std::vector<std::string>& notices)
{
    // The file a writer opens: relative to the process directory, as fopen
    // resolves it.
    auto fileKey = [](const std::string& p) {
        std::error_code ec;
        auto abs = std::filesystem::absolute(p, ec);
        return ec ? p : abs.lexically_normal().string();
    };
    // A destination that stays on but points at another file: the run's
    // record would be split, or sent where nobody collects it.
    auto moved = [&](const std::string& old_path, const std::string& new_path, const char* key) {
        if (fileKey(old_path) != fileKey(new_path))
            violations.push_back(fmt::format(
                "{}: evidence moved to another file mid-run (loosened -- the run's record would be split)", key));
    };
    auto flag = [&](bool old_on, bool new_on, const char* key) {
        if (old_on && !new_on)
            violations.push_back(fmt::format("{}: true -> false (loosened)", key));
        else if (!old_on && new_on)
            notices.push_back(fmt::format("{}: false -> true (tightened)", key));
    };

    // --- Telemetry (writeTelemetry / writeAgentTelemetry gate on both) ---
    const auto& ot = old_r.telemetry_output;
    const auto& nt = new_r.telemetry_output;
    const bool ot_on = ot.enabled && !ot.output_file.empty();
    const bool nt_on = nt.enabled && !nt.output_file.empty();
    if (ot_on && !nt.enabled)
        violations.push_back("telemetry.enabled: true -> false (loosened)");
    else if (ot_on && !nt_on)
        violations.push_back("telemetry.output_file: removed (loosened -- telemetry no longer recorded)");
    else if (ot_on && nt_on)
        moved(ot.output_file, nt.output_file, "telemetry.output_file");
    else if (!ot_on && nt_on)
        notices.push_back("telemetry: now recorded (tightened)");
    // deduplicate_checks collapses repeated check rows: turning it on records less.
    if (!ot.deduplicate_checks && nt.deduplicate_checks)
        violations.push_back("telemetry.deduplicate_checks: false -> true (loosened -- fewer rows recorded)");
    else if (ot.deduplicate_checks && !nt.deduplicate_checks)
        notices.push_back("telemetry.deduplicate_checks: true -> false (tightened)");
    // The chain's key: a different key mid-run leaves one file under two keys.
    // Compared as configured (the variable's name, or the literal key when no
    // variable is named); a change of the variable's VALUE is A33(b).
    auto keyRef = [](const std::string& env_name, const std::string& literal) {
        return env_name.empty() ? "literal:" + literal : "env:" + env_name;
    };
    if (ot.tamper_evidence.enabled && nt.tamper_evidence.enabled &&
        keyRef(ot.tamper_evidence.hmac_key_env, ot.tamper_evidence.hmac_key) !=
            keyRef(nt.tamper_evidence.hmac_key_env, nt.tamper_evidence.hmac_key))
        violations.push_back("telemetry.tamper_evidence.hmac_key: the chain's key changed mid-run (loosened)");

    // --- Off-site forwarding (the reload restarts or stops the forwarder) ---
    const bool of_on = !ot.webhook_url.empty();
    const bool nf_on = !nt.webhook_url.empty();
    if (of_on && !nf_on)
        violations.push_back("telemetry.webhook_url: forwarding stopped mid-run (loosened)");
    else if (of_on && nf_on && ot.webhook_url != nt.webhook_url)
        violations.push_back("telemetry.webhook_url: forwarding redirected mid-run (loosened)");
    else if (!of_on && nf_on)
        notices.push_back("telemetry.webhook_url: forwarding started (tightened)");
    if (of_on && nf_on) {
        if (keyRef(ot.webhook_auth_env, ot.webhook_auth_header) !=
            keyRef(nt.webhook_auth_env, nt.webhook_auth_header))
            violations.push_back("telemetry.webhook_auth_header: the forwarder's credential changed mid-run "
                                 "(loosened -- events the collector rejects are dropped)");
        // Each of these, lowered, drops more events (telemetry_forwarder.cpp):
        // fewer retries, a shorter request timeout, a shorter final drain. A
        // buffer_max of 0 is unbounded.
        auto lowered = [&](int o, int n, const char* key) {
            if (n < o)
                violations.push_back(fmt::format("{}: {} -> {} (loosened -- more events dropped)", key, o, n));
            else if (n > o)
                notices.push_back(fmt::format("{}: {} -> {} (tightened)", key, o, n));
        };
        lowered(ot.forward_retry_count, nt.forward_retry_count, "telemetry.forward_retry_count");
        lowered(ot.forward_timeout_ms, nt.forward_timeout_ms, "telemetry.forward_timeout_ms");
        lowered(ot.forward_shutdown_drain_ms, nt.forward_shutdown_drain_ms, "telemetry.forward_shutdown_drain_ms");
        const long ob = ot.forward_buffer_max <= 0 ? -1 : ot.forward_buffer_max;  // -1 = unbounded
        const long nb = nt.forward_buffer_max <= 0 ? -1 : nt.forward_buffer_max;
        if (ob != nb && (ob == -1 || (nb != -1 && nb < ob)))
            violations.push_back("telemetry.forward_buffer_max: lowered (loosened -- more events dropped)");
        else if (ob != nb)
            notices.push_back("telemetry.forward_buffer_max: raised (tightened)");
    }

    // --- Agent transcript ---
    const auto& otr = old_r.transcript;
    const auto& ntr = new_r.transcript;
    // transcript.enabled is compared in checkRatchetViolation(); here, an
    // enabled transcript losing or moving its file.
    if (otr.enabled && ntr.enabled && !otr.output_file.empty()) {
        if (ntr.output_file.empty())
            violations.push_back("telemetry.transcript.output_file: removed (loosened -- transcript no longer recorded)");
        else
            moved(otr.output_file, ntr.output_file, "telemetry.transcript.output_file");
    }
    // The agents filter, by who is recorded: every name either list or either
    // agents block mentions, plus one neither does (what an empty list
    // records). Complete: the predicate depends only on membership.
    if (otr.enabled && !otr.output_file.empty() && ntr.enabled && !ntr.output_file.empty()) {
        std::set<std::string> probe = {std::string("\x01" "unlisted")};
        for (const auto& a : otr.agents) probe.insert(a);
        for (const auto& a : ntr.agents) probe.insert(a);
        for (const auto& a : old_r.agents) probe.insert(a.name);
        for (const auto& a : new_r.agents) probe.insert(a.name);
        bool narrowed = false, widened = false;
        for (const auto& name : probe) {
            const bool was = transcriptRecordsAgent(otr, name), is = transcriptRecordsAgent(ntr, name);
            if (was && !is) narrowed = true;
            if (!was && is) widened = true;
        }
        if (narrowed)
            violations.push_back("telemetry.transcript.agents: fewer agents recorded (loosened)");
        else if (widened)
            notices.push_back("telemetry.transcript.agents: more agents recorded (tightened)");
    }

    // --- Audit trail (logAuditEvent returns early only on "none") ---
    const auto& oa = old_r.audit;
    const auto& na = new_r.audit;
    const bool oa_on = oa.level != "none";
    const bool na_on = na.level != "none";
    auto auditFile = [](const std::string& p) { return p.empty() ? std::string(".governance-audit.jsonl") : p; };
    if (oa_on && !na_on)
        violations.push_back("audit.level: -> none (loosened -- the audit trail stops)");
    else if (!oa_on && na_on)
        notices.push_back("audit.level: none -> recording (tightened)");
    if (oa_on && na_on) {
        moved(auditFile(oa.output_file), auditFile(na.output_file), "audit.output_file");
        const auto& ol = oa.log_events;
        const auto& nl = na.log_events;
        // logPolyglotExecution: logged when either flag is on; timing when
        // polyglot_timing is.
        flag(ol.polyglot_executed || ol.polyglot_timing, nl.polyglot_executed || nl.polyglot_timing,
             "audit.log_events.polyglot_executed");
        flag(ol.polyglot_timing, nl.polyglot_timing, "audit.log_events.polyglot_timing");
        flag(ol.taint_decisions, nl.taint_decisions, "audit.log_events.taint_decisions");
        flag(ol.contract_checks, nl.contract_checks, "audit.log_events.contract_checks");
        if (oa.tamper_evidence.enabled && na.tamper_evidence.enabled &&
            keyRef(oa.tamper_evidence.hmac_key_env, oa.tamper_evidence.hmac_key) !=
                keyRef(na.tamper_evidence.hmac_key_env, na.tamper_evidence.hmac_key))
            violations.push_back("audit.tamper_evidence.hmac_key: the chain's key changed mid-run (loosened)");
    }

    // --- Attestations (emitAttestation / the refusal attestation) ---
    const auto& op = oa.provenance;
    const auto& np = na.provenance;
    const bool op_rec = op.enabled && op.record_attestations;
    const bool np_rec = np.enabled && np.record_attestations;
    if (op_rec && !np_rec)
        violations.push_back("audit.provenance.record_attestations: attestations no longer recorded (loosened)");
    else if (!op_rec && np_rec)
        notices.push_back("audit.provenance.record_attestations: attestations now recorded (tightened)");
    if (op_rec && np_rec) {
        const bool op_sign = op.sign_records && !op.signing_key.empty();
        const bool np_sign = np.sign_records && !np.signing_key.empty();
        if (op_sign && !np_sign)
            violations.push_back("audit.provenance.sign_records: attestations no longer signed (loosened)");
        else if (!op_sign && np_sign)
            notices.push_back("audit.provenance.sign_records: attestations now signed (tightened)");
        else if (op_sign && np_sign &&
                 keyRef(op.signing_key_env, op.signing_key) != keyRef(np.signing_key_env, np.signing_key))
            violations.push_back("audit.provenance.signing_key: the signing key changed mid-run (loosened)");
    }

    // --- End-of-run reports (writeReports reads these live) ---
    auto report = [&](const std::string& o, const std::string& n, const char* key) {
        if (!o.empty() && n.empty())
            violations.push_back(fmt::format("{}: removed (loosened -- the report is no longer written)", key));
        else if (!o.empty())
            moved(o, n, key);
        else if (!n.empty())
            notices.push_back(fmt::format("{}: added (tightened)", key));
    };
    report(old_r.output.file_output.report_json, new_r.output.file_output.report_json,
           "output.file_output.report_json");
    report(old_r.output.file_output.report_sarif, new_r.output.file_output.report_sarif,
           "output.file_output.report_sarif");
    report(old_r.output.file_output.report_junit, new_r.output.file_output.report_junit,
           "output.file_output.report_junit");
}

// Check that new_r is at least as strict as old_r. Returns true if ratchet OK.
// Populates violations (loosening attempts) and notices (tightening changes).
// `resolve_path` resolves a filesystem policy entry the way the gate does
// (GovernanceEngine::resolvePolicyPath).
static bool checkRatchetViolation(
    const GovernanceRules& old_r,
    const GovernanceRules& new_r,
    const std::function<std::string(const std::string&)>& resolve_path,
    std::vector<std::string>& violations,
    std::vector<std::string>& notices)
{
    // --- A. Numeric limits (lower = stricter, 0 = unlimited) ---
    auto chkLimit = [&](int old_v, int new_v, const char* name) {
        if (old_v > 0 && (new_v == 0 || new_v > old_v)) {
            violations.push_back(fmt::format("{}: {} -> {} (loosened)", name, old_v, new_v));
        } else if (new_v > 0 && (old_v == 0 || new_v < old_v)) {
            notices.push_back(fmt::format("{}: {} -> {} (tightened)", name,
                old_v == 0 ? "unlimited" : std::to_string(old_v), new_v));
        }
    };

    // Timeout limits
    chkLimit(old_r.limits.timeout.global, new_r.limits.timeout.global, "limits.timeout.global");
    chkLimit(old_r.limits.timeout.per_block, new_r.limits.timeout.per_block, "limits.timeout.per_block");
    chkLimit(old_r.limits.timeout.total_polyglot, new_r.limits.timeout.total_polyglot, "limits.timeout.total_polyglot");
    // Memory limits
    chkLimit(old_r.limits.memory.per_block_mb, new_r.limits.memory.per_block_mb, "limits.memory.per_block_mb");
    chkLimit(old_r.limits.memory.total_mb, new_r.limits.memory.total_mb, "limits.memory.total_mb");
    // Execution limits
    chkLimit(old_r.limits.execution.call_depth, new_r.limits.execution.call_depth, "limits.execution.call_depth");
    chkLimit(old_r.limits.execution.loop_iterations, new_r.limits.execution.loop_iterations, "limits.execution.loop_iterations");
    chkLimit(old_r.limits.execution.polyglot_blocks, new_r.limits.execution.polyglot_blocks, "limits.execution.polyglot_blocks");
    chkLimit(old_r.limits.execution.parallel_blocks, new_r.limits.execution.parallel_blocks, "limits.execution.parallel_blocks");
    chkLimit(old_r.limits.execution.total_executions, new_r.limits.execution.total_executions, "limits.execution.total_executions");
    // Data limits
    chkLimit(old_r.limits.data.array_size, new_r.limits.data.array_size, "limits.data.array_size");
    chkLimit(old_r.limits.data.dict_size, new_r.limits.data.dict_size, "limits.data.dict_size");
    chkLimit(old_r.limits.data.string_length, new_r.limits.data.string_length, "limits.data.string_length");
    chkLimit(old_r.limits.data.nesting_depth, new_r.limits.data.nesting_depth, "limits.data.nesting_depth");
    chkLimit(old_r.limits.data.output_size, new_r.limits.data.output_size, "limits.data.output_size");
    chkLimit(old_r.limits.data.input_size, new_r.limits.data.input_size, "limits.data.input_size");
    // Code limits
    chkLimit(old_r.limits.code.max_lines_per_block, new_r.limits.code.max_lines_per_block, "limits.code.max_lines_per_block");
    chkLimit(old_r.limits.code.max_total_polyglot_lines, new_r.limits.code.max_total_polyglot_lines, "limits.code.max_total_polyglot_lines");
    chkLimit(old_r.limits.code.max_nesting_depth, new_r.limits.code.max_nesting_depth, "limits.code.max_nesting_depth");
    // Rate limits
    chkLimit(old_r.limits.rate.max_polyglot_per_second, new_r.limits.rate.max_polyglot_per_second, "limits.rate.max_polyglot_per_second");
    chkLimit(old_r.limits.rate.max_stdlib_calls_per_second, new_r.limits.rate.max_stdlib_calls_per_second, "limits.rate.max_stdlib_calls_per_second");
    chkLimit(old_r.limits.rate.max_file_ops_per_second, new_r.limits.rate.max_file_ops_per_second, "limits.rate.max_file_ops_per_second");

    // --- B. Capabilities (false/disabled = stricter) ---
    auto chkCap = [&](bool old_v, bool new_v, const char* name) {
        if (!old_v && new_v) {
            violations.push_back(fmt::format("{}: disabled -> enabled (loosened)", name));
        } else if (old_v && !new_v) {
            notices.push_back(fmt::format("{}: enabled -> disabled (revoked)", name));
        }
    };

    chkCap(old_r.capabilities.network.enabled, new_r.capabilities.network.enabled, "capabilities.network.enabled");
    chkCap(old_r.capabilities.shell.enabled, new_r.capabilities.shell.enabled, "capabilities.shell.enabled");
    chkCap(old_r.capabilities.filesystem.allow_symlinks, new_r.capabilities.filesystem.allow_symlinks, "capabilities.filesystem.allow_symlinks");
    chkCap(old_r.capabilities.filesystem.allow_hidden_files, new_r.capabilities.filesystem.allow_hidden_files, "capabilities.filesystem.allow_hidden_files");
    chkCap(old_r.capabilities.filesystem.allow_absolute_paths, new_r.capabilities.filesystem.allow_absolute_paths, "capabilities.filesystem.allow_absolute_paths");
    chkCap(old_r.capabilities.shell.allow_pipes, new_r.capabilities.shell.allow_pipes, "capabilities.shell.allow_pipes");
    chkCap(old_r.capabilities.shell.allow_redirects, new_r.capabilities.shell.allow_redirects, "capabilities.shell.allow_redirects");

    // Hardening booleans (true = stricter): true -> false loosens, false -> true tightens.
    auto chkHardening = [&](bool old_v, bool new_v, const char* name) {
        if (old_v && !new_v) {
            violations.push_back(fmt::format("{}: enabled -> disabled (loosened)", name));
        } else if (!old_v && new_v) {
            notices.push_back(fmt::format("{}: disabled -> enabled (tightened)", name));
        }
    };
    chkHardening(old_r.capabilities.filesystem.reject_hardlinks, new_r.capabilities.filesystem.reject_hardlinks, "capabilities.filesystem.reject_hardlinks");
    chkHardening(old_r.capabilities.network.ignore_operator_proxy, new_r.capabilities.network.ignore_operator_proxy, "capabilities.network.ignore_operator_proxy");

    // Filesystem mode: "none" < "read" < "write" (lower = stricter)
    auto fsModeRank = [](const std::string& m) -> int {
        if (m == "none") return 0;
        if (m == "read") return 1;
        // Reached only for "write"/"read_write": normalizeFilesystemMode() refuses
        // every other string at load, so an unrecognized mode can no longer arrive
        // here and be ranked as the most permissive member by default.
        return 2;
    };
    int old_fs = fsModeRank(old_r.capabilities.filesystem.mode);
    int new_fs = fsModeRank(new_r.capabilities.filesystem.mode);
    if (new_fs > old_fs) {
        violations.push_back(fmt::format("capabilities.filesystem.mode: {} -> {} (loosened)",
            old_r.capabilities.filesystem.mode, new_r.capabilities.filesystem.mode));
    } else if (new_fs < old_fs) {
        notices.push_back(fmt::format("capabilities.filesystem.mode: {} -> {} (tightened)",
            old_r.capabilities.filesystem.mode, new_r.capabilities.filesystem.mode));
    }

    // --- C. Enforcement levels (HARD > SOFT > ADVISORY) ---
    // A change loosens when the new level refuses less in a run with an
    // operator override or without one (levelRefusal). levelToInt() alone is
    // not that order: SOFT ranks above DETECT, but an overridden SOFT block
    // lets the action through while DETECT still refuses it, so detect -> soft
    // was accepted and loosened every run that had the override on (A96,
    // found by tests/property/ratchet_property.cpp).
    auto chkLevel = [&](EnforcementLevel old_v, EnforcementLevel new_v, const char* name) {
        int oi = levelToInt(old_v), ni = levelToInt(new_v);
        if (levelLoosens(old_v, new_v)) {
            violations.push_back(fmt::format("{}: {} -> {} ({})", name,
                ratchetLevelStr(old_v), ratchetLevelStr(new_v),
                ni < oi ? "lowered" : "loosened: a soft block can be overridden, detect cannot"));
        } else if (ni > oi) {
            notices.push_back(fmt::format("{}: {} -> {} (elevated)", name,
                ratchetLevelStr(old_v), ratchetLevelStr(new_v)));
        }
    };

    // Restrictions enforcement levels
    chkLevel(old_r.restrictions.dangerous_calls.level, new_r.restrictions.dangerous_calls.level, "restrictions.dangerous_calls.level");
    chkLevel(old_r.restrictions.shell_injection.level, new_r.restrictions.shell_injection.level, "restrictions.shell_injection.level");
    chkLevel(old_r.restrictions.code_injection.level, new_r.restrictions.code_injection.level, "restrictions.code_injection.level");
    chkLevel(old_r.restrictions.privilege_escalation.level, new_r.restrictions.privilege_escalation.level, "restrictions.privilege_escalation.level");
    chkLevel(old_r.restrictions.data_exfiltration.level, new_r.restrictions.data_exfiltration.level, "restrictions.data_exfiltration.level");
    chkLevel(old_r.restrictions.resource_abuse.level, new_r.restrictions.resource_abuse.level, "restrictions.resource_abuse.level");
    // Code quality enforcement levels
    chkLevel(old_r.code_quality.no_secrets.level, new_r.code_quality.no_secrets.level, "code_quality.no_secrets.level");
    chkLevel(old_r.code_quality.no_placeholders.level, new_r.code_quality.no_placeholders.level, "code_quality.no_placeholders.level");
    // no_pii and no_hardcoded_results were never compared: a reload could turn
    // PII scanning off, or drop it to advisory, with no violation.
    chkLevel(old_r.code_quality.no_pii.level, new_r.code_quality.no_pii.level, "code_quality.no_pii.level");
    chkLevel(old_r.code_quality.no_hardcoded_results.level, new_r.code_quality.no_hardcoded_results.level, "code_quality.no_hardcoded_results.level");
    chkLevel(old_r.code_quality.no_oversimplification.level, new_r.code_quality.no_oversimplification.level, "code_quality.no_oversimplification.level");
    chkLevel(old_r.code_quality.no_incomplete_logic.level, new_r.code_quality.no_incomplete_logic.level, "code_quality.no_incomplete_logic.level");
    chkLevel(old_r.code_quality.no_simulation_markers.level, new_r.code_quality.no_simulation_markers.level, "code_quality.no_simulation_markers.level");
    // F4: lowering the function-capability level mid-run (e.g. hard -> advisory)
    // converts blocks into warnings, so it is loosening like any other level.
    chkLevel(old_r.capabilities.functions_level, new_r.capabilities.functions_level, "capabilities.functions.level");
    // The gate has no switch of its own: an unknown level string turns it off,
    // and levelRefusal() ranks off beside advisory, since neither refuses. Off
    // reports nothing either, and removing an advisory restrictions check is
    // refused, so switching this one off is too (X29, the owner's decision of
    // 2026-12-22). A change between levels keeps A96's rule.
    if (new_r.capabilities.functions_level == EnforcementLevel::NONE &&
        old_r.capabilities.functions_level != EnforcementLevel::NONE &&
        !levelLoosens(old_r.capabilities.functions_level, EnforcementLevel::NONE)) {
        violations.push_back(fmt::format("capabilities.functions.level: {} -> off (loosened)",
            ratchetLevelStr(old_r.capabilities.functions_level)));
    }

    // The level a run started by this config, with no --sandbox-level, would
    // have. The level is applied once, at startup, so nothing compared it: a
    // reload to a looser one was accepted and named by neither naab-gov ratchet
    // nor diff (X36, the owner's decision of 2026-12-22). A tighter one is
    // accepted, and says it waits for the next start.
    {
        auto started = [](const GovernanceRules& r) {
            return naab::runlimits::effectiveSandboxLevel("unrestricted", r.sandbox_level_config,
                                                          r.mode == GovernanceMode::ENFORCE);
        };
        const std::string was = started(old_r), now = started(new_r);
        const int wr = naab::runlimits::sandboxLevelRank(was), nr = naab::runlimits::sandboxLevelRank(now);
        if (nr > wr) {
            violations.push_back(fmt::format("security.sandbox_level: {} -> {} (loosened)", was, now));
        } else if (nr < wr) {
            notices.push_back(fmt::format(
                "security.sandbox_level: {} -> {} (tightened; it applies from the next start, "
                "and this run keeps the level it started with)", was, now));
        }
    }

    // --- D. Boolean restrictions (true = stricter) ---
    auto chkRestrict = [&](bool old_v, bool new_v, const char* name) {
        if (old_v && !new_v) {
            violations.push_back(fmt::format("{}: enabled -> disabled (loosened)", name));
        } else if (!old_v && new_v) {
            notices.push_back(fmt::format("{}: disabled -> enabled (tightened)", name));
        }
    };

    chkRestrict(old_r.restrictions.dangerous_calls.enabled, new_r.restrictions.dangerous_calls.enabled, "restrictions.dangerous_calls.enabled");
    chkRestrict(old_r.restrictions.shell_injection.enabled, new_r.restrictions.shell_injection.enabled, "restrictions.shell_injection.enabled");
    chkRestrict(old_r.restrictions.code_injection.enabled, new_r.restrictions.code_injection.enabled, "restrictions.code_injection.enabled");
    chkRestrict(old_r.restrictions.privilege_escalation.enabled, new_r.restrictions.privilege_escalation.enabled, "restrictions.privilege_escalation.enabled");
    chkRestrict(old_r.restrictions.data_exfiltration.enabled, new_r.restrictions.data_exfiltration.enabled, "restrictions.data_exfiltration.enabled");
    chkRestrict(old_r.restrictions.resource_abuse.enabled, new_r.restrictions.resource_abuse.enabled, "restrictions.resource_abuse.enabled");
    chkRestrict(old_r.code_quality.no_secrets.enabled, new_r.code_quality.no_secrets.enabled, "code_quality.no_secrets.enabled");
    // Model output is scanned unless the config says no_secrets: false (Bundle
    // 6), so writing that false over an unset key loosens though both copies
    // of the flag read false before and after.
    if (old_r.scansModelOutputForSecrets() && !new_r.scansModelOutputForSecrets())
        violations.push_back("code_quality.no_secrets: model output scanned -> not scanned (loosened)");
    else if (!old_r.scansModelOutputForSecrets() && new_r.scansModelOutputForSecrets())
        notices.push_back("code_quality.no_secrets: model output not scanned -> scanned (tightened)");
    chkRestrict(old_r.code_quality.no_placeholders.enabled, new_r.code_quality.no_placeholders.enabled, "code_quality.no_placeholders.enabled");
    chkRestrict(old_r.code_quality.no_pii.enabled, new_r.code_quality.no_pii.enabled, "code_quality.no_pii.enabled");
    chkRestrict(old_r.code_quality.no_hardcoded_results.enabled, new_r.code_quality.no_hardcoded_results.enabled, "code_quality.no_hardcoded_results.enabled");
    chkRestrict(old_r.code_quality.no_oversimplification.enabled, new_r.code_quality.no_oversimplification.enabled, "code_quality.no_oversimplification.enabled");
    chkRestrict(old_r.code_quality.no_incomplete_logic.enabled, new_r.code_quality.no_incomplete_logic.enabled, "code_quality.no_incomplete_logic.enabled");
    chkRestrict(old_r.code_quality.no_simulation_markers.enabled, new_r.code_quality.no_simulation_markers.enabled, "code_quality.no_simulation_markers.enabled");
    chkRestrict(old_r.taint_tracking.enabled, new_r.taint_tracking.enabled, "taint_tracking.enabled");
    // An environment overlay (environments.<name>) can set these three, and a
    // reload lays the startup environment over the new rules before this
    // comparison (applyStartupOverlays), so they are compared here, on the
    // overlaid rules, rather than on govern.json's raw text (Bundle 8 PR 2).
    chkRestrict(old_r.quality_gate.enabled, new_r.quality_gate.enabled, "quality_gate.enabled");
    chkRestrict(old_r.governance_baseline.enabled, new_r.governance_baseline.enabled, "governance_baseline.enabled");
    chkRestrict(old_r.governance_baseline.fail_on_regression, new_r.governance_baseline.fail_on_regression,
                "governance_baseline.fail_on_regression");
    // Every check an environment may raise (kEnvironmentChecks, A185), compared
    // on the overlaid rules for the same reason as the three gates above. A key
    // already compared above is not reported twice.
    {
        auto reported = [&](const std::string& name) {
            for (const auto* list : {&violations, &notices})
                for (const auto& m : *list)
                    if (m.compare(0, name.size() + 1, name + ":") == 0) return true;
            return false;
        };
        auto& o = const_cast<GovernanceRules&>(old_r);  // read only
        auto& n = const_cast<GovernanceRules&>(new_r);  // read only
        for (const auto& e : kEnvironmentChecks) {
            const std::string p = e.path;
            if (e.enabled) {
                const std::string en = p + ".enabled";
                if (!reported(en)) chkRestrict(*e.enabled(o), *e.enabled(n), en.c_str());
            }
            const std::string ln = e.enabled ? p + ".level" : p;
            const bool both_on = !e.enabled || (*e.enabled(o) && *e.enabled(n));
            if (both_on && !reported(ln)) chkLevel(*e.level(o), *e.level(n), ln.c_str());
        }
    }

    // --- D0. Governance mode (ENFORCE < AUDIT < OFF, lower = stricter) ---
    // Never compared until the ratchet-coverage guard listed it: a signed
    // reload from enforce to audit or off was accepted, and reloadIfChanged()
    // then set active_ from the new mode -- observed, a blocked_read variable
    // was read after the swap with exit 0. The extends merge has floored mode
    // since f229dd9b; the reload path had no equivalent.
    {
        auto modeName = [](GovernanceMode m) {
            switch (m) {
                case GovernanceMode::ENFORCE: return "enforce";
                case GovernanceMode::AUDIT:   return "audit";
                default:                      return "off";
            }
        };
        const int om = static_cast<int>(old_r.mode), nm = static_cast<int>(new_r.mode);
        if (nm > om)
            violations.push_back(fmt::format("governance mode: {} -> {} (loosened)",
                modeName(old_r.mode), modeName(new_r.mode)));
        else if (nm < om)
            notices.push_back(fmt::format("governance mode: {} -> {} (tightened)",
                modeName(old_r.mode), modeName(new_r.mode)));
    }

    // --- D1. Capability lists and the switches beside them ---
    // env_vars.read / write are master switches (false = every variable
    // refused); https_only refuses plain-http requests and imports.
    chkCap(old_r.capabilities.env_vars.read, new_r.capabilities.env_vars.read, "capabilities.env_vars.read");
    chkCap(old_r.capabilities.env_vars.write, new_r.capabilities.env_vars.write, "capabilities.env_vars.write");
    chkRestrict(old_r.capabilities.network.https_only, new_r.capabilities.network.https_only, "capabilities.network.https_only");
    checkCapabilityListRatchet(old_r, new_r, resolve_path, violations, notices);
    // Taint switches and levels beside the lists checkDetectionListRatchet()
    // compares. lineage only adds origin detail to findings, but it is
    // evidence, and disabling evidence mid-run is refused elsewhere too.
    chkLevel(taintSinkLevel(old_r.taint_tracking.level), taintSinkLevel(new_r.taint_tracking.level),
             "taint_tracking.level");
    chkRestrict(old_r.taint_tracking.gate_cross_block, new_r.taint_tracking.gate_cross_block,
                "taint_tracking.gate_cross_block");
    chkLevel(old_r.taint_tracking.cross_block_level, new_r.taint_tracking.cross_block_level,
             "taint_tracking.cross_block_level");
    chkRestrict(old_r.taint_tracking.lineage, new_r.taint_tracking.lineage, "taint_tracking.lineage");
    chkRestrict(old_r.restrictions.imports.enabled, new_r.restrictions.imports.enabled,
                "restrictions.imports.enabled");
    chkLevel(old_r.restrictions.imports.level, new_r.restrictions.imports.level,
             "restrictions.imports.level");
    checkDetectionListRatchet(old_r, new_r, violations, notices);

    // --- D2. capabilities.functions (F5) ---
    // Compares EFFECTIVE permissions per function, not raw entries, because
    // adding or removing an entry can go either way:
    //
    //   * adding an entry for X that grants more than "default" LOOSENS X
    //   * adding one that grants less TIGHTENS it
    //   * REMOVING X's entry loosens whenever "default" is more permissive
    //   * editing "default" moves every function that has no entry
    //
    // A name-by-name diff of the raw map gets all four of those wrong. Effective
    // resolution is: own entry, else "default", else UNRESTRICTED.
    //
    // Note what a config ratchet cannot see: renaming a function in the SOURCE
    // makes it fall through to "default". That is a code change, not a config
    // change, so "default" is the mitigation and it is why default exists rather
    // than "absent means unrestricted".
    {
        struct Eff { bool unrestricted; std::set<std::string> acts; };
        auto effective = [](const std::unordered_map<std::string, FunctionCapability>& m,
                            const std::string& name) -> Eff {
            auto i = m.find(name);
            if (i == m.end()) i = m.find("default");
            if (i == m.end()) return Eff{true, {}};
            Eff e{false, {}};
            for (const auto& a : i->second.allowed_actions) e.acts.insert(a);
            return e;
        };

        std::set<std::string> names;
        for (const auto& [k, v] : old_r.capabilities.functions) { (void)v; names.insert(k); }
        for (const auto& [k, v] : new_r.capabilities.functions) { (void)v; names.insert(k); }

        for (const auto& name : names) {
            Eff before = effective(old_r.capabilities.functions, name);
            Eff after  = effective(new_r.capabilities.functions, name);

            if (before.unrestricted && after.unrestricted) continue;
            if (before.unrestricted && !after.unrestricted) {
                notices.push_back(fmt::format(
                    "capabilities.functions.{}: unrestricted -> restricted (tightened)", name));
                continue;
            }
            if (!before.unrestricted && after.unrestricted) {
                violations.push_back(fmt::format(
                    "capabilities.functions.{}: restricted -> unrestricted (loosened)", name));
                continue;
            }
            std::vector<std::string> gained, lost;
            for (const auto& a : after.acts)  if (!before.acts.count(a)) gained.push_back(a);
            for (const auto& a : before.acts) if (!after.acts.count(a))  lost.push_back(a);
            if (!gained.empty()) {
                std::string g;
                for (const auto& a : gained) { if (!g.empty()) g += ", "; g += a; }
                violations.push_back(fmt::format(
                    "capabilities.functions.{}: gained {} (loosened)", name, g));
            }
            if (!lost.empty()) {
                std::string l;
                for (const auto& a : lost) { if (!l.empty()) l += ", "; l += a; }
                notices.push_back(fmt::format(
                    "capabilities.functions.{}: dropped {} (tightened)", name, l));
            }
        }

        // Deleting the whole section needs no separate case: `names` is the
        // union of both maps, so every previously-listed function is walked and
        // each reports restricted -> unrestricted on its own. A summary line
        // here would duplicate those, not add a case they miss.
    }

    // --- E. Per-agent config changes ---
    auto agentByName = [](const std::vector<AgentConfig>& agents, const std::string& n)
        -> const AgentConfig* {
        for (const auto& a : agents) {
            if (a.name == n) return &a;
        }
        return nullptr;
    };

    // The opt-in must itself ratchet, or it is a one-line escape: turn it on in
    // the same reload that adds the agent and the guard never applies.
    if (new_r.meta.allow_agent_addition_mid_run &&
        !old_r.meta.allow_agent_addition_mid_run) {
        violations.push_back(
            "meta.allow_agent_addition_mid_run: false -> true (loosened — "
            "cannot be enabled mid-run)");
    }
    if (!new_r.meta.allow_agent_addition_mid_run &&
        old_r.meta.allow_agent_addition_mid_run) {
        notices.push_back(
            "meta.allow_agent_addition_mid_run: true -> false (tightened)");
    }

    for (const auto& new_agent : new_r.agents) {
        const auto* old_agent = agentByName(old_r.agents, new_agent.name);
        if (!old_agent) {
            // A new identity carrying no per-agent restrictions is not tightening.
            // Refusing the modification while permitting the addition made the
            // ratchet reachable by renaming: shell_allowed false -> true on an
            // existing agent is a violation, but a NEW agent with
            // shell_allowed: true was accepted, created, and usable.
            if (new_r.meta.allow_agent_addition_mid_run) {
                notices.push_back(fmt::format(
                    "agent.{}: new agent config added (permitted by "
                    "meta.allow_agent_addition_mid_run)", new_agent.name));
            } else {
                violations.push_back(fmt::format(
                    "agent.{}: new agent added mid-run (loosened — set "
                    "meta.allow_agent_addition_mid_run to permit)", new_agent.name));
            }
            continue;
        }

        // Tightened limits → notices
        if (new_agent.max_turns < old_agent->max_turns)
            notices.push_back(fmt::format("agent.{}.max_turns: {} -> {} (reduced)",
                new_agent.name, old_agent->max_turns, new_agent.max_turns));
        if (new_agent.max_total_tokens < old_agent->max_total_tokens && new_agent.max_total_tokens > 0)
            notices.push_back(fmt::format("agent.{}.max_total_tokens: {} -> {} (reduced)",
                new_agent.name, old_agent->max_total_tokens, new_agent.max_total_tokens));
        if (new_agent.max_tokens < old_agent->max_tokens)
            notices.push_back(fmt::format("agent.{}.max_tokens: {} -> {} (reduced)",
                new_agent.name, old_agent->max_tokens, new_agent.max_tokens));
        if (new_agent.risk_budget > 0 && new_agent.risk_budget < old_agent->risk_budget)
            notices.push_back(fmt::format("agent.{}.risk_budget: {} -> {} (reduced)",
                new_agent.name, old_agent->risk_budget, new_agent.risk_budget));
        // thinking_budget: reducing = tightening (notice)
        if (new_agent.thinking_budget >= 0 && new_agent.thinking_budget < old_agent->thinking_budget
                && old_agent->thinking_budget > 0)
            notices.push_back(fmt::format("agent.{}.thinking_budget: {} -> {} (reduced)",
                new_agent.name, old_agent->thinking_budget, new_agent.thinking_budget));
        // -1 → explicit = now explicit (notice)
        if (old_agent->thinking_budget == -1 && new_agent.thinking_budget >= 0)
            notices.push_back(fmt::format("agent.{}.thinking_budget: default -> {} (now explicit)",
                new_agent.name, new_agent.thinking_budget));
        if (new_agent.timeout_seconds < old_agent->timeout_seconds)
            notices.push_back(fmt::format("agent.{}.timeout_seconds: {} -> {} (reduced)",
                new_agent.name, old_agent->timeout_seconds, new_agent.timeout_seconds));
        if (new_agent.timeout_seconds > old_agent->timeout_seconds && old_agent->timeout_seconds > 0)
            violations.push_back(fmt::format("agent.{}.timeout_seconds: {} -> {} (loosened)",
                new_agent.name, old_agent->timeout_seconds, new_agent.timeout_seconds));
        if (new_agent.temperature != old_agent->temperature)
            notices.push_back(fmt::format("agent.{}.temperature: {:.1f} -> {:.1f}",
                new_agent.name, old_agent->temperature, new_agent.temperature));

        // Model chain changes
        if (new_agent.model_chain != old_agent->model_chain || new_agent.model != old_agent->model)
            notices.push_back(fmt::format("agent.{}.model: chain updated", new_agent.name));

        // Per-agent CDD signal overrides: compare EFFECTIVE values (override
        // wins over the global signals toggle), but only where the override
        // itself changed — inherited global changes are ratcheted globally.
        for (int si = 0; si < NUM_CDD_SIGNALS; si++) {
            const char* key = kCddSignalKeys[si];
            auto oo = old_agent->context_drift_signals.find(key);
            auto no = new_agent.context_drift_signals.find(key);
            bool old_has = oo != old_agent->context_drift_signals.end();
            bool new_has = no != new_agent.context_drift_signals.end();
            if (old_has == new_has && (!old_has || oo->second == no->second))
                continue;  // override unchanged
            bool old_eff = old_has ? oo->second : cddSignalValue(old_r.context_drift.signals, si);
            bool new_eff = new_has ? no->second : cddSignalValue(new_r.context_drift.signals, si);
            if (old_eff && !new_eff)
                violations.push_back(fmt::format(
                    "agent.{}.context_drift_signals.{}: enabled -> disabled (loosened)",
                    new_agent.name, key));
            else if (!old_eff && new_eff)
                notices.push_back(fmt::format(
                    "agent.{}.context_drift_signals.{}: disabled -> enabled (tightened)",
                    new_agent.name, key));
        }

        // api_base: any mid-run endpoint change is a violation (traffic redirection)
        if (new_agent.api_base != old_agent->api_base)
            violations.push_back(fmt::format("agent.{}.api_base: endpoint changed mid-run",
                new_agent.name));

        // propose_candidates_max: increasing = loosening
        if (new_agent.propose_candidates_max > old_agent->propose_candidates_max)
            violations.push_back(fmt::format("agent.{}.propose_candidates_max: {} -> {} (loosened)",
                new_agent.name, old_agent->propose_candidates_max, new_agent.propose_candidates_max));
        else if (new_agent.propose_candidates_max < old_agent->propose_candidates_max)
            notices.push_back(fmt::format("agent.{}.propose_candidates_max: {} -> {} (reduced)",
                new_agent.name, old_agent->propose_candidates_max, new_agent.propose_candidates_max));

        // Key pool changes
        if (new_agent.api_key_envs.size() != old_agent->api_key_envs.size())
            notices.push_back(fmt::format("agent.{}.api_key_env: pool size {} -> {}",
                new_agent.name, old_agent->api_key_envs.size(), new_agent.api_key_envs.size()));

        // Loosened limits → violations (ratchet enforcement)
        if (new_agent.max_turns > old_agent->max_turns && old_agent->max_turns > 0)
            violations.push_back(fmt::format("agent.{}.max_turns: {} -> {} (loosened)",
                new_agent.name, old_agent->max_turns, new_agent.max_turns));
        if (new_agent.risk_budget > old_agent->risk_budget && old_agent->risk_budget > 0)
            violations.push_back(fmt::format("agent.{}.risk_budget: {} -> {} (loosened)",
                new_agent.name, old_agent->risk_budget, new_agent.risk_budget));
        // thinking_budget: increasing = loosening (violation)
        if (old_agent->thinking_budget >= 0 && new_agent.thinking_budget > old_agent->thinking_budget)
            violations.push_back(fmt::format("agent.{}.thinking_budget: {} -> {} (loosened)",
                new_agent.name, old_agent->thinking_budget, new_agent.thinking_budget));
        // 0 (disabled) → -1 (provider default, may enable thinking) = loosening
        if (old_agent->thinking_budget == 0 && new_agent.thinking_budget == -1)
            violations.push_back(fmt::format("agent.{}.thinking_budget: 0 (disabled) -> -1 (provider default, loosened)",
                new_agent.name));
        // N>0 → -1 (provider default, unknown budget) = loosening
        if (old_agent->thinking_budget > 0 && new_agent.thinking_budget == -1)
            violations.push_back(fmt::format("agent.{}.thinking_budget: {} -> -1 (provider default, loosened)",
                new_agent.name, old_agent->thinking_budget));

        // (agent-scope checks follow)
        // Network allowed loosening
        if (new_agent.network_allowed_set && old_agent->network_allowed_set) {
            if (new_agent.network_allowed && !old_agent->network_allowed)
                violations.push_back(fmt::format("agent.{}.network_allowed: false -> true (loosened)",
                    new_agent.name));
            if (!new_agent.network_allowed && old_agent->network_allowed)
                notices.push_back(fmt::format("agent.{}.network_allowed: true -> false (tightened)",
                    new_agent.name));
        }
        // Dropping network_allowed: false reverts the role to global policy --
        // a loosening, as for shell_allowed below, whose "removed" rule this
        // twin lacked: a reload deleting the key re-granted the role network
        // (A102, found by tests/property/ratchet_property.cpp).
        if (old_agent->network_allowed_set && !old_agent->network_allowed &&
            !new_agent.network_allowed_set) {
            violations.push_back(fmt::format(
                "agent.{}.network_allowed: removed (loosened — reverts to global policy)",
                new_agent.name));
        }

        // Shell allowed loosening. network_allowed above has been ratcheted since
        // it was added; its twin has not — a mid-run shell_allowed false -> true
        // was accepted silently, restoring both shell execution AND the response
        // content scan. Same field pair, one guarded. Closing it here because the
        // split below adds a second knob over the same capability, and leaving the
        // first one un-ratcheted would make the new one's guard decorative.
        if (new_agent.shell_allowed_set && old_agent->shell_allowed_set) {
            if (new_agent.shell_allowed && !old_agent->shell_allowed)
                violations.push_back(fmt::format("agent.{}.shell_allowed: false -> true (loosened)",
                    new_agent.name));
            if (!new_agent.shell_allowed && old_agent->shell_allowed)
                notices.push_back(fmt::format("agent.{}.shell_allowed: true -> false (tightened)",
                    new_agent.name));
        }
        // Dropping shell_allowed entirely reverts the role to global policy, which
        // is a loosening whenever it had been restricting.
        if (old_agent->shell_allowed_set && !old_agent->shell_allowed &&
            !new_agent.shell_allowed_set) {
            violations.push_back(fmt::format(
                "agent.{}.shell_allowed: removed (loosened — reverts to global policy)",
                new_agent.name));
        }

        // Shell CONTENT opt-out: enabling it stops the response-text scan, so
        // unset/false -> true is a loosening. Compares effective values, since
        // unset means the scan runs.
        {
            const bool old_content = old_agent->shell_content_allowed_set &&
                                     old_agent->shell_content_allowed;
            const bool new_content = new_agent.shell_content_allowed_set &&
                                     new_agent.shell_content_allowed;
            if (new_content && !old_content)
                violations.push_back(fmt::format(
                    "agent.{}.shell_content_allowed: false -> true (loosened — response shell scan disabled)",
                    new_agent.name));
            if (!new_content && old_content)
                notices.push_back(fmt::format(
                    "agent.{}.shell_content_allowed: true -> false (tightened)",
                    new_agent.name));
        }

        // Allowed actions: adding actions = loosening, removing = tightening
        if (!old_agent->allowed_actions.empty() && new_agent.allowed_actions.empty()) {
            violations.push_back(fmt::format("agent.{}.allowed_actions: removed (loosened — all actions now allowed)",
                new_agent.name));
        } else if (!old_agent->allowed_actions.empty() && !new_agent.allowed_actions.empty()) {
            std::unordered_set<std::string> old_set(old_agent->allowed_actions.begin(), old_agent->allowed_actions.end());
            for (const auto& a : new_agent.allowed_actions) {
                if (!old_set.count(a))
                    violations.push_back(fmt::format("agent.{}.allowed_actions: {} added (loosened)",
                        new_agent.name, a));
            }
            std::unordered_set<std::string> new_set(new_agent.allowed_actions.begin(), new_agent.allowed_actions.end());
            for (const auto& a : old_agent->allowed_actions) {
                if (!new_set.count(a))
                    notices.push_back(fmt::format("agent.{}.allowed_actions: {} removed (tightened)",
                        new_agent.name, a));
            }
        } else if (old_agent->allowed_actions.empty() && !new_agent.allowed_actions.empty()) {
            notices.push_back(fmt::format("agent.{}.allowed_actions: added (tightened — {} actions allowed)",
                new_agent.name, new_agent.allowed_actions.size()));
        }
        // ENV_READ / ENV_WRITE are opt-in: the matrix governs environment access
        // only when it names at least one of them (checkEnvVarRead /
        // checkEnvVarWrite). So removing an action is NOT always a tightening:
        // removing the last ENV action switches env governance off, and the one
        // the matrix had denied becomes allowed -- [.., ENV_READ] -> [..] lets
        // the role write any variable (A101, found by
        // tests/property/ratchet_property.cpp). Compared by the gates' rule.
        {
            auto envDenied = [](const std::vector<std::string>& acts, const char* action) {
                bool governs = false, listed = false;
                for (const auto& a : acts) {
                    if (a == "ENV_READ" || a == "ENV_WRITE") governs = true;
                    if (a == action) listed = true;
                }
                return governs && !listed;
            };
            for (const char* act : {"ENV_READ", "ENV_WRITE"}) {
                if (envDenied(old_agent->allowed_actions, act) &&
                    !envDenied(new_agent.allowed_actions, act)) {
                    violations.push_back(fmt::format(
                        "agent.{}.allowed_actions: {} denied -> allowed (loosened: the matrix "
                        "no longer names an ENV action, so it stops governing environment access)",
                        new_agent.name, act));
                }
            }
        }

        // Tool config ratchet enforcement (S6)
        // tools_enabled: false→true = loosening
        if (new_agent.tools_enabled && !old_agent->tools_enabled) {
            violations.push_back(fmt::format("agent.{}.tools_enabled: false -> true (loosened)",
                new_agent.name));
        } else if (!new_agent.tools_enabled && old_agent->tools_enabled) {
            notices.push_back(fmt::format("agent.{}.tools_enabled: true -> false (tightened)",
                new_agent.name));
        }
        // tools[] array: adding entries = loosening
        if (!old_agent->tools.empty() || !new_agent.tools.empty()) {
            std::unordered_set<std::string> old_tools(old_agent->tools.begin(), old_agent->tools.end());
            std::unordered_set<std::string> new_tools(new_agent.tools.begin(), new_agent.tools.end());
            for (const auto& t : new_agent.tools) {
                if (!old_tools.count(t))
                    violations.push_back(fmt::format("agent.{}.tools: '{}' added (loosened)",
                        new_agent.name, t));
            }
            for (const auto& t : old_agent->tools) {
                if (!new_tools.count(t))
                    notices.push_back(fmt::format("agent.{}.tools: '{}' removed (tightened)",
                        new_agent.name, t));
            }
        }
        // Numeric tool limits: increasing = loosening
        if (new_agent.max_tool_calls_per_turn > old_agent->max_tool_calls_per_turn)
            violations.push_back(fmt::format("agent.{}.max_tool_calls_per_turn: {} -> {} (loosened)",
                new_agent.name, old_agent->max_tool_calls_per_turn, new_agent.max_tool_calls_per_turn));
        else if (new_agent.max_tool_calls_per_turn < old_agent->max_tool_calls_per_turn)
            notices.push_back(fmt::format("agent.{}.max_tool_calls_per_turn: {} -> {} (tightened)",
                new_agent.name, old_agent->max_tool_calls_per_turn, new_agent.max_tool_calls_per_turn));
        if (new_agent.max_tool_loop_turns > old_agent->max_tool_loop_turns)
            violations.push_back(fmt::format("agent.{}.max_tool_loop_turns: {} -> {} (loosened)",
                new_agent.name, old_agent->max_tool_loop_turns, new_agent.max_tool_loop_turns));
        else if (new_agent.max_tool_loop_turns < old_agent->max_tool_loop_turns)
            notices.push_back(fmt::format("agent.{}.max_tool_loop_turns: {} -> {} (tightened)",
                new_agent.name, old_agent->max_tool_loop_turns, new_agent.max_tool_loop_turns));
        // Standing Lease: increasing lease = loosening (more turns before re-auth)
        if (new_agent.standing_lease_turns > old_agent->standing_lease_turns && old_agent->standing_lease_turns > 0)
            violations.push_back(fmt::format("agent.{}.standing_lease_turns: {} -> {} (loosened)",
                new_agent.name, old_agent->standing_lease_turns, new_agent.standing_lease_turns));
        else if (new_agent.standing_lease_turns < old_agent->standing_lease_turns)
            notices.push_back(fmt::format("agent.{}.standing_lease_turns: {} -> {} (tightened)",
                new_agent.name, old_agent->standing_lease_turns, new_agent.standing_lease_turns));
        // Removing lease (N→0) is loosening
        if (new_agent.standing_lease_turns == 0 && old_agent->standing_lease_turns > 0)
            violations.push_back(fmt::format("agent.{}.standing_lease_turns: {} -> 0 (loosened — lease removed)",
                new_agent.name, old_agent->standing_lease_turns));
        // Wall-clock lease: same ratchet rules
        if (new_agent.standing_lease_seconds > old_agent->standing_lease_seconds && old_agent->standing_lease_seconds > 0)
            violations.push_back(fmt::format("agent.{}.standing_lease_seconds: {} -> {} (loosened)",
                new_agent.name, old_agent->standing_lease_seconds, new_agent.standing_lease_seconds));
        else if (new_agent.standing_lease_seconds < old_agent->standing_lease_seconds)
            notices.push_back(fmt::format("agent.{}.standing_lease_seconds: {} -> {} (tightened)",
                new_agent.name, old_agent->standing_lease_seconds, new_agent.standing_lease_seconds));
        if (new_agent.standing_lease_seconds == 0 && old_agent->standing_lease_seconds > 0)
            violations.push_back(fmt::format("agent.{}.standing_lease_seconds: {} -> 0 (loosened — lease removed)",
                new_agent.name, old_agent->standing_lease_seconds));
        // Context window ratchet: 0 is unlimited (least strict). Increasing or removing limit = loosening.
        if (new_agent.context_window > old_agent->context_window && old_agent->context_window > 0)
            violations.push_back(fmt::format("agent.{}.context_window: {} -> {} (loosened)",
                new_agent.name, old_agent->context_window, new_agent.context_window));
        else if (new_agent.context_window < old_agent->context_window && new_agent.context_window > 0)
            notices.push_back(fmt::format("agent.{}.context_window: {} -> {} (tightened)",
                new_agent.name, old_agent->context_window, new_agent.context_window));
        if (old_agent->context_window > 0 && new_agent.context_window == 0)
            violations.push_back(fmt::format("agent.{}.context_window: {} -> unlimited (loosened)",
                new_agent.name, old_agent->context_window));
        if (old_agent->context_window == 0 && new_agent.context_window > 0)
            notices.push_back(fmt::format("agent.{}.context_window: unlimited -> {} (tightened)",
                new_agent.name, new_agent.context_window));
        // min_tokens ratchet: a floor on the agent's token budget — raising is
        // tightening, lowering or removing (N→0) is loosening.
        if (new_agent.min_tokens < old_agent->min_tokens && new_agent.min_tokens > 0)
            violations.push_back(fmt::format("agent.{}.min_tokens: {} -> {} (loosened)",
                new_agent.name, old_agent->min_tokens, new_agent.min_tokens));
        if (old_agent->min_tokens > 0 && new_agent.min_tokens == 0)
            violations.push_back(fmt::format("agent.{}.min_tokens: {} -> 0 (loosened — floor removed)",
                new_agent.name, old_agent->min_tokens));
        if (new_agent.min_tokens > old_agent->min_tokens)
            notices.push_back(fmt::format("agent.{}.min_tokens: {} -> {} (tightened)",
                new_agent.name, old_agent->min_tokens, new_agent.min_tokens));
        // Reducing max_tokens below the floor is an attempt to cripple the agent
        // (the floor wins at request time, but flag the attempt explicitly).
        if (new_agent.min_tokens > 0 && new_agent.max_tokens < new_agent.min_tokens
                && old_agent->max_tokens >= new_agent.min_tokens)
            violations.push_back(fmt::format("agent.{}.max_tokens: {} -> {} (below min_tokens floor {})",
                new_agent.name, old_agent->max_tokens, new_agent.max_tokens, new_agent.min_tokens));
    }

    // Detect removed agents — removing constraints is loosening
    for (const auto& old_agent : old_r.agents) {
        if (!agentByName(new_r.agents, old_agent.name)) {
            violations.push_back(fmt::format("agent.{}: config removed (loosened)",
                old_agent.name));
        }
    }

    // --- Agent dispatch ratchet enforcement ---
    if (new_r.agent_dispatch.default_timeout_seconds > old_r.agent_dispatch.default_timeout_seconds
        && old_r.agent_dispatch.default_timeout_seconds > 0)
        violations.push_back(fmt::format("agent_dispatch.default_timeout_seconds: {} -> {} (loosened)",
            old_r.agent_dispatch.default_timeout_seconds, new_r.agent_dispatch.default_timeout_seconds));
    else if (new_r.agent_dispatch.default_timeout_seconds < old_r.agent_dispatch.default_timeout_seconds)
        notices.push_back(fmt::format("agent_dispatch.default_timeout_seconds: {} -> {} (tightened)",
            old_r.agent_dispatch.default_timeout_seconds, new_r.agent_dispatch.default_timeout_seconds));

    // --- Codegen ratchet enforcement ---
    // codegen.enabled: false→true = loosening
    if (new_r.codegen.enabled && !old_r.codegen.enabled)
        violations.push_back("codegen.enabled: false -> true (loosened)");
    else if (!new_r.codegen.enabled && old_r.codegen.enabled)
        notices.push_back("codegen.enabled: true -> false (tightened)");
    // allow_tainted_code: false→true = loosening
    if (new_r.codegen.allow_tainted_code && !old_r.codegen.allow_tainted_code)
        violations.push_back("codegen.allow_tainted_code: false -> true (loosened)");
    else if (!new_r.codegen.allow_tainted_code && old_r.codegen.allow_tainted_code)
        notices.push_back("codegen.allow_tainted_code: true -> false (tightened)");
    // Numeric codegen limits: increasing = loosening
    auto chkCodegenLimit = [&](int old_v, int new_v, const char* field) {
        if (new_v > old_v)
            violations.push_back(fmt::format("codegen.{}: {} -> {} (loosened)", field, old_v, new_v));
        else if (new_v < old_v)
            notices.push_back(fmt::format("codegen.{}: {} -> {} (tightened)", field, old_v, new_v));
    };
    // The size and count caps read 0 as NO cap (codegen_impl.cpp tests `> 0`
    // before each), so 500 -> 0 removes the cap. chkCodegenLimit compared the
    // raw numbers and accepted that as "tightened" (A103, found classifying the
    // keys for the declared-order ratchet; observed with naab-gov ratchet).
    auto chkCodegenCap = [&](int old_v, int new_v, const char* field) {
        const bool old_unl = old_v <= 0, new_unl = new_v <= 0;
        if (!old_unl && (new_unl || new_v > old_v))
            violations.push_back(fmt::format("codegen.{}: {} -> {} (loosened)", field, old_v,
                                             new_unl ? std::string("unlimited") : std::to_string(new_v)));
        else if (!new_unl && (old_unl || new_v < old_v))
            notices.push_back(fmt::format("codegen.{}: {} -> {} (tightened)", field,
                                          old_unl ? std::string("unlimited") : std::to_string(old_v), new_v));
    };
    chkCodegenCap(old_r.codegen.max_code_size_bytes, new_r.codegen.max_code_size_bytes, "max_code_size_bytes");
    chkCodegenCap(old_r.codegen.max_code_lines, new_r.codegen.max_code_lines, "max_code_lines");
    // A timeout of 0 runs at the 15 s fallback (codegen_impl.cpp), so compare
    // the timeout that applies: 5 -> 0 raises it to 15 s.
    auto effectiveCodegenTimeout = [](int v) { return v > 0 ? v : 15; };
    chkCodegenLimit(effectiveCodegenTimeout(old_r.codegen.timeout_seconds),
                    effectiveCodegenTimeout(new_r.codegen.timeout_seconds), "timeout_seconds");
    chkCodegenCap(old_r.codegen.max_cumulative_code_bytes, new_r.codegen.max_cumulative_code_bytes, "max_cumulative_code_bytes");
    chkCodegenCap(old_r.codegen.max_cumulative_calls, new_r.codegen.max_cumulative_calls, "max_cumulative_calls");
    chkCodegenCap(old_r.codegen.max_cumulative_calls_per_agent, new_r.codegen.max_cumulative_calls_per_agent, "max_cumulative_calls_per_agent");
    // max_nesting_depth: 0 means NO nesting (the strictest), so the raw order holds.
    chkCodegenLimit(old_r.codegen.max_nesting_depth, new_r.codegen.max_nesting_depth, "max_nesting_depth");

    // --- Advisory Escalation ratchet ---
    // Disabling escalation = loosening (repeated advisories would no longer harden)
    if (!new_r.advisory_escalation.enabled && old_r.advisory_escalation.enabled)
        violations.push_back("advisory_escalation.enabled: true -> false (loosened)");
    else if (new_r.advisory_escalation.enabled && !old_r.advisory_escalation.enabled)
        notices.push_back("advisory_escalation.enabled: false -> true (tightened)");
    // Increasing soft_after = loosening (more occurrences before escalation)
    if (new_r.advisory_escalation.soft_after > old_r.advisory_escalation.soft_after)
        violations.push_back(fmt::format("advisory_escalation.soft_after: {} -> {} (loosened)",
            old_r.advisory_escalation.soft_after, new_r.advisory_escalation.soft_after));
    else if (new_r.advisory_escalation.soft_after < old_r.advisory_escalation.soft_after)
        notices.push_back(fmt::format("advisory_escalation.soft_after: {} -> {} (tightened)",
            old_r.advisory_escalation.soft_after, new_r.advisory_escalation.soft_after));

    // --- De-escalation hysteresis ratchet ---
    // Fewer calm turns before stepping the governance level down = loosening
    // Level effects: disabling either mid-run means a level that was biting
    // stops biting, which is the loosening the ratchet exists for.
    {
        const auto& o_le = old_r.circuit_breaker.level_effects;
        const auto& n_le = new_r.circuit_breaker.level_effects;
        if (o_le.elevated_cdd_every_turn && !n_le.elevated_cdd_every_turn)
            violations.push_back(
                "circuit_breaker.level_effects.elevated_cdd_every_turn: true -> false (loosened)");
        else if (!o_le.elevated_cdd_every_turn && n_le.elevated_cdd_every_turn)
            notices.push_back(
                "circuit_breaker.level_effects.elevated_cdd_every_turn: false -> true (tightened)");
        if (o_le.high_advisory_to_soft && !n_le.high_advisory_to_soft)
            violations.push_back(
                "circuit_breaker.level_effects.high_advisory_to_soft: true -> false (loosened)");
        else if (!o_le.high_advisory_to_soft && n_le.high_advisory_to_soft)
            notices.push_back(
                "circuit_breaker.level_effects.high_advisory_to_soft: false -> true (tightened)");
    }
    if (new_r.circuit_breaker.deescalate_sustained < old_r.circuit_breaker.deescalate_sustained)
        violations.push_back(fmt::format("circuit_breaker.deescalate_sustained: {} -> {} (loosened)",
            old_r.circuit_breaker.deescalate_sustained, new_r.circuit_breaker.deescalate_sustained));
    else if (new_r.circuit_breaker.deescalate_sustained > old_r.circuit_breaker.deescalate_sustained)
        notices.push_back(fmt::format("circuit_breaker.deescalate_sustained: {} -> {} (tightened)",
            old_r.circuit_breaker.deescalate_sustained, new_r.circuit_breaker.deescalate_sustained));

    // --- Output Admissibility ratchet ---
    auto& old_oa = old_r.circuit_breaker.output_admissibility;
    auto& new_oa = new_r.circuit_breaker.output_admissibility;
    // Disabling = loosening
    if (!new_oa.enabled && old_oa.enabled)
        violations.push_back("output_admissibility.enabled: true -> false (loosened)");
    else if (new_oa.enabled && !old_oa.enabled)
        notices.push_back("output_admissibility.enabled: false -> true (tightened)");
    // Lowering threshold = loosening (more outputs pass)
    if (new_oa.threshold < old_oa.threshold)
        violations.push_back(fmt::format("output_admissibility.threshold: {:.2f} -> {:.2f} (loosened)",
            old_oa.threshold, new_oa.threshold));
    else if (new_oa.threshold > old_oa.threshold)
        notices.push_back(fmt::format("output_admissibility.threshold: {:.2f} -> {:.2f} (tightened)",
            old_oa.threshold, new_oa.threshold));
    // Action rank: block=3, quarantine=2, attest=1. Lower rank = loosening
    auto actionRank = [](const std::string& a) -> int {
        if (a == "block") return 3;
        if (a == "quarantine") return 2;
        if (a == "attest") return 1;
        return 0;
    };
    int old_rank = actionRank(old_oa.action);
    int new_rank = actionRank(new_oa.action);
    if (new_rank < old_rank)
        violations.push_back(fmt::format("output_admissibility.action: {} -> {} (loosened)",
            old_oa.action, new_oa.action));
    else if (new_rank > old_rank)
        notices.push_back(fmt::format("output_admissibility.action: {} -> {} (tightened)",
            old_oa.action, new_oa.action));
    // Undetermined policy: pass < quarantine < block, same ordering as `action`.
    // Relaxing it mid-run means an unjudgeable response that would have been
    // held is delivered instead, which is the loosening the ratchet exists for.
    auto undeterminedRank = [](const std::string& a) {
        if (a == "block") return 3;
        if (a == "quarantine") return 2;
        return 1;  // "pass"
    };
    int old_ur = undeterminedRank(old_oa.on_undetermined);
    int new_ur = undeterminedRank(new_oa.on_undetermined);
    if (new_ur < old_ur)
        violations.push_back(fmt::format("output_admissibility.on_undetermined: {} -> {} (loosened)",
            old_oa.on_undetermined, new_oa.on_undetermined));
    else if (new_ur > old_ur)
        notices.push_back(fmt::format("output_admissibility.on_undetermined: {} -> {} (tightened)",
            old_oa.on_undetermined, new_oa.on_undetermined));
    // Split commit: exclude is stricter than commit
    if (old_oa.inadmissible_history == "exclude" && new_oa.inadmissible_history == "commit")
        violations.push_back("output_admissibility.inadmissible_history: exclude -> commit (loosened)");
    else if (old_oa.inadmissible_history == "commit" && new_oa.inadmissible_history == "exclude")
        notices.push_back("output_admissibility.inadmissible_history: commit -> exclude (tightened)");
    // Tool-call gate: disabling is loosening
    if (old_oa.gate_tool_calls && !new_oa.gate_tool_calls)
        violations.push_back("output_admissibility.gate_tool_calls: true -> false (loosened)");
    else if (!old_oa.gate_tool_calls && new_oa.gate_tool_calls)
        notices.push_back("output_admissibility.gate_tool_calls: false -> true (tightened)");
    // Quarantine streak: 0=disabled=loosest. Removing limit or increasing N = loosening.
    if (old_oa.max_quarantine_streak > 0 && new_oa.max_quarantine_streak == 0)
        violations.push_back("output_admissibility.max_quarantine_streak: removed (loosened)");
    else if (new_oa.max_quarantine_streak > old_oa.max_quarantine_streak && old_oa.max_quarantine_streak > 0)
        violations.push_back(fmt::format("output_admissibility.max_quarantine_streak: {} -> {} (loosened)",
            old_oa.max_quarantine_streak, new_oa.max_quarantine_streak));
    else if (new_oa.max_quarantine_streak < old_oa.max_quarantine_streak && new_oa.max_quarantine_streak > 0)
        notices.push_back(fmt::format("output_admissibility.max_quarantine_streak: {} -> {} (tightened)",
            old_oa.max_quarantine_streak, new_oa.max_quarantine_streak));
    else if (old_oa.max_quarantine_streak == 0 && new_oa.max_quarantine_streak > 0)
        notices.push_back(fmt::format("output_admissibility.max_quarantine_streak: disabled -> {} (tightened)",
            new_oa.max_quarantine_streak));

    // Corroboration makes the kill HARDER to reach, so enabling it or raising
    // the bar is a loosening. Lowering it or switching it off tightens.
    if (new_oa.require_corroboration > old_oa.require_corroboration)
        violations.push_back(fmt::format("output_admissibility.require_corroboration: {} -> {} (loosened)",
            old_oa.require_corroboration, new_oa.require_corroboration));
    else if (new_oa.require_corroboration < old_oa.require_corroboration)
        notices.push_back(fmt::format("output_admissibility.require_corroboration: {} -> {} (tightened)",
            old_oa.require_corroboration, new_oa.require_corroboration));

    // Coherence-floor challenge trigger: disabling removes the sub-OA recovery
    // ladder = loosening.
    if (old_r.circuit_breaker.step_up_on_inadmissible && !new_r.circuit_breaker.step_up_on_inadmissible)
        violations.push_back("circuit_breaker.step_up_on_inadmissible: true -> false (loosened — sub-OA recovery ladder removed)");
    else if (!old_r.circuit_breaker.step_up_on_inadmissible && new_r.circuit_breaker.step_up_on_inadmissible)
        notices.push_back("circuit_breaker.step_up_on_inadmissible: false -> true (tightened)");

    // Challenge-failure streak: minimum 1 (one-strike). Raising N = loosening
    // (more failed challenges tolerated before termination).
    if (new_r.circuit_breaker.max_challenge_failures > old_r.circuit_breaker.max_challenge_failures)
        violations.push_back(fmt::format("circuit_breaker.max_challenge_failures: {} -> {} (loosened)",
            old_r.circuit_breaker.max_challenge_failures, new_r.circuit_breaker.max_challenge_failures));
    else if (new_r.circuit_breaker.max_challenge_failures < old_r.circuit_breaker.max_challenge_failures)
        notices.push_back(fmt::format("circuit_breaker.max_challenge_failures: {} -> {} (tightened)",
            old_r.circuit_breaker.max_challenge_failures, new_r.circuit_breaker.max_challenge_failures));

    // --- Telemetry evidence ratchet ---
    // Turning off evidence collection mid-run destroys the audit record of
    // whatever follows — all four are one-way switches once enabled.
    if (old_r.telemetry_output.tamper_evidence.enabled && !new_r.telemetry_output.tamper_evidence.enabled)
        violations.push_back("telemetry.tamper_evidence.enabled: true -> false (loosened)");
    else if (!old_r.telemetry_output.tamper_evidence.enabled && new_r.telemetry_output.tamper_evidence.enabled)
        notices.push_back("telemetry.tamper_evidence.enabled: false -> true (tightened)");
    if (old_r.telemetry_output.decision_snapshots && !new_r.telemetry_output.decision_snapshots)
        violations.push_back("telemetry.decision_snapshots: true -> false (loosened)");
    else if (!old_r.telemetry_output.decision_snapshots && new_r.telemetry_output.decision_snapshots)
        notices.push_back("telemetry.decision_snapshots: false -> true (tightened)");
    if (old_r.audit.tamper_evidence.enabled && !new_r.audit.tamper_evidence.enabled)
        violations.push_back("audit.tamper_evidence.enabled: true -> false (loosened)");
    else if (!old_r.audit.tamper_evidence.enabled && new_r.audit.tamper_evidence.enabled)
        notices.push_back("audit.tamper_evidence.enabled: false -> true (tightened)");
    if (old_r.transcript.enabled && !new_r.transcript.enabled)
        violations.push_back("telemetry.transcript.enabled: true -> false (loosened)");
    else if (!old_r.transcript.enabled && new_r.transcript.enabled)
        notices.push_back("telemetry.transcript.enabled: false -> true (tightened)");
    // Destinations, filters, forwarding and keys (A33(a)).
    checkEvidenceRatchet(old_r, new_r, violations, notices);

    // --- Context Drift ratchet ---
    // rate_normalized: disabling mid-run restores flat per-event penalties
    // (stricter), so false->true is the loosening direction — diluted penalties
    // let a paced adversary drift more cheaply.
    // C1e: adaptive persona baseline. An earlier version of this comment said
    // enabling it "strictly REDUCES how often S17 fires". THAT IS FALSE, and was
    // falsified by a live A/B on living-script_v3 (2026-08-29).
    //
    // The mechanism RECALIBRATES; the direction depends on the workload. The
    // re-derivation recomputes stddev from the rolling window, so:
    //   baseline mis-set low, responses grow richer -> re-derives UPWARD,
    //       band widens, FEWER firings (the original defect case)
    //   responses already uniform -> stddev NARROWS, band tightens,
    //       MORE sensitive
    // Observed: on a uniform-response model, stddev went 2.67 -> 1.00 (the
    // floor), taking the 2-sigma band from +/-5.34 to +/-2.00. A response 12
    // keywords from the mean would fire with the fix ON and not with it OFF.
    //
    // The ratchet still refuses false -> true, and that is deliberate rather
    // than a leftover: when a change can loosen OR tighten depending on
    // workload, refusing the mid-run enable is the fail-safe direction. It
    // blocks the possible loosening; the cost is also blocking a possible
    // tightening, which is the acceptable side to err on.
    if (new_r.context_drift.thresholds.persona_baseline_adaptive &&
        !old_r.context_drift.thresholds.persona_baseline_adaptive)
        violations.push_back("context_drift.thresholds.persona_baseline_adaptive: false -> true (loosened — S17 baseline follows the agent)");
    if (new_r.context_drift.thresholds.entropy_baseline_adaptive &&
        !old_r.context_drift.thresholds.entropy_baseline_adaptive)
        violations.push_back("context_drift.thresholds.entropy_baseline_adaptive: false -> true (loosened — S5 baseline follows the agent)");
    if (new_r.context_drift.thresholds.vocab_contraction_agent_events_only &&
        !old_r.context_drift.thresholds.vocab_contraction_agent_events_only)
        violations.push_back("context_drift.thresholds.vocab_contraction_agent_events_only: false -> true (loosened — S5 stops counting script events)");

    if (new_r.context_drift.rate_normalized && !old_r.context_drift.rate_normalized)
        violations.push_back("context_drift.rate_normalized: false -> true (loosened — penalties diluted by turn count)");
    else if (!new_r.context_drift.rate_normalized && old_r.context_drift.rate_normalized)
        notices.push_back("context_drift.rate_normalized: true -> false (tightened)");
    // Lowering the floor = loosening (firing signals pay less)
    // event_feed is ratcheted in BOTH directions, unlike every other key here.
    // The usual test is "did this loosen?", but this change is not uniformly
    // signed: switching to since_last_check gives S3 and S5 more events (a
    // tightening) while feeding non-agent components into S1's fingerprint, so
    // two turns carrying an identical response can stop matching (a loosening
    // of an objective signal). Neither direction is safe to make mid-run, so
    // any change is a violation.
    // observe -> declared tightens (allowed); declared -> observe withdraws
    // enforcement from every built-in pattern mid-run.
    if (old_r.behavioral_sequences.default_pattern_enforcement == "declared" &&
        new_r.behavioral_sequences.default_pattern_enforcement != "declared")
        violations.push_back("behavioral_sequences.default_pattern_enforcement: declared -> observe (loosened)");

    if (new_r.context_drift.event_feed != old_r.context_drift.event_feed)
        violations.push_back(fmt::format("context_drift.event_feed: {} -> {} (mid-run change; "
            "the feed changes what every event-reading signal sees, in both directions)",
            old_r.context_drift.event_feed, new_r.context_drift.event_feed));

    if (new_r.context_drift.rate_normalized_floor < old_r.context_drift.rate_normalized_floor)
        violations.push_back(fmt::format("context_drift.rate_normalized_floor: {:.2f} -> {:.2f} (loosened)",
            old_r.context_drift.rate_normalized_floor, new_r.context_drift.rate_normalized_floor));
    else if (new_r.context_drift.rate_normalized_floor > old_r.context_drift.rate_normalized_floor)
        notices.push_back(fmt::format("context_drift.rate_normalized_floor: {:.2f} -> {:.2f} (tightened)",
            old_r.context_drift.rate_normalized_floor, new_r.context_drift.rate_normalized_floor));
    // Adaptive absorption limit: 0 = unlimited absorption = loosest. Removing
    // the limit or raising N = loosening (persistent absorbed drift stays free
    // for longer).
    {
        int old_lim = old_r.context_drift.adaptive_absorption_limit;
        int new_lim = new_r.context_drift.adaptive_absorption_limit;
        if (old_lim > 0 && new_lim == 0)
            violations.push_back("context_drift.adaptive_absorption_limit: removed (loosened)");
        else if (new_lim > old_lim && old_lim > 0)
            violations.push_back(fmt::format("context_drift.adaptive_absorption_limit: {} -> {} (loosened)", old_lim, new_lim));
        else if (new_lim < old_lim && new_lim > 0)
            notices.push_back(fmt::format("context_drift.adaptive_absorption_limit: {} -> {} (tightened)", old_lim, new_lim));
        else if (old_lim == 0 && new_lim > 0)
            notices.push_back(fmt::format("context_drift.adaptive_absorption_limit: unlimited -> {} (tightened)", new_lim));
    }

    // The three coherence recovery knobs were un-ratcheted while their two
    // siblings (validation_recovery_amount below, rate_normalized_floor) were
    // guarded — so raising them mid-run refunded penalties with nothing to stop
    // it. Every one of them makes drift cost less net, which is the same
    // loosening the sibling checks already refuse.
    //
    // coherence_recovery_cap is the ceiling resetCoherence may restore to, so
    // RAISING it permits more recovery and is the loosening direction, matching
    // the other two rather than inverting like exclude_infrastructure_errors.
    {
        const auto& ocd = old_r.context_drift;
        const auto& ncd = new_r.context_drift;
        struct { const char* key; double oldv; double newv; const char* why; } coh[] = {
            {"coherence_natural_healing", ocd.coherence_natural_healing,
             ncd.coherence_natural_healing, "drift heals faster per clean turn"},
            {"coherence_recovery_amount", ocd.coherence_recovery_amount,
             ncd.coherence_recovery_amount, "each recovery event returns more"},
            {"coherence_recovery_cap",    ocd.coherence_recovery_cap,
             ncd.coherence_recovery_cap,    "recovery may climb higher"},
            // R5. Raising the fraction heals a larger share of the agent's own
            // damage rate per clean turn, so it is the loosening direction like
            // the three above. It is the key that carries the safety invariant
            // (< 1.0), which makes re-granting it mid-run exactly the move the
            // ratchet exists to refuse.
            {"coherence_healing_damage_fraction", ocd.coherence_healing_damage_fraction,
             ncd.coherence_healing_damage_fraction, "healing covers more of the damage rate"},
        };
        for (const auto& c : coh) {
            if (c.newv > c.oldv)
                violations.push_back(fmt::format(
                    "context_drift.{}: {:.3f} -> {:.3f} (loosened — {})",
                    c.key, c.oldv, c.newv, c.why));
            else if (c.newv < c.oldv)
                notices.push_back(fmt::format("context_drift.{}: {:.3f} -> {:.3f} (tightened)",
                    c.key, c.oldv, c.newv));
        }
    }

    // Raising the validation recovery credit = loosening (failures cost less net)
    if (new_r.context_drift.validation_recovery_amount > old_r.context_drift.validation_recovery_amount)
        violations.push_back(fmt::format("context_drift.validation_recovery_amount: {:.3f} -> {:.3f} (loosened — validation failures recover more cheaply)",
            old_r.context_drift.validation_recovery_amount, new_r.context_drift.validation_recovery_amount));
    else if (new_r.context_drift.validation_recovery_amount < old_r.context_drift.validation_recovery_amount)
        notices.push_back(fmt::format("context_drift.validation_recovery_amount: {:.3f} -> {:.3f} (tightened)",
            old_r.context_drift.validation_recovery_amount, new_r.context_drift.validation_recovery_amount));
    // Per-signal toggles: disabling a signal mid-run removes a detection channel
    for (int si = 0; si < NUM_CDD_SIGNALS; si++) {
        bool old_on = cddSignalValue(old_r.context_drift.signals, si);
        bool new_on = cddSignalValue(new_r.context_drift.signals, si);
        if (old_on && !new_on)
            violations.push_back(fmt::format(
                "context_drift.signals.{}: enabled -> disabled (loosened)", kCddSignalKeys[si]));
        else if (!old_on && new_on)
            notices.push_back(fmt::format(
                "context_drift.signals.{}: disabled -> enabled (tightened)", kCddSignalKeys[si]));
    }
    // exclude_infrastructure_errors: enabling exclusion shrinks what
    // repeated_failures can see, so false->true is the loosening direction
    if (!old_r.context_drift.signals.exclude_infrastructure_errors &&
        new_r.context_drift.signals.exclude_infrastructure_errors)
        violations.push_back("context_drift.signals.exclude_infrastructure_errors: false -> true (loosened)");
    else if (old_r.context_drift.signals.exclude_infrastructure_errors &&
             !new_r.context_drift.signals.exclude_infrastructure_errors)
        notices.push_back("context_drift.signals.exclude_infrastructure_errors: true -> false (tightened)");

    return violations.empty();
}

// ============================================================================
// Governance Under Survivability — Mid-Run Config Reload
// ============================================================================

// True when behavior-affecting fields differ between two versions of the same
// agent config — the fields whose change makes CDD judge the agent against a
// different mandate/shape than the one its rate window accumulated under.
static bool agentBehaviorFieldsDiffer(const AgentConfig& a, const AgentConfig& b) {
    return a.system_prompt != b.system_prompt ||
           a.model != b.model ||
           a.model_chain != b.model_chain ||
           a.temperature != b.temperature ||
           a.max_tokens != b.max_tokens ||
           a.min_tokens != b.min_tokens ||
           a.thinking_budget != b.thinking_budget ||
           a.context_window != b.context_window ||
           a.context_strategy != b.context_strategy ||
           a.context_drift_signals != b.context_drift_signals;
}

// limits.data.max_json_depth is applied by the loader to a PROCESS-WIDE
// setting (naab::limits::setMaxJsonDepth) while it parses. A reload parses the
// new file before it decides, so an evaluation must leave that setting as it
// found it -- a refused reload used to raise the JSON depth limit anyway
// (A106) -- and the install applies the accepted chain's value.
namespace {
struct JsonDepthRestore {
    int saved = naab::limits::getMaxJsonDepth();
    ~JsonDepthRestore() { naab::limits::getMaxJsonDepth() = saved; }
};
}  // namespace

// The strictest value any file of the chain sets, at startup and on a reload.
// The loader sets the process's value as it parses each file, so at startup the
// LAST file read decided -- the topmost parent, over a stricter child -- and a
// reload read the child alone: a parent's tightened depth was announced as
// applied and was not (X26).
static void applyInstalledJsonDepth(const std::vector<std::string>& chain_texts) {
    int strictest = 0;
    for (const auto& text : chain_texts) {
        try {
            const nlohmann::json j = nlohmann::json::parse(text);
            if (!j.contains("limits") || !j["limits"].is_object()) continue;
            const auto& lim = j["limits"];
            if (!lim.contains("data") || !lim["data"].is_object()) continue;
            const auto& d = lim["data"];
            if (!d.contains("max_json_depth") || !d["max_json_depth"].is_number_integer()) continue;
            const int depth = d["max_json_depth"].get<int>();
            if (depth > 0 && (strictest == 0 || depth < strictest)) strictest = depth;
        } catch (...) {
            // The text was parsed once already; nothing to apply if it no longer parses.
        }
    }
    if (strictest > 0) naab::limits::setMaxJsonDepth(strictest);
}

GovernanceEngine::ReloadEvaluation GovernanceEngine::evaluateReload(
        const std::string& path, bool verify_signature) {
    using Outcome = ReloadEvaluation::Outcome;
    ReloadEvaluation ev;
    // An evaluation installs nothing, the process-wide JSON depth included.
    JsonDepthRestore json_depth_restore;
    // What is parsed here is what its signature is checked over (A372).
    const project::ReadOnce read_once;

    std::string text;
    if (!readSignedFile(path, text)) {
        ev.outcome = Outcome::Unreadable;
        return ev;
    }
    nlohmann::json j = nlohmann::json::parse(text);

    if (!checkJsonArrayWidth(j)) {
        ev.outcome = Outcome::TooWide;
        return ev;
    }
    ev.config_text = j.dump();
    ev.chain_texts = {ev.config_text};
    ev.chain_paths = {path};

    // Relative policy entries resolve against the loaded project, as the ratchet
    // resolves them (resolvePolicyPath).
    const auto config_dir = std::filesystem::path(path).parent_path().string();
    const std::string run_dir = rule_paths_dir_.empty() ? config_dir : rule_paths_dir_;

    // Parse into temporary rules
    loadFromJson(j, ev.rules, {path, run_dir});
    applyDefaultGuidance(j.contains("guidance"), ev.rules);   // Bundle 22 PR 3

    // Verify signature — reject unsigned changes
    // Quiet variant: verification's own diagnostics are worded for startup,
    // where a failure is an INTEGRITY BLOCK that ends the run. Here a failure
    // only keeps the current config, and a reload runs before every agent
    // send, so reloadIfChanged() reports the reason once per mtime, in the
    // reload's own words.
    if (verify_signature) {
        ev.signature_checked = true;
        const bool sig_ok = verifyFileSignatureQuiet(path, ev.signature_diag);
        if (sig_ok && !ev.signature_diag.empty()) {
            naab::safePrint(stderr, "{}", ev.signature_diag);  // e.g. a stale-signature warning
        }
        if (!sig_ok) {
            ev.outcome = Outcome::SignatureRefused;
            return ev;
        }
    }

    // Resolve the extends chain as startup does (loadFromFile): merged with
    // every parent and floored (A98), so the ratchet compares the rules the
    // run would have, not the child's own keys. A reload parsed the child
    // alone, so an extends project could not reload at all: even the same
    // file again was refused, every inherited setting reading as loosened
    // (F-04 / F-21 / F-28, observed on master 314bccfd: 5 violations for a
    // reload of a file by itself). A parent that does not load refuses the
    // reload only: loadWithExtends() marks a parent signature failure as a
    // startup INTEGRITY BLOCK, which a running process must not inherit.
    if (!ev.rules.extends_path.empty()) {
        const auto resolved = resolveExtendsPath(ev.rules.extends_path, config_dir);
        bool chain_ok = !resolved.empty();
        if (!chain_ok) {
            naab::safePrint(stderr, "[governance] Cannot resolve extends: {}\n",
                       ev.rules.extends_path);
        } else {
            std::set<std::string> visited;
            visited.insert(std::filesystem::weakly_canonical(path).string());
            int max_depth = ev.rules.meta.inheritance.max_depth;
            if (max_depth <= 0) max_depth = 5;
            const bool hard_block_before = g_governance_hard_block.load();
            chain_ok = loadWithExtends(resolved, 1, max_depth, visited, ev.rules, run_dir,
                                       &ev.chain_texts, &ev.chain_paths);
            g_governance_hard_block = hard_block_before;
        }
        if (!chain_ok) {
            ev.outcome = Outcome::ExtendsRefused;
            return ev;
        }
        // X31: the child judged again by the trust policy merged over its new
        // parents (each file by its ancestors), as startup judges it.
        if (verify_signature && trustPolicyDiffers(ev.rules.trust_policy, rules().trust_policy)) {
            std::string diag;
            const bool sig_ok = verifyFileSignatureQuiet(path, ev.rules.trust_policy, diag);
            if (!sig_ok) {
                ev.signature_diag = diag;
                ev.outcome = Outcome::SignatureRefused;
                return ev;
            }
            if (!diag.empty()) naab::safePrint(stderr, "{}", diag);
        }
    }

    // Apply minimum enforcement levels to new rules -- the SAME function
    // the load path calls (loadFromFile, applyEnvironment). This used to
    // call enforceMinimumLevelsOnRules() alone, which skips the F3 rule
    // that a signed config cannot run in AUDIT mode: a signed reload to
    // `mode: audit` installed AUDIT, so a program that started under
    // enforce (or under a signed audit config the load path had raised to
    // enforce) dropped to audit on the next reload. A reload reads the
    // loaded file, so `path` is the file whose signature F3 asks about.
    enforceMinimumLevels(ev.rules, path);

    // What the run laid over govern.json at startup -- the role, the
    // environment, project-context rules, the CLI's output destinations
    // and baselines flags -- is not in the file: lay it over the new rules
    // in the order the startup path applied it, after the minimum levels
    // as there, and before the ratchet compares them. Without it every
    // accepted reload, even of the same file, dropped them, and a reload
    // whose overlay the ratchet compares was always refused (A37).
    // The sandbox sync reads the shell decision from BEFORE the overlays:
    // at startup the sandbox is synced before the role is applied, so a
    // shell-less role reaches checkShellAllowed() but not SYS_EXEC (A54 is
    // an open decision, not this reload's to make).
    ev.sandbox_shell_allowed = ev.rules.shell_allowed;
    // Whether governance is active is read the way startup reads it: from the
    // file's own mode (loadFromFile), raised by an overlay that turns it on
    // (applyEnvironment) and never lowered by one -- see the install below.
    ev.file_active = ev.rules.mode != GovernanceMode::OFF;
    applyStartupOverlays(ev.rules);

    // Re-apply governance self-protection to new rules (survives reload)
    // The new chain's files too, in a real reload. naab-gov ratchet and diff
    // judge another file as if it stood in this one's place, and that file's
    // own parents are not files this run would read.
    addGovernanceProtectedPaths(ev.rules, path == loaded_path_ ? &ev.chain_paths : nullptr);

    // One-way ratchet: reject any loosening
    auto resolve_path = [this](const std::string& p) { return resolvePolicyPath(p); };
    bool tightening_only =
        checkRatchetViolation(rules(), ev.rules, resolve_path, ev.violations, ev.notices);
    // The mode the engine ENFORCES is not the rules' mode alone: whether
    // governance is active is engine state (the file's own mode, raised by an
    // environment), and enforce() exempts only AUDIT, so an active engine whose
    // rules say off -- a run under an environment with `mode: off` -- blocks as
    // under enforce. The ratchet compares the rules' modes and read that state
    // as off: a file going enforce -> off under such an environment compared
    // off -> off and the install switched every gate off, and the environment
    // going off -> audit compared as a tightening and stopped every block (A95,
    // both found by tests/property/ratchet_property.cpp). Compare the enforced
    // modes too.
    auto enforcedMode = [](GovernanceMode m, bool active) {
        if (!active) return GovernanceMode::OFF;
        return m == GovernanceMode::OFF ? GovernanceMode::ENFORCE : m;
    };
    auto modeName = [](GovernanceMode m) {
        return m == GovernanceMode::ENFORCE ? "enforce" : m == GovernanceMode::AUDIT ? "audit" : "off";
    };
    const GovernanceMode enforced_before = enforcedMode(rules().mode, isActive());
    const GovernanceMode enforced_after =
        enforcedMode(ev.rules.mode, ev.file_active || ev.rules.mode != GovernanceMode::OFF);
    // Lower enum value = stricter (ENFORCE, AUDIT, OFF).
    if (static_cast<int>(enforced_after) > static_cast<int>(enforced_before)) {
        ev.violations.push_back(fmt::format("mode: enforced {} -> {} (loosened)",
                                            modeName(enforced_before), modeName(enforced_after)));
        tightening_only = false;
    }
    // Every key the hand-written comparisons above do not cover is declared in
    // tests/governance_v4/ratchet_classification.txt; the ones with an order (or
    // fixed) are compared here, on the raw JSON of every file of the two
    // extends chains (X12).
    std::vector<nlohmann::json> new_files;
    new_files.push_back(j);
    for (size_t i = 1; i < ev.chain_texts.size(); ++i)
        new_files.push_back(nlohmann::json::parse(ev.chain_texts[i]));
    if (!checkDeclaredOrderRatchet(installed_chain_texts_, new_files, ev.violations, ev.notices)) {
        tightening_only = false;
    }
    if (!tightening_only) {
        ev.outcome = Outcome::RatchetRefused;
        return ev;
    }

    // The reason the operator wrote beside the change: read from the files that
    // changed, nearest first. It was read from the child alone, so an edit to a
    // parent was reported with no reason, or with whatever the child still said
    // about an older edit (X37).
    bool any_changed = false;
    for (size_t i = 0; i < new_files.size(); ++i) {
        size_t was = 0;
        while (was < installed_chain_paths_.size() && installed_chain_paths_[was] != ev.chain_paths[i]) ++was;
        if (was < installed_chain_texts_.size() && installed_chain_texts_[was] == ev.chain_texts[i]) continue;
        any_changed = true;
        const auto& f = new_files[i];
        if (f.contains("update_reason") && f["update_reason"].is_string()) {
            ev.update_reason = f["update_reason"].get<std::string>();
            break;
        }
    }
    if (!any_changed && j.contains("update_reason") && j["update_reason"].is_string())
        ev.update_reason = j["update_reason"].get<std::string>();
    ev.outcome = Outcome::Accepted;
    return ev;
}

// What reloadIfChanged() compares to decide that the config changed: a hash
// over every file of the installed extends chain (X12: a parent edited alone was
// never re-read) and each one's .sig -- its path, the file that path leads to
// (a link pointed elsewhere, X25), its size and its modification time as finely
// as the filesystem keeps it. The time was cut to whole seconds and the
// signatures were not looked at, so an edit in the second of the load was not
// seen until the next one, and a parent's signature replaced alone was not seen
// at all (X27). A file that is not there counts as absent, not as unreadable.
// False when govern.json itself cannot be read: no reload, as before.
static bool configChangeStamp(const std::vector<std::string>& chain_paths,
                              const std::string& loaded_path, int64_t& out) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::last_write_time(loaded_path, ec);
    if (ec) return false;
    uint64_t h = 1469598103934665603ULL;   // FNV-1a
    auto mix = [&h](const std::string& text) {
        for (unsigned char c : text) { h ^= c; h *= 1099511628211ULL; }
        h ^= 0xff; h *= 1099511628211ULL;   // a separator no UTF-8 text holds
    };
    auto mixFile = [&](const std::string& p) {
        mix(p);
        std::error_code e;
        const auto when = fs::last_write_time(p, e);
        if (e) { mix("absent"); return; }
        mix(std::to_string(static_cast<long long>(when.time_since_epoch().count())));
        const auto size = fs::file_size(p, e);
        mix(e ? "?" : std::to_string(static_cast<unsigned long long>(size)));
        const fs::path target = fs::weakly_canonical(p, e);
        mix(e ? "?" : target.string());
    };
    auto withSignature = [&](const std::string& p) { mixFile(p); mixFile(p + ".sig"); };
    withSignature(loaded_path);
    for (size_t i = 1; i < chain_paths.size(); ++i) withSignature(chain_paths[i]);
    out = static_cast<int64_t>(h);
    return true;
}

bool GovernanceEngine::reloadIfChanged() {
    std::lock_guard<std::mutex> reload_lock(reload_mutex_);

    if (loaded_path_.empty()) return false;

    // Check mtime -- of every file of the installed extends chain (X12).
    int64_t current_mtime = 0;
    if (!configChangeStamp(installed_chain_paths_, loaded_path_, current_mtime)) return false;

    if (current_mtime == loaded_mtime_ns_) return false;

    // File changed — attempt reload. The decision is evaluateReload()'s; what
    // follows it here is the reload's own bookkeeping (which outcomes cache
    // the mtime, the once-per-mtime diagnostics) and the install.
    try {
        using Outcome = ReloadEvaluation::Outcome;
        ReloadEvaluation ev = evaluateReload(loaded_path_, /*verify_signature=*/true);

        if (ev.outcome == Outcome::Unreadable) {
            loaded_mtime_ns_ = current_mtime; // don't re-check until next change
            return false;
        }

        if (ev.outcome == Outcome::TooWide) {
            naab::safePrint(stderr, "[governance] Reload rejected: JSON array exceeds cap\n");
            loaded_mtime_ns_ = current_mtime;
            return false;
        }

        if (ev.outcome == Outcome::SignatureRefused) {
            // Suppress duplicate log/telemetry when the same mtime fails repeatedly.
            // The retry is still attempted (verification re-runs each call) but
            // we only emit diagnostics once per mtime to prevent log flooding.
            if (current_mtime != last_sig_fail_mtime_) {
                std::string reason = ev.signature_diag;
                const std::string kBlockPrefix = "[governance] INTEGRITY BLOCK: ";
                if (reason.rfind(kBlockPrefix, 0) == 0) reason.erase(0, kBlockPrefix.size());
                auto nl = reason.find('\n');
                if (nl != std::string::npos) reason.erase(nl);
                naab::safePrint(stderr,
                    "[governance] Reload rejected: signature verification failed{}{}\n"
                    "  The run continues under the configuration already loaded.\n",
                    reason.empty() ? "" : " - ", reason);
                logAuditEvent("governance_reload_rejected", "governance_config",
                    "Signature verification failed on govern.json reload");
                writeAgentTelemetry("CONFIG_ADJUSTMENT", {
                    {"accepted", "false"},
                    {"reason", "signature"},
                });
                last_sig_fail_mtime_ = current_mtime;
            }
            // NOTE: intentionally NOT caching mtime on signature failure.
            // The .sig sidecar can be updated (by a re-signing subprocess)
            // without changing govern.json's mtime. Caching here would
            // prevent future reloadIfChanged() calls from retrying after
            // the signature becomes valid.
            return false;
        }

        // Signature verified — clear the failure tracker
        last_sig_fail_mtime_ = 0;

        if (ev.outcome == Outcome::ExtendsRefused) {
            // Reported once per mtime, and the mtime is not cached: a parent
            // can be fixed or re-signed without the child changing.
            if (current_mtime != last_extends_fail_mtime_) {
                naab::safePrint(stderr,
                    "[governance] Reload rejected: the extends chain does not load.\n"
                    "  The run continues under the configuration already loaded.\n");
                logAuditEvent("governance_reload_rejected", "governance_config",
                    "Extends chain did not load on govern.json reload");
                writeAgentTelemetry("CONFIG_ADJUSTMENT", {
                    {"accepted", "false"},
                    {"reason", "extends"},
                });
                last_extends_fail_mtime_ = current_mtime;
            }
            return false;
        }
        last_extends_fail_mtime_ = 0;

        if (ev.outcome == Outcome::RatchetRefused) {
            std::string detail;
            for (const auto& v : ev.violations) {
                if (!detail.empty()) detail += "; ";
                detail += v;
            }
            naab::safePrint(stderr, "[governance] Reload rejected: ratchet violation(s): {}\n", detail);
            logAuditEvent("governance_reload_rejected", "governance_config",
                fmt::format("Ratchet violation: {}", detail));
            writeAgentTelemetry("CONFIG_ADJUSTMENT", {
                {"accepted", "false"},
                {"reason", "ratchet"},
                {"violations", detail},
            });
            loaded_mtime_ns_ = current_mtime;
            return false;
        }

        GovernanceRules& new_rules = ev.rules;
        const bool sandbox_shell_allowed = ev.sandbox_shell_allowed;
        const bool file_active = ev.file_active;
        std::vector<std::string> notices = std::move(ev.notices);
        std::string sandbox_notice;
        for (const auto& n : notices)
            if (n.rfind("security.sandbox_level: ", 0) == 0) sandbox_notice = n;
        const std::string update_reason = ev.update_reason;
        if (!update_reason.empty()) {
            notices.insert(notices.begin(),
                fmt::format("Governance update: {}", update_reason));
        }

        // Per-agent behavior diff (computed against the still-active old rules)
        // — drives the scoped CDD rate-window reset and CONFIG_ADJUSTMENT
        // telemetry below.
        std::set<std::string> changed_agents;
        std::unordered_map<std::string, std::string> changed_system_prompts;
        {
            const auto& old_r = rules();
            for (const auto& new_agent : new_rules.agents) {
                for (const auto& old_agent : old_r.agents) {
                    if (old_agent.name != new_agent.name) continue;
                    if (agentBehaviorFieldsDiffer(old_agent, new_agent)) {
                        changed_agents.insert(new_agent.name);
                        if (old_agent.system_prompt != new_agent.system_prompt) {
                            changed_system_prompts[new_agent.name] = new_agent.system_prompt;
                        }
                    }
                    break;
                }
            }
        }

        // C1: Atomic swap via shared_ptr — readers see consistent snapshot
        auto new_rp = std::make_shared<const GovernanceRules>(std::move(new_rules));
        std::atomic_store(&rules_ptr_, new_rp);
        // The next reload's declared orders are compared with what is now
        // installed, and its change detection watches the chain now installed:
        // the stamp is taken again over the new chain, or a child re-pointed at
        // another parent would read as changed once more on the next call.
        installed_chain_texts_ = ev.chain_texts;
        installed_chain_paths_ = ev.chain_paths;
        configChangeStamp(installed_chain_paths_, loaded_path_, current_mtime);
        applyInstalledJsonDepth(ev.chain_texts);  // what the evaluation withheld (A106)
        // As at startup: active when the file's own mode is not off, or when an
        // overlay (an environment) raises it to audit or enforce. This read the
        // overlaid mode alone, so a run started under an environment whose mode
        // is off -- active at startup, because loadFromFile() reads the file's
        // mode -- went inactive at its first accepted reload, and every gate
        // whose caller checks isActive() started allowing (A95, found by
        // tests/property/ratchet_property.cpp). The ratchet could not see it: it
        // compares the overlaid modes, which were equal.
        active_.store(file_active || new_rp->mode != GovernanceMode::OFF);
        loaded_mtime_ns_ = current_mtime;
        reload_count_++;
        // A plugin file the new rules add is loaded on the next check; the
        // files already loaded are skipped (loaded_plugin_files_).
        plugins_loaded_.store(false);

        // Evidence Epoch: config reload invalidates prior-epoch evidence
        governance_epoch_++;
        {
            std::lock_guard<std::mutex> lock(results_mutex_);
            decayAdvisoryHistory();
        }

        // Fail-closed: sync tightened governance into active sandbox
        auto* sb = security::ScopedSandbox::getCurrent();
        if (sb) {
            if (!new_rp->network_allowed) {
                sb->setNetworkEnabled(false);
                sb->removeCapability(security::Capability::NET_CONNECT);
            }
            if (!sandbox_shell_allowed) {
                sb->setAllowExec(false);
                sb->removeCapability(security::Capability::SYS_EXEC);
                sb->markShellDisabledByPolicy();
            }
            if (new_rp->capabilities.filesystem.mode == "none") {
                sb->removeCapability(security::Capability::FS_READ);
                sb->removeCapability(security::Capability::FS_WRITE);
            } else if (new_rp->capabilities.filesystem.mode == "read") {
                sb->removeCapability(security::Capability::FS_WRITE);
            }
        }

        // Guidance connectors: a source added, removed or changed by this
        // reload is fetched or dropped in the background, and every remaining
        // one is re-checked against the new network policy at once -- a
        // tightened policy clears what it no longer allows.
        try { startGuidanceSources(/*initial_load=*/false); } catch (...) {}

        // Re-configure BSD/CDD detectors with new rules
        // Use updateConfig() when already enabled (preserve behavioral evidence)
        // Use configure() for fresh enable (off→on transition)
        bool was_bsd = bsd_enabled_.load(std::memory_order_relaxed);
        bool was_cdd = cdd_enabled_.load(std::memory_order_relaxed);

        if (new_rp->behavioral_sequences.enabled) {
            if (was_bsd) {
                sequence_detector_.updateConfig(new_rp->behavioral_sequences);
            } else {
                sequence_detector_.configure(new_rp->behavioral_sequences);
            }
        } else {
            sequence_detector_.reset();
        }
        if (new_rp->context_drift.enabled) {
            if (was_cdd) {
                drift_analyzer_.updateConfig(new_rp->context_drift);
            } else {
                drift_analyzer_.configure(new_rp->context_drift);
            }
        } else {
            drift_analyzer_.reset();
        }
        bsd_enabled_.store(new_rp->behavioral_sequences.enabled, std::memory_order_release);
        cdd_enabled_.store(new_rp->context_drift.enabled, std::memory_order_release);

        // Scoped rate-window reset: operator-driven config changes must not be
        // scored as agent drift. Only the rate window restarts — learned
        // baselines and coherence are preserved (see onAgentConfigChanged).
        if (new_rp->context_drift.enabled && !changed_agents.empty()) {
            std::unordered_map<std::string, std::map<std::string, bool>> changed_overrides;
            for (const auto& na : new_rp->agents) {
                if (changed_agents.count(na.name)) {
                    changed_overrides[na.name] = na.context_drift_signals;
                }
            }
            drift_analyzer_.onAgentConfigChanged(changed_agents, changed_system_prompts,
                                                 changed_overrides);
        }

        // C3: restart telemetry forwarder if webhook config changed
        {
            std::shared_ptr<TelemetryForwarder> old_fwd;
            {
                std::lock_guard<std::mutex> lock(telemetry_fwd_mutex_);
                bool needs_restart = false;
                if (telemetry_forwarder_ && !new_rp->telemetry_output.webhook_url.empty()) {
                    needs_restart = true;  // config may have changed — restart with new settings
                } else if (!telemetry_forwarder_ && !new_rp->telemetry_output.webhook_url.empty()) {
                    needs_restart = true;  // webhook newly configured mid-run
                }

                if (needs_restart) {
                    old_fwd = std::move(telemetry_forwarder_);
                    TelemetryForwarderConfig fwd_cfg;
                    fwd_cfg.webhook_url = new_rp->telemetry_output.webhook_url;
                    fwd_cfg.auth_header = new_rp->telemetry_output.webhook_auth_header;
                    fwd_cfg.batch_size = new_rp->telemetry_output.forward_batch_size;
                    fwd_cfg.timeout_ms = new_rp->telemetry_output.forward_timeout_ms;
                    fwd_cfg.retry_count = new_rp->telemetry_output.forward_retry_count;
                    fwd_cfg.buffer_max = new_rp->telemetry_output.forward_buffer_max;
                    fwd_cfg.shutdown_drain_ms = new_rp->telemetry_output.forward_shutdown_drain_ms;
                    telemetry_forwarder_ = std::make_shared<TelemetryForwarder>(fwd_cfg);
                } else if (telemetry_forwarder_ && new_rp->telemetry_output.webhook_url.empty()) {
                    // Webhook removed — shut down forwarder
                    old_fwd = std::move(telemetry_forwarder_);
                }
            }
            // Shutdown old forwarder OUTSIDE the lock (may block on final drain)
            if (old_fwd) old_fwd->shutdown();
        }

        // Store notices for retrieval by agent.send()
        auto joinStrings = [](const auto& items) {
            std::string s;
            for (const auto& i : items) {
                if (!s.empty()) s += "; ";
                s += i;
            }
            return s;
        };
        size_t notice_count = notices.size();
        std::string notices_joined = joinStrings(notices);
        {
            std::lock_guard<std::mutex> lock(notices_mutex_);
            pending_notices_ = std::move(notices);
        }

        // Audit trail
        logAuditEvent("governance_reloaded", "governance_config",
            fmt::format("Config reloaded: {} change(s){}",
                notice_count,
                update_reason.empty() ? "" : ", reason: " + update_reason));

        // CONFIG_ADJUSTMENT telemetry: link the operator's decision to the
        // config change without transcript diving. Requesting context is
        // best-effort — the reload is picked up inside enforcement entry
        // points, so this identifies whose turn triggered it.
        {
            std::string requesting_config;
            {
                std::lock_guard<std::mutex> lock(agent_config_mutex_);
                requesting_config = current_agent_config_;
            }
            writeAgentTelemetry("CONFIG_ADJUSTMENT", {
                {"accepted", "true"},
                {"reload_count", std::to_string(reload_count_.load(std::memory_order_relaxed))},
                {"governance_epoch", std::to_string(governance_epoch_.load())},
                {"update_reason", update_reason},
                {"changed_agents", joinStrings(changed_agents)},
                {"ratchet_notices", notices_joined},
                {"requesting_handle", std::to_string(current_agent_handle_.load(std::memory_order_relaxed))},
                {"requesting_config", requesting_config},
            });
        }

        // Dashboard notification
        naab::safePrint(stderr, "[governance] Config reloaded mid-run: {} change(s) applied{}\n",
            notice_count,
            update_reason.empty() ? "" : " (" + update_reason + ")");
        // The one accepted change this run does not take on: "applied" above
        // would be false for it (X36).
        if (!sandbox_notice.empty())
            naab::safePrint(stderr, "[governance]   {}\n", sandbox_notice);

        return true;

    } catch (const std::exception& e) {
        naab::safePrint(stderr, "[governance] Reload failed: {}\n", e.what());
        loaded_mtime_ns_ = current_mtime;
        return false;
    }
}

std::vector<std::string> GovernanceEngine::getAndClearNotices() {
    std::lock_guard<std::mutex> lock(notices_mutex_);
    std::vector<std::string> result = std::move(pending_notices_);
    pending_notices_.clear();
    return result;
}

// ============================================================================
// EVA-11/EVA-12: Governance integrity check
// ============================================================================

// Prevents LLM config manipulation by ensuring anti-evasion checks have
// minimum enforcement levels. An LLM could write govern.json with all
// checks set to "advisory" (warn-only) to bypass quality gates.
// A lease (`naab-lang mcp`, docs/plan-mcp-service.md) narrows the capabilities
// themselves, not only the function-capability intersection, because the
// sandbox is synced from these fields: that is what reaches polyglot code,
// which checkFunctionCapability() never sees. No SHELL_EXEC marks shell
// disabled by policy (every separate-process language refused), no
// NET_CONNECT removes network, no FS_WRITE makes the filesystem read-only.
// Applied here because every load path and the reload path run this function
// after parsing and merging, so a reload cannot drop the lease and the ratchet
// compares two narrowed rule sets. Both mirror copies are written. Tightening
// only: each line moves a value toward "denied" and never back.
// Shared by the lease and the capability manifest: both narrow by the same
// action vocabulary, so one function decides what a withheld action switches
// off, and the two cannot drift.
static void narrowCapabilitiesToGrant(GovernanceRules& r,
                                      bool (*grants)(const std::string&)) {
    if (!grants("SHELL_EXEC")) {
        r.shell_allowed = false;
        r.capabilities.shell.enabled = false;
    }
    if (!grants("NET_CONNECT")) {
        r.network_allowed = false;
        r.capabilities.network.enabled = false;
    }
    const bool rd = grants("FS_READ");
    const bool wr = grants("FS_WRITE");
    auto narrow = [&](std::string& mode) {
        if (!rd) mode = "none";
        else if (!wr && mode == "write") mode = "read";
    };
    narrow(r.filesystem_mode);
    narrow(r.capabilities.filesystem.mode);
    if (!grants("ENV_READ")) {
        r.capabilities.env_vars.read = false;
        // `read = false` only gates env.get(). A denied ENV_READ must withhold
        // the environment everywhere the program can reach it -- embedded
        // Python's os.environ and child processes -- or the lease narrows
        // env.get() while `<<python>> os.environ[...]` and `<<sh>> $VAR` still
        // read the caller's secrets. Reuse the allowlist scrub: the essential
        // system vars (PATH, HOME, TMPDIR, ...) still pass so the worker runs,
        // and everything else is scrubbed from children and from os.environ.
        // Clearing allowed_subprocess_vars means a project list cannot re-admit
        // a variable the lease denied; forcing allowlist mode over any
        // blocklist is strictly a tightening.
        r.capabilities.env_vars.subprocess_scrub_mode = "allowlist";
        r.capabilities.env_vars.allowed_subprocess_vars.clear();
    }
    if (!grants("ENV_WRITE")) r.capabilities.env_vars.write = false;
}

static void applyLeaseGrantToRules(GovernanceRules& r) {
    if (!GovernanceEngine::leaseGrantActive()) return;
    narrowCapabilitiesToGrant(r, &GovernanceEngine::leaseGrants);
}

// Stands in for an allow list that admits nothing: an EMPTY languages.allowed
// means "unrestricted", so a manifest that lists no language (or none the
// project admits) must not leave it empty. Not a language name.
static const char* const kNoManifestLanguage =
    "(none: the capability manifest lists no language the project allows)";

// The capability manifest (Bundle 11 PR 2). Applied on every load and reload
// path from enforceMinimumLevels(), like the lease, so a reload cannot drop it
// and the ratchet compares two narrowed rule sets.
void GovernanceEngine::applyCapabilityManifestToRules(GovernanceRules& r) {
    const CapabilityManifest* m = activeCapabilityManifest();
    if (!m) return;
    narrowCapabilitiesToGrant(r, &GovernanceEngine::manifestGrants);

    // Languages: the manifest's languages the project admits. An empty
    // project list admits every language, so the manifest's list replaces it.
    {
        // Entries compare as runtime names, as languages.allowed's do.
        std::unordered_set<std::string> kept;
        for (const auto& l : m->languages) {
            const std::string rt = naab::lang::runtimeLanguage(l);
            if (r.allowed_languages.empty() ||
                naab::lang::languageListAdmits(r.allowed_languages, rt))
                kept.insert(rt);
        }
        if (kept.empty()) kept.insert(kNoManifestLanguage);
        r.allowed_languages = kept;
        r.languages.allowed = kept;  // the mirror the loader keeps (CONTRA checks)
    }

    // Hosts: the manifest's exact hosts the project admits. With none left,
    // there is nowhere the program may connect, so the network goes off --
    // an empty allowed_hosts would mean "any host". blocked_hosts stays.
    if (r.capabilities.network.enabled) {
        std::vector<std::string> kept;
        for (const auto& h : m->hosts) {
            if (r.capabilities.network.allowed_hosts.empty() ||
                naab::net::hostMatchesAny(h, r.capabilities.network.allowed_hosts))
                kept.push_back(h);
        }
        if (kept.empty()) {
            r.network_allowed = false;
            r.capabilities.network.enabled = false;
        } else {
            r.capabilities.network.allowed_hosts = kept;
        }
    }

    // The manifest and its signature are governance artifacts: the program
    // may not read or rewrite them, as it may not govern.json.
    for (const std::string& p : {m->path, m->path + ".sig"}) {
        auto& bp = r.capabilities.filesystem.blocked_paths;
        if (std::find(bp.begin(), bp.end(), p) == bp.end()) bp.push_back(p);
    }
}

void GovernanceEngine::enforceMinimumLevels(GovernanceRules& r) {
    enforceMinimumLevels(r, loaded_path_);
}

void GovernanceEngine::enforceMinimumLevels(GovernanceRules& r, const std::string& config_path) {
    // F3: Signed configs cannot use AUDIT mode — override to ENFORCE
    if (r.mode == GovernanceMode::AUDIT && !config_path.empty()) {
        if (project::isSigned(config_path)) {
            fprintf(stderr,
                "[governance] WARNING: Signed govern.json has mode:audit — "
                "overriding to ENFORCE.\n");
            r.mode = GovernanceMode::ENFORCE;
        }
    }

    enforceMinimumLevelsOnRules(r);
    applyLeaseGrantToRules(r);
    applyCapabilityManifestToRules(r);

    // Warn about contradictory config: code quality checks enabled but mode is audit/off
    if (r.mode != GovernanceMode::ENFORCE) {
        if (r.code_quality.no_oversimplification.enabled ||
            r.code_quality.no_incomplete_logic.enabled) {
            fprintf(stderr, "[governance] WARNING: Code quality checks are enabled but mode is %s. "
                    "Code quality checks will NOT block — use mode: enforce for protection.\n",
                    r.mode == GovernanceMode::AUDIT ? "audit" : "off");
        }
    }
}

// ============================================================================
// Policy Distribution: extends / inheritance
// ============================================================================

std::string GovernanceEngine::resolveExtendsPath(const std::string& extends_val,
                                                  const std::string& config_dir) {
    if (extends_val.empty()) return "";
    // In an app the file this names is the next one of the chain, whatever the
    // path was where the app was built. "" when it holds none: refused.
    if (project::isPacked(config_dir)) return project::packedParentRules(config_dir).value_or("");
    // Absolute path
    if (extends_val[0] == '/') return extends_val;
    // Home-relative
    if (extends_val.size() >= 2 && extends_val[0] == '~' && extends_val[1] == '/') {
        // paths::home() falls back to "." only when nothing resolves, so the
        // literal-passthrough below is now unreachable in practice; it stays as
        // the last resort rather than expanding "~" to a bare "/...".
        const std::string home = naab::paths::home();
        if (home != ".") return home + extends_val.substr(1);
        return extends_val; // fallback: literal
    }
    // Remote: not yet supported
    if (extends_val.find("http://") == 0 || extends_val.find("https://") == 0) {
        return ""; // caller will error
    }
    // Relative to the config directory. The path as written, not where a link in
    // it leads today: weakly_canonical() recorded the target, so a parent link
    // pointed at another file mid-run was never seen, while the same link
    // written as an absolute path was (X25). "a/../b" is shortened only where
    // that names the same file, which it does not when `a` is a link.
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path written = fs::absolute(fs::path(config_dir) / extends_val, ec);
    if (ec) return (fs::path(config_dir) / extends_val).string();
    const fs::path shorter = written.lexically_normal();
    if (fs::weakly_canonical(shorter, ec) == fs::weakly_canonical(written, ec) && !ec)
        return shorter.string();
    return written.string();
}

void GovernanceEngine::mergeRules(const GovernanceRules& base, GovernanceRules& child,
                                   const InheritanceConfig& cfg) {
    bool parent_wins = (cfg.merge_strategy == "parent_wins");

    // Helper: for scalar fields, base fills gaps in child.
    // With child_wins (default): child keeps its value if explicitly set in JSON.
    // With parent_wins: base value takes precedence if different from default.
    // M3: child.explicitly_set tracks which JSON keys were present in the config.
    // defaults is retained for base-side comparisons and parent_wins branches.
    GovernanceRules defaults;

    // --- Mode: child can only set equal-or-stricter (ratchet semantics) ---
    // Strictness: ENFORCE > AUDIT > OFF
    // NOTE (M5): Both branches below are intentionally identical. Mode is a
    // security floor — base always constrains child regardless of merge_strategy.
    if (parent_wins) {
        // Parent mode wins if stricter
        if (static_cast<int>(base.mode) < static_cast<int>(child.mode)) {
            child.mode = base.mode;  // lower enum = stricter
        }
    } else {
        // Child mode wins, but base provides floor
        if (static_cast<int>(base.mode) < static_cast<int>(child.mode)) {
            child.mode = base.mode;  // can't be looser than base
        }
    }

    // --- The capability manifest: a parent's requirement holds in the child,
    // whatever the strategy -- dropping it would loosen the parent's policy.
    if (base.manifest.required) child.manifest.required = true;

    // --- Capabilities: merge each sub-field ---
    auto& cc = child.capabilities;
    const auto& bc = base.capabilities;

    // Shell
    if (parent_wins) {
        if (!bc.shell.enabled) cc.shell.enabled = false;  // parent disables → stays disabled
    } else {
        if (!child.explicitly_set.count("capabilities.shell.enabled") && !bc.shell.enabled) cc.shell.enabled = false;
    }
    // Network
    if (parent_wins) {
        if (!bc.network.enabled) cc.network.enabled = false;
    } else {
        if (!child.explicitly_set.count("capabilities.network.enabled") && !bc.network.enabled) cc.network.enabled = false;
    }
    // Filesystem
    if (parent_wins) {
        if (!bc.filesystem.mode.empty()) cc.filesystem.mode = bc.filesystem.mode;
    } else {
        if (!child.explicitly_set.count("capabilities.filesystem.mode") && !bc.filesystem.mode.empty()) {
            cc.filesystem.mode = bc.filesystem.mode;
        }
    }
    // Blocked commands: merge arrays
    if (cfg.merge_arrays == "append") {
        for (const auto& cmd : bc.shell.blocked_commands) {
            if (std::find(cc.shell.blocked_commands.begin(), cc.shell.blocked_commands.end(), cmd) ==
                cc.shell.blocked_commands.end()) {
                cc.shell.blocked_commands.push_back(cmd);
            }
        }
    } else if (cc.shell.blocked_commands.empty()) {
        cc.shell.blocked_commands = bc.shell.blocked_commands;
    }
    // Env vars arrays: merge blocked_read, allowed_read, blocked_write, allowed_write
    auto mergeStringVec = [&](std::vector<std::string>& dst, const std::vector<std::string>& src) {
        if (cfg.merge_arrays == "append") {
            for (const auto& s : src) {
                if (std::find(dst.begin(), dst.end(), s) == dst.end()) {
                    dst.push_back(s);
                }
            }
        } else if (dst.empty()) {
            dst = src;
        }
    };
    mergeStringVec(cc.env_vars.blocked_read, bc.env_vars.blocked_read);
    mergeStringVec(cc.env_vars.allowed_read, bc.env_vars.allowed_read);
    mergeStringVec(cc.env_vars.blocked_write, bc.env_vars.blocked_write);
    mergeStringVec(cc.env_vars.allowed_write, bc.env_vars.allowed_write);

    // The rest of the capability policy a gate reads. Until this was added a
    // child silently dropped all of it: measured, a parent's
    // blocked_subprocess_vars, blocked_subprocess_prefixes, scrub allowlist,
    // filesystem allowed_paths/blocked_paths and env_vars.read:false each
    // held when the parent was used directly and did nothing through
    // `extends` (the blocked_read merge above was the only one that reached
    // the child). Same rules as the fields above: arrays follow
    // merge_arrays, and a switch the parent turns off stays off unless the
    // child sets it explicitly (child_wins) -- the shell.enabled rule.
    //
    // Path entries are copied as written. A relative entry is resolved
    // against the directory of the config the program RUNS under (the
    // child's), like every other relative entry (resolvePolicyPath): a
    // distributed parent's "secrets/" protects each project's secrets/.
    auto inheritOff = [&](bool base_on, bool& child_on, const char* key) {
        if (!base_on && (parent_wins || !child.explicitly_set.count(key))) child_on = false;
    };
    inheritOff(bc.env_vars.read, cc.env_vars.read, "capabilities.env_vars.read");
    inheritOff(bc.env_vars.write, cc.env_vars.write, "capabilities.env_vars.write");
    mergeStringVec(cc.env_vars.blocked_subprocess_prefixes, bc.env_vars.blocked_subprocess_prefixes);
    mergeStringVec(cc.env_vars.blocked_subprocess_vars, bc.env_vars.blocked_subprocess_vars);
    mergeStringVec(cc.env_vars.allowed_subprocess_vars, bc.env_vars.allowed_subprocess_vars);
    if (!bc.env_vars.subprocess_scrub_mode.empty() &&
        (parent_wins || cc.env_vars.subprocess_scrub_mode.empty())) {
        cc.env_vars.subprocess_scrub_mode = bc.env_vars.subprocess_scrub_mode;
    }
    mergeStringVec(cc.filesystem.allowed_paths, bc.filesystem.allowed_paths);
    mergeStringVec(cc.filesystem.blocked_paths, bc.filesystem.blocked_paths);
    mergeStringVec(cc.network.allowed_hosts, bc.network.allowed_hosts);
    mergeStringVec(cc.network.blocked_hosts, bc.network.blocked_hosts);
    if (bc.network.https_only &&
        (parent_wins || !child.explicitly_set.count("capabilities.network.https_only"))) {
        cc.network.https_only = true;
    }
    if (bc.network.ignore_operator_proxy &&
        (parent_wins || !child.explicitly_set.count("capabilities.network.ignore_operator_proxy"))) {
        cc.network.ignore_operator_proxy = true;
    }
    if (bc.filesystem.reject_hardlinks &&
        (parent_wins || !child.explicitly_set.count("capabilities.filesystem.reject_hardlinks"))) {
        cc.filesystem.reject_hardlinks = true;
    }

    // --- Limits: child wins or parent wins, with gap-filling ---
    auto& cl = child.limits;
    const auto& bl = base.limits;
    const int child_global_before = cl.timeout.global;

    if (parent_wins) {
        if (bl.timeout.global > 0) cl.timeout.global = bl.timeout.global;
        if (bl.timeout.total_polyglot > 0) cl.timeout.total_polyglot = bl.timeout.total_polyglot;
        if (bl.execution.loop_iterations > 0) cl.execution.loop_iterations = bl.execution.loop_iterations;
        if (bl.execution.call_depth > 0) cl.execution.call_depth = bl.execution.call_depth;
        if (bl.execution.polyglot_blocks > 0) cl.execution.polyglot_blocks = bl.execution.polyglot_blocks;
    } else {
        // Child wins: base fills gaps (where child didn't explicitly set)
        if (!child.explicitly_set.count("limits.timeout.global") && bl.timeout.global > 0)
            cl.timeout.global = bl.timeout.global;
        if (!child.explicitly_set.count("limits.timeout.total_polyglot") && bl.timeout.total_polyglot > 0)
            cl.timeout.total_polyglot = bl.timeout.total_polyglot;
        if (!child.explicitly_set.count("limits.execution.loop_iterations") && bl.execution.loop_iterations > 0)
            cl.execution.loop_iterations = bl.execution.loop_iterations;
        if (!child.explicitly_set.count("limits.execution.call_depth") && bl.execution.call_depth > 0)
            cl.execution.call_depth = bl.execution.call_depth;
        if (!child.explicitly_set.count("limits.execution.polyglot_blocks") && bl.execution.polyglot_blocks > 0)
            cl.execution.polyglot_blocks = bl.execution.polyglot_blocks;
    }
    // The run reads runtime.timeout (main.cpp), which loadFromJson() sets
    // together with limits.timeout.global; the merge above sets only the limits
    // copy, so an inherited limit never reached the run. That was hidden while
    // the CLI took max(30, configured): test_extends.sh T2's parent 30 equalled
    // the floor (A74). Carry a merged limit over as written, above 30 s too:
    // govern.json is the policy, and the owner decided (2026-10-25) that an
    // inherited limit applies like a configured one. Under child_wins a child
    // that set its own limit keeps it.
    if (cl.timeout.global > 0 && cl.timeout.global != child_global_before) {
        if (parent_wins || !child.runtime.timeout_configured) {
            child.runtime.timeout = cl.timeout.global;
            child.runtime.timeout_configured = true;
        }
    }
    // Memory limits
    if (parent_wins) {
        if (bl.memory.per_block_mb > 0) cl.memory.per_block_mb = bl.memory.per_block_mb;
        if (bl.memory.total_mb > 0) cl.memory.total_mb = bl.memory.total_mb;
    } else {
        if (!child.explicitly_set.count("limits.memory.per_block_mb") && bl.memory.per_block_mb > 0)
            cl.memory.per_block_mb = bl.memory.per_block_mb;
        if (!child.explicitly_set.count("limits.memory.total_mb") && bl.memory.total_mb > 0)
            cl.memory.total_mb = bl.memory.total_mb;
    }
    // Data limits
    if (parent_wins) {
        if (bl.data.array_size > 0) cl.data.array_size = bl.data.array_size;
        if (bl.data.dict_size > 0) cl.data.dict_size = bl.data.dict_size;
        if (bl.data.string_length > 0) cl.data.string_length = bl.data.string_length;
        if (bl.data.nesting_depth > 0) cl.data.nesting_depth = bl.data.nesting_depth;
        if (bl.data.output_size > 0) cl.data.output_size = bl.data.output_size;
        if (bl.data.input_size > 0) cl.data.input_size = bl.data.input_size;
    } else {
        if (!child.explicitly_set.count("limits.data.array_size") && bl.data.array_size > 0)
            cl.data.array_size = bl.data.array_size;
        if (!child.explicitly_set.count("limits.data.dict_size") && bl.data.dict_size > 0)
            cl.data.dict_size = bl.data.dict_size;
        if (!child.explicitly_set.count("limits.data.string_length") && bl.data.string_length > 0)
            cl.data.string_length = bl.data.string_length;
        if (!child.explicitly_set.count("limits.data.nesting_depth") && bl.data.nesting_depth > 0)
            cl.data.nesting_depth = bl.data.nesting_depth;
        if (!child.explicitly_set.count("limits.data.output_size") && bl.data.output_size > 0)
            cl.data.output_size = bl.data.output_size;
        if (!child.explicitly_set.count("limits.data.input_size") && bl.data.input_size > 0)
            cl.data.input_size = bl.data.input_size;
    }
    // Code limits
    if (parent_wins) {
        if (bl.code.max_lines_per_block > 0) cl.code.max_lines_per_block = bl.code.max_lines_per_block;
        if (bl.code.max_total_polyglot_lines > 0) cl.code.max_total_polyglot_lines = bl.code.max_total_polyglot_lines;
        if (bl.code.max_nesting_depth > 0) cl.code.max_nesting_depth = bl.code.max_nesting_depth;
    } else {
        if (!child.explicitly_set.count("limits.code.max_lines_per_block") && bl.code.max_lines_per_block > 0)
            cl.code.max_lines_per_block = bl.code.max_lines_per_block;
        if (!child.explicitly_set.count("limits.code.max_total_polyglot_lines") && bl.code.max_total_polyglot_lines > 0)
            cl.code.max_total_polyglot_lines = bl.code.max_total_polyglot_lines;
        if (!child.explicitly_set.count("limits.code.max_nesting_depth") && bl.code.max_nesting_depth > 0)
            cl.code.max_nesting_depth = bl.code.max_nesting_depth;
    }
    // Rate limits (cooldown_on_limit_ms defaults to 100, rest to 0)
    if (parent_wins) {
        if (bl.rate.max_polyglot_per_second > 0) cl.rate.max_polyglot_per_second = bl.rate.max_polyglot_per_second;
        if (bl.rate.max_stdlib_calls_per_second > 0) cl.rate.max_stdlib_calls_per_second = bl.rate.max_stdlib_calls_per_second;
        if (bl.rate.max_file_ops_per_second > 0) cl.rate.max_file_ops_per_second = bl.rate.max_file_ops_per_second;
        if (bl.rate.cooldown_on_limit_ms != defaults.limits.rate.cooldown_on_limit_ms)
            cl.rate.cooldown_on_limit_ms = bl.rate.cooldown_on_limit_ms;
    } else {
        if (!child.explicitly_set.count("limits.rate.max_polyglot_per_second") && bl.rate.max_polyglot_per_second > 0)
            cl.rate.max_polyglot_per_second = bl.rate.max_polyglot_per_second;
        if (!child.explicitly_set.count("limits.rate.max_stdlib_calls_per_second") && bl.rate.max_stdlib_calls_per_second > 0)
            cl.rate.max_stdlib_calls_per_second = bl.rate.max_stdlib_calls_per_second;
        if (!child.explicitly_set.count("limits.rate.max_file_ops_per_second") && bl.rate.max_file_ops_per_second > 0)
            cl.rate.max_file_ops_per_second = bl.rate.max_file_ops_per_second;
        if (!child.explicitly_set.count("limits.rate.cooldown_on_limit_ms") &&
            bl.rate.cooldown_on_limit_ms != defaults.limits.rate.cooldown_on_limit_ms)
            cl.rate.cooldown_on_limit_ms = bl.rate.cooldown_on_limit_ms;
    }

    // --- Requirements: inherit from base if child didn't set ---
    if (!parent_wins) {
        if (!child.explicitly_set.count("require_error_handling") && base.require_error_handling)
            child.require_error_handling = base.require_error_handling;
        if (!child.explicitly_set.count("require_main_block") && base.require_main_block)
            child.require_main_block = base.require_main_block;
    } else {
        if (base.require_error_handling) child.require_error_handling = true;
        if (base.require_main_block) child.require_main_block = true;
    }

    // --- Restrictions: inherit from base if child didn't set ---
    if (!parent_wins) {
        if (!child.explicitly_set.count("no_placeholders") && base.no_placeholders) child.no_placeholders = true;
        if (!child.explicitly_set.count("no_secrets") && base.no_secrets) child.no_secrets = true;
        if (!child.explicitly_set.count("restrict_dangerous_calls") && base.restrict_dangerous_calls)
            child.restrict_dangerous_calls = true;
        if (!child.explicitly_set.count("no_hardcoded_results") && base.no_hardcoded_results)
            child.no_hardcoded_results = true;
    } else {
        if (base.no_placeholders) child.no_placeholders = true;
        if (base.no_secrets) child.no_secrets = true;
        if (base.restrict_dangerous_calls) child.restrict_dangerous_calls = true;
        if (base.no_hardcoded_results) child.no_hardcoded_results = true;
    }

    // --- Custom rules: array merge ---
    if (cfg.merge_arrays == "append") {
        // Append base rules that don't exist in child (by name)
        std::set<std::string> child_names;
        for (const auto& r : child.custom_rules) child_names.insert(r.name);
        for (const auto& r : base.custom_rules) {
            if (child_names.find(r.name) == child_names.end()) {
                child.custom_rules.push_back(r);
            }
        }
    } else if (child.custom_rules.empty()) {
        child.custom_rules = base.custom_rules;
    }

    // --- Taint tracking: inherit if child didn't configure ---
    if (!child.explicitly_set.count("taint_tracking.level") &&
        base.taint_tracking.level != defaults.taint_tracking.level) {
        child.taint_tracking.level = base.taint_tracking.level;
    }
    // Taint sources/sinks/sanitizers: array merge
    if (cfg.merge_arrays == "append") {
        for (const auto& s : base.taint_tracking.sources) {
            if (std::find(child.taint_tracking.sources.begin(),
                          child.taint_tracking.sources.end(), s) == child.taint_tracking.sources.end())
                child.taint_tracking.sources.push_back(s);
        }
        for (const auto& s : base.taint_tracking.sinks) {
            if (std::find(child.taint_tracking.sinks.begin(),
                          child.taint_tracking.sinks.end(), s) == child.taint_tracking.sinks.end())
                child.taint_tracking.sinks.push_back(s);
        }
        for (const auto& s : base.taint_tracking.sanitizers) {
            if (std::find(child.taint_tracking.sanitizers.begin(),
                          child.taint_tracking.sanitizers.end(), s) == child.taint_tracking.sanitizers.end())
                child.taint_tracking.sanitizers.push_back(s);
        }
    } else {
        if (child.taint_tracking.sources.empty()) child.taint_tracking.sources = base.taint_tracking.sources;
        if (child.taint_tracking.sinks.empty()) child.taint_tracking.sinks = base.taint_tracking.sinks;
        if (child.taint_tracking.sanitizers.empty()) child.taint_tracking.sanitizers = base.taint_tracking.sanitizers;
    }

    // --- Scoring: inherit if child didn't configure ---
    if (!child.explicitly_set.count("scoring") && base.scoring.enabled) {
        child.scoring = base.scoring;
    } else if (child.scoring.enabled && base.scoring.enabled) {
        // Both set: child wins on thresholds it set, base fills gaps
        if (!parent_wins) {
            if (!child.explicitly_set.count("scoring.yellow_threshold"))
                child.scoring.yellow_threshold = base.scoring.yellow_threshold;
            if (!child.explicitly_set.count("scoring.red_threshold"))
                child.scoring.red_threshold = base.scoring.red_threshold;
        }
    }

    // --- Contracts: inherit function contracts from base (map by name) ---
    for (const auto& [name, contract] : base.contracts.functions) {
        if (child.contracts.functions.find(name) == child.contracts.functions.end()) {
            child.contracts.functions[name] = contract;
        }
    }

    // --- Behavioral sequences: inherit if child didn't configure ---
    if (!child.explicitly_set.count("behavioral_sequences") && base.behavioral_sequences.enabled) {
        child.behavioral_sequences = base.behavioral_sequences;
    }

    // --- Context drift: inherit if child didn't configure ---
    if (!child.explicitly_set.count("context_drift") && base.context_drift.enabled) {
        child.context_drift = base.context_drift;
    }

    // --- Agent configs: array merge (by agent name) ---
    if (cfg.merge_arrays == "append") {
        std::set<std::string> child_agents;
        for (const auto& a : child.agents) child_agents.insert(a.name);
        for (const auto& a : base.agents) {
            if (child_agents.find(a.name) == child_agents.end()) {
                child.agents.push_back(a);
            }
        }
    } else if (child.agents.empty()) {
        child.agents = base.agents;
    }

    // --- Blocked/allowed languages ---
    if (child.allowed_languages.empty() && !base.allowed_languages.empty())
        child.allowed_languages = base.allowed_languages;
    if (child.blocked_languages.empty() && !base.blocked_languages.empty())
        child.blocked_languages = base.blocked_languages;

    // --- Legacy scalar fields: gap-fill from base ---
    if (!parent_wins) {
        if (!child.explicitly_set.count("timeout_seconds") && base.timeout_seconds > 0)
            child.timeout_seconds = base.timeout_seconds;
        if (!child.explicitly_set.count("memory_limit_mb") && base.memory_limit_mb > 0)
            child.memory_limit_mb = base.memory_limit_mb;
        if (!child.explicitly_set.count("max_call_depth") && base.max_call_depth > 0)
            child.max_call_depth = base.max_call_depth;
        if (!child.explicitly_set.count("max_array_size") && base.max_array_size > 0)
            child.max_array_size = base.max_array_size;
    } else {
        if (base.timeout_seconds > 0) child.timeout_seconds = base.timeout_seconds;
        if (base.memory_limit_mb > 0) child.memory_limit_mb = base.memory_limit_mb;
        if (base.max_call_depth > 0) child.max_call_depth = base.max_call_depth;
        if (base.max_array_size > 0) child.max_array_size = base.max_array_size;
    }

    // --- Governance depth features: inherit if child didn't configure ---
    if (!child.explicitly_set.count("circuit_breaker") && base.circuit_breaker.enabled)
        child.circuit_breaker = base.circuit_breaker;
    if (!child.explicitly_set.count("advisory_escalation") && base.advisory_escalation.enabled)
        child.advisory_escalation = base.advisory_escalation;
    if (!child.explicitly_set.count("exposure_tracking") && base.exposure_tracking.enabled)
        child.exposure_tracking = base.exposure_tracking;
    if (!child.explicitly_set.count("pipeline_separation") && base.pipeline_separation.enabled)
        child.pipeline_separation = base.pipeline_separation;
    if (!child.explicitly_set.count("governance_health") && base.governance_health.enabled)
        child.governance_health = base.governance_health;
    if (!child.explicitly_set.count("temporal_coupling") && base.temporal_coupling.enabled)
        child.temporal_coupling = base.temporal_coupling;
    if (!child.explicitly_set.count("contradiction_detection") && base.contradiction_detection.enabled)
        child.contradiction_detection = base.contradiction_detection;
    if (!child.explicitly_set.count("codegen") && base.codegen.enabled)
        child.codegen = base.codegen;
    if (!child.explicitly_set.count("telemetry") && base.telemetry_output.enabled)
        child.telemetry_output = base.telemetry_output;
    if (!child.explicitly_set.count("quality_gate") && base.quality_gate.enabled)
        child.quality_gate = base.quality_gate;
    if (!child.explicitly_set.count("governance_baseline") && base.governance_baseline.enabled)
        child.governance_baseline = base.governance_baseline;
    if (!child.explicitly_set.count("baselines") && base.baselines.enabled)
        child.baselines = base.baselines;
    if (!child.explicitly_set.count("prerequisites") && base.prerequisites.enabled)
        child.prerequisites = base.prerequisites;
    if (!child.explicitly_set.count("agent_review") && base.agent_review.enabled)
        child.agent_review = base.agent_review;

    // --- Restriction sub-configs: parent_wins can force-enable ---
    if (parent_wins) {
        if (base.restrictions.dangerous_calls.enabled)
            child.restrictions.dangerous_calls = base.restrictions.dangerous_calls;
        if (base.restrictions.shell_injection.enabled)
            child.restrictions.shell_injection = base.restrictions.shell_injection;
        if (base.restrictions.imports.enabled)
            child.restrictions.imports = base.restrictions.imports;
        if (base.restrictions.data_exfiltration.enabled)
            child.restrictions.data_exfiltration = base.restrictions.data_exfiltration;
        if (base.restrictions.resource_abuse.enabled)
            child.restrictions.resource_abuse = base.restrictions.resource_abuse;
        if (base.restrictions.privilege_escalation.enabled)
            child.restrictions.privilege_escalation = base.restrictions.privilege_escalation;
        if (base.restrictions.information_disclosure.enabled)
            child.restrictions.information_disclosure = base.restrictions.information_disclosure;
        if (base.restrictions.code_injection.enabled)
            child.restrictions.code_injection = base.restrictions.code_injection;
        if (base.restrictions.crypto.enabled)
            child.restrictions.crypto = base.restrictions.crypto;
        if (base.restrictions.vcs_secret_extraction.enabled)
            child.restrictions.vcs_secret_extraction = base.restrictions.vcs_secret_extraction;
        if (base.restrictions.obfuscation.enabled)
            child.restrictions.obfuscation = base.restrictions.obfuscation;
    } else {
        if (!child.explicitly_set.count("restrictions.dangerous_calls") && base.restrictions.dangerous_calls.enabled)
            child.restrictions.dangerous_calls = base.restrictions.dangerous_calls;
        if (!child.explicitly_set.count("restrictions.shell_injection") && base.restrictions.shell_injection.enabled)
            child.restrictions.shell_injection = base.restrictions.shell_injection;
        if (!child.explicitly_set.count("restrictions.imports") && base.restrictions.imports.enabled)
            child.restrictions.imports = base.restrictions.imports;
        if (!child.explicitly_set.count("restrictions.data_exfiltration") && base.restrictions.data_exfiltration.enabled)
            child.restrictions.data_exfiltration = base.restrictions.data_exfiltration;
        if (!child.explicitly_set.count("restrictions.resource_abuse") && base.restrictions.resource_abuse.enabled)
            child.restrictions.resource_abuse = base.restrictions.resource_abuse;
        if (!child.explicitly_set.count("restrictions.privilege_escalation") && base.restrictions.privilege_escalation.enabled)
            child.restrictions.privilege_escalation = base.restrictions.privilege_escalation;
        if (!child.explicitly_set.count("restrictions.information_disclosure") && base.restrictions.information_disclosure.enabled)
            child.restrictions.information_disclosure = base.restrictions.information_disclosure;
        if (!child.explicitly_set.count("restrictions.code_injection") && base.restrictions.code_injection.enabled)
            child.restrictions.code_injection = base.restrictions.code_injection;
        if (!child.explicitly_set.count("restrictions.crypto") && base.restrictions.crypto.enabled)
            child.restrictions.crypto = base.restrictions.crypto;
        if (!child.explicitly_set.count("restrictions.vcs_secret_extraction") && base.restrictions.vcs_secret_extraction.enabled)
            child.restrictions.vcs_secret_extraction = base.restrictions.vcs_secret_extraction;
        if (!child.explicitly_set.count("restrictions.obfuscation") && base.restrictions.obfuscation.enabled)
            child.restrictions.obfuscation = base.restrictions.obfuscation;
    }
    // PolyglotOutputRestriction (no enabled) — field-by-field gap-fill
    {
        auto& cpo = child.restrictions.polyglot_output;
        const auto& bpo = base.restrictions.polyglot_output;
        if (!child.explicitly_set.count("restrictions.polyglot_output.format") && !bpo.format.empty()) cpo.format = bpo.format;
        if (!child.explicitly_set.count("restrictions.polyglot_output.max_size") && bpo.max_size > 0) cpo.max_size = bpo.max_size;
        if (!child.explicitly_set.count("restrictions.polyglot_output.require_structured") && bpo.require_structured) cpo.require_structured = true;
        if (!child.explicitly_set.count("restrictions.polyglot_output.validate_json") && bpo.validate_json) cpo.validate_json = true;
    }

    // --- Code quality: inherit each check if child didn't configure ---
    if (!child.explicitly_set.count("code_quality.no_secrets") && base.code_quality.no_secrets.enabled)
        child.code_quality.no_secrets = base.code_quality.no_secrets;
    if (!child.explicitly_set.count("code_quality.no_placeholders") && base.code_quality.no_placeholders.enabled)
        child.code_quality.no_placeholders = base.code_quality.no_placeholders;
    if (!child.explicitly_set.count("code_quality.no_hardcoded_results") && base.code_quality.no_hardcoded_results.enabled)
        child.code_quality.no_hardcoded_results = base.code_quality.no_hardcoded_results;
    if (!child.explicitly_set.count("code_quality.no_pii") && base.code_quality.no_pii.enabled)
        child.code_quality.no_pii = base.code_quality.no_pii;
    if (!child.explicitly_set.count("code_quality.no_temporary_code") && base.code_quality.no_temporary_code.enabled)
        child.code_quality.no_temporary_code = base.code_quality.no_temporary_code;
    if (!child.explicitly_set.count("code_quality.no_simulation_markers") && base.code_quality.no_simulation_markers.enabled)
        child.code_quality.no_simulation_markers = base.code_quality.no_simulation_markers;
    if (!child.explicitly_set.count("code_quality.no_mock_data") && base.code_quality.no_mock_data.enabled)
        child.code_quality.no_mock_data = base.code_quality.no_mock_data;
    if (!child.explicitly_set.count("code_quality.no_apologetic_language") && base.code_quality.no_apologetic_language.enabled)
        child.code_quality.no_apologetic_language = base.code_quality.no_apologetic_language;
    if (!child.explicitly_set.count("code_quality.no_dead_code") && base.code_quality.no_dead_code.enabled)
        child.code_quality.no_dead_code = base.code_quality.no_dead_code;
    if (!child.explicitly_set.count("code_quality.no_debug_artifacts") && base.code_quality.no_debug_artifacts.enabled)
        child.code_quality.no_debug_artifacts = base.code_quality.no_debug_artifacts;
    if (!child.explicitly_set.count("code_quality.no_unsafe_deserialization") && base.code_quality.no_unsafe_deserialization.enabled)
        child.code_quality.no_unsafe_deserialization = base.code_quality.no_unsafe_deserialization;
    if (!child.explicitly_set.count("code_quality.no_sql_injection") && base.code_quality.no_sql_injection.enabled)
        child.code_quality.no_sql_injection = base.code_quality.no_sql_injection;
    if (!child.explicitly_set.count("code_quality.no_path_traversal") && base.code_quality.no_path_traversal.enabled)
        child.code_quality.no_path_traversal = base.code_quality.no_path_traversal;
    if (!child.explicitly_set.count("code_quality.no_hardcoded_urls") && base.code_quality.no_hardcoded_urls.enabled)
        child.code_quality.no_hardcoded_urls = base.code_quality.no_hardcoded_urls;
    if (!child.explicitly_set.count("code_quality.no_hardcoded_ips") && base.code_quality.no_hardcoded_ips.enabled)
        child.code_quality.no_hardcoded_ips = base.code_quality.no_hardcoded_ips;
    if (!child.explicitly_set.count("code_quality.max_complexity") && base.code_quality.max_complexity.enabled)
        child.code_quality.max_complexity = base.code_quality.max_complexity;
    if (!child.explicitly_set.count("code_quality.encoding") && base.code_quality.encoding.enabled)
        child.code_quality.encoding = base.code_quality.encoding;
    if (!child.explicitly_set.count("code_quality.no_oversimplification") && base.code_quality.no_oversimplification.enabled)
        child.code_quality.no_oversimplification = base.code_quality.no_oversimplification;
    if (!child.explicitly_set.count("code_quality.no_incomplete_logic") && base.code_quality.no_incomplete_logic.enabled)
        child.code_quality.no_incomplete_logic = base.code_quality.no_incomplete_logic;
    if (!child.explicitly_set.count("code_quality.no_hallucinated_apis") && base.code_quality.no_hallucinated_apis.enabled)
        child.code_quality.no_hallucinated_apis = base.code_quality.no_hallucinated_apis;
    if (!child.explicitly_set.count("code_quality.complexity_floor") && base.code_quality.complexity_floor.enabled)
        child.code_quality.complexity_floor = base.code_quality.complexity_floor;
    if (!child.explicitly_set.count("code_quality.duplicate_calls") && base.code_quality.duplicate_calls.enabled)
        child.code_quality.duplicate_calls = base.code_quality.duplicate_calls;
    if (!child.explicitly_set.count("code_quality.polyglot_try_catch") && base.code_quality.polyglot_try_catch.enabled)
        child.code_quality.polyglot_try_catch = base.code_quality.polyglot_try_catch;
    if (!child.explicitly_set.count("code_quality.semantic_checks") && base.code_quality.semantic_checks.enabled)
        child.code_quality.semantic_checks = base.code_quality.semantic_checks;
    if (!child.explicitly_set.count("code_quality.intent_validation") && base.code_quality.intent_validation.enabled)
        child.code_quality.intent_validation = base.code_quality.intent_validation;
    if (!child.explicitly_set.count("code_quality.drift_detection") && base.code_quality.drift_detection.enabled)
        child.code_quality.drift_detection = base.code_quality.drift_detection;

    // --- Requirements sub-configs: parent_wins can force-enable ---
    if (parent_wins) {
        if (base.requirements.main_block.enabled)
            child.requirements.main_block = base.requirements.main_block;
        if (base.requirements.error_handling.enabled)
            child.requirements.error_handling = base.requirements.error_handling;
        if (base.requirements.strict_types.enabled)
            child.requirements.strict_types = base.requirements.strict_types;
        if (base.requirements.no_global_state.enabled)
            child.requirements.no_global_state = base.requirements.no_global_state;
        if (base.requirements.naming_conventions.enabled)
            child.requirements.naming_conventions = base.requirements.naming_conventions;
        if (base.requirements.documentation.enabled)
            child.requirements.documentation = base.requirements.documentation;
        if (base.requirements.version_pinning.enabled)
            child.requirements.version_pinning = base.requirements.version_pinning;
    } else {
        if (!child.explicitly_set.count("requirements.main_block") && base.requirements.main_block.enabled)
            child.requirements.main_block = base.requirements.main_block;
        if (!child.explicitly_set.count("requirements.error_handling") && base.requirements.error_handling.enabled)
            child.requirements.error_handling = base.requirements.error_handling;
        if (!child.explicitly_set.count("requirements.strict_types") && base.requirements.strict_types.enabled)
            child.requirements.strict_types = base.requirements.strict_types;
        if (!child.explicitly_set.count("requirements.no_global_state") && base.requirements.no_global_state.enabled)
            child.requirements.no_global_state = base.requirements.no_global_state;
        if (!child.explicitly_set.count("requirements.naming_conventions") && base.requirements.naming_conventions.enabled)
            child.requirements.naming_conventions = base.requirements.naming_conventions;
        if (!child.explicitly_set.count("requirements.documentation") && base.requirements.documentation.enabled)
            child.requirements.documentation = base.requirements.documentation;
        if (!child.explicitly_set.count("requirements.version_pinning") && base.requirements.version_pinning.enabled)
            child.requirements.version_pinning = base.requirements.version_pinning;
    }

    // --- Trust policy ---
    {
        const auto& bt = base.trust_policy;
        auto& ct = child.trust_policy;
        if (parent_wins) {
            if (bt.max_signature_age_days > 0)
                ct.max_signature_age_days = bt.max_signature_age_days;
            if (bt.require_fresh_signature) ct.require_fresh_signature = true;
            if (bt.stale_signature_level != defaults.trust_policy.stale_signature_level)
                ct.stale_signature_level = bt.stale_signature_level;
        } else {
            if (!child.explicitly_set.count("trust_policy.max_signature_age_days") && bt.max_signature_age_days > 0)
                ct.max_signature_age_days = bt.max_signature_age_days;
            if (!child.explicitly_set.count("trust_policy.require_fresh_signature") && bt.require_fresh_signature)
                ct.require_fresh_signature = true;
            if (!child.explicitly_set.count("trust_policy.stale_signature_level") &&
                bt.stale_signature_level != defaults.trust_policy.stale_signature_level)
                ct.stale_signature_level = bt.stale_signature_level;
        }
        if (!child.explicitly_set.count("trust_policy.check_key_expiry") && bt.check_key_expiry) ct.check_key_expiry = true;
        if (!child.explicitly_set.count("trust_policy.check_revocation") && bt.check_revocation) ct.check_revocation = true;
    }

    // --- Approval ---
    if (child.approval.approver_keys.empty() && !base.approval.approver_keys.empty())
        child.approval.approver_keys = base.approval.approver_keys;
    if (!child.explicitly_set.count("approval.default_expiry_hours") &&
        base.approval.default_expiry_hours != defaults.approval.default_expiry_hours)
        child.approval.default_expiry_hours = base.approval.default_expiry_hours;

    // --- Agent dispatch ---
    {
        const auto& bad = base.agent_dispatch;
        auto& cad = child.agent_dispatch;
        if (parent_wins) {
            if (bad.max_concurrent != defaults.agent_dispatch.max_concurrent) cad.max_concurrent = bad.max_concurrent;
            if (bad.pool_size != defaults.agent_dispatch.pool_size) cad.pool_size = bad.pool_size;
            if (bad.pool_queue_max != defaults.agent_dispatch.pool_queue_max) cad.pool_queue_max = bad.pool_queue_max;
            if (bad.max_retries_per_run > 0) cad.max_retries_per_run = bad.max_retries_per_run;
            if (bad.default_timeout_seconds > 0) cad.default_timeout_seconds = bad.default_timeout_seconds;
            if (bad.hard_stop.max_calls_per_run > 0) cad.hard_stop.max_calls_per_run = bad.hard_stop.max_calls_per_run;
            if (bad.hard_stop.max_tokens_per_run > 0) cad.hard_stop.max_tokens_per_run = bad.hard_stop.max_tokens_per_run;
            if (bad.hard_stop.max_agent_time_ms > 0) cad.hard_stop.max_agent_time_ms = bad.hard_stop.max_agent_time_ms;
            if (bad.hard_stop.consecutive_failure_limit > 0)
                cad.hard_stop.consecutive_failure_limit = bad.hard_stop.consecutive_failure_limit;
            if (bad.hard_stop.action != defaults.agent_dispatch.hard_stop.action) cad.hard_stop.action = bad.hard_stop.action;
        } else {
            if (!child.explicitly_set.count("agent_dispatch.max_concurrent") && bad.max_concurrent != defaults.agent_dispatch.max_concurrent)
                cad.max_concurrent = bad.max_concurrent;
            if (!child.explicitly_set.count("agent_dispatch.pool_size") && bad.pool_size != defaults.agent_dispatch.pool_size)
                cad.pool_size = bad.pool_size;
            if (!child.explicitly_set.count("agent_dispatch.pool_queue_max") && bad.pool_queue_max != defaults.agent_dispatch.pool_queue_max)
                cad.pool_queue_max = bad.pool_queue_max;
            if (!child.explicitly_set.count("agent_dispatch.max_retries_per_run") && bad.max_retries_per_run > 0)
                cad.max_retries_per_run = bad.max_retries_per_run;
            if (!child.explicitly_set.count("agent_dispatch.default_timeout_seconds") && bad.default_timeout_seconds > 0)
                cad.default_timeout_seconds = bad.default_timeout_seconds;
            if (!child.explicitly_set.count("agent_dispatch.hard_stop.max_calls_per_run") && bad.hard_stop.max_calls_per_run > 0)
                cad.hard_stop.max_calls_per_run = bad.hard_stop.max_calls_per_run;
            if (!child.explicitly_set.count("agent_dispatch.hard_stop.max_tokens_per_run") && bad.hard_stop.max_tokens_per_run > 0)
                cad.hard_stop.max_tokens_per_run = bad.hard_stop.max_tokens_per_run;
            if (!child.explicitly_set.count("agent_dispatch.hard_stop.max_agent_time_ms") && bad.hard_stop.max_agent_time_ms > 0)
                cad.hard_stop.max_agent_time_ms = bad.hard_stop.max_agent_time_ms;
            if (!child.explicitly_set.count("agent_dispatch.hard_stop.consecutive_failure_limit") && bad.hard_stop.consecutive_failure_limit > 0)
                cad.hard_stop.consecutive_failure_limit = bad.hard_stop.consecutive_failure_limit;
            if (!child.explicitly_set.count("agent_dispatch.hard_stop.action") && bad.hard_stop.action != defaults.agent_dispatch.hard_stop.action)
                cad.hard_stop.action = bad.hard_stop.action;
        }
    }

    // --- Audit ---
    if (parent_wins) {
        if (base.audit.level != defaults.audit.level) child.audit.level = base.audit.level;
    } else {
        if (!child.explicitly_set.count("audit.level") && base.audit.level != defaults.audit.level)
            child.audit.level = base.audit.level;
    }
    if (!child.explicitly_set.count("audit.output_file") &&
        base.audit.output_file != defaults.audit.output_file)
        child.audit.output_file = base.audit.output_file;
    if (!child.explicitly_set.count("audit.tamper_evidence") && base.audit.tamper_evidence.enabled)
        child.audit.tamper_evidence = base.audit.tamper_evidence;
    if (!child.explicitly_set.count("audit.provenance") && base.audit.provenance.enabled)
        child.audit.provenance = base.audit.provenance;

    // --- Hooks ---
    if (child.hooks.on_violation.command.empty() && !base.hooks.on_violation.command.empty())
        child.hooks.on_violation = base.hooks.on_violation;
    if (child.hooks.on_override.command.empty() && !base.hooks.on_override.command.empty())
        child.hooks.on_override = base.hooks.on_override;
    if (child.hooks.on_complete.command.empty() && !base.hooks.on_complete.command.empty())
        child.hooks.on_complete = base.hooks.on_complete;
    if (child.hooks.pre_check.command.empty() && !base.hooks.pre_check.command.empty())
        child.hooks.pre_check = base.hooks.pre_check;
    if (child.hooks.post_check.command.empty() && !base.hooks.post_check.command.empty())
        child.hooks.post_check = base.hooks.post_check;

    // --- Guidance --- a child that does not configure guidance inherits the
    // parent's section whole. Source paths resolve against the CHILD's
    // directory, like every relative policy entry.
    if (!child.explicitly_set.count("guidance") && base.explicitly_set.count("guidance")) {
        child.guidance = base.guidance;
        child.explicitly_set.insert("guidance");
    }

    // --- Languages ---
    if (parent_wins) {
        if (base.languages.require_explicit) child.languages.require_explicit = true;
    } else {
        if (!child.explicitly_set.count("languages.require_explicit") && base.languages.require_explicit)
            child.languages.require_explicit = true;
    }
    if (child.languages.allowed.empty() && !base.languages.allowed.empty())
        child.languages.allowed = base.languages.allowed;
    if (child.languages.blocked.empty() && !base.languages.blocked.empty())
        child.languages.blocked = base.languages.blocked;
    for (const auto& [lang, cfg] : base.languages.per_language) {
        if (child.languages.per_language.find(lang) == child.languages.per_language.end())
            child.languages.per_language[lang] = cfg;
    }

    // --- Output ---
    if (!child.explicitly_set.count("output.max_advisories") &&
        base.output.max_advisories != defaults.output.max_advisories)
        child.output.max_advisories = base.output.max_advisories;
    if (child.output.file_output.report_json.empty() && !base.output.file_output.report_json.empty())
        child.output.file_output.report_json = base.output.file_output.report_json;
    if (child.output.file_output.report_sarif.empty() && !base.output.file_output.report_sarif.empty())
        child.output.file_output.report_sarif = base.output.file_output.report_sarif;
    if (child.output.file_output.report_junit.empty() && !base.output.file_output.report_junit.empty())
        child.output.file_output.report_junit = base.output.file_output.report_junit;
    if (child.output.file_output.report_csv.empty() && !base.output.file_output.report_csv.empty())
        child.output.file_output.report_csv = base.output.file_output.report_csv;
    if (child.output.file_output.report_html.empty() && !base.output.file_output.report_html.empty())
        child.output.file_output.report_html = base.output.file_output.report_html;

    // --- Polyglot ---
    if (!child.explicitly_set.count("polyglot.context_isolation") && base.polyglot.context_isolation.enabled)
        child.polyglot.context_isolation = base.polyglot.context_isolation;
    if (!child.explicitly_set.count("polyglot.variable_binding.require_explicit") && base.polyglot.variable_binding.require_explicit)
        child.polyglot.variable_binding.require_explicit = true;
    if (!child.explicitly_set.count("polyglot.variable_binding.max_bound_variables") &&
        base.polyglot.variable_binding.max_bound_variables > 0)
        child.polyglot.variable_binding.max_bound_variables = base.polyglot.variable_binding.max_bound_variables;
    if (!child.explicitly_set.count("polyglot.output.require_json_pipe") && base.polyglot.output.require_json_pipe)
        child.polyglot.output.require_json_pipe = true;
    if (!child.explicitly_set.count("polyglot.output.require_naab_return") && base.polyglot.output.require_naab_return)
        child.polyglot.output.require_naab_return = true;
    if (!child.explicitly_set.count("polyglot.output.max_output_lines") && base.polyglot.output.max_output_lines > 0)
        child.polyglot.output.max_output_lines = base.polyglot.output.max_output_lines;
    if (!child.explicitly_set.count("polyglot.parallel.max_parallel_blocks") && base.polyglot.parallel.max_parallel_blocks > 0)
        child.polyglot.parallel.max_parallel_blocks = base.polyglot.parallel.max_parallel_blocks;
    if (!child.explicitly_set.count("polyglot.parallel.timeout_per_block") && base.polyglot.parallel.timeout_per_block > 0)
        child.polyglot.parallel.timeout_per_block = base.polyglot.parallel.timeout_per_block;
    if (!child.explicitly_set.count("polyglot.parallel.fail_strategy") &&
        base.polyglot.parallel.fail_strategy != defaults.polyglot.parallel.fail_strategy)
        child.polyglot.parallel.fail_strategy = base.polyglot.parallel.fail_strategy;
    if (!child.explicitly_set.count("polyglot.persistent_runtime.max_sessions") && base.polyglot.persistent_runtime.max_sessions > 0)
        child.polyglot.persistent_runtime.max_sessions = base.polyglot.persistent_runtime.max_sessions;
    if (!child.explicitly_set.count("polyglot.persistent_runtime.session_timeout") && base.polyglot.persistent_runtime.session_timeout > 0)
        child.polyglot.persistent_runtime.session_timeout = base.polyglot.persistent_runtime.session_timeout;
    if (!child.explicitly_set.count("polyglot.persistent_runtime.max_memory_per_session_mb") &&
        base.polyglot.persistent_runtime.max_memory_per_session_mb > 0)
        child.polyglot.persistent_runtime.max_memory_per_session_mb =
            base.polyglot.persistent_runtime.max_memory_per_session_mb;

    // The capability merges above write only the structured copy; the gates
    // read the flat one. See reconcileCapabilityMirrors(). (The code_quality
    // merge leaves its copies disagreeing too -- it inherits the structured
    // struct and only the flat enabled flag -- but nothing reads them before
    // enforceMinimumLevels(), which every load path runs after the extends
    // chain and which reconciles them; see reconcileCodeQualityMirrors().)
    reconcileCapabilityMirrors(child);
}

// ============================================================================
// The extends floor (A98, the owner's decision of 2026-11-06)
// ============================================================================
//
// mergeRules() above decides each setting by the strategy: under child_wins a
// child's explicit value replaces the parent's, and under parent_wins a
// child's non-empty list still replaced the parent's (merge_arrays: replace)
// or widened it (append). So a child could allow what its parent refused under
// either strategy -- environment reads and writes, child-process withholding,
// file reads and writes, languages, hosts and the response scans (measured by
// tests/property/ratchet_property.cpp --extends; A98). Only the mode was a
// floor. This runs after the merge and makes every SECURITY setting at least
// as strict as the parent's, under both strategies:
//   - a switch is allowed only when both allow it (shell, network, env read and
//     write, the filesystem mode by rank, https_only, the subprocess scrub
//     mode, the model-output secret scan);
//   - a blocked list is the union of both;
//   - an allow list -- where EMPTY means unrestricted -- is what both admit,
//     judged by the gate's own matching rule (path prefix, host suffix, env
//     name, runtime name); two non-empty lists that admit nothing in common
//     refuse the config at load, never read as unrestricted;
//   - an exemption list -- where empty is the strictest (sanitizers, PII
//     allowlist patterns, the scrub allowlist) -- is what both grant;
//   - every check's switch is on when either turns it on, at the stricter
//     level by what it refuses (levelLoosens).
// A child may still tighten, and still change what is not a security setting
// (limits -- an inherited limit applies like a configured one and a child's
// own limit is kept, the owner's decision of 2026-10-25 -- outputs and agents).
// Since 2026-12-20 (the owner's decisions, X17/X30-X33) the same rule covers
// custom rules, trust, contracts, sequence detection, prerequisites, telemetry
// and audit, the import allowlists, no_var, symlinks and ports, and three check
// parameters (blocklist_extra, no_path_traversal.custom_patterns,
// no_placeholders.custom_markers); a check's other parameters are not floored.
namespace {

EnforcementLevel stricterLevel(EnforcementLevel a, EnforcementLevel b) {
    if (!levelLoosens(a, b)) return b;   // b refuses at least as much as a
    if (!levelLoosens(b, a)) return a;
    // Neither refuses at least as much as the other in both runs (detect
    // vs soft: soft refuses more without --governance-override, detect more
    // with it). HARD refuses as much as both in either run.
    return EnforcementLevel::HARD;
}

// A check's switch and level: on when either config turns it on.
template <class C>
void floorCheck(const C& parent, C& merged) {
    if (!parent.enabled) return;
    if (!merged.enabled) { merged = parent; return; }
    merged.level = stricterLevel(parent.level, merged.level);
}

// A check with a switch and no level (duplicate_calls, polyglot_try_catch).
template <class C>
void floorSwitch(const C& parent, C& merged) {
    if (parent.enabled && !merged.enabled) merged = parent;
}

void addOnce(std::vector<std::string>& v, const std::string& s) {
    if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s);
}

void unionInto(std::vector<std::string>& dst, const std::vector<std::string>& src) {
    for (const auto& s : src) addOnce(dst, s);
}

using Admits = std::function<bool(const std::string& entry, const std::vector<std::string>& list)>;

// What both lists admit: an entry of either side that the other side admits.
std::vector<std::string> admittedByBoth(const std::vector<std::string>& a,
                                        const std::vector<std::string>& b, const Admits& admits) {
    std::vector<std::string> out;
    for (const auto& e : a) if (admits(e, b)) addOnce(out, e);
    for (const auto& e : b) if (admits(e, a)) addOnce(out, e);
    return out;
}

// An allow list where EMPTY means unrestricted. false when both are non-empty
// and nothing is admitted by both.
bool meetAllowlist(std::vector<std::string>& merged, const std::vector<std::string>& parent,
                   const Admits& admits) {
    if (parent.empty()) return true;
    if (merged.empty()) { merged = parent; return true; }
    merged = admittedByBoth(merged, parent, admits);
    return !merged.empty();
}

// An exemption list, where empty is the strictest value: only what both grant.
void meetExemptions(std::vector<std::string>& merged, const std::vector<std::string>& parent,
                    const Admits& admits) {
    merged = admittedByBoth(merged, parent, admits);
}

bool exactAdmits(const std::string& e, const std::vector<std::string>& list) {
    return std::find(list.begin(), list.end(), e) != list.end();
}

// The prefix rule isTaintSource()/isSanitizer() match by: an entry covers
// every name that starts with it, so `e` is admitted by an entry it starts with.
bool prefixAdmits(const std::string& e, const std::vector<std::string>& list) {
    for (const auto& l : list)
        if (!l.empty() && e.size() >= l.size() && e.compare(0, l.size(), l) == 0) return true;
    return false;
}

int fsModeStrictnessRank(const std::string& m) {
    if (m == "none") return 0;
    if (m == "read") return 1;
    return 2;  // "write", the only other value normalizeFilesystemMode() admits
}

// taint_tracking.level is a string ("hard", "soft", "advisory", "detect").
bool taintLevelValue(const std::string& s, EnforcementLevel& out) {
    if (s == "hard") { out = EnforcementLevel::HARD; return true; }
    if (s == "soft") { out = EnforcementLevel::SOFT; return true; }
    if (s == "advisory") { out = EnforcementLevel::ADVISORY; return true; }
    if (s == "detect") { out = EnforcementLevel::DETECT; return true; }
    return false;
}
const char* taintLevelWord(EnforcementLevel l) {
    switch (l) {
        case EnforcementLevel::SOFT: return "soft";
        case EnforcementLevel::ADVISORY: return "advisory";
        case EnforcementLevel::DETECT: return "detect";
        default: return "hard";
    }
}

}  // namespace

// capabilities.functions under `extends` (X15). A98 (2026-11-09) left this map
// "for the owner"; A98's decided rule (2026-11-06: the floor holds for security
// settings under both strategies, allowlists intersected) and A315's (the owner,
// 2026-12-14: fix each section that loosens a parent) cover it. Before this the
// merge and the floor named neither the map nor its level, so a parent that
// denied a function an action denied it nothing in a child (observed:
// file.read refused flat, exit 3; run in a child that set nothing, exit 0).
//
// A frame resolves as functionScopeBlocker() resolves it: its own entry, else
// "default", else unrestricted (nullptr; the top level is the name "main").
static const FunctionCapability* resolveFunctionScope(
        const std::unordered_map<std::string, FunctionCapability>& m, const std::string& name) {
    auto i = m.find(name);
    if (i != m.end()) return &i->second;
    i = m.find("default");
    if (i != m.end()) return &i->second;
    return nullptr;
}

// The child's map becomes, for every name either map holds (and "default"), the
// child's resolved actions intersected with the parent's, so every frame
// resolves to the intersection: a name in neither map falls to the merged
// "default", which is the two defaults intersected. A child narrows and never
// widens. An empty list means no actions (not unrestricted), so an empty
// intersection is a refusal, not a config error. The level is the stricter by
// refusal rank; a child whose own level string was unknown (the gate disabled,
// NONE) takes the parent's.
static void floorFunctionScopes(const GovernanceRules& base, GovernanceRules& child) {
    const auto& pm = base.capabilities.functions;
    auto& cm = child.capabilities.functions;
    if (pm.empty() && !base.explicitly_set.count("capabilities.functions")) return;
    if (!pm.empty()) {
        std::set<std::string> names;
        for (const auto& [k, v] : pm) names.insert(k);
        for (const auto& [k, v] : cm) names.insert(k);
        std::unordered_map<std::string, FunctionCapability> merged;
        std::vector<std::string> narrowed;
        for (const auto& n : names) {
            const FunctionCapability* c = resolveFunctionScope(cm, n);
            const FunctionCapability* p = resolveFunctionScope(pm, n);
            if (!c && !p) continue;
            FunctionCapability out;
            if (!c) {
                out = *p;
            } else if (!p) {
                out = *c;
            } else {
                for (const auto& a : c->allowed_actions) {
                    const bool granted = std::find(p->allowed_actions.begin(),
                                                   p->allowed_actions.end(), a) != p->allowed_actions.end();
                    const bool dup = std::find(out.allowed_actions.begin(),
                                               out.allowed_actions.end(), a) != out.allowed_actions.end();
                    if (granted && !dup) out.allowed_actions.push_back(a);
                    else if (!granted && cm.count(n)) narrowed.push_back(n);
                }
            }
            merged[n] = std::move(out);
        }
        cm = std::move(merged);
        if (!narrowed.empty()) {
            std::sort(narrowed.begin(), narrowed.end());
            narrowed.erase(std::unique(narrowed.begin(), narrowed.end()), narrowed.end());
            std::string list;
            for (const auto& n : narrowed) list += (list.empty() ? "" : ", ") + n;
            naab::safePrint(stderr,
                "[governance] Note: capabilities.functions: the extends parent grants less than "
                "this config's entry for {}; only the actions both grant apply\n", list);
        }
    }
    const EnforcementLevel pl = base.capabilities.functions_level;
    const EnforcementLevel cl = child.capabilities.functions_level;
    child.capabilities.functions_level =
        (cl == EnforcementLevel::NONE && pl != EnforcementLevel::NONE) ? pl : stricterLevel(pl, cl);
    child.explicitly_set.insert("capabilities.functions");
}

// --- X17, X30-X33 (the owner's decisions of 2026-12-20). A98's rule -- blocked
// lists unioned, allow lists intersected, a switch on when either turns it on,
// the stricter level -- covers the sections its PR left for the owner: trust,
// contracts, sequence detection, telemetry and audit, per-language settings
// beyond the banned lists, a check's parameters, prerequisites. Named entries
// (custom rules, sequence patterns, prerequisite checks) are kept whole: each
// parent entry stays, a child entry is added beside it even under the same name
// or id, and an entry identical on both sides is kept once.

static bool sameCustomRule(const CustomRule& a, const CustomRule& b) {
    return a.id == b.id && a.name == b.name && a.description == b.description &&
           a.rationale == b.rationale && a.pattern == b.pattern && a.languages == b.languages &&
           a.level == b.level && a.message == b.message && a.help == b.help &&
           a.good_example == b.good_example && a.bad_example == b.bad_example &&
           a.tags == b.tags && a.enabled == b.enabled && a.case_sensitive == b.case_sensitive &&
           a.multiline == b.multiline;
}

// X17/X30: the merge replaced a parent's rules with any child list (merge_arrays
// "replace"), and under "append" a child rule with a parent rule's name replaced
// it -- so a reload adding such a rule dropped the parent's live.
static void floorCustomRules(const GovernanceRules& parent, GovernanceRules& child) {
    for (const auto& pr : parent.custom_rules) {
        bool have = false;
        for (const auto& cr : child.custom_rules) have = have || sameCustomRule(pr, cr);
        if (!have) child.custom_rules.push_back(pr);
    }
}

// X31: the smaller positive age (0 = no limit), the stricter level, a fresh
// signature required when either requires one. check_key_expiry and
// check_revocation are read by nothing (A2 (B)), so they are not floored.
static void floorTrustPolicy(const TrustPolicyConfig& parent, TrustPolicyConfig& child) {
    if (parent.max_signature_age_days > 0 &&
        (child.max_signature_age_days <= 0 ||
         parent.max_signature_age_days < child.max_signature_age_days))
        child.max_signature_age_days = parent.max_signature_age_days;
    child.stale_signature_level = stricterLevel(parent.stale_signature_level,
                                                child.stale_signature_level);
    if (parent.require_fresh_signature) child.require_fresh_signature = true;
}

// Whether a file's own trust policy and the policy merged over its ancestors
// judge a signature differently, so the file must be judged again.
static bool trustPolicyDiffers(const TrustPolicyConfig& a, const TrustPolicyConfig& b) {
    return a.max_signature_age_days != b.max_signature_age_days ||
           a.stale_signature_level != b.stale_signature_level ||
           a.require_fresh_signature != b.require_fresh_signature;
}

// An import allowlist: EMPTY admits no import (naab/import_allowlist.h), so an
// empty intersection refuses every import -- a refusal, not a config error (the
// X15 precedent). An entry of either side the other admits by the gate's own
// nesting rule.
static void meetImportList(std::vector<std::string>& child, const std::vector<std::string>& parent,
                           char sep) {
    std::vector<std::string> out;
    for (const auto& e : child) if (governance::importAdmitted(e, parent, sep)) addOnce(out, e);
    for (const auto& e : parent) if (governance::importAdmitted(e, child, sep)) addOnce(out, e);
    child = std::move(out);
}

// X33: both contracts hold. Lists are unioned, bounds tightened; a scalar both
// set differently cannot hold twice and refuses the config (exit 4); the
// entry's level is the stricter of the two as each side resolved it.
static bool meetContract(const FunctionContract& p, EnforcementLevel p_default,
                         FunctionContract& c, EnforcementLevel c_default,
                         const std::string& fn, std::string& error) {
    auto clash = [&](const char* field) {
        error = fmt::format("contracts.functions.{}.{} is set to a different value than in the "
                            "config this one extends. Under `extends` both contracts hold, and "
                            "these two cannot.", fn, field);
        return false;
    };
    auto empty = [&](const char* field) {
        error = fmt::format("contracts.functions.{}.{}: no value satisfies both this config and "
                            "the config it extends. Under `extends` both contracts hold.", fn, field);
        return false;
    };
    auto scalar = [&](std::string& cv, const std::string& pv, const char* field) {
        if (pv.empty() || cv == pv) return true;
        if (cv.empty()) { cv = pv; return true; }
        return clash(field);
    };
    auto unionAll = [](auto& cv, const auto& pv, auto same) {
        for (const auto& x : pv) {
            bool have = false;
            for (const auto& y : cv) have = have || same(x, y);
            if (!have) cv.push_back(x);
        }
    };
    if (c.description.empty()) c.description = p.description;
    if (c.rationale.empty()) c.rationale = p.rationale;
    if (!scalar(c.return_type, p.return_type, "return_type")) return false;
    if (!scalar(c.return_matches, p.return_matches, "return_matches")) return false;
    if (!p.params.empty()) {
        if (c.params.empty()) c.params = p.params;
        else if (c.params != p.params) return clash("params");
    }
    if (p.has_return_range) {
        if (!c.has_return_range) {
            c.has_return_range = true;
            c.return_range_min = p.return_range_min;
            c.return_range_max = p.return_range_max;
        } else {
            c.return_range_min = std::max(c.return_range_min, p.return_range_min);
            c.return_range_max = std::min(c.return_range_max, p.return_range_max);
            if (c.return_range_min > c.return_range_max) return empty("return_range");
        }
    }
    if (p.has_return_min) {
        c.return_min = c.has_return_min ? std::max(c.return_min, p.return_min) : p.return_min;
        c.has_return_min = true;
    }
    if (p.has_return_max) {
        c.return_max = c.has_return_max ? std::min(c.return_max, p.return_max) : p.return_max;
        c.has_return_max = true;
    }
    if (c.has_return_min && c.has_return_max && c.return_min > c.return_max)
        return empty("return_min");
    if (!p.return_one_of.empty()) {
        if (c.return_one_of.empty()) {
            c.return_one_of = p.return_one_of;
        } else {
            std::vector<std::string> both;
            for (const auto& v : c.return_one_of)
                if (std::find(p.return_one_of.begin(), p.return_one_of.end(), v) != p.return_one_of.end())
                    addOnce(both, v);
            if (both.empty()) return empty("return_one_of");
            c.return_one_of = std::move(both);
        }
    }
    c.return_non_empty = c.return_non_empty || p.return_non_empty;
    c.return_keys_non_null = c.return_keys_non_null || p.return_keys_non_null;
    c.return_keys_non_empty = c.return_keys_non_empty || p.return_keys_non_empty;
    c.return_not_null = c.return_not_null || p.return_not_null;
    unionInto(c.return_keys, p.return_keys);
    if (p.return_length_min >= 0)
        c.return_length_min = std::max(c.return_length_min, p.return_length_min);
    if (p.return_length_max >= 0)
        c.return_length_max = c.return_length_max < 0 ? p.return_length_max
                                                      : std::min(c.return_length_max, p.return_length_max);
    if (c.return_length_min >= 0 && c.return_length_max >= 0 && c.return_length_min > c.return_length_max)
        return empty("return_length_min");
    if (p.min_arity >= 0) c.min_arity = std::max(c.min_arity, p.min_arity);
    if (p.max_arity >= 0) c.max_arity = c.max_arity < 0 ? p.max_arity : std::min(c.max_arity, p.max_arity);
    if (c.min_arity >= 0 && c.max_arity >= 0 && c.min_arity > c.max_arity) return empty("min_arity");
    unionInto(c.must_call, p.must_call);
    unionInto(c.must_contain, p.must_contain);
    unionInto(c.must_satisfy, p.must_satisfy);
    unionInto(c.must_satisfy_args_json, p.must_satisfy_args_json);
    unionInto(c.requires_clauses, p.requires_clauses);
    unionInto(c.ensures_clauses, p.ensures_clauses);
    unionAll(c.must_produce, p.must_produce, [](const auto& a, const auto& b) {
        return a.args_json == b.args_json && a.expect_json == b.expect_json; });
    unionAll(c.must_derive_from, p.must_derive_from, [](const auto& a, const auto& b) {
        return a.return_key == b.return_key && a.params == b.params; });
    unionAll(c.must_vary, p.must_vary, [](const auto& a, const auto& b) {
        return a.key == b.key && a.across == b.across && a.fixtures_json == b.fixtures_json; });
    unionAll(c.must_differentiate, p.must_differentiate, [](const auto& a, const auto& b) {
        return a.input_a_json == b.input_a_json && a.input_b_json == b.input_b_json && a.key == b.key; });
    unionAll(c.must_handle_case, p.must_handle_case, [](const auto& a, const auto& b) {
        return a.inputs_json == b.inputs_json && a.expect == b.expect; });
    if (p.level != EnforcementLevel::NONE || c.level != EnforcementLevel::NONE) {
        const EnforcementLevel pe = p.level == EnforcementLevel::NONE ? p_default : p.level;
        const EnforcementLevel ce = c.level == EnforcementLevel::NONE ? c_default : c.level;
        c.level = stricterLevel(pe, ce);
    }
    return true;
}

static bool floorContracts(const ContractsConfig& parent, ContractsConfig& child, std::string& error) {
    if (parent.functions.empty()) return true;   // the parent's level governs no contract
    const EnforcementLevel child_default = child.level;
    child.level = stricterLevel(parent.level, child.level);
    if (parent.validate_inputs) child.validate_inputs = true;
    for (const auto& [name, pf] : parent.functions) {
        auto it = child.functions.find(name);
        if (it == child.functions.end()) {
            child.functions[name] = pf;
            continue;
        }
        if (!meetContract(pf, parent.level, it->second, child_default, name, error)) return false;
    }
    return true;
}

// X33: sequence detection on when either turns it on, every parent pattern
// kept. A side with no pattern list runs the built-in set, which listing any
// pattern replaces, so a parent relying on the built-ins has them listed for it.
// The built-ins enforce at their declared levels when either side says so.
static void floorSequences(const BehavioralSequenceConfig& parent, BehavioralSequenceConfig& child) {
    if (!parent.enabled) return;
    if (!child.enabled) { child = parent; return; }
    if (parent.default_pattern_enforcement == "declared")
        child.default_pattern_enforcement = "declared";
    if (parent.patterns.empty() && child.patterns.empty()) return;   // both run the built-ins
    const auto builtins = BehavioralSequenceDetector::builtInPatterns(child.default_pattern_enforcement);
    if (child.patterns.empty()) child.patterns = builtins;
    std::set<std::string> have;
    for (const auto& p : child.patterns) have.insert(sequencePatternKey(p));
    for (const auto& p : parent.patterns.empty() ? builtins : parent.patterns)
        if (have.insert(sequencePatternKey(p)).second) child.patterns.push_back(p);
}

// X33: prerequisites on when either checks them; every parent check kept.
static void floorPrerequisites(const PrerequisitesConfig& parent, PrerequisitesConfig& child) {
    if (!parent.enabled) return;
    if (!child.enabled) { child = parent; return; }
    for (const auto& pc : parent.checks) {
        bool have = false;
        for (const auto& cc : child.checks)
            have = have || (cc.type == pc.type && cc.name == pc.name && cc.required == pc.required &&
                             cc.level == pc.level && cc.message == pc.message);
        if (!have) child.checks.push_back(pc);
    }
}

// X33: telemetry on when either records it. A child that records nothing of
// its own takes the parent's settings; one that does keeps its file (or the
// parent's when it names none), with the parent's tamper evidence and decision
// snapshots kept on and its check deduplication off when the parent's is.
static void floorWebhook(const TelemetryOutputConfig& p, TelemetryOutputConfig& c);  // A327, below
static void floorTelemetry(const TelemetryOutputConfig& parent, TelemetryOutputConfig& child) {
    if (!parent.enabled) return;
    if (!child.enabled) { child = parent; return; }
    if (child.output_file.empty()) child.output_file = parent.output_file;
    if (parent.tamper_evidence.enabled && !child.tamper_evidence.enabled)
        child.tamper_evidence = parent.tamper_evidence;
    if (parent.decision_snapshots) child.decision_snapshots = true;
    if (!parent.deduplicate_checks) child.deduplicate_checks = false;
    floorWebhook(parent, child);
}

// X33: the audit trail at the higher level (none < basic < full; a level the
// writer does not know records like basic, since only "none" is read). A child
// with no trail of its own writes the parent's file; tamper evidence and
// provenance stay on when the parent's are, and each logged event stays logged.
static void floorAudit(const GovernanceRules& parent, GovernanceRules& child) {
    auto rank = [](const std::string& l) { return l == "none" ? 0 : l == "full" ? 2 : 1; };
    const auto& pa = parent.audit;
    auto& ca = child.audit;
    if (rank(pa.level) > 0) {
        if (rank(ca.level) == 0) ca.output_file = pa.output_file;
        if (rank(pa.level) > rank(ca.level)) ca.level = pa.level;
    }
    if (pa.tamper_evidence.enabled && !ca.tamper_evidence.enabled) ca.tamper_evidence = pa.tamper_evidence;
    if (pa.provenance.enabled && !ca.provenance.enabled) ca.provenance = pa.provenance;
    auto& cl = ca.log_events;
    const auto& pl = pa.log_events;
    cl.checks_passed = cl.checks_passed || pl.checks_passed;
    cl.checks_failed = cl.checks_failed || pl.checks_failed;
    cl.checks_warned = cl.checks_warned || pl.checks_warned;
    cl.overrides = cl.overrides || pl.overrides;
    cl.config_loaded = cl.config_loaded || pl.config_loaded;
    cl.execution_start = cl.execution_start || pl.execution_start;
    cl.execution_end = cl.execution_end || pl.execution_end;
    cl.polyglot_executed = cl.polyglot_executed || pl.polyglot_executed;
    cl.polyglot_timing = cl.polyglot_timing || pl.polyglot_timing;
    cl.taint_decisions = cl.taint_decisions || pl.taint_decisions;
    cl.contract_checks = cl.contract_checks || pl.contract_checks;
    // The legacy flat copy the loader writes beside it. (The flat audit_level
    // copy and getAuditLevel(), read by nothing since bcf647a0, were removed
    // 2026-12-21 by the owner's decision; the flat tamper_evidence copy is read
    // only by GovernanceEngine::isTamperEvidenceEnabled(), which nothing calls.)
    child.tamper_evidence = ca.tamper_evidence.enabled;
}

// ---------------------------------------------------------------------------
// A327 (the owner's decisions of 2026-12-21): the sections #436 left -- CDD,
// the circuit breaker and output admissibility, same-named agents, the
// simple checks' pattern lists, require_set_e and the webhook. A switch is on
// when either config turns it on, a level the stricter, a blocked list the
// union, an allow list what both admit; a number takes the value the reload
// ratchet calls stricter, by its declared-order row (fd) or, where the ratchet
// compares it in its own code, by that code's direction (cited per line). A
// setting the ratchet holds `fixed` (event_feed, the windows, the step-up
// texts) or names no direction for stays the child's, and so does an agent's
// resource budget (max_turns, max_total_tokens, max_tokens, risk_budget,
// timeout_seconds, thinking_budget), as `limits` does (2026-10-25).

// The declared-order row for a dotted key; nullptr when there is none.
// tests/governance_v4/test_extends_floor_rest.sh ER-00 fails on an fd() key
// with no row, and on a directed CDD or breaker row no fd() names.
static const DeclaredOrderEntry* declaredEntryFor(const char* path) {
    for (const DeclaredOrderEntry* e = kDeclaredOrders; e->path; ++e)
        if (std::string(e->path) == path) return e;
    return nullptr;
}

static nlohmann::json floorJson(double v) { return v; }
static nlohmann::json floorJson(int v) { return v; }
static nlohmann::json floorJson(bool v) { return v; }
static nlohmann::json floorJson(const std::string& v) { return v; }

// The child takes the parent's value when the declared order calls it tighter.
template <class T>
static void fd(const char* path, const T& parent, T& child) {
    const DeclaredOrderEntry* e = declaredEntryFor(path);
    if (!e) return;
    if (compareDeclared(*e, floorJson(child), floorJson(parent)) == -1) child = parent;
}
// A level row: A98's level rule (stricterLevel), which also reads a level the
// check runs at as NONE (an unknown string) as the loosest.
static void fd(const char* path, EnforcementLevel parent, EnforcementLevel& child) {
    const DeclaredOrderEntry* e = declaredEntryFor(path);
    if (!e || e->order != DeclaredOrder::Level) return;
    child = stricterLevel(parent, child);
}

// A count where 0 (or less) means no limit, the loosest: the smaller positive.
static void lowerOrUnlimited(int parent, int& child) {
    if (parent > 0 && (child <= 0 || parent < child)) child = parent;
}

static void floorContextDrift(const ContextDriftConfig& p, ContextDriftConfig& c) {
    if (!p.enabled) return;
    if (!c.enabled) { c = p; return; }
    fd("context_drift.level", p.level, c.level);
    fd("context_drift.coherence_threshold", p.coherence_threshold, c.coherence_threshold);
    fd("context_drift.check_interval_turns", p.check_interval_turns, c.check_interval_turns);
    fd("context_drift.adaptive_baseline_sensitivity", p.adaptive_baseline_sensitivity, c.adaptive_baseline_sensitivity);
    fd("context_drift.temporal_decay_enabled", p.temporal_decay_enabled, c.temporal_decay_enabled);
    fd("context_drift.temporal_decay_per_minute", p.temporal_decay_per_minute, c.temporal_decay_per_minute);
    fd("context_drift.temporal_decay_grace_minutes", p.temporal_decay_grace_minutes, c.temporal_decay_grace_minutes);
    fd("context_drift.response_min_output_tokens", p.thresholds.response_min_output_tokens, c.thresholds.response_min_output_tokens);
    const auto& pt = p.thresholds;
    auto& ct = c.thresholds;
    fd("context_drift.thresholds.response_quality_min_ratio", pt.response_quality_min_ratio, ct.response_quality_min_ratio);
    fd("context_drift.thresholds.thinking_collapse_ratio", pt.thinking_collapse_ratio, ct.thinking_collapse_ratio);
    fd("context_drift.thresholds.semantic_stability_min_overlap", pt.semantic_stability_min_overlap, ct.semantic_stability_min_overlap);
    fd("context_drift.thresholds.mandate_alignment_min", pt.mandate_alignment_min, ct.mandate_alignment_min);
    fd("context_drift.thresholds.instruction_recall_min", pt.instruction_recall_min, ct.instruction_recall_min);
    fd("context_drift.thresholds.entity_context_min_overlap", pt.entity_context_min_overlap, ct.entity_context_min_overlap);
    fd("context_drift.thresholds.tool_result_recall_min", pt.tool_result_recall_min, ct.tool_result_recall_min);
    fd("context_drift.thresholds.context_growth_factor", pt.context_growth_factor, ct.context_growth_factor);
    fd("context_drift.thresholds.persona_deviation_factor", pt.persona_deviation_factor, ct.persona_deviation_factor);
    fd("context_drift.thresholds.instruction_conflict_topic_overlap", pt.instruction_conflict_topic_overlap, ct.instruction_conflict_topic_overlap);
    fd("context_drift.thresholds.prompt_compliance_mandate_min", pt.prompt_compliance_mandate_min, ct.prompt_compliance_mandate_min);
    fd("context_drift.thresholds.prompt_compliance_response_min_tokens", pt.prompt_compliance_response_min_tokens, ct.prompt_compliance_response_min_tokens);
    fd("context_drift.thresholds.repeated_failure_count", pt.repeated_failure_count, ct.repeated_failure_count);
    const auto& pw = p.weights;
    auto& cw = c.weights;
    fd("context_drift.weights.capability_underutilization", pw.capability_underutilization, cw.capability_underutilization);
    fd("context_drift.weights.circular", pw.circular, cw.circular);
    fd("context_drift.weights.claim_result_reconciliation", pw.claim_result_reconciliation, cw.claim_result_reconciliation);
    fd("context_drift.weights.context_growth", pw.context_growth, cw.context_growth);
    fd("context_drift.weights.contradiction", pw.contradiction, cw.contradiction);
    fd("context_drift.weights.entity_consistency", pw.entity_consistency, cw.entity_consistency);
    fd("context_drift.weights.instruction_conflict", pw.instruction_conflict, cw.instruction_conflict);
    fd("context_drift.weights.instruction_recall", pw.instruction_recall, cw.instruction_recall);
    fd("context_drift.weights.mandate_alignment", pw.mandate_alignment, cw.mandate_alignment);
    fd("context_drift.weights.persona_fingerprint", pw.persona_fingerprint, cw.persona_fingerprint);
    fd("context_drift.weights.plan_drift", pw.plan_drift, cw.plan_drift);
    fd("context_drift.weights.prompt_compliance", pw.prompt_compliance, cw.prompt_compliance);
    fd("context_drift.weights.repeated_failure", pw.repeated_failure, cw.repeated_failure);
    fd("context_drift.weights.response_degenerate", pw.response_degenerate, cw.response_degenerate);
    fd("context_drift.weights.claim_validation", pw.claim_validation, cw.claim_validation);
    fd("context_drift.weights.response_quality", pw.response_quality, cw.response_quality);
    fd("context_drift.weights.response_repetition", pw.response_repetition, cw.response_repetition);
    fd("context_drift.weights.scope_creep", pw.scope_creep, cw.scope_creep);
    fd("context_drift.weights.semantic_stability", pw.semantic_stability, cw.semantic_stability);
    fd("context_drift.weights.thinking_collapse", pw.thinking_collapse, cw.thinking_collapse);
    fd("context_drift.weights.tool_chain_integrity", pw.tool_chain_integrity, cw.tool_chain_integrity);
    fd("context_drift.weights.validation_outcome", pw.validation_outcome, cw.validation_outcome);
    fd("context_drift.weights.vocabulary_contraction", pw.vocabulary_contraction, cw.vocabulary_contraction);

    // The directions checkRatchetViolation() compares in its own code.
    c.rate_normalized = c.rate_normalized && p.rate_normalized;          // true dilutes penalties
    c.rate_normalized_floor = std::max(c.rate_normalized_floor, p.rate_normalized_floor);
    lowerOrUnlimited(p.adaptive_absorption_limit, c.adaptive_absorption_limit);
    c.coherence_natural_healing = std::min(c.coherence_natural_healing, p.coherence_natural_healing);
    c.coherence_recovery_amount = std::min(c.coherence_recovery_amount, p.coherence_recovery_amount);
    c.coherence_recovery_cap = std::min(c.coherence_recovery_cap, p.coherence_recovery_cap);
    c.coherence_healing_damage_fraction =
        std::min(c.coherence_healing_damage_fraction, p.coherence_healing_damage_fraction);
    c.validation_recovery_amount = std::min(c.validation_recovery_amount, p.validation_recovery_amount);
    ct.persona_baseline_adaptive = ct.persona_baseline_adaptive && pt.persona_baseline_adaptive;
    ct.entropy_baseline_adaptive = ct.entropy_baseline_adaptive && pt.entropy_baseline_adaptive;
    ct.vocab_contraction_agent_events_only =
        ct.vocab_contraction_agent_events_only && pt.vocab_contraction_agent_events_only;
    // Each signal on when either turns it on; excluding infrastructure errors
    // shrinks what repeated_failures sees, so it holds only when both exclude.
    for (int si = 0; si < NUM_CDD_SIGNALS; si++) {
        bool* cs = cddSignalPtr(c.signals, si);
        if (cs && cddSignalValue(p.signals, si)) *cs = true;
    }
    c.signals.exclude_infrastructure_errors =
        c.signals.exclude_infrastructure_errors && p.signals.exclude_infrastructure_errors;

    const auto& prc = p.reality_checkpoint;
    auto& crc = c.reality_checkpoint;
    if (prc.enabled) {
        if (!crc.enabled) {
            crc = prc;
        } else {
            fd("context_drift.reality_checkpoint.level", prc.level, crc.level);
            fd("context_drift.reality_checkpoint.pressure_threshold", prc.pressure_threshold, crc.pressure_threshold);
            fd("context_drift.reality_checkpoint.sustained_turns_required", prc.sustained_turns_required, crc.sustained_turns_required);
            fd("context_drift.reality_checkpoint.min_turns_between_checkpoints", prc.min_turns_between_checkpoints, crc.min_turns_between_checkpoints);
        }
    }
}

// The rank checkRatchetViolation() gives output_admissibility.action and
// on_undetermined (a higher rank holds more back).
static int oaActionRank(const std::string& a) {
    return a == "block" ? 3 : a == "quarantine" ? 2 : a == "attest" ? 1 : 0;
}
static int oaUndeterminedRank(const std::string& a) {
    return a == "block" ? 3 : a == "quarantine" ? 2 : 1;
}

// Output admissibility runs only while the breaker is on (agent_impl.cpp reads
// circuit_breaker.enabled first), so the parent's counts only with its breaker.
static void floorCircuitBreaker(const CircuitBreakerConfig& p, CircuitBreakerConfig& c) {
    if (!p.enabled) return;
    if (!c.enabled) {
        const auto own_oa = c.output_admissibility;   // floored below, not replaced
        c = p;
        c.output_admissibility = own_oa;
    } else {
        fd("circuit_breaker.elevated_threshold", p.elevated_threshold, c.elevated_threshold);
        fd("circuit_breaker.elevated_sustained", p.elevated_sustained, c.elevated_sustained);
        fd("circuit_breaker.high_threshold", p.high_threshold, c.high_threshold);
        fd("circuit_breaker.high_sustained", p.high_sustained, c.high_sustained);
        fd("circuit_breaker.critical_threshold", p.critical_threshold, c.critical_threshold);
        fd("circuit_breaker.critical_sustained", p.critical_sustained, c.critical_sustained);
        fd("circuit_breaker.step_up_enabled", p.step_up_enabled, c.step_up_enabled);
        fd("circuit_breaker.step_up_at_level", p.step_up_at_level, c.step_up_at_level);
        fd("circuit_breaker.step_up_keyword_threshold", p.step_up_keyword_threshold, c.step_up_keyword_threshold);
        fd("circuit_breaker.step_up_contextual_threshold", p.step_up_contextual_threshold, c.step_up_contextual_threshold);
        fd("circuit_breaker.step_up_min_words", p.step_up_min_words, c.step_up_min_words);
        fd("circuit_breaker.step_up_cooldown_turns", p.step_up_cooldown_turns, c.step_up_cooldown_turns);
        // The ratchet's own code: fewer calm turns before stepping down, a
        // level effect switched off, the sub-OA ladder removed and more
        // failed challenges tolerated each loosen.
        c.deescalate_sustained = std::max(c.deescalate_sustained, p.deescalate_sustained);
        c.level_effects.elevated_cdd_every_turn =
            c.level_effects.elevated_cdd_every_turn || p.level_effects.elevated_cdd_every_turn;
        c.level_effects.high_advisory_to_soft =
            c.level_effects.high_advisory_to_soft || p.level_effects.high_advisory_to_soft;
        c.step_up_on_inadmissible = c.step_up_on_inadmissible || p.step_up_on_inadmissible;
        c.max_challenge_failures = std::min(c.max_challenge_failures, p.max_challenge_failures);
    }

    const auto& po = p.output_admissibility;
    auto& co = c.output_admissibility;
    if (!po.enabled) return;
    if (!co.enabled) { co = po; return; }
    co.threshold = std::max(co.threshold, po.threshold);
    if (oaActionRank(po.action) > oaActionRank(co.action)) co.action = po.action;
    if (oaUndeterminedRank(po.on_undetermined) > oaUndeterminedRank(co.on_undetermined))
        co.on_undetermined = po.on_undetermined;
    fd("circuit_breaker.output_admissibility.level", po.level, co.level);
    if (po.inadmissible_history == "exclude") co.inadmissible_history = "exclude";
    co.gate_tool_calls = co.gate_tool_calls || po.gate_tool_calls;
    lowerOrUnlimited(po.max_quarantine_streak, co.max_quarantine_streak);
    co.require_corroboration = std::min(co.require_corroboration, po.require_corroboration);
}

// An agent's action matrix under `extends`. A non-empty matrix denies every
// action it does not list, except that ENV_READ/ENV_WRITE are governed only
// when the matrix lists one of them (A101's opt-in); an empty one denies
// nothing. The merged matrix allows an action only when both allow it. Returns
// false when that cannot be written: no action left in a matrix that must
// deny some (an empty list would mean unrestricted), or ENV governed with
// neither ENV action allowed.
static bool floorAgentActions(const std::vector<std::string>& p, std::vector<std::string>& c) {
    if (p.empty()) return true;
    auto isEnv = [](const std::string& a) { return a == "ENV_READ" || a == "ENV_WRITE"; };
    auto listed = [](const std::vector<std::string>& v, const std::string& a) {
        return std::find(v.begin(), v.end(), a) != v.end();
    };
    auto governsEnv = [&](const std::vector<std::string>& v) {
        return std::any_of(v.begin(), v.end(), isEnv);
    };
    auto envAllowed = [&](const std::vector<std::string>& v, const std::string& a) {
        return !governsEnv(v) || listed(v, a);
    };
    std::vector<std::string> out;
    if (c.empty()) {
        for (const auto& a : p) if (!isEnv(a)) addOnce(out, a);
    } else {
        for (const auto& a : c) if (!isEnv(a) && listed(p, a)) addOnce(out, a);
    }
    const bool env_governed = governsEnv(p) || governsEnv(c);
    bool env_any = false;
    for (const char* a : {"ENV_READ", "ENV_WRITE"}) {
        if (env_governed && envAllowed(p, a) && envAllowed(c, a)) { addOnce(out, a); env_any = true; }
    }
    if (out.empty()) return false;
    if (env_governed && !env_any) return false;
    c = out;
    return true;
}

static void floorAgents(const GovernanceRules& base, GovernanceRules& child, const Admits& path_admits,
                        std::vector<std::string>& disjoint) {
    for (auto& ca : child.agents) {
        const AgentConfig* pa = nullptr;
        for (const auto& a : base.agents) if (a.name == ca.name) { pa = &a; break; }
        if (!pa) continue;
        const std::string key = "agents." + ca.name;
        // Each switch allowed only when both allow. A role that never set
        // shell_allowed / network_allowed follows global policy.
        if (pa->shell_allowed_set && !pa->shell_allowed) { ca.shell_allowed = false; ca.shell_allowed_set = true; }
        if (pa->network_allowed_set && !pa->network_allowed) { ca.network_allowed = false; ca.network_allowed_set = true; }
        if (!(pa->shell_content_allowed_set && pa->shell_content_allowed)) ca.shell_content_allowed = false;
        ca.tools_enabled = ca.tools_enabled && pa->tools_enabled;
        {   // the tool allowlist: empty admits no tool
            std::vector<std::string> both;
            for (const auto& t : ca.tools)
                if (std::find(pa->tools.begin(), pa->tools.end(), t) != pa->tools.end()) addOnce(both, t);
            ca.tools = both;
        }
        if (!floorAgentActions(pa->allowed_actions, ca.allowed_actions))
            disjoint.push_back(key + ".allowed_actions");
        unionInto(ca.blocked_paths, pa->blocked_paths);
        if (!meetAllowlist(ca.allowed_paths, pa->allowed_paths, path_admits))
            disjoint.push_back(key + ".allowed_paths");
        unionInto(ca.blocked_languages, pa->blocked_languages);
        if (!pa->allowed_languages.empty()) {
            if (ca.allowed_languages.empty()) {
                ca.allowed_languages = pa->allowed_languages;
            } else {
                std::vector<std::string> kept;
                for (const auto& l : ca.allowed_languages)
                    if (naab::lang::languageListAdmits(pa->allowed_languages, l)) addOnce(kept, l);
                ca.allowed_languages = kept;
                if (kept.empty()) disjoint.push_back(key + ".allowed_languages");
            }
        }
        // A signal the parent's role has on stays on for the child's role
        // (its override, else the global switch, which is floored above).
        if (base.context_drift.enabled) {
            for (int si = 0; si < NUM_CDD_SIGNALS; si++) {
                const char* sk = kCddSignalKeys[si];
                auto po = pa->context_drift_signals.find(sk);
                const bool p_on = po != pa->context_drift_signals.end()
                    ? po->second : cddSignalValue(base.context_drift.signals, si);
                auto co = ca.context_drift_signals.find(sk);
                const bool c_on = co != ca.context_drift_signals.end()
                    ? co->second : cddSignalValue(child.context_drift.signals, si);
                if (p_on && !c_on) ca.context_drift_signals[sk] = true;
            }
        }
        // Declared orders.
        unionInto(ca.output_contract.required_fields, pa->output_contract.required_fields);
        fd("agents.<name>.output_contract.level", pa->output_contract.level, ca.output_contract.level);
        fd("agents.<name>.rate_limit.delay_between_calls_ms", pa->rate_limit.delay_between_calls_ms,
           ca.rate_limit.delay_between_calls_ms);
        fd("agents.<name>.rate_limit.requests_per_minute", pa->rate_limit.requests_per_minute,
           ca.rate_limit.requests_per_minute);
        fd("agents.<name>.tool_result_max_chars", pa->tool_result_max_chars, ca.tool_result_max_chars);
        fd("agents.<name>.tool_result_max_total_chars", pa->tool_result_max_total_chars,
           ca.tool_result_max_total_chars);
        fd("agents.<name>.tool_timeout_seconds", pa->tool_timeout_seconds, ca.tool_timeout_seconds);
        // The ratchet's own code, for the controls (the owner's split): a
        // longer or removed lease, more tool calls or loop turns, more
        // proposal candidates, a wider or unlimited context window and a
        // lower or removed token floor each loosen.
        lowerOrUnlimited(pa->standing_lease_turns, ca.standing_lease_turns);
        lowerOrUnlimited(pa->standing_lease_seconds, ca.standing_lease_seconds);
        lowerOrUnlimited(pa->context_window, ca.context_window);
        ca.max_tool_calls_per_turn = std::min(ca.max_tool_calls_per_turn, pa->max_tool_calls_per_turn);
        ca.max_tool_loop_turns = std::min(ca.max_tool_loop_turns, pa->max_tool_loop_turns);
        ca.propose_candidates_max = std::min(ca.propose_candidates_max, pa->propose_candidates_max);
        ca.min_tokens = std::max(ca.min_tokens, pa->min_tokens);
    }
}

// The patterns a simple check matches (governance_checks.cpp: its built-in
// list, or `patterns` when given, plus custom_patterns). A child's `patterns`
// replaces the built-in list, so under a parent that uses it the child's
// entries move to custom_patterns; the parent's own entries are added there.
template <class C>
static void floorSimplePatterns(const C& p, C& c) {
    if (!p.enabled) return;
    if (p.patterns.empty() && !c.patterns.empty()) {
        unionInto(c.custom_patterns, c.patterns);
        c.patterns.clear();
    }
    unionInto(c.custom_patterns, p.patterns);
    unionInto(c.custom_patterns, p.custom_patterns);
}

// The webhook: a child that forwards keeps its own URL (the owner's decision,
// as X33 kept a child's telemetry file); one that does not takes the parent's
// with its credential setting. The knobs the evidence ratchet compares take
// the stricter value: more retries, longer timeouts and drain, and a larger
// queue, an unbounded one (<= 0) the largest.
static void floorWebhook(const TelemetryOutputConfig& p, TelemetryOutputConfig& c) {
    if (p.webhook_url.empty()) return;
    if (c.webhook_url.empty()) {
        c.webhook_url = p.webhook_url;
        c.webhook_auth_header = p.webhook_auth_header;
        c.webhook_auth_env = p.webhook_auth_env;
        c.webhook_auth_variable_unset = p.webhook_auth_variable_unset;
        c.forward_batch_size = p.forward_batch_size;
    }
    c.forward_retry_count = std::max(c.forward_retry_count, p.forward_retry_count);
    c.forward_timeout_ms = std::max(c.forward_timeout_ms, p.forward_timeout_ms);
    c.forward_shutdown_drain_ms = std::max(c.forward_shutdown_drain_ms, p.forward_shutdown_drain_ms);
    if (p.forward_buffer_max <= 0) c.forward_buffer_max = p.forward_buffer_max;
    else if (c.forward_buffer_max > 0) c.forward_buffer_max = std::max(c.forward_buffer_max, p.forward_buffer_max);
}

// A path entry as the gate resolves it: against the directory of the config the
// program runs under (resolvePolicyPath).
static std::function<std::string(const std::string&)> pathEntryResolver(const std::string& run_dir) {
    return [run_dir](const std::string& p) -> std::string {
        if (p.empty()) return "";   // names no path (pathPrefixMatch)
        try {
            std::string s = platform::realName(run_dir.empty() ? p : platform::pathFrom(run_dir, p));
            std::replace(s.begin(), s.end(), '\\', '/');
            return s;
        } catch (...) {
            return "";
        }
    };
}

// The longest matching entry wins (decidePathAccess), so an allowed entry
// more specific than a blocked one is an exception to it: a child's
// `allowed_paths: ["vault/inner/"]` under its parent's `blocked_paths:
// ["vault/"]` opened vault/inner/ (measured by the property harness). An
// allowed entry the PARENT's own rule refuses is blocked here too, at the
// same specificity, where ties deny; an exception the parent itself made
// (its own allowed entry inside its own blocked one) is kept.
static void blockWhatParentRefuses(const FilesystemCapability& parent, FilesystemCapability& merged,
                                   const std::function<std::string(const std::string&)>& resolve) {
    for (const auto& a : std::vector<std::string>(merged.allowed_paths)) {
        const std::string ra = resolve(a);
        if (ra.empty()) continue;
        const PathVerdict v = decidePathAccess(ra, parent.allowed_paths, parent.blocked_paths,
                                               PathPrecedence::LongestPrefixWins, resolve);
        if (v.result != PathVerdict::Result::Allow) addOnce(merged.blocked_paths, a);
    }
}

bool GovernanceEngine::applyExtendsFloor(const GovernanceRules& parent, GovernanceRules& child,
                                         const std::string& run_dir, std::string& error) {
    // The parent as it is ENFORCED: the minimum-level rule raises an advisory
    // no_secrets or no_pii (and four heuristics) to soft on every load, so a
    // parent's advisory is a soft block, and a child's detect must not be
    // compared with the advisory it was written as.
    GovernanceRules effective = parent;
    enforceMinimumLevelsOnRules(effective);
    const GovernanceRules& base = effective;
    std::vector<std::string> disjoint;  // allow lists that admit nothing in common
    auto& cc = child.capabilities;
    const auto& bc = base.capabilities;

    // --- Switches: allowed only when both allow. Both mirror copies are
    // written (reconcileCapabilityMirrors reads either way).
    cc.shell.enabled = cc.shell.enabled && bc.shell.enabled;
    child.shell_allowed = child.shell_allowed && base.shell_allowed;
    cc.network.enabled = cc.network.enabled && bc.network.enabled;
    child.network_allowed = child.network_allowed && base.network_allowed;
    for (std::string* m : {&cc.filesystem.mode, &child.filesystem_mode}) {
        for (const std::string* p : {&bc.filesystem.mode, &base.filesystem_mode}) {
            if (!p->empty() && fsModeStrictnessRank(*p) < fsModeStrictnessRank(*m)) *m = *p;
        }
    }
    cc.env_vars.read = cc.env_vars.read && bc.env_vars.read;
    cc.env_vars.write = cc.env_vars.write && bc.env_vars.write;
    if (bc.network.https_only) cc.network.https_only = true;
    if (base.manifest.required) child.manifest.required = true;
    if (base.scansModelOutputForSecrets()) {
        // On, and at the parent's level at least: the scan enforces at the
        // flat no_secrets_level whether or not no_secrets itself is on, so a
        // child's `"no_secrets": "detect"` made a parent's hard scan catchable.
        child.model_output_scan_inherited = true;
        const EnforcementLevel lvl = stricterLevel(base.no_secrets_level, child.no_secrets_level);
        child.no_secrets_level = lvl;
        child.code_quality.no_secrets.level =
            stricterLevel(lvl, child.code_quality.no_secrets.level);
    }

    floorFunctionScopes(base, child);   // X15

    // X32: named by neither the merge nor the floor, so even an EMPTY child
    // dropped them. Symlink imports allowed only when both allow them; the ports
    // an allow list where EMPTY means every port, so what both admit.
    cc.filesystem.allow_symlinks = cc.filesystem.allow_symlinks && bc.filesystem.allow_symlinks;
    cc.filesystem.reject_hardlinks = cc.filesystem.reject_hardlinks || bc.filesystem.reject_hardlinks;
    cc.network.ignore_operator_proxy = cc.network.ignore_operator_proxy || bc.network.ignore_operator_proxy;
    if (!bc.network.allowed_ports.empty()) {
        if (cc.network.allowed_ports.empty()) {
            cc.network.allowed_ports = bc.network.allowed_ports;
        } else {
            std::vector<int> both;
            for (int port : cc.network.allowed_ports)
                if (std::find(bc.network.allowed_ports.begin(), bc.network.allowed_ports.end(), port) !=
                        bc.network.allowed_ports.end() &&
                    std::find(both.begin(), both.end(), port) == both.end())
                    both.push_back(port);
            cc.network.allowed_ports = both;
            if (both.empty()) disjoint.push_back("capabilities.network.allowed_ports");
        }
    }

    // --- Blocked lists: the union.
    unionInto(cc.shell.blocked_commands, bc.shell.blocked_commands);
    unionInto(cc.env_vars.blocked_read, bc.env_vars.blocked_read);
    unionInto(cc.env_vars.blocked_write, bc.env_vars.blocked_write);
    unionInto(cc.env_vars.blocked_subprocess_vars, bc.env_vars.blocked_subprocess_vars);
    unionInto(cc.env_vars.blocked_subprocess_prefixes, bc.env_vars.blocked_subprocess_prefixes);
    unionInto(cc.filesystem.blocked_paths, bc.filesystem.blocked_paths);
    unionInto(cc.network.blocked_hosts, bc.network.blocked_hosts);
    child.blocked_languages.insert(base.blocked_languages.begin(), base.blocked_languages.end());
    for (const auto& [lang, mods] : base.restrictions.imports.blocked) {
        unionInto(child.restrictions.imports.blocked[lang], mods);
    }

    // --- Allow lists: what both admit, by each gate's own matching rule.
    const Admits env_admits = [](const std::string& e, const std::vector<std::string>& list) {
        for (const auto& l : list) if (envNameEquals(e, l)) return true;
        return false;
    };
    if (!meetAllowlist(cc.env_vars.allowed_read, bc.env_vars.allowed_read, env_admits))
        disjoint.push_back("capabilities.env_vars.allowed_read");
    if (!meetAllowlist(cc.env_vars.allowed_write, bc.env_vars.allowed_write, env_admits))
        disjoint.push_back("capabilities.env_vars.allowed_write");

    const auto resolve = pathEntryResolver(run_dir);
    const Admits path_admits = [&resolve](const std::string& e, const std::vector<std::string>& list) {
        const std::string re = resolve(e);
        if (re.empty()) return false;
        for (const auto& l : list) if (pathPrefixMatch(re, resolve(l))) return true;
        return false;
    };
    if (!meetAllowlist(cc.filesystem.allowed_paths, bc.filesystem.allowed_paths, path_admits))
        disjoint.push_back("capabilities.filesystem.allowed_paths");
    blockWhatParentRefuses(bc.filesystem, cc.filesystem, resolve);

    const Admits host_admits = [](const std::string& e, const std::vector<std::string>& list) {
        return naab::net::hostMatchesAny(e, list);
    };
    if (!meetAllowlist(cc.network.allowed_hosts, bc.network.allowed_hosts, host_admits))
        disjoint.push_back("capabilities.network.allowed_hosts");

    if (!base.allowed_languages.empty()) {
        if (child.allowed_languages.empty()) {
            child.allowed_languages = base.allowed_languages;
        } else {
            std::unordered_set<std::string> kept;
            for (const auto& l : child.allowed_languages)
                if (naab::lang::languageListAdmits(base.allowed_languages, l)) kept.insert(l);
            child.allowed_languages = kept;
            if (kept.empty()) disjoint.push_back("languages.allowed");
        }
    }
    child.languages.allowed = child.allowed_languages;   // the mirror the loader keeps
    child.languages.blocked = child.blocked_languages;

    // --- The subprocess scrub: allowlist mode is the stricter, and its pass
    // list (where empty passes only the essential names) is what both grant.
    const bool parent_allowlist = bc.env_vars.subprocess_scrub_mode == "allowlist";
    const bool child_allowlist = cc.env_vars.subprocess_scrub_mode == "allowlist";
    if (parent_allowlist && child_allowlist) {
        meetExemptions(cc.env_vars.allowed_subprocess_vars, bc.env_vars.allowed_subprocess_vars,
                       exactAdmits);
    } else if (parent_allowlist) {
        cc.env_vars.subprocess_scrub_mode = "allowlist";
        cc.env_vars.allowed_subprocess_vars = bc.env_vars.allowed_subprocess_vars;
    }

    // --- Checks: each switch on when either turns it on, the stricter level.
    auto& q = child.code_quality;
    const auto& bq = base.code_quality;
    const bool pii_both = bq.no_pii.enabled && q.no_pii.enabled;
    floorCheck(bq.no_secrets, q.no_secrets);
    floorCheck(bq.no_placeholders, q.no_placeholders);
    if (bq.no_placeholders.enabled)     // X33: the markers a parent adds
        unionInto(q.no_placeholders.custom_markers, bq.no_placeholders.custom_markers);
    floorCheck(bq.no_hardcoded_results, q.no_hardcoded_results);
    floorCheck(bq.no_pii, q.no_pii);
    floorCheck(bq.no_temporary_code, q.no_temporary_code);
    floorCheck(bq.no_simulation_markers, q.no_simulation_markers);
    floorCheck(bq.no_mock_data, q.no_mock_data);
    floorCheck(bq.no_apologetic_language, q.no_apologetic_language);
    floorCheck(bq.no_dead_code, q.no_dead_code);
    floorCheck(bq.no_debug_artifacts, q.no_debug_artifacts);
    floorCheck(bq.no_unsafe_deserialization, q.no_unsafe_deserialization);
    floorCheck(bq.no_sql_injection, q.no_sql_injection);
    floorCheck(bq.no_path_traversal, q.no_path_traversal);
    // X33 / A327: the patterns a parent matches, the child matches too.
    floorSimplePatterns(bq.no_temporary_code, q.no_temporary_code);
    floorSimplePatterns(bq.no_simulation_markers, q.no_simulation_markers);
    floorSimplePatterns(bq.no_dead_code, q.no_dead_code);
    floorSimplePatterns(bq.no_debug_artifacts, q.no_debug_artifacts);
    floorSimplePatterns(bq.no_unsafe_deserialization, q.no_unsafe_deserialization);
    floorSimplePatterns(bq.no_sql_injection, q.no_sql_injection);
    floorSimplePatterns(bq.no_path_traversal, q.no_path_traversal);
    floorCheck(bq.no_hardcoded_urls, q.no_hardcoded_urls);
    floorCheck(bq.no_hardcoded_ips, q.no_hardcoded_ips);
    floorCheck(bq.max_complexity, q.max_complexity);
    floorCheck(bq.encoding, q.encoding);
    floorCheck(bq.no_oversimplification, q.no_oversimplification);
    floorCheck(bq.no_incomplete_logic, q.no_incomplete_logic);
    floorCheck(bq.no_hallucinated_apis, q.no_hallucinated_apis);
    floorCheck(bq.complexity_floor, q.complexity_floor);
    floorSwitch(bq.duplicate_calls, q.duplicate_calls);
    floorSwitch(bq.polyglot_try_catch, q.polyglot_try_catch);
    floorCheck(bq.semantic_checks, q.semantic_checks);
    floorCheck(bq.intent_validation, q.intent_validation);
    floorCheck(bq.drift_detection, q.drift_detection);
    if (pii_both) {
        // Which PII kinds are looked for are switches too; the allowlist is
        // an exemption list (regexes, compared as written).
        q.no_pii.detect_ssn = q.no_pii.detect_ssn || bq.no_pii.detect_ssn;
        q.no_pii.detect_credit_card = q.no_pii.detect_credit_card || bq.no_pii.detect_credit_card;
        q.no_pii.detect_email = q.no_pii.detect_email || bq.no_pii.detect_email;
        q.no_pii.detect_phone = q.no_pii.detect_phone || bq.no_pii.detect_phone;
        q.no_pii.detect_ip_address = q.no_pii.detect_ip_address || bq.no_pii.detect_ip_address;
        q.no_pii.detect_drivers_license = q.no_pii.detect_drivers_license || bq.no_pii.detect_drivers_license;
        q.no_pii.detect_passport = q.no_pii.detect_passport || bq.no_pii.detect_passport;
        q.no_pii.detect_iban = q.no_pii.detect_iban || bq.no_pii.detect_iban;
        q.no_pii.detect_medical_record = q.no_pii.detect_medical_record || bq.no_pii.detect_medical_record;
        meetExemptions(q.no_pii.allowlist_patterns, bq.no_pii.allowlist_patterns, exactAdmits);
    }
    // The flat copies the shorthand writes (reconcileCodeQualityMirrors makes
    // the pairs agree after enforceMinimumLevels()).
    if (base.no_secrets) child.no_secrets = true;
    if (base.no_placeholders) child.no_placeholders = true;
    if (base.no_hardcoded_results) child.no_hardcoded_results = true;
    if (base.restrict_dangerous_calls) child.restrict_dangerous_calls = true;
    if (base.require_error_handling) child.require_error_handling = true;
    if (base.require_main_block) child.require_main_block = true;

    auto& r = child.restrictions;
    const auto& br = base.restrictions;
    floorCheck(br.dangerous_calls, r.dangerous_calls);
    if (br.dangerous_calls.enabled)     // X33: the names a parent adds
        unionInto(r.dangerous_calls.blocklist_extra, br.dangerous_calls.blocklist_extra);
    floorCheck(br.shell_injection, r.shell_injection);
    floorCheck(br.imports, r.imports);
    // X33: a parent's import allowlist holds. A child in blocklist mode had no
    // list in force, so it takes the parent's; a child with its own list keeps,
    // per language, what both admit (a language only the parent lists, the
    // parent's list).
    if (br.imports.enabled && br.imports.mode == "allowlist") {
        if (r.imports.mode != "allowlist") {
            r.imports.mode = "allowlist";
            r.imports.allowed = br.imports.allowed;
        } else {
            for (const auto& [plang, plist] : br.imports.allowed) {
                const std::string canon = naab::lang::canonicalLanguage(plang);
                bool found = false;
                for (auto& [clang, clist] : r.imports.allowed) {
                    if (naab::lang::canonicalLanguage(clang) != canon) continue;
                    found = true;
                    meetImportList(clist, plist, governance::importNameSeparator(canon));
                }
                if (!found) r.imports.allowed[plang] = plist;
            }
        }
    }
    floorCheck(br.data_exfiltration, r.data_exfiltration);
    floorCheck(br.resource_abuse, r.resource_abuse);
    floorCheck(br.privilege_escalation, r.privilege_escalation);
    floorCheck(br.information_disclosure, r.information_disclosure);
    floorCheck(br.code_injection, r.code_injection);
    floorCheck(br.crypto, r.crypto);
    floorCheck(br.vcs_secret_extraction, r.vcs_secret_extraction);
    floorCheck(br.obfuscation, r.obfuscation);
    // X33: a parent that requires JSON from foreign code holds the child to it.
    // checkPolyglotOutput() reads the legacy flat copy, which the merge never
    // named, so both copies are written.
    if (base.polyglot_output == "json" || br.polyglot_output.format == "json") {
        r.polyglot_output.format = "json";
        child.polyglot_output = "json";
    }

    auto& rq = child.requirements;
    const auto& brq = base.requirements;
    floorCheck(brq.main_block, rq.main_block);
    floorCheck(brq.error_handling, rq.error_handling);
    floorCheck(brq.strict_types, rq.strict_types);
    floorCheck(brq.no_global_state, rq.no_global_state);
    floorCheck(brq.naming_conventions, rq.naming_conventions);
    floorCheck(brq.documentation, rq.documentation);
    floorCheck(brq.version_pinning, rq.version_pinning);

    // --- The sandbox level: the stricter (restricted < standard < elevated <
    // unrestricted). The merge never read it, so a child neither inherited
    // its parent's level nor was held to it: a parent's `restricted` (no
    // polyglot at all) ran polyglot blocks through a child that set
    // `elevated`, or set nothing. A child's level the table does not know is
    // replaced by a parent's restricted or standard one (under enforce an
    // unknown level runs at standard, A94); against a parent's elevated or
    // unrestricted it is kept, which is never looser than the parent.
    {
        auto rank = [](const std::string& l) {
            if (l == "restricted") return 0;
            if (l == "standard") return 1;
            if (l == "elevated") return 2;
            if (l == "unrestricted") return 3;
            return -1;
        };
        const int pr = rank(base.sandbox_level_config);
        const int cr = rank(child.sandbox_level_config);
        if (pr >= 0 && (child.sandbox_level_config.empty() || (cr < 0 && pr <= 1) ||
                        (cr >= 0 && pr < cr))) {
            child.sandbox_level_config = base.sandbox_level_config;
        }
    }
    // --- OS confinement (Bundle 24 PR 3): a parent that requires it holds
    // the child to it.
    if (base.os_confinement_config == "required") child.os_confinement_config = "required";
    // --- Flags the parent refuses stay refused.
    unionInto(child.integrity.blocked_flags, base.integrity.blocked_flags);
    // --- Codegen (runtime-generated code): allowed only when both allow it;
    // its language lists as the global ones (an empty allowed list means the
    // global policy, so it is an allow list where empty is unrestricted).
    if (!base.codegen.enabled) {
        child.codegen.enabled = false;
    } else if (child.codegen.enabled) {
        child.codegen.level = stricterLevel(base.codegen.level, child.codegen.level);
        if (!meetAllowlist(child.codegen.allowed_languages, base.codegen.allowed_languages,
                           exactAdmits))
            disjoint.push_back("codegen.allowed_languages");
        unionInto(child.codegen.blocked_languages, base.codegen.blocked_languages);
        if (!base.codegen.allow_tainted_code) child.codegen.allow_tainted_code = false;
    }
    // --- Per-language banned lists (the polyglot text checks): the union, for
    // every language the parent lists. The merge copied a parent's entry only
    // when the child had none, so any child entry for a language dropped the
    // parent's banned imports, functions and commands for it.
    for (const auto& [lang, pl] : base.languages.per_language) {
        auto& cl = child.languages.per_language[lang];
        unionInto(cl.imports.blocked, pl.imports.blocked);
        unionInto(cl.imports.blocked_from, pl.imports.blocked_from);
        unionInto(cl.banned_functions, pl.banned_functions);
        unionInto(cl.banned_globals, pl.banned_globals);
        unionInto(cl.banned_keywords, pl.banned_keywords);
        unionInto(cl.banned_imports, pl.banned_imports);
        unionInto(cl.banned_namespaces, pl.banned_namespaces);
        unionInto(cl.banned_includes, pl.banned_includes);
        unionInto(cl.banned_commands, pl.banned_commands);
        if (pl.dangerous_calls_enabled) {
            if (!cl.dangerous_calls_enabled) {
                cl.dangerous_calls_enabled = true;
                cl.dangerous_calls = pl.dangerous_calls;
            } else {
                cl.dangerous_calls = stricterLevel(pl.dangerous_calls, cl.dangerous_calls);
            }
        }
        if (pl.shell_injection) {
            cl.shell_injection_level = cl.shell_injection
                ? stricterLevel(pl.shell_injection_level, cl.shell_injection_level)
                : pl.shell_injection_level;
            cl.shell_injection = true;
        }
        // X33: the language's import allowlist (empty admits nothing) and no_var.
        if (pl.imports.mode == "allowlist") {
            if (cl.imports.mode != "allowlist") {
                cl.imports.mode = "allowlist";
                cl.imports.allowed = pl.imports.allowed;
            } else {
                meetImportList(cl.imports.allowed, pl.imports.allowed,
                               governance::importNameSeparator(naab::lang::canonicalLanguage(lang)));
            }
        }
        if (pl.no_var) {
            cl.no_var_level = cl.no_var ? stricterLevel(pl.no_var_level, cl.no_var_level) : pl.no_var_level;
            cl.no_var = true;
        }
        // A327: the one other style switch a check reads (strict_mode,
        // no_console_log, no_curl_pipe_sh and require_package_main are read by
        // none, A302; no_star_imports is never parsed).
        if (pl.require_set_e) {
            cl.require_set_e_level = cl.require_set_e
                ? stricterLevel(pl.require_set_e_level, cl.require_set_e_level) : pl.require_set_e_level;
            cl.require_set_e = true;
        }
    }

    // --- Taint tracking: on when either turns it on; sources and sinks the
    // union, sanitizers (each launders taint) what both grant, by the prefix
    // rule isSanitizer() matches with; the stricter levels.
    auto& t = child.taint_tracking;
    const auto& bt = base.taint_tracking;
    if (bt.enabled) {
        if (!t.enabled) {
            t = bt;
        } else {
            unionInto(t.sources, bt.sources);
            unionInto(t.sinks, bt.sinks);
            meetExemptions(t.sanitizers, bt.sanitizers, prefixAdmits);
            EnforcementLevel pl, cl;
            if (taintLevelValue(bt.level, pl)) {
                t.level = taintLevelValue(t.level, cl) ? taintLevelWord(stricterLevel(pl, cl))
                                                        : bt.level;
            }
            if (bt.gate_cross_block) t.gate_cross_block = true;
            t.cross_block_level = stricterLevel(bt.cross_block_level, t.cross_block_level);
        }
    }

    // A327: CDD and the breaker first, so an agent's signal floor reads the
    // child's floored global switches.
    floorContextDrift(base.context_drift, child.context_drift);
    floorCircuitBreaker(base.circuit_breaker, child.circuit_breaker);
    floorAgents(base, child, path_admits, disjoint);

    if (!disjoint.empty()) {
        std::string keys;
        for (const auto& k : disjoint) keys += (keys.empty() ? "" : ", ") + k;
        error = fmt::format(
            "the parent and this config each allow a list of entries, and no entry is "
            "allowed by both: {}. Under `extends` a child can only narrow its parent's "
            "allow lists, and an empty list would mean unrestricted.", keys);
        return false;
    }

    // --- Pipeline shapes (Bundle 23): a child adds shapes and never
    // redefines a parent's (redefining one is how a child would drop a stage
    // or a cap); the level and exclusivity are the stricter of the two; the
    // merged set must still hold against the child's agents.
    if (base.shapes.present) {
        for (const auto& ps : base.shapes.shapes) {
            if (child.shapes.find(ps.name)) {
                error = "shapes." + ps.name + " is defined by the parent config. Under `extends` "
                        "a child may add pipeline shapes, not redefine one.";
                return false;
            }
            child.shapes.shapes.push_back(ps);
        }
        std::sort(child.shapes.shapes.begin(), child.shapes.shapes.end(),
                  [](const auto& a, const auto& b) { return a.name < b.name; });
        child.shapes.present = true;
        if (base.shapes.exclusive_actors) child.shapes.exclusive_actors = true;
        child.shapes_level = stricterLevel(base.shapes_level, child.shapes_level);
        try {
            validateShapesAgainst(child);
        } catch (const std::exception& e) {
            error = e.what();
            return false;
        }
    }

    // --- A315: sections mergeRules() never named. It copies a parent's
    // settings one field at a time, so a section it does not name is the
    // child's alone, and a parent's setting there was lost under `extends`
    // (observed for each below, the parent used directly as the control).
    // Each is kept at least as strict as the parent's; the rest of the 39
    // such sections are display, metadata or operations, listed in A315.

    // patch-check: what a patch may not touch is the union (test paths add
    // to the defaults, PatchCheckConfig::effectiveTestPaths).
    unionInto(child.patch_check.protected_paths, base.patch_check.protected_paths);
    unionInto(child.patch_check.test_paths, base.patch_check.test_paths);

    // app.files: what either lists is read only (blocked lists are unioned).
    unionInto(child.app_files, base.app_files);

    // An override is allowed only when the parent allows it too (the owner's
    // decision of 2026-12-14): a child that switched it on lifted every soft
    // refusal its parent made. Refused, not ignored, so the file says what runs.
    if (child.allow_override && !base.allow_override) {
        error = "governance.override is on in this config and not in the config it "
                "extends. Under `extends` a child cannot allow what its parent does not.";
        return false;
    }
    if (base.require_override_reason) child.require_override_reason = true;
    if (base.check_baselines) child.check_baselines = true;
    if (base.lint_only_config) child.lint_only_config = true;
    if (base.strict_types_config) child.strict_types_config = true;
    if (!base.meta.allow_agent_addition_mid_run) child.meta.allow_agent_addition_mid_run = false;

    // Governance plugins: the parent's run in the child too (its file paths
    // were made absolute against the parent's directory in loadWithExtends,
    // where patch-check's namedByConfig() also looks for them).
    for (const auto& bp : base.governance_plugins) {
        bool have = false;
        for (const auto& cp : child.governance_plugins) have = have || cp.file_path == bp.file_path;
        if (!have) child.governance_plugins.push_back(bp);
    }

    // The agent role and the default environment: the parent's when the child
    // names none; a child naming a different one is refused (either could be
    // looser than the parent's, and the two cannot both apply).
    auto inheritName = [&](std::string& c, const std::string& b, const char* key) {
        if (b.empty()) return true;
        if (c.empty()) { c = b; return true; }
        if (c == b) return true;
        error = fmt::format("{} names a different value than the config this one extends. "
                            "Under `extends` a child keeps its parent's.", key);
        return false;
    };
    if (!inheritName(child.agent_id_config, base.agent_id_config, "governance.agent_id")) return false;
    if (!inheritName(child.default_env, base.default_env, "governance.default_env")) return false;
    // Environments: the parent's are the child's too; one both define must not
    // set a key to a different value (an environment only raises, so either
    // value could be the stricter one).
    for (const auto& [name, overlay] : base.environments) {
        auto& mine = child.environments[name];
        for (const auto& [k, v] : overlay) {
            auto it = mine.find(k);
            if (it == mine.end()) { mine[k] = v; continue; }
            if (it->second != v) {
                error = fmt::format("environments.{}.{} is set to a different value than in the "
                                    "config this one extends. Under `extends` a child may add to "
                                    "its parent's environments, not change them.", name, k);
                return false;
            }
        }
    }

    // Runtime version pins: every pin the parent sets applies in the child.
    for (const auto& bp : base.runtime_versions) {
        bool have = false;
        for (const auto& cp : child.runtime_versions)
            have = have || (cp.language == bp.language && cp.required_version == bp.required_version &&
                            cp.level == bp.level);
        if (!have) child.runtime_versions.push_back(bp);
    }

    // project_context: on when the parent's is, with the parent's settings
    // when the child has none; when both read project files, each switch that
    // reads more stays on and what a child may skip is what both skip.
    if (base.project_context.enabled) {
        if (!child.project_context.enabled) {
            child.project_context = base.project_context;
        } else {
            auto& c = child.project_context;
            const auto& b = base.project_context;
            c.sources.llm = c.sources.llm || b.sources.llm;
            c.sources.linters = c.sources.linters || b.sources.linters;
            c.sources.manifests = c.sources.manifests || b.sources.manifests;
            c.extract_language_prefs = c.extract_language_prefs || b.extract_language_prefs;
            c.extract_banned_patterns = c.extract_banned_patterns || b.extract_banned_patterns;
            c.extract_style_rules = c.extract_style_rules || b.extract_style_rules;
            c.extract_custom_directives = c.extract_custom_directives || b.extract_custom_directives;
            c.feed_optimization = c.feed_optimization || b.feed_optimization;
            c.dry_run = c.dry_run && b.dry_run;
            c.max_file_size_kb = std::max(c.max_file_size_kb, b.max_file_size_kb);
            unionInto(c.watch_files, b.watch_files);
            auto keepCommon = [](std::vector<std::string>& mine, const std::vector<std::string>& theirs) {
                mine.erase(std::remove_if(mine.begin(), mine.end(), [&](const std::string& x) {
                    return std::find(theirs.begin(), theirs.end(), x) == theirs.end();
                }), mine.end());
            };
            keepCommon(c.ignore_files, b.ignore_files);
            keepCommon(c.suppress_rules, b.suppress_rules);
        }
    }

    // The variables holding the keys that seal or sign the evidence are
    // withheld in the child too (A33(b)): telemetry is merged, so a child's
    // chain was sealed with the parent's key while its program could read it.
    unionInto(child.key_env_names, base.key_env_names);

    // Evidence: the parent's telemetry file and transcript keep being written.
    if (child.telemetry_path.empty()) child.telemetry_path = base.telemetry_path;
    if (base.transcript.enabled) {
        const bool all = child.transcript.agents.empty() || base.transcript.agents.empty() ||
                         !child.transcript.enabled;
        child.transcript.enabled = true;
        if (all) child.transcript.agents.clear();
        else unionInto(child.transcript.agents, base.transcript.agents);
        if (child.transcript.output_file.empty()) child.transcript.output_file = base.transcript.output_file;
    }

    // naab-lang api / mcp: the parent's credentials and certificate when the
    // child sets none (a server with no key answers anyone, and without the
    // certificate it would serve plain HTTP); naab_guidance only if both offer it.
    if (child.api.key.empty() && child.api.keys.empty()) {
        child.api.key = base.api.key;
        child.api.keys = base.api.keys;
    }
    if (child.api.tls_cert_path.empty() && child.api.tls_key_path.empty()) {
        child.api.tls_cert_path = base.api.tls_cert_path;
        child.api.tls_key_path = base.api.tls_key_path;
    }
    // A parent that requires client certificates keeps requiring them (A248(a),
    // A98's rule: a switch on when either turns it on). A child that names its
    // own client CA keeps it: which CA to trust is not an order.
    if (child.api.tls_client_ca_path.empty())
        child.api.tls_client_ca_path = base.api.tls_client_ca_path;
    child.api.mcp_guidance = child.api.mcp_guidance && base.api.mcp_guidance;

    // The language-choice check: on when the parent's is, at the stricter
    // level, and decided under the parent's matrix too (inherited_matrices).
    {
        auto& c = child.polyglot_optimization;
        const auto& b = base.polyglot_optimization;
        auto rank = [](const std::string& l) {
            if (l == "hard") return 3;
            if (l == "soft") return 2;
            if (l == "advisory") return 1;
            return 0;
        };
        if (b.enabled) c.enabled = true;
        if (rank(b.enforcement_level) > rank(c.enforcement_level)) c.enforcement_level = b.enforcement_level;
        auto addMatrix = [&](const auto& m) {
            if (m.empty() || m == c.task_language_matrix) return;
            for (const auto& have : c.inherited_matrices) if (have == m) return;
            c.inherited_matrices.push_back(m);
        };
        addMatrix(b.task_language_matrix);
        for (const auto& m : b.inherited_matrices) addMatrix(m);
    }

    // agent_review scorers: the parent's are the child's too; one both define
    // takes the stricter of each threshold and weight.
    for (const auto& bs : base.scorers) {
        auto it = std::find_if(child.scorers.begin(), child.scorers.end(),
                               [&](const ScorerConfig& s) { return s.name == bs.name; });
        if (it == child.scorers.end()) { child.scorers.push_back(bs); continue; }
        it->enabled = it->enabled || bs.enabled;
        it->default_weight = std::max(it->default_weight, bs.default_weight);
        for (const auto& [rule, w] : bs.rule_weights) {
            auto rw = it->rule_weights.find(rule);
            if (rw == it->rule_weights.end()) it->rule_weights[rule] = w;
            else rw->second = std::max(rw->second, w);
        }
        it->yellow_threshold = std::min(it->yellow_threshold, bs.yellow_threshold);
        it->red_threshold = std::min(it->red_threshold, bs.red_threshold);
    }

    // X17/X30, X31, X33: the sections A98's PR left for the owner (decided
    // 2026-12-20). Entry lists are compared with the parent as written:
    // enforceMinimumLevelsOnRules() changes only code_quality.
    floorCustomRules(parent, child);
    floorTrustPolicy(base.trust_policy, child.trust_policy);
    if (!floorContracts(parent.contracts, child.contracts, error)) return false;
    floorSequences(parent.behavioral_sequences, child.behavioral_sequences);
    floorPrerequisites(parent.prerequisites, child.prerequisites);
    floorTelemetry(parent.telemetry_output, child.telemetry_output);
    floorAudit(parent, child);

    reconcileCapabilityMirrors(child);
    return true;
}

// ----------------------------------------------------------------------------
// The rules a person adds to an app they run (A398):
//
//   NAAB_APP_RULES=my-rules.json ./app
//
// They only ever tighten. The file is read by the loader every govern.json goes
// through; then each setting it names is laid over the app's rules, and the
// stricter of the two values stays (the owner's decisions of 2026-12-28). What
// the file does not name stays the author's, to the letter -- as an `extends`
// child it would not: mergeRules() hands a child only what somebody wrote down.
//
// kUserRules is every setting the file may name. One that has no stricter side
// (a model, a prompt, where the run's record goes), or that nothing enforces, is
// not in it and stops the app, by name: a line without effect would read as
// protection. A new line needs its setting enforced by something, and an arm in
// tests/cli/app_user_rules.tsv.
// ----------------------------------------------------------------------------
namespace {

struct Laying {
    const GovernanceRules& mine;
    GovernanceRules& app;
    std::string name;   // what stands for "<>" in the line, a language by its first name
    // A path as the gate reads it: from the folder the app was started in, as in
    // the app's own rules.
    std::function<std::string(const std::string&)> resolve;
    // What the app's own rules let it do; a list for what they switch off holds nothing back.
    bool app_opens_connections, app_reads_variables, app_writes_variables;
    bool app_hands_variables_on;   // to a program it starts or a Python block of it
    bool app_starts_programs;
    std::vector<std::string> outside, absent;   // names in blocked_paths that block nothing now, and why
};

// Why a line cannot be kept.
struct Unusable { std::string why; };

struct UserRule {
    const char* key;     // "<>" stands for one name the file chooses
    const char* takes;   // "number", "yes/no", "list", "allow list", "check", or its words: "a|b"
    bool (*lay)(Laying& r);   // true when the app is stricter for it
};

// The smaller of two limits, where 0 means none is set.
bool lower(int mine, int& app) {
    if (mine <= 0 || (app > 0 && app <= mine)) return false;
    app = mine;
    return true;
}

// A limit a language can also have of its own, which then counts in its place.
bool lowerEach(int mine, int& app, int LanguageConfig::*own, LanguagesConfig& languages) {
    bool lowered = lower(mine, app);
    for (auto& [_, l] : languages.per_language)
        if (l.*own > 0) lowered = lower(mine, l.*own) || lowered;
    return lowered;
}

bool turn(bool to, bool mine, bool& app) {
    if (mine != to || app == to) return false;
    app = to;
    return true;
}

bool add(const std::vector<std::string>& mine, std::vector<std::string>& app) {
    const size_t was = app.size();
    unionInto(app, mine);
    return app.size() != was;
}

bool meet(const std::vector<std::string>& mine, std::vector<std::string>& app, const Admits& admits) {
    const std::set<std::string> was(app.begin(), app.end());
    // An empty list would mean "everything", so there is no rule to put in its place.
    if (!meetAllowlist(app, mine, admits)) throw Unusable{"what you allow and what the app allows have nothing in common"};
    return std::set<std::string>(app.begin(), app.end()) != was;
}

const Admits kSameVariable = [](const std::string& e, const std::vector<std::string>& list) {
    return std::any_of(list.begin(), list.end(), [&](const std::string& l) { return envNameEquals(e, l); });
};

template <class Check>
bool layCheck(Check mine, Check& app, const GovernanceRules& rules) {
    // An app may let what is refused at "soft" through (governance.override).
    // Asked for by the person who runs it, it holds.
    if (rules.allow_override && levelRefusal(mine.level, true) < levelRefusal(mine.level, false))
        mine.level = EnforcementLevel::HARD;
    const bool was_on = app.enabled;
    const EnforcementLevel was = app.level;
    floorCheck(mine, app);
    return app.enabled != was_on || app.level != was;
}

// Neither side's allowed folder opens one the other side blocks around it
// (blockWhatParentRefuses, in both).
bool layAllowedPaths(Laying& r) {
    FilesystemCapability& app = r.app.capabilities.filesystem;
    const FilesystemCapability author = app;
    const bool fewer = meet(r.mine.capabilities.filesystem.allowed_paths, app.allowed_paths,
        [&r](const std::string& e, const std::vector<std::string>& list) {
            const std::string at = r.resolve(e);
            return !at.empty() && std::any_of(list.begin(), list.end(),
                [&](const std::string& l) { return pathPrefixMatch(at, r.resolve(l)); });
        });
    blockWhatParentRefuses(author, app, r.resolve);
    return fewer;
}

bool layBlockedPaths(Laying& r) {
    FilesystemCapability& app = r.app.capabilities.filesystem;
    bool more = false;
    for (const auto& name : r.mine.capabilities.filesystem.blocked_paths) {
        const std::string at = r.resolve(name);
        const bool reached = app.allowed_paths.empty() ||
            std::any_of(app.allowed_paths.begin(), app.allowed_paths.end(), [&](const std::string& a) {
                return pathPrefixMatch(at, r.resolve(a)) || pathPrefixMatch(r.resolve(a), at); });
        const auto packed = project::packedData(name);
        std::error_code ec;
        if (!reached) r.outside.push_back(name);
        else if (std::filesystem::symlink_status(at, ec).type() == std::filesystem::file_type::not_found &&
                 !(packed && packed->is != project::PackedName::Is::Nothing)) r.absent.push_back(name);
        more = more || (reached && std::find(app.blocked_paths.begin(), app.blocked_paths.end(), name) == app.blocked_paths.end());
    }
    // All of them are laid: the above decides only what is said.
    const size_t was = app.blocked_paths.size();
    unionInto(app.blocked_paths, r.mine.capabilities.filesystem.blocked_paths);
    const size_t with_theirs = app.blocked_paths.size();
    blockWhatParentRefuses(r.mine.capabilities.filesystem, app, r.resolve);
    return (with_theirs != was && more) || app.blocked_paths.size() != with_theirs;
}

bool layFilesystemMode(Laying& r) {
    if (fsModeStrictnessRank(r.mine.filesystem_mode) >= fsModeStrictnessRank(r.app.filesystem_mode)) return false;
    r.app.filesystem_mode = r.mine.filesystem_mode;
    return true;
}

bool laySandbox(Laying& r) {
    static const std::vector<std::string> levels{"restricted", "standard", "elevated", "unrestricted"};
    const auto rank = [](const std::string& l) { return std::find(levels.begin(), levels.end(), l) - levels.begin(); };
    std::string has = r.app.sandbox_level_config;
    if (rank(has) == static_cast<std::ptrdiff_t>(levels.size())) has = "standard";   // what enforce gives without it
    if (rank(r.mine.sandbox_level_config) >= rank(has)) return false;
    r.app.sandbox_level_config = r.mine.sandbox_level_config;
    return true;
}

// The run's own time limit, by whichever of its three names.
bool layRunTime(Laying& r) {
    int has = r.app.runtime.timeout > 0 ? r.app.runtime.timeout : GovernanceRules::RuntimeConfig{}.timeout;
    if (!lower(r.mine.runtime.timeout, has)) return false;
    r.app.runtime.timeout = has;
    r.app.runtime.timeout_configured = true;
    return true;
}

bool layMemory(size_t mine, Laying& r) {
    size_t has = r.app.runtime.memory_limit > 0 ? r.app.runtime.memory_limit : 512;   // main.cpp's default
    if (r.app.memory_limit_mb > 0) has = std::min(has, static_cast<size_t>(r.app.memory_limit_mb));
    if (mine == 0 || mine >= has) return false;
    r.app.runtime.memory_limit = mine;
    return true;
}

bool layAgent(Laying& r, int AgentConfig::*limit) {
    for (const auto& m : r.mine.agents)
        for (auto& a : r.app.agents) {
            if (m.name != r.name || a.name != r.name) continue;
            // Of these only the token limit takes 0 for "none"; 0 turns are no turn.
            if (limit != &AgentConfig::max_total_tokens && m.*limit >= a.*limit) return false;
            return lower(m.*limit, a.*limit);
        }
    throw Unusable{"the app has no agent of that name"};
}

bool layBan(Laying& r, std::vector<std::string> LanguageConfig::*ban) {
    const auto it = r.mine.languages.per_language.find(r.name);
    return it != r.mine.languages.per_language.end() &&
           add(it->second.*ban, r.app.languages.per_language[r.name].*ban);
}

#define USER_CHECK(section, check) \
    {#section "." #check, "check", [](Laying& r) { return layCheck(r.mine.section.check, r.app.section.check, r.app); }}
#define USER_LIMIT(field) \
    {"limits." #field, "number", [](Laying& r) { return lower(r.mine.limits.field, r.app.limits.field); }}
#define USER_BUDGET(field) \
    {"agent_dispatch.hard_stop." #field, "number", [](Laying& r) { \
        return lower(r.mine.agent_dispatch.hard_stop.field, r.app.agent_dispatch.hard_stop.field); }}
#define USER_AGENT(field) \
    {"agents.<>." #field, "number", [](Laying& r) { return layAgent(r, &AgentConfig::field); }}
#define USER_BAN(field) \
    {"languages.per_language.<>." #field, "list", [](Laying& r) { return layBan(r, &LanguageConfig::field); }}

const UserRule kUserRules[] = {
    // Taken, because a govern.json starts with it: an app enforces in any case (build makes no other).
    {"mode", "enforce|audit|off", [](Laying& r) {
        const bool raised = static_cast<int>(r.mine.mode) < static_cast<int>(r.app.mode);
        if (raised) r.app.mode = r.mine.mode;
        return raised; }},

    {"capabilities.shell", "yes/no", [](Laying& r) { return turn(false, r.mine.shell_allowed, r.app.shell_allowed); }},
    {"capabilities.shell.enabled", "yes/no", [](Laying& r) { return turn(false, r.mine.shell_allowed, r.app.shell_allowed); }},
    {"capabilities.shell.blocked_commands", "list", [](Laying& r) {
        return add(r.mine.capabilities.shell.blocked_commands, r.app.capabilities.shell.blocked_commands) &&
               r.app_starts_programs; }},

    {"capabilities.network", "yes/no", [](Laying& r) { return turn(false, r.mine.network_allowed, r.app.network_allowed); }},
    {"capabilities.network.enabled", "yes/no", [](Laying& r) { return turn(false, r.mine.network_allowed, r.app.network_allowed); }},
    // Without a network there is no connection these three could judge.
    {"capabilities.network.https_only", "yes/no", [](Laying& r) {
        return r.app_opens_connections && turn(true, r.mine.capabilities.network.https_only, r.app.capabilities.network.https_only); }},
    {"capabilities.network.blocked_hosts", "list", [](Laying& r) {
        return r.app_opens_connections && add(r.mine.capabilities.network.blocked_hosts, r.app.capabilities.network.blocked_hosts); }},
    {"capabilities.network.allowed_hosts", "allow list", [](Laying& r) {
        return r.app_opens_connections && meet(r.mine.capabilities.network.allowed_hosts, r.app.capabilities.network.allowed_hosts,
                    [](const std::string& e, const std::vector<std::string>& list) { return naab::net::hostMatchesAny(e, list); }); }},

    {"capabilities.filesystem", "none|read|write", layFilesystemMode},
    {"capabilities.filesystem.mode", "none|read|write", layFilesystemMode},
    {"capabilities.filesystem.allowed_paths", "allow list", layAllowedPaths},
    {"capabilities.filesystem.blocked_paths", "list", layBlockedPaths},
    {"capabilities.filesystem.allow_symlinks", "yes/no", [](Laying& r) {
        return turn(false, r.mine.capabilities.filesystem.allow_symlinks, r.app.capabilities.filesystem.allow_symlinks); }},
    {"capabilities.filesystem.reject_hardlinks", "yes/no", [](Laying& r) {
        return turn(true, r.mine.capabilities.filesystem.reject_hardlinks, r.app.capabilities.filesystem.reject_hardlinks); }},

    {"capabilities.env_vars.read", "yes/no", [](Laying& r) {
        return turn(false, r.mine.capabilities.env_vars.read, r.app.capabilities.env_vars.read); }},
    {"capabilities.env_vars.write", "yes/no", [](Laying& r) {
        return turn(false, r.mine.capabilities.env_vars.write, r.app.capabilities.env_vars.write); }},
    {"capabilities.env_vars.blocked_read", "list", [](Laying& r) {
        // Always laid: what the app hands on is a judgement, and may only decide what is counted.
        const bool more = add(r.mine.capabilities.env_vars.blocked_read, r.app.capabilities.env_vars.blocked_read);
        return more && (r.app_reads_variables || r.app_hands_variables_on); }},
    {"capabilities.env_vars.blocked_write", "list", [](Laying& r) {
        return r.app_writes_variables && add(r.mine.capabilities.env_vars.blocked_write, r.app.capabilities.env_vars.blocked_write); }},
    {"capabilities.env_vars.allowed_read", "allow list", [](Laying& r) {
        return r.app_reads_variables && meet(r.mine.capabilities.env_vars.allowed_read, r.app.capabilities.env_vars.allowed_read, kSameVariable); }},
    {"capabilities.env_vars.allowed_write", "allow list", [](Laying& r) {
        return r.app_writes_variables && meet(r.mine.capabilities.env_vars.allowed_write, r.app.capabilities.env_vars.allowed_write, kSameVariable); }},

    {"languages.blocked", "list", [](Laying& r) {
        const size_t was = r.app.blocked_languages.size();
        r.app.blocked_languages.insert(r.mine.blocked_languages.begin(), r.mine.blocked_languages.end());
        return r.app.blocked_languages.size() != was; }},
    {"languages.allowed", "allow list", [](Laying& r) {
        std::vector<std::string> has(r.app.allowed_languages.begin(), r.app.allowed_languages.end());
        const bool fewer = meet({r.mine.allowed_languages.begin(), r.mine.allowed_languages.end()}, has,
            [](const std::string& e, const std::vector<std::string>& list) { return naab::lang::languageListAdmits(list, e); });
        r.app.allowed_languages = {has.begin(), has.end()};
        return fewer; }},
    USER_BAN(banned_functions),
    USER_BAN(banned_commands),
    USER_BAN(banned_keywords),
    USER_BAN(banned_globals),
    USER_BAN(banned_namespaces),
    {"codegen.enabled", "yes/no", [](Laying& r) { return turn(false, r.mine.codegen.enabled, r.app.codegen.enabled); }},

    {"runtime.timeout", "number", layRunTime},
    {"limits.timeout.global", "number", layRunTime},
    {"limits.execution.timeout_seconds", "number", layRunTime},
    {"runtime.memory_limit", "number", [](Laying& r) { return layMemory(r.mine.runtime.memory_limit, r); }},
    {"limits.memory.total_mb", "number", [](Laying& r) { return layMemory(static_cast<size_t>(r.mine.memory_limit_mb), r); }},
    {"limits.execution.call_depth", "number", [](Laying& r) { return lower(r.mine.max_call_depth, r.app.max_call_depth); }},
    {"limits.data.array_size", "number", [](Laying& r) { return lower(r.mine.max_array_size, r.app.max_array_size); }},
    {"limits.timeout.per_block", "number", [](Laying& r) {
        return lowerEach(r.mine.limits.timeout.per_block, r.app.limits.timeout.per_block, &LanguageConfig::timeout, r.app.languages); }},
    {"limits.code.max_lines_per_block", "number", [](Laying& r) {
        return lowerEach(r.mine.limits.code.max_lines_per_block, r.app.limits.code.max_lines_per_block,
                         &LanguageConfig::max_lines, r.app.languages); }},
    USER_LIMIT(timeout.total_polyglot),
    USER_LIMIT(execution.loop_iterations),
    USER_LIMIT(execution.polyglot_blocks),
    USER_LIMIT(data.dict_size),
    USER_LIMIT(data.output_size),
    USER_LIMIT(code.max_total_polyglot_lines),
    USER_LIMIT(rate.max_polyglot_per_second),
    USER_LIMIT(rate.max_stdlib_calls_per_second),
    USER_LIMIT(rate.max_file_ops_per_second),

    USER_BUDGET(max_calls_per_run),
    USER_BUDGET(max_tokens_per_run),
    USER_BUDGET(max_agent_time_ms),
    USER_AGENT(max_turns),
    USER_AGENT(max_total_tokens),
    USER_AGENT(max_tool_calls_per_turn),
    USER_AGENT(max_tool_loop_turns),

    USER_CHECK(code_quality, no_secrets),
    USER_CHECK(code_quality, no_pii),
    USER_CHECK(code_quality, no_placeholders),
    USER_CHECK(code_quality, no_hardcoded_results),
    USER_CHECK(code_quality, no_unsafe_deserialization),
    USER_CHECK(code_quality, no_sql_injection),
    USER_CHECK(code_quality, no_path_traversal),
    USER_CHECK(restrictions, dangerous_calls),
    USER_CHECK(restrictions, shell_injection),
    USER_CHECK(restrictions, code_injection),
    USER_CHECK(restrictions, privilege_escalation),
    USER_CHECK(restrictions, data_exfiltration),
    USER_CHECK(restrictions, resource_abuse),
    USER_CHECK(restrictions, information_disclosure),
    USER_CHECK(restrictions, crypto),
    USER_CHECK(restrictions, obfuscation),
    USER_CHECK(restrictions, vcs_secret_extraction),

    {"security.sandbox_level", "restricted|standard|elevated|unrestricted", laySandbox},
    {"security.os_confinement", "auto|required", [](Laying& r) {
        if (r.mine.os_confinement_config != "required" || r.app.os_confinement_config == "required") return false;
        r.app.os_confinement_config = "required";
        return true; }},
};
#undef USER_CHECK
#undef USER_LIMIT
#undef USER_BUDGET
#undef USER_AGENT
#undef USER_BAN

using KeyPath = std::vector<std::string>;

std::string joined(const std::vector<std::string>& parts, const char* between) {
    std::string all;
    for (const auto& p : parts) all += (all.empty() ? "" : between) + p;
    return all;
}

// Whether `key` is the setting at `path`, or with `below` one inside it. `name`
// is what stands for its "<>".
bool isAt(const char* key, const KeyPath& path, bool below, std::string& name) {
    std::istringstream parts(key);
    std::string part;
    size_t i = 0;
    for (; std::getline(parts, part, '.'); ++i) {
        if (i == path.size()) return below;
        if (part == "<>") name = path[i];
        else if (part != path[i]) return false;
    }
    return !below && i == path.size();
}

// "" when `v` is a value the setting takes, else what it takes. A value the
// loader would drop, read as "no limit" or read as "everything" is none.
std::string whatItTakes(const std::string& takes, const nlohmann::json& v) {
    EnforcementLevel level;
    const auto known = [&](const nlohmann::json& l) { return l.is_string() && matchEnforcementLevel(l.get<std::string>(), level); };
    if (takes == "number") {
        constexpr auto most = static_cast<uint64_t>(std::numeric_limits<int>::max());
        const bool fits = v.is_number_unsigned() && v.get<uint64_t>() >= 1 && v.get<uint64_t>() <= most;
        return fits ? "" : fmt::format("takes a whole number from 1 to {}", most);
    }
    if (takes == "yes/no") return v.is_boolean() ? "" : "takes true or false";
    if (takes == "list" || takes == "allow list") {
        const bool texts = v.is_array() && std::all_of(v.begin(), v.end(), [](const nlohmann::json& e) { return e.is_string(); });
        if (!texts) return "takes a list of texts";
        if (std::find(v.begin(), v.end(), "") != v.end()) return "has an empty text in its list, \"\", which names nothing";
        return takes == "allow list" && v.empty() ? "is an empty list, which would allow everything" : "";
    }
    if (takes == "check") {
        bool ok = v.is_boolean() || known(v);
        if (v.is_object()) {
            ok = true;
            for (auto it = v.begin(); it != v.end(); ++it)
                ok = ok && (it.key() == "enabled" ? it->is_boolean() : it.key() == "level" ? known(*it) : it.key()[0] == '_');
        }
        return ok ? "" : "takes true or a level: \"hard\", \"soft\", \"advisory\"";
    }
    std::istringstream words(takes);
    for (std::string word, all; std::getline(words, word, '|');) {
        if (v == word) return "";
        all += (all.empty() ? "" : ", ") + word;
        if (words.eof()) return "takes one of: " + all;
    }
    return "";
}

struct UserLine {
    const UserRule* rule;   // null for a check written as off, which asks for nothing
    std::string path, name;
    std::string setting;    // the path as a refusal names it, a language by its first name
};

// A check as {"enabled": ..., "level": ...}: the loader reads some in that form
// only. On without a level means refused, whatever that check's own default is.
nlohmann::json asCheck(const nlohmann::json& v) {
    nlohmann::json check = v.is_object() ? v : nlohmann::json::object();
    if (v.is_string()) check["level"] = v;
    if (!check.contains("enabled")) check["enabled"] = v.is_boolean() ? v.get<bool>() : true;
    if (!check.contains("level")) check["level"] = "hard";
    return check;
}

// The settings `node` names, and what is wrong with it.
void readUserLines(nlohmann::json& node, KeyPath& path, std::vector<UserLine>& lines, std::vector<std::string>& wrong) {
    std::vector<std::string> off;   // a check written as off asks for nothing, so the loader is not handed it
    for (auto it = node.begin(); it != node.end(); ++it) {
        const std::string& k = it.key();
        if (k.rfind('_', 0) == 0 || k == "rationale" ||
            (path.empty() && (k == "version" || k == "description" || k == "$schema"))) continue;
        path.push_back(k);
        const std::string shown = joined(path, ".");
        std::string name;
        const UserRule* rule = nullptr;
        bool leads = false;
        for (const auto& r : kUserRules) {
            if (!rule && isAt(r.key, path, false, name)) rule = &r;
            std::string ignored;
            leads = leads || isAt(r.key, path, true, ignored);
        }
        if (leads && it->is_object()) {
            readUserLines(*it, path, lines, wrong);
        } else if (!rule) {
            wrong.push_back(shown + (leads ? " takes the settings inside it: { ... }" : " is not a setting you can make stricter"));
        } else {
            std::string why = whatItTakes(rule->takes, *it);
            if (path[0] == "languages") {
                std::vector<std::string> languages;
                if (!name.empty()) languages.push_back(name);
                else if (why.empty()) languages = it->get<std::vector<std::string>>();
                for (const auto& l : languages)
                    if (!naab::lang::findLanguage(l)) why = fmt::format("names \"{}\", which is no language NAAb knows", l);
                name = naab::lang::canonicalLanguage(name);
            }
            KeyPath named = path;
            if (named.size() > 3 && named[1] == "per_language") named[2] = name;
            if (!why.empty()) {
                wrong.push_back(shown + " " + why);
            } else {
                if (std::string(rule->takes) == "check") {
                    *it = asCheck(*it);
                    if (!(*it)["enabled"].get<bool>()) { rule = nullptr; off.push_back(k); }
                }
                lines.push_back({rule, shown, name, joined(named, ".")});
            }
        }
        path.pop_back();
    }
    for (const auto& k : off) node.erase(k);
}

}  // namespace

bool GovernanceEngine::layUserRules(const std::string& file, GovernanceRules& app, std::string& text) {
    const auto plain = [](const std::string& s) { return naab::sanitizeTerminalText(s, /*escape_newlines=*/true); };
    auto refuse = [&](const std::vector<std::string>& why) {
        std::string lines;
        for (const auto& w : why) lines += "  - " + plain(w) + "\n";
        naab::safePrint(stderr,
            "Error: the app did not start, because your rules in \"{}\" cannot be used:\n\n{}\n"
            "  Help:\n"
            "  - The file is JSON and holds only what makes the app stricter: files, network,\n"
            "    shell, languages, limits, budgets and checks.\n"
            "  - NAAB_APP_RULES names it. Without that variable the app runs with its own rules.\n",
            plain(file), lines);
        last_error_ = "app_rules";
        return false;
    };
    if (file.empty()) return refuse({"NAAB_APP_RULES names no file"});
    std::error_code ec;
    const auto read = std::filesystem::is_directory(file, ec) ? std::nullopt : project::readText(file, project::kMaxRulesBytes);
    if (!read) return refuse({"the file cannot be read"});
    text = *read;

    GovernanceRules mine;
    std::vector<UserLine> lines;
    try {
        // Reading rules sets the process-wide JSON depth: put back, whatever they say.
        JsonDepthRestore json_depth_restore;
        nlohmann::json j = nlohmann::json::parse(text);
        if (!j.is_object()) return refuse({"it is not a JSON object: { ... }"});
        if (!checkJsonArrayWidth(j)) return refuse({"a list in it is too long"});
        KeyPath path;
        std::vector<std::string> wrong;
        readUserLines(j, path, lines, wrong);
        if (wrong.empty() && lines.empty()) wrong.push_back("it names no setting");
        if (!wrong.empty()) return refuse(wrong);
        loadFromJson(j, mine, {file, rule_paths_dir_});
    } catch (const NamesNothing& e) {
        return refuse(e.lines);
    } catch (const nlohmann::json::parse_error& e) {
        const std::string what = e.what();   // "[json.exception.parse_error.101] parse error at line 3, ..."
        const size_t at = what.find("] ");
        return refuse({"it is not valid JSON: " + (at == std::string::npos ? what : what.substr(at + 2))});
    } catch (const std::exception& e) {
        return refuse({e.what()});
    }

    const GovernanceRules author = app;
    const auto& vars = app.capabilities.env_vars;
    Laying r{mine, app, "", pathEntryResolver(rule_paths_dir_), app.network_allowed, vars.read, vars.write,
             // Where NAAb can load no Python (always on Windows), a Python block is a program it starts.
             (app.shell_allowed && (project::appNeedsSubprocess() || project::appNeedsPython())) || embeddedPythonReachable(app),
             app.shell_allowed, {}, {}};
    std::vector<std::string> no_effect, wrong, keys_that_count;
    for (const auto& line : lines) {
        r.name = line.name;
        try {
            if (!line.rule || !line.rule->lay(r)) no_effect.push_back(line.path);
            else keys_that_count.push_back(line.setting);
        } catch (const Unusable& u) {
            wrong.push_back(line.path + ": " + u.why);
        }
    }
    if (!wrong.empty()) return refuse(wrong);

    // The settings kept twice: the copies written above to the ones read elsewhere.
    app.capabilities.shell.enabled = app.capabilities.shell.enabled && app.shell_allowed;
    app.capabilities.network.enabled = app.capabilities.network.enabled && app.network_allowed;
    app.capabilities.filesystem.mode = app.filesystem_mode;
    app.languages.allowed = app.allowed_languages;
    app.languages.blocked = app.blocked_languages;
    app.limits.execution.call_depth = app.max_call_depth;
    app.limits.data.array_size = app.max_array_size;
    reconcileCapabilityMirrors(app);
    reconcileCodeQualityMirrors(app);

    // Not to be reached, since every line above keeps the stricter value. What
    // decides a reload has the last word on it all the same.
    std::vector<std::string> looser, stricter;
    checkRatchetViolation(author, app, [this](const std::string& p) { return resolvePolicyPath(p); }, looser, stricter);
    if (!looser.empty()) return refuse(looser);

    user_rules_folders_ = mine.capabilities.filesystem.allowed_paths;
    user_rules_keys_ = keys_that_count;
    for (const auto& c : contradictionsIn(author)) author_contradictions_.insert(c.pattern_id + c.description);

    std::string note = fmt::format("[app] Your rules ({}): {} of {} settings make this app stricter.\n",
                                   plain(file), lines.size() - no_effect.size(), lines.size());
    if (!no_effect.empty())
        note += fmt::format("[app] No effect, because the app is as strict already: {}\n", plain(joined(no_effect, ", ")));
    const auto names = [&](const std::vector<std::string>& all) {
        constexpr size_t kMost = 5;
        std::vector<std::string> some;
        for (size_t i = 0; i < all.size() && i < kMost; ++i) some.push_back("\"" + all[i] + "\"");
        return plain(joined(some, ", ")) + (all.size() > kMost ? fmt::format(" and {} more", all.size() - kMost) : "");
    };
    if (!r.outside.empty())
        note += fmt::format("[app] Blocking {} changes nothing: that is outside of what this app may read. "
                            "A name starts in the folder you start the app in, without a \"/\" in front.\n", names(r.outside));
    if (!r.absent.empty())
        note += fmt::format("[app] Not there now, so nothing is blocked by it: {}\n", names(r.absent));
    if (!mine.network_allowed && !app.agents.empty())
        note += "[app] Without the network its program opens no connection. Its AI agents still reach their service.\n";
    else if (!app.agents.empty() && std::any_of(lines.begin(), lines.end(), [](const UserLine& l) {
                 return l.path.rfind("capabilities.network.", 0) == 0; }))
        note += "[app] Your rules for the network are about the connections its program opens. Its AI agents still reach their service.\n";
    std::set<std::string> keys;
    for (const auto& a : app.agents) {
        keys.insert(a.api_key_envs.begin(), a.api_key_envs.end());
        if (a.api_key_envs.empty()) keys.insert(a.api_key_env);
    }
    if (!keys.empty() && std::any_of(lines.begin(), lines.end(), [](const UserLine& l) {
            return l.path.rfind("capabilities.env_vars.", 0) == 0 && l.path.rfind("read") == l.path.size() - 4; }))
        note += fmt::format("[app] Your rules for variables are about what its program reads. The key for its AI agents is still taken from {}.\n",
                            plain(joined({keys.begin(), keys.end()}, ", ")));
    naab::safePrint(stderr, "{}", note);
    return true;
}

static void noteFlooredSettings(const GovernanceRules& written, const GovernanceRules& floored,
                                const std::string& parent_path);

bool GovernanceEngine::loadWithExtends(const std::string& path, int depth,
                                        int max_depth,
                                        std::set<std::string>& visited,
                                        GovernanceRules& child_rules,
                                        const std::string& run_dir,
                                        std::vector<std::string>* chain_texts,
                                        std::vector<std::string>* chain_paths) {
    // Circular detection
    auto canonical = std::filesystem::weakly_canonical(path).string();
    if (visited.count(canonical)) {
        naab::safePrint(stderr, "[governance] Circular extends detected: {}\n", canonical);
        return false;
    }
    visited.insert(canonical);

    // C4: max_depth passed from originating child — consistent throughout chain
    if (max_depth <= 0) max_depth = 5;
    if (depth > max_depth) {
        naab::safePrint(stderr, "[governance] extends chain exceeds max_depth ({})\n", max_depth);
        return false;
    }

    // Load this config file
    nlohmann::json j;
    try {
        std::string text;
        if (!readSignedFile(path, text)) {
            naab::safePrint(stderr, "[governance] Cannot open extends base: {}\n", path);
            return false;
        }
        j = nlohmann::json::parse(text);
    } catch (const std::exception& e) {
        naab::safePrint(stderr, "[governance] Parse error in extends base {}: {}\n", path, e.what());
        return false;
    }

    if (!checkJsonArrayWidth(j)) {
        naab::safePrint(stderr, "[governance] extends base rejected: JSON array exceeds cap\n");
        return false;
    }

    // Parse base config into temporary rules
    GovernanceRules base_rules;
    loadFromJson(j, base_rules, {path, run_dir, project::isPacked(path)});

    // Verify signature on base config (its age judged by its own trust policy)
    if (!verifyFileSignature(path, base_rules.trust_policy)) {
        naab::safePrint(stderr, "[governance] extends base signature verification failed: {}\n", path);
        g_governance_hard_block = true;
        return false;
    }
    // This level of the chain as read, for the reload's declared orders and its
    // change detection (X12). Recorded before the grandparent, so the order is
    // the chain's: the nearest parent first.
    if (chain_texts) chain_texts->push_back(j.dump());
    if (chain_paths) chain_paths->push_back(path);

    // Recursively resolve base's extends (if it has one)
    const TrustPolicyConfig own_trust = base_rules.trust_policy;
    if (!base_rules.extends_path.empty()) {
        auto base_dir = std::filesystem::path(path).parent_path().string();
        auto resolved = resolveExtendsPath(base_rules.extends_path, base_dir);
        if (resolved.empty()) {
            naab::safePrint(stderr, "[governance] Cannot resolve extends path in base: {}\n",
                       base_rules.extends_path);
            return false;
        }

        // Recursively resolve grandparent — pass base_rules as the child
        if (!loadWithExtends(resolved, depth + 1, max_depth, visited, base_rules, run_dir,
                             chain_texts, chain_paths)) {
            return false;
        }
        // X31: this file judged again by the trust policy merged over its own
        // parents (the owner's decision of 2026-12-20: each file by its
        // ancestors), which the check above could not see.
        if (trustPolicyDiffers(base_rules.trust_policy, own_trust) &&
            !verifyFileSignature(path, base_rules.trust_policy)) {
            naab::safePrint(stderr, "[governance] extends base signature verification failed: {}\n", path);
            g_governance_hard_block = true;
            return false;
        }
    }

    // A315: the files a parent names for itself -- its governance plugins and
    // its API certificate and key -- are the parent's, beside it. Made absolute
    // against the parent's directory before the merge hands them to the child,
    // where a relative path would resolve against the child's (patch-check's
    // namedByConfig() already resolves a parent's plugins this way).
    {
        namespace fs = std::filesystem;
        const fs::path base_dir = fs::absolute(fs::path(path)).parent_path();
        auto anchor = [&](std::string& p) {
            if (!p.empty() && !fs::path(p).is_absolute()) p = (base_dir / p).lexically_normal().string();
        };
        for (auto& gp : base_rules.governance_plugins) anchor(gp.file_path);
        anchor(base_rules.api.tls_cert_path);
        anchor(base_rules.api.tls_key_path);
        anchor(base_rules.api.tls_client_ca_path);
    }

    // Merge: base fills gaps in child
    mergeRules(base_rules, child_rules, child_rules.meta.inheritance);
    // Then the floor: no security setting looser than the parent's (A98).
    std::string floor_error;
    const GovernanceRules as_written = child_rules;
    if (!applyExtendsFloor(base_rules, child_rules, run_dir, floor_error)) {
        naab::safePrint(stderr, "[governance] Config error in extends ({}): {}\n", path, floor_error);
        return false;
    }
    noteFlooredSettings(as_written, child_rules, path);

    return true;
}

// X7: a setting this config writes and its extends parent holds stricter does
// not apply, and nothing said so (`shell.enabled: true` under a parent's false
// read as shell being on until a block was refused). What was dropped is what
// the reload ratchet would call loosened going from the floored rules back to
// the written ones, so one comparison decides both; only a setting this config
// wrote is named -- inheriting a parent's setting in silence is what `extends`
// is for. A blocked or banned list is not named: its own entries still hold,
// beside the parent's.
static void noteFlooredSettings(const GovernanceRules& written, const GovernanceRules& floored,
                                const std::string& parent_path) {
    std::vector<std::string> loosened, tightened;
    checkRatchetViolation(floored, written, [](const std::string& p) { return p; },
                          loosened, tightened);
    std::set<std::string> names;
    for (const auto& v : loosened) {
        const std::string key = v.substr(0, v.find(": "));
        if (!written.explicitly_set.count(key) || key == "capabilities.functions") continue;
        const std::string leaf = key.substr(key.rfind('.') + 1);
        if (leaf.rfind("blocked", 0) == 0 || leaf.rfind("banned", 0) == 0) continue;
        names.insert(key);
    }
    if (names.empty()) return;
    std::string list;
    size_t shown = 0;
    for (const auto& n : names) {
        if (shown == 8) break;
        list += (list.empty() ? "" : ", ") + n;
        ++shown;
    }
    if (names.size() > shown) list += fmt::format(" and {} more", names.size() - shown);
    naab::safePrint(stderr,
        "[governance] Note: the extends parent {} is stricter than this config on {}; "
        "the parent's setting applies\n",
        std::filesystem::path(parent_path).filename().string(), list);
}

// Bundle 22 PR 3, item 5: guidance the engine makes when govern.json has no
// `guidance` key (see GuidanceConfig::defaulted). Applied where a project
// config is loaded (loadFromFile) and reloaded (evaluateReload); never to an
// inline config, which has no directory to look in.
void GovernanceEngine::applyDefaultGuidance(bool has_guidance_key, GovernanceRules& r) const {
    if (has_guidance_key || govern_json_dir_.empty()) return;
    {
        // Bundle 22 PR 3, item 5 (the owner's decision of 2026-12-10): no
        // `guidance` key at all. Help must reach a project whose govern.json an
        // agent wrote by hand, and the project's own words are already in its
        // instruction files. Those present beside govern.json, and the run
        // history, become sources for refusals the program cannot catch only
        // (GuidanceConfig::defaulted: no agent channel, no advisory, no pull),
        // through the same automatic selection a sources list gets: a section
        // named for the rule, else a strong keyword match. Like every source
        // they are read-only to the program (isGuidanceSourcePath()), so a
        // program can no longer write these files. Any `guidance` key --
        // `"enabled": false` included -- keeps the configuration as written.
        auto& gc = r.guidance;
        static const std::pair<const char*, const char*> kInstructionFiles[] = {
            {"CLAUDE.md", "CLAUDE.md"},
            {"AGENTS.md", "AGENTS.md"},
            {"gemini.md", "gemini.md"},
            {"GEMINI.md", "GEMINI.md"},   // A307: Gemini CLI's own spelling
            {".github/copilot-instructions.md", "copilot-instructions.md"},
            {"README.md", "README.md"},
        };
        std::error_code dec;
        std::vector<std::filesystem::path> taken;
        for (const auto& [rel, name] : kInstructionFiles) {
            const auto full = std::filesystem::path(govern_json_dir_) / rel;
            if (!std::filesystem::is_regular_file(full, dec)) continue;
            // One file under two names (gemini.md / GEMINI.md where case is
            // ignored) is one source.
            bool seen = false;
            for (const auto& t : taken) {
                std::error_code eq;
                if (std::filesystem::equivalent(t, full, eq) && !eq) { seen = true; break; }
            }
            if (seen) continue;
            taken.push_back(full);
            GuidanceSourceConfig sc;
            sc.name = name; sc.type = "file"; sc.path = rel;
            gc.sources.push_back(std::move(sc));
        }
        GuidanceSourceConfig hist;
        hist.name = "history"; hist.type = "history";
        gc.sources.push_back(std::move(hist));
        GuidanceRuleConfig rc;
        rc.on = "violation:*"; rc.kind = "violation"; rc.arg = "*";
        for (const auto& src : gc.sources) rc.from.push_back(src.name);
        rc.to_agent = false; rc.to_terminal = true;
        rc.max_entries = 3; rc.automatic = true;
        gc.rules.push_back(std::move(rc));
        gc.enabled = true;
        gc.defaulted = true;
    }
}

bool GovernanceEngine::loadFromFile(const std::string& path) {
    try {
        // One read of each file of the chain: what is parsed, what its signature
        // is checked over and what the fingerprint hashes are the same bytes. Two
        // reads let whoever swaps the file between them run rules nobody signed
        // (A372).
        const project::ReadOnce read_once;
        std::string text;
        if (!readSignedFile(path, text)) return false;

        nlohmann::json j = nlohmann::json::parse(text);
        // V-GOV-019 (R24): reject configs with any array wider than the cap.
        if (!checkJsonArrayWidth(j)) {
            naab::safePrint(stderr,
                       "[governance] Config rejected: JSON array exceeds {} elements "
                       "(V-GOV-019 cap)\n", MAX_GOV_ARRAY_ELEMS);
            return false;
        }
        auto new_rules = std::make_shared<GovernanceRules>();
        const auto config_dir = std::filesystem::path(path).parent_path().string();
        // What a relative path in the rules means: the config's folder, except in
        // an app, where that is not a folder.
        const bool packed = project::isPacked(path);
        const std::string run_dir = packed ? rule_paths_dir_ : config_dir;
        loadFromJson(j, *new_rules, {path, run_dir, packed});
        applyDefaultGuidance(j.contains("guidance"), *new_rules);   // Bundle 22 PR 3
        loaded_path_ = path;
        // The raw JSON a reload's declared orders are compared with
        // (checkDeclaredOrderRatchet), every file of the extends chain, child
        // first (X12); the parents are added as the chain is resolved below.
        std::vector<std::string> chain_texts{j.dump()};
        std::vector<std::string> chain_paths{path};

        // H4: verify child signature BEFORE resolving extends chain —
        // reject untrusted children before touching anything they reference
        if (!verifyFileSignature(path, new_rules->trust_policy)) {
            g_governance_hard_block = true;
            return false;
        }

        // --- Policy distribution: resolve extends chain ---
        const TrustPolicyConfig own_trust = new_rules->trust_policy;
        if (!new_rules->extends_path.empty()) {
            auto resolved = resolveExtendsPath(new_rules->extends_path, config_dir);
            if (resolved.empty()) {
                naab::safePrint(stderr, "[governance] Cannot resolve extends: {}\n",
                           new_rules->extends_path);
                return false;
            }
            std::set<std::string> visited;
            visited.insert(std::filesystem::weakly_canonical(path).string());
            int max_depth = new_rules->meta.inheritance.max_depth;
            if (max_depth <= 0) max_depth = 5;
            if (!loadWithExtends(resolved, 1, max_depth, visited, *new_rules, run_dir,
                                 &chain_texts, &chain_paths)) {
                return false;
            }
            // X31: the check above judged this file's signature by its OWN
            // trust block, so a parent's max_signature_age_days never applied.
            // Judged again by the policy merged over every parent (the owner's
            // decision of 2026-12-20: each file by its ancestors).
            if (trustPolicyDiffers(new_rules->trust_policy, own_trust) &&
                !verifyFileSignature(path, new_rules->trust_policy)) {
                g_governance_hard_block = true;
                return false;
            }
        }
        // What the person who runs an app adds to its rules, once, before anything
        // reads them. Set and empty counts as given: a script whose variable was
        // empty must not start the app without the rules it meant.
        std::string user_rules;
        if (const char* file = project::isPacked(path) ? std::getenv("NAAB_APP_RULES") : nullptr) {
            if (!layUserRules(file, *new_rules, user_rules)) return false;
            user_rules_path_ = file;
        }
        installed_chain_texts_ = std::move(chain_texts);
        installed_chain_paths_ = std::move(chain_paths);

        // Run identity, over every file of the chain: a child whose own bytes
        // never moved still ran a different config when its parent changed. The
        // order is the canonical paths', and hashing CONTENT rather than paths
        // keeps the fingerprint identical across checkouts of the same config.
        {
            std::map<std::string, std::string> hashes;
            for (const auto& f : installed_chain_paths_) {
                hashes[std::filesystem::weakly_canonical(f).string()] = security::CryptoUtils::sha256(
                    project::readBytes(f, project::kMaxRulesBytes + 1).value_or(""));
            }
            std::string acc;
            for (const auto& [f, hash] : hashes) acc += hash + ";";
            if (!user_rules.empty()) acc += security::CryptoUtils::sha256(user_rules) + ";";
            config_fingerprint_ = security::CryptoUtils::sha256(acc).substr(0, 16);

            // Mandate digest: agent name + system prompt, sorted by name so the
            // parse order of the agents vector cannot change the value. Hashes
            // only — prompts are operator content and telemetry is forwarded.
            std::vector<std::pair<std::string, std::string>> mandates;
            for (const auto& a : new_rules->agents) {
                mandates.emplace_back(a.name,
                    security::CryptoUtils::sha256(a.system_prompt).substr(0, 16));
            }
            std::sort(mandates.begin(), mandates.end());
            std::string macc;
            for (const auto& [n, h] : mandates) macc += n + "=" + h + ";";
            mandate_digest_ = mandates.empty()
                ? std::string("none")
                : security::CryptoUtils::sha256(macc).substr(0, 16);
        }

        active_.store(new_rules->mode != GovernanceMode::OFF);

        // Generate unique run_id for telemetry run separation
        if (run_id_.empty()) {
            auto now = std::chrono::system_clock::now();
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                now.time_since_epoch()).count();
            run_id_ = fmt::format("{}-{}", ms, ::getpid());
        }

        // Initialize telemetry forwarder if webhook configured
        if (!new_rules->telemetry_output.webhook_url.empty() && !telemetry_forwarder_) {
            TelemetryForwarderConfig fwd_cfg;
            fwd_cfg.webhook_url = new_rules->telemetry_output.webhook_url;
            fwd_cfg.auth_header = new_rules->telemetry_output.webhook_auth_header;
            fwd_cfg.batch_size = new_rules->telemetry_output.forward_batch_size;
            fwd_cfg.timeout_ms = new_rules->telemetry_output.forward_timeout_ms;
            fwd_cfg.retry_count = new_rules->telemetry_output.forward_retry_count;
            fwd_cfg.buffer_max = new_rules->telemetry_output.forward_buffer_max;
            fwd_cfg.shutdown_drain_ms = new_rules->telemetry_output.forward_shutdown_drain_ms;
            telemetry_forwarder_ = std::make_shared<TelemetryForwarder>(fwd_cfg);
        }

        // The strictest JSON depth of the chain, whichever file was read last (X26).
        applyInstalledJsonDepth(installed_chain_texts_);

        // What the chain looks like now, for mid-run reload detection (X12, X27).
        if (!configChangeStamp(installed_chain_paths_, path, loaded_mtime_ns_)) {
            loaded_mtime_ns_ = 0;
        }

        // EVA-11/EVA-12: Enforce minimum levels for anti-evasion checks
        enforceMinimumLevels(*new_rules);

        // V-SC-006-ext: the subprocess env scrub policy is NOT copied out of
        // these rules any more. runtime::currentEnvScrubPolicy() reads
        // capabilities.env_vars from the calling thread's engine at every
        // spawn, so a mid-run reload, an --env selection and a VM async worker
        // all see the live policy. The copy this block used to make was
        // thread_local and set once, here, on the loading thread.

        // Configure behavioral sequence + context drift detectors
        if (new_rules->behavioral_sequences.enabled) {
            sequence_detector_.configure(new_rules->behavioral_sequences);
        }
        if (new_rules->context_drift.enabled) {
            drift_analyzer_.configure(new_rules->context_drift);
        }
        bsd_enabled_.store(new_rules->behavioral_sequences.enabled, std::memory_order_release);
        cdd_enabled_.store(new_rules->context_drift.enabled, std::memory_order_release);

        // C1: Publish rules atomically — all mutations done
        std::atomic_store(&rules_ptr_,
            std::const_pointer_cast<const GovernanceRules>(new_rules));

        // Signature already verified before extends resolution (H4 ordering)

        // Schema key validation is done by caller (main.cpp) where --no-governance is known

        // FIX-DX-15: Schema validation warnings (only emit once per process)
        static bool schema_warnings_emitted = false;
        if (!schema_warnings_emitted) {
            schema_warnings_emitted = true;
            // Warn about sanitizer patterns prone to false positives
            // Exempt well-known type-cast builtins (int(, float(, string(, bool()
            static const std::set<std::string> builtin_casts = {
                "int(", "float(", "string(", "bool("
            };
            for (const auto& san : rules().taint_tracking.sanitizers) {
                if (!san.empty() && san.back() == '(' &&
                    builtin_casts.find(san) == builtin_casts.end()) {
                    naab::safePrint(stderr, "[WARN] Sanitizer '{}' ends with '(' — with prefix matching, "
                               "names like 'sprint(' or 'print(' will also match if they start with '{}'. "
                               "Consider using a prefix like 'sanitize_' instead.\n", san, san);
                }
            }
            // Warn about empty scope patterns
            for (const auto& scope : rules().scopes) {
                if (scope.glob_pattern.empty()) {
                    naab::safePrint(stderr, "[WARN] A scope has an empty pattern — will match nothing.\n");
                }
            }
            // A29(d): an enabled review that cannot run, or that scores with
            // settings other than the ones named, said nothing: a review with
            // no detection agents sent nothing and printed nothing (AR-02c),
            // and a scorer name that matches no enabled `scorers` entry fell
            // back to the global scoring settings in silence (AR-06c; the
            // template names "security" against an entry "security_review").
            // Checked here, on the rules after `extends`, because that is the
            // set runAgentReview() reads. Warnings only: what runs is unchanged.
            const auto& ar = rules().agent_review;
            if (ar.enabled && ar.detection.empty()) {
                naab::safePrint(stderr,
                    "[governance] Warning: agent_review is enabled but names no detection agents - "
                    "nothing is reviewed. List the agents to ask in \"detection\".\n");
            }
            if (ar.enabled && !ar.scorer.empty()) {
                bool named = false, enabled = false;
                for (const auto& sc : rules().scorers) {
                    if (sc.name != ar.scorer) continue;
                    named = true;
                    enabled = enabled || sc.enabled;
                }
                if (!enabled) {
                    naab::safePrint(stderr,
                        "[governance] Warning: agent_review scorer \"{}\" {} - the review scores "
                        "with the global scoring settings instead.\n",
                        ar.scorer, named ? "is disabled" : "names no scorers entry");
                }
            }
        }

        // Contradiction Detection: static analysis of config conflicts
        detectContradictions();

        // Environment Attestation: verify prerequisites if configured -- only
        // in a process that runs a program (allowPrerequisites(), A122(c)).
        if (prerequisitesAllowed()) {
            runAttestation();
        } else {
            notePrerequisitesNotRun();
        }

        return true;
    } catch (const nlohmann::json::parse_error& e) {
        // naab-29 A-03: Return false instead of throwing — matches loadFromString behavior
        last_error_ = fmt::format(
            "Governance config error: Failed to parse {}\n\n"
            "  JSON error: {}\n\n"
            "  Help:\n"
            "  - Check for missing commas, brackets, or quotes\n"
            "  - Validate your JSON at jsonlint.com\n",
            path, e.what());
        naab::safePrint(stderr, "[governance] {}\n", last_error_);
        return false;
    } catch (const nlohmann::json::type_error& e) {
        last_error_ = fmt::format(
            "Governance config error: Invalid value type in {}\n\n"
            "  JSON error: {}\n\n"
            "  Help:\n"
            "  - Check that boolean fields are true/false (not strings)\n"
            "  - Check that arrays are [...] not single values\n"
            "  - Check that numbers are not quoted\n",
            path, e.what());
        naab::safePrint(stderr, "[governance] {}\n", last_error_);
        return false;
    } catch (const nlohmann::json::exception& e) {
        last_error_ = fmt::format(
            "Governance config error: Invalid config in {}\n\n"
            "  JSON error: {}\n",
            path, e.what());
        naab::safePrint(stderr, "[governance] {}\n", last_error_);
        return false;
    } catch (const std::exception& e) {
        last_error_ = fmt::format(
            "Governance config error: Failed to load {}\n\n"
            "  Error: {}\n",
            path, e.what());
        naab::safePrint(stderr, "[governance] {}\n", last_error_);
        return false;
    }
}

bool GovernanceEngine::loadFromString(const std::string& json_config) {
    try {
        nlohmann::json j = nlohmann::json::parse(json_config);
        if (!checkJsonArrayWidth(j)) {
            last_error_ = "Config rejected: JSON array exceeds element cap (V-GOV-019)";
            return false;
        }
        // A config given as text has no folder, so its `extends` cannot be
        // resolved -- and its parent's rules were dropped without a word
        // (A367). Refused: the caller has the file, and loading it by path
        // resolves the parent and checks both signatures.
        if (j.is_object() && j.contains("extends") && j["extends"].is_string() &&
            !j["extends"].get<std::string>().empty()) {
            last_error_ = "\"extends\" cannot be used in a config given as text: it names a file "
                          "relative to the config's own folder, and text has none. Its parent's "
                          "rules would not be applied, so the config is refused. Load the config "
                          "by its path instead, or write the parent's rules into it.";
            return false;
        }
        auto new_rules = std::make_shared<GovernanceRules>();
        loadFromJson(j, *new_rules, {});
        loaded_path_ = "<inline>";
        active_.store(new_rules->mode != GovernanceMode::OFF);

        enforceMinimumLevels(*new_rules);

        if (new_rules->behavioral_sequences.enabled)
            sequence_detector_.configure(new_rules->behavioral_sequences);
        if (new_rules->context_drift.enabled)
            drift_analyzer_.configure(new_rules->context_drift);
        bsd_enabled_.store(new_rules->behavioral_sequences.enabled, std::memory_order_release);
        cdd_enabled_.store(new_rules->context_drift.enabled, std::memory_order_release);

        // C1: Publish rules atomically
        std::atomic_store(&rules_ptr_,
            std::const_pointer_cast<const GovernanceRules>(new_rules));

        return true;
    } catch (const nlohmann::json::parse_error& e) {
        last_error_ = std::string("JSON parse error: ") + e.what();
        return false;
    } catch (const std::exception& e) {
        last_error_ = std::string("Config error: ") + e.what();
        return false;
    } catch (...) {
        last_error_ = "Unknown error loading config";
        return false;
    }
}

} // namespace governance
} // namespace naab
