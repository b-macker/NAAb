#pragma once
// Pipeline shapes (Bundle 23 PR 2): the pure core -- what a shape declares, the
// one value validator, the load-time checks and the record a run keeps.
//
// A shape is a typed record and stages bound to actors (an agent config or a
// declared NAAb function). The ENGINE holds the record for one run of
// agent.run_shape(): it writes a field only from the output of the stage that
// owns it, decides which stage runs next, and clears what a changed value made
// stale. Nothing here talks to the engine, the VM or a model: run_shape (in the
// agent module) drives this core, and tests/unit/shape_test.cpp drives it with
// fakes.
//
// Values cross this API as JSON text (canonical: nlohmann's dump of the parsed
// value, keys sorted), so no JSON library leaks into a header. The record
// stores that text, which is also what a field's telemetry hash is taken over.
//
// THE ONE VALUE VALIDATOR. What a JSON value's type is -- string, number,
// boolean, list, object -- is decided here once (valueTypeMatches()), and an
// object's keys by hasKey(). The agent output contract (agents.<n>.
// output_contract) and orchestra.enforce_convergence's required_fields ask the
// same functions, each keeping its own words in its messages; before, each had
// its own copy of the type table (A241's row).
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace naab {
namespace shape {

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

// The types a value spec names. Number is an int or a float. Never matches no
// value: what an output contract's unknown type name maps to, which has always
// failed every value (`expected integer` never matched).
enum class ValueType { Any, String, Int, Float, Number, Bool, Array, Dict, Never };

struct ValueSpec {
    ValueType type = ValueType::Any;
    bool non_empty = false;                 // string length, list or dict size > 0
    std::shared_ptr<ValueSpec> items;       // Array: every element
    // Dict: the declared keys, every one required. has_keys says `keys` was
    // given, which is what makes an undeclared key an error (when extras are
    // refused) -- an empty `keys` object declares a dict with no keys.
    std::vector<std::pair<std::string, ValueSpec>> keys;
    bool has_keys = false;
};

struct ValueError {
    enum class Kind { NotJson, WrongType, Empty, MissingKey, ExtraKey };
    Kind kind = Kind::WrongType;
    std::string path;       // "candidate_code", "parsed_spec.target", "errors[2]"
    std::string expected;   // the spec's type name, or the key
    std::string got;        // the value's JSON type name
};

// The name a spec type is written with in govern.json's shape vocabulary.
const char* valueTypeName(ValueType t);
// The shape vocabulary: string int float number bool array dict any.
std::optional<ValueType> parseShapeType(const std::string& name);
// The output contract's vocabulary: string number boolean array object; any
// other name is Never, as it always behaved.
ValueType parseContractType(const std::string& name);

// JSON-text helpers. `json_text` must be one JSON value.
// The value's JSON type name as nlohmann prints it: null boolean number string
// array object ("discarded" for text that does not parse).
std::string jsonTypeNameOf(const std::string& json_text);
bool valueTypeMatches(const std::string& json_text, ValueType t);
// Is the value an object with key `key`? (A non-object has no keys.)
bool hasKey(const std::string& json_text, const std::string& key);
// One member of an object, as JSON text; nullopt when absent or not an object.
std::optional<std::string> member(const std::string& json_text, const std::string& key);

// Check a value against a spec. allow_extra: an undeclared key in a dict that
// declares `keys` is dropped (true) or an error (false). The first error found
// in a depth-first walk, or nullopt.
std::optional<ValueError> checkValue(const std::string& json_text, const ValueSpec& spec,
                                     bool allow_extra, const std::string& path);
// A dict that declares keys with allow_extra true keeps only its declared keys
// (recursively); every other value is returned as given. Canonical text.
std::string dropUndeclared(const std::string& json_text, const ValueSpec& spec);
// One sentence for a ValueError, in the shapes' own words.
std::string describe(const ValueError& e);
// The schema of a spec as a model is shown it: "string (non-empty)",
// "list of string", "object with keys: target (string, non-empty), ...".
std::string schemaText(const ValueSpec& spec);

// Parse JSON text with nesting at most `max_depth`; canonical text, or nullopt
// with `why` set (it does not parse, it nests too deep, it is not UTF-8).
std::optional<std::string> parseCanonical(const std::string& text, int max_depth, std::string& why);

// ---------------------------------------------------------------------------
// Declarations (govern.json "shapes")
// ---------------------------------------------------------------------------

struct FieldDecl {
    std::string name;
    ValueSpec spec;
    bool required_at_entry = false;   // inputs must supply it (entry fields only)
    bool immutable = false;           // set at most once; never stale
    std::string owner;                // the stage that writes it; "" = an entry field
};

struct StageDecl {
    std::string name;
    enum class ActorKind { Agent, Fn };
    ActorKind actor_kind = ActorKind::Agent;
    std::string actor;                // the agent config or function name
    std::vector<std::string> reads;
    std::vector<std::string> optional_reads;
    std::vector<std::string> writes;
    std::vector<std::string> next;
    int max_visits = 0;               // 0 = no cap of its own
    std::vector<std::string> requires_clauses;
    std::vector<std::string> ensures_clauses;
    // Decision 33 (A266, Bundle 24 PR 6): after this stage's visit commits,
    // the bool field `field` is recorded as a validation of agent stage
    // `stage`'s handle, as agent.record_validation() records one; `detail` (a
    // string field) and `evidence` (an int field) are optional. Each field is
    // one this stage writes; `stage` is an agent stage other than this one.
    struct Validates {
        std::string stage;
        std::string field;
        std::string detail;
        std::string evidence;
    };
    std::optional<Validates> validates;
};

struct ShapeDecl {
    std::string name;
    std::string entry;
    std::vector<std::string> terminal;
    bool allow_extra_fields = false;
    bool inject_prompt = true;
    bool invalidate_downstream = true;
    std::vector<FieldDecl> fields;    // sorted by name
    std::vector<StageDecl> stages;    // sorted by name

    const FieldDecl* field(const std::string& n) const;
    const StageDecl* stage(const std::string& n) const;
    bool isTerminal(const std::string& stage_name) const;
};

// The parsed section. `present` is false when govern.json has no "shapes".
struct ShapesConfig {
    bool present = false;
    std::string level = "hard";       // an enforcement level name, normalised by the loader
    bool level_set = false;
    bool exclusive_actors = true;
    std::string rationale;
    std::vector<ShapeDecl> shapes;    // sorted by name

    const ShapeDecl* find(const std::string& n) const;
    // Is `agent_name` named by some shape's `agent:` actor?
    bool namesAgent(const std::string& agent_name) const;
};

// Parse govern.json's "shapes" section (its JSON text). nullopt on success;
// otherwise the reason the config is refused (exit 4), naming the key.
// level_text is left as written; the caller normalises and validates it.
std::optional<std::string> parseShapesSection(const std::string& section_json, ShapesConfig& out);

// The load-time checks of one shape, given what the rest of the config says:
// agent_exists(name); agent_contract_fields(name) -- the required_fields of
// the agent's JSON output_contract (empty for none), which must all be among
// the stage's writes when extra fields are refused, or the stage could never
// pass; and clause_check(text, names_out, why) -- the contract clause parser,
// returning false with `why` when the clause is refused and filling the names
// it reads. Every reason, in a stable order; empty = the shape loads.
std::vector<std::string> validateShape(
    const ShapeDecl& shape,
    const std::function<bool(const std::string&)>& agent_exists,
    const std::function<std::vector<std::string>(const std::string&)>& agent_contract_fields,
    const std::function<bool(const std::string&, std::vector<std::string>&, std::string&)>& clause_check);

// ---------------------------------------------------------------------------
// The trail (Bundle 23 PR 3)
// ---------------------------------------------------------------------------

// "agent:NAME" or "fn:NAME": how a stage's actor is written in govern.json,
// in refusals and in PIPELINE_VISIT.
std::string actorLabel(const StageDecl& stage);

// The shape's structure as PIPELINE_RUN_START records it (canonical JSON):
// entry, terminal, invalidate_downstream; each field's owner, immutable and
// required_at_entry; each stage's actor, reads, optional_reads, writes, next,
// max_visits and the NUMBER of its requires and ensures clauses. No clause
// text and no field type: what `naab-gov replay` needs to re-derive a run's
// order, caps and invalidations from the trail, and nothing a check matches.
std::string structureJson(const ShapeDecl& shape);

// The structure read back from a trail, which is untrusted input: nullopt and
// `out` filled, else why it is not the structure of a shape that loads (it
// does not parse, nests deeper than 16, holds more than 1000 fields or stages
// or a name longer than 128 bytes, or names a stage or field it does not
// declare). Each clause list holds one placeholder per recorded clause.
std::optional<std::string> parseStructure(const std::string& text, ShapeDecl& out);

// SHA-256 (hex) of the whole declaration -- the structure, every field type,
// allow_extra_fields, inject_prompt and every clause's text -- in a canonical
// form, so one declaration always gives one value. PIPELINE_RUN_START records
// it; `naab-gov context shape:NAME` prints it for the govern.json it reads.
std::string fingerprint(const ShapeDecl& shape);

// ---------------------------------------------------------------------------
// The record of one run
// ---------------------------------------------------------------------------

// Where a field's current value came from: the visit that wrote it, the
// (field, version) pairs that visit READ (inputs), and every pair the value
// was derived from, closed transitively (derived_from).
struct FieldState {
    bool set = false;
    std::string value;                          // canonical JSON text
    int version = 0;                            // 1 for the first write
    std::string writer;                         // stage name, or "inputs"
    int writer_visit = 0;
    std::set<std::pair<std::string, int>> inputs;
    std::set<std::pair<std::string, int>> derived_from;
    bool stale = false;                         // kept although derived from a replaced value
};

struct Invalidation {
    std::string field;                          // the field cleared (or marked stale)
    int version = 0;                            // its version before
    std::string because;                        // the field whose old value it was derived from
    int because_version = 0;
};

class Record {
public:
    explicit Record(const ShapeDecl& shape);

    const FieldState* get(const std::string& field) const;
    bool isSet(const std::string& field) const;
    // The values a stage reads, as one JSON object text: every `reads` field
    // and each SET optional read. Unset fields are absent.
    std::string readsObject(const StageDecl& stage) const;
    // The value a clause sees for each field: its JSON text, or "null" unset.
    std::map<std::string, std::string> clauseScope() const;

    // Install the run's inputs (already validated). Entry fields only.
    void setInputs(const std::map<std::string, std::string>& values);

    // Commit one visit's writes (already validated: every write present, each
    // to a field this stage owns). Returns what the change invalidated. A write
    // of X invalidates every other field whose visit READ an older version of
    // X -- except a field X's new value was itself derived from: code is not
    // stale because the review of it replaced the review it answered -- and,
    // in turn, every field whose visit read a field so invalidated.
    std::vector<Invalidation> commit(const StageDecl& stage, int visit,
                                     const std::map<std::string, std::string>& writes);

    // Would this stage's commit write an immutable field a second time?
    bool rewritesImmutable(const StageDecl& stage, std::string* which = nullptr) const;
    // Is some set field stale -- its visit read an older version of a field
    // whose current value it did not feed, or read a field that is now unset
    // or itself stale? With invalidate_downstream on, never (invariant F4).
    bool anyStale(std::string* which = nullptr) const;
    // Canonical JSON object of every set field.
    std::string toJsonObject() const;

private:
    bool freshLocked(const std::string& field, std::map<std::string, int>& memo,
                     std::string* why) const;
    const ShapeDecl& shape_;
    std::map<std::string, FieldState> fields_;
};

// ---------------------------------------------------------------------------
// Transitions
// ---------------------------------------------------------------------------

// A requires clause's verdict, from the caller (the VM evaluates it): true
// only when the clause returned exactly true. error is set when it did not
// evaluate.
struct ClauseVerdict { bool holds = false; std::string error; };
using ClauseEvaluator = std::function<ClauseVerdict(const std::string& clause_text,
                                                    const std::map<std::string, std::string>& scope)>;

struct Eligibility {
    bool eligible = false;
    bool capped = false;            // ineligible ONLY because max_visits was reached
    std::string reason;             // why not: a read unset, a requires clause, the cap
};

Eligibility eligibilityOf(const StageDecl& stage, const Record& record, int visits_so_far,
                          const ClauseEvaluator& eval);

// After a visit of `from`: the first eligible stage of its `next`, in order.
// status: "" = continue at `next_stage`; "exhausted" = some candidate was
// ineligible only because of its cap; "stuck" = none eligible for any other
// reason. `reasons` holds each candidate's reason, in order.
struct Transition {
    std::string next_stage;
    std::string status;
    std::vector<std::pair<std::string, std::string>> reasons;
};
Transition nextStage(const ShapeDecl& shape, const StageDecl& from, const Record& record,
                     const std::map<std::string, int>& visits, const ClauseEvaluator& eval);

// The most visits any run of the shape can make, given its caps: uncapped
// stages appear at most once between capped visits (the load check refuses an
// uncapped cycle). Used by the property test as F3's bound.
long long visitBound(const ShapeDecl& shape);

}  // namespace shape
}  // namespace naab
