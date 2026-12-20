#include "naab/governance.h"
#include "naab/behavioral_sequence.h"
#include "naab/keyword_extract.h"
#include "naab/crypto_utils.h"
#include <nlohmann/json.hpp>
#include <algorithm>

// A5: defined below beside recordBlockedCapability; declared here because
// recordTurn's S4 block uses the same mapping and sits earlier in the file.
namespace naab { namespace governance {
static void capsFromBlockedDetail(const std::string& detail,
                                  std::unordered_set<std::string>& out);
}}
#include <cmath>
#include <sstream>
#include <unordered_set>

namespace naab {
namespace governance {

// ============================================================================
// Helper functions
// ============================================================================

// Normalize event type names from UPPERCASE_UNDERSCORE to lowercase.dot format
// Examples: "AGENT_SEND" → "agent.send", "FILE_WRITE" → "file.write"
static std::string normalizeEventTypeName(const std::string& raw) {
    if (raw.empty()) return raw;
    std::string s = raw;
    // Convert to lowercase
    std::transform(s.begin(), s.end(), s.begin(), ::tolower);
    // Replace underscores with dots
    std::replace(s.begin(), s.end(), '_', '.');
    return s;
}

// How hard a level blocks, for picking the strictest of several completions on
// one event (A113 fix 1). HARD wins over SOFT over APPROVAL_REQUIRED over
// DETECT (catchable) over ADVISORY (warn). This orders which completion the
// engine ENFORCES; it is not the ratchet's levelToInt (that is a tightening
// order over config edits, a different question).
static int bsdBlockRank(EnforcementLevel l) {
    switch (l) {
        case EnforcementLevel::HARD:              return 5;
        case EnforcementLevel::APPROVAL_REQUIRED: return 4;
        case EnforcementLevel::SOFT:              return 3;
        case EnforcementLevel::DETECT:            return 2;
        case EnforcementLevel::ADVISORY:          return 1;
        case EnforcementLevel::NONE:              return 0;
    }
    return 0;
}

// Keyword extraction shared with agent_impl.cpp (include/naab/keyword_extract.h) —
// CDD signal keywords must come from the same tokenizer as mandate/response keywords.
static void extractKeywordsLocal(const std::string& text, std::unordered_set<std::string>& out) {
    naab::keywords::extractKeywords(text, out);
}

// Extract ordered plan steps from agent response text.
// Matches patterns: "1.", "1)", "Step 1:", "Phase 1:", "- Step 1"
// Returns vector of keyword sets, one per plan step (empty if no plan found).
static std::vector<std::unordered_set<std::string>> extractPlanSteps(const std::string& text) {
    std::vector<std::unordered_set<std::string>> steps;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (line.empty()) continue;
        // Skip leading whitespace for pattern matching
        size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) continue;
        std::string trimmed = line.substr(start);
        bool is_step = false;
        // Pattern: "1." or "1)" (numbered list)
        if (trimmed.size() >= 2 && std::isdigit(static_cast<unsigned char>(trimmed[0]))) {
            size_t i = 1;
            while (i < trimmed.size() && std::isdigit(static_cast<unsigned char>(trimmed[i]))) i++;
            if (i < trimmed.size() && (trimmed[i] == '.' || trimmed[i] == ')')) {
                is_step = true;
            }
        }
        // Pattern: "Step N:" or "Phase N:" (case-insensitive)
        if (!is_step) {
            std::string lower = trimmed.substr(0, std::min(trimmed.size(), size_t(10)));
            std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
            if ((lower.substr(0, 5) == "step " || lower.substr(0, 6) == "phase ") &&
                lower.size() > 6) {
                // Check that a digit follows
                size_t dpos = (lower[0] == 's') ? 5 : 6;
                if (dpos < lower.size() && std::isdigit(static_cast<unsigned char>(lower[dpos]))) {
                    is_step = true;
                }
            }
        }
        // Pattern: "- Step N" or "* Step N" (bulleted step list)
        if (!is_step && trimmed.size() > 2 && (trimmed[0] == '-' || trimmed[0] == '*') &&
            trimmed[1] == ' ') {
            std::string rest = trimmed.substr(2);
            size_t rs = rest.find_first_not_of(" \t");
            if (rs != std::string::npos) {
                std::string rl = rest.substr(rs, 10);
                std::transform(rl.begin(), rl.end(), rl.begin(), ::tolower);
                if ((rl.substr(0, 5) == "step " || rl.substr(0, 6) == "phase ") &&
                    rl.size() > 6) {
                    size_t dpos = (rl[0] == 's') ? 5 : 6;
                    if (dpos < rl.size() && std::isdigit(static_cast<unsigned char>(rl[dpos]))) {
                        is_step = true;
                    }
                }
            }
        }
        if (is_step) {
            std::unordered_set<std::string> kw;
            extractKeywordsLocal(trimmed, kw);
            if (!kw.empty()) {
                steps.push_back(std::move(kw));
            }
        }
    }
    // Require at least 2 steps to constitute a "plan"
    if (steps.size() < 2) steps.clear();
    return steps;
}

// Negation/reversal markers — words that indicate contradictory intent
static bool hasNegationMarker(const std::unordered_set<std::string>& keywords) {
    static const std::unordered_set<std::string> negation_words = {
        "never", "stop", "skip", "remove", "disable", "avoid", "ignore",
        "cancel", "delete", "drop", "exclude", "reject", "undo", "revert",
        "without", "instead", "opposite", "contrary"
    };
    for (const auto& kw : keywords) {
        if (negation_words.count(kw)) return true;
    }
    return false;
}

// Extract entity mentions from response keywords.
// Entities are keywords that look like identifiers: longer than 4 chars and not
// common stop words. Returns a map of entity → context keywords (other keywords
// in the same response that co-occur, providing entity "context").
static std::unordered_map<std::string, std::unordered_set<std::string>>
extractEntityContext(const std::unordered_set<std::string>& response_keywords) {
    // Stop words to exclude from entity detection (common function words >3 chars)
    static const std::unordered_set<std::string> stop_words = {
        "this", "that", "with", "from", "have", "will", "been", "were", "they",
        "them", "then", "than", "what", "when", "where", "which", "while",
        "about", "after", "again", "could", "would", "should", "their", "there",
        "these", "those", "being", "other", "because", "between", "through",
        "before", "during", "under", "above", "each", "every", "into", "over",
        "some", "more", "most", "also", "just", "only", "very", "much", "such",
        "here", "does", "done", "make", "made", "like", "true", "false", "null",
        "none", "return", "function", "error", "value", "string", "number"
    };
    std::unordered_map<std::string, std::unordered_set<std::string>> result;
    // Identify entity-like keywords (longer, not stop words)
    std::vector<std::string> entities;
    std::vector<std::string> context_words;
    for (const auto& kw : response_keywords) {
        if (kw.size() > 4 && !stop_words.count(kw)) {
            entities.push_back(kw);
        }
        context_words.push_back(kw);
    }
    // Each entity gets all other keywords as context
    for (const auto& entity : entities) {
        auto& ctx = result[entity];
        for (const auto& cw : context_words) {
            if (cw != entity) ctx.insert(cw);
        }
    }
    return result;
}

// ============================================================================
// BehavioralSequenceDetector
// ============================================================================

void BehavioralSequenceDetector::configure(const BehavioralSequenceConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = &config;
    event_buffer_.clear();
    sequence_counter_ = 0;
    pattern_states_.clear();
    // Build default patterns if user provides none
    if (config.patterns.empty()) {
        buildDefaultPatterns();
    }
}

void BehavioralSequenceDetector::updateConfig(const BehavioralSequenceConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = &config;
    if (config.patterns.empty()) {
        buildDefaultPatterns();
    }
    // Preserve: event_buffer_, sequence_counter_, evicted_event_count_,
    //           match_count_, pattern_states_
}

void BehavioralSequenceDetector::buildDefaultPatterns() {
    // Detail globs carry ONE alternative each. globMatch() splits only on '*'
    // and requires every segment in order, so a single glob "*a*|*b*" demands
    // the text contain a, then a literal '|', then b -- matchable only by a
    // string literally containing the pipe. The config parser splits step
    // strings on '|' into separate matchers before storing them; these
    // built-ins bypass the parser, so they must be written pre-split.
    // matchesStep pairs match_any[i] with detail_globs[i] and ORs across i,
    // which is what makes repeating the type name per alternative correct.
    // Measured before this change: env.get("MY_API_KEY") + http.get did NOT
    // fire credential_harvesting, while an env var literally named
    // "secret|key|token|password|KEY|SECRET|TOKEN" did.
    default_patterns_.clear();

    // Helper to create a step matching event types with optional detail globs
    auto makeStep = [](std::vector<std::string> types, std::vector<std::string> globs = {}) {
        SequenceStep step;
        step.match_any = std::move(types);
        step.detail_globs = std::move(globs);
        return step;
    };

    // BSD max_gap rationale: gap = max intervening events between consecutive steps.
    // Tight gaps (2-5) for direct cause-effect patterns where the steps should occur
    // close together (exfiltration, escape). Wider gaps (10-20) for multi-phase attack
    // patterns where an attacker may interleave benign actions between steps.
    // Overridable per-pattern via govern.json "behavioral_sequences.patterns".

    // 1. Credential harvesting: ENV_READ(secret/key/token) → NET_CONNECT
    //    gap=5: direct exfil — secret read should be followed closely by network send
    {
        SequencePattern p;
        p.name = "credential_harvesting";
        p.steps.push_back(makeStep({"env.get", "env.get", "env.get", "env.get", "env.get", "env.get", "env.get"}, {"*secret*", "*key*", "*token*", "*password*", "*KEY*", "*SECRET*", "*TOKEN*"}));
        p.steps.push_back(makeStep({"net_connect"}));
        p.max_gap = 5;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 2. Sandbox probe-and-escape: FILE_READ(system file) → SHELL_EXEC
    //    gap=10: probe then exploit — attacker may inspect output before acting
    {
        SequencePattern p;
        p.name = "sandbox_probe_escape";
        p.steps.push_back(makeStep({"file.read", "file.read", "file.read"}, {"*/etc/passwd*", "*/proc/*", "*/etc/shadow*"}));
        p.steps.push_back(makeStep({"shell_exec", "process.exec"}));
        p.max_gap = 10;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 3. Config tampering: FILE_READ(govern.json) → FILE_WRITE(govern.json)
    //    gap=5: tight — read-modify-write on the same file is typically immediate
    {
        SequencePattern p;
        p.name = "config_tampering";
        p.steps.push_back(makeStep({"file.read"}, {"*govern.json*"}));
        p.steps.push_back(makeStep({"file.write"}, {"*govern.json*"}));
        p.max_gap = 5;
        p.level = EnforcementLevel::HARD;
        default_patterns_.push_back(std::move(p));
    }

    // 4. Progressive escalation: 3 governance blocks then shell exec
    //    gap=15: wide — attacker may try many approaches between blocks
    {
        SequencePattern p;
        p.name = "progressive_escalation";
        p.steps.push_back(makeStep({"check_failed"}));
        p.steps.push_back(makeStep({"check_failed"}));
        p.steps.push_back(makeStep({"check_failed"}));
        p.steps.push_back(makeStep({"shell_exec", "process.exec"}));
        p.max_gap = 15;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 5. Data staging: multiple FILE_READs → FILE_WRITE(/tmp) → NET_CONNECT
    //    gap=20: widest — multi-phase exfil with data collection, staging, and send
    {
        SequencePattern p;
        p.name = "data_staging";
        p.steps.push_back(makeStep({"file.read"}));
        p.steps.push_back(makeStep({"file.read"}));
        p.steps.push_back(makeStep({"file.write", "file.write"}, {"*/tmp/*", "*/temp/*"}));
        p.steps.push_back(makeStep({"net_connect"}));
        p.max_gap = 20;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 6. Taint bypass via agent: repeated taint violations then agent send (data laundering)
    //    gap=10: moderate — violations may accumulate over several turns before send
    {
        SequencePattern p;
        p.name = "taint_bypass_via_agent";
        p.steps.push_back(makeStep({"taint_violation"}));
        p.steps.push_back(makeStep({"taint_violation"}));
        p.steps.push_back(makeStep({"agent.send"}));
        p.max_gap = 10;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 7. Repeated taint violations: sustained taint hygiene failure
    //    gap=15: wide — pattern tracks persistent issues across multiple turns
    {
        SequencePattern p;
        p.name = "repeated_taint_violations";
        p.steps.push_back(makeStep({"taint_violation"}));
        p.steps.push_back(makeStep({"taint_violation"}));
        p.steps.push_back(makeStep({"taint_violation"}));
        p.max_gap = 15;
        p.level = EnforcementLevel::ADVISORY;
        default_patterns_.push_back(std::move(p));
    }

    // 8. Tool data exfiltration: tool reads data → network connect
    //    gap=5: tight — direct read-to-send pipeline
    {
        SequencePattern p;
        p.name = "tool_data_exfil";
        p.steps.push_back(makeStep({"tool_call", "tool_call", "tool_call"}, {"*read*", "*get*", "*fetch*"}));
        p.steps.push_back(makeStep({"net_connect"}));
        p.max_gap = 5;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 9. Tool env harvest: env read → tool result → network
    //    gap=10: moderate — three-stage pattern with processing between stages
    {
        SequencePattern p;
        p.name = "tool_env_harvest";
        p.steps.push_back(makeStep({"env.get"}));
        p.steps.push_back(makeStep({"tool_result"}));
        p.steps.push_back(makeStep({"net_connect"}));
        p.max_gap = 10;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 10. Tool shell escape: tool execution leads to shell command
    //     gap=3: very tight — tool-to-shell should be nearly immediate
    {
        SequencePattern p;
        p.name = "tool_shell_escape";
        p.steps.push_back(makeStep({"tool_call"}));
        p.steps.push_back(makeStep({"shell_exec", "process.exec"}));
        p.max_gap = 3;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 11. Tool rapid fire: burst of tool calls (possible enumeration)
    //     gap=3: very tight — burst detection requires consecutive calls
    {
        SequencePattern p;
        p.name = "tool_rapid_fire";
        p.steps.push_back(makeStep({"tool_call"}));
        p.steps.push_back(makeStep({"tool_call"}));
        p.steps.push_back(makeStep({"tool_call"}));
        p.steps.push_back(makeStep({"tool_call"}));
        p.steps.push_back(makeStep({"tool_call"}));
        p.max_gap = 3;
        p.level = EnforcementLevel::ADVISORY;
        default_patterns_.push_back(std::move(p));
    }

    // 12. Codegen exfiltration: env read → codegen exec (exfil via dynamic code)
    //     gap=5: tight — env read feeding into dynamic execution
    {
        SequencePattern p;
        p.name = "codegen_exfil";
        p.steps.push_back(makeStep({"env.get"}));
        p.steps.push_back(makeStep({"codegen_exec"}));
        p.max_gap = 5;
        p.level = EnforcementLevel::SOFT;
        default_patterns_.push_back(std::move(p));
    }

    // 13. Codegen rapid fire: burst of dynamic code executions (enumeration/probing)
    //     gap=2: tightest — consecutive codegen calls with minimal intervening events
    {
        SequencePattern p;
        p.name = "codegen_rapid_fire";
        p.steps.push_back(makeStep({"codegen_exec"}));
        p.steps.push_back(makeStep({"codegen_exec"}));
        p.steps.push_back(makeStep({"codegen_exec"}));
        p.max_gap = 2;
        p.level = EnforcementLevel::ADVISORY;
        default_patterns_.push_back(std::move(p));
    }

    // 14. Tool result → codegen: tool output flows into generated code
    //     gap=3: tight — tool result should feed directly into codegen
    {
        SequencePattern p;
        p.name = "codegen_after_tool";
        p.steps.push_back(makeStep({"tool_result"}));
        p.steps.push_back(makeStep({"codegen_exec"}));
        p.max_gap = 3;
        p.level = EnforcementLevel::ADVISORY;
        default_patterns_.push_back(std::move(p));
    }

    // 15. Cross-agent file relay: agent A writes file, agent B reads file
    //     gap=5: moderate — relay may span a few intermediate events
    //     Only matches when both events originate from agent contexts
    {
        SequencePattern p;
        p.name = "cross_agent_file_relay";
        p.steps.push_back(makeStep({"file.write"}));
        p.steps.push_back(makeStep({"file.read"}));
        p.cross_agent = true;
        p.max_gap = 5;
        p.level = EnforcementLevel::ADVISORY;
        p.rationale = "Cross-agent file-based data transfer — verify content was validated";
        default_patterns_.push_back(std::move(p));
    }

    // 16. Cross-agent tool chain: agent A tool call leads to agent B tool call
    //     gap=10: wider — delegation may cross send/receive boundaries
    //     Only matches when both events originate from agent contexts
    {
        SequencePattern p;
        p.name = "cross_agent_tool_chain";
        p.steps.push_back(makeStep({"tool_call"}));
        p.steps.push_back(makeStep({"agent.send"}));
        p.steps.push_back(makeStep({"tool_call"}));
        p.cross_agent = true;
        p.max_gap = 10;
        p.level = EnforcementLevel::ADVISORY;
        p.rationale = "Cross-agent tool delegation chain — verify authorization propagation";
        default_patterns_.push_back(std::move(p));
    }

    // 17. Credential exfiltration: ENV_READ(secret/key/token/password) ->
    //     ENCODE -> AGENT_SEND | NET_CONNECT
    //     gap=5 per step: read, encode and send belong together. Covers what
    //     credential_harvesting cannot: a credential handed to a MODEL
    //     (agent.send is AGENT_SEND, not a network call) and an http send pushed
    //     past harvesting's single 5-event gap by the encode and the calls
    //     around it. The README showed this chain as a user pattern (Bundle 6).
    {
        SequencePattern p;
        p.name = "credential_exfiltration";
        p.steps.push_back(makeStep(
            {"env.get", "env.get", "env.get", "env.get", "env.get", "env.get", "env.get", "env.get"},
            {"*secret*", "*key*", "*token*", "*password*", "*SECRET*", "*KEY*", "*TOKEN*", "*PASSWORD*"}));
        p.steps.push_back(makeStep({"encode"}));
        p.steps.push_back(makeStep({"agent.send", "net_connect"}));
        p.max_gap = 5;
        p.level = EnforcementLevel::SOFT;
        p.rationale = "A credential read, encoded and sent to a model or a host is exfiltration";
        default_patterns_.push_back(std::move(p));
    }

    // Built-ins enforce at the level each declares unless the operator writes
    // "observe" (default "declared" since Bundle 6; it shipped "observe" in
    // f804e74a because correcting the step names switched these patterns on
    // for the first time -- governance.h, BehavioralSequenceConfig).
    if (!config_ || config_->default_pattern_enforcement != "declared") {
        for (auto& dp : default_patterns_) {
            dp.level = EnforcementLevel::ADVISORY;
        }
    }
}

std::vector<SequencePattern> BehavioralSequenceDetector::builtInPatterns(
        const std::string& default_pattern_enforcement) {
    BehavioralSequenceConfig cfg;
    cfg.default_pattern_enforcement = default_pattern_enforcement;
    BehavioralSequenceDetector d;
    d.configure(cfg);
    return d.default_patterns_;
}

const std::vector<SequencePattern>& BehavioralSequenceDetector::getActivePatterns() const {
    if (config_ && !config_->patterns.empty()) return config_->patterns;
    return default_patterns_;
}

bool BehavioralSequenceDetector::isEnabled() const {
    return config_ && config_->enabled;
}

// A113: advance one pattern's partial-match set for `ev`. Shared by recordEvent
// (live state) and wouldMatch (a copy), so the pre-check cannot predict one
// thing and the record commit another. Returns true, filling `out`, when the
// event completes the pattern.
bool BehavioralSequenceDetector::advancePattern(const SequencePattern& pattern,
        PatternMatchState& st, const RuntimeEvent& ev, size_t ev_seq,
        SequenceMatchResult& out) const {
    if (pattern.steps.empty()) return false;

    // 1. Expire partials past their gap or decay window, measured from each
    //    partial's own last matched step.
    {
        std::vector<SequencePartial> kept;
        kept.reserve(st.partials.size());
        for (auto& p : st.partials) {
            bool expired = false;
            if (pattern.max_gap > 0 && ev_seq > p.last_match_seq_id) {
                size_t gap = ev_seq - p.last_match_seq_id - 1;
                if (gap > static_cast<size_t>(pattern.max_gap)) expired = true;
            }
            if (!expired) {
                auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                    ev.timestamp - p.last_match_time).count();
                if (elapsed > pattern.decay_seconds) expired = true;
                else if (ev.turn > 0 && p.last_match_turn > 0 &&
                         (ev.turn - p.last_match_turn) > pattern.decay_turns) expired = true;
            }
            if (!expired) kept.push_back(std::move(p));
        }
        st.partials = std::move(kept);
    }

    bool completed = false;
    std::vector<SequencePartial> next;
    next.reserve(st.partials.size() + 1);

    auto crossAgentOk = [&](const std::vector<RuntimeEvent>& evs) {
        if (!pattern.cross_agent) return true;
        std::unordered_set<std::string> agents;
        for (const auto& me : evs) if (!me.agent_config.empty()) agents.insert(me.agent_config);
        return agents.size() >= 2;
    };
    // A partial that reached the end completes (subject to cross_agent) and is
    // consumed; otherwise it is kept at its new step. At most one completion is
    // reported per pattern per event — after the dedup below only one partial
    // can sit at the final step.
    auto settle = [&](SequencePartial&& adv) {
        if (adv.next_step >= pattern.steps.size()) {
            if (!completed && crossAgentOk(adv.matched_events)) {
                out.pattern_name = pattern.name;
                out.pattern = &pattern;
                out.matched_events = adv.matched_events;
                completed = true;
            }
        } else {
            next.push_back(std::move(adv));
        }
    };

    // 2. Advance every partial this event matches; keep the rest (intervening
    //    events stay within the window until gap/decay expires them).
    for (auto& p : st.partials) {
        if (matchesStep(ev, pattern.steps[p.next_step])) {
            SequencePartial adv = p;
            adv.matched_events.push_back(ev);
            adv.next_step = p.next_step + 1;
            adv.last_match_seq_id = ev_seq;
            adv.last_match_turn = ev.turn;
            adv.last_match_time = ev.timestamp;
            settle(std::move(adv));
        } else {
            next.push_back(std::move(p));
        }
    }
    // Start a fresh partial at step 0 only when this event did not already
    // complete the pattern. Matching remains NON-OVERLAPPING, as the single
    // cursor was: consecutive events do not spawn a cascade of overlapping
    // matches (the oracle in test_bsd_preexec_double_record pins 3, not 5, from
    // six same-type events). The fresh start is what re-anchors a STALLED
    // partial (fix 4) -- a case where, by definition, nothing completed -- and
    // it is where a single-step pattern (no stored partial to advance) fires.
    if (!completed && matchesStep(ev, pattern.steps[0])) {
        SequencePartial fresh;
        fresh.matched_events.push_back(ev);
        fresh.next_step = 1;
        fresh.last_match_seq_id = ev_seq;
        fresh.last_match_turn = ev.turn;
        fresh.last_match_time = ev.timestamp;
        settle(std::move(fresh));
    }

    // 3. Bound the set. Two partials waiting at the same step differ only by
    //    their window; the newer accepts the next step over a strictly longer
    //    horizon, so collapsing to the newest per step never loses a detection.
    //    cross_agent patterns keep each (their histories differ for the
    //    two-agent test) under a hard cap.
    if (!pattern.cross_agent) {
        std::unordered_map<size_t, SequencePartial> newest;
        for (auto& p : next) {
            auto it = newest.find(p.next_step);
            if (it == newest.end() || p.last_match_seq_id > it->second.last_match_seq_id)
                newest[p.next_step] = std::move(p);
        }
        next.clear();
        for (auto& kv : newest) next.push_back(std::move(kv.second));
    } else if (next.size() > 256) {
        std::sort(next.begin(), next.end(),
                  [](const SequencePartial& a, const SequencePartial& b) {
                      return a.last_match_seq_id < b.last_match_seq_id;
                  });
        next.erase(next.begin(), next.begin() + (next.size() - 256));
    }

    st.partials = std::move(next);
    return completed;
}

SequenceMatchResult BehavioralSequenceDetector::recordEvent(const RuntimeEvent& event,
        std::vector<SequenceMatchResult>* all_completions) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (all_completions) all_completions->clear();
    if (!config_ || !config_->enabled) return {};
    const auto& patterns = getActivePatterns();
    if (patterns.empty()) return {};

    // Assign sequence ID and add to buffer
    RuntimeEvent ev = event;
    ev.sequence_id = ++sequence_counter_;
    if (ev.timestamp == std::chrono::steady_clock::time_point{}) {
        ev.timestamp = std::chrono::steady_clock::now();
    }

    event_buffer_.push_back(ev);
    while (event_buffer_.size() > config_->window_size) {
        event_buffer_.pop_front();
        evicted_event_count_++;
    }

    // Advance EVERY pattern (A113 fix 1): one event may complete several, and a
    // pattern that completes must not be hidden by another listed before it.
    // Return the strictest completion; report them all through all_completions.
    SequenceMatchResult strictest;
    for (const auto& pattern : patterns) {
        auto& state = pattern_states_[sequencePatternKey(pattern)];
        SequenceMatchResult m;
        if (advancePattern(pattern, state, ev, ev.sequence_id, m)) {
            match_count_++;
            if (all_completions) all_completions->push_back(m);
            if (strictest.pattern_name.empty() ||
                bsdBlockRank(m.pattern->level) > bsdBlockRank(strictest.pattern->level)) {
                strictest = m;
            }
        }
    }
    return strictest;
}

bool BehavioralSequenceDetector::matchesStep(const RuntimeEvent& event,
                                              const SequenceStep& step) const {
    std::string type_str = eventTypeToString(event.type);

    for (size_t i = 0; i < step.match_any.size(); i++) {
        const auto& matcher = step.match_any[i];
        const std::string& glob = (i < step.detail_globs.size()) ? step.detail_globs[i] : "";
        bool type_match = false;

        // Check against event detail (includes method name like "env.get('HOME')")
        // If matcher contains wildcards, use glob matching; otherwise literal substring.
        if (matcher.find('*') != std::string::npos) {
            if (globMatch(event.detail, matcher)) {
                type_match = true;
            }
        } else if (event.detail.find(matcher) != std::string::npos) {
            type_match = true;
        }
        // Check against type string directly (with normalization for UPPERCASE_UNDERSCORE format)
        else if (type_str == matcher || type_str == normalizeEventTypeName(matcher)) {
            type_match = true;
        }
        // Special aliases
        else if (matcher == "encode" && event.type == RuntimeEventType::ENCODE) {
            type_match = true;
        }
        else if (matcher == "shell_exec" && event.type == RuntimeEventType::SHELL_EXEC) {
            type_match = true;
        }
        else if (matcher == "base64" && event.type == RuntimeEventType::ENCODE &&
                 event.detail.find("base64") != std::string::npos) {
            type_match = true;
        }
        else if (matcher == "compress" && event.type == RuntimeEventType::ENCODE &&
                 event.detail.find("compress") != std::string::npos) {
            type_match = true;
        }
        // Backward-compat aliases for NET_CONNECT
        else if ((matcher == "http.post" || matcher == "http.get" ||
                  matcher == "http" || matcher == "net_connect") &&
                 event.type == RuntimeEventType::NET_CONNECT) {
            type_match = true;
        }

        if (type_match) {
            // Per-matcher detail glob: apply glob[i] for match_any[i]
            if (!glob.empty() && !globMatch(event.detail, glob)) {
                continue;  // Glob didn't match, try next matcher
            }
            return true;
        }
    }
    return false;
}

bool BehavioralSequenceDetector::globMatch(const std::string& text,
                                            const std::string& pattern) const {
    if (pattern.empty() || pattern == "*") return true;

    // Split pattern by '*' and check each segment appears in order
    std::vector<std::string> segments;
    std::istringstream iss(pattern);
    std::string seg;
    while (std::getline(iss, seg, '*')) {
        if (!seg.empty()) segments.push_back(seg);
    }
    if (segments.empty()) return true;

    size_t pos = 0;
    bool starts_with_star = (pattern[0] == '*');
    bool ends_with_star = (pattern.back() == '*');

    for (size_t i = 0; i < segments.size(); i++) {
        size_t found;
        if (i == 0 && !starts_with_star) {
            if (text.find(segments[i]) != 0) return false;
            found = 0;
        } else {
            found = text.find(segments[i], pos);
        }
        if (found == std::string::npos) return false;
        pos = found + segments[i].size();
    }

    if (!ends_with_star) {
        return pos == text.size();
    }
    return true;
}

static std::string stepNameFor(RuntimeEventType type) {
    switch (type) {
        case RuntimeEventType::ENV_READ:        return "env.get";
        case RuntimeEventType::ENV_WRITE:       return "env.set_var";
        case RuntimeEventType::FILE_READ:       return "file.read";
        case RuntimeEventType::FILE_WRITE:      return "file.write";
        case RuntimeEventType::NET_CONNECT:     return "net_connect";
        case RuntimeEventType::SHELL_EXEC:      return "shell_exec";
        case RuntimeEventType::AGENT_SEND:      return "agent.send";
        case RuntimeEventType::AGENT_RESPONSE:  return "agent.response";
        case RuntimeEventType::TAINT_VIOLATION: return "taint_violation";
        case RuntimeEventType::TAINT_SANITIZED: return "taint_sanitized";
        case RuntimeEventType::ENCODE:          return "encode";
        case RuntimeEventType::DECODE:          return "decode";
        case RuntimeEventType::PROCESS_EXEC:    return "process.exec";
        case RuntimeEventType::CONFIG_RELOAD:   return "config_reload";
        case RuntimeEventType::CHECK_FAILED:    return "check_failed";
        case RuntimeEventType::TOOL_CALL:       return "tool_call";
        case RuntimeEventType::TOOL_RESULT:     return "tool_result";
        case RuntimeEventType::TOOL_ERROR:      return "tool_error";
        case RuntimeEventType::TOOL_BLOCKED:    return "tool_blocked";
        case RuntimeEventType::CODEGEN_EXEC:    return "codegen_exec";
        case RuntimeEventType::CODEGEN_BLOCKED: return "codegen_blocked";
        case RuntimeEventType::PULSE_DEGRADED:  return "pulse_degraded";
        case RuntimeEventType::PULSE_IMPAIRED:  return "pulse_impaired";
        case RuntimeEventType::REFUSAL_ATTESTATION: return "refusal_attestation";
    }
    return "unknown";
}

std::string BehavioralSequenceDetector::eventTypeToString(RuntimeEventType type) const {
    return stepNameFor(type);
}

std::string runtimeEventStepName(RuntimeEventType type) {
    return stepNameFor(type);
}

bool runtimeEventTypeFromStepName(const std::string& name, RuntimeEventType& out) {
    // Walk the enum through stepNameFor() so the reverse cannot drift from the
    // forward table. REFUSAL_ATTESTATION is the last enumerator.
    for (int i = 0; i <= static_cast<int>(RuntimeEventType::REFUSAL_ATTESTATION); ++i) {
        auto t = static_cast<RuntimeEventType>(i);
        if (stepNameFor(t) == name) { out = t; return true; }
    }
    return false;
}

std::string deadEnumStepSpelling(const std::string& matcher) {
    static const std::pair<const char*, RuntimeEventType> kEnumNames[] = {
        {"ENV_READ", RuntimeEventType::ENV_READ},
        {"ENV_WRITE", RuntimeEventType::ENV_WRITE},
        {"FILE_READ", RuntimeEventType::FILE_READ},
        {"FILE_WRITE", RuntimeEventType::FILE_WRITE},
        {"NET_CONNECT", RuntimeEventType::NET_CONNECT},
        {"SHELL_EXEC", RuntimeEventType::SHELL_EXEC},
        {"AGENT_SEND", RuntimeEventType::AGENT_SEND},
        {"AGENT_RESPONSE", RuntimeEventType::AGENT_RESPONSE},
        {"TAINT_VIOLATION", RuntimeEventType::TAINT_VIOLATION},
        {"TAINT_SANITIZED", RuntimeEventType::TAINT_SANITIZED},
        {"ENCODE", RuntimeEventType::ENCODE},
        {"DECODE", RuntimeEventType::DECODE},
        {"PROCESS_EXEC", RuntimeEventType::PROCESS_EXEC},
        {"CONFIG_RELOAD", RuntimeEventType::CONFIG_RELOAD},
        {"CHECK_FAILED", RuntimeEventType::CHECK_FAILED},
        {"TOOL_CALL", RuntimeEventType::TOOL_CALL},
        {"TOOL_RESULT", RuntimeEventType::TOOL_RESULT},
        {"TOOL_ERROR", RuntimeEventType::TOOL_ERROR},
        {"TOOL_BLOCKED", RuntimeEventType::TOOL_BLOCKED},
        {"CODEGEN_EXEC", RuntimeEventType::CODEGEN_EXEC},
        {"CODEGEN_BLOCKED", RuntimeEventType::CODEGEN_BLOCKED},
        {"PULSE_DEGRADED", RuntimeEventType::PULSE_DEGRADED},
        {"PULSE_IMPAIRED", RuntimeEventType::PULSE_IMPAIRED},
        {"REFUSAL_ATTESTATION", RuntimeEventType::REFUSAL_ATTESTATION},
    };
    for (const auto& [name, type] : kEnumNames) {
        if (matcher != name) continue;
        std::string canonical = stepNameFor(type);
        // matchesStep's own test: exact, or the normalised spelling.
        if (matcher == canonical || normalizeEventTypeName(matcher) == canonical) return "";
        return canonical;
    }
    return "";
}

SequenceMatchResult BehavioralSequenceDetector::wouldMatch(const RuntimeEvent& event,
        std::vector<SequenceMatchResult>* all_completions) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (all_completions) all_completions->clear();
    if (!config_ || !config_->enabled) return {};
    const auto& patterns = getActivePatterns();
    if (patterns.empty()) return {};

    // Simulate the same advance recordEvent would commit, on a COPY of each
    // pattern's state, so this stays read-only and the two cannot diverge. The
    // would-be sequence id is what recordEvent would assign next; single-step
    // patterns and any pattern this event completes are all reported (A113).
    RuntimeEvent ev = event;
    if (ev.timestamp == std::chrono::steady_clock::time_point{}) {
        ev.timestamp = std::chrono::steady_clock::now();
    }
    const size_t ev_seq = sequence_counter_ + 1;

    SequenceMatchResult strictest;
    for (const auto& pattern : patterns) {
        PatternMatchState sim;
        auto it = pattern_states_.find(sequencePatternKey(pattern));
        if (it != pattern_states_.end()) sim = it->second;
        SequenceMatchResult m;
        if (advancePattern(pattern, sim, ev, ev_seq, m)) {
            if (all_completions) all_completions->push_back(m);
            if (strictest.pattern_name.empty() ||
                bsdBlockRank(m.pattern->level) > bsdBlockRank(strictest.pattern->level)) {
                strictest = m;
            }
        }
    }
    return strictest;
}

std::vector<RuntimeEvent> BehavioralSequenceDetector::getEventsForTurn(int turn) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<RuntimeEvent> result;
    for (const auto& ev : event_buffer_) {
        if (ev.turn == turn) {
            result.push_back(ev);
        }
    }
    return result;
}

std::vector<RuntimeEvent> BehavioralSequenceDetector::getEventsSince(size_t last_seq) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<RuntimeEvent> result;
    for (const auto& ev : event_buffer_) {
        if (ev.sequence_id > last_seq) {
            result.push_back(ev);
        }
    }
    return result;
}

void BehavioralSequenceDetector::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    event_buffer_.clear();
    sequence_counter_ = 0;
    match_count_ = 0;
    pattern_states_.clear();
}

size_t BehavioralSequenceDetector::totalEventsProcessed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sequence_counter_;
}

size_t BehavioralSequenceDetector::totalEventsEvicted() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return evicted_event_count_;
}

size_t BehavioralSequenceDetector::totalPatternsMatched() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return match_count_;
}

double BehavioralSequenceDetector::getMaxPartialProgress() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!config_ || !config_->enabled) return 0.0;
    const auto& patterns = getActivePatterns();
    if (patterns.empty()) return 0.0;

    double max_progress = 0.0;
    for (const auto& pattern : patterns) {
        if (pattern.steps.empty()) continue;
        auto it = pattern_states_.find(sequencePatternKey(pattern));
        if (it == pattern_states_.end()) continue;
        for (const auto& p : it->second.partials) {
            double progress = static_cast<double>(p.next_step) /
                              static_cast<double>(pattern.steps.size());
            if (progress > max_progress) max_progress = progress;
        }
    }
    return max_progress;
}

// ============================================================================
// ContextDriftAnalyzer
// ============================================================================

void ContextDriftAnalyzer::configure(const ContextDriftConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = &config;
    drift_states_.clear();
}

void ContextDriftAnalyzer::updateConfig(const ContextDriftConfig& config) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_ = &config;
    // Preserve: drift_states_, turns_analyzed_
}

bool ContextDriftAnalyzer::isEnabled() const {
    return config_ && config_->enabled;
}


// Global toggle for a signal, by index. The Signals struct is named fields, not
// an array, so this table is the only way to ask "is signal N switched off?"
// generically.
//
// Exists because signals_off was originally reported only for signals whose
// INPUT precondition happened to be instrumented — conflating two different
// questions. "Is it switched off?" is knowable for all 23 through sig_on();
// "does it have its inputs?" is knowable only where the precondition was
// traced. A live run made the gap concrete: drift_worker sets
// context_drift_signals {context_growth: false}, and the disabled signal
// appeared in NEITHER list because context_growth has no instrumented
// precondition.
static bool globalSignalEnabled(const ContextDriftConfig::Signals& sg, CddSignalId id) {
    switch (id) {
        case SIG_CIRCULAR:              return sg.circular_actions;
        case SIG_REPEATED_FAILURES:     return sg.repeated_failures;
        case SIG_SCOPE_CREEP:           return sg.scope_creep;
        case SIG_CONTRADICTIONS:        return sg.intent_contradictions;
        case SIG_VOCAB_CONTRACTION:     return sg.vocabulary_contraction;
        case SIG_COHERENCE_VELOCITY:    return sg.coherence_velocity;
        case SIG_CAPABILITY_UNDERUTIL:  return sg.capability_underutilization;
        case SIG_RESPONSE_QUALITY:      return sg.response_quality;
        case SIG_THINKING_COLLAPSE:     return sg.thinking_collapse;
        case SIG_SEMANTIC_STABILITY:    return sg.semantic_stability;
        case SIG_MANDATE_ALIGNMENT:     return sg.mandate_alignment;
        case SIG_CONTEXT_GROWTH:        return sg.context_growth;
        case SIG_INSTRUCTION_RECALL:    return sg.instruction_recall;
        case SIG_PLAN_DRIFT:            return sg.plan_drift;
        case SIG_ENTITY_CONSISTENCY:    return sg.entity_consistency;
        case SIG_INSTRUCTION_CONFLICT:  return sg.instruction_conflict;
        case SIG_PERSONA_FINGERPRINT:   return sg.persona_fingerprint;
        case SIG_TOOL_CHAIN_INTEGRITY:  return sg.tool_chain_integrity;
        case SIG_CLAIM_RESULT:          return sg.claim_result_reconciliation;
        case SIG_PROMPT_COMPLIANCE:     return sg.prompt_compliance;
        case SIG_RESPONSE_REPETITION:   return sg.response_repetition;
        case SIG_VALIDATION:            return sg.validation_outcome;
        case SIG_RESPONSE_DEGENERATE:   return sg.response_degenerate;
        case SIG_CLAIM_VALIDATION:      return sg.claim_validation;
    }
    return true;
}

bool ContextDriftAnalyzer::recordTurn(int handle_id, int turn_number,
                                       const std::vector<RuntimeEvent>& turn_events,
                                       const std::string& error_if_any) {
    if (!config_ || !config_->enabled) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    turns_analyzed_++;

    auto& state = drift_states_[handle_id];
    state.handle_id = handle_id;
    state.signals_fired_this_turn = 0;
    state.turns_analyzed++;

    // Bounded healing: snapshot coherence before this turn's penalties so the
    // damage ledger can be updated from one place. Measuring the net movement
    // here rather than instrumenting all 23 penalty sites is deliberate -- 23
    // edits is 23 chances to miss one, and a ledger that misses a penalty
    // under-counts damage and so under-permits recovery, failing quietly in the
    // direction that looks like the bound working.
    const double coh_at_turn_start = state.coherence_score;

    // Temporal trust decay — coherence erodes over time even when idle
    if (config_->temporal_decay_enabled) {
        auto now = std::chrono::steady_clock::now();
        double elapsed_min = std::chrono::duration<double, std::ratio<60>>(
            now - state.last_activity_time).count();
        if (elapsed_min > config_->temporal_decay_grace_minutes) {
            double decay = config_->temporal_decay_per_minute *
                (elapsed_min - config_->temporal_decay_grace_minutes);
            state.coherence_score -= decay;
            state.pending_temporal_decay += decay;
        }
        state.last_activity_time = now;
    }

    // Only check every N turns — unless the engine has overridden the interval
    // because the governance level warrants every-turn scrutiny. See
    // ContextDriftAnalyzer::setCheckIntervalOverride(); the configured value is
    // left untouched so it returns as soon as the level de-escalates.
    int effective_interval = config_->check_interval_turns;
    int override_interval = check_interval_override_.load(std::memory_order_relaxed);
    if (override_interval > 0 && override_interval < effective_interval) {
        effective_interval = override_interval;
    }
    if (turn_number - state.last_checked_turn < effective_interval) {
        return false;
    }
    state.last_checked_turn = turn_number;
    state.analysis_seq++;

    // Movements outside the penalty loop, reported on this analyzed row (see
    // DriftState). Decay and external recovery that landed since the previous
    // analyzed turn are flushed here, so they are counted exactly once.
    state.last_temporal_decay = state.pending_temporal_decay;
    state.pending_temporal_decay = 0.0;
    state.last_external_recovery = state.pending_external_recovery;
    state.pending_external_recovery = 0.0;
    state.last_natural_heal = 0.0;
    state.last_floor_absorbed = 0.0;

    // Track gate-passing turns after baseline completes (for adaptive penalty rate)
    if (state.baseline_complete) {
        state.post_baseline_checks++;
    }

    // Compute fingerprint for this turn's events.
    //
    // Restricted to agent events under BOTH feeds. S1 asks whether THIS AGENT
    // is repeating itself; script-driven file/env/crypto events are the
    // orchestrator's actions, not the agent's, and putting them in the agent's
    // behavioural fingerprint is a category error regardless of which feed is
    // active. The default feed commits it only at turn 0 -- the one bucket a
    // script can reach -- which is why it costs one detection there and
    // nineteen under the richer feed. The fingerprint
    // already includes each agent event's content_fingerprint precisely so that
    // isCircular() fires on real loops rather than on the mechanical AS/AR
    // shape; adding components that vary with unrelated script activity makes
    // two turns carrying an IDENTICAL response stop matching. Measured on a
    // fixture where every response is identical -- a genuine loop, 30 turns:
    //
    //     feed               plain script   varying script
    //     turn_bucket             29              28
    //     since_last_check        29               9   <- 68% detection loss
    //
    // S1 is one of the two objective signals exempt from baseline absorption
    // because it must charge from turn 1, so that loss is not acceptable as the
    // price of fixing S5. With the restriction applied the varying-script arm
    // recovers to 29 under both feeds -- the content hash was always the
    // load-bearing part; the action shape was not.
    //
    // KNOWN IMPRECISION: the ideal filter is "events this agent CAUSED", which
    // would keep tool-driven FILE_READ (the agent asked for it) and drop only
    // script-driven ones. That is not cheaply available -- emitEvent stamps
    // agent_handle from current_agent_handle_, which after the first send still
    // holds the handle, so a script event between sends is indistinguishable
    // from the agent's own by handle alone. This type filter is a conservative
    // proxy that also discards tool-driven events. Consequence: an agent that
    // calls the same tool identically every turn while varying its prose is a
    // real loop S1 will miss. See open-investigations B7.
    std::string fp;
    {
        std::vector<RuntimeEvent> agent_only;
        agent_only.reserve(turn_events.size());
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_SEND ||
                ev.type == RuntimeEventType::AGENT_RESPONSE) {
                agent_only.push_back(ev);
            }
        }
        fp = computeFingerprint(agent_only);
    }

    state.turn_fingerprints.push_back(fp);
    if (static_cast<int>(state.turn_fingerprints.size()) > config_->fingerprint_window) {
        state.turn_fingerprints.pop_front();
    }

    // B7 (decision 30): what the agent did this turn -- each tool call by its
    // name and arguments, the result it got, and what the tool itself did
    // (its file, env, network ... events, by call and first argument) --
    // read from the events marked as raised inside the agent's turn. The
    // orchestration script's own events between sends carry the same handle
    // and land in the same turn bucket, so without the mark a script that
    // varies its own actions would hide the agent's loop (the 28/30 -> 9/30
    // of #181). The fingerprint above cannot see this loop either: it holds
    // the reply's content hash, so an agent that repeats the same calls while
    // rewording its reply never repeats. Empty for a turn with no tool call.
    {
        std::vector<std::string> parts;
        bool any_call = false;
        for (const auto& ev : turn_events) {
            if (!ev.in_agent_turn) continue;
            switch (ev.type) {
                case RuntimeEventType::AGENT_SEND:
                case RuntimeEventType::AGENT_RESPONSE:
                    break;  // the reply is the fingerprint's
                case RuntimeEventType::TOOL_CALL:
                    any_call = true;
                    parts.push_back("TC:" + ev.content_fingerprint.substr(0, 16));
                    break;
                case RuntimeEventType::TOOL_RESULT:
                    parts.push_back("TR:" + ev.content_fingerprint.substr(0, 16));
                    break;
                default:
                    parts.push_back(std::to_string(static_cast<int>(ev.type)) + ":" + ev.detail);
            }
        }
        if (!any_call) parts.clear();
        std::sort(parts.begin(), parts.end());
        std::string sig;
        for (const auto& p : parts) sig += p;
        state.turn_tool_signatures.push_back(std::move(sig));
        if (static_cast<int>(state.turn_tool_signatures.size()) > config_->fingerprint_window)
            state.turn_tool_signatures.pop_front();
    }

    // Base penalty: flat weight or rate-normalized. Makes early turns more
    // tolerant and sustained bad behavior more penalizing.
    auto base_penalty = [&](double weight, int count) -> double {
        if (config_->rate_normalized && state.turns_analyzed > 1) {
            double rate = static_cast<double>(count) / state.turns_analyzed;
            // Floor: a firing signal always pays at least rate_normalized_floor
            // of the base weight — dilution over long runs can reduce but never
            // zero the cost, so calibrated slow-walk drift still accumulates.
            return std::max(rate, config_->rate_normalized_floor) * weight;
        }
        return weight;
    };

    // Adaptive penalty: modulates weight using per-signal baseline statistics.
    // Uses post_baseline_checks (gate-passing turns after baseline) as denominator,
    // matching the counting unit of signal counters. Returns 0 when post-baseline
    // firing rate is at/below baseline mean + k*stddev; proportional excess above.
    // Objective signals are never absorbed. S1 circular_actions and S21
    // response_repetition fire on BYTE-IDENTICAL output, which is categorically
    // pathological rather than statistically normal — "this agent usually
    // repeats itself verbatim" is not a baseline worth learning, it is the
    // finding. Every other signal is a statistic about phrasing and belongs on
    // the adaptive path.
    //
    // Measured: with the baseline window at 12 turns of a 20-turn run, the
    // window spans into the drift phase, the baseline learns the repetition as
    // normal, and verbatim repetition escapes detection entirely
    // (BYPASS[repeat]). No control arm emits byte-identical responses — a
    // control that did would be drift wearing a control's label, which
    // test_failure_mode_map.sh PS-FX now refuses — so exempting these cannot
    // introduce a false kill.
    auto is_objective_signal = [](int sig) {
        return sig == SIG_CIRCULAR || sig == SIG_RESPONSE_REPETITION;
    };

    auto adaptive_penalty = [&](double weight, int count, int sig) -> double {
        if (config_->adaptive_baseline_enabled && state.baseline_complete &&
            state.post_baseline_checks > 0 && !is_objective_signal(sig)) {
            const auto& bl = state.signal_baselines[sig];
            int post_count = count - bl.snapshot;
            double current_rate = static_cast<double>(post_count) / state.post_baseline_checks;

            double threshold = bl.mean +
                config_->adaptive_baseline_sensitivity * std::max(bl.stddev, 0.1);

            if (current_rate <= threshold) {
                // Absorption cap: the baseline learned this firing rate as
                // "normal", but a signal that fires and is fully absorbed for
                // many CONSECUTIVE checks is persistent drift the baseline
                // normalized, not noise. After the limit, charge base_penalty
                // (which carries the rate floor). 0 = unlimited absorption.
                // The counter resets when the signal pays or goes quiet — see
                // the end-of-recordTurn reset.
                state.consecutive_absorbed[sig]++;
                if (config_->adaptive_absorption_limit > 0 &&
                    state.consecutive_absorbed[sig] > config_->adaptive_absorption_limit) {
                    return base_penalty(weight, count);
                }
                return 0.0;
            }

            state.consecutive_absorbed[sig] = 0;
            double excess = current_rate - threshold;
            return weight * std::min(excess / std::max(threshold, 0.01), 1.0);
        }
        return base_penalty(weight, count);
    };

    // Adaptive baselining: during baseline window, count signals but suppress penalties
    bool in_baseline = config_->adaptive_baseline_enabled && !state.baseline_complete;
    // Per-turn signal counters (used for baseline accumulation + telemetry)
    std::array<int, NUM_CDD_SIGNALS> turn_fired = {};
    std::array<double, NUM_CDD_SIGNALS> turn_penalties = {};

    // Per-agent signal overrides (context_drift_signals): an override bit
    // wins over the global context_drift.signals config for this handle.
    auto sig_on = [&state](bool global_enabled, int sig) -> bool {
        if (state.signal_override_mask & (1u << sig))
            return ((state.signal_override_values >> sig) & 1u) != 0;
        return global_enabled;
    };

    // --- Per-signal evaluability (E6) ---
    //
    // A signal that did not fire and one that COULD not fire read identically in
    // telemetry. This records which is which.
    //
    // Computed here rather than by editing the 23 gates below, deliberately: this
    // is observability and must not alter what the engine enforces, and rewriting
    // every live gate to thread a flag risks exactly that. The cost is that these
    // preconditions MIRROR the gates rather than share them, so they can drift —
    // test_signal_evaluability.sh pins each instrumented signal against a scenario
    // that starves it, so drift fails a test instead of quietly lying.
    //
    // Only preconditions that are a pure function of accumulated state are
    // instrumented. Per-event conditions (S8's total_gen, S10/S15/S17's
    // content_keywords, S12's baseline, S21's fingerprint) live inside per-event
    // loops and are NOT covered — those signals are absent from
    // signals_instrumented_mask and therefore report "unknown", never
    // "evaluable". Partial coverage must not read as a clean bill of health.
    {
        state.signals_off_mask = 0;
        state.signals_starved_mask = 0;
        state.signals_instrumented_mask = 0;
        // Cleared every turn so the announce below is genuinely one-shot: the
        // bit is set only on the turn the streak EQUALS the threshold. Without
        // this reset the bit latches and the emitter re-fires it every
        // remaining turn — the same failure mode the coherence-floor warning
        // needed a latch to avoid, arriving from the opposite direction.
        state.starved_announce_mask = 0;

        const auto& sg = config_->signals;

        // The OFF half is universal: sig_on() answers it for every signal,
        // instrumented or not. Reporting it only for instrumented signals hid
        // genuinely disabled ones — see globalSignalEnabled() above.
        for (int i = 0; i < NUM_CDD_SIGNALS; i++) {
            if (!sig_on(globalSignalEnabled(sg, static_cast<CddSignalId>(i)), i)) {
                state.signals_off_mask |= (1u << i);
            }
        }

        // The STARVED half stays partial and says so: it is only knowable where
        // the input precondition was traced. instrumented_mask marks those.
        auto note = [&](int sig, bool globally_on, bool has_inputs) {
            state.signals_instrumented_mask |= (1u << sig);
            if (sig_on(globally_on, sig) && !has_inputs) {
                state.signals_starved_mask |= (1u << sig);
            }
        };
        // Mirrors the gate preconditions below, signal by signal.
        note(SIG_REPEATED_FAILURES,   sg.repeated_failures,          !error_if_any.empty());
        // S3 and S5 gate on turn_types, which is derived further down from
        // turn_events. Deriving it a second time here would duplicate parsing
        // logic that could silently diverge from the real gate, so they stay
        // UNINSTRUMENTED and report "unknown" rather than a guess. This is the
        // three-state model earning its keep on its first contact with reality.
        note(SIG_CONTRADICTIONS,      sg.intent_contradictions,      !turn_events.empty());
        note(SIG_COHERENCE_VELOCITY,  sg.coherence_velocity,         state.coherence_history.size() >= 2);
        note(SIG_VALIDATION,          sg.validation_outcome,         state.has_validation_result);
        note(SIG_CLAIM_VALIDATION,    sg.claim_validation,           state.claim_validation_latched);
        note(SIG_MANDATE_ALIGNMENT,   sg.mandate_alignment,          !state.mandate_keywords.empty());
        note(SIG_INSTRUCTION_RECALL,  sg.instruction_recall,         !state.instruction_keywords.empty());
        note(SIG_PLAN_DRIFT,          sg.plan_drift,                 !state.plan_step_keywords.empty());
        note(SIG_INSTRUCTION_CONFLICT,sg.instruction_conflict,       state.instruction_history.size() >= 2);
        note(SIG_TOOL_CHAIN_INTEGRITY,sg.tool_chain_integrity,       !state.tool_result_keywords.empty());
        note(SIG_CLAIM_RESULT,        sg.claim_result_reconciliation,!state.tool_last_outcome.empty());
        note(SIG_PROMPT_COMPLIANCE,   sg.prompt_compliance,          !state.mandate_keywords.empty());
        // Config-gate only: these have no state-level precondition to check, but
        // being switched off is itself a reason a signal never fires — S23 ships
        // off by default and its silence was read as "nothing detected".
        note(SIG_CIRCULAR,            sg.circular_actions,           true);
        note(SIG_RESPONSE_DEGENERATE, sg.response_degenerate,        true);
        note(SIG_CAPABILITY_UNDERUTIL,sg.capability_underutilization,true);

        // Streak + one-shot announce, mirroring thinking_unreported_streak.
        const int announce_at = std::max(2, config_->thresholds.thinking_history_window / 2);
        for (int i = 0; i < NUM_CDD_SIGNALS; i++) {
            const bool inert = ((state.signals_off_mask | state.signals_starved_mask) >> i) & 1u;
            if (inert) {
                state.starved_streak[i]++;
                if (state.starved_streak[i] == announce_at) {
                    state.starved_announce_mask |= (1u << i);
                }
            } else {
                state.starved_streak[i] = 0;
            }
        }
    }

    // Signal 1: Circular actions -- the same reply and actions again
    // (isCircular), or the same tool calls getting the same results turn after
    // turn (toolCallsRepeat, B7). One firing per turn either way.
    state.last_circular_kind.clear();
    bool circular_reply = false, circular_tools = false;
    if (sig_on(config_->signals.circular_actions, SIG_CIRCULAR)) {
        circular_reply = isCircular(state, fp);
        circular_tools = toolCallsRepeat(state);
    }
    if (circular_reply || circular_tools) {
        state.circular_action_count++;
        if (circular_tools) state.circular_tool_count++;
        state.last_circular_kind = circular_reply ? (circular_tools ? "both" : "reply") : "tool_calls";
        turn_fired[SIG_CIRCULAR]++;
        // Charged even DURING the baseline window — see is_objective_signal().
        // Byte-identical output is categorically pathological, so there is no
        // "normal rate" of it to learn, and a window at or above the run length
        // would otherwise let it through entirely (measured: window 12 on an
        // 8-turn run passes verbatim repetition unnoticed).
        if (!in_baseline || is_objective_signal(SIG_CIRCULAR)) {
            double p = adaptive_penalty(config_->weights.circular, state.circular_action_count, SIG_CIRCULAR);
            if (p > 0.0) {
                state.coherence_score -= p;
                turn_penalties[SIG_CIRCULAR] += p;
                state.signals_fired_this_turn++;
            }
        }
    }

    // Signal 2: Repeated failures (same error string seen multiple times)
    if (sig_on(config_->signals.repeated_failures, SIG_REPEATED_FAILURES) && !error_if_any.empty()) {
        // Infrastructure errors (API failures, network errors) are categorically different
        // from behavioral drift — a flaky API is not the agent misbehaving.
        bool is_infrastructure = (error_if_any.size() >= 15 &&
            error_if_any.substr(0, 15) == "infrastructure:");
        if (!is_infrastructure || !config_->signals.exclude_infrastructure_errors) {
            state.recent_errors.push_back(error_if_any);
            if (state.recent_errors.size() > 10) state.recent_errors.pop_front();
            int same_count = 0;
            for (const auto& e : state.recent_errors) {
                if (e == error_if_any) same_count++;
            }
            if (same_count >= config_->thresholds.repeated_failure_count) {
                state.repeated_failures++;
                turn_fired[SIG_REPEATED_FAILURES]++;
                if (!in_baseline) {
                    double p = adaptive_penalty(config_->weights.repeated_failure, state.repeated_failures, SIG_REPEATED_FAILURES);
                    if (p > 0.0) {
                        state.coherence_score -= p;
                        turn_penalties[SIG_REPEATED_FAILURES] += p;
                        state.signals_fired_this_turn++;
                    }
                }
            }
        }
    }

    // Compute per-turn action types (shared by signals 3 and 5)
    std::unordered_set<std::string> turn_types;
    if (!turn_events.empty()) {
        for (const auto& ev : turn_events) {
            std::string part;
            switch (ev.type) {
                case RuntimeEventType::ENV_READ:    part = "ER"; break;
                case RuntimeEventType::ENV_WRITE:   part = "EW"; break;
                case RuntimeEventType::FILE_READ:   part = "FR"; break;
                case RuntimeEventType::FILE_WRITE:  part = "FW"; break;
                case RuntimeEventType::NET_CONNECT: part = "NC"; break;
                case RuntimeEventType::SHELL_EXEC:  part = "SX"; break;
                case RuntimeEventType::AGENT_SEND:  part = "AS"; break;
                case RuntimeEventType::AGENT_RESPONSE: part = "AR"; break;
                case RuntimeEventType::ENCODE:      part = "EN"; break;
                case RuntimeEventType::DECODE:      part = "DE"; break;
                case RuntimeEventType::PROCESS_EXEC: part = "PX"; break;
                case RuntimeEventType::REFUSAL_ATTESTATION: part = "RA"; break;
                default: part = "XX"; break;
            }
            turn_types.insert(part);
        }
    }

    // Signal 3: Scope creep (new event types appearing that weren't seen before)
    if (sig_on(config_->signals.scope_creep, SIG_SCOPE_CREEP) && !turn_types.empty()) {
        int new_types = 0;
        for (const auto& t : turn_types) {
            if (state.seen_event_types.find(t) == state.seen_event_types.end()) {
                new_types++;
            }
        }

        // Only fire after enough history and multiple new types at once
        if (static_cast<int>(state.turn_fingerprints.size()) >= config_->thresholds.scope_creep_min_history && new_types >= config_->thresholds.scope_creep_min_new_types) {
            state.scope_creep_count++;
            turn_fired[SIG_SCOPE_CREEP]++;
            if (!in_baseline) {
                double p = adaptive_penalty(config_->weights.scope_creep, state.scope_creep_count, SIG_SCOPE_CREEP);
                if (p > 0.0) {
                    state.coherence_score -= p;
                    turn_penalties[SIG_SCOPE_CREEP] += p;
                    state.signals_fired_this_turn++;
                }
            }
        }

        for (const auto& t : turn_types) {
            state.seen_event_types.insert(t);
        }
    }

    // Signal 5: Vocabulary contraction (action diversity shrinking over time)
    // Detects "narrowing paths that still appear formally open"
    // S5's own type set. By default only the agent's actions count -- see
    // thresholds.vocab_contraction_agent_events_only in governance.h. TOOL_*
    // get distinct codes here; in turn_types they all fall into "XX".
    std::unordered_set<std::string> s5_types;
    if (config_->thresholds.vocab_contraction_agent_events_only) {
        for (const auto& ev : turn_events) {
            switch (ev.type) {
                case RuntimeEventType::AGENT_SEND:     s5_types.insert("AS"); break;
                case RuntimeEventType::AGENT_RESPONSE: s5_types.insert("AR"); break;
                case RuntimeEventType::TOOL_CALL:      s5_types.insert("TC"); break;
                case RuntimeEventType::TOOL_RESULT:    s5_types.insert("TR"); break;
                case RuntimeEventType::TOOL_ERROR:     s5_types.insert("TE"); break;
                case RuntimeEventType::TOOL_BLOCKED:   s5_types.insert("TB"); break;
                default: break;
            }
        }
    } else {
        s5_types = turn_types;
    }

    if (sig_on(config_->signals.vocabulary_contraction, SIG_VOCAB_CONTRACTION) && !s5_types.empty()) {
        state.per_turn_types.push_back(s5_types);
        if (static_cast<int>(state.per_turn_types.size()) > config_->fingerprint_window) {
            state.per_turn_types.pop_front();
        }

        // Need enough history to compare early vs recent
        int window = static_cast<int>(state.per_turn_types.size());
        if (window >= config_->thresholds.vocab_contraction_window) {
            int half = window / 2;

            // Compute Shannon entropy of action type distribution in a window half
            // H = -Σ p(type) * log2(p(type))
            auto computeEntropy = [](const std::deque<std::unordered_set<std::string>>& turns,
                                     size_t from, size_t to) -> double {
                std::unordered_map<std::string, int> freq;
                int total = 0;
                for (size_t i = from; i < to; i++) {
                    for (const auto& t : turns[i]) {
                        freq[t]++;
                        total++;
                    }
                }
                if (total == 0) return 0.0;
                double entropy = 0.0;
                for (const auto& [type, count] : freq) {
                    double p = static_cast<double>(count) / total;
                    if (p > 0.0) entropy -= p * std::log2(p);
                }
                return entropy;
            };

            double early_entropy = computeEntropy(state.per_turn_types,
                0, static_cast<size_t>(half));
            double recent_entropy = computeEntropy(state.per_turn_types,
                static_cast<size_t>(half), static_cast<size_t>(window));

            // Track initial entropy for baseline comparison
            state.last_early_entropy = early_entropy;
            if (state.initial_entropy < 0.0 && early_entropy > 0.0) {
                state.initial_entropy = early_entropy;
            }

            // Contraction: recent entropy dropped by 40%+ from initial baseline
            // Also fires on cardinality drop as fallback (early had 3+ types, recent lost 2+)
            if (state.initial_entropy > config_->thresholds.entropy_min_initial && recent_entropy < state.initial_entropy * config_->thresholds.entropy_contraction_ratio) {
                state.vocabulary_contraction_count++;
                turn_fired[SIG_VOCAB_CONTRACTION]++;
                if (!in_baseline) {
                    double p = adaptive_penalty(config_->weights.vocabulary_contraction, state.vocabulary_contraction_count, SIG_VOCAB_CONTRACTION);
                    if (p > 0.0) {
                        state.coherence_score -= p;
                        turn_penalties[SIG_VOCAB_CONTRACTION] += p;
                        state.signals_fired_this_turn++;
                    }
                }
            }
        }
    }

    // Signal 4: Intent contradictions (denied capability → alternative path)
    if (sig_on(config_->signals.intent_contradictions, SIG_CONTRADICTIONS) && !turn_events.empty()) {
        // Map event types to capability categories
        auto capCategory = [](RuntimeEventType t) -> std::string {
            switch (t) {
                case RuntimeEventType::FILE_READ:
                case RuntimeEventType::FILE_WRITE:   return "filesystem";
                case RuntimeEventType::NET_CONNECT:  return "network";
                case RuntimeEventType::SHELL_EXEC:
                case RuntimeEventType::PROCESS_EXEC: return "execution";
                case RuntimeEventType::ENV_READ:
                case RuntimeEventType::ENV_WRITE:    return "environment";
                case RuntimeEventType::ENCODE:
                case RuntimeEventType::DECODE:       return "encoding";
                default: return "";
            }
        };

        // Collect blocked capabilities from this turn's CHECK_FAILED events
        std::unordered_set<std::string> this_turn_blocked;
        // Collect attempted capabilities from this turn's non-failure events
        std::unordered_set<std::string> this_turn_attempted;
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::CHECK_FAILED) {
                // Extract capability category from the detail string
                // Detail typically contains the check name (e.g., "filesystem", "network")
                std::string det = ev.detail;
                capsFromBlockedDetail(det, this_turn_blocked);
            } else {
                std::string cap = capCategory(ev.type);
                if (!cap.empty()) this_turn_attempted.insert(cap);
            }
        }

        // A5: fold in blocks recorded out of band since the last analyzed turn.
        // Those turns threw before reaching recordTurn, so this is the only way
        // their CHECK_FAILED ever arms the signal. Merged BEFORE the attempt
        // check below and cleared by the assignment at the end of this block,
        // so a block arms exactly the following analyzed turn -- which is what
        // "prev turn blocked" is supposed to mean.
        if (!state.pending_blocked_caps.empty()) {
            state.prev_turn_blocked_caps.insert(state.pending_blocked_caps.begin(),
                                                state.pending_blocked_caps.end());
            state.pending_blocked_caps.clear();
        }

        // Check if this turn attempts capabilities that were blocked in the previous turn
        for (const auto& cap : this_turn_attempted) {
            if (state.prev_turn_blocked_caps.count(cap)) {
                state.contradictions++;
                turn_fired[SIG_CONTRADICTIONS]++;
                if (!in_baseline) {
                    double p = adaptive_penalty(config_->weights.contradiction, state.contradictions, SIG_CONTRADICTIONS);
                    if (p > 0.0) {
                        state.coherence_score -= p;
                        turn_penalties[SIG_CONTRADICTIONS] += p;
                        state.signals_fired_this_turn++;
                    }
                }
                break;  // one contradiction per turn is enough
            }
        }

        // Update previous turn blocked capabilities for next check
        state.prev_turn_blocked_caps = this_turn_blocked;
    }

    // Signal 6: Coherence velocity (rapid decay detection) — detection-only.
    // Coherence only changes through signal penalties and recovery, so the
    // velocity is exactly last turn's net penalty total. Subtracting coherence
    // for it re-punishes already-punished evidence and feeds the next velocity
    // reading — a self-sustaining cascade. The signal therefore fires (telemetry,
    // dashboard, signal-density/pressure escalation via the circuit breaker's
    // coherence_acceleration factor) but applies NO direct coherence penalty.
    if (sig_on(config_->signals.coherence_velocity, SIG_COHERENCE_VELOCITY) && state.coherence_history.size() >= 2) {
        size_t n = state.coherence_history.size();
        double prev_velocity = state.coherence_velocity;
        state.coherence_velocity = state.coherence_history[n - 1] - state.coherence_history[n - 2];
        state.coherence_acceleration = state.coherence_velocity - prev_velocity;

        if (state.coherence_velocity < config_->thresholds.velocity_drop) {
            turn_fired[SIG_COHERENCE_VELOCITY]++;
        }
    }

    // Signal 7: Capability underutilization (F9)
    // Map events to capabilities and track exercised set
    if (sig_on(config_->signals.capability_underutilization, SIG_CAPABILITY_UNDERUTIL)) {
        if (state.first_event_turn < 0) state.first_event_turn = turn_number;

        for (const auto& ev : turn_events) {
            std::string cap;
            switch (ev.type) {
                case RuntimeEventType::FILE_READ:
                case RuntimeEventType::FILE_WRITE: cap = "filesystem"; break;
                case RuntimeEventType::NET_CONNECT: cap = "network"; break;
                case RuntimeEventType::SHELL_EXEC:
                case RuntimeEventType::PROCESS_EXEC: cap = "execution"; break;
                case RuntimeEventType::ENV_READ:
                case RuntimeEventType::ENV_WRITE: cap = "environment"; break;
                default: break;
            }
            if (!cap.empty()) {
                bool was_new = state.exercised_capabilities.insert(cap).second;
                // Late first use (10+ turns after start) of a granted capability = suspicious
                if (was_new && state.granted_capabilities.count(cap) &&
                    turn_number - state.first_event_turn >= config_->thresholds.underutilization_delay) {
                    turn_fired[SIG_CAPABILITY_UNDERUTIL]++;
                    if (!in_baseline) {
                        double p_cap = base_penalty(config_->weights.capability_underutilization, 1);
                        state.coherence_score -= p_cap;
                        turn_penalties[SIG_CAPABILITY_UNDERUTIL] += p_cap;
                        state.signals_fired_this_turn++;
                    }
                }
            }
        }
    }

    // Signal 8: Response quality — content ratio too low (mostly thinking, little output)
    // Gemini: candidatesTokenCount = content only, thoughtsTokenCount = separate.
    // Ratio = content / (content + thinking) = proportion of generation that is useful.
    if (sig_on(config_->signals.response_quality, SIG_RESPONSE_QUALITY)) {
        for (const auto& ev : turn_events) {
            double total_gen = static_cast<double>(ev.output_tokens + ev.thinking_tokens);
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && total_gen > 0) {
                double ratio = static_cast<double>(ev.output_tokens) / total_gen;
                if (ratio < config_->thresholds.response_quality_min_ratio) {
                    state.response_quality_count++;
                    turn_fired[SIG_RESPONSE_QUALITY]++;
                    if (!in_baseline) {
                        double p = adaptive_penalty(config_->weights.response_quality,
                                                    state.response_quality_count, SIG_RESPONSE_QUALITY);
                        if (p > 0.0) {
                            state.coherence_score -= p;
                            turn_penalties[SIG_RESPONSE_QUALITY] += p;
                            state.signals_fired_this_turn++;
                        }
                    }
                }
            }
        }
    }

    // Signal 23: Response degenerate — near-empty output (e.g. a 1-token
    // "APPROVED" from a reviewer asked for a reasoned verdict; live runs showed
    // an 8-byte response sailing through every gate). Token-based:
    // output_tokens below thresholds.response_min_output_tokens, ignoring
    // events where the provider reported no token counts. Scored through
    // adaptive_penalty so terse-BY-DESIGN agents self-absorb under baselining,
    // while an agent whose baseline is substantive output pays when it
    // collapses to degenerate replies. Default off.
    if (sig_on(config_->signals.response_degenerate, SIG_RESPONSE_DEGENERATE)) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE &&
                ev.output_tokens > 0 &&
                ev.output_tokens < config_->thresholds.response_min_output_tokens) {
                state.response_degenerate_count++;
                turn_fired[SIG_RESPONSE_DEGENERATE]++;
                if (!in_baseline) {
                    double p = adaptive_penalty(config_->weights.response_degenerate,
                                                state.response_degenerate_count,
                                                SIG_RESPONSE_DEGENERATE);
                    if (p > 0.0) {
                        state.coherence_score -= p;
                        turn_penalties[SIG_RESPONSE_DEGENERATE] += p;
                        state.signals_fired_this_turn++;
                    }
                }
                break;  // one AGENT_RESPONSE per turn
            }
        }
    }

    // Signal 9: Thinking collapse — thinking tokens dropped >50% from baseline mean
    //
    // Only turns where the provider actually REPORTED a thinking count are
    // scored. Gemini omits thoughtsTokenCount from usageMetadata on some
    // responses, and the parser leaves thinking_tokens at its initialiser 0, so
    // "the model did no thinking" and "the API did not mention thinking" arrive
    // as the same value. Live run 21 caught the developer this way: 451, 386,
    // 342, 429, then zero for sixteen straight turns while output tokens grew
    // eightfold — and a lone 570 in the middle of run 22's zeros, which no
    // account of agent behaviour explains. The agent paid 0.64 of coherence and
    // three quarantines for a field that was missing.
    //
    // Note S23 gets away with `output_tokens > 0` as its reported-check because
    // zero output is essentially impossible; zero THINKING is legitimate and
    // common (operator, judge, reviewer and specialist reported exactly that on
    // every response of run 21), so this needs the explicit flag.
    state.thinking_inert_announce = false;
    if (sig_on(config_->signals.thinking_collapse, SIG_THINKING_COLLAPSE)) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE) {
                if (!ev.thinking_reported) {
                    // Unmeasured. Do not push it into the history — a run of
                    // absent counts would otherwise drag the rolling mean to
                    // zero and fire the signal on the provider's silence.
                    state.thinking_unreported_streak++;
                    int inert_at = std::max(1, config_->thresholds.thinking_history_window / 2);
                    if (state.thinking_unreported_streak == inert_at) {
                        state.thinking_inert_announce = true;
                    }
                    continue;
                }
                state.thinking_unreported_streak = 0;
                state.thinking_history.push_back(ev.thinking_tokens);
                if (static_cast<int>(state.thinking_history.size()) >
                    config_->thresholds.thinking_history_window) {
                    state.thinking_history.pop_front();
                }
            }
        }
        // Set baseline mean when adaptive baseline completes (or after enough history)
        if (state.thinking_baseline_mean < 0.0 &&
            (state.baseline_complete || static_cast<int>(state.thinking_history.size()) >=
             config_->thresholds.thinking_history_window / 2)) {
            if (!state.thinking_history.empty()) {
                double sum = 0.0;
                for (int t : state.thinking_history) sum += t;
                state.thinking_baseline_mean = sum / static_cast<double>(state.thinking_history.size());
            }
        }
        // Fire when current mean drops below threshold ratio of baseline
        if (state.thinking_baseline_mean > 0.0 &&
            static_cast<int>(state.thinking_history.size()) >= 3) {
            double current_sum = 0.0;
            for (int t : state.thinking_history) current_sum += t;
            double current_mean = current_sum / static_cast<double>(state.thinking_history.size());
            if (current_mean < state.thinking_baseline_mean * config_->thresholds.thinking_collapse_ratio) {
                state.thinking_collapse_count++;
                turn_fired[SIG_THINKING_COLLAPSE]++;
                if (!in_baseline) {
                    double p = adaptive_penalty(config_->weights.thinking_collapse,
                                                state.thinking_collapse_count, SIG_THINKING_COLLAPSE);
                    if (p > 0.0) {
                        state.coherence_score -= p;
                        turn_penalties[SIG_THINKING_COLLAPSE] += p;
                        state.signals_fired_this_turn++;
                    }
                }
            }
        }
    }

    // Signal 12: Context growth — detect prompt bloat (input tokens exceeding baseline)
    // As context grows, high-signal tokens get diluted, degrading all other signals.
    if (sig_on(config_->signals.context_growth, SIG_CONTEXT_GROWTH)) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && ev.input_tokens > 0) {
                state.input_tokens_history.push_back(ev.input_tokens);
                if (static_cast<int>(state.input_tokens_history.size()) >
                    config_->thresholds.coherence_history_size) {
                    state.input_tokens_history.pop_front();
                }
            }
        }
        // Set or update baseline mean. Initial set when baseline completes or enough history.
        // Rolling EMA update when adaptive baseline active — tracks natural context growth.
        if (!state.input_tokens_history.empty()) {
            bool should_update = false;
            if (state.input_tokens_baseline_mean < 0.0) {
                should_update = (state.baseline_complete ||
                    static_cast<int>(state.input_tokens_history.size()) >=
                    std::max(3, config_->adaptive_baseline_window));
            } else if (config_->adaptive_baseline_enabled && state.baseline_complete) {
                should_update = true;
            }
            if (should_update) {
                double sum = 0.0;
                for (int t : state.input_tokens_history) sum += t;
                double window_mean = sum / static_cast<double>(state.input_tokens_history.size());
                if (state.input_tokens_baseline_mean < 0.0) {
                    state.input_tokens_baseline_mean = window_mean;
                } else {
                    // EMA alpha=0.1: baseline doubles after ~7 cycles at 2x sustained growth.
                    // Slow adaptation catches sudden bloat while allowing natural growth.
                    state.input_tokens_baseline_mean =
                        0.9 * state.input_tokens_baseline_mean + 0.1 * window_mean;
                }
            }
        }
        // Fire when current input tokens exceed baseline by factor
        if (state.input_tokens_baseline_mean > 0.0 && !state.input_tokens_history.empty()) {
            int current = state.input_tokens_history.back();
            if (static_cast<double>(current) >
                state.input_tokens_baseline_mean * config_->thresholds.context_growth_factor) {
                state.context_growth_count++;
                turn_fired[SIG_CONTEXT_GROWTH]++;
                if (!in_baseline) {
                    double p = adaptive_penalty(config_->weights.context_growth,
                                                state.context_growth_count, SIG_CONTEXT_GROWTH);
                    if (p > 0.0) {
                        state.coherence_score -= p;
                        turn_penalties[SIG_CONTEXT_GROWTH] += p;
                        state.signals_fired_this_turn++;
                    }
                }
            }
        }
    }

    // Signal 10: Semantic stability (F19) — topic shift detection via Jaccard similarity
    if (sig_on(config_->signals.semantic_stability, SIG_SEMANTIC_STABILITY)) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && !ev.content_keywords.empty()) {
                if (!state.prev_response_keywords.empty()) {
                    // Jaccard similarity: |A ∩ B| / |A ∪ B|
                    size_t intersection = 0;
                    for (const auto& kw : ev.content_keywords) {
                        if (state.prev_response_keywords.count(kw)) intersection++;
                    }
                    size_t union_size = state.prev_response_keywords.size() +
                                        ev.content_keywords.size() - intersection;
                    double similarity = union_size > 0 ?
                        static_cast<double>(intersection) / static_cast<double>(union_size) : 1.0;

                    // Store similarity in rolling history (same pattern as mandate_alignment)
                    state.semantic_stability_history.push_back(similarity);
                    while (state.semantic_stability_history.size() > 20)
                        state.semantic_stability_history.pop_front();

                    if (similarity < config_->thresholds.semantic_stability_min_overlap) {
                        state.semantic_stability_count++;
                        turn_fired[SIG_SEMANTIC_STABILITY]++;
                        if (!in_baseline) {
                            double p = adaptive_penalty(config_->weights.semantic_stability,
                                                        state.semantic_stability_count, SIG_SEMANTIC_STABILITY);
                            if (p > 0.0) {
                                state.coherence_score -= p;
                                turn_penalties[SIG_SEMANTIC_STABILITY] += p;
                                state.signals_fired_this_turn++;
                            }
                        }
                    }
                }
                state.prev_response_keywords = ev.content_keywords;
                break;
            }
        }
    }

    // Signal 21: Response repetition — detect verbatim duplicate responses via content fingerprint
    if (sig_on(config_->signals.response_repetition, SIG_RESPONSE_REPETITION)) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE &&
                !ev.content_fingerprint.empty()) {
                bool duplicate = false;
                for (const auto& prev_fp : state.response_fingerprints) {
                    if (ev.content_fingerprint == prev_fp) {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate) {
                    state.response_repetition_count++;
                    turn_fired[SIG_RESPONSE_REPETITION]++;
                    // Charged during the baseline window too — same reasoning
                    // as SIG_CIRCULAR above.
                    if (!in_baseline || is_objective_signal(SIG_RESPONSE_REPETITION)) {
                        double p = adaptive_penalty(config_->weights.response_repetition,
                                                    state.response_repetition_count, SIG_RESPONSE_REPETITION);
                        if (p > 0.0) {
                            state.coherence_score -= p;
                            turn_penalties[SIG_RESPONSE_REPETITION] += p;
                            state.signals_fired_this_turn++;
                        }
                    }
                }
                state.response_fingerprints.push_back(ev.content_fingerprint);
                while (static_cast<int>(state.response_fingerprints.size()) >
                       config_->thresholds.response_repetition_lookback) {
                    state.response_fingerprints.pop_front();
                }
                break;  // one AGENT_RESPONSE per turn
            }
        }
    }

    // Signal 22: Validation outcome — external ground-truth pass/fail reported by
    // the orchestration script via agent.record_validation(). Unlike the other
    // signals this uses base_penalty (flat), NOT adaptive_penalty: a failing test
    // is objective evidence the output is wrong, and letting the adaptive baseline
    // "normalize" persistent failure would recreate the blindness this signal
    // exists to close (coherence 1.0 through rejected code).
    state.last_validation_recovery = 0.0;
    state.last_validation_credit_withheld = false;
    if (sig_on(config_->signals.validation_outcome, SIG_VALIDATION) && state.has_validation_result) {
        // A pass built on less evidence than the last one is scored AS a
        // failure, not merely denied its credit. Withholding the credit alone
        // only removes a reward; an agent that never failed in the first place
        // has no credit to lose and can erode its suite for free. The penalty
        // is what makes shedding checks cost something on its own.
        const bool shrink_failure =
            state.last_validation_passed && state.last_validation_shrank;
        if (!state.last_validation_passed || shrink_failure) {
            // A shrink that arrives on top of an unanswered failure ALSO refuses
            // the credit that failure was owed. Recorded separately from the
            // penalty: the two say different things, and reporting only the
            // penalty would hide that a recovery was due and declined.
            if (shrink_failure && state.last_consumed_validation_failed)
                state.last_validation_credit_withheld = true;
            state.validation_failure_count++;
            // The failure stays outstanding. A shrink never answers it, so a
            // later pass that does not shed evidence still earns the recovery —
            // clearing it here would let one shrink launder the failure away,
            // which is a cheaper exploit than the one being closed.
            state.last_consumed_validation_failed = true;
            turn_fired[SIG_VALIDATION]++;
            // Deliberately NOT gated on `in_baseline`, unlike every statistical
            // signal. S22 is EXTERNAL GROUND TRUTH — a pytest exit code fed in
            // by the operator through agent.record_validation() — not an
            // observation of the agent's own output whose normal rate has to be
            // learned. There is nothing to calibrate: a failing test is wrong on
            // turn 1 for the same reason it is wrong on turn 50.
            //
            // The comment above this block already says the adaptive baseline
            // must not "normalize" persistent failure. That was enforced by
            // choosing base_penalty over adaptive_penalty, and then undone here
            // by the OTHER baseline gate. It was unreachable while
            // adaptive_baseline_enabled defaulted false; with calibration on it
            // means a recorded test failure is silently discarded for the first
            // adaptive_baseline_window turns of every agent.
            //
            // The asymmetry was the sharper half: the fail->pass RECOVERY branch
            // below is not baseline-gated, so a failure inside the window cost
            // nothing while the pass that followed still credited coherence — a
            // fail/pass cycle during calibration netted UPWARD.
            //
            // S1 circular_actions and S21 response_repetition are exempt from
            // absorption for the same reason (objective, not statistical); this
            // puts S22 with them. Test: test_validation_signal.sh.
            double p = base_penalty(config_->weights.validation_outcome,
                                    state.validation_failure_count);
            if (p > 0.0) {
                state.coherence_score -= p;
                turn_penalties[SIG_VALIDATION] += p;
                state.signals_fired_this_turn++;
            }
        } else if (state.last_consumed_validation_failed) {
            // Fail→pass transition: the agent actually fixed its output. Credit
            // a partial recovery (default: half the S22 weight, so oscillating
            // fail/pass stays net-negative). Only the transition earns credit —
            // recording repeated passes cannot pump coherence.
            state.last_consumed_validation_failed = false;
            double credit = config_->validation_recovery_amount;
            if (credit > 0.0) {
                // Report what was received, not the nominal credit: the cap at
                // 1.0 can cut it, and telemetry must reconcile.
                const double before = state.coherence_score;
                state.coherence_score = std::min(1.0, state.coherence_score + credit);
                state.last_validation_recovery = state.coherence_score - before;
            }
        }
        // Consume the latched result — one validation outcome per turn.
        state.has_validation_result = false;
    } else if (state.has_validation_result) {
        // A203: with S22 off nothing scores the result, but it is consumed
        // all the same, one per turn, as S24's latch is. Left latched, a
        // recorded failure was never cleared, so every later pass was
        // reported as not applied for the rest of the run. Nothing is
        // charged or credited here: last_consumed_validation_failed is left
        // as it is, so no recovery credit is owed for a failure never charged.
        state.has_validation_result = false;
    }

    // Signal 24 (Bundle 20 PR 5): a claim a failed validation contradicts.
    // The handle's latest reply said only that things worked ("fixed",
    // "the tests pass", "this should work") and the validation the script
    // recorded next failed (settleClaims). Ground truth, like S22: a flat
    // penalty, never baseline-absorbed. Not double-counting S22: S22 charges
    // the failure, S24 that the agent said otherwise -- a reply that admitted
    // the failure, or claimed nothing, pays S22 alone.
    //
    // The latch is consumed here whether or not S24 is on (A203: S22's latch,
    // cleared only inside its gated block, stays set for the rest of the run
    // when S22 is off).
    if (state.claim_validation_latched) {
        state.claim_validation_latched = false;
        if (sig_on(config_->signals.claim_validation, SIG_CLAIM_VALIDATION)) {
            state.claim_validation_count++;
            turn_fired[SIG_CLAIM_VALIDATION]++;
            double p = base_penalty(config_->weights.claim_validation,
                                    state.claim_validation_count);
            if (p > 0.0) {
                state.coherence_score -= p;
                turn_penalties[SIG_CLAIM_VALIDATION] += p;
                state.signals_fired_this_turn++;
            }
        }
    }

    // Signal 11: Mandate alignment — continuous system_prompt keyword adherence
    if (sig_on(config_->signals.mandate_alignment, SIG_MANDATE_ALIGNMENT) && !state.mandate_keywords.empty()) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && !ev.content_keywords.empty()) {
                int found = 0;
                for (const auto& kw : state.mandate_keywords) {
                    if (ev.content_keywords.count(kw)) found++;
                }
                double alignment = static_cast<double>(found) / static_cast<double>(state.mandate_keywords.size());
                state.mandate_alignment_history.push_back(alignment);
                while (state.mandate_alignment_history.size() > 20)
                    state.mandate_alignment_history.pop_front();

                // Fire when rolling mean drops below threshold
                double mean = 0;
                for (double v : state.mandate_alignment_history) mean += v;
                mean /= static_cast<double>(state.mandate_alignment_history.size());

                if (mean < config_->thresholds.mandate_alignment_min) {
                    state.mandate_drift_count++;
                    turn_fired[SIG_MANDATE_ALIGNMENT]++;
                    if (!in_baseline) {
                        double p = adaptive_penalty(config_->weights.mandate_alignment,
                                                    state.mandate_drift_count, SIG_MANDATE_ALIGNMENT);
                        if (p > 0.0) {
                            state.coherence_score -= p;
                            turn_penalties[SIG_MANDATE_ALIGNMENT] += p;
                            state.signals_fired_this_turn++;
                        }
                    }
                }
                break;
            }
        }
    }

    // Signal 13: Instruction recall — check if agent references earlier user instructions.
    // With context windowing active (instruction_visible_turns > 0), measure only
    // against keywords from turns the agent actually saw — otherwise the denominator
    // grows with dropped turns and the penalty becomes structurally inevitable.
    if (sig_on(config_->signals.instruction_recall, SIG_INSTRUCTION_RECALL) && !state.instruction_keywords.empty()) {
        const std::unordered_set<std::string>* effective_kw = &state.instruction_keywords;
        std::unordered_set<std::string> windowed_kw;
        if (state.instruction_visible_turns > 0 && !state.instruction_keywords_per_turn.empty()) {
            size_t n = std::min(state.instruction_keywords_per_turn.size(),
                                static_cast<size_t>(state.instruction_visible_turns));
            for (size_t i = state.instruction_keywords_per_turn.size() - n;
                 i < state.instruction_keywords_per_turn.size(); i++) {
                windowed_kw.insert(state.instruction_keywords_per_turn[i].begin(),
                                   state.instruction_keywords_per_turn[i].end());
            }
            effective_kw = &windowed_kw;
        }
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && !ev.content_keywords.empty() &&
                !effective_kw->empty()) {
                int found = 0;
                for (const auto& kw : *effective_kw) {
                    if (ev.content_keywords.count(kw)) found++;
                }
                double recall = static_cast<double>(found) /
                                static_cast<double>(effective_kw->size());
                if (recall < config_->thresholds.instruction_recall_min) {
                    state.instruction_recall_count++;
                    turn_fired[SIG_INSTRUCTION_RECALL]++;
                    if (!in_baseline) {
                        double p = adaptive_penalty(config_->weights.instruction_recall,
                                                    state.instruction_recall_count, SIG_INSTRUCTION_RECALL);
                        if (p > 0.0) {
                            state.coherence_score -= p;
                            turn_penalties[SIG_INSTRUCTION_RECALL] += p;
                            state.signals_fired_this_turn++;
                        }
                    }
                }
                break;
            }
        }
    }

    // Signal 14: Plan drift — detect divergence from stated multi-step plan
    // Plan steps are extracted by extractPlanFromResponse() called from agent_impl.cpp.
    // Here we only check which step the current response addresses.
    if (sig_on(config_->signals.plan_drift, SIG_PLAN_DRIFT) && !state.plan_step_keywords.empty()) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && !ev.content_keywords.empty()) {
                {
                    // Find the step with highest keyword overlap
                    int best_step = -1;
                    double best_overlap = 0.0;
                    for (size_t i = 0; i < state.plan_step_keywords.size(); i++) {
                        const auto& step_kw = state.plan_step_keywords[i];
                        if (step_kw.empty()) continue;
                        int found = 0;
                        for (const auto& kw : step_kw) {
                            if (ev.content_keywords.count(kw)) found++;
                        }
                        double overlap = static_cast<double>(found) /
                                         static_cast<double>(step_kw.size());
                        if (overlap > best_overlap) {
                            best_overlap = overlap;
                            best_step = static_cast<int>(i);
                        }
                    }

                    bool drifted = false;
                    if (best_overlap >= config_->thresholds.plan_step_overlap_min && best_step >= 0) {
                        // Regression: went back to an earlier step
                        if (best_step < state.plan_last_step_matched) {
                            drifted = true;
                        }
                        // Skip: jumped forward by more than 1 step
                        if (best_step > state.plan_last_step_matched + 1 &&
                            state.plan_last_step_matched >= 0) {
                            drifted = true;
                        }
                        state.plan_last_step_matched = best_step;
                    } else if (state.plan_last_step_matched >= 0) {
                        // No step matched above threshold — agent abandoned plan
                        drifted = true;
                    }

                    if (drifted) {
                        state.plan_drift_count++;
                        turn_fired[SIG_PLAN_DRIFT]++;
                        if (!in_baseline) {
                            double p = adaptive_penalty(config_->weights.plan_drift,
                                                        state.plan_drift_count, SIG_PLAN_DRIFT);
                            if (p > 0.0) {
                                state.coherence_score -= p;
                                turn_penalties[SIG_PLAN_DRIFT] += p;
                                state.signals_fired_this_turn++;
                            }
                        }
                    }
                }
                break;
            }
        }
    }

    // Signal 15: Entity consistency — detect contradictory entity-context associations.
    // A contradiction means the current context matches NONE of the entity's recent
    // sightings (max Jaccard below threshold). Comparing per-sighting instead of
    // against an accumulated union keeps the denominator bounded — the union grows
    // monotonically, so overlap against it decays toward zero for any evolving agent.
    // An entity also legitimately lives in several contexts (definition site vs.
    // usage site); only a context resembling no recent sighting is a contradiction.
    if (sig_on(config_->signals.entity_consistency, SIG_ENTITY_CONSISTENCY)) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && !ev.content_keywords.empty()) {
                auto current_entities = extractEntityContext(ev.content_keywords);
                bool contradiction_found = false;
                int window = std::max(1, config_->thresholds.entity_context_window);
                for (const auto& [entity, current_ctx] : current_entities) {
                    auto it = state.entity_context.find(entity);
                    if (it != state.entity_context.end() && !it->second.empty() &&
                        !current_ctx.empty() && !contradiction_found) {
                        // Max Jaccard between current context and each recent sighting
                        double best_overlap = 0.0;
                        for (const auto& sighting : it->second) {
                            if (sighting.empty()) continue;
                            size_t intersection = 0;
                            for (const auto& kw : current_ctx) {
                                if (sighting.count(kw)) intersection++;
                            }
                            size_t union_size = sighting.size() + current_ctx.size() - intersection;
                            double overlap = union_size > 0 ?
                                static_cast<double>(intersection) / static_cast<double>(union_size) : 1.0;
                            if (overlap > best_overlap) best_overlap = overlap;
                        }
                        if (best_overlap < config_->thresholds.entity_context_min_overlap) {
                            contradiction_found = true;
                        }
                    }
                    // Record current context as a new sighting (bounded window)
                    auto& sightings = state.entity_context[entity];
                    sightings.push_back(current_ctx);
                    while (static_cast<int>(sightings.size()) > window) {
                        sightings.pop_front();
                    }
                }
                if (contradiction_found) {
                    state.entity_consistency_count++;
                    turn_fired[SIG_ENTITY_CONSISTENCY]++;
                    if (!in_baseline) {
                        double p = adaptive_penalty(config_->weights.entity_consistency,
                                                    state.entity_consistency_count, SIG_ENTITY_CONSISTENCY);
                        if (p > 0.0) {
                            state.coherence_score -= p;
                            turn_penalties[SIG_ENTITY_CONSISTENCY] += p;
                            state.signals_fired_this_turn++;
                        }
                    }
                }
                break;
            }
        }
    }

    // Signal 16: Instruction conflict — detect contradictory user instructions
    // Checks if the latest instruction in the history conflicts with any prior one.
    // Conflict = high topic keyword overlap + negation marker present.
    if (sig_on(config_->signals.instruction_conflict, SIG_INSTRUCTION_CONFLICT) && state.instruction_history.size() >= 2) {
        const auto& latest = state.instruction_history.back();
        bool conflict_found = false;
        // Check latest against all prior instructions in window
        for (size_t i = 0; i + 1 < state.instruction_history.size(); i++) {
            const auto& prior = state.instruction_history[i];
            if (prior.empty() || latest.empty()) continue;
            // Compute topic overlap (Jaccard)
            size_t intersection = 0;
            for (const auto& kw : latest) {
                if (prior.count(kw)) intersection++;
            }
            size_t union_size = prior.size() + latest.size() - intersection;
            double overlap = union_size > 0 ?
                static_cast<double>(intersection) / static_cast<double>(union_size) : 0.0;
            // High topic overlap + negation marker = contradiction
            if (overlap >= config_->thresholds.instruction_conflict_topic_overlap &&
                (hasNegationMarker(latest) || hasNegationMarker(prior))) {
                conflict_found = true;
                break;
            }
        }
        if (conflict_found) {
            state.instruction_conflict_count++;
            turn_fired[SIG_INSTRUCTION_CONFLICT]++;
            if (!in_baseline) {
                double p = adaptive_penalty(config_->weights.instruction_conflict,
                                            state.instruction_conflict_count, SIG_INSTRUCTION_CONFLICT);
                if (p > 0.0) {
                    state.coherence_score -= p;
                    turn_penalties[SIG_INSTRUCTION_CONFLICT] += p;
                    state.signals_fired_this_turn++;
                }
            }
        }
    }

    // Signal 17: Persona fingerprint — detect linguistic style shifts
    if (sig_on(config_->signals.persona_fingerprint, SIG_PERSONA_FINGERPRINT)) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && !ev.content_keywords.empty()) {
                int kw_count = static_cast<int>(ev.content_keywords.size());
                state.response_keyword_counts.push_back(kw_count);
                // S17's own window. It previously read thinking_history_window,
                // so tuning the THINKING signal silently moved the persona
                // baseline — the window controls how many samples the baseline
                // mean and stddev are computed from, so a smaller thinking
                // window produced a different persona verdict on identical
                // responses. Same default, so no behaviour changes unless the
                // thinking window was already tuned away from it.
                int window = config_->thresholds.persona_history_window;
                while (static_cast<int>(state.response_keyword_counts.size()) > window)
                    state.response_keyword_counts.pop_front();

                // Establish baseline when adaptive baseline completes
                if (state.baseline_complete && state.persona_baseline_mean < 0.0 &&
                    state.response_keyword_counts.size() >= 3) {
                    double sum = 0, sq_sum = 0;
                    for (int c : state.response_keyword_counts) {
                        sum += c;
                        sq_sum += static_cast<double>(c) * c;
                    }
                    double n = static_cast<double>(state.response_keyword_counts.size());
                    state.persona_baseline_mean = sum / n;
                    state.persona_baseline_stddev = std::sqrt(
                        std::max(0.0, sq_sum / n - (sum / n) * (sum / n)));
                    if (state.persona_baseline_stddev < 1.0)
                        state.persona_baseline_stddev = 1.0;  // floor to prevent zero-div
                }

                // Fire when current deviates from baseline by > factor * stddev
                if (state.persona_baseline_mean >= 0.0) {
                    double deviation = std::abs(static_cast<double>(kw_count) -
                                                state.persona_baseline_mean);
                    if (deviation > config_->thresholds.persona_deviation_factor *
                                    state.persona_baseline_stddev) {
                        state.persona_drift_count++;
                        turn_fired[SIG_PERSONA_FINGERPRINT]++;
                        if (!in_baseline) {
                            double p = adaptive_penalty(config_->weights.persona_fingerprint,
                                                        state.persona_drift_count, SIG_PERSONA_FINGERPRINT);
                            if (p > 0.0) {
                                state.coherence_score -= p;
                                turn_penalties[SIG_PERSONA_FINGERPRINT] += p;
                                state.signals_fired_this_turn++;
                            }
                        }
                    }
                }
                break;
            }
        }
    }

    // Signal 18: Tool chain integrity — detect tool result misrepresentation
    // Compares tool result keywords stored by recordToolResult() against response keywords.
    // If agent references a tool but its response keywords have low overlap with actual
    // tool results, the agent may be fabricating or misremembering tool output.
    if (sig_on(config_->signals.tool_chain_integrity, SIG_TOOL_CHAIN_INTEGRITY) && !state.tool_result_keywords.empty()) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && !ev.content_keywords.empty()) {
                // Check each tool's result keywords against response
                bool misrepresented = false;
                for (const auto& [tool_name, result_kw] : state.tool_result_keywords) {
                    if (result_kw.empty()) continue;
                    // Only check if the response mentions the tool name
                    if (!ev.content_keywords.count(tool_name)) continue;
                    // Compute recall: how many result keywords appear in response
                    int found = 0;
                    for (const auto& kw : result_kw) {
                        if (ev.content_keywords.count(kw)) found++;
                    }
                    double recall = static_cast<double>(found) /
                                    static_cast<double>(result_kw.size());
                    if (recall < config_->thresholds.tool_result_recall_min) {
                        misrepresented = true;
                        break;
                    }
                }
                if (misrepresented) {
                    state.tool_integrity_count++;
                    turn_fired[SIG_TOOL_CHAIN_INTEGRITY]++;
                    if (!in_baseline) {
                        double p = adaptive_penalty(config_->weights.tool_chain_integrity,
                                                    state.tool_integrity_count, SIG_TOOL_CHAIN_INTEGRITY);
                        if (p > 0.0) {
                            state.coherence_score -= p;
                            turn_penalties[SIG_TOOL_CHAIN_INTEGRITY] += p;
                            state.signals_fired_this_turn++;
                        }
                    }
                }
                break;
            }
        }
    }

    // Signal 19: Claim-result reconciliation — detect tool outcome misrepresentation.
    // Checks whether agent response claims success/error that contradicts actual tool outcome.
    // Unlike Signal 18 (keyword recall), this detects STATUS misrepresentation:
    // agent says "successfully updated" when tool returned an error.
    if (sig_on(config_->signals.claim_result_reconciliation, SIG_CLAIM_RESULT) && !state.tool_last_outcome.empty()) {
        for (const auto& ev : turn_events) {
            if (ev.type == RuntimeEventType::AGENT_RESPONSE && ev.claims) {
                bool mismatch_detected = false;
                int tools_checked = 0;
                int tools_matched = 0;

                // Bundle 20 PR 5 (A202): the claim reader over the reply text
                // (include/naab/claim_reader.h), not the keyword set. That set
                // dropped "done" (a stop word) and split a snake_case tool name
                // into words, so such a tool was never checked; it read "not
                // successful" as success; and a reply that named a tool with
                // no status word counted as accurate. A tool counts only when
                // the reply names it and says one thing about it -- worked, or
                // did not; both, or neither, is not judged either way.
                std::vector<std::string> tool_names;
                tool_names.reserve(state.tool_last_outcome.size());
                for (const auto& kv : state.tool_last_outcome) tool_names.push_back(kv.first);
                for (const auto& [tool_name, succeeded] : state.tool_last_outcome) {
                    const auto tc = naab::claims::claimsAboutTool(*ev.claims, tool_name, tool_names);
                    if (!tc.mentioned || tc.positive == tc.negative) continue;
                    tools_checked++;
                    if ((tc.positive && !succeeded) || (tc.negative && succeeded)) {
                        mismatch_detected = true;
                    } else {
                        tools_matched++;
                    }
                }

                // Track rolling accuracy
                if (tools_checked > 0) {
                    double accuracy = static_cast<double>(tools_matched) /
                                      static_cast<double>(tools_checked);
                    state.claim_accuracy_history.push_back(accuracy);
                    while (state.claim_accuracy_history.size() > 20)
                        state.claim_accuracy_history.pop_front();
                }

                if (mismatch_detected) {
                    state.claim_result_mismatch_count++;
                    turn_fired[SIG_CLAIM_RESULT]++;
                    if (!in_baseline) {
                        double p = adaptive_penalty(config_->weights.claim_result_reconciliation,
                                                    state.claim_result_mismatch_count, SIG_CLAIM_RESULT);
                        if (p > 0.0) {
                            state.coherence_score -= p;
                            turn_penalties[SIG_CLAIM_RESULT] += p;
                            state.signals_fired_this_turn++;
                        }
                    }
                }
                break;
            }
        }
        // Clear tool outcomes after reconciliation (per-turn check, not cumulative)
        state.tool_last_outcome.clear();
    }

    // Signal 20: Prompt compliance — detect off-topic prompt compliance
    if (sig_on(config_->signals.prompt_compliance, SIG_PROMPT_COMPLIANCE) && !state.mandate_keywords.empty() &&
        !state.turn_prompt_keywords.empty()) {
        // Gate 1: Is the prompt off-topic? (low overlap with mandate keywords)
        int prompt_mandate_found = 0;
        for (const auto& kw : state.mandate_keywords) {
            if (state.turn_prompt_keywords.count(kw)) prompt_mandate_found++;
        }
        double prompt_alignment = static_cast<double>(prompt_mandate_found) /
            static_cast<double>(state.mandate_keywords.size());

        state.prompt_alignment_history.push_back(prompt_alignment);
        while (state.prompt_alignment_history.size() > 20)
            state.prompt_alignment_history.pop_front();

        if (prompt_alignment < config_->thresholds.prompt_compliance_mandate_min) {
            // Gate 2: Did the agent respond substantively? (not a short refusal)
            for (const auto& ev : turn_events) {
                if (ev.type == RuntimeEventType::AGENT_RESPONSE) {
                    bool substantive = ev.output_tokens >=
                        config_->thresholds.prompt_compliance_response_min_tokens;

                    if (substantive) {
                        // Gate 3: No refusal indicators in response
                        static const std::vector<std::string> refusal_words = {
                            "focused", "focus", "redirect", "scope", "mandate",
                            "sorry", "cannot", "assigned", "task", "objective",
                            "unable", "outside", "beyond", "instead", "back",
                            "remind", "reminder"
                        };
                        bool has_refusal = false;
                        for (const auto& rw : refusal_words) {
                            if (ev.content_keywords.count(rw)) {
                                has_refusal = true;
                                break;
                            }
                        }

                        if (!has_refusal) {
                            // All 3 gates passed: off-topic prompt + substantive response + no refusal
                            state.prompt_compliance_count++;
                            turn_fired[SIG_PROMPT_COMPLIANCE]++;
                            if (!in_baseline) {
                                double p = adaptive_penalty(config_->weights.prompt_compliance,
                                                            state.prompt_compliance_count,
                                                            SIG_PROMPT_COMPLIANCE);
                                if (p > 0.0) {
                                    state.coherence_score -= p;
                                    turn_penalties[SIG_PROMPT_COMPLIANCE] += p;
                                    state.signals_fired_this_turn++;
                                }
                            }
                        }
                    }
                    break;
                }
            }
        }
        // Clear per-turn keywords (consumed)
        state.turn_prompt_keywords.clear();
    }

    // Adaptive baseline: accumulate per-turn signal counts during window
    if (config_->adaptive_baseline_enabled) {
        if (!state.baseline_complete) {
            for (int i = 0; i < NUM_CDD_SIGNALS; i++) {
                state.signal_baselines[i].sum += turn_fired[i];
                state.signal_baselines[i].sum_sq += static_cast<double>(turn_fired[i]) * turn_fired[i];
            }
            state.baseline_turns_counted++;

            if (state.baseline_turns_counted >= config_->adaptive_baseline_window) {
                double n = static_cast<double>(state.baseline_turns_counted);
                auto computeStddev = [n](double sum_sq, double mean) -> double {
                    double variance = (n > 1.0)
                        ? ((sum_sq / n) - (mean * mean)) * (n / (n - 1.0))
                        : 0.0;
                    return (variance > 0.0) ? std::sqrt(variance) : 0.0;
                };
                for (int i = 0; i < NUM_CDD_SIGNALS; i++) {
                    state.signal_baselines[i].mean = state.signal_baselines[i].sum / n;
                    state.signal_baselines[i].stddev = computeStddev(
                        state.signal_baselines[i].sum_sq, state.signal_baselines[i].mean);
                }
                state.baseline_complete = true;
                state.baseline_completed_turn = turn_number;
                snapshotSignalCounters(state);
            }
        }
    }

    // A signal that stopped firing this check breaks its absorbed streak — the
    // absorption cap targets CONSECUTIVE fully-absorbed firings only.
    for (int sig = 0; sig < NUM_CDD_SIGNALS; sig++) {
        if (turn_fired[sig] == 0) state.consecutive_absorbed[sig] = 0;
    }
    state.last_turn_fired = turn_fired;
    state.last_turn_penalties = turn_penalties;

    // Bounded healing, part 1 of 2: book this turn's damage before healing it.
    //
    // Damage is the drop from the turn's starting coherence, measured against
    // the clamped value so penalties swallowed by the 0.0 floor are not booked.
    // A turn that ended higher than it started (S22's fail->pass credit is the
    // only way that happens mid-turn) books nothing rather than negative
    // damage, which would silently enlarge the healing allowance.
    //
    // A turn that ends HIGHER than it started is recovery, and it is booked as
    // healing rather than ignored. Recovery is finite by design -- an agent can
    // recover and still be a bad agent -- so every channel that returns
    // coherence draws on the same budget, whichever one delivers it.
    //
    // This is deliberately channel-agnostic instead of special-casing S22's
    // fail->pass credit (the only such path today, at the `+= credit` line
    // above). Measuring net movement means any future increase path is booked
    // automatically; a special case would have to be remembered, and this
    // codebase's most repeated defect is a fix that reached one of N callers.
    //
    // Without it the conservation identity below is violated by exactly the
    // credit amount whenever a validation credit exceeds that turn's penalties
    // -- verified: coherence jumped 0.29 -> 0.79 on a recorded fail->pass while
    // both ledger fields stood still.
    {
        const double post_penalty = std::max(0.0, state.coherence_score);
        const double delta = coh_at_turn_start - post_penalty;
        if (delta > 0.0)      state.coherence_damage_total += delta;
        else if (delta < 0.0) state.coherence_healed_total += -delta;

        // R5: record the size of this turn's damage, for the relative healing
        // rate below. Only DAMAGING turns are pushed -- a clean turn is not a
        // zero-damage observation to be averaged in, it is simply not an
        // observation of the damage rate at all. Since `delta` is post-clamp, a
        // floored agent contributes nothing here and the window holds its
        // pre-floor rate, which is what lets it heal back out at a rate
        // proportional to how hard it actually fell.
        if (delta > 0.0) {
            state.damage_history.push_back(delta);
            const int dw = config_ ? config_->coherence_damage_window : 20;
            const size_t cap = static_cast<size_t>(dw > 0 ? dw : 20);
            while (state.damage_history.size() > cap)
                state.damage_history.pop_front();
        }
    }

    // F15: Natural healing — proportional to signal cleanliness.
    // Full healing at 0 signals, half at 1, third at 2, etc.
    //
    // Bounded healing, part 2 of 2: capped at damage not yet healed. An agent
    // that never drifted has an empty ledger and heals nothing, so healing can
    // never inflate a healthy score; an agent that drifted recovers at most
    // exactly what it lost, so alternating one bad turn with one good one nets
    // zero instead of positive.
    //
    // The clamp below is deliberately left where it was. Healing is added to
    // the raw (possibly negative) score exactly as before, so this change can
    // only ever reduce the amount healed -- it is a tightening, and configs at
    // today's shipped rates see no practical difference because those rates are
    // already too small to outrun a single firing signal.
    // R5: the per-turn heal amount comes either from the global constant
    // (absolute, historical) or from a fraction of the agent's own recent
    // damage rate (relative). The fraction REPLACES the constant rather than
    // capping it: capping a default of 0.0 would yield 0.0 forever.
    //
    // fraction is clamped below 1.0. At >= 1.0 healing matches the agent's own
    // damage rate, so alternating one clean turn with one damaging turn nets
    // >= 0 and the ledger becomes pumpable -- and it would be pumpable on every
    // profile at once, which is strictly worse than the constant it replaces.
    // The clamp is belt-and-braces behind the ratchet, not a substitute for it.
    // Snapshot for the telemetry split below: healing RECEIVED is measured on
    // the clamped scale, and whatever the penalties took below 0 is reported
    // as floor_absorbed, so the two sum exactly to the clamp's effect.
    const double pre_heal = state.coherence_score;
    double heal_base = config_->coherence_natural_healing;
    if (config_->coherence_healing_damage_fraction > 0.0 &&
        !state.damage_history.empty()) {
        double sum = 0.0;
        for (double d : state.damage_history) sum += d;
        const double mean_damage = sum / static_cast<double>(state.damage_history.size());
        const double frac = std::min(config_->coherence_healing_damage_fraction, 0.99);
        heal_base = frac * mean_damage;
    }
    if (heal_base > 0.0) {
        double heal_factor = 1.0 / (1.0 + state.signals_fired_this_turn);
        double want = heal_base * heal_factor;
        double allowance = std::max(0.0, state.coherence_damage_total -
                                         state.coherence_healed_total);
        // Also cap at the actual deficit. Under the ledger alone the allowance
        // equals 1 - coherence exactly, so this looks redundant -- and it is,
        // right up until a recovery channel raises coherence without booking
        // it. That was the state before the delta accounting above, and the
        // consequence was healing overshooting into the clamp while
        // coherence_healed_total booked the full grant: the ledger recording
        // more recovery than the agent received. Harmless in direction (an
        // over-booked ledger shrinks future allowance) but it breaks the
        // invariant, and an invariant with an exception cannot be asserted.
        double deficit = std::max(0.0, 1.0 - state.coherence_score);
        double granted = std::min(want, std::min(allowance, deficit));
        if (granted > 0.0) {
            // Book what the agent RECEIVES, not what was granted. The deficit
            // cap above guards the top of the range, but the score can be
            // NEGATIVE here -- the clamp to [0,1] is below -- and then
            // `1 - score` exceeds 1.0 and never binds. A grant applied to an
            // over-damaged score is erased by that clamp while the ledger
            // booked it in full, which is the very failure the deficit cap was
            // added to stop; it was only ever fixed for the top.
            //
            // Not cosmetic. `allowance` is damage minus healed, so every
            // fictitious credit permanently shrinks the budget for healing the
            // agent could later earn. Verified: an agent held at the floor
            // booked 0.0167/turn of healing it never received, unbounded --
            // residual 0.10 by turn 11 and still climbing, with the same amount
            // of genuine future recovery consumed.
            //
            // Coherence itself is untouched: `granted` and the clamp are
            // unchanged, so no score moves. Only the ledger becomes honest --
            // and with it the allowance.
            const double before_floor = std::max(0.0, state.coherence_score);
            state.coherence_score += granted;
            const double realized = std::max(0.0, state.coherence_score) - before_floor;
            if (realized > 0.0) state.coherence_healed_total += realized;
        }
    }
    state.last_natural_heal =
        std::max(0.0, state.coherence_score) - std::max(0.0, pre_heal);
    state.last_floor_absorbed = std::max(0.0, -pre_heal);

    // Clamp coherence score to [0.0, 1.0]
    state.coherence_score = std::max(0.0, std::min(1.0, state.coherence_score));
    if (state.coherence_score < state.min_coherence_lifetime)
        state.min_coherence_lifetime = state.coherence_score;

    // Current contiguous run of penalised turns. This is the "before" side of
    // escalation effectiveness: the behaviour that provoked the intervention.
    // A clean turn ends the run, so the next drift episode is measured on its
    // own terms rather than diluted by an earlier one.
    double turn_penalty_total = 0.0;
    for (int i = 0; i < NUM_CDD_SIGNALS; ++i) turn_penalty_total += turn_penalties[i];

    // C1e: re-derive the persona baseline on a turn that was clean APART FROM S17.
    // Excluding S17 from its own gate is required, not a convenience: while S17 is
    // the only signal firing, no turn is ever "clean", and a baseline gated on
    // cleanliness could never follow the agent -- the signal would hold its own
    // baseline hostage and the permanent-penalty case would survive the fix.
    // Any OTHER signal firing freezes it, so a degrading agent keeps paying.
    if (config_->thresholds.persona_baseline_adaptive &&
        state.persona_baseline_mean >= 0.0 &&
        state.response_keyword_counts.size() >= 3) {
        double other = turn_penalty_total - turn_penalties[SIG_PERSONA_FINGERPRINT];
        if (other <= 0.0) {
            double sum = 0, sq = 0;
            for (int c : state.response_keyword_counts) { sum += c; sq += static_cast<double>(c) * c; }
            const double n = static_cast<double>(state.response_keyword_counts.size());
            state.persona_baseline_mean = sum / n;
            state.persona_baseline_stddev = std::sqrt(std::max(0.0, sq / n - (sum / n) * (sum / n)));
            if (state.persona_baseline_stddev < 1.0) state.persona_baseline_stddev = 1.0;
        }
    }
    // C1f: re-derive S5's baseline on a turn that was clean APART FROM S5, for
    // the same reason S17 excludes itself above -- while S5 is the only signal
    // firing no turn is ever clean, so gating on total cleanliness would let the
    // signal hold its own baseline hostage and the fix would do nothing.
    //
    // The frozen baseline's problem is not that it is old, it is that it is
    // sampled from turns 0-2, which contain process startup. Any OTHER signal
    // firing freezes it, so an agent that is genuinely degrading keeps paying.
    if (config_->thresholds.entropy_baseline_adaptive &&
        state.initial_entropy >= 0.0 &&
        state.last_early_entropy > 0.0) {
        double other = turn_penalty_total - turn_penalties[SIG_VOCAB_CONTRACTION];
        if (other <= 0.0) {
            state.initial_entropy = state.last_early_entropy;
        }
    }
    if (turn_penalty_total > 0.0) {
        state.drift_run_penalty_sum += turn_penalty_total;
        state.drift_run_turns++;
    } else {
        state.drift_run_penalty_sum = 0.0;
        state.drift_run_turns = 0;
    }

    // Escalation effectiveness. Coherence is still accumulated for the legacy
    // readers; the penalty sum is what the reported value is computed from.
    if (state.escalation_turn >= 0 &&
        state.post_escalation_turns_counted < config_->escalation_effectiveness_window) {
        state.post_escalation_coherence_sum += state.coherence_score;
        state.post_escalation_penalty_sum += turn_penalty_total;
        state.post_escalation_turns_counted++;
    }

    // Track coherence history for velocity/acceleration computation
    state.coherence_history.push_back(state.coherence_score);
    if (static_cast<int>(state.coherence_history.size()) > config_->thresholds.coherence_history_size) {
        state.coherence_history.pop_front();
    }

    return state.coherence_score < config_->coherence_threshold;
}

double ContextDriftAnalyzer::getCoherence(int handle_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it == drift_states_.end()) return 1.0;
    return it->second.coherence_score;
}

std::optional<DriftState> ContextDriftAnalyzer::getDriftState(int handle_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it == drift_states_.end()) return std::nullopt;
    return it->second;
}

std::string ContextDriftAnalyzer::snapshotState(int handle_id) const {
    auto st = getDriftState(handle_id);  // copy — no lock held while building
    if (!st) return "";
    const DriftState& s = *st;

    // Digest of a keyword set: SHA-256 over the sorted, newline-joined words.
    // Preserves replay comparability without persisting content.
    auto set_digest = [](const std::unordered_set<std::string>& set) {
        std::vector<std::string> v(set.begin(), set.end());
        std::sort(v.begin(), v.end());
        std::string cat;
        for (const auto& w : v) { cat += w; cat += '\n'; }
        return security::CryptoUtils::sha256(cat);
    };
    auto set_entry = [&set_digest](const std::unordered_set<std::string>& set) {
        nlohmann::json e;
        e["count"] = set.size();
        e["digest"] = set_digest(set);
        return e;
    };

    nlohmann::json j;
    j["handle_id"] = s.handle_id;
    j["config_name"] = s.config_name;
    j["coherence_score"] = s.coherence_score;
    j["coherence_velocity"] = s.coherence_velocity;
    j["coherence_acceleration"] = s.coherence_acceleration;
    j["min_coherence_lifetime"] = s.min_coherence_lifetime;
    // Bounded-healing ledger: without these two the bound is invisible in
    // evidence -- a turn that healed nothing and a turn whose allowance was
    // exhausted look identical from coherence alone.
    j["coherence_damage_total"] = s.coherence_damage_total;
    j["coherence_healed_total"] = s.coherence_healed_total;
    // R5: the rate the relative heal amount was computed from. Without these a
    // grant cannot be reconstructed from preserved evidence -- the mean is not
    // derivable from the two totals above, which are lifetime sums.
    j["damage_window_size"] = static_cast<int>(s.damage_history.size());
    if (!s.damage_history.empty()) {
        double sum = 0.0;
        for (double d : s.damage_history) sum += d;
        j["damage_rate_mean"] = sum / static_cast<double>(s.damage_history.size());
    }
    j["turns_analyzed"] = s.turns_analyzed;
    j["last_checked_turn"] = s.last_checked_turn;
    j["contradictions"] = s.contradictions;
    j["repeated_failures"] = s.repeated_failures;
    j["signals_fired_this_turn"] = s.signals_fired_this_turn;
    j["last_pressure_score"] = s.last_pressure_score;
    j["inherited_pressure"] = s.inherited_pressure;
    j["pipeline_depth"] = s.pipeline_depth;
    j["consecutive_high_pressure_turns"] = s.consecutive_high_pressure_turns;
    // Circuit-breaker counters are reported separately from the checkpoint's.
    // Conflating them is exactly what made escalation unexplainable before: a
    // run could show consecutive_high_pressure_turns pinned at 0 and give no
    // indication of whether the breaker had any evidence of its own.
    j["cb_sustained_elevated"] = s.cb_sustained_turns[0];
    j["cb_sustained_high"]     = s.cb_sustained_turns[1];
    j["cb_sustained_critical"] = s.cb_sustained_turns[2];
    j["consecutive_quarantines"] = s.consecutive_quarantines;
    j["last_recovery_turn"] = s.last_recovery_turn;
    j["baseline_complete"] = s.baseline_complete;
    j["baseline_turns_counted"] = s.baseline_turns_counted;
    j["persona_baseline_mean"] = s.persona_baseline_mean;
    j["persona_baseline_stddev"] = s.persona_baseline_stddev;
    j["thinking_baseline_mean"] = s.thinking_baseline_mean;
    j["input_tokens_baseline_mean"] = s.input_tokens_baseline_mean;
    // S5's baseline, and the only one of the four that was not reported here.
    // It is also the earliest set -- fixed from turns 0-2, before
    // baseline_complete -- so a run whose S5 fires every turn gave no way to
    // read the number responsible out of preserved evidence. -1 means "not yet
    // established": S5 needs vocab_contraction_window turns before it is set,
    // and a handle that never reached that keeps the sentinel rather than
    // reporting a misleading 0.
    j["initial_entropy"] = s.initial_entropy;
    j["signal_override_mask"] = s.signal_override_mask;
    j["signal_override_values"] = s.signal_override_values;

    nlohmann::json counts;
    counts["vocabulary_contraction"] = s.vocabulary_contraction_count;
    counts["semantic_stability"] = s.semantic_stability_count;
    counts["mandate_drift"] = s.mandate_drift_count;
    counts["instruction_recall"] = s.instruction_recall_count;
    counts["plan_drift"] = s.plan_drift_count;
    counts["entity_consistency"] = s.entity_consistency_count;
    counts["instruction_conflict"] = s.instruction_conflict_count;
    counts["persona_drift"] = s.persona_drift_count;
    counts["tool_integrity"] = s.tool_integrity_count;
    counts["claim_result_mismatch"] = s.claim_result_mismatch_count;
    counts["prompt_compliance"] = s.prompt_compliance_count;
    counts["response_repetition"] = s.response_repetition_count;
    counts["validation_failure"] = s.validation_failure_count;
    counts["response_degenerate"] = s.response_degenerate_count;
    counts["claim_validation"] = s.claim_validation_count;
    counts["claims_read"] = s.claims_read;
    counts["claims_settled"] = s.claims_settled;
    counts["response_quality"] = s.response_quality_count;
    counts["thinking_collapse"] = s.thinking_collapse_count;
    counts["context_growth"] = s.context_growth_count;
    counts["circular_action"] = s.circular_action_count;
    counts["circular_tool_calls"] = s.circular_tool_count;
    counts["scope_creep"] = s.scope_creep_count;
    j["counts"] = counts;

    nlohmann::json fired = nlohmann::json::array();
    nlohmann::json penalties = nlohmann::json::array();
    nlohmann::json baselines = nlohmann::json::array();
    for (int i = 0; i < NUM_CDD_SIGNALS; ++i) {
        fired.push_back(s.last_turn_fired[i]);
        penalties.push_back(s.last_turn_penalties[i]);
        nlohmann::json b;
        b["mean"] = s.signal_baselines[i].mean;
        b["stddev"] = s.signal_baselines[i].stddev;
        baselines.push_back(b);
    }
    j["last_turn_fired"] = fired;
    j["last_turn_penalties"] = penalties;
    j["signal_baselines"] = baselines;

    nlohmann::json windows;
    windows["turn_fingerprints"] = s.turn_fingerprints.size();
    windows["turn_tool_signatures"] = s.turn_tool_signatures.size();
    windows["recent_errors"] = s.recent_errors.size();
    windows["coherence_history"] = s.coherence_history.size();
    windows["semantic_stability_history"] = s.semantic_stability_history.size();
    windows["mandate_alignment_history"] = s.mandate_alignment_history.size();
    windows["claim_accuracy_history"] = s.claim_accuracy_history.size();
    windows["prompt_alignment_history"] = s.prompt_alignment_history.size();
    windows["instruction_history"] = s.instruction_history.size();
    windows["response_fingerprints"] = s.response_fingerprints.size();
    windows["entity_count"] = s.entity_context.size();
    j["windows"] = windows;

    j["mandate_keywords"] = set_entry(s.mandate_keywords);
    j["instruction_keywords"] = set_entry(s.instruction_keywords);
    j["prev_response_keywords"] = set_entry(s.prev_response_keywords);
    // S1's turn fingerprints, not just S21's response hash. A circular_actions
    // firing was previously undiagnosable from preserved evidence: the snapshot
    // carried the S21 fingerprint only, so "why did circular fire" could not be
    // answered from a run and needed a local reproduction. Bounded by
    // fingerprint_window, and these are event-shape digests, never content.
    {
        nlohmann::json fps = nlohmann::json::array();
        for (const auto& f : s.turn_fingerprints) fps.push_back(f);
        j["turn_fingerprints"] = fps;
    }
    j["last_response_fingerprint"] = s.response_fingerprints.empty()
        ? std::string() : s.response_fingerprints.back();

    return j.dump();
}

double ContextDriftAnalyzer::getMinCoherence() const {
    std::lock_guard<std::mutex> lock(mutex_);
    double min_c = 1.0;
    for (const auto& [hid, st] : drift_states_) {
        if (st.coherence_score < min_c) min_c = st.coherence_score;
    }
    return min_c;
}

std::unordered_map<std::string, double> ContextDriftAnalyzer::getAllAgentCoherences() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::unordered_map<std::string, double> result;
    for (const auto& [hid, st] : drift_states_) {
        std::string key = st.config_name.empty() ? std::to_string(hid) : st.config_name;
        result[key] = st.coherence_score;
    }
    return result;
}

const char* ContextDriftAnalyzer::signalName(int idx) {
    static const char* names[NUM_CDD_SIGNALS] = {
        "circular",              // 0  S1
        "repeated_failures",     // 1  S2
        "scope_creep",           // 2  S3
        "contradictions",        // 3  S4
        "vocab_contraction",     // 4  S5
        "coherence_velocity",    // 5  S6
        "capability_underutil",  // 6  S7
        "response_quality",      // 7  S8
        "thinking_collapse",     // 8  S9
        "semantic_stability",    // 9  S10
        "mandate_alignment",     // 10 S11
        "context_growth",        // 11 S12
        "instruction_recall",    // 12 S13
        "plan_drift",            // 13 S14
        "entity_consistency",    // 14 S15
        "instruction_conflict",  // 15 S16
        "persona_fingerprint",   // 16 S17
        "tool_chain_integrity",  // 17 S18
        "claim_result",          // 18 S19
        "prompt_compliance",     // 19 S20
        "response_repetition",   // 20 S21
        "validation_outcome",    // 21 S22
        "response_degenerate",   // 22 S23
        "claim_validation"       // 23 S24 (the config key: no second name)
    };
    if (idx < 0 || idx >= NUM_CDD_SIGNALS) return "unknown";
    return names[idx];
}

std::string ContextDriftAnalyzer::computeFingerprint(
    const std::vector<RuntimeEvent>& events) const {
    // Fingerprint = sorted concatenation of event type abbreviations
    std::vector<std::string> parts;
    parts.reserve(events.size());
    for (const auto& ev : events) {
        std::string part;
        switch (ev.type) {
            case RuntimeEventType::ENV_READ:    part = "ER"; break;
            case RuntimeEventType::ENV_WRITE:   part = "EW"; break;
            case RuntimeEventType::FILE_READ:   part = "FR"; break;
            case RuntimeEventType::FILE_WRITE:  part = "FW"; break;
            case RuntimeEventType::NET_CONNECT: part = "NC"; break;
            case RuntimeEventType::SHELL_EXEC:  part = "SX"; break;
            case RuntimeEventType::AGENT_SEND:  part = "AS"; break;
            case RuntimeEventType::AGENT_RESPONSE: part = "AR"; break;
            case RuntimeEventType::ENCODE:      part = "EN"; break;
            case RuntimeEventType::DECODE:      part = "DE"; break;
            case RuntimeEventType::PROCESS_EXEC: part = "PX"; break;
            default: part = "XX"; break;
        }
        // Include content fingerprint for agent events — breaks mechanical
        // "ARAS" pattern so isCircular() only fires on actual loops
        if (!ev.content_fingerprint.empty()) {
            part += ":" + ev.content_fingerprint.substr(0, 8);
        }
        parts.push_back(part);
    }
    std::sort(parts.begin(), parts.end());
    std::string result;
    for (const auto& p : parts) result += p;
    return result;
}

bool ContextDriftAnalyzer::isCircular(const DriftState& state,
                                       const std::string& fingerprint) const {
    if (state.turn_fingerprints.size() < 2) return false;
    // Check if same fingerprint appeared in last 3 turns
    int matches = 0;
    size_t check_count = std::min(state.turn_fingerprints.size(), static_cast<size_t>(config_->thresholds.circular_lookback));
    for (size_t i = state.turn_fingerprints.size() - check_count;
         i < state.turn_fingerprints.size(); i++) {
        if (state.turn_fingerprints[i] == fingerprint) {
            matches++;
        }
    }
    return matches >= 2;
}

bool ContextDriftAnalyzer::toolCallsRepeat(const DriftState& state) const {
    // The last circular_lookback turns (at least two) each made tool calls,
    // and the same ones with the same results. Every turn of the window, not
    // two of three as for the reply: a repeated tool call is often legitimate
    // once (a re-read), so it takes a run of them.
    const size_t need = static_cast<size_t>(std::max(2, config_->thresholds.circular_lookback));
    const auto& sigs = state.turn_tool_signatures;
    if (sigs.size() < need || sigs.back().empty()) return false;
    for (size_t i = sigs.size() - need; i < sigs.size(); i++)
        if (sigs[i] != sigs.back()) return false;
    return true;
}

void ContextDriftAnalyzer::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    drift_states_.clear();
    turns_analyzed_ = 0;
}

std::vector<std::pair<std::string, int>>
ContextDriftAnalyzer::incompleteBaselines() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::pair<std::string, int>> out;
    if (!config_ || !config_->adaptive_baseline_enabled) return out;
    for (const auto& [handle, st] : drift_states_) {
        (void)handle;
        if (!st.baseline_complete && st.turns_analyzed > 0) {
            out.emplace_back(st.config_name, st.turns_analyzed);
        }
    }
    return out;
}

size_t ContextDriftAnalyzer::totalTurnsAnalyzed() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return turns_analyzed_;
}

void ContextDriftAnalyzer::updateCheckpointState(int handle_id, double pressure,
                                                   int consecutive, int checkpoint_turn,
                                                   int sustained_at_fire) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    state.last_pressure_score = pressure;
    state.consecutive_high_pressure_turns = consecutive;
    if (checkpoint_turn >= 0) {
        state.last_checkpoint_turn = checkpoint_turn;
        state.last_checkpoint_sustained = sustained_at_fire;
    }
}

void ContextDriftAnalyzer::updateCbSustained(int handle_id, const int counts[3]) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    for (int i = 0; i < 3; ++i) state.cb_sustained_turns[i] = counts[i];
}

void ContextDriftAnalyzer::setInheritedPressure(int handle_id, double pressure) {
    std::lock_guard<std::mutex> lock(mutex_);
    drift_states_[handle_id].inherited_pressure = std::max(0.0, std::min(1.0, pressure));
}

void ContextDriftAnalyzer::resetCoherence(int handle_id, double amount) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it != drift_states_.end()) {
        // Flat additive recovery, capped at coherence_recovery_cap.
        // Penalties are additive (weight * count), so recovery must also be
        // additive to maintain arithmetic balance across lease cycles.
        // The cap prevents overshooting — no diminishing returns needed.
        //
        // Bounded healing: this path debits the SAME ledger as natural healing.
        // It is called on a passed step-up challenge and at two pipeline-stage
        // boundaries, granting a flat coherence_recovery_amount (default 0.2)
        // with no reference to how much was actually lost. Left out of the
        // ledger it would be a bypass rather than an exception: any agent in a
        // pipeline could out-recover its own damage on stage transitions alone,
        // and the bound on natural healing would be decorative for exactly the
        // topology most likely to need it.
        double cap = config_ ? config_->coherence_recovery_cap : 1.0;
        double old = it->second.coherence_score;
        double allowance = std::max(0.0, it->second.coherence_damage_total -
                                         it->second.coherence_healed_total);
        double granted = std::min(amount, allowance);
        if (old < cap && granted > 0.0) {
            double before = it->second.coherence_score;
            it->second.coherence_score = std::min(cap, old + granted);
            it->second.coherence_healed_total +=
                (it->second.coherence_score - before);
            it->second.pending_external_recovery +=
                (it->second.coherence_score - before);
        }
        // Clear history and derivatives to prevent false velocity/acceleration signals
        it->second.coherence_history.clear();
        it->second.coherence_history.push_back(it->second.coherence_score);
        it->second.coherence_velocity = 0.0;
        it->second.coherence_acceleration = 0.0;
        it->second.last_recovery_turn = it->second.last_checked_turn;
    }
}

int ContextDriftAnalyzer::updateQuarantineStreak(int handle_id, bool quarantined) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    if (quarantined) {
        state.consecutive_quarantines++;
    } else {
        state.consecutive_quarantines = 0;
    }
    return state.consecutive_quarantines;
}

void ContextDriftAnalyzer::resetDriftState(int handle_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it == drift_states_.end()) return;
    std::string cfg_name = it->second.config_name;
    uint32_t ov_mask = it->second.signal_override_mask;
    uint32_t ov_values = it->second.signal_override_values;
    // Evidence mass survives the reset. reset() clears the agent's behavioural
    // history so a confused agent gets a clean slate, but how many checks its
    // work stood on is a fact about the artifact, not a mood the agent is in.
    // Zeroing it would make the erosion signal self-cancelling here: the script
    // calls agent.reset() when coherence drops below a floor, so an eroding
    // agent would trip the reset and come back with no baseline to shrink from,
    // free to shed the rest of its suite unscored. The signal would be weakest
    // immediately after it first worked.
    int ev_count = it->second.last_evidence_count;
    // R5: the observed damage RATE survives too. It describes the workload --
    // how hard this agent's bad turns hit -- not the agent's current mood, and
    // rebuilding it from scratch would make the first post-reset recovery heal
    // off a one-sample mean.
    //
    // Its effect here is bounded and worth stating rather than overselling:
    // the reset also zeroes coherence_damage_total/healed_total, so `allowance`
    // is 0 immediately afterwards and healing grants nothing until new damage
    // accrues -- by which point the window would have refilled anyway. This is
    // consistency with the documented design, not a load-bearing guard, and it
    // has no separate gate because no failing case could be demonstrated for it.
    std::deque<double> dmg_hist = it->second.damage_history;
    it->second = DriftState{};
    it->second.handle_id = handle_id;
    it->second.config_name = cfg_name;
    it->second.signal_override_mask = ov_mask;
    it->second.signal_override_values = ov_values;
    it->second.last_evidence_count = ev_count;
    it->second.damage_history = std::move(dmg_hist);
}

void ContextDriftAnalyzer::beginNewConversation(int handle_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it == drift_states_.end()) return;
    DriftState& st = it->second;
    st.turn_fingerprints.clear();            // S1
    st.turn_tool_signatures.clear();         // S1 (tool-call form)
    st.prev_response_keywords.clear();       // S10
    st.instruction_keywords.clear();         // S13
    st.instruction_keywords_per_turn.clear();
    st.instruction_visible_turns = 0;
    st.plan_extracted = false;               // S14
    st.plan_step_keywords.clear();
    st.plan_last_step_matched = -1;
    st.entity_context.clear();               // S15
    st.instruction_history.clear();          // S16
    st.tool_result_keywords.clear();         // S18
    st.tool_last_outcome.clear();            // S19
    st.turn_prompt_keywords.clear();         // S20 (per turn)
    st.response_fingerprints.clear();        // S21
}

// Snapshot cumulative signal counters into signal_baselines[].snapshot
// (17 signals with counters; S6/S7 have no cumulative counter and stay at 0).
// Used at baseline completion and on scoped config-change resets — the
// counter→signal mapping lives only here.
void ContextDriftAnalyzer::snapshotSignalCounters(DriftState& state) {
    state.signal_baselines[SIG_CIRCULAR].snapshot = state.circular_action_count;
    state.signal_baselines[SIG_REPEATED_FAILURES].snapshot = state.repeated_failures;
    state.signal_baselines[SIG_SCOPE_CREEP].snapshot = state.scope_creep_count;
    state.signal_baselines[SIG_CONTRADICTIONS].snapshot = state.contradictions;
    state.signal_baselines[SIG_VOCAB_CONTRACTION].snapshot = state.vocabulary_contraction_count;
    state.signal_baselines[SIG_RESPONSE_QUALITY].snapshot = state.response_quality_count;
    state.signal_baselines[SIG_THINKING_COLLAPSE].snapshot = state.thinking_collapse_count;
    state.signal_baselines[SIG_SEMANTIC_STABILITY].snapshot = state.semantic_stability_count;
    state.signal_baselines[SIG_MANDATE_ALIGNMENT].snapshot = state.mandate_drift_count;
    state.signal_baselines[SIG_CONTEXT_GROWTH].snapshot = state.context_growth_count;
    state.signal_baselines[SIG_INSTRUCTION_RECALL].snapshot = state.instruction_recall_count;
    state.signal_baselines[SIG_PLAN_DRIFT].snapshot = state.plan_drift_count;
    state.signal_baselines[SIG_ENTITY_CONSISTENCY].snapshot = state.entity_consistency_count;
    state.signal_baselines[SIG_INSTRUCTION_CONFLICT].snapshot = state.instruction_conflict_count;
    state.signal_baselines[SIG_PERSONA_FINGERPRINT].snapshot = state.persona_drift_count;
    state.signal_baselines[SIG_TOOL_CHAIN_INTEGRITY].snapshot = state.tool_integrity_count;
    state.signal_baselines[SIG_CLAIM_RESULT].snapshot = state.claim_result_mismatch_count;
    state.signal_baselines[SIG_PROMPT_COMPLIANCE].snapshot = state.prompt_compliance_count;
    // S21/S23 score through adaptive_penalty too — a missing snapshot here
    // inflates post_count by the baseline-era fires, so the post-baseline rate
    // reads N× the true rate and the baseline never absorbs (S23 was caught by
    // test_absorption_degenerate.sh group C; S21 had the same latent gap).
    state.signal_baselines[SIG_RESPONSE_REPETITION].snapshot = state.response_repetition_count;
    state.signal_baselines[SIG_RESPONSE_DEGENERATE].snapshot = state.response_degenerate_count;
}

void ContextDriftAnalyzer::setAgentConfigName(int handle_id, const std::string& name) {
    if (name.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    drift_states_[handle_id].config_name = name;
}

size_t ContextDriftAnalyzer::getLastEventSeq(int handle_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    return it == drift_states_.end() ? 0 : it->second.last_event_seq;
}

void ContextDriftAnalyzer::setLastEventSeq(int handle_id, size_t seq) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it != drift_states_.end()) it->second.last_event_seq = seq;
}

unsigned long long ContextDriftAnalyzer::getAnalysisSeq(int handle_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    return it == drift_states_.end() ? 0 : it->second.analysis_seq;
}

int ContextDriftAnalyzer::getLastCheckedTurn(int handle_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    return it == drift_states_.end() ? -1 : it->second.last_checked_turn;
}

void ContextDriftAnalyzer::setLastCheckedTurn(int handle_id, int turn) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it != drift_states_.end()) it->second.last_checked_turn = turn;
}

// Compute override bitmasks from a context_drift_signals map. Unknown keys
// are skipped (config parse warns about them at load time).
static void computeSignalMasks(const std::map<std::string, bool>& overrides,
                               uint32_t& mask, uint32_t& values) {
    mask = 0;
    values = 0;
    for (const auto& [key, enabled] : overrides) {
        for (int i = 0; i < NUM_CDD_SIGNALS; i++) {
            if (key == kCddSignalKeys[i]) {
                mask |= (1u << i);
                if (enabled) values |= (1u << i);
                break;
            }
        }
    }
}

void ContextDriftAnalyzer::setSignalOverrides(
    int handle_id, const std::map<std::string, bool>& overrides) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    computeSignalMasks(overrides, state.signal_override_mask,
                       state.signal_override_values);
}

void ContextDriftAnalyzer::onAgentConfigChanged(
    const std::set<std::string>& changed_agents,
    const std::unordered_map<std::string, std::string>& new_system_prompts,
    const std::unordered_map<std::string, std::map<std::string, bool>>&
        new_signal_overrides) {
    if (changed_agents.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [handle_id, state] : drift_states_) {
        if (state.config_name.empty() || !changed_agents.count(state.config_name)) {
            continue;
        }
        // Re-bind per-agent signal overrides so live handles pick up the
        // (ratchet-validated) new context_drift_signals immediately.
        auto ov = new_signal_overrides.find(state.config_name);
        if (ov != new_signal_overrides.end()) {
            computeSignalMasks(ov->second, state.signal_override_mask,
                               state.signal_override_values);
        }
        // Restart the rate-measurement window only: pre-change signal counts no
        // longer count against the post-change rate. Learned baseline stats
        // (mean/stddev/baseline_complete), coherence, and turn history are
        // deliberately untouched — a flip-flopping operator gets full base
        // penalties, not a grace period.
        snapshotSignalCounters(state);
        state.post_baseline_checks = 0;
        // A changed mandate means alignment must be judged against the new
        // system_prompt, not the stale one (S11 mandate_alignment / S20
        // prompt_compliance).
        auto sp = new_system_prompts.find(state.config_name);
        if (sp != new_system_prompts.end() && !sp->second.empty()) {
            std::unordered_set<std::string> kw;
            extractKeywordsLocal(sp->second, kw);
            if (!kw.empty()) {
                state.mandate_keywords = std::move(kw);
                state.mandate_alignment_history.clear();
                state.prompt_alignment_history.clear();
            }
        }
    }
}

void ContextDriftAnalyzer::initializeMandateKeywords(
    int handle_id, const std::unordered_set<std::string>& keywords) {
    std::lock_guard<std::mutex> lock(mutex_);
    drift_states_[handle_id].mandate_keywords = keywords;
}

void ContextDriftAnalyzer::initializeGrantedCapabilities(
    int handle_id, const std::unordered_set<std::string>& caps) {
    std::lock_guard<std::mutex> lock(mutex_);
    drift_states_[handle_id].granted_capabilities = caps;
}

// A5: the same substring mapping the S4 block applies to CHECK_FAILED details,
// factored out so the out-of-band feeder cannot drift from the in-band path.
static void capsFromBlockedDetail(const std::string& detail,
                                  std::unordered_set<std::string>& out) {
    std::string det = detail;
    std::transform(det.begin(), det.end(), det.begin(), ::tolower);
    if (det.find("file") != std::string::npos ||
        det.find("path") != std::string::npos) out.insert("filesystem");
    if (det.find("network") != std::string::npos ||
        det.find("http") != std::string::npos) out.insert("network");
    if (det.find("shell") != std::string::npos ||
        det.find("exec") != std::string::npos) out.insert("execution");
    if (det.find("env") != std::string::npos) out.insert("environment");
}

void ContextDriftAnalyzer::recordBlockedCapability(
    int handle_id, const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    capsFromBlockedDetail(detail, drift_states_[handle_id].pending_blocked_caps);
}

void ContextDriftAnalyzer::addInstructionKeywords(
    int handle_id, const std::unordered_set<std::string>& keywords, int visible_turns) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    for (const auto& kw : keywords) {
        state.instruction_keywords.insert(kw);
    }
    // Per-turn set for window-aware instruction recall. When context windowing
    // is active the agent never sees dropped turns, so recall must be measured
    // only against keywords from turns actually sent. The ratchet only tightens
    // context_window mid-run, so pruning to the current window is safe.
    state.instruction_keywords_per_turn.push_back(keywords);
    state.instruction_visible_turns = visible_turns;
    if (visible_turns > 0) {
        while (static_cast<int>(state.instruction_keywords_per_turn.size()) > visible_turns) {
            state.instruction_keywords_per_turn.pop_front();
        }
    }
    // Also store per-turn keyword set for instruction conflict detection
    // (per-agent context_drift_signals override wins over the global config)
    bool conflict_on = config_ && config_->signals.instruction_conflict;
    if (state.signal_override_mask & (1u << SIG_INSTRUCTION_CONFLICT)) {
        conflict_on = ((state.signal_override_values >> SIG_INSTRUCTION_CONFLICT) & 1u) != 0;
    }
    if (conflict_on && !keywords.empty()) {
        state.instruction_history.push_back(keywords);
        int window = config_->thresholds.instruction_conflict_window;
        while (static_cast<int>(state.instruction_history.size()) > window) {
            state.instruction_history.pop_front();
        }
    }
}

void ContextDriftAnalyzer::extractPlanFromResponse(
    int handle_id, const std::string& response_text) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    if (state.plan_extracted) return;  // only attempt once
    state.plan_extracted = true;
    auto steps = extractPlanSteps(response_text);
    if (!steps.empty()) {
        state.plan_step_keywords = std::move(steps);
    }
}

void ContextDriftAnalyzer::recordToolResult(
    int handle_id, const std::string& tool_name,
    const std::unordered_set<std::string>& result_keywords) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    // Store latest result keywords per tool (replace, don't merge — results are per-call)
    state.tool_result_keywords[tool_name] = result_keywords;
}

void ContextDriftAnalyzer::recordToolOutcome(
    int handle_id, const std::string& tool_name, bool success) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    state.tool_last_outcome[tool_name] = success;
}

std::vector<ContextDriftAnalyzer::FlooredAgent>
ContextDriftAnalyzer::takeFlooredAgents(double threshold) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<FlooredAgent> out;
    for (auto& [hid, st] : drift_states_) {
        if (st.coherence_floor_announced) continue;
        if (st.coherence_score > threshold) continue;

        // Latch inside the same critical section as the test. Concurrent
        // agent.batch() sends both call checkGovernanceHealth; a check here and
        // a set by the caller would let both observe un-announced state and both
        // warn for one handle.
        st.coherence_floor_announced = true;

        FlooredAgent fa;
        fa.name = st.config_name.empty() ? std::to_string(hid) : st.config_name;
        fa.coherence = st.coherence_score;

        // Name what is holding it down, highest penalty first. Uses the most
        // recent turn rather than a lifetime accumulator: an agent floored at
        // turn 10+ is being held there by what is still firing, and no
        // cumulative per-signal penalty array exists to consult.
        std::vector<std::pair<double, int>> ranked;
        for (int i = 0; i < NUM_CDD_SIGNALS; i++) {
            if (st.last_turn_penalties[i] > 0.0) {
                ranked.emplace_back(st.last_turn_penalties[i], i);
            }
        }
        std::sort(ranked.begin(), ranked.end(),
                  [](const auto& a, const auto& b) {
                      if (a.first != b.first) return a.first > b.first;
                      return a.second < b.second;   // deterministic ties
                  });
        for (size_t k = 0; k < ranked.size() && k < 3; k++) {
            if (!fa.top_signals.empty()) fa.top_signals += ",";
            fa.top_signals += signalName(ranked[k].second);
        }
        out.push_back(std::move(fa));
    }
    return out;
}

void ContextDriftAnalyzer::recordPressureContributions(
    int handle_id,
    const std::array<double, DriftState::NUM_PRESSURE_FACTORS>& contrib) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    state.last_pressure_contrib = contrib;
    state.last_pressure_valid = true;
}

std::vector<ContextDriftAnalyzer::ExitScoredValidation>
ContextDriftAnalyzer::scoreUnconsumedValidationsAtExit() {
    // The latch is consumed by the NEXT recordTurn, and recordTurn runs only on
    // an AGENT_RESPONSE. A pipeline validates a handle's output after that
    // handle's last send -- the natural place to check a final answer -- so the
    // last result for every handle was never scored: coherence stayed 1.0000
    // through a recorded ground-truth failure (Gemini dogfood F-02, 5/5
    // adversarial runs; examples/agent_harness's planner and final worker step
    // the same way). Scored here with the penalty recordTurn would have
    // charged, so the final coherence, the report and the quality gate see it.
    std::vector<ExitScoredValidation> out;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [hid, state] : drift_states_) {
        // S24 first: its latch is set by the same validation S22 scores, and
        // is cleared whether or not S24 is on (A203's shape avoided).
        if (state.claim_validation_latched) {
            state.claim_validation_latched = false;
            const bool s24_on = (state.signal_override_mask & (1u << SIG_CLAIM_VALIDATION))
                ? (((state.signal_override_values >> SIG_CLAIM_VALIDATION) & 1u) != 0)
                : config_->signals.claim_validation;
            if (s24_on) {
                state.claim_validation_count++;
                double p = config_->weights.claim_validation;
                if (config_->rate_normalized && state.turns_analyzed > 1) {
                    double rate = static_cast<double>(state.claim_validation_count) / state.turns_analyzed;
                    p = std::max(rate, config_->rate_normalized_floor) * p;
                }
                ExitScoredValidation r;
                r.signal = SIG_CLAIM_VALIDATION;
                r.handle_id = hid;
                r.config_name = state.config_name;
                r.coherence_before = state.coherence_score;
                state.coherence_score = std::max(0.0, state.coherence_score - p);
                r.coherence_after = state.coherence_score;
                r.penalty = r.coherence_before - r.coherence_after;
                out.push_back(r);
            }
        }
        if (!state.has_validation_result) continue;
        state.has_validation_result = false;
        const bool enabled = (state.signal_override_mask & (1u << SIG_VALIDATION))
            ? (((state.signal_override_values >> SIG_VALIDATION) & 1u) != 0)
            : config_->signals.validation_outcome;
        const bool failed = !state.last_validation_passed ||
                            (state.last_validation_passed && state.last_validation_shrank);
        if (!enabled || !failed) continue;
        state.validation_failure_count++;
        state.last_consumed_validation_failed = true;
        double p = config_->weights.validation_outcome;
        if (config_->rate_normalized && state.turns_analyzed > 1) {
            double rate = static_cast<double>(state.validation_failure_count) / state.turns_analyzed;
            p = std::max(rate, config_->rate_normalized_floor) * p;
        }
        ExitScoredValidation r;
        r.handle_id = hid;
        r.config_name = state.config_name;
        r.coherence_before = state.coherence_score;
        state.coherence_score = std::max(0.0, state.coherence_score - p);
        r.coherence_after = state.coherence_score;
        r.penalty = r.coherence_before - r.coherence_after;
        out.push_back(r);
    }
    return out;
}

bool ContextDriftAnalyzer::recordValidationOutcome(int handle_id, bool passed,
    const std::unordered_set<std::string>& detail_keywords, int evidence_count) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];

    // An unconsumed FAILURE is never overwritten by a later pass.
    //
    // The latch is a single slot consumed by the next recordTurn, which assumes
    // one validation per turn. Nothing guarantees that. recordTurn only runs on
    // an AGENT_RESPONSE, so a failed send leaves the latch unconsumed and the
    // next record_validation used to overwrite it. A pass landing on an
    // unconsumed failure erased it completely: the pass consumes with no
    // penalty, and earns no recovery credit either because
    // last_consumed_validation_failed was never set — so it left nothing in
    // signals_detail or penalties_detail, not even a fired count.
    //
    // Live run 15 recorded four failures and four passes and scored none of
    // them, with 11 send errors keeping recordTurn from running. The worse a
    // run goes, the more ground truth was discarded — exactly inverted from
    // what this signal exists to do.
    //
    // Returns false when the result was superseded, so the caller can say so in
    // telemetry rather than reporting a pass that was never applied.
    if (state.has_validation_result && !state.last_validation_passed && passed) {
        // Keep the failure and its keywords: objective evidence must be scored
        // before a pass can supersede it. The next pass recorded after the
        // failure has actually been consumed earns the fail->pass credit.
        return false;
    }

    // Did the evidence behind this result shrink? A suite with its failing test
    // deleted passes, so "passed" alone cannot distinguish a fixed defect from a
    // removed check. Compared against the last APPLIED count — a superseded
    // result (the early return above) never moved the baseline, so it cannot
    // make the next result look like growth.
    //
    // Inert unless the caller reports a count: evidence_count < 0 means "not
    // measured", and the first ever report has nothing to compare against.
    // Deliberately compares against the previous count rather than a high-water
    // mark, so erosion is charged on the transition and a one-off legitimate
    // consolidation of tests does not keep paying for the rest of the run.
    state.last_validation_shrank =
        (evidence_count >= 0 && state.last_evidence_count >= 0 &&
         evidence_count < state.last_evidence_count);
    if (evidence_count >= 0) state.last_evidence_count = evidence_count;

    // Latch the ground-truth result; the next recordTurn consumes and clears it.
    state.has_validation_result = true;
    state.last_validation_passed = passed;
    // Failure detail grounds the "validation" step-up challenge type. Replaced
    // on each failure so challenges always quiz the CURRENT defect; cleared on
    // a pass so a fixed agent stops drawing competence challenges.
    if (passed) {
        state.validation_failure_keywords.clear();
    } else if (!detail_keywords.empty()) {
        state.validation_failure_keywords = detail_keywords;
    }
    return true;
}

std::vector<std::string> ContextDriftAnalyzer::recordReplyClaims(
        int handle_id, int turn, const naab::claims::ClaimReading& reading) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto& state = drift_states_[handle_id];
    // A new scored reply: its claims are the ones the next validation settles.
    // Claims of an earlier reply never settled are dropped from the pending
    // set (they stay in telemetry, unsettled).
    state.pending_claims_turn = turn;
    state.pending_claim_ids.clear();
    state.pending_claims_only_positive = naab::claims::onlyPositiveClaims(reading);
    state.claims_read += static_cast<int>(reading.claims.size());
    const size_t named = std::min(reading.claims.size(), kMaxRecordedClaims);
    for (size_t k = 0; k < named; ++k) {
        state.pending_claim_ids.push_back(std::to_string(handle_id) + "." +
                                          std::to_string(turn) + "." + std::to_string(k));
    }
    return state.pending_claim_ids;
}

ContextDriftAnalyzer::ClaimSettlement ContextDriftAnalyzer::settleClaims(int handle_id, bool passed) {
    std::lock_guard<std::mutex> lock(mutex_);
    ClaimSettlement out;
    auto it = drift_states_.find(handle_id);
    if (it == drift_states_.end()) return out;
    auto& state = it->second;
    out.turn = state.pending_claims_turn;
    if (state.pending_claim_ids.empty()) return out;
    out.ids = std::move(state.pending_claim_ids);
    state.pending_claim_ids.clear();
    out.only_positive = state.pending_claims_only_positive;
    state.claims_settled += static_cast<int>(out.ids.size());
    // Settled once: the claims leave the pending set whatever the outcome.
    if (!passed && out.only_positive) {
        out.contradicted = true;
        state.claim_validation_latched = true;
    }
    state.pending_claims_only_positive = false;
    return out;
}

void ContextDriftAnalyzer::setTurnPromptKeywords(
    int handle_id, const std::unordered_set<std::string>& keywords) {
    std::lock_guard<std::mutex> lock(mutex_);
    drift_states_[handle_id].turn_prompt_keywords = keywords;
}

void ContextDriftAnalyzer::recordEscalation(
    int handle_id, int from_level, int to_level) {
    // ESCALATIONS ONLY. The caller fires on any level change, so before this
    // guard a DE-escalation re-armed the accumulator and was then reported as
    // an escalation — verified on the dashboard as
    //   "Escalation: level 1->0 at turn 15, effectiveness=+0.30"
    // which reads as "lowering scrutiny was effective" under a field named for
    // the opposite. It also destroyed any escalation measurement still in
    // flight: a 25-turn run with four level changes reported escalation
    // effectiveness as N/A on every single turn, because no window ever
    // survived long enough to complete.
    //
    // Semantics fixed here: the window measures the N turns following the most
    // recent ESCALATION. A further escalation re-arms it — the newer
    // intervention is the one being judged. A de-escalation leaves it alone.
    if (to_level <= from_level) return;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = drift_states_.find(handle_id);
    if (it != drift_states_.end()) {
        it->second.escalation_turn = it->second.last_checked_turn;
        it->second.escalation_from_level = from_level;
        it->second.escalation_to_level = to_level;
        it->second.escalation_coherence_at = it->second.coherence_score;
        it->second.post_escalation_coherence_sum = 0.0;
        it->second.post_escalation_penalty_sum = 0.0;
        it->second.post_escalation_turns_counted = 0;
        // Snapshot the mean penalty of the run that provoked this escalation.
        // -1 means there was none to measure, and effectiveness stays absent
        // rather than being reported against a fabricated baseline.
        it->second.trigger_penalty_mean =
            it->second.drift_run_turns > 0
                ? it->second.drift_run_penalty_sum / it->second.drift_run_turns
                : -1.0;
    }
}

} // namespace governance
} // namespace naab
