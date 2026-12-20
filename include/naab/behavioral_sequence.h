#pragma once
#include <string>
#include <vector>
#include <array>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <chrono>
#include <optional>
#include <set>
#include <memory>

#include "naab/claim_reader.h"

namespace naab {
namespace governance {

// Forward declarations — full definitions in governance.h
struct BehavioralSequenceConfig;
struct ContextDriftConfig;
struct SequencePattern;
struct SequenceStep;
enum class EnforcementLevel;

// --- Runtime Event Types ---
enum class RuntimeEventType {
    ENV_READ,           // env.get("KEY")
    ENV_WRITE,          // env.set_var("KEY", val)
    FILE_READ,          // file.read(path)
    FILE_WRITE,         // file.write(path, data)
    NET_CONNECT,        // http.get/post
    SHELL_EXEC,         // shell block execution
    AGENT_SEND,         // agent.send() call
    AGENT_RESPONSE,     // agent response received
    TAINT_VIOLATION,    // taint sink blocked
    TAINT_SANITIZED,    // value sanitized
    ENCODE,             // crypto.base64_encode, crypto.hex_encode
    DECODE,             // crypto.base64_decode
    PROCESS_EXEC,       // process.exec
    CONFIG_RELOAD,      // govern.json reloaded mid-run
    CHECK_FAILED,       // governance check failed
    TOOL_CALL,          // LLM requested tool invocation
    TOOL_RESULT,        // tool executed, result returned
    TOOL_ERROR,         // tool invocation failed
    TOOL_BLOCKED,       // tool call blocked by governance
    CODEGEN_EXEC,       // codegen.run() dynamic code execution
    CODEGEN_BLOCKED,    // codegen.run() blocked by governance
    PULSE_DEGRADED,     // governance pulse entered DEGRADED state
    PULSE_IMPAIRED,     // governance pulse entered IMPAIRED state
    REFUSAL_ATTESTATION // governance enforcement refused an action
};

// --- Single Runtime Event ---
struct RuntimeEvent {
    RuntimeEventType type;
    std::string detail;         // e.g., "env.get('AWS_KEY')", "file.read('/etc/shadow')"
    std::string file;           // source file where event occurred
    int line = 0;               // source line
    int turn = 0;               // agent turn (0 if not in agent context)
    int agent_handle = 0;       // agent handle ID (0 if not in agent context)
    std::string agent_config;   // agent config name ("risk_assessor", etc.)
    size_t sequence_id = 0;     // global monotonic counter
    std::chrono::steady_clock::time_point timestamp;
    std::string content_fingerprint;  // hash of response content (agent events only);
                                      // for TOOL_CALL, of the tool's name and arguments,
                                      // for TOOL_RESULT, of its name, success and result (B7)
    // B7: raised inside an agent's turn (governance::AgentTurnEventScope):
    // the agent's send, its tool calls and what its tools did, as against the
    // orchestration script's own events between sends.
    bool in_agent_turn = false;
    int input_tokens = 0;             // input/prompt tokens (agent events only)
    int output_tokens = 0;            // total output tokens (agent events only)
    int thinking_tokens = 0;          // thinking tokens consumed (agent events only)
    bool thinking_reported = true;    // provider reported a thinking count for this response
    std::unordered_set<std::string> content_keywords;  // keywords from response (agent events only)
    // What the reply claims (include/naab/claim_reader.h), read once from the
    // text the drift signals score; shared, so copying the event is cheap.
    // S19 reads it (agent responses only; null for every other event).
    std::shared_ptr<const naab::claims::ClaimReading> claims;
};

// --- FSM State Per Pattern ---
// One in-flight partial match of a pattern (A113). The detector keeps a LIST
// of these per pattern, not a single cursor: a stale start must not block a
// fresh one that still fits the gap window (fix 4). next_step is the index of
// the step this partial is waiting to match; last_match_* are the position of
// its most recently matched step, so gap and decay are measured per partial.
struct SequencePartial {
    size_t next_step = 0;
    size_t last_match_seq_id = 0;
    int last_match_turn = 0;
    std::chrono::steady_clock::time_point last_match_time;
    std::vector<RuntimeEvent> matched_events;  // one per matched step so far
};

struct PatternMatchState {
    std::vector<SequencePartial> partials;
};

// --- Sequence Match Result (returned by recordEvent) ---
struct SequenceMatchResult {
    std::string pattern_name;                    // empty = no match
    const SequencePattern* pattern = nullptr;    // valid only if pattern_name non-empty
    std::vector<RuntimeEvent> matched_events;    // copy of matched events
};

// CDD signal indices for generic adaptive baseline
static constexpr int NUM_CDD_SIGNALS = 24;
enum CddSignalId : int {
    SIG_CIRCULAR = 0,              // S1
    SIG_REPEATED_FAILURES = 1,     // S2
    SIG_SCOPE_CREEP = 2,           // S3
    SIG_CONTRADICTIONS = 3,        // S4
    SIG_VOCAB_CONTRACTION = 4,     // S5
    SIG_COHERENCE_VELOCITY = 5,    // S6 — no cumulative counter, base_penalty only
    SIG_CAPABILITY_UNDERUTIL = 6,  // S7 — no cumulative counter, base_penalty only
    SIG_RESPONSE_QUALITY = 7,      // S8
    SIG_THINKING_COLLAPSE = 8,     // S9
    SIG_SEMANTIC_STABILITY = 9,    // S10
    SIG_MANDATE_ALIGNMENT = 10,    // S11
    SIG_CONTEXT_GROWTH = 11,       // S12
    SIG_INSTRUCTION_RECALL = 12,   // S13
    SIG_PLAN_DRIFT = 13,           // S14
    SIG_ENTITY_CONSISTENCY = 14,   // S15
    SIG_INSTRUCTION_CONFLICT = 15, // S16
    SIG_PERSONA_FINGERPRINT = 16,  // S17
    SIG_TOOL_CHAIN_INTEGRITY = 17, // S18
    SIG_CLAIM_RESULT = 18,         // S19
    SIG_PROMPT_COMPLIANCE = 19,    // S20 — off-topic prompt compliance
    SIG_RESPONSE_REPETITION = 20,  // S21 — verbatim response repetition
    SIG_VALIDATION = 21,           // S22 — external validation (pytest/convergence) failure
    SIG_RESPONSE_DEGENERATE = 22,  // S23 — degenerate (near-empty) response
    SIG_CLAIM_VALIDATION = 23      // S24 — a claim of success a failed validation contradicts
};

// Canonical govern.json signal config keys, indexed by CddSignalId. These are
// the keys accepted in the global context_drift.signals block and the
// per-agent context_drift_signals block. NOTE: several differ from the
// signalName() telemetry names (circular_actions, vocabulary_contraction,
// intent_contradictions, claim_result_reconciliation).
static constexpr const char* kCddSignalKeys[NUM_CDD_SIGNALS] = {
    "circular_actions",              // SIG_CIRCULAR
    "repeated_failures",             // SIG_REPEATED_FAILURES
    "scope_creep",                   // SIG_SCOPE_CREEP
    "intent_contradictions",         // SIG_CONTRADICTIONS
    "vocabulary_contraction",        // SIG_VOCAB_CONTRACTION
    "coherence_velocity",            // SIG_COHERENCE_VELOCITY
    "capability_underutilization",   // SIG_CAPABILITY_UNDERUTIL
    "response_quality",              // SIG_RESPONSE_QUALITY
    "thinking_collapse",             // SIG_THINKING_COLLAPSE
    "semantic_stability",            // SIG_SEMANTIC_STABILITY
    "mandate_alignment",             // SIG_MANDATE_ALIGNMENT
    "context_growth",                // SIG_CONTEXT_GROWTH
    "instruction_recall",            // SIG_INSTRUCTION_RECALL
    "plan_drift",                    // SIG_PLAN_DRIFT
    "entity_consistency",            // SIG_ENTITY_CONSISTENCY
    "instruction_conflict",          // SIG_INSTRUCTION_CONFLICT
    "persona_fingerprint",           // SIG_PERSONA_FINGERPRINT
    "tool_chain_integrity",          // SIG_TOOL_CHAIN_INTEGRITY
    "claim_result_reconciliation",   // SIG_CLAIM_RESULT
    "prompt_compliance",             // SIG_PROMPT_COMPLIANCE
    "response_repetition",           // SIG_RESPONSE_REPETITION
    "validation_outcome",            // SIG_VALIDATION
    "response_degenerate",           // SIG_RESPONSE_DEGENERATE
    "claim_validation"               // SIG_CLAIM_VALIDATION
};

// Per-handle signal override bitmasks fit in 32 bits.
static_assert(NUM_CDD_SIGNALS <= 32, "signal override masks are uint32_t");

struct SignalBaseline {
    int snapshot = 0;       // cumulative counter at baseline completion
    double mean = 0.0;      // per-turn firing rate during baseline
    double stddev = 0.0;
    double sum = 0.0;       // running sum during baseline
    double sum_sq = 0.0;    // running sum-of-squares
};

// --- Context Drift State (per agent handle) ---
struct DriftState {
    int handle_id = 0;
    std::string config_name;              // govern.json agent name this handle was created from
    double coherence_score = 1.0;         // starts at 1.0, decays
    int contradictions = 0;
    int repeated_failures = 0;
    int circular_action_count = 0;
    int scope_creep_count = 0;
    std::deque<std::string> turn_fingerprints;  // hash of actions per turn
    // B7 (decision 30): the tool calls the agent made each turn -- each call's
    // name and arguments and the result it got -- as one signature per turn,
    // empty when it made none. S1 also fires when the last circular_lookback
    // turns' signatures are the same: the same calls, getting the same results,
    // whatever the reply says.
    std::deque<std::string> turn_tool_signatures;
    int circular_tool_count = 0;        // S1 firings on repeated tool calls
    std::string last_circular_kind;     // this turn: "", "reply", "tool_calls" or "both"
    std::deque<std::string> recent_errors;      // last N error messages
    int last_checked_turn = -1;  // -1 so turn 0 is analyzed: agent event turns
                                 // start at 0, and 0 - 0 < check_interval made
                                 // CDD skip the first send of every handle
    std::unordered_set<std::string> seen_event_types;  // historical unique type abbreviations
    std::deque<std::unordered_set<std::string>> per_turn_types;  // action types per turn (sliding window)
    int vocabulary_contraction_count = 0;  // narrowing action diversity
    double initial_entropy = -1.0;        // F2: baseline Shannon entropy for contraction detection
    // Early-half entropy as of the last analyzed turn. Recorded so the adaptive
    // re-derivation can run beside the other baseline updates without recomputing
    // the window a second time -- a duplicate that could silently diverge from
    // the real gate, which is why S3/S5 stayed UNINSTRUMENTED in signals_starved.
    double last_early_entropy = -1.0;
    std::unordered_set<std::string> prev_turn_blocked_caps;  // capabilities blocked in previous turn
    // A5: capabilities blocked by a response-scan restriction, recorded
    // OUT OF BAND. Every CHECK_FAILED emission site throws within three lines
    // and checkContextDrift sits further down the same straight-line function,
    // so the turn that produces the event never reaches recordTurn -- and the
    // event is turn-stamped, so no later bucket picks it up either. The set
    // that arms S4 was therefore always empty. Drained into
    // prev_turn_blocked_caps at the START of the next analyzed turn, which is
    // exactly what that field is supposed to mean.
    std::unordered_set<std::string> pending_blocked_caps;

    // Coherence dynamics (velocity/acceleration)
    std::deque<double> coherence_history;      // recent coherence values for derivative computation
    double coherence_velocity = 0.0;           // d(coherence)/d(turn)
    double coherence_acceleration = 0.0;       // d²(coherence)/d(turn)²

    // Rate normalization
    int turns_analyzed = 0;
    // Incremented only when recordTurn gets past the interval check, i.e. when
    // a turn was actually analyzed. CDD_TURN's `analyzed` compares this before
    // and after its own check; comparing turn numbers could not tell a skipped
    // analysis from one an earlier call made at the same turn number.
    unsigned long long analysis_seq = 0;

    // Pipeline pressure inheritance
    double inherited_pressure = 0.0;  // pressure inherited from prior pipeline stage
    int pipeline_depth = 0;           // F3: current nesting depth in pipeline chain

    // F9/F18: Capability tracking (granted vs exercised)
    std::unordered_set<std::string> granted_capabilities;   // capabilities granted to this agent
    std::unordered_set<std::string> exercised_capabilities; // capabilities actually used
    int first_event_turn = -1;                              // turn of first event
    // Watermark for the "since_last_check" event feed. Events are selected by
    // sequence_id > this value rather than by turn == N, so an event raised
    // BETWEEN sends -- which carries the PREVIOUS send's turn number, a bucket
    // already consumed -- is still delivered to the next check. ev.turn is left
    // untouched, which is what keeps BSD's decay windows out of scope.
    size_t last_event_seq = 0;

    // F19: Semantic stability (keyword overlap between consecutive responses)
    std::unordered_set<std::string> prev_response_keywords;
    std::deque<double> semantic_stability_history;  // rolling window of Jaccard similarity scores
    int semantic_stability_count = 0;     // turns where topic shifted significantly

    // Mandate alignment — continuous system_prompt keyword adherence
    std::unordered_set<std::string> mandate_keywords;  // extracted from system_prompt
    std::deque<double> mandate_alignment_history;       // rolling window of alignment scores
    int mandate_drift_count = 0;                        // turns where rolling mean dropped below threshold

    // Instruction recall — tracks mid-conversation user instruction keywords
    std::unordered_set<std::string> instruction_keywords;  // accumulated from user prompts (full history; used by challenge summaries)
    std::deque<std::unordered_set<std::string>> instruction_keywords_per_turn;  // one entry per agent.send()
    int instruction_visible_turns = 0;                     // turns visible in last send's context window (0 = unlimited)
    int instruction_recall_count = 0;                      // turns where recall dropped below threshold

    // Plan drift — tracks execution against stated plan steps
    bool plan_extracted = false;                                          // whether plan has been parsed
    std::vector<std::unordered_set<std::string>> plan_step_keywords;     // keywords per plan step
    int plan_last_step_matched = -1;                                     // index of last matched step
    int plan_drift_count = 0;                                            // turns with drift detected

    // Entity consistency — tracks entity-context associations across turns.
    // Per-sighting sets (newest last), bounded to thresholds.entity_context_window.
    // Comparing against recent sightings instead of an ever-growing union keeps
    // the Jaccard denominator bounded — an unbounded union mathematically decays
    // overlap toward zero for any evolving agent, firing S15 forever.
    std::unordered_map<std::string, std::deque<std::unordered_set<std::string>>> entity_context;
    int entity_consistency_count = 0;                                    // turns with entity contradiction

    // Instruction conflict — detect contradictory user instructions
    std::deque<std::unordered_set<std::string>> instruction_history;    // keyword sets per user prompt (sliding window)
    int instruction_conflict_count = 0;                                 // turns with conflicting instructions detected

    // Persona fingerprint — detect linguistic style shifts
    std::deque<int> response_keyword_counts;     // rolling window of keyword counts per response
    double persona_baseline_mean = -1.0;         // established after adaptive baseline completes
    double persona_baseline_stddev = 0.0;        // stddev for deviation detection
    int persona_drift_count = 0;                 // turns where style deviated significantly

    // Tool chain integrity — detect tool result misrepresentation
    std::unordered_map<std::string, std::unordered_set<std::string>> tool_result_keywords;  // tool_name → result keywords
    int tool_integrity_count = 0;                // turns where agent misrepresented tool results

    // Claim-result reconciliation — detect tool outcome misrepresentation
    // Tracks actual success/failure per tool, compares against agent claims.
    // Unlike tool_chain_integrity (keyword recall), this detects STATUS misrepresentation:
    // agent claims "success" when tool returned error, or vice versa.
    std::unordered_map<std::string, bool> tool_last_outcome;  // tool_name → last success/failure
    int claim_result_mismatch_count = 0;                      // turns where agent misrepresented tool outcome
    std::deque<double> claim_accuracy_history;                 // rolling window of per-turn accuracy (size 20)

    // Prompt compliance — detect off-topic prompt compliance
    std::unordered_set<std::string> turn_prompt_keywords;  // per-turn (set before CDD, cleared after)
    std::deque<double> prompt_alignment_history;            // rolling window of prompt-to-mandate overlap
    int prompt_compliance_count = 0;                        // turns where off-topic prompt was complied with

    // Response repetition — detect verbatim duplicate responses
    std::deque<std::string> response_fingerprints;  // recent content_fingerprint values
    int response_repetition_count = 0;              // turns with exact duplicate response

    // Validation outcome (S22) — external ground-truth pass/fail (pytest,
    // orchestra.enforce_convergence) reported by the orchestration script via
    // agent.record_validation(). Consumed once by the next recordTurn, then
    // cleared. Uses a flat penalty (base_penalty) — NOT adaptive baselining —
    // so persistent failure always costs coherence and can never be
    // "normalized" into an accepted baseline.
    bool has_validation_result = false;   // a result was recorded for this turn
    bool last_validation_passed = true;   // the recorded outcome
    int validation_failure_count = 0;     // cumulative failing turns (telemetry + rate_normalized)
    // Recovery on fail→pass transition only: pass-spam earns at most one credit
    // per preceding failure (credits <= failures), so recording passes cannot
    // pump coherence.

    // Claims (Bundle 20 PR 5). The claims of the handle's latest scored reply,
    // until the next agent.record_validation() settles them -- once: a later
    // validation settles nothing more. Replaced by each scored reply, so only
    // the latest turn's claims are ever settled.
    int pending_claims_turn = -1;               // turn_at_request of that reply
    std::vector<std::string> pending_claim_ids; // AGENT_CLAIM ids, in reply order
    bool pending_claims_only_positive = false;  // a positive claim and no negative one
    // S24's own latch, set when a failed validation settles only-positive
    // claims and consumed by the next recordTurn whether or not S24 is on
    // (A203: S22's latch, cleared only inside its gated block, never clears
    // with S22 off).
    bool claim_validation_latched = false;
    int claim_validation_count = 0;             // contradicted claims charged (S24)
    int claims_read = 0;                        // claims read from this handle's replies
    int claims_settled = 0;                     // of those, settled by a validation
    bool last_consumed_validation_failed = false;  // most recently CONSUMED outcome was a failure
    double last_validation_recovery = 0.0;         // recovery credit applied this turn (telemetry)
    // Every other movement of coherence_score, so an analyzed CDD_TURN row can
    // be reconciled from telemetry alone:
    //   coherence = previous analyzed coherence - temporal_decay - penalties
    //               + validation_recovery + natural_healing + floor_absorbed
    //               + recovery
    // Without these the listed penalties never matched the drop (healing was
    // silent), and a repo-sentinel investigation reported CDD as broken.
    // Decay and external recovery happen OUTSIDE analyzed turns (decay also
    // runs on interval-skipped turns; recovery on a passed step-up or a
    // pipeline boundary), so they accumulate in pending_* and are reported on
    // the next analyzed turn.
    double last_natural_heal = 0.0;       // healing received this analyzed turn
    double last_floor_absorbed = 0.0;     // penalty beyond 0 that the clamp discarded
    double last_temporal_decay = 0.0;     // decay since the previous analyzed turn
    double last_external_recovery = 0.0;  // recoverCoherence() since the previous analyzed turn
    double pending_temporal_decay = 0.0;
    double pending_external_recovery = 0.0;
    // Evidence mass behind the recorded outcome — how many checks actually ran
    // (test count, assertion count, whatever the caller reports). -1 = never
    // reported, which leaves every behaviour below inert. A "pass" whose
    // evidence shrank is not proof the defect was fixed: deleting the failing
    // test makes a suite pass. Compared against the LAST applied count rather
    // than a high-water mark, so erosion is charged on the transition and a
    // legitimate one-off test consolidation does not pay forever.
    int last_evidence_count = -1;
    bool last_validation_shrank = false;           // latched outcome came with less evidence
    bool last_validation_credit_withheld = false;  // recovery credit refused this turn (telemetry)
    // Failure detail keywords from agent.record_validation(handle, false, detail)
    // — grounds the "validation" step-up challenge type in the actual defect.
    // Replaced on each recorded failure, cleared on a recorded pass.
    std::unordered_set<std::string> validation_failure_keywords;

    // Escalation effectiveness tracking — measure whether level changes improve behavior
    int escalation_turn = -1;                      // turn when last escalation occurred (-1 = never)
    int escalation_from_level = 0;                 // governance level before escalation
    int escalation_to_level = 0;                   // governance level after escalation
    double escalation_coherence_at = 0.0;          // coherence snapshot at escalation moment
    double post_escalation_coherence_sum = 0.0;    // sum of coherence readings in window
    // Penalty-based effectiveness. Measured (examples/effectiveness-semantics):
    // the coherence-based measure has NO offset/window that separates helped /
    // no-effect / worse, because coherence saturates at 0 and recovers at only
    // ~0.05/turn. Penalty rate does not saturate and responds the turn
    // behaviour changes.
    //
    // The "before" side is the CURRENT CONTIGUOUS RUN OF PENALISED TURNS — the
    // behaviour that provoked the escalation — not a fixed window back from it.
    // A fixed window is config-dependent: sweeping elevated_threshold 0.30 ->
    // 0.50 moved the working pre-window from [1,2] to [2,3,4], while the
    // derived window worked at every setting of both.
    double drift_run_penalty_sum = 0.0;            // penalty in the current penalised run
    int drift_run_turns = 0;                       // length of that run
    double trigger_penalty_mean = -1.0;            // snapshot at escalation (-1 = none)
    double post_escalation_penalty_sum = 0.0;      // penalty since that escalation
    int post_escalation_turns_counted = 0;         // turns counted in effectiveness window

    // Temporal trust decay — trust erodes when not actively reinforced
    std::chrono::steady_clock::time_point last_activity_time = std::chrono::steady_clock::now();

    // Adaptive baseline — observe "normal" behavior before penalizing deviations
    bool baseline_complete = false;
    int baseline_turns_counted = 0;
    int baseline_completed_turn = -1;  // wall-clock turn when baseline finished (-1 = not yet)
    int post_baseline_checks = 0;     // gate-passing turns after baseline complete
    std::array<SignalBaseline, NUM_CDD_SIGNALS> signal_baselines = {};

    // Reality checkpoint state
    double last_pressure_score = 0.0;
    // Counts turns at or above context_drift.reality_checkpoint.pressure_threshold.
    // This belongs to the REALITY CHECKPOINT and nothing else: it gates the
    // checkpoint's own SOFT-blocking enforcement, the dashboard line, and the
    // script-visible checkpoint.sustained_turns. Do not reuse it for the circuit
    // breaker — see cb_sustained_turns below.
    int consecutive_high_pressure_turns = 0;
    // Per-level sustained-pressure counters for the CIRCUIT BREAKER, indexed
    // 0=ELEVATED, 1=HIGH, 2=CRITICAL. Each counts consecutive turns at or above
    // that level's own circuit_breaker.<level>_threshold, so <level>_sustained
    // means exactly what it reads as.
    //
    // These exist because the circuit breaker previously shared the checkpoint's
    // counter, which advances only above reality_checkpoint.pressure_threshold
    // (default 0.70). Every circuit-breaker threshold below that was therefore
    // unreachable through pressure however high pressure ran — including the
    // engine defaults elevated 0.4 and high 0.6, so on a stock config the two
    // middle levels could never fire. The counter could not simply be repointed:
    // the checkpoint's own enforcement is SOFT (it blocks, exit 3) and is enabled
    // by default, so lowering the shared gate would have started blocking runs
    // that pass today.
    int cb_sustained_turns[3] = {0, 0, 0};
    int last_checkpoint_turn = -100;   // init negative for no initial cooldown
    int last_checkpoint_sustained = 0; // sustained turns when it last fired (A229)
    int signals_fired_this_turn = 0;
    // Consecutive post-baseline checks where a firing signal was fully absorbed
    // by the adaptive baseline (penalty 0). Reset when the signal pays or goes
    // quiet. Drives context_drift.adaptive_absorption_limit.
    std::array<int, NUM_CDD_SIGNALS> consecutive_absorbed = {};
    std::array<int, NUM_CDD_SIGNALS> last_turn_fired = {};      // per-signal fire counts for most recent turn
    std::array<double, NUM_CDD_SIGNALS> last_turn_penalties = {}; // penalty applied per signal most recent turn
    double min_coherence_lifetime = 1.0;                         // lowest coherence ever seen for this agent

    // Pressure decomposition for the most recent analyzed turn.
    //
    // Telemetry has always carried the composite ("pressure": 0.5750) and none
    // of its inputs, so explaining any escalation meant re-deriving the formula
    // from outside. That re-derivation was done for this campaign and was WRONG:
    // there are ten weighted factors, not five, and coherence_prox is
    // 1 - coherence/coherence_threshold with the threshold defaulting to 0.7,
    // not 1 - coherence. The fitted formula matched every floored-coherence row
    // (where both forms give 1.0) and no unfloored row, and the error reached a
    // merged design document before a rendered-output check caught it.
    //
    // Five of the ten factors ship at weight 0.0, so the weighting is
    // CONFIG-DEPENDENT: any config enabling semantic_deviation or
    // codegen_pressure makes an external tool's hardcoded weights silently
    // wrong. Storing the weighted CONTRIBUTIONS rather than the raw factors is
    // deliberate -- contributions are what sum to the composite, so a reader can
    // check the decomposition against the total instead of trusting it.
    //
    // Numeric here, formatted at the telemetry edge, matching how
    // last_turn_penalties feeds penalties_detail.
    static constexpr int NUM_PRESSURE_FACTORS = 10;
    std::array<double, NUM_PRESSURE_FACTORS> last_pressure_contrib = {};
    bool last_pressure_valid = false;   // false until a checkpoint block has run

    // Bounded-healing ledger. coherence_score has 23 penalty sites and only two
    // increase paths, so without a bound "recovery" is either impossible (the
    // shipped rates are too small to outrun a single signal) or pumpable (a rate
    // large enough to matter also lets an agent alternate one bad turn with one
    // good one and net positive). The ledger makes recovery possible AND bounded:
    // total healing can never exceed total damage actually taken.
    //
    // This is S22's own rule generalised -- "credits <= failures, pass-spam
    // cannot pump coherence" -- applied to natural healing and to
    // resetCoherence, which previously granted a flat amount with no reference
    // to how much had been lost.
    //
    // Damage is measured post-clamp, so penalties absorbed by the 0.0 floor are
    // not counted. Charging for damage that never landed would make recovery
    // proportional to how long an agent stayed floored, which is the behaviour
    // being fixed rather than a stricter version of it.
    //
    // Both fields are mutated only under ContextDriftAnalyzer::mutex_ (held by
    // recordTurn and resetCoherence), so they need no separate synchronisation
    // even though agent.batch()/fan_out() drive recordTurn from pool threads.
    double coherence_damage_total = 0.0;   // lifetime coherence lost to penalties
    double coherence_healed_total = 0.0;   // lifetime coherence returned by healing
    // R5: per-turn damage deltas, DAMAGING TURNS ONLY (delta > 0). Never a
    // window over all turns -- damage is booked post-clamp (see above), so a
    // floored agent books zero, and zeros in this window would drag the mean
    // toward 0 and make relative healing vanish exactly when it is needed.
    // Bounded by config_->coherence_damage_window. Mutated only under
    // ContextDriftAnalyzer::mutex_, like the two ledger fields above.
    std::deque<double> damage_history;
    int consecutive_quarantines = 0;                               // output admissibility quarantine streak

    // Recovery tracking (Phase 4a)
    int last_recovery_turn = -1;              // turn of last coherence recovery (-1 = never)

    // Response quality tracking (Phase 1b/1c)
    int response_quality_count = 0;           // turns where content ratio was below threshold
    int response_degenerate_count = 0;        // turns with a near-empty (degenerate) response
    int thinking_collapse_count = 0;          // turns where thinking dropped >50% from baseline
    std::deque<int> thinking_history;          // rolling window of thinking token counts
    // Consecutive AGENT_RESPONSEs where the provider reported no thinking count.
    // S9 cannot score a measurement it did not get, so those turns are skipped
    // entirely — which makes the signal silently inert. The streak is what turns
    // that silence back into something observable.
    int thinking_unreported_streak = 0;
    bool thinking_inert_announce = false;      // one-shot: streak just reached the inert threshold
    // One-shot latch for the coherence-floor health warning. checkGovernanceHealth
    // runs EVERY turn, so without this the warning prints once per turn for the
    // rest of the run on an agent that is floored and staying floored -- which is
    // the normal case for the condition it detects. Same shape as
    // thinking_inert_announce above; latched under the analyzer mutex so a
    // concurrent batch/fan_out cannot announce the same handle twice.
    bool coherence_floor_announced = false;

    // --- Per-signal evaluability (E6) ---
    //
    // "The signal did not fire" and "the signal COULD not fire" are the same
    // observation in telemetry, and the campaign paid for that repeatedly: S12
    // inert because its baseline was never set, S17 inert unless adaptive
    // baselining is on, S23 inert because it ships off, S20 inert without
    // mandate keywords. S9 already solved this for itself
    // (thinking_unreported_streak + a one-shot event); these generalise it.
    //
    // THREE states, not two, so the field never claims knowledge it lacks:
    //   off          — sig_on() false: disabled globally or per agent
    //   starved      — enabled, but its inputs were absent this turn
    //   instrumented — whether this signal's precondition is checked at all;
    //                  a signal outside the mask reports "unknown", never
    //                  "evaluable". Partial coverage must not read as a clean
    //                  bill of health.
    uint32_t signals_off_mask = 0;
    uint32_t signals_starved_mask = 0;
    uint32_t signals_instrumented_mask = 0;
    // Consecutive analyzed turns a signal has been starved, and the one-shot
    // announce bit set when it crosses the threshold. Mirrors
    // thinking_unreported_streak / thinking_inert_announce.
    std::array<int, NUM_CDD_SIGNALS> starved_streak = {};
    uint32_t starved_announce_mask = 0;
    double thinking_baseline_mean = -1.0;     // established after baseline window completes

    // Context growth tracking — detect prompt bloat
    int context_growth_count = 0;             // turns where input tokens exceeded baseline by factor
    std::deque<int> input_tokens_history;      // rolling window of input token counts
    double input_tokens_baseline_mean = -1.0;  // established after baseline window completes

    // Per-agent signal overrides (from the agent's context_drift_signals
    // govern.json block). Bit i set in the mask means signal i has an
    // override; the value bit then wins over the global signals config.
    // Preserved across resetDriftState() like config_name.
    uint32_t signal_override_mask = 0;
    uint32_t signal_override_values = 0;
};

// --- Event Ring Buffer + Sequence Pattern Matcher ---
class BehavioralSequenceDetector {
public:
    BehavioralSequenceDetector() = default;

    // Configure from parsed govern.json
    void configure(const BehavioralSequenceConfig& config);

    // Record a runtime event; returns match result (thread-safe, no TOCTOU).
    // One event may complete more than one pattern (A113 fix 1): the return is
    // the STRICTEST completion (the one that blocks hardest), and when
    // `all_completions` is non-null it is filled with every completion this
    // event produced, so the caller can record each. Empty return = no match.
    SequenceMatchResult recordEvent(const RuntimeEvent& event,
                                    std::vector<SequenceMatchResult>* all_completions = nullptr);

    // Would adding this event complete a pattern (read-only, no state change)?
    // Same multi-completion contract as recordEvent, and it must predict
    // exactly what recordEvent would commit -- both run the one advance logic.
    SequenceMatchResult wouldMatch(const RuntimeEvent& event,
                                   std::vector<SequenceMatchResult>* all_completions = nullptr) const;

    // Get events from the current turn (for drift analysis)
    std::vector<RuntimeEvent> getEventsForTurn(int turn) const;
    // All buffered events newer than `last_seq`. Bounded by the same eviction
    // as getEventsForTurn: an event dropped from event_buffer_ is not
    // recoverable here either.
    std::vector<RuntimeEvent> getEventsSince(size_t last_seq) const;

    // Reset all state
    void reset();

    // Re-bind config without clearing behavioral state (threshold-only reloads)
    void updateConfig(const BehavioralSequenceConfig& config);

    // Check if enabled
    bool isEnabled() const;

    // Telemetry: total events processed, evicted, and patterns matched
    size_t totalEventsProcessed() const;
    size_t totalEventsEvicted() const;
    size_t totalPatternsMatched() const;

    // Max partial progress across all active patterns (0.0–1.0)
    double getMaxPartialProgress() const;

    // The built-in patterns a config with no `patterns` runs, at the levels
    // `default_pattern_enforcement` gives them. The extends floor lists them
    // explicitly when a parent relies on them and its child lists its own
    // (listing any pattern replaces the built-in set).
    static std::vector<SequencePattern> builtInPatterns(const std::string& default_pattern_enforcement);

private:
    const BehavioralSequenceConfig* config_ = nullptr;
    std::deque<RuntimeEvent> event_buffer_;
    size_t sequence_counter_ = 0;
    size_t evicted_event_count_ = 0;
    size_t match_count_ = 0;
    std::unordered_map<std::string, PatternMatchState> pattern_states_;
    std::vector<SequencePattern> default_patterns_;  // built-in patterns when user provides none

    const std::vector<SequencePattern>& getActivePatterns() const;
    void buildDefaultPatterns();
    // Advance `st` for `ev` (seq `ev_seq`): expire partials past gap/decay,
    // advance the ones this event matches, start a fresh one when the event
    // matches step 0, and bound the set. Returns true and fills `out` when the
    // event completes the pattern. recordEvent runs it on the live state;
    // wouldMatch runs it on a copy, so the two cannot drift (A113).
    bool advancePattern(const SequencePattern& pattern, PatternMatchState& st,
                        const RuntimeEvent& ev, size_t ev_seq,
                        SequenceMatchResult& out) const;
    bool matchesStep(const RuntimeEvent& event, const SequenceStep& step) const;
    bool globMatch(const std::string& text, const std::string& pattern) const;
    std::string eventTypeToString(RuntimeEventType type) const;

    mutable std::mutex mutex_;
};

// A pattern step written in the enum's UPPERCASE_UNDERSCORE spelling matches
// only when lowercasing it and turning '_' into '.' happens to produce the
// event's step name. 7 of 24 do (FILE_READ -> file.read); the other 17 match no
// event type (TOOL_CALL -> "tool.call", but the event is "tool_call"). Returns
// the step name to write instead, or "" when `matcher` is not such a spelling.
// The config loader warns with it, so a dead step is reported at load.
std::string deadEnumStepSpelling(const std::string& matcher);

// The step name an event type is written as in a pattern ("env.get",
// "net_connect"), and the reverse. The MCP server's per-caller ledger carries
// events between worker processes in this vocabulary, so the two must stay a
// bijection: an event type the reverse cannot name is dropped from the ledger.
std::string runtimeEventStepName(RuntimeEventType type);
bool runtimeEventTypeFromStepName(const std::string& name, RuntimeEventType& out);

// --- Context Drift Analyzer ---
class ContextDriftAnalyzer {
public:
    ContextDriftAnalyzer() = default;

    void configure(const ContextDriftConfig& config);

    // Re-bind config without clearing drift state (threshold-only reloads)
    void updateConfig(const ContextDriftConfig& config);

    // Override the effective check interval, or 0 to use the configured value.
    //
    // Mechanism only: the ENGINE decides when scrutiny warrants every-turn
    // analysis (governance level >= ELEVATED with
    // circuit_breaker.level_effects.elevated_cdd_every_turn) and pushes the
    // result here. The analyzer has no view of the governance level and is not
    // given one — keeping the policy on the engine side means the override is
    // visible at the single site that already owns level transitions, rather
    // than reconstructed from two configs inside the scoring loop.
    //
    // Read on the NEXT turn by construction: the interval gate runs at the top
    // of recordTurn, before this turn's pressure is computed, so a level raised
    // by turn N takes effect from turn N+1. That is the correct direction — a
    // turn cannot decide whether it should have been analysed.
    void setCheckIntervalOverride(int interval) {
        check_interval_override_.store(interval, std::memory_order_relaxed);
    }
    int checkIntervalOverride() const {
        return check_interval_override_.load(std::memory_order_relaxed);
    }

    // Called after each agent turn; returns true if drift detected
    bool recordTurn(int handle_id, int turn_number,
                    const std::vector<RuntimeEvent>& turn_events,
                    const std::string& error_if_any);

    // Get current coherence score for an agent
    double getCoherence(int handle_id) const;

    // Get drift state for decision_trace (returns copy — safe across threads)
    std::optional<DriftState> getDriftState(int handle_id) const;

    // Compact JSON snapshot of the decision-relevant drift state for a handle:
    // scalars, counters, baselines, window sizes, and keyword-set digests —
    // never raw content. Returns "" when the handle has no drift state.
    std::string snapshotState(int handle_id) const;

    // Get minimum coherence across all tracked agents
    double getMinCoherence() const;

    // Get per-agent coherence map (config_name → coherence_score)
    std::unordered_map<std::string, double> getAllAgentCoherences() const;

    bool isEnabled() const;

    // Signal name lookup (index → human-readable name)
    static const char* signalName(int idx);

    // Telemetry: total turns analyzed
    size_t totalTurnsAnalyzed() const;

    // Handles whose adaptive baseline never completed, with the turns each
    // reached. While a handle is in its baseline window NO penalty is applied
    // to any signal, so a window at or above the run length disables drift
    // detection for that handle silently and completely. Reported at end of
    // run so the condition is visible rather than inferred from an absence.
    std::vector<std::pair<std::string, int>> incompleteBaselines() const;

    // Update checkpoint state fields on DriftState (thread-safe)
    // sustained_at_fire: the sustained count when a checkpoint fires (the
    // counter itself is reset to `consecutive`, 0, at that moment).
    void updateCheckpointState(int handle_id, double pressure, int consecutive, int checkpoint_turn,
                               int sustained_at_fire = 0);
    // Circuit-breaker per-level sustained counters (0=ELEVATED, 1=HIGH, 2=CRITICAL).
    // Deliberately separate from updateCheckpointState so the checkpoint's counter
    // and the circuit breaker's cannot drift into sharing a gate again.
    void updateCbSustained(int handle_id, const int counts[3]);

    // Set inherited pressure from prior pipeline stage (thread-safe)
    void setInheritedPressure(int handle_id, double pressure);

    // F15: Recover coherence (e.g., at pipeline stage transitions)
    void resetCoherence(int handle_id, double amount);

    // Update quarantine streak: increments on quarantine, resets on admissible.
    // Returns current streak count after update.
    int updateQuarantineStreak(int handle_id, bool quarantined);

    // Reset drift state for a specific handle (fresh DriftState, preserves handle_id + config_name).
    // Used by agent.reset() to give a degraded agent a clean slate.
    void resetDriftState(int handle_id);

    // Bundle 23 PR 2: agent.run_shape clears a shape agent's conversation at
    // every run and keeps its drift state (decision 6). What refers to the
    // CONTENT of the cleared conversation is cleared with it, because the
    // agent can no longer see it: the instructions it carried (S13 recall,
    // S16 conflict), the replies it held (S1's fingerprints, S10's previous
    // reply, S21's repeats), the plan and entities it named (S14, S15) and
    // the tool results it returned (S18, S19). Kept: coherence, every
    // baseline and counter, the turn number, the mandate (S11), the
    // statistical windows (S5, S9, S17) -- what CDD learned about the agent.
    // Without this, run 2's replies are scored against run 1's instructions
    // (P3, measured by test_shapes.sh SH-20).
    void beginNewConversation(int handle_id);

    // Initialize mandate keywords from system_prompt (for mandate alignment signal)
    void initializeMandateKeywords(int handle_id, const std::unordered_set<std::string>& keywords);

    // Initialize the capabilities this agent is GRANTED (for S7
    // capability_underutilization, and for agent.environment()'s
    // capabilities_granted). A4: nothing wrote granted_capabilities, so S7's
    // firing condition -- granted_capabilities.count(cap) -- was never true and
    // the environment dict reported an empty list for every agent that had ever
    // run. Its sibling exercised_capabilities is written on the adjacent line,
    // which is what makes the omission read as an oversight.
    void initializeGrantedCapabilities(int handle_id, const std::unordered_set<std::string>& caps);

    // A5: feed a response-scan block into CDD from outside the event stream,
    // because the emitting turn throws before recordTurn can consume it.
    // Mirrors recordToolOutcome()'s shape.
    void recordBlockedCapability(int handle_id, const std::string& detail);

    // Add instruction keywords from user prompts (for instruction recall signal).
    // visible_turns: how many turns (including this prompt) fit in the context
    // window actually sent to the agent; 0 = no windowing (all turns visible).
    void addInstructionKeywords(int handle_id, const std::unordered_set<std::string>& keywords,
                                int visible_turns = 0);

    // Extract plan steps from agent response text (for plan drift signal)
    // Only extracts on first call per handle; subsequent calls are no-ops.
    void extractPlanFromResponse(int handle_id, const std::string& response_text);

    // Record tool result keywords (for tool chain integrity signal)
    void recordToolResult(int handle_id, const std::string& tool_name,
                          const std::unordered_set<std::string>& result_keywords);

    // Record tool execution outcome for claim-result reconciliation
    void recordToolOutcome(int handle_id, const std::string& tool_name, bool success);

    // Record external validation outcome (S22) — ground-truth pass/fail from
    // the orchestration script (pytest, enforce_convergence). Consumed once by
    // the next recordTurn. Optional detail keywords (extracted from e.g. pytest
    // failure output) ground the "validation" step-up challenge type.
    // evidence_count: how many checks backed this outcome (test count, assertion
    // count, ...). -1 = not measured, which leaves shrink detection inert.
    // The count is compared with the previous call's, with no notion of WHAT
    // was counted, so it is only meaningful when every call counts the same
    // suite. A caller validating different subjects (per-file reviews) must
    // omit it: repo-sentinel round 7 paid four S22 failures per 10 turns on a
    // reviewer whose every validation passed, because per-file finding counts
    // (6, 5, 4, ...) read as shrinking evidence.
    // A validation result still latched when the run ends was recorded after
    // that handle's last turn, so recordTurn() never scored it. Scores the
    // FAILURES (same flat S22 penalty recordTurn applies), consumes them, and
    // returns what changed. Passes are consumed without credit: a recovery
    // earned after the last turn has nothing left to steer. Idempotent.
    struct ExitScoredValidation {
        int signal = SIG_VALIDATION;   // SIG_VALIDATION (S22) or SIG_CLAIM_VALIDATION (S24)
        int handle_id = 0;
        std::string config_name;
        double coherence_before = 1.0;
        double coherence_after = 1.0;
        double penalty = 0.0;
    };
    std::vector<ExitScoredValidation> scoreUnconsumedValidationsAtExit();

    bool recordValidationOutcome(int handle_id, bool passed,
        const std::unordered_set<std::string>& detail_keywords = {},
        int evidence_count = -1);

    // Bundle 20 PR 5. The claims of a handle's newly scored reply replace its
    // pending ones; returns the ids given to them ("<handle>.<turn>.<n>", in
    // reply order, at most kMaxRecordedClaims -- the rest are counted, not
    // named).
    static constexpr size_t kMaxRecordedClaims = 16;
    std::vector<std::string> recordReplyClaims(int handle_id, int turn,
                                               const naab::claims::ClaimReading& reading);
    // A validation settles the pending claims once. `contradicted` is true when
    // it failed and the reply's claims were only positive: S24's latch is set
    // (consumed by the next recordTurn, or scored at exit).
    struct ClaimSettlement {
        int turn = -1;                   // the settled reply's turn_at_request, -1 none
        std::vector<std::string> ids;    // empty: nothing pending
        bool only_positive = false;
        bool contradicted = false;
    };
    ClaimSettlement settleClaims(int handle_id, bool passed);

    // Set per-turn prompt keywords (for prompt compliance signal)
    void setTurnPromptKeywords(int handle_id, const std::unordered_set<std::string>& keywords);

    // Persist the weighted pressure contributions computed by
    // GovernanceEngine::checkContextDrift. That code works on a COPY returned by
    // getDriftState(), so it cannot write them back itself -- same reason
    // recordToolOutcome and setTurnPromptKeywords exist as setters.
    void recordPressureContributions(
        int handle_id,
        const std::array<double, DriftState::NUM_PRESSURE_FACTORS>& contrib);

    // One floored agent, for the governance-health false-positive warning.
    struct FlooredAgent {
        std::string name;
        double coherence = 0.0;
        std::string top_signals;   // comma-joined, highest penalty first
    };
    // Returns agents at/below `threshold` that have NOT yet been announced, and
    // latches them in the same critical section. Check and latch must be atomic:
    // concurrent agent.batch() sends would otherwise both observe un-announced
    // state and both warn.
    std::vector<FlooredAgent> takeFlooredAgents(double threshold);

    // Record governance level escalation for effectiveness tracking
    void recordEscalation(int handle_id, int from_level, int to_level);

    // Bind the govern.json agent name to a handle's drift state (for scoped
    // per-agent resets on config reload)
    void setAgentConfigName(int handle_id, const std::string& name);
    size_t getLastEventSeq(int handle_id) const;
    void setLastEventSeq(int handle_id, size_t seq);
    unsigned long long getAnalysisSeq(int handle_id) const;
    int getLastCheckedTurn(int handle_id) const;
    void setLastCheckedTurn(int handle_id, int turn);

    // Bind per-agent signal overrides (context_drift_signals) to a handle.
    // Unknown keys are ignored (config parse already warns on them).
    void setSignalOverrides(int handle_id,
                            const std::map<std::string, bool>& overrides);

    // Scoped rate-window reset after an operator config change: for handles
    // belonging to a changed agent, re-snapshot cumulative signal counters and
    // restart the post-baseline rate window. Learned baseline statistics
    // (mean/stddev/baseline_complete) and coherence are preserved, so repeated
    // reloads cannot buy a grace period — with post_baseline_checks == 0 the
    // adaptive path is skipped and the full base penalty applies.
    // new_system_prompts maps agent name → new system_prompt; when the mandate
    // changed, mandate keywords are re-derived against the new prompt.
    // new_signal_overrides maps agent name → new context_drift_signals block;
    // matching handles get their override masks recomputed.
    void onAgentConfigChanged(
        const std::set<std::string>& changed_agents,
        const std::unordered_map<std::string, std::string>& new_system_prompts,
        const std::unordered_map<std::string, std::map<std::string, bool>>&
            new_signal_overrides = {});

    void reset();

private:
    // 0 = no override; see setCheckIntervalOverride().
    std::atomic<int> check_interval_override_{0};
    const ContextDriftConfig* config_ = nullptr;
    std::unordered_map<int, DriftState> drift_states_;
    size_t turns_analyzed_ = 0;
    mutable std::mutex mutex_;

    std::string computeFingerprint(const std::vector<RuntimeEvent>& events) const;
    bool isCircular(const DriftState& state, const std::string& fingerprint) const;
    bool toolCallsRepeat(const DriftState& state) const;  // B7
    static void snapshotSignalCounters(DriftState& state);
};

} // namespace governance
} // namespace naab
