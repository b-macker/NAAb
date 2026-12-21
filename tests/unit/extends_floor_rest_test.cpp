// A327 (the owner's decision of 2026-12-21): the settings #436 left out of the
// `extends` floor. Each case loads a parent and a child that extends it and
// reads the merged rules. The child is looser than its parent in every subject
// case and stricter in every control, so a floor that copied the parent
// wholesale fails the controls and one that did nothing fails the subjects.
//
// Rules (the owner's answers, 2026-12-21):
//   - a switch is on when either config turns it on; a level the stricter;
//     a blocked list the union; an allow list what both admit;
//   - a number takes the value the reload ratchet calls stricter, by its
//     declared-order row or, where it has none, by the ratchet's own code;
//   - a per-agent resource budget (max_turns, max_total_tokens, max_tokens,
//     risk_budget, timeout_seconds, thinking_budget) stays the child's, like
//     `limits`; its controls (leases, tool budgets, propose_candidates_max,
//     context_window, min_tokens) take the stricter value;
//   - a child that forwards telemetry keeps its own webhook; one that does not
//     takes the parent's.
//
// Kill table (each floor part removed alone, rebuilt, run; observed 2026-12-21,
// every mutant caught):
//   K1   fd(coherence_threshold) removed           -> CddTakesTheStricterDeclaredValue
//   K2   a child with CDD off not given the parent's -> CddOffInTheChildTakesTheParents
//   K3   signals not unioned                       -> SignalsAreOnWhenEitherTurnsThemOn
//   K4   rate_normalized_floor not floored         -> CddCodedDirectionsTakeTheStricter
//   K5   fd(reality_checkpoint.pressure_threshold) -> RealityCheckpointTakesTheStricter
//   K6   fd(circuit_breaker.elevated_threshold)    -> CircuitBreakerTakesTheStricter
//   K6b  max_challenge_failures not floored        -> CircuitBreakerTakesTheStricter
//   K7   OA threshold not floored                  -> OutputAdmissibilityTakesTheStricter
//   K8   a child with OA off not given the parent's -> OutputAdmissibilityIsKeptUnderTheChildsOwnBreaker
//   K14  the child's own OA not kept when the parent's breaker switches it on
//                                                  -> AChildsOwnAdmissibilityHoldsWhenTheBreakerTurnsOn
//   K9   floorAgents() not called                  -> SameNamedAgentIsFloored, DisjointAgentActionsRefuseTheConfig
//   K9a  a role's signal override not kept         -> SameNamedAgentIsFloored
//   K9b  standing_lease_turns not floored          -> SameNamedAgentIsFloored
//   K9c  tool list not intersected                 -> SameNamedAgentIsFloored
//   K10  a disjoint action matrix accepted         -> DisjointAgentActionsRefuseTheConfig
//   K10b ENV governed with neither action accepted -> DisjointAgentActionsRefuseTheConfig
//   K11  require_set_e not floored                 -> RequireSetEIsInherited
//   K12  floorSimplePatterns(no_debug_artifacts) removed -> SimpleCheckPatternsAreKept
//   K12s the child's patterns dropped, not kept    -> SimpleCheckPatternsAreKept
//   K13  floorWebhook() not called                 -> WebhookIsInheritedByANonForwardingChild,
//                                                     AForwardingChildKeepsItsWebhook

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

#include "naab/governance.h"

namespace fs = std::filesystem;
using naab::governance::EnforcementLevel;
using naab::governance::GovernanceEngine;

namespace {

class ExtendsFloorRest : public ::testing::Test {
protected:
    fs::path dir_;
    std::string saved_trust_;
    bool had_trust_ = false;

    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               ("naab_extrest_" + std::to_string(::getpid()) + "_" +
                ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir_);
        fs::create_directories(dir_ / "policies");
        if (const char* t = std::getenv("NAAB_TRUST_STORE_DIR")) { had_trust_ = true; saved_trust_ = t; }
        setenv("NAAB_TRUST_STORE_DIR", (dir_ / "no-trust").string().c_str(), 1);
    }
    void TearDown() override {
        if (had_trust_) setenv("NAAB_TRUST_STORE_DIR", saved_trust_.c_str(), 1);
        else unsetenv("NAAB_TRUST_STORE_DIR");
        fs::remove_all(dir_);
    }
    // parent at policies/base.json, child at govern.json extending it
    bool load(GovernanceEngine& e, const std::string& parent_extra, const std::string& child_extra) {
        std::ofstream(dir_ / "policies" / "base.json")
            << "{\"version\":\"5.0\",\"mode\":\"enforce\"" << parent_extra << "}";
        std::ofstream(dir_ / "govern.json")
            << "{\"version\":\"5.0\",\"mode\":\"enforce\",\"extends\":\"./policies/base.json\""
            << child_extra << "}";
        return e.loadFromFile((dir_ / "govern.json").string());
    }
    static bool has(const std::vector<std::string>& v, const std::string& s) {
        return std::find(v.begin(), v.end(), s) != v.end();
    }
};

const naab::governance::AgentConfig* agent(const GovernanceEngine& e, const std::string& name) {
    for (const auto& a : e.getRules().agents) if (a.name == name) return &a;
    return nullptr;
}

}  // namespace

TEST_F(ExtendsFloorRest, CddTakesTheStricterDeclaredValue) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":true,\"level\":\"hard\",\"coherence_threshold\":0.8,"
        "\"check_interval_turns\":1,\"response_min_output_tokens\":30,"
        "\"weights\":{\"circular\":0.3},\"thresholds\":{\"mandate_alignment_min\":0.3,"
        "\"context_growth_factor\":2.0}}",
        ",\"context_drift\":{\"enabled\":true,\"level\":\"advisory\",\"coherence_threshold\":0.5,"
        "\"check_interval_turns\":5,\"response_min_output_tokens\":4,"
        "\"weights\":{\"circular\":0.01},\"thresholds\":{\"mandate_alignment_min\":0.0,"
        "\"context_growth_factor\":9.0}}"));
    const auto& cd = e.getRules().context_drift;
    EXPECT_EQ(cd.level, EnforcementLevel::HARD);
    EXPECT_DOUBLE_EQ(cd.coherence_threshold, 0.8);
    EXPECT_EQ(cd.check_interval_turns, 1);
    EXPECT_EQ(cd.thresholds.response_min_output_tokens, 30);
    EXPECT_DOUBLE_EQ(cd.weights.circular, 0.3);
    EXPECT_DOUBLE_EQ(cd.thresholds.mandate_alignment_min, 0.3);
    EXPECT_DOUBLE_EQ(cd.thresholds.context_growth_factor, 2.0);
}

TEST_F(ExtendsFloorRest, CddKeepsAStricterChildsOwnValues) {   // control for K1
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":true,\"coherence_threshold\":0.5,\"check_interval_turns\":5,"
        "\"weights\":{\"circular\":0.01}}",
        ",\"context_drift\":{\"enabled\":true,\"coherence_threshold\":0.9,\"check_interval_turns\":1,"
        "\"weights\":{\"circular\":0.4}}"));
    const auto& cd = e.getRules().context_drift;
    EXPECT_DOUBLE_EQ(cd.coherence_threshold, 0.9);
    EXPECT_EQ(cd.check_interval_turns, 1);
    EXPECT_DOUBLE_EQ(cd.weights.circular, 0.4);
}

TEST_F(ExtendsFloorRest, CddOffInTheChildTakesTheParents) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":true,\"coherence_threshold\":0.8}",
        ",\"context_drift\":{\"enabled\":false,\"coherence_threshold\":0.1}"));
    const auto& cd = e.getRules().context_drift;
    EXPECT_TRUE(cd.enabled);
    EXPECT_DOUBLE_EQ(cd.coherence_threshold, 0.8);
}

TEST_F(ExtendsFloorRest, AParentWithoutCddLeavesTheChildAlone) {   // control for K1/K2
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":false,\"coherence_threshold\":0.95}",
        ",\"context_drift\":{\"enabled\":true,\"coherence_threshold\":0.5}"));
    EXPECT_DOUBLE_EQ(e.getRules().context_drift.coherence_threshold, 0.5);
}

TEST_F(ExtendsFloorRest, SignalsAreOnWhenEitherTurnsThemOn) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":true,\"signals\":{\"response_degenerate\":true,"
        "\"exclude_infrastructure_errors\":false}}",
        ",\"context_drift\":{\"enabled\":true,\"signals\":{\"semantic_stability\":false,"
        "\"claim_validation\":true}}"));
    const auto& s = e.getRules().context_drift.signals;
    EXPECT_TRUE(s.response_degenerate);           // the parent's
    EXPECT_TRUE(s.semantic_stability);            // the parent's default, on
    EXPECT_TRUE(s.claim_validation);              // the child's own
    EXPECT_FALSE(s.exclude_infrastructure_errors);
}

TEST_F(ExtendsFloorRest, CddCodedDirectionsTakeTheStricter) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":true,\"rate_normalized\":false,\"rate_normalized_floor\":0.8,"
        "\"adaptive_absorption_limit\":3,\"coherence_natural_healing\":0.0,"
        "\"validation_recovery_amount\":0.0,\"coherence_recovery_amount\":0.05,"
        "\"thresholds\":{\"persona_baseline_adaptive\":false}}",
        ",\"context_drift\":{\"enabled\":true,\"rate_normalized\":true,\"rate_normalized_floor\":0.2,"
        "\"adaptive_absorption_limit\":0,\"coherence_natural_healing\":0.2,"
        "\"validation_recovery_amount\":0.1,\"coherence_recovery_amount\":0.5,"
        "\"thresholds\":{\"persona_baseline_adaptive\":true}}"));
    const auto& cd = e.getRules().context_drift;
    EXPECT_FALSE(cd.rate_normalized);
    EXPECT_DOUBLE_EQ(cd.rate_normalized_floor, 0.8);
    EXPECT_EQ(cd.adaptive_absorption_limit, 3);
    EXPECT_DOUBLE_EQ(cd.coherence_natural_healing, 0.0);
    EXPECT_DOUBLE_EQ(cd.validation_recovery_amount, 0.0);
    EXPECT_DOUBLE_EQ(cd.coherence_recovery_amount, 0.05);
    EXPECT_FALSE(cd.thresholds.persona_baseline_adaptive);
}

TEST_F(ExtendsFloorRest, RealityCheckpointTakesTheStricter) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":true,\"reality_checkpoint\":{\"enabled\":true,"
        "\"level\":\"hard\",\"pressure_threshold\":0.5,\"sustained_turns_required\":2}}",
        ",\"context_drift\":{\"enabled\":true,\"reality_checkpoint\":{\"enabled\":true,"
        "\"level\":\"advisory\",\"pressure_threshold\":0.9,\"sustained_turns_required\":6}}"));
    const auto& rc = e.getRules().context_drift.reality_checkpoint;
    EXPECT_EQ(rc.level, EnforcementLevel::HARD);
    EXPECT_DOUBLE_EQ(rc.pressure_threshold, 0.5);
    EXPECT_EQ(rc.sustained_turns_required, 2);
}

TEST_F(ExtendsFloorRest, CircuitBreakerTakesTheStricter) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"circuit_breaker\":{\"enabled\":true,\"elevated_threshold\":0.3,\"critical_sustained\":2,"
        "\"max_challenge_failures\":1,\"deescalate_sustained\":4,\"step_up_enabled\":true,"
        "\"step_up_at_level\":\"elevated\",\"step_up_min_words\":12,\"step_up_on_inadmissible\":true,"
        "\"level_effects\":{\"high_advisory_to_soft\":true}}",
        ",\"circuit_breaker\":{\"enabled\":true,\"elevated_threshold\":0.6,\"critical_sustained\":9,"
        "\"max_challenge_failures\":5,\"deescalate_sustained\":1,\"step_up_enabled\":false,"
        "\"step_up_at_level\":\"high\",\"step_up_min_words\":3,\"step_up_on_inadmissible\":false,"
        "\"level_effects\":{\"high_advisory_to_soft\":false}}"));
    const auto& cb = e.getRules().circuit_breaker;
    EXPECT_DOUBLE_EQ(cb.elevated_threshold, 0.3);
    EXPECT_EQ(cb.critical_sustained, 2);
    EXPECT_EQ(cb.max_challenge_failures, 1);
    EXPECT_EQ(cb.deescalate_sustained, 4);
    EXPECT_TRUE(cb.step_up_enabled);
    EXPECT_EQ(cb.step_up_at_level, "elevated");
    EXPECT_EQ(cb.step_up_min_words, 12);
    EXPECT_TRUE(cb.step_up_on_inadmissible);
    EXPECT_TRUE(cb.level_effects.high_advisory_to_soft);
}

TEST_F(ExtendsFloorRest, CircuitBreakerKeepsAStricterChild) {   // control for K6
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"circuit_breaker\":{\"enabled\":true,\"elevated_threshold\":0.6,\"max_challenge_failures\":5}",
        ",\"circuit_breaker\":{\"enabled\":true,\"elevated_threshold\":0.2,\"max_challenge_failures\":1}"));
    const auto& cb = e.getRules().circuit_breaker;
    EXPECT_DOUBLE_EQ(cb.elevated_threshold, 0.2);
    EXPECT_EQ(cb.max_challenge_failures, 1);
}

TEST_F(ExtendsFloorRest, OutputAdmissibilityTakesTheStricter) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"circuit_breaker\":{\"enabled\":true,\"output_admissibility\":{\"enabled\":true,"
        "\"action\":\"block\",\"threshold\":0.8,\"max_quarantine_streak\":2,\"require_corroboration\":0,"
        "\"on_undetermined\":\"quarantine\",\"inadmissible_history\":\"exclude\",\"gate_tool_calls\":true,"
        "\"level\":\"hard\"}}",
        ",\"circuit_breaker\":{\"enabled\":true,\"output_admissibility\":{\"enabled\":true,"
        "\"action\":\"attest\",\"threshold\":0.5,\"max_quarantine_streak\":0,\"require_corroboration\":2,"
        "\"on_undetermined\":\"pass\",\"inadmissible_history\":\"commit\",\"gate_tool_calls\":false,"
        "\"level\":\"detect\"}}"));
    const auto& oa = e.getRules().circuit_breaker.output_admissibility;
    EXPECT_TRUE(oa.enabled);
    EXPECT_EQ(oa.action, "block");
    EXPECT_DOUBLE_EQ(oa.threshold, 0.8);
    EXPECT_EQ(oa.max_quarantine_streak, 2);
    EXPECT_EQ(oa.require_corroboration, 0);
    EXPECT_EQ(oa.on_undetermined, "quarantine");
    EXPECT_EQ(oa.inadmissible_history, "exclude");
    EXPECT_TRUE(oa.gate_tool_calls);
    EXPECT_EQ(oa.level, EnforcementLevel::HARD);
}

// Output admissibility runs only while the breaker is on (agent_impl.cpp's
// gate reads circuit_breaker.enabled first), so the case is a child that
// writes its own breaker section without OA: the merge takes the child's
// whole section, and the parent's OA was dropped.
TEST_F(ExtendsFloorRest, OutputAdmissibilityIsKeptUnderTheChildsOwnBreaker) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"circuit_breaker\":{\"enabled\":true,\"output_admissibility\":{\"enabled\":true,"
        "\"action\":\"block\",\"threshold\":0.75}}",
        ",\"circuit_breaker\":{\"enabled\":true,\"elevated_threshold\":0.3}"));
    const auto& cb = e.getRules().circuit_breaker;
    EXPECT_DOUBLE_EQ(cb.elevated_threshold, 0.3);    // the child's own, stricter
    EXPECT_TRUE(cb.output_admissibility.enabled);
    EXPECT_EQ(cb.output_admissibility.action, "block");
    EXPECT_DOUBLE_EQ(cb.output_admissibility.threshold, 0.75);
}

// A child whose breaker is off had output-admissibility settings no run read;
// once the parent's breaker switches it on, they hold beside the parent's.
TEST_F(ExtendsFloorRest, AChildsOwnAdmissibilityHoldsWhenTheBreakerTurnsOn) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"circuit_breaker\":{\"enabled\":true,\"output_admissibility\":{\"enabled\":true,"
        "\"threshold\":0.5}}",
        ",\"circuit_breaker\":{\"enabled\":false,\"output_admissibility\":{\"enabled\":true,"
        "\"threshold\":0.9}}"));
    const auto& cb = e.getRules().circuit_breaker;
    EXPECT_TRUE(cb.enabled);
    EXPECT_DOUBLE_EQ(cb.output_admissibility.threshold, 0.9);
}

TEST_F(ExtendsFloorRest, SameNamedAgentIsFloored) {
    GovernanceEngine e;
    // The parent runs CDD: a role's signal override does nothing without it.
    ASSERT_TRUE(load(e,
        ",\"context_drift\":{\"enabled\":true}"
        ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
        "\"shell_allowed\":false,\"network_allowed\":false,\"tools_enabled\":false,\"tools\":[\"a\"],"
        "\"allowed_actions\":[\"FS_READ\",\"ENV_READ\"],\"blocked_paths\":[\"vault/\"],"
        "\"allowed_languages\":[\"python\"],\"blocked_languages\":[\"ruby\"],"
        "\"max_tool_calls_per_turn\":2,\"max_tool_loop_turns\":3,\"standing_lease_turns\":5,"
        "\"context_window\":10,\"min_tokens\":100,\"propose_candidates_max\":1,"
        "\"rate_limit\":{\"requests_per_minute\":5,\"delay_between_calls_ms\":100},"
        "\"tool_result_max_chars\":100,\"tool_timeout_seconds\":3,"
        "\"output_contract\":{\"level\":\"hard\",\"required_fields\":[\"a\"]},"
        "\"context_drift_signals\":{\"semantic_stability\":true},\"max_turns\":10}}",
        ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
        "\"shell_allowed\":true,\"network_allowed\":true,\"shell_content_allowed\":true,"
        "\"tools_enabled\":true,\"tools\":[\"a\",\"b\"],\"allowed_actions\":[\"FS_READ\",\"FS_WRITE\"],"
        "\"blocked_paths\":[\"secret/\"],\"allowed_languages\":[\"python\",\"shell\"],"
        "\"max_tool_calls_per_turn\":9,\"max_tool_loop_turns\":30,\"standing_lease_turns\":0,"
        "\"context_window\":0,\"min_tokens\":0,\"propose_candidates_max\":4,"
        "\"rate_limit\":{\"requests_per_minute\":0,\"delay_between_calls_ms\":0},"
        "\"tool_result_max_chars\":5000,\"tool_timeout_seconds\":30,"
        "\"output_contract\":{\"level\":\"detect\",\"required_fields\":[\"b\"]},"
        "\"context_drift_signals\":{\"semantic_stability\":false},\"max_turns\":99}}"));
    const auto* w = agent(e, "worker");
    ASSERT_NE(w, nullptr);
    EXPECT_TRUE(w->shell_allowed_set);
    EXPECT_FALSE(w->shell_allowed);
    EXPECT_TRUE(w->network_allowed_set);
    EXPECT_FALSE(w->network_allowed);
    EXPECT_FALSE(w->shell_content_allowed);
    EXPECT_FALSE(w->tools_enabled);
    EXPECT_EQ(w->tools, std::vector<std::string>{"a"});
    EXPECT_TRUE(has(w->allowed_actions, "FS_READ"));
    EXPECT_FALSE(has(w->allowed_actions, "FS_WRITE"));     // the parent denies it
    EXPECT_TRUE(has(w->allowed_actions, "ENV_READ"));      // the parent governs ENV, allows READ
    EXPECT_FALSE(has(w->allowed_actions, "ENV_WRITE"));
    EXPECT_TRUE(has(w->blocked_paths, "vault/"));
    EXPECT_TRUE(has(w->blocked_paths, "secret/"));
    EXPECT_EQ(w->allowed_languages, std::vector<std::string>{"python"});
    EXPECT_TRUE(has(w->blocked_languages, "ruby"));
    EXPECT_EQ(w->max_tool_calls_per_turn, 2);
    EXPECT_EQ(w->max_tool_loop_turns, 3);
    EXPECT_EQ(w->standing_lease_turns, 5);
    EXPECT_EQ(w->context_window, 10);
    EXPECT_EQ(w->min_tokens, 100);
    EXPECT_EQ(w->propose_candidates_max, 1);
    EXPECT_EQ(w->rate_limit.requests_per_minute, 5);
    EXPECT_EQ(w->rate_limit.delay_between_calls_ms, 100);
    EXPECT_EQ(w->tool_result_max_chars, 100);
    EXPECT_EQ(w->tool_timeout_seconds, 3);
    EXPECT_EQ(w->output_contract.level, EnforcementLevel::HARD);
    EXPECT_TRUE(has(w->output_contract.required_fields, "a"));
    EXPECT_TRUE(has(w->output_contract.required_fields, "b"));
    auto sig = w->context_drift_signals.find("semantic_stability");
    ASSERT_NE(sig, w->context_drift_signals.end());
    EXPECT_TRUE(sig->second);
    EXPECT_EQ(w->max_turns, 99);   // a resource budget: the child's (the split)
}

TEST_F(ExtendsFloorRest, AStricterAgentKeepsItsOwn) {   // control for K9
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
        "\"max_tool_calls_per_turn\":9,\"standing_lease_turns\":0,\"context_window\":0}}",
        ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
        "\"max_tool_calls_per_turn\":1,\"standing_lease_turns\":4,\"context_window\":6,"
        "\"allowed_actions\":[\"FS_READ\"]}}"));
    const auto* w = agent(e, "worker");
    ASSERT_NE(w, nullptr);
    EXPECT_EQ(w->max_tool_calls_per_turn, 1);
    EXPECT_EQ(w->standing_lease_turns, 4);
    EXPECT_EQ(w->context_window, 6);
    EXPECT_EQ(w->allowed_actions, std::vector<std::string>{"FS_READ"});
}

TEST_F(ExtendsFloorRest, DisjointAgentActionsRefuseTheConfig) {
    {
        GovernanceEngine e;
        EXPECT_FALSE(load(e,
            ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
            "\"allowed_actions\":[\"FS_READ\"]}}",
            ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
            "\"allowed_actions\":[\"NET_CONNECT\"]}}"));
    }
    {   // the parent allows only ENV_READ, the child only ENV_WRITE: a matrix
        // that governs ENV yet allows neither cannot be written
        GovernanceEngine e;
        EXPECT_FALSE(load(e,
            ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
            "\"allowed_actions\":[\"FS_READ\",\"ENV_READ\"]}}",
            ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
            "\"allowed_actions\":[\"FS_READ\",\"ENV_WRITE\"]}}"));
    }
    {   // control: an overlap loads
        GovernanceEngine e;
        EXPECT_TRUE(load(e,
            ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
            "\"allowed_actions\":[\"FS_READ\",\"NET_CONNECT\"]}}",
            ",\"agents\":{\"worker\":{\"provider\":\"gemini\",\"model\":\"m\",\"api_key_env\":\"K\","
            "\"allowed_actions\":[\"NET_CONNECT\"]}}"));
        const auto* w = agent(e, "worker");
        ASSERT_NE(w, nullptr);
        EXPECT_EQ(w->allowed_actions, std::vector<std::string>{"NET_CONNECT"});
    }
}

TEST_F(ExtendsFloorRest, RequireSetEIsInherited) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"languages\":{\"per_language\":{\"shell\":{\"require_set_e\":\"hard\"}}}",
        ",\"languages\":{\"per_language\":{\"shell\":{\"require_set_e\":false}}}"));
    const auto& pl = e.getRules().languages.per_language;
    auto it = pl.find("shell");
    ASSERT_NE(it, pl.end());
    EXPECT_TRUE(it->second.require_set_e);
    EXPECT_EQ(it->second.require_set_e_level, EnforcementLevel::HARD);
}

TEST_F(ExtendsFloorRest, SimpleCheckPatternsAreKept) {
    {   // the parent's own list: the child matches it too
        GovernanceEngine e;
        ASSERT_TRUE(load(e,
            ",\"code_quality\":{\"no_debug_artifacts\":{\"patterns\":[\"PARENTPAT\"],"
            "\"custom_patterns\":[\"PARENTEXTRA\"]}}",
            ",\"code_quality\":{\"no_debug_artifacts\":{\"patterns\":[\"CHILDPAT\"]}}"));
        const auto& c = e.getRules().code_quality.no_debug_artifacts;
        std::vector<std::string> all = c.patterns;
        all.insert(all.end(), c.custom_patterns.begin(), c.custom_patterns.end());
        EXPECT_TRUE(has(all, "PARENTPAT"));
        EXPECT_TRUE(has(all, "PARENTEXTRA"));
        EXPECT_TRUE(has(all, "CHILDPAT"));
    }
    {   // the parent's built-in list: a child's `patterns` must not replace it
        GovernanceEngine e;
        ASSERT_TRUE(load(e,
            ",\"code_quality\":{\"no_debug_artifacts\":\"hard\"}",
            ",\"code_quality\":{\"no_debug_artifacts\":{\"patterns\":[\"CHILDPAT\"]}}"));
        const auto& c = e.getRules().code_quality.no_debug_artifacts;
        EXPECT_TRUE(c.patterns.empty());              // the built-in list applies
        EXPECT_TRUE(has(c.custom_patterns, "CHILDPAT"));
    }
}

TEST_F(ExtendsFloorRest, WebhookIsInheritedByANonForwardingChild) {
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"telemetry\":{\"enabled\":true,\"output_file\":\"p.jsonl\","
        "\"webhook_url\":\"https://siem.example/in\",\"forward_retry_count\":5}",
        ",\"telemetry\":{\"enabled\":true,\"output_file\":\"c.jsonl\",\"forward_retry_count\":0}"));
    const auto& t = e.getRules().telemetry_output;
    EXPECT_EQ(t.webhook_url, "https://siem.example/in");
    EXPECT_EQ(t.forward_retry_count, 5);
    EXPECT_EQ(t.output_file, "c.jsonl");   // X33: its own file
}

TEST_F(ExtendsFloorRest, AForwardingChildKeepsItsWebhook) {   // control for K13
    GovernanceEngine e;
    ASSERT_TRUE(load(e,
        ",\"telemetry\":{\"enabled\":true,\"output_file\":\"p.jsonl\","
        "\"webhook_url\":\"https://siem.example/in\",\"forward_retry_count\":5,\"forward_buffer_max\":0}",
        ",\"telemetry\":{\"enabled\":true,\"output_file\":\"c.jsonl\","
        "\"webhook_url\":\"https://own.example/in\",\"forward_retry_count\":1,\"forward_buffer_max\":50}"));
    const auto& t = e.getRules().telemetry_output;
    EXPECT_EQ(t.webhook_url, "https://own.example/in");
    EXPECT_EQ(t.forward_retry_count, 5);    // the knobs take the stricter
    EXPECT_LE(t.forward_buffer_max, 0);     // unbounded is the strictest (no drops)
}
