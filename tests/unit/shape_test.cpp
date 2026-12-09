// Pipeline shapes (Bundle 23 PR 2): the pure core, include/naab/shape.h.
//
// Each block pins one rule; ShapeProperty drives generated shapes with random
// outputs and checks the four things the design forbids:
//   F1 a field holds a value its owner's latest visit did not write
//   F2 a stage runs when its reads or requires did not hold
//   F3 a run makes more visits than its caps bound
//   F4 with invalidate_downstream on, a set field is derived from a replaced
//      version of another (Record::anyStale())
//
// Kill table (each mutant applied alone to src/runtime/shape.cpp, rebuilt,
// these tests run; observed 2026-11-30):
//   N1 nothing is cleared         -> ShapeProperty (F4), AChangedValue..., Cascades..., Staleness...
//   N2 no cascade                 -> ShapeProperty (F4), InvalidationCascadesThroughWhatWasCleared
//   N3 no exemption               -> AChangedValue..., StalenessFollowsWhatAVisitRead, RoutesRetries...
//                                    (over-clearing breaks no invariant, so F4 does not see it)
//   N4 max_visits ignored         -> RoutesRetriesAndStopsAtTheCap, ShapeProperty (F3; before F3 was
//                                    checked on every visit this mutant hung the property test)
//   N5 uncapped cycle accepted    -> LoadRefusalsEachBesideATwinThatLoads
//   N6 unknown stage keys accepted -> EveryMisspelledKeyIsRefused
#include "naab/shape.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

using namespace naab::shape;

namespace {

ShapesConfig parseOk(const std::string& text) {
    ShapesConfig cfg;
    auto err = parseShapesSection(text, cfg);
    EXPECT_FALSE(err.has_value()) << *err;
    return cfg;
}

std::string parseErr(const std::string& text) {
    ShapesConfig cfg;
    auto err = parseShapesSection(text, cfg);
    return err ? *err : std::string("(parsed)");
}

std::vector<std::string> validate(const ShapeDecl& s,
                                  std::vector<std::string> agents = {"planner", "coder", "publisher"},
                                  std::map<std::string, std::vector<std::string>> contracts = {}) {
    return validateShape(
        s,
        [&](const std::string& a) { return std::find(agents.begin(), agents.end(), a) != agents.end(); },
        [&](const std::string& a) { auto it = contracts.find(a); return it == contracts.end() ? std::vector<std::string>{} : it->second; },
        [](const std::string& c, std::vector<std::string>& names, std::string& why) {
            // A stand-in for the clause parser: identifiers are words; "BAD" is refused.
            if (c.find("BAD") != std::string::npos) { why = "refused"; return false; }
            std::string cur;
            for (char ch : c + " ") {
                if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') cur += ch;
                else {
                    if (!cur.empty() && !std::isdigit(static_cast<unsigned char>(cur[0])) &&
                        cur != "true" && cur != "false" && cur != "null")
                        names.push_back(cur);
                    cur.clear();
                }
            }
            return true;
        });
}

// The owner's sketch (Bundle 23), as govern.json would hold it.
const char* kSketch = R"({
  "level": "hard",
  "PipelineState": {
    "entry": "parse",
    "terminal": ["publish"],
    "allow_extra_fields": false,
    "inject_prompt": true,
    "invalidate_downstream": true,
    "fields": {
      "raw_request":       { "type": "string", "non_empty": true, "immutable": true, "required_at_entry": true },
      "parsed_spec":       { "type": "dict",   "keys": { "target": { "type": "string", "non_empty": true }, "constraints": { "type": "array", "items": "string" } } },
      "candidate_code":    { "type": "string", "non_empty": true },
      "validation_passed": { "type": "bool" },
      "validation_errors": { "type": "array",  "items": "string" },
      "final_artifact":    { "type": "string", "non_empty": true }
    },
    "stages": {
      "parse":    { "actor": "agent:planner",   "reads": ["raw_request"], "writes": ["parsed_spec"], "next": ["generate"] },
      "generate": { "actor": "agent:coder",     "reads": ["raw_request", "parsed_spec"], "optional_reads": ["validation_errors"], "writes": ["candidate_code"], "next": ["validate"], "max_visits": 3 },
      "validate": { "actor": "fn:run_tests",    "reads": ["parsed_spec", "candidate_code"], "writes": ["validation_passed", "validation_errors"], "ensures": ["validation_passed == true || len(validation_errors) > 0"], "next": ["publish", "generate"] },
      "publish":  { "actor": "agent:publisher", "reads": ["candidate_code", "validation_passed"], "writes": ["final_artifact"], "requires": ["validation_passed == true"] }
    }
  }
})";

ClauseEvaluator passedIs(bool* passed) {
    return [passed](const std::string&, const std::map<std::string, std::string>&) {
        return ClauseVerdict{*passed, ""};
    };
}

}  // namespace

// --- the one value validator -------------------------------------------------

TEST(ShapeValue, TypeTable) {
    struct Row { const char* json; ValueType t; bool ok; };
    const Row rows[] = {
        {"\"a\"", ValueType::String, true}, {"1", ValueType::String, false},
        {"1", ValueType::Int, true}, {"1.5", ValueType::Int, false}, {"1.0", ValueType::Int, false},
        {"1.5", ValueType::Float, true}, {"1", ValueType::Float, false},
        {"1", ValueType::Number, true}, {"1.5", ValueType::Number, true}, {"\"1\"", ValueType::Number, false},
        {"true", ValueType::Bool, true}, {"0", ValueType::Bool, false},
        {"[]", ValueType::Array, true}, {"{}", ValueType::Array, false},
        {"{}", ValueType::Dict, true}, {"[]", ValueType::Dict, false},
        {"null", ValueType::Any, true}, {"null", ValueType::String, false},
        {"\"x\"", ValueType::Never, false}, {"{}", ValueType::Never, false},
    };
    for (const auto& r : rows) EXPECT_EQ(valueTypeMatches(r.json, r.t), r.ok) << r.json << " " << valueTypeName(r.t);
}

TEST(ShapeValue, ContractVocabularyIsTheOldTable) {
    // agents.<n>.output_contract.field_types: string number boolean array object;
    // any other name never matched (it was compared against these five only).
    EXPECT_EQ(parseContractType("string"), ValueType::String);
    EXPECT_EQ(parseContractType("number"), ValueType::Number);
    EXPECT_EQ(parseContractType("boolean"), ValueType::Bool);
    EXPECT_EQ(parseContractType("array"), ValueType::Array);
    EXPECT_EQ(parseContractType("object"), ValueType::Dict);
    EXPECT_EQ(parseContractType("integer"), ValueType::Never);
    EXPECT_EQ(parseContractType("bool"), ValueType::Never);
    EXPECT_EQ(jsonTypeNameOf("{\"a\":1}"), "object");
    EXPECT_EQ(jsonTypeNameOf("true"), "boolean");
    EXPECT_EQ(jsonTypeNameOf("2"), "number");
}

TEST(ShapeValue, HasKeyOnlyOnObjects) {
    EXPECT_TRUE(hasKey("{\"a\":null}", "a"));
    EXPECT_FALSE(hasKey("{\"a\":1}", "b"));
    EXPECT_FALSE(hasKey("[\"a\"]", "a"));   // a list has no keys
    EXPECT_FALSE(hasKey("\"a\"", "a"));
    EXPECT_EQ(member("{\"a\":[1]}", "a").value_or("-"), "[1]");
    EXPECT_FALSE(member("[1]", "a").has_value());
}

TEST(ShapeValue, NonEmptyItemsKeysAndPaths) {
    ValueSpec s;
    s.type = ValueType::Dict; s.has_keys = true;
    ValueSpec target; target.type = ValueType::String; target.non_empty = true;
    ValueSpec cons; cons.type = ValueType::Array;
    cons.items = std::make_shared<ValueSpec>(); cons.items->type = ValueType::String;
    s.keys = {{"target", target}, {"constraints", cons}};

    EXPECT_FALSE(checkValue(R"({"target":"x","constraints":["a"]})", s, false, "parsed_spec"));
    auto e = checkValue(R"({"target":"","constraints":[]})", s, false, "parsed_spec");
    ASSERT_TRUE(e); EXPECT_EQ(e->kind, ValueError::Kind::Empty); EXPECT_EQ(e->path, "parsed_spec.target");
    e = checkValue(R"({"target":"x","constraints":["a",2]})", s, false, "parsed_spec");
    ASSERT_TRUE(e); EXPECT_EQ(e->kind, ValueError::Kind::WrongType); EXPECT_EQ(e->path, "parsed_spec.constraints[1]");
    e = checkValue(R"({"target":"x"})", s, false, "p");
    ASSERT_TRUE(e); EXPECT_EQ(e->kind, ValueError::Kind::MissingKey); EXPECT_EQ(e->expected, "constraints");
    // An undeclared key: refused, or dropped.
    const char* extra = R"({"target":"x","constraints":[],"sneaky":1})";
    e = checkValue(extra, s, false, "p");
    ASSERT_TRUE(e); EXPECT_EQ(e->kind, ValueError::Kind::ExtraKey); EXPECT_EQ(e->expected, "sneaky");
    EXPECT_FALSE(checkValue(extra, s, true, "p"));
    EXPECT_EQ(dropUndeclared(extra, s), R"({"constraints":[],"target":"x"})");
    // non_empty is about strings and containers; a list's emptiness counts.
    ValueSpec arr; arr.type = ValueType::Array; arr.non_empty = true;
    EXPECT_TRUE(checkValue("[]", arr, false, "x"));
    EXPECT_FALSE(checkValue("[0]", arr, false, "x"));
    EXPECT_TRUE(checkValue("not json", arr, false, "x"));
}

TEST(ShapeValue, ParseCanonicalBoundsNesting) {
    std::string why;
    EXPECT_EQ(parseCanonical(R"({"b":1, "a":[2]})", 64, why).value_or("-"), R"({"a":[2],"b":1})");
    std::string deep(70, '['); deep += std::string(70, ']');
    EXPECT_FALSE(parseCanonical(deep, 64, why)); EXPECT_NE(why.find("nests"), std::string::npos);
    EXPECT_FALSE(parseCanonical("{oops", 64, why)); EXPECT_NE(why.find("not valid JSON"), std::string::npos);
    EXPECT_FALSE(parseCanonical("\"\xff\"", 64, why));
}

TEST(ShapeValue, SchemaText) {
    ValueSpec s; s.type = ValueType::Array;
    s.items = std::make_shared<ValueSpec>(); s.items->type = ValueType::String;
    EXPECT_EQ(schemaText(s), "list of string");
    ValueSpec d; d.type = ValueType::Dict; d.has_keys = true;
    ValueSpec t; t.type = ValueType::String; t.non_empty = true;
    d.keys = {{"target", t}};
    EXPECT_EQ(schemaText(d), "object with keys: target (string, non-empty)");
    // A non-empty list or object says so BEFORE its contents: after them,
    // "non-empty" read as one of the object's keys (agent_harness_shape's
    // planner was shown "list of object with keys: goal (...), id (integer),
    // non-empty"; Bundle 23 PR 4).
    ValueSpec steps; steps.type = ValueType::Array; steps.non_empty = true;
    steps.items = std::make_shared<ValueSpec>(d);
    EXPECT_EQ(schemaText(steps), "non-empty list of object with keys: target (string, non-empty)");
    ValueSpec nd = d; nd.non_empty = true;
    EXPECT_EQ(schemaText(nd), "non-empty object with keys: target (string, non-empty)");
    ValueSpec nl; nl.type = ValueType::Array; nl.non_empty = true;
    EXPECT_EQ(schemaText(nl), "non-empty list");
}

// --- the section -----------------------------------------------------------------

TEST(ShapeConfig, TheSketchParsesAndLoads) {
    auto cfg = parseOk(kSketch);
    EXPECT_TRUE(cfg.present);
    EXPECT_EQ(cfg.level, "hard");
    EXPECT_TRUE(cfg.exclusive_actors);
    ASSERT_EQ(cfg.shapes.size(), 1u);
    const auto& s = cfg.shapes[0];
    EXPECT_EQ(s.name, "PipelineState");
    EXPECT_EQ(s.field("candidate_code")->owner, "generate");
    EXPECT_EQ(s.field("raw_request")->owner, "");
    EXPECT_EQ(s.stage("validate")->actor_kind, StageDecl::ActorKind::Fn);
    EXPECT_EQ(s.stage("validate")->actor, "run_tests");
    EXPECT_EQ(s.stage("generate")->max_visits, 3);
    EXPECT_TRUE(validate(s).empty()) << validate(s)[0];
    EXPECT_TRUE(cfg.namesAgent("coder"));
    EXPECT_FALSE(cfg.namesAgent("run_tests"));
}

TEST(ShapeConfig, ReservedKeysOnlyWhenTheyAreSettings) {
    // A shape may be called "level": an object is a shape, a string a setting.
    auto cfg = parseOk(R"({"level": {"entry":"a","terminal":["a"],"fields":{"x":{"type":"string"}},
                                        "stages":{"a":{"actor":"fn:f","writes":["x"]}}}})");
    ASSERT_EQ(cfg.shapes.size(), 1u);
    EXPECT_EQ(cfg.shapes[0].name, "level");
    EXPECT_FALSE(cfg.level_set);
    EXPECT_NE(parseErr(R"({"level": 3})").find("enforcement level"), std::string::npos);
    EXPECT_NE(parseErr(R"({"exclusive_actors": "no"})").find("true or false"), std::string::npos);
    EXPECT_EQ(parseOk(R"({"exclusive_actors": false})").exclusive_actors, false);
}

TEST(ShapeConfig, EveryMisspelledKeyIsRefused) {
    // A typo would drop what it names (a cap, a clause): fail closed.
    const std::string base = R"({"S": {"entry":"a","terminal":["a"],"fields":{"x":{"type":"string"}},"stages":{"a":{"actor":"fn:f","writes":["x"]}}}})";
    EXPECT_EQ(parseErr(base), "(parsed)");
    auto with = [&](const std::string& from, const std::string& to) { std::string t = base; t.replace(t.find(from), from.size(), to); return t; };
    EXPECT_NE(parseErr(with("\"writes\"", "\"max_visit\":2,\"writes\"")).find("unknown key \"max_visit\""), std::string::npos);
    EXPECT_NE(parseErr(with("\"entry\"", "\"entr\":1,\"entry\"")).find("unknown key"), std::string::npos);
    EXPECT_NE(parseErr(with("{\"type\":\"string\"}", "{\"type\":\"string\",\"nonempty\":true}")).find("unknown key"), std::string::npos);
    EXPECT_NE(parseErr(with("{\"type\":\"string\"}", "{\"type\":\"text\"}")).find("unknown type"), std::string::npos);
    EXPECT_NE(parseErr(with("{\"type\":\"string\"}", "{\"type\":\"string\",\"items\":\"string\"}")).find("only for type \"array\""), std::string::npos);
    EXPECT_NE(parseErr(with("\"fn:f\"", "\"f\"")).find("agent:NAME"), std::string::npos);
    EXPECT_NE(parseErr(with("\"writes\":[\"x\"]", "\"writes\":\"x\"")).find("list of strings"), std::string::npos);
    EXPECT_NE(parseErr(with("\"writes\"", "\"max_visits\":0,\"writes\"")).find("from 1"), std::string::npos);
    EXPECT_NE(parseErr(R"({"S": 1})").find("must be an object"), std::string::npos);
    // Comments are allowed, as everywhere in govern.json.
    EXPECT_EQ(parseErr(with("\"entry\"", "\"_comment_x\":\"hi\",\"entry\"")), "(parsed)");
}

TEST(ShapeConfig, LoadRefusalsEachBesideATwinThatLoads) {
    auto one = [&](const std::string& stages, const std::string& fields = R"("x":{"type":"string"},"y":{"type":"string"})",
                   const std::string& extra = "") {
        auto cfg = parseOk(R"({"S": {"entry":"a","terminal":["b"],)" + extra + R"("fields":{)" + fields +
                           R"(},"stages":{)" + stages + "}}}");
        return validate(cfg.shapes.at(0));
    };
    const std::string ok = R"("a":{"actor":"agent:coder","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","reads":["x"],"writes":["y"]})";
    EXPECT_TRUE(one(ok).empty());
    auto has = [](const std::vector<std::string>& v, const std::string& s) {
        for (const auto& e : v) if (e.find(s) != std::string::npos) return true;
        return false;
    };
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["x"],"next":["zz"]},"b":{"actor":"fn:f","writes":["y"]})"), "names no stage"));
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","writes":["y"],"next":["a"]})"), "is terminal and has a next"));
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["x"]},"b":{"actor":"fn:f","writes":["y"]})"), "has no next"));
    EXPECT_TRUE(has(one(ok + R"(,"c":{"actor":"fn:f","next":["b"]})"), "cannot be reached"));
    // An uncapped cycle refused; the same cycle with a cap loads.
    const std::string cyc = R"("a":{"actor":"agent:coder","writes":["x"],"next":["c"]},"c":{"actor":"fn:g","next":["a","b"]},"b":{"actor":"fn:f","writes":["y"]})";
    EXPECT_TRUE(has(one(cyc), "cycle"));
    std::string capped = cyc; capped.replace(capped.find("\"writes\":[\"x\"]"), 14, "\"writes\":[\"x\"],\"max_visits\":3");
    EXPECT_TRUE(one(capped).empty()) << one(capped)[0];
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","writes":["x"]})"), "two writers"));
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["q"],"next":["b"]},"b":{"actor":"fn:f","writes":["y"]})"), "undeclared field"));
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:nobody","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","writes":["y"]})"), "names no agent"));
    EXPECT_TRUE(has(one(ok, R"("x":{"type":"string","required_at_entry":true},"y":{"type":"string"})"), "required_at_entry but a stage writes it"));
    // immutable on an owned field whose stage reads a mutable one.
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","reads":["x"],"writes":["y"]})",
                        R"("x":{"type":"string"},"y":{"type":"string","immutable":true})"), "immutable but its stage"));
    EXPECT_TRUE(one(R"("a":{"actor":"agent:coder","reads":["e"],"writes":["x"],"next":["b"]},"b":{"actor":"fn:f","reads":["e"],"writes":["y"]})",
                    R"("e":{"type":"string"},"x":{"type":"string"},"y":{"type":"string","immutable":true})").empty());
    // Clauses.
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","writes":["y"],"requires":["BAD"]})"), "is refused"));
    EXPECT_TRUE(has(one(R"("a":{"actor":"agent:coder","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","writes":["y"],"requires":["nope == 1"]})"), "not a field"));
    EXPECT_TRUE(one(R"("a":{"actor":"agent:coder","writes":["x"],"next":["b"]},"b":{"actor":"fn:f","writes":["y"],"requires":["len(x) > 0"]})").empty());
    // An agent whose JSON contract requires a key the stage does not write.
    auto cfg = parseOk(R"({"S": {"entry":"a","terminal":["a"],"fields":{"x":{"type":"string"}},"stages":{"a":{"actor":"agent:coder","writes":["x"]}}}})");
    EXPECT_TRUE(has(validate(cfg.shapes[0], {"coder"}, {{"coder", {"x", "summary"}}}), "no reply could pass"));
    EXPECT_TRUE(validate(cfg.shapes[0], {"coder"}, {{"coder", {"x"}}}).empty());
    auto cfg2 = parseOk(R"({"S": {"entry":"a","terminal":["a"],"allow_extra_fields":true,"fields":{"x":{"type":"string"}},"stages":{"a":{"actor":"agent:coder","writes":["x"]}}}})");
    EXPECT_TRUE(validate(cfg2.shapes[0], {"coder"}, {{"coder", {"x", "summary"}}}).empty());
}

// --- the record -------------------------------------------------------------------

TEST(ShapeRecord, AChangedValueClearsWhatWasDerivedFromIt) {
    auto cfg = parseOk(kSketch);
    const auto& s = cfg.shapes[0];
    Record rec(s);
    rec.setInputs({{"raw_request", "\"build it\""}});
    rec.commit(*s.stage("parse"), 1, {{"parsed_spec", R"({"constraints":[],"target":"t"})"}});
    rec.commit(*s.stage("generate"), 1, {{"candidate_code", "\"v1\""}});
    rec.commit(*s.stage("validate"), 1, {{"validation_passed", "false"}, {"validation_errors", "[\"e\"]"}});
    EXPECT_FALSE(rec.anyStale());
    // generate again, reading the errors: the old verdict is wiped, the errors it
    // answered are kept, and nothing is stale.
    auto inv = rec.commit(*s.stage("generate"), 2, {{"candidate_code", "\"v2\""}});
    EXPECT_FALSE(rec.isSet("validation_passed"));
    EXPECT_TRUE(rec.isSet("validation_errors"));
    ASSERT_EQ(inv.size(), 1u);
    EXPECT_EQ(inv[0].field, "validation_passed");
    EXPECT_EQ(inv[0].because, "candidate_code");
    EXPECT_FALSE(rec.anyStale());
    // validate again: the code it reviewed is not stale (the review answers it).
    inv = rec.commit(*s.stage("validate"), 2, {{"validation_passed", "true"}, {"validation_errors", "[]"}});
    EXPECT_TRUE(inv.empty());
    EXPECT_TRUE(rec.isSet("candidate_code"));
    EXPECT_FALSE(rec.anyStale());
    EXPECT_EQ(rec.get("candidate_code")->version, 2);
    EXPECT_EQ(rec.get("validation_passed")->writer, "validate");
}

TEST(ShapeRecord, StalenessFollowsWhatAVisitRead) {
    // docs is built from the code; a new review of that same code does not make
    // it stale, though the code answered the previous review. A rule closed
    // over everything a value was ever derived from cleared it.
    auto cfg = parseOk(R"({"S": {"entry":"gen","terminal":["done"],
        "fields":{"code":{"type":"string"},"errors":{"type":"array"},"docs":{"type":"string"},"ok":{"type":"bool"}},
        "stages":{
          "gen": {"actor":"fn:g","optional_reads":["errors"],"writes":["code"],"next":["doc"],"max_visits":3},
          "doc": {"actor":"fn:d","reads":["code"],"writes":["docs"],"next":["val"]},
          "val": {"actor":"fn:v","reads":["code"],"writes":["errors","ok"],"next":["done","gen"]},
          "done":{"actor":"fn:p","reads":["docs","ok"]}}}})");
    const auto& s = cfg.shapes[0];
    ASSERT_TRUE(validate(s).empty()) << validate(s)[0];
    Record rec(s);
    rec.commit(*s.stage("gen"), 1, {{"code", "\"c1\""}});
    rec.commit(*s.stage("doc"), 1, {{"docs", "\"d1\""}});
    rec.commit(*s.stage("val"), 1, {{"errors", "[\"e\"]"}, {"ok", "false"}});
    auto inv = rec.commit(*s.stage("gen"), 2, {{"code", "\"c2\""}});
    // The docs and the verdict of c1 go; the errors c2 answers stay.
    EXPECT_FALSE(rec.isSet("docs"));
    EXPECT_FALSE(rec.isSet("ok"));
    EXPECT_TRUE(rec.isSet("errors"));
    EXPECT_EQ(inv.size(), 2u);
    rec.commit(*s.stage("doc"), 2, {{"docs", "\"d2\""}});
    inv = rec.commit(*s.stage("val"), 2, {{"errors", "[]"}, {"ok", "true"}});
    EXPECT_TRUE(inv.empty());
    EXPECT_TRUE(rec.isSet("docs"));
    EXPECT_TRUE(rec.isSet("code"));
    std::string which;
    EXPECT_FALSE(rec.anyStale(&which)) << which;
}

TEST(ShapeRecord, InvalidationCascadesThroughWhatWasCleared) {
    // b read a, c read b: a new a clears b, and c with it.
    auto cfg = parseOk(R"({"S": {"entry":"sa","terminal":["sc"],
        "fields":{"a":{"type":"string"},"b":{"type":"string"},"c":{"type":"string"}},
        "stages":{"sa":{"actor":"fn:f","writes":["a"],"next":["sb"],"max_visits":2},
                  "sb":{"actor":"fn:g","reads":["a"],"writes":["b"],"next":["sc","sa"]},
                  "sc":{"actor":"fn:h","reads":["b"],"writes":["c"]}}}})");
    const auto& s = cfg.shapes[0];
    ASSERT_TRUE(validate(s).empty()) << validate(s)[0];
    Record rec(s);
    rec.commit(*s.stage("sa"), 1, {{"a", "\"1\""}});
    rec.commit(*s.stage("sb"), 1, {{"b", "\"1\""}});
    rec.commit(*s.stage("sc"), 1, {{"c", "\"1\""}});
    auto inv = rec.commit(*s.stage("sa"), 2, {{"a", "\"2\""}});
    EXPECT_FALSE(rec.isSet("b"));
    EXPECT_FALSE(rec.isSet("c"));
    ASSERT_EQ(inv.size(), 2u);
    EXPECT_EQ(inv[1].field, "c");
    EXPECT_EQ(inv[1].because, "b");
    EXPECT_FALSE(rec.anyStale());
}

TEST(ShapeRecord, InvalidateOffMarksStaleInstead) {
    std::string text = kSketch;
    text.replace(text.find("\"invalidate_downstream\": true"), 29, "\"invalidate_downstream\": false");
    auto cfg = parseOk(text);
    const auto& s = cfg.shapes[0];
    Record rec(s);
    rec.setInputs({{"raw_request", "\"r\""}});
    rec.commit(*s.stage("parse"), 1, {{"parsed_spec", R"({"constraints":[],"target":"t"})"}});
    rec.commit(*s.stage("generate"), 1, {{"candidate_code", "\"v1\""}});
    rec.commit(*s.stage("validate"), 1, {{"validation_passed", "true"}, {"validation_errors", "[]"}});
    rec.commit(*s.stage("generate"), 2, {{"candidate_code", "\"v2\""}});
    ASSERT_TRUE(rec.isSet("validation_passed"));
    EXPECT_TRUE(rec.get("validation_passed")->stale);
    EXPECT_TRUE(rec.anyStale());
}

TEST(ShapeRecord, ImmutableIsWrittenOnce) {
    auto cfg = parseOk(R"({"S": {"entry":"a","terminal":["b"],"fields":{"e":{"type":"string"},"x":{"type":"string","immutable":true},"y":{"type":"string"}},
        "stages":{"a":{"actor":"fn:f","reads":["e"],"writes":["x"],"next":["b"],"max_visits":2},"b":{"actor":"fn:g","writes":["y"]}}}})");
    const auto& s = cfg.shapes[0];
    Record rec(s);
    rec.setInputs({{"e", "\"e\""}});
    std::string which;
    EXPECT_FALSE(rec.rewritesImmutable(*s.stage("a"), &which));
    rec.commit(*s.stage("a"), 1, {{"x", "\"1\""}});
    EXPECT_TRUE(rec.rewritesImmutable(*s.stage("a"), &which));
    EXPECT_EQ(which, "x");
}

// --- transitions ------------------------------------------------------------------

TEST(ShapeTransition, RoutesRetriesAndStopsAtTheCap) {
    auto cfg = parseOk(kSketch);
    const auto& s = cfg.shapes[0];
    Record rec(s);
    rec.setInputs({{"raw_request", "\"r\""}});
    rec.commit(*s.stage("parse"), 1, {{"parsed_spec", R"({"constraints":[],"target":"t"})"}});
    bool passed = false;
    std::map<std::string, int> visits{{"parse", 1}};
    for (int v = 1; v <= 3; ++v) {
        visits["generate"] = v;
        rec.commit(*s.stage("generate"), v, {{"candidate_code", "\"c" + std::to_string(v) + "\""}});
        visits["validate"] = v;
        rec.commit(*s.stage("validate"), v, {{"validation_passed", "false"}, {"validation_errors", "[\"e\"]"}});
        auto t = nextStage(s, *s.stage("validate"), rec, visits, passedIs(&passed));
        if (v < 3) { EXPECT_EQ(t.next_stage, "generate"); }
        else {
            EXPECT_EQ(t.next_stage, "");
            EXPECT_EQ(t.status, "exhausted");      // publish refused by requires, generate by its cap
            ASSERT_EQ(t.reasons.size(), 2u);
            EXPECT_NE(t.reasons[1].second.find("max_visits"), std::string::npos);
        }
    }
    passed = true;
    auto t = nextStage(s, *s.stage("validate"), rec, visits, passedIs(&passed));
    EXPECT_EQ(t.next_stage, "publish");
}

TEST(ShapeTransition, ARequiresThatDoesNotEvaluateIsNotTrue) {
    auto cfg = parseOk(kSketch);
    const auto& s = cfg.shapes[0];
    Record rec(s);
    rec.setInputs({{"raw_request", "\"r\""}});
    rec.commit(*s.stage("parse"), 1, {{"parsed_spec", R"({"constraints":[],"target":"t"})"}});
    rec.commit(*s.stage("generate"), 1, {{"candidate_code", "\"c\""}});
    rec.commit(*s.stage("validate"), 1, {{"validation_passed", "true"}, {"validation_errors", "[]"}});
    ClauseEvaluator broken = [](const std::string&, const std::map<std::string, std::string>&) {
        return ClauseVerdict{false, "a division by zero"};
    };
    auto e = eligibilityOf(*s.stage("publish"), rec, 0, broken);
    EXPECT_FALSE(e.eligible);
    EXPECT_FALSE(e.capped);
    EXPECT_NE(e.reason.find("did not evaluate"), std::string::npos);
    // A read that is unset makes a stage ineligible before any clause runs.
    Record empty(s);
    e = eligibilityOf(*s.stage("publish"), empty, 0, broken);
    EXPECT_NE(e.reason.find("is not set"), std::string::npos);
}

// --- the property -----------------------------------------------------------------

namespace {

// A random shape that loads: stages s0..sN-1 in a line, s(N-1) terminal, each
// writing its own fields; back edges only into capped stages; reads drawn from
// earlier stages' fields and the entry field.
std::optional<ShapeDecl> randomShape(std::mt19937& rng, bool invalidate) {
    std::uniform_int_distribution<int> n_d(2, 6), coin(0, 1), cap_d(1, 3);
    const int n = n_d(rng);
    std::string fields = R"("in":{"type":"string"})";
    std::vector<std::vector<std::string>> owns(n);
    std::vector<std::string> names{"in"};
    for (int i = 0; i < n; ++i) {
        int k = 1 + coin(rng);
        for (int j = 0; j < k; ++j) {
            std::string f = "f" + std::to_string(i) + "_" + std::to_string(j);
            owns[i].push_back(f);
            fields += ",\"" + f + "\":{\"type\":\"string\"}";
        }
    }
    std::vector<int> caps(n, 0);
    for (int i = 0; i < n; ++i) if (coin(rng)) caps[i] = cap_d(rng);
    std::string stages;
    std::vector<std::string> earlier{"in"};
    for (int i = 0; i < n; ++i) {
        std::vector<std::string> reads, opt, next;
        for (const auto& f : earlier) {
            int r = std::uniform_int_distribution<int>(0, 3)(rng);
            if (r == 0) reads.push_back(f); else if (r == 1) opt.push_back(f);
        }
        if (i + 1 < n) next.push_back("s" + std::to_string(i + 1));
        for (int j = 0; j <= i && i + 1 < n; ++j)
            if (caps[j] > 0 && coin(rng)) next.push_back("s" + std::to_string(j));
        if (i + 1 < n && coin(rng)) std::reverse(next.begin(), next.end());
        auto list = [](const std::vector<std::string>& v) {
            std::string out = "[";
            for (size_t k = 0; k < v.size(); ++k) out += (k ? ",\"" : "\"") + v[k] + "\"";
            return out + "]";
        };
        if (!stages.empty()) stages += ",";
        stages += "\"s" + std::to_string(i) + "\":{\"actor\":\"fn:f" + std::to_string(i) + "\",\"reads\":" + list(reads) +
                  ",\"optional_reads\":" + list(opt) + ",\"writes\":" + list(owns[i]);
        if (!next.empty()) stages += ",\"next\":" + list(next);
        if (caps[i] > 0) stages += ",\"max_visits\":" + std::to_string(caps[i]);
        if (coin(rng) && i > 0) stages += ",\"requires\":[\"gate\"]";
        stages += "}";
        for (const auto& f : owns[i]) earlier.push_back(f);
    }
    std::string text = R"({"S":{"entry":"s0","terminal":["s)" + std::to_string(n - 1) + R"("],"invalidate_downstream":)" +
                       (invalidate ? "true" : "false") + R"(,"fields":{)" + fields + R"(},"stages":{)" + stages + "}}}";
    ShapesConfig cfg;
    if (parseShapesSection(text, cfg)) return std::nullopt;
    const auto& sh = cfg.shapes[0];
    auto why = validateShape(sh, [](const std::string&) { return true; },
                             [](const std::string&) { return std::vector<std::string>{}; },
                             [](const std::string&, std::vector<std::string>&, std::string&) { return true; });
    if (!why.empty()) return std::nullopt;
    return sh;
}

}  // namespace

TEST(ShapeProperty, F1toF4OverGeneratedShapes) {
    std::mt19937 rng(20261130);
    int shapes_run = 0, runs_with_invalidation = 0, runs_exhausted = 0, runs_completed = 0;
    for (int iter = 0; iter < 400; ++iter) {
        const bool invalidate = iter % 4 != 0;
        auto sh = randomShape(rng, invalidate);
        if (!sh) continue;
        ++shapes_run;
        Record rec(*sh);
        rec.setInputs({{"in", "\"x\""}});
        std::map<std::string, int> visits;
        std::map<std::string, std::string> last_written;   // F1's oracle
        bool gate = false;
        ClauseEvaluator eval = [&](const std::string&, const std::map<std::string, std::string>&) {
            return ClauseVerdict{gate, ""};
        };
        const StageDecl* cur = sh->stage(sh->entry);
        long long total = 0;
        std::string status;
        while (true) {
            gate = std::uniform_int_distribution<int>(0, 2)(rng) != 0;
            // F2: a stage runs only when it is eligible.
            Eligibility e = eligibilityOf(*cur, rec, visits[cur->name], eval);
            if (!e.eligible) { status = e.capped ? "exhausted" : "stuck"; break; }
            const int v = ++visits[cur->name];
            ++total;
            // F3 on every visit: a run past its bound would otherwise never end
            // (a mutant that ignores max_visits hung this test until it was).
            ASSERT_LE(total, visitBound(*sh)) << "a run passed the bound its caps set";
            std::map<std::string, std::string> writes;
            for (const auto& w : cur->writes) {
                writes[w] = "\"" + cur->name + "#" + std::to_string(v) + "\"";
                last_written[w] = writes[w];
            }
            auto inv = rec.commit(*cur, v, writes);
            if (!inv.empty()) ++runs_with_invalidation;
            for (const auto& i : inv) if (invalidate) last_written.erase(i.field);
            // F1: every set field holds what its owner last wrote.
            for (const auto& fd : sh->fields) {
                const FieldState* fs = rec.get(fd.name);
                if (!fs->set || fd.name == "in") continue;
                ASSERT_EQ(fs->writer, fd.owner) << fd.name;
                ASSERT_EQ(fs->value, last_written[fd.name]) << fd.name;
            }
            // F4: with invalidation on, nothing set is stale.
            std::string which;
            if (invalidate) { ASSERT_FALSE(rec.anyStale(&which)) << which; }
            if (sh->isTerminal(cur->name)) { status = "completed"; break; }
            auto t = nextStage(*sh, *cur, rec, visits, eval);
            if (t.next_stage.empty()) { status = t.status; break; }
            cur = sh->stage(t.next_stage);
        }
        // F3: the caps bound the run.
        ASSERT_LE(total, visitBound(*sh));
        if (status == "exhausted") ++runs_exhausted;
        if (status == "completed") ++runs_completed;
    }
    // Controls: the generator produced shapes, and the runs exercised the
    // branches the properties are about (an invalidation, a cap, a finish).
    EXPECT_GT(shapes_run, 100);
    EXPECT_GT(runs_with_invalidation, 10);
    EXPECT_GT(runs_exhausted, 5);
    EXPECT_GT(runs_completed, 10);
}

// --- the trail (Bundle 23 PR 3) ----------------------------------------------
// PIPELINE_RUN_START records structureJson() and fingerprint(); naab-gov
// replay reads the structure back with parseStructure().

namespace {
std::string replaceOnce(std::string s, const std::string& from, const std::string& to) {
    auto p = s.find(from);
    EXPECT_NE(p, std::string::npos) << from;
    if (p != std::string::npos) s.replace(p, from.size(), to);
    return s;
}
}  // namespace

TEST(ShapeTrail, StructureRoundTrips) {
    std::vector<ShapeDecl> shapes{parseOk(kSketch).shapes[0]};
    std::mt19937 rng(7);
    for (int i = 0; i < 200 && shapes.size() < 60; ++i)
        if (auto s = randomShape(rng, i % 2 == 0)) shapes.push_back(*s);
    ASSERT_GE(shapes.size(), 30u);
    for (const auto& s : shapes) {
        const std::string text = structureJson(s);
        ShapeDecl back;
        auto err = parseStructure(text, back);
        ASSERT_FALSE(err.has_value()) << *err << "\n" << text;
        EXPECT_EQ(structureJson(back), text);
        for (const auto& st : s.stages) {
            const StageDecl* b = back.stage(st.name);
            ASSERT_NE(b, nullptr);
            EXPECT_EQ(b->requires_clauses.size(), st.requires_clauses.size());
            EXPECT_EQ(actorLabel(*b), actorLabel(st));
        }
    }
}

TEST(ShapeTrail, StructureHoldsNoClauseTextAndNoType) {
    const std::string text = structureJson(parseOk(kSketch).shapes[0]);
    EXPECT_EQ(text.find("validation_passed == true"), std::string::npos);
    EXPECT_EQ(text.find("len(validation_errors)"), std::string::npos);
    EXPECT_EQ(text.find("\"type\""), std::string::npos);
    EXPECT_NE(text.find("\"requires\":1"), std::string::npos) << text;  // the count is kept
}

TEST(ShapeTrail, ParseStructureRefusesWhatNoShapeIs) {
    const std::string good = structureJson(parseOk(kSketch).shapes[0]);
    ShapeDecl out;
    ASSERT_FALSE(parseStructure(good, out).has_value());
    const std::vector<std::pair<std::string, std::string>> bad = {
        {"\"entry\":\"parse\"", "\"entry\":\"nowhere\""},
        {"\"next\":[\"generate\"]", "\"next\":[\"nowhere\"]"},
        {"\"actor\":\"agent:planner\"", "\"actor\":\"planner\""},
        {"\"max_visits\":3", "\"max_visits\":-1"},
        {"\"writes\":[\"parsed_spec\"]", "\"writes\":[\"candidate_code\"]"},   // two writers
        {"\"owner\":\"parse\"", "\"owner\":\"publish\""},                      // owner is not the writer
        {"\"reads\":[\"raw_request\"]", "\"reads\":[\"undeclared\"]"},
    };
    for (const auto& [from, to] : bad) {
        ShapeDecl o;
        EXPECT_TRUE(parseStructure(replaceOnce(good, from, to), o).has_value()) << to;
    }
    ShapeDecl o;
    EXPECT_TRUE(parseStructure("not json", o).has_value());
    EXPECT_TRUE(parseStructure(std::string(40, '[') + std::string(40, ']'), o).has_value());
    EXPECT_TRUE(parseStructure(replaceOnce(good, "\"name\":\"parse\"",
                                           "\"name\":\"" + std::string(200, 'x') + "\""), o).has_value());
}

TEST(ShapeTrail, FingerprintCoversTheWholeDeclaration) {
    const std::string base = kSketch;
    const std::string fp = fingerprint(parseOk(base).shapes[0]);
    EXPECT_EQ(fp.size(), 64u);
    EXPECT_EQ(fingerprint(parseOk(base).shapes[0]), fp);
    const std::vector<std::pair<std::string, std::string>> edits = {
        {"\"validation_passed == true\"]", "\"validation_passed != false\"]"},        // a requires clause
        {"\"validation_passed\": { \"type\": \"bool\" }", "\"validation_passed\": { \"type\": \"int\" }"},
        {"\"allow_extra_fields\": false", "\"allow_extra_fields\": true"},
        {"\"inject_prompt\": true", "\"inject_prompt\": false"},
        {"\"max_visits\": 3", "\"max_visits\": 4"},
        {"\"items\": \"string\" }", "\"items\": \"int\" }"},                          // a nested type
    };
    for (const auto& [from, to] : edits) {
        EXPECT_NE(fingerprint(parseOk(replaceOnce(base, from, to)).shapes[0]), fp) << to;
    }
    // The order fields are written in govern.json is not part of it.
    const std::string reordered = replaceOnce(
        replaceOnce(base, "\"final_artifact\":    { \"type\": \"string\", \"non_empty\": true }",
                    "\"final_artifact\":    { \"non_empty\": true, \"type\": \"string\" }"),
        "\"allow_extra_fields\": false,\n    \"inject_prompt\": true,",
        "\"inject_prompt\": true,\n    \"allow_extra_fields\": false,");
    EXPECT_EQ(fingerprint(parseOk(reordered).shapes[0]), fp);
}
