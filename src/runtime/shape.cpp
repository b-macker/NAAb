// Pipeline shapes (Bundle 23 PR 2): the pure core. See include/naab/shape.h.
#include "naab/shape.h"
#include "naab/shape_vm_hooks.h"

#include "naab/bounded_jsonl.h"
#include "naab/crypto_utils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <deque>
#include <fmt/core.h>

namespace naab {
namespace shape {

using json = nlohmann::json;

namespace {

// A key starting with "_" is the operator's annotation, as everywhere in
// govern.json (the template's _comment_* keys, its _example_* shape): skipped
// at every level. A skipped stage or field fails closed -- a `next` or a
// `writes` that names it is refused at load.
bool isAnnotation(const std::string& k) { return !k.empty() && k[0] == '_'; }

std::optional<json> parseText(const std::string& text) {
    try {
        return json::parse(text);
    } catch (const json::exception&) {
        return std::nullopt;
    }
}

bool matches(const json& v, ValueType t) {
    switch (t) {
        case ValueType::Any:    return true;
        case ValueType::String: return v.is_string();
        case ValueType::Int:    return v.is_number_integer();
        case ValueType::Float:  return v.is_number_float();
        case ValueType::Number: return v.is_number();
        case ValueType::Bool:   return v.is_boolean();
        case ValueType::Array:  return v.is_array();
        case ValueType::Dict:   return v.is_object();
        case ValueType::Never:  return false;
    }
    return false;
}

bool emptyValue(const json& v) {
    if (v.is_string()) return v.get_ref<const std::string&>().empty();
    if (v.is_array() || v.is_object()) return v.empty();
    return false;  // a number, a boolean, null: non_empty is not about them
}

std::string child(const std::string& path, const std::string& key) {
    return path.empty() ? key : path + "." + key;
}

std::optional<ValueError> check(const json& v, const ValueSpec& spec, bool allow_extra,
                                const std::string& path) {
    if (!matches(v, spec.type)) {
        return ValueError{ValueError::Kind::WrongType, path, valueTypeName(spec.type), v.type_name()};
    }
    if (spec.non_empty && emptyValue(v)) {
        return ValueError{ValueError::Kind::Empty, path, valueTypeName(spec.type), v.type_name()};
    }
    if (v.is_array() && spec.items) {
        for (size_t i = 0; i < v.size(); ++i) {
            if (auto e = check(v[i], *spec.items, allow_extra, path + "[" + std::to_string(i) + "]"))
                return e;
        }
    }
    if (v.is_object() && spec.has_keys) {
        for (const auto& [key, sub] : spec.keys) {
            auto it = v.find(key);
            if (it == v.end()) return ValueError{ValueError::Kind::MissingKey, path, key, "object"};
            if (auto e = check(*it, sub, allow_extra, child(path, key))) return e;
        }
        if (!allow_extra) {
            for (auto it = v.begin(); it != v.end(); ++it) {
                bool declared = std::any_of(spec.keys.begin(), spec.keys.end(),
                                            [&](const auto& k) { return k.first == it.key(); });
                if (!declared) return ValueError{ValueError::Kind::ExtraKey, path, it.key(), "object"};
            }
        }
    }
    return std::nullopt;
}

json dropFrom(const json& v, const ValueSpec& spec) {
    if (v.is_array() && spec.items) {
        json out = json::array();
        for (const auto& item : v) out.push_back(dropFrom(item, *spec.items));
        return out;
    }
    if (v.is_object() && spec.has_keys) {
        json out = json::object();
        for (const auto& [key, sub] : spec.keys) {
            auto it = v.find(key);
            if (it != v.end()) out[key] = dropFrom(*it, sub);
        }
        return out;
    }
    return v;
}

// A spec in govern.json: a type name, or an object {type, non_empty, items, keys}.
std::optional<std::string> parseSpec(const json& j, ValueSpec& out, const std::string& where) {
    if (j.is_string()) {
        auto t = parseShapeType(j.get<std::string>());
        if (!t) return where + ": unknown type \"" + j.get<std::string>() + "\"";
        out.type = *t;
        return std::nullopt;
    }
    if (!j.is_object()) return where + " must be a type name or an object";
    for (auto it = j.begin(); it != j.end(); ++it) {
        const std::string& k = it.key();
        if (isAnnotation(k)) continue;
        if (k != "type" && k != "non_empty" && k != "items" && k != "keys" &&
            k != "required_at_entry" && k != "immutable") {
            return where + ": unknown key \"" + k + "\"";
        }
    }
    auto tt = j.find("type");
    if (tt == j.end() || !tt->is_string()) return where + ".type must be a type name";
    auto t = parseShapeType(tt->get<std::string>());
    if (!t) return where + ": unknown type \"" + tt->get<std::string>() + "\"";
    out.type = *t;
    if (auto ne = j.find("non_empty"); ne != j.end()) {
        if (!ne->is_boolean()) return where + ".non_empty must be true or false";
        out.non_empty = ne->get<bool>();
    }
    if (auto it = j.find("items"); it != j.end()) {
        if (out.type != ValueType::Array) return where + ".items is only for type \"array\"";
        auto sub = std::make_shared<ValueSpec>();
        if (auto e = parseSpec(*it, *sub, where + ".items")) return e;
        out.items = sub;
    }
    if (auto kt = j.find("keys"); kt != j.end()) {
        if (out.type != ValueType::Dict) return where + ".keys is only for type \"dict\"";
        if (!kt->is_object()) return where + ".keys must be an object";
        out.has_keys = true;
        for (auto it = kt->begin(); it != kt->end(); ++it) {
            ValueSpec sub;
            if (auto e = parseSpec(it.value(), sub, where + ".keys." + it.key())) return e;
            out.keys.emplace_back(it.key(), sub);
        }
    }
    return std::nullopt;
}

std::optional<std::string> stringList(const json& j, const std::string& where,
                                      std::vector<std::string>& out, bool allow_single) {
    if (allow_single && j.is_string()) { out.push_back(j.get<std::string>()); return std::nullopt; }
    if (!j.is_array()) return where + " must be a list of strings";
    for (const auto& e : j) {
        if (!e.is_string()) return where + " must be a list of strings";
        out.push_back(e.get<std::string>());
    }
    return std::nullopt;
}

std::optional<std::string> parseStage(const std::string& name, const json& j, StageDecl& st,
                                      const std::string& where) {
    if (!j.is_object()) return where + " must be an object";
    static const std::set<std::string> kKeys = {"actor", "reads", "optional_reads", "writes", "next",
                                                "max_visits", "requires", "ensures", "validates"};
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (isAnnotation(it.key())) continue;
        if (!kKeys.count(it.key())) return where + ": unknown key \"" + it.key() + "\"";
    }
    st.name = name;
    auto a = j.find("actor");
    if (a == j.end() || !a->is_string()) return where + ".actor must be \"agent:NAME\" or \"fn:NAME\"";
    const std::string actor = a->get<std::string>();
    if (actor.rfind("agent:", 0) == 0 && actor.size() > 6) {
        st.actor_kind = StageDecl::ActorKind::Agent;
        st.actor = actor.substr(6);
    } else if (actor.rfind("fn:", 0) == 0 && actor.size() > 3) {
        st.actor_kind = StageDecl::ActorKind::Fn;
        st.actor = actor.substr(3);
    } else {
        return where + ".actor must be \"agent:NAME\" or \"fn:NAME\"";
    }
    for (const auto& [key, vec] : std::vector<std::pair<const char*, std::vector<std::string>*>>{
             {"reads", &st.reads}, {"optional_reads", &st.optional_reads},
             {"writes", &st.writes}, {"next", &st.next}}) {
        if (auto it = j.find(key); it != j.end()) {
            if (auto e = stringList(*it, where + "." + key, *vec, false)) return e;
        }
    }
    if (auto it = j.find("max_visits"); it != j.end()) {
        if (!it->is_number_integer() || it->get<long long>() < 1 || it->get<long long>() > 1000000)
            return where + ".max_visits must be a whole number from 1";
        st.max_visits = static_cast<int>(it->get<long long>());
    }
    if (auto it = j.find("requires"); it != j.end()) {
        if (auto e = stringList(*it, where + ".requires", st.requires_clauses, true)) return e;
    }
    if (auto it = j.find("ensures"); it != j.end()) {
        if (auto e = stringList(*it, where + ".ensures", st.ensures_clauses, true)) return e;
    }
    if (auto it = j.find("validates"); it != j.end()) {
        const std::string vw = where + ".validates";
        if (!it->is_object()) return vw + " must be an object with \"stage\" and \"field\"";
        static const std::set<std::string> kVKeys = {"stage", "field", "detail", "evidence"};
        for (auto vi = it->begin(); vi != it->end(); ++vi) {
            if (isAnnotation(vi.key())) continue;
            if (!kVKeys.count(vi.key())) return vw + ": unknown key \"" + vi.key() + "\"";
            if (!vi->is_string() || vi->get_ref<const std::string&>().empty())
                return vw + "." + vi.key() + " must be a name";
        }
        auto name_of = [&](const char* k) {
            auto f = it->find(k);
            return f == it->end() ? std::string() : f->get<std::string>();
        };
        StageDecl::Validates v;
        v.stage = name_of("stage");
        v.field = name_of("field");
        v.detail = name_of("detail");
        v.evidence = name_of("evidence");
        if (v.stage.empty() || v.field.empty())
            return vw + " needs \"stage\" (the agent stage it judges) and \"field\" (a bool field this stage writes)";
        st.validates = std::move(v);
    }
    return std::nullopt;
}

std::optional<std::string> parseShape(const std::string& name, const json& j, ShapeDecl& sh) {
    const std::string where = "shapes." + name;
    static const std::set<std::string> kKeys = {"entry", "terminal", "allow_extra_fields",
                                                "inject_prompt", "invalidate_downstream",
                                                "fields", "stages"};
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (isAnnotation(it.key())) continue;
        if (!kKeys.count(it.key())) return where + ": unknown key \"" + it.key() + "\"";
    }
    sh.name = name;
    auto e = j.find("entry");
    if (e == j.end() || !e->is_string()) return where + ".entry must name a stage";
    sh.entry = e->get<std::string>();
    auto t = j.find("terminal");
    if (t == j.end()) return where + ".terminal must list the stages a run ends at";
    if (auto err = stringList(*t, where + ".terminal", sh.terminal, true)) return err;
    if (sh.terminal.empty()) return where + ".terminal must list the stages a run ends at";
    for (const auto& [key, flag] : std::vector<std::pair<const char*, bool*>>{
             {"allow_extra_fields", &sh.allow_extra_fields},
             {"inject_prompt", &sh.inject_prompt},
             {"invalidate_downstream", &sh.invalidate_downstream}}) {
        if (auto it = j.find(key); it != j.end()) {
            if (!it->is_boolean()) return where + "." + key + " must be true or false";
            *flag = it->get<bool>();
        }
    }
    auto f = j.find("fields");
    if (f == j.end() || !f->is_object() || f->empty()) return where + ".fields must declare the record's fields";
    for (auto it = f->begin(); it != f->end(); ++it) {
        if (isAnnotation(it.key())) continue;
        FieldDecl fd;
        fd.name = it.key();
        const std::string fw = where + ".fields." + it.key();
        if (!it->is_object()) return fw + " must be an object with a type";
        if (auto err = parseSpec(*it, fd.spec, fw)) return err;
        if (auto r = it->find("required_at_entry"); r != it->end()) {
            if (!r->is_boolean()) return fw + ".required_at_entry must be true or false";
            fd.required_at_entry = r->get<bool>();
        }
        if (auto r = it->find("immutable"); r != it->end()) {
            if (!r->is_boolean()) return fw + ".immutable must be true or false";
            fd.immutable = r->get<bool>();
        }
        sh.fields.push_back(std::move(fd));
    }
    auto s = j.find("stages");
    if (s == j.end() || !s->is_object() || s->empty()) return where + ".stages must declare the stages";
    for (auto it = s->begin(); it != s->end(); ++it) {
        if (isAnnotation(it.key())) continue;
        StageDecl st;
        if (auto err = parseStage(it.key(), *it, st, where + ".stages." + it.key())) return err;
        sh.stages.push_back(std::move(st));
    }
    // Owners: the stage that writes each field (two writers are a load refusal,
    // in validateShape; the first is recorded here).
    for (const auto& st : sh.stages) {
        for (const auto& w : st.writes) {
            for (auto& fd : sh.fields) {
                if (fd.name == w && fd.owner.empty()) fd.owner = st.name;
            }
        }
    }
    return std::nullopt;
}

}  // namespace

// ---------------------------------------------------------------------------

const char* valueTypeName(ValueType t) {
    switch (t) {
        case ValueType::Any:    return "any";
        case ValueType::String: return "string";
        case ValueType::Int:    return "int";
        case ValueType::Float:  return "float";
        case ValueType::Number: return "number";
        case ValueType::Bool:   return "bool";
        case ValueType::Array:  return "array";
        case ValueType::Dict:   return "dict";
        case ValueType::Never:  return "never";
    }
    return "any";
}

std::optional<ValueType> parseShapeType(const std::string& n) {
    if (n == "string") return ValueType::String;
    if (n == "int") return ValueType::Int;
    if (n == "float") return ValueType::Float;
    if (n == "number") return ValueType::Number;
    if (n == "bool") return ValueType::Bool;
    if (n == "array") return ValueType::Array;
    if (n == "dict") return ValueType::Dict;
    if (n == "any") return ValueType::Any;
    return std::nullopt;
}

ValueType parseContractType(const std::string& n) {
    if (n == "string") return ValueType::String;
    if (n == "number") return ValueType::Number;
    if (n == "boolean") return ValueType::Bool;
    if (n == "array") return ValueType::Array;
    if (n == "object") return ValueType::Dict;
    return ValueType::Never;
}

std::string jsonTypeNameOf(const std::string& text) {
    auto v = parseText(text);
    return v ? std::string(v->type_name()) : std::string("discarded");
}

bool valueTypeMatches(const std::string& text, ValueType t) {
    auto v = parseText(text);
    return v && matches(*v, t);
}

bool hasKey(const std::string& text, const std::string& key) {
    auto v = parseText(text);
    return v && v->is_object() && v->contains(key);
}

std::optional<std::string> member(const std::string& text, const std::string& key) {
    auto v = parseText(text);
    if (!v || !v->is_object()) return std::nullopt;
    auto it = v->find(key);
    if (it == v->end()) return std::nullopt;
    return it->dump();
}

std::optional<ValueError> checkValue(const std::string& text, const ValueSpec& spec,
                                     bool allow_extra, const std::string& path) {
    auto v = parseText(text);
    if (!v) return ValueError{ValueError::Kind::NotJson, path, valueTypeName(spec.type), "discarded"};
    return check(*v, spec, allow_extra, path);
}

std::string dropUndeclared(const std::string& text, const ValueSpec& spec) {
    auto v = parseText(text);
    if (!v) return text;
    return dropFrom(*v, spec).dump();
}

std::string describe(const ValueError& e) {
    const std::string at = e.path.empty() ? std::string("the value") : "'" + e.path + "'";
    switch (e.kind) {
        case ValueError::Kind::NotJson:    return at + " is not valid JSON";
        case ValueError::Kind::WrongType:  return at + " must be " + e.expected + ", got " + e.got;
        case ValueError::Kind::Empty:      return at + " must not be empty";
        case ValueError::Kind::MissingKey: return at + " is missing key '" + e.expected + "'";
        // The key is the actor's (or the program's) text, and a refusal's
        // message is recorded in telemetry, where only hashes may appear (F7):
        // its name is not shown.
        case ValueError::Kind::ExtraKey:   return at + " has a key the shape does not declare (its name is not shown)";
    }
    return at + " is not valid";
}

std::string schemaText(const ValueSpec& spec) {
    std::string base;
    switch (spec.type) {
        case ValueType::Any:    base = "any JSON value"; break;
        case ValueType::String: base = "string"; break;
        case ValueType::Int:    base = "integer"; break;
        case ValueType::Float:  base = "number with a fraction"; break;
        case ValueType::Number: base = "number"; break;
        case ValueType::Bool:   base = "true or false"; break;
        case ValueType::Array:
            base = spec.items ? "list of " + schemaText(*spec.items) : "list";
            break;
        case ValueType::Dict: {
            if (!spec.has_keys) { base = "object"; break; }
            base = "object with keys: ";
            for (size_t i = 0; i < spec.keys.size(); ++i) {
                if (i) base += ", ";
                base += spec.keys[i].first + " (" + schemaText(spec.keys[i].second) + ")";
            }
            if (spec.keys.empty()) base = "object with no keys";
            break;
        }
        case ValueType::Never:  base = "nothing"; break;
    }
    // A list or object says "non-empty" before its contents: written after
    // them, it read as one of the object's keys ("object with keys: goal
    // (string), id (integer), non-empty"). Bundle 23 PR 4.
    if (spec.non_empty) {
        if (spec.type == ValueType::Array || spec.type == ValueType::Dict) base = "non-empty " + base;
        else base += ", non-empty";
    }
    return base;
}

std::optional<std::string> parseCanonical(const std::string& text, int max_depth, std::string& why) {
    if (!naab::evidence::jsonNestingWithin(text, max_depth)) {
        why = "it nests deeper than " + std::to_string(max_depth) + " levels";
        return std::nullopt;
    }
    try {
        auto v = json::parse(text);
        return v.dump();
    } catch (const json::parse_error&) {
        why = "it is not valid JSON";
    } catch (const json::type_error&) {
        why = "it is not valid UTF-8";
    } catch (const json::exception&) {
        why = "it is not valid JSON";
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------

const FieldDecl* ShapeDecl::field(const std::string& n) const {
    for (const auto& f : fields) if (f.name == n) return &f;
    return nullptr;
}
const StageDecl* ShapeDecl::stage(const std::string& n) const {
    for (const auto& s : stages) if (s.name == n) return &s;
    return nullptr;
}
bool ShapeDecl::isTerminal(const std::string& n) const {
    return std::find(terminal.begin(), terminal.end(), n) != terminal.end();
}
const ShapeDecl* ShapesConfig::find(const std::string& n) const {
    for (const auto& s : shapes) if (s.name == n) return &s;
    return nullptr;
}
bool ShapesConfig::namesAgent(const std::string& agent) const {
    for (const auto& s : shapes)
        for (const auto& st : s.stages)
            if (st.actor_kind == StageDecl::ActorKind::Agent && st.actor == agent) return true;
    return false;
}

std::optional<std::string> parseShapesSection(const std::string& section_json, ShapesConfig& out) {
    auto j = parseText(section_json);
    if (!j || !j->is_object()) return std::string("shapes must be an object");
    out = ShapesConfig{};
    out.present = true;
    for (auto it = j->begin(); it != j->end(); ++it) {
        const std::string& k = it.key();
        if (isAnnotation(k)) continue;
        // level, exclusive_actors and rationale are settings only when their
        // value is text or a switch: every shape is an object, so a shape named
        // "level" stays a shape (the capabilities.functions.level precedent).
        if (k == "level" && it->is_string()) { out.level = it->get<std::string>(); out.level_set = true; continue; }
        if (k == "exclusive_actors" && it->is_boolean()) { out.exclusive_actors = it->get<bool>(); continue; }
        if (k == "rationale" && it->is_string()) { out.rationale = it->get<std::string>(); continue; }
        if (!it->is_object()) {
            if (k == "level") return std::string("shapes.level must be an enforcement level name");
            if (k == "exclusive_actors") return std::string("shapes.exclusive_actors must be true or false");
            if (k == "rationale") return std::string("shapes.rationale must be text");
            return "shapes." + k + " must be an object (a shape)";
        }
        ShapeDecl sh;
        if (auto e = parseShape(k, *it, sh)) return e;
        out.shapes.push_back(std::move(sh));
    }
    return std::nullopt;
}

std::vector<std::string> validateShape(
    const ShapeDecl& sh,
    const std::function<bool(const std::string&)>& agent_exists,
    const std::function<std::vector<std::string>(const std::string&)>& agent_contract_fields,
    const std::function<bool(const std::string&, std::vector<std::string>&, std::string&)>& clause_check) {
    std::vector<std::string> why;
    const std::string where = "shapes." + sh.name;
    auto stage_exists = [&](const std::string& n) { return sh.stage(n) != nullptr; };

    // --- the graph ---
    if (!stage_exists(sh.entry)) why.push_back(where + ".entry names no stage: \"" + sh.entry + "\"");
    for (const auto& t : sh.terminal)
        if (!stage_exists(t)) why.push_back(where + ".terminal names no stage: \"" + t + "\"");
    for (const auto& st : sh.stages) {
        const std::string sw = where + ".stages." + st.name;
        const bool term = sh.isTerminal(st.name);
        if (term && !st.next.empty()) why.push_back(sw + " is terminal and has a next");
        if (!term && st.next.empty()) why.push_back(sw + " is not terminal and has no next");
        for (const auto& n : st.next)
            if (!stage_exists(n)) why.push_back(sw + ".next names no stage: \"" + n + "\"");
    }
    if (!why.empty()) return why;   // the walks below need a well-formed graph

    std::set<std::string> reach;    // from entry
    {
        std::deque<std::string> q{sh.entry};
        while (!q.empty()) {
            auto n = q.front(); q.pop_front();
            if (!reach.insert(n).second) continue;
            for (const auto& m : sh.stage(n)->next) q.push_back(m);
        }
    }
    std::set<std::string> ends;     // can reach a terminal
    {
        bool grew = true;
        for (const auto& t : sh.terminal) ends.insert(t);
        while (grew) {
            grew = false;
            for (const auto& st : sh.stages) {
                if (ends.count(st.name)) continue;
                for (const auto& n : st.next)
                    if (ends.count(n)) { ends.insert(st.name); grew = true; break; }
            }
        }
    }
    for (const auto& st : sh.stages) {
        if (!reach.count(st.name)) why.push_back(where + ".stages." + st.name + " cannot be reached from the entry");
        if (!ends.count(st.name)) why.push_back(where + ".stages." + st.name + " cannot reach a terminal stage");
    }
    // A cycle among the uncapped stages would let a run go round forever: every
    // cycle must pass a stage with max_visits.
    {
        std::map<std::string, int> color;   // 0 white, 1 grey, 2 black
        std::string cycle_at;
        std::function<bool(const std::string&)> dfs = [&](const std::string& n) -> bool {
            color[n] = 1;
            for (const auto& m : sh.stage(n)->next) {
                if (sh.stage(m)->max_visits > 0) continue;
                if (color[m] == 1) { cycle_at = m; return true; }
                if (color[m] == 0 && dfs(m)) return true;
            }
            color[n] = 2;
            return false;
        };
        for (const auto& st : sh.stages) {
            if (st.max_visits > 0 || color[st.name] != 0) continue;
            if (dfs(st.name)) {
                why.push_back(where + ": the stages form a cycle through \"" + cycle_at +
                              "\" with no max_visits on it, so a run could go round forever");
                break;
            }
        }
    }

    // --- the fields ---
    std::map<std::string, std::vector<std::string>> writers;
    for (const auto& st : sh.stages) {
        const std::string sw = where + ".stages." + st.name;
        for (const auto* list : {&st.reads, &st.optional_reads, &st.writes})
            for (const auto& f : *list)
                if (!sh.field(f)) why.push_back(sw + " names an undeclared field: \"" + f + "\"");
        for (const auto& w : st.writes) writers[w].push_back(st.name);
        for (const auto& r : st.reads)
            if (std::find(st.optional_reads.begin(), st.optional_reads.end(), r) != st.optional_reads.end())
                why.push_back(sw + " lists \"" + r + "\" in both reads and optional_reads");
    }
    for (const auto& [f, ws] : writers)
        if (ws.size() > 1) why.push_back(where + ".fields." + f + " has two writers: " + ws[0] + " and " + ws[1]);
    for (const auto& fd : sh.fields) {
        const std::string fw = where + ".fields." + fd.name;
        const bool owned = writers.count(fd.name) > 0;
        if (fd.required_at_entry && owned)
            why.push_back(fw + " is required_at_entry but a stage writes it (" + writers[fd.name][0] + ")");
        if (fd.immutable && owned) {
            const StageDecl* own = sh.stage(writers[fd.name][0]);
            for (const auto* list : {&own->reads, &own->optional_reads}) {
                for (const auto& r : *list) {
                    const FieldDecl* rf = sh.field(r);
                    if (!rf) continue;
                    const bool r_owned = writers.count(r) > 0;
                    const bool r_immutable = !r_owned || rf->immutable;  // entry fields are fixed
                    if (!r_immutable)
                        why.push_back(fw + " is immutable but its stage " + own->name +
                                      " reads \"" + r + "\", which can change");
                }
            }
        }
    }

    // --- the actors ---
    for (const auto& st : sh.stages) {
        if (st.actor_kind != StageDecl::ActorKind::Agent) continue;
        const std::string sw = where + ".stages." + st.name;
        if (!agent_exists(st.actor)) {
            why.push_back(sw + ".actor names no agent: \"" + st.actor + "\"");
            continue;
        }
        if (!sh.allow_extra_fields) {
            for (const auto& rf : agent_contract_fields(st.actor))
                if (std::find(st.writes.begin(), st.writes.end(), rf) == st.writes.end())
                    why.push_back(sw + ": agent " + st.actor + "'s output_contract requires \"" + rf +
                                  "\", which this stage does not write, so no reply could pass");
        }
    }

    // --- what a stage validates (decision 33, A266) ---
    for (const auto& st : sh.stages) {
        if (!st.validates) continue;
        const auto& v = *st.validates;
        const std::string vw = where + ".stages." + st.name + ".validates";
        const StageDecl* judged = sh.stage(v.stage);
        if (!judged)
            why.push_back(vw + ".stage names no stage: \"" + v.stage + "\"");
        else if (judged->name == st.name)
            why.push_back(vw + ".stage is this stage: a stage cannot validate its own output");
        else if (judged->actor_kind != StageDecl::ActorKind::Agent)
            why.push_back(vw + ".stage \"" + v.stage +
                          "\" is not an agent stage: a validation is recorded on an agent's handle");
        auto written_field = [&](const char* role, const std::string& f, ValueType t, const char* tname) {
            if (f.empty()) return;
            const FieldDecl* fd = sh.field(f);
            if (!fd) {
                why.push_back(vw + "." + role + " names an undeclared field: \"" + f + "\"");
                return;
            }
            if (fd->spec.type != t) why.push_back(vw + "." + role + " \"" + f + "\" is not a " + tname + " field");
            if (std::find(st.writes.begin(), st.writes.end(), f) == st.writes.end())
                why.push_back(vw + "." + role + " \"" + f + "\" is not a field this stage writes");
        };
        written_field("field", v.field, ValueType::Bool, "bool");
        written_field("detail", v.detail, ValueType::String, "string");
        written_field("evidence", v.evidence, ValueType::Int, "int");
    }

    // --- the clauses ---
    for (const auto& st : sh.stages) {
        const std::string sw = where + ".stages." + st.name;
        for (const auto* list : {&st.requires_clauses, &st.ensures_clauses}) {
            for (const auto& c : *list) {
                std::vector<std::string> names;
                std::string reason;
                if (!clause_check(c, names, reason)) {
                    why.push_back(sw + ": clause \"" + c + "\" is refused: " + reason);
                    continue;
                }
                for (const auto& n : names) {
                    if (n == "len" || n == "type" || n == "typeof") continue;
                    if (!sh.field(n)) why.push_back(sw + ": clause \"" + c + "\" reads \"" + n + "\", which is not a field");
                }
            }
        }
    }
    return why;
}

// ---------------------------------------------------------------------------

Record::Record(const ShapeDecl& shape) : shape_(shape) {
    for (const auto& f : shape.fields) fields_[f.name] = FieldState{};
}

const FieldState* Record::get(const std::string& f) const {
    auto it = fields_.find(f);
    return it == fields_.end() ? nullptr : &it->second;
}
bool Record::isSet(const std::string& f) const {
    auto* s = get(f);
    return s && s->set;
}

std::string Record::readsObject(const StageDecl& st) const {
    json obj = json::object();
    auto add = [&](const std::string& f) {
        auto* s = get(f);
        if (s && s->set) {
            if (auto v = parseText(s->value)) obj[f] = *v;
        }
    };
    for (const auto& f : st.reads) add(f);
    for (const auto& f : st.optional_reads) add(f);
    return obj.dump();
}

std::map<std::string, std::string> Record::clauseScope() const {
    std::map<std::string, std::string> out;
    for (const auto& [name, s] : fields_) out[name] = s.set ? s.value : "null";
    return out;
}

void Record::setInputs(const std::map<std::string, std::string>& values) {
    for (const auto& [f, v] : values) {
        auto& s = fields_[f];
        s.set = true;
        s.value = v;
        s.version = 1;
        s.writer = "inputs";
        s.writer_visit = 0;
        s.derived_from.clear();
        s.inputs.clear();
        s.stale = false;
    }
}

bool Record::rewritesImmutable(const StageDecl& st, std::string* which) const {
    for (const auto& w : st.writes) {
        const FieldDecl* fd = shape_.field(w);
        auto* s = get(w);
        if (fd && fd->immutable && s && s->version > 0) {
            if (which) *which = w;
            return true;
        }
    }
    return false;
}

std::vector<Invalidation> Record::commit(const StageDecl& st, int visit,
                                         const std::map<std::string, std::string>& writes) {
    // What the visit read (each set read, at its version) and, closed over what
    // those were derived from, everything the new values are derived from.
    std::set<std::pair<std::string, int>> inputs, prov;
    auto take = [&](const std::string& f) {
        auto* s = get(f);
        if (!s || !s->set) return;
        inputs.insert({f, s->version});
        prov.insert({f, s->version});
        prov.insert(s->derived_from.begin(), s->derived_from.end());
    };
    for (const auto& f : st.reads) take(f);
    for (const auto& f : st.optional_reads) take(f);

    std::set<std::string> written(st.writes.begin(), st.writes.end());
    std::vector<Invalidation> out;
    std::set<std::string> hit;
    // First: a field whose visit read an older version of a field written now.
    for (const auto& w : st.writes) {
        const auto& ws = fields_[w];
        if (ws.version == 0) continue;              // nothing replaced
        for (auto& [g, gs] : fields_) {
            if (!gs.set || written.count(g) || hit.count(g)) continue;
            bool read_old = false;
            for (const auto& [rf, rv] : gs.inputs)
                if (rf == w && rv <= ws.version) { read_old = true; break; }
            if (!read_old) continue;
            if (prov.count({g, gs.version})) continue;   // the new value answers g
            out.push_back({g, gs.version, w, ws.version});
            hit.insert(g);
        }
    }
    // Then, in turn: a field whose visit read one invalidated above.
    for (size_t i = 0; i < out.size(); ++i) {
        const Invalidation cause = out[i];
        for (auto& [g, gs] : fields_) {
            if (!gs.set || written.count(g) || hit.count(g)) continue;
            if (!gs.inputs.count({cause.field, cause.version})) continue;
            out.push_back({g, gs.version, cause.field, cause.version});
            hit.insert(g);
        }
    }
    for (const auto& inv : out) {
        auto& gs = fields_[inv.field];
        if (shape_.invalidate_downstream) {
            gs.set = false;
            gs.value.clear();
            gs.stale = false;
        } else {
            gs.stale = true;
        }
    }
    for (const auto& [w, v] : writes) {
        auto& s = fields_[w];
        s.set = true;
        s.value = v;
        s.version += 1;
        s.writer = st.name;
        s.writer_visit = visit;
        s.inputs = inputs;
        s.derived_from = prov;
        s.stale = false;
    }
    return out;
}

bool Record::freshLocked(const std::string& f, std::map<std::string, int>& memo,
                         std::string* why) const {
    auto m = memo.find(f);
    if (m != memo.end()) return m->second == 1;
    memo[f] = 1;   // a value's inputs are older versions: no cycle can return here
    const auto& gs = fields_.at(f);
    bool fresh = true;
    for (const auto& [x, v] : gs.inputs) {
        auto it = fields_.find(x);
        if (it == fields_.end()) continue;
        const auto& xs = it->second;
        if (x == f) continue;   // its own earlier version: its history
        if (xs.version > v) {
            // Replaced since: fresh only if the replacement was derived from this value.
            if (!xs.derived_from.count({f, gs.version})) {
                if (why) *why = f + " read " + x + " v" + std::to_string(v) + ", now v" + std::to_string(xs.version);
                fresh = false; break;
            }
        } else if (!xs.set || xs.stale || !freshLocked(x, memo, why)) {
            if (why && why->empty()) *why = f + " read " + x + ", which is unset or stale";
            fresh = false; break;
        }
    }
    memo[f] = fresh ? 1 : 0;
    return fresh;
}

bool Record::anyStale(std::string* which) const {
    std::map<std::string, int> memo;
    for (const auto& [g, gs] : fields_) {
        if (!gs.set) continue;
        std::string why;
        if (gs.stale || !freshLocked(g, memo, &why)) {
            if (which) *which = why.empty() ? g + " is marked stale" : why;
            return true;
        }
    }
    return false;
}

std::string Record::toJsonObject() const {
    json obj = json::object();
    for (const auto& [f, s] : fields_) {
        if (!s.set) continue;
        if (auto v = parseText(s.value)) obj[f] = *v;
    }
    return obj.dump();
}

// ---------------------------------------------------------------------------

Eligibility eligibilityOf(const StageDecl& st, const Record& rec, int visits_so_far,
                          const ClauseEvaluator& eval) {
    Eligibility e;
    for (const auto& f : st.reads) {
        if (!rec.isSet(f)) { e.reason = "\"" + f + "\" is not set"; return e; }
    }
    const auto scope = rec.clauseScope();
    for (const auto& c : st.requires_clauses) {
        ClauseVerdict v = eval(c, scope);
        if (!v.holds) {
            e.reason = v.error.empty() ? "requires \"" + c + "\" does not hold"
                                       : "requires \"" + c + "\" did not evaluate: " + v.error;
            return e;
        }
    }
    if (st.max_visits > 0 && visits_so_far >= st.max_visits) {
        e.capped = true;
        e.reason = "max_visits " + std::to_string(st.max_visits) + " reached";
        return e;
    }
    e.eligible = true;
    return e;
}

Transition nextStage(const ShapeDecl& shape, const StageDecl& from, const Record& rec,
                     const std::map<std::string, int>& visits, const ClauseEvaluator& eval) {
    Transition t;
    bool any_capped = false;
    for (const auto& n : from.next) {
        const StageDecl* st = shape.stage(n);
        if (!st) continue;
        auto it = visits.find(n);
        Eligibility e = eligibilityOf(*st, rec, it == visits.end() ? 0 : it->second, eval);
        if (e.eligible) { t.next_stage = n; return t; }
        any_capped = any_capped || e.capped;
        t.reasons.emplace_back(n, e.reason);
    }
    t.status = any_capped ? "exhausted" : "stuck";
    return t;
}

long long visitBound(const ShapeDecl& shape) {
    long long caps = 0, uncapped = 0;
    for (const auto& st : shape.stages) {
        if (st.max_visits > 0) caps += st.max_visits; else ++uncapped;
    }
    return caps + uncapped * (caps + 1);
}

// ---------------------------------------------------------------------------
// The trail (Bundle 23 PR 3)
// ---------------------------------------------------------------------------

std::string actorLabel(const StageDecl& st) {
    return (st.actor_kind == StageDecl::ActorKind::Agent ? "agent:" : "fn:") + st.actor;
}

namespace {

json specObject(const ValueSpec& s) {
    json j = {{"type", valueTypeName(s.type)}, {"non_empty", s.non_empty}};
    if (s.items) j["items"] = specObject(*s.items);
    if (s.has_keys) {
        json k = json::array();
        for (const auto& [n, sp] : s.keys) k.push_back(json::array({n, specObject(sp)}));
        j["keys"] = k;
    }
    return j;
}

json structureObject(const ShapeDecl& s) {
    json j;
    j["name"] = s.name;
    j["entry"] = s.entry;
    j["terminal"] = s.terminal;
    j["invalidate_downstream"] = s.invalidate_downstream;
    json fields = json::array();
    for (const auto& f : s.fields) {
        fields.push_back({{"name", f.name}, {"owner", f.owner}, {"immutable", f.immutable},
                          {"required_at_entry", f.required_at_entry}});
    }
    j["fields"] = fields;
    json stages = json::array();
    for (const auto& st : s.stages) {
        json so = {{"name", st.name}, {"actor", actorLabel(st)}, {"reads", st.reads},
                   {"optional_reads", st.optional_reads}, {"writes", st.writes},
                   {"next", st.next}, {"max_visits", st.max_visits},
                   {"requires", st.requires_clauses.size()},
                   {"ensures", st.ensures_clauses.size()}};
        // Only when declared, so a shape without one keeps its structure and
        // fingerprint byte for byte.
        if (st.validates) {
            json v = {{"stage", st.validates->stage}, {"field", st.validates->field}};
            if (!st.validates->detail.empty()) v["detail"] = st.validates->detail;
            if (!st.validates->evidence.empty()) v["evidence"] = st.validates->evidence;
            so["validates"] = v;
        }
        stages.push_back(so);
    }
    j["stages"] = stages;
    return j;
}

constexpr size_t kTrailMaxNames = 1000;
constexpr size_t kTrailMaxName = 128;

bool trailName(const json& o, const char* key, std::string& out) {
    auto it = o.find(key);
    if (it == o.end() || !it->is_string()) return false;
    const auto& s = it->get_ref<const std::string&>();
    if (s.size() > kTrailMaxName) return false;
    out = s;
    return true;
}

bool trailNames(const json& o, const char* key, std::vector<std::string>& out) {
    auto it = o.find(key);
    if (it == o.end() || !it->is_array() || it->size() > kTrailMaxNames) return false;
    out.clear();
    for (const auto& e : *it) {
        if (!e.is_string() || e.get_ref<const std::string&>().size() > kTrailMaxName) return false;
        out.push_back(e.get<std::string>());
    }
    return true;
}

bool trailBool(const json& o, const char* key, bool& out) {
    auto it = o.find(key);
    if (it == o.end() || !it->is_boolean()) return false;
    out = it->get<bool>();
    return true;
}

bool trailCount(const json& o, const char* key, long long max, long long& out) {
    auto it = o.find(key);
    if (it == o.end() || !it->is_number_integer()) return false;
    const long long v = it->get<long long>();
    if (v < 0 || v > max) return false;
    out = v;
    return true;
}

}  // namespace

std::string structureJson(const ShapeDecl& shape) {
    return structureObject(shape).dump();
}

std::optional<std::string> parseStructure(const std::string& text, ShapeDecl& out) {
    if (text.size() > (1u << 20)) return std::string("the structure is larger than 1 MiB");
    if (!naab::evidence::jsonNestingWithin(text, 16)) return std::string("the structure nests too deep");
    json j;
    try {
        j = json::parse(text);
    } catch (const json::exception&) {
        return std::string("the structure is not JSON");
    }
    if (!j.is_object()) return std::string("the structure is not an object");
    ShapeDecl sd;
    if (!trailName(j, "name", sd.name) || !trailName(j, "entry", sd.entry) ||
        !trailNames(j, "terminal", sd.terminal) ||
        !trailBool(j, "invalidate_downstream", sd.invalidate_downstream)) {
        return std::string("the structure lacks its name, entry, terminal or invalidate_downstream");
    }
    auto fit = j.find("fields");
    auto sit = j.find("stages");
    if (fit == j.end() || !fit->is_array() || fit->size() > kTrailMaxNames ||
        sit == j.end() || !sit->is_array() || sit->size() > kTrailMaxNames) {
        return std::string("the structure lacks its fields or stages");
    }
    std::set<std::string> field_names, stage_names;
    for (const auto& f : *fit) {
        FieldDecl fd;
        if (!f.is_object() || !trailName(f, "name", fd.name) || !trailName(f, "owner", fd.owner) ||
            !trailBool(f, "immutable", fd.immutable) ||
            !trailBool(f, "required_at_entry", fd.required_at_entry) || fd.name.empty() ||
            !field_names.insert(fd.name).second) {
            return std::string("a field of the structure is not one a shape declares");
        }
        sd.fields.push_back(std::move(fd));
    }
    for (const auto& s : *sit) {
        StageDecl st;
        std::string label;
        long long max_visits = 0, requires_n = 0, ensures_n = 0;
        if (!s.is_object() || !trailName(s, "name", st.name) || !trailName(s, "actor", label) ||
            !trailNames(s, "reads", st.reads) || !trailNames(s, "optional_reads", st.optional_reads) ||
            !trailNames(s, "writes", st.writes) || !trailNames(s, "next", st.next) ||
            !trailCount(s, "max_visits", 1000000, max_visits) ||
            !trailCount(s, "requires", 1000, requires_n) || !trailCount(s, "ensures", 1000, ensures_n) ||
            st.name.empty() || !stage_names.insert(st.name).second) {
            return std::string("a stage of the structure is not one a shape declares");
        }
        if (label.rfind("agent:", 0) == 0) {
            st.actor_kind = StageDecl::ActorKind::Agent;
            st.actor = label.substr(6);
        } else if (label.rfind("fn:", 0) == 0) {
            st.actor_kind = StageDecl::ActorKind::Fn;
            st.actor = label.substr(3);
        } else {
            return std::string("a stage's actor is neither agent: nor fn:");
        }
        if (auto vit = s.find("validates"); vit != s.end()) {
            StageDecl::Validates v;
            if (!vit->is_object() || !trailName(*vit, "stage", v.stage) || !trailName(*vit, "field", v.field))
                return std::string("a stage's validates is not one a shape declares");
            if (vit->contains("detail") && !trailName(*vit, "detail", v.detail))
                return std::string("a stage's validates is not one a shape declares");
            if (vit->contains("evidence") && !trailName(*vit, "evidence", v.evidence))
                return std::string("a stage's validates is not one a shape declares");
            st.validates = std::move(v);
        }
        st.max_visits = static_cast<int>(max_visits);
        st.requires_clauses.assign(static_cast<size_t>(requires_n), "?");
        st.ensures_clauses.assign(static_cast<size_t>(ensures_n), "?");
        sd.stages.push_back(std::move(st));
    }
    // Every name it uses is one it declares, and each field has the one owner
    // the loader would give it.
    if (!stage_names.count(sd.entry)) return std::string("the entry is not a stage");
    for (const auto& t : sd.terminal)
        if (!stage_names.count(t)) return std::string("a terminal is not a stage");
    std::map<std::string, std::string> writer;
    for (const auto& st : sd.stages) {
        for (const auto& n : st.next)
            if (!stage_names.count(n)) return std::string("a stage's next names no stage");
        for (const auto* list : {&st.reads, &st.optional_reads, &st.writes})
            for (const auto& f : *list)
                if (!field_names.count(f)) return std::string("a stage names a field the structure does not declare");
        for (const auto& w : st.writes)
            if (!writer.emplace(w, st.name).second) return std::string("a field has two writers");
        if (st.validates) {
            if (!stage_names.count(st.validates->stage)) return std::string("a stage validates no stage");
            for (const auto* f : {&st.validates->field, &st.validates->detail, &st.validates->evidence})
                if (!f->empty() && !field_names.count(*f))
                    return std::string("a stage's validates names a field the structure does not declare");
        }
    }
    for (const auto& f : sd.fields) {
        auto w = writer.find(f.name);
        if ((w == writer.end() ? std::string() : w->second) != f.owner)
            return std::string("a field's owner is not the stage that writes it");
    }
    std::sort(sd.fields.begin(), sd.fields.end(),
              [](const FieldDecl& a, const FieldDecl& b) { return a.name < b.name; });
    std::sort(sd.stages.begin(), sd.stages.end(),
              [](const StageDecl& a, const StageDecl& b) { return a.name < b.name; });
    out = std::move(sd);
    return std::nullopt;
}

std::string fingerprint(const ShapeDecl& shape) {
    json j = structureObject(shape);
    j["fingerprint_format"] = 1;
    j["allow_extra_fields"] = shape.allow_extra_fields;
    j["inject_prompt"] = shape.inject_prompt;
    json types = json::object();
    for (const auto& f : shape.fields) types[f.name] = specObject(f.spec);
    j["field_types"] = types;
    json clauses = json::object();
    for (const auto& st : shape.stages)
        clauses[st.name] = {{"requires", st.requires_clauses}, {"ensures", st.ensures_clauses}};
    j["clauses"] = clauses;
    return security::CryptoUtils::sha256(j.dump());
}

// ---------------------------------------------------------------------------
// The VM's hooks (shape_vm_hooks.h). Written once, by the first VM built;
// read by agent.run_shape on any thread, so atomics.
// ---------------------------------------------------------------------------
namespace {
std::atomic<ClauseHook> g_clause_hook{nullptr};
std::atomic<FnActorHook> g_fn_hook{nullptr};
std::atomic<EntryProgramHook> g_entry_hook{nullptr};
std::atomic<ArgsTaintedHook> g_args_tainted_hook{nullptr};
}  // namespace

void setVMHooks(ClauseHook clause, FnActorHook fn, EntryProgramHook entry,
                ArgsTaintedHook args_tainted) {
    g_clause_hook.store(clause);
    g_fn_hook.store(fn);
    g_entry_hook.store(entry);
    g_args_tainted_hook.store(args_tainted);
}
ClauseHook clauseHook() { return g_clause_hook.load(); }
FnActorHook fnActorHook() { return g_fn_hook.load(); }
EntryProgramHook entryProgramHook() { return g_entry_hook.load(); }
ArgsTaintedHook argsTaintedHook() { return g_args_tainted_hook.load(); }

}  // namespace shape
}  // namespace naab
