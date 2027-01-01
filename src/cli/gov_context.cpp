// naab-gov context TARGET -- what governs a rule, a language, an agent role or
// a file, read from govern.json and the project's own files (Bundle 21 PR 4).
//
// For the target it reports:
//   rules            each rule that applies: the govern.json section it belongs
//                    to (GovernanceEngine::ruleSectionInfo(), the table a
//                    refusal reads its rationale from), whether the section is
//                    on and at what level, which files of the extends chain
//                    write it, and its rationale (displayableRationale(), the
//                    filter a refusal uses)
//   project_context  what CLAUDE.md, the linter configs and the manifests add,
//                    and whether each addition took effect (the loader a run
//                    uses, applied to a copy of the rules)
//   guidance         the sections a refusal of the rule would show, or a pull
//                    for the language or role: source and heading only
//   history          the run history's refusals and repairs for the rule or
//                    file (the reader `naab-gov history` uses)
//   shape            for shape:NAME (Bundle 23 PR 3): the declaration's
//                    fingerprint -- the one PIPELINE_RUN_START records, so a
//                    trail can be matched to the config -- and its structure
//                    (naab::shape::structureJson(), the text the trail
//                    records): fields with owner and flags, stages with actor,
//                    reads, writes, next, cap and how many requires/ensures
//                    clauses. Never a clause's text and never a field's type.
//
// Report only, by the bundle's rule: it runs none of the program, fires no
// hook, writes no telemetry and changes no verdict. It reads the decide-only
// gates (pathPolicyDenial(), the language lists the language gate reads), not
// the enforcing ones, which record results and can fire an operator's hook.
//
// Nothing it prints carries a value a check matches or scores against: no
// detection pattern or list entry (banned names, blocked commands, custom rule
// patterns), threshold, weight or limit, no name of a variable that holds a
// key, no sanitizer list, no contract clause or golden case, no guidance text
// and no stored code. A coding agent that reads this learns what governs its
// work and why, not what to write to get past it.
//
// Exit: 0 a report; 2 UNMEASURABLE (no govern.json governs the target, or no
// section of it governs a rule of that name); 4 usage, or a govern.json that
// does not load.
#include "gov_self.h"
#include "naab/crypto_utils.h"
#include "naab/governance.h"
#include "naab/language_descriptors.h"
#include "naab/lexer.h"
#include "naab/parser.h"
#include "naab/path_policy.h"
#include "naab/project_context.h"
#include "naab/run_history.h"
#include "naab/rx.h"
#include "naab/shape.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;
using naab::governance::GovernanceEngine;
using naab::governance::GovernanceRules;
namespace hist = naab::history;

namespace {

// Text from a file or a config, for the report: printable ASCII, at most
// `max` bytes; anything else -- a control character, an escape, a line break,
// a byte of a multi-byte character -- reads '?', so no file can write escape
// sequences or forged report lines to the reader's terminal. (A code span's
// backticks used to read '?' too, which no terminal needs: "Never edit
// ?uv.lock?" -- A318.)
std::string plain(const std::string& s, size_t max = 96) {
    if (s.empty()) return "-";
    std::string out;
    for (char ch : s) {
        if (out.size() >= max) { out += "..."; break; }
        unsigned char c = static_cast<unsigned char>(ch);
        const bool ok = c >= 0x20 && c <= 0x7E;
        out.push_back(ok ? ch : '?');
    }
    return out;
}

std::string relTo(const fs::path& base, const fs::path& p) {
    std::error_code ec;
    fs::path r = fs::relative(p, base, ec);
    if (ec || r.empty()) return p.generic_string();
    return r.generic_string();
}

// ---------------------------------------------------------------------------
// The extends chain, as files: the loaded govern.json first, then each parent.
// ---------------------------------------------------------------------------
struct ChainFile {
    fs::path path;
    json doc;
};

std::vector<ChainFile> readChain(const fs::path& config, std::vector<std::string>& notes) {
    std::vector<ChainFile> chain;
    std::set<std::string> seen;
    fs::path cur = config;
    for (int depth = 0; depth < 8; ++depth) {
        std::error_code ec;
        const std::string key = fs::weakly_canonical(cur, ec).generic_string();
        if (!seen.insert(key).second) { notes.push_back("the extends chain repeats a file; read up to it"); break; }
        std::ifstream in(cur);
        if (!in) { notes.push_back("an extends parent could not be opened: " + plain(cur.filename().string())); break; }
        json doc;
        try {
            doc = json::parse(in);
        } catch (...) {
            notes.push_back("an extends parent is not JSON: " + plain(cur.filename().string()));
            break;
        }
        chain.push_back({cur, doc});
        if (!doc.is_object() || !doc.contains("extends") || !doc["extends"].is_string()) break;
        fs::path parent = doc["extends"].get<std::string>();
        if (parent.is_relative()) parent = cur.parent_path() / parent;
        cur = parent.lexically_normal();
    }
    return chain;
}

// Does `doc` write anything at `section`? A dotted path; "custom_rules[ID]" is
// the custom rule with that id, "governance_plugins[].rules[ID]" the plugin
// rule with that id, "contracts.functions.F" that function's contract.
bool writesSection(const json& doc, const std::string& section) {
    if (!doc.is_object() || section.empty()) return false;
    auto idInArray = [](const json& arr, const std::string& id) {
        if (!arr.is_array()) return false;
        for (const auto& e : arr)
            if (e.is_object() && e.contains("id") && e["id"].is_string() && e["id"].get<std::string>() == id)
                return true;
        return false;
    };
    const std::string cr = "custom_rules[";
    if (section.rfind(cr, 0) == 0 && section.back() == ']') {
        return doc.contains("custom_rules") &&
               idInArray(doc["custom_rules"], section.substr(cr.size(), section.size() - cr.size() - 1));
    }
    const std::string gp = "governance_plugins[].rules[";
    if (section.rfind(gp, 0) == 0 && section.back() == ']') {
        const std::string id = section.substr(gp.size(), section.size() - gp.size() - 1);
        if (!doc.contains("governance_plugins") || !doc["governance_plugins"].is_array()) return false;
        for (const auto& p : doc["governance_plugins"])
            if (p.is_object() && p.contains("rules") && idInArray(p["rules"], id)) return true;
        return false;
    }
    const json* node = &doc;
    std::stringstream ss(section);
    std::string seg;
    while (std::getline(ss, seg, '.')) {
        if (!node->is_object() || !node->contains(seg)) return false;
        node = &(*node)[seg];
    }
    return true;
}

// ---------------------------------------------------------------------------
// The report
// ---------------------------------------------------------------------------
struct Ctx {
    GovernanceEngine& eng;
    fs::path config_dir;
    std::vector<ChainFile> chain;
    fs::path config_path;
};

json ruleEntry(Ctx& c, const std::string& rule) {
    const GovernanceRules& r = c.eng.getRules();
    const auto info = GovernanceEngine::ruleSectionInfo(r, rule);
    json e;
    e["rule"] = plain(rule);
    e["section"] = info.section.empty() ? json(nullptr) : json(plain(info.section));
    if (info.enabled >= 0) e["enabled"] = info.enabled == 1;
    if (!info.level.empty()) e["level"] = info.level;
    if (!info.mode.empty()) e["mode"] = plain(info.mode);
    json set_in = json::array();
    for (const auto& f : c.chain)
        if (writesSection(f.doc, info.section)) set_in.push_back(plain(relTo(c.config_dir, f.path)));
    e["set_in"] = set_in;
    if (!info.rationale.empty()) {
        std::string why;
        const std::string shown = c.eng.displayableRationale(r, info.rationale, &why);
        if (shown.empty()) {
            e["rationale"] = nullptr;
            e["rationale_withheld"] = why;
        } else {
            e["rationale"] = shown;
        }
    } else {
        e["rationale"] = nullptr;
    }
    return e;
}

// ---------------------------------------------------------------------------
// The six questions (A317): for each written requirement, what was written,
// who it governs, which NAAb mechanism applies, whether it is protected now,
// what edit would protect it, and what that edit would weaken -- the last
// measured by running `naab-gov diff` on a scratch copy of govern.json and the
// proposed copy (nothing is written in the project). Who a line governs is
// decided by fixed word lists (screened, measured on 140 published files in
// docs/requirement-status-measurement.md); a line they cannot place reads
// "undetermined". Report only: nothing here changes what a run enforces.
// ---------------------------------------------------------------------------
std::string self_path_for_context;   // set by cmdContext from argv[0]

std::string lowerCopy(std::string s) {
    for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
bool hasWord(const std::string& lower, const char* pattern) {
    return naab::rx::regex_search(lower, naab::rx::regex(pattern));
}

std::string governsOf(const naab::governance::ContextExtraction& x) {
    if (x.category != "requirement") return "running program";
    // A line that reads as a description is not placed (measured: nearly
    // every misplaced sampled line was a description of the project)
    if (!naab::governance::ProjectContextLoader::readsAsInstruction(x.original_line)) return "undetermined";
    const std::string s = lowerCopy(x.original_line);
    // In an instruction file, "agent" nearly always means the coding assistant
    // the file is written for (measured: 7 of 8 sampled lines naming agents
    // were about it), so AI agents need a cue about a model a program runs.
    // The assistant's own actions are checked before workflow words: "do not
    // edit CHANGELOG.md, release-please writes it" is an edit instruction.
    if (hasWord(s, R"(\b(edit|edits|modify|change|touch|overwrite|commit|commits|push|merge|rebase|amend|stage|install|uninstall|delete|remove|rename|bump|run|execute|git|branch|branches|lockfile|pull requests?)\b)"))
        return "coding assistant";
    if (hasWord(s, R"(\b(llms?|prompts?|tool calls?|model output|model's output|subagents?)\b)")) return "AI agents";
    if (hasWord(s, R"(\b(ci|pipelines?|deploy|deployments?|releases?|publish|publishing|workflows?|github actions)\b)"))
        return "external workflow";
    if (hasWord(s, R"(\b(function|functions|class|classes|code|return|returns|exceptions?|logging|variables?|types?|imports?|errors?)\b)"))
        return "running program";
    return "undetermined";
}

// RFC 2119 / 8174 words, and NEVER / AVOID as authors use them: what the line
// asks for, read from its words, beside what NAAb does.
std::string askedStrength(const std::string& line) {
    const std::string s = lowerCopy(line);
    if (hasWord(s, R"(\b(never|must not|mustn't|do not|don't|shall not|may not|cannot|forbidden|prohibited|under no circumstances)\b)"))
        return "hard";
    if (hasWord(s, R"(\b(should not|shouldn't|avoid|prefer not|try not|discouraged)\b)")) return "advisory";
    if (hasWord(s, R"(\b(must|shall|always|required)\b)")) return "hard";
    if (hasWord(s, R"(\b(should|prefer|recommended)\b)")) return "advisory";
    return "unspecified";
}

bool pathShaped(const std::string& x) {
    if (x.empty() || x.find(' ') != std::string::npos || x.find('(') != std::string::npos) return false;
    if (x.rfind("http://", 0) == 0 || x.rfind("https://", 0) == 0) return false;
    return x.find('/') != std::string::npos || x[0] == '.' || x[0] == '~' ||
           naab::rx::regex_search(x, naab::rx::regex(R"(\.[A-Za-z0-9]{1,6}$)"));
}

// The entry that says what a path in a line means. A list in govern.json holds
// names and refuses a pattern (A416): "secrets/*" is "secrets/", and "" for
// "*.key" or "~/.ssh", which no one entry says.
std::string entryFor(const std::string& path) {
    return naab::governance::isPathPattern(path) ? naab::governance::folderMeant(path) : path;
}
const char* const kNameEach = "name each file or folder it means: the list takes no pattern, no file ending and no \"~\"";

struct Proposal {
    std::string setting;   // patch_check.protected_paths or patch_check.test_paths
    std::string add;
    size_t keeps = 0;      // entries already listed, kept
};

// What `naab-gov diff OLD EDITED` says an edit of govern.json changes, run on
// copies in a scratch directory so both are judged from the same place. The
// one copy the A317 proposal and the A318 hint share.
struct EditEffect {
    std::string unmeasurable;   // set when the edit could not be judged
    size_t judged = 0;          // requests diff judged
    size_t req_loosened = 0, req_tightened = 0;
    size_t set_loosened = 0, set_other = 0, pc_loosened = 0;
};
EditEffect diffEdit(const Ctx& c, const std::function<void(json&)>& edit, const std::string& salt) {
    EditEffect e;
    if (self_path_for_context.empty()) { e.unmeasurable = "naab-gov's own path is unknown"; return e; }
    json cfg;
    try {
        std::ifstream in(c.config_path);
        cfg = json::parse(in);
    } catch (...) {
        e.unmeasurable = "govern.json could not be read as JSON";
        return e;
    }
    if (cfg.contains("extends") && cfg["extends"].is_string()) {
        fs::path ex = cfg["extends"].get<std::string>();
        if (ex.is_relative()) cfg["extends"] = (c.config_dir / ex).lexically_normal().string();
    }
    json proposed = cfg;
    try {
        edit(proposed);
    } catch (...) {
        e.unmeasurable = "the edit could not be made on a copy of govern.json";
        return e;
    }
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) /
                         ("naab_ctx_q_" + std::to_string(std::hash<std::string>{}(c.config_path.string() + salt)));
    fs::remove_all(dir, ec);
    if (!fs::create_directories(dir, ec) || ec) { e.unmeasurable = "no scratch directory"; return e; }
    {
        std::ofstream(dir / "old.json") << cfg.dump(1);
        std::ofstream(dir / "new.json") << proposed.dump(1);
    }
    std::string out, err;
    const int rc = naab::govcli::runSelf(self_path_for_context,
        {"diff", (dir / "old.json").string(), (dir / "new.json").string(), "--json"}, out, err);
    fs::remove_all(dir, ec);
    if (rc != 0 && rc != 1) {
        e.unmeasurable = "naab-gov diff could not judge the edit (exit " + std::to_string(rc) + ")";
        return e;
    }
    try {
        const json d = json::parse(out);
        for (const auto& r : d.at("requests")) {
            const std::string ch = r.value("change", "");
            if (ch == "loosened" || ch == "mixed") ++e.req_loosened;
            if (ch == "tightened" || ch == "mixed") ++e.req_tightened;
        }
        e.set_loosened = d.at("settings").at("loosened").size();
        if (d.at("settings").contains("other")) e.set_other = d["settings"]["other"].size();
        e.pc_loosened = d.contains("patch_check") ? d["patch_check"].at("loosened").size() : 0;
        e.judged = d.value("probes", static_cast<size_t>(0));
    } catch (...) {
        e.unmeasurable = "naab-gov diff's report could not be read";
    }
    return e;
}

// What the A317 proposal weakens.
std::string weakensOf(const Ctx& c, const Proposal& p) {
    const std::string key = p.setting.substr(std::string("patch_check.").size());
    const EditEffect e = diffEdit(c, [&](json& proposed) {
        if (!proposed.contains("patch_check") || !proposed["patch_check"].is_object()) proposed["patch_check"] = json::object();
        if (!proposed["patch_check"].contains(key) || !proposed["patch_check"][key].is_array())
            proposed["patch_check"][key] = json::array();
        proposed["patch_check"][key].push_back(p.add);
    }, p.add);
    if (!e.unmeasurable.empty()) return "UNMEASURABLE: " + e.unmeasurable;
    if (e.req_loosened + e.set_loosened + e.pc_loosened == 0)
        return "nothing (naab-gov diff judged " + std::to_string(e.judged) +
               " requests, the settings and patch-check's paths: none loosened)";
    return std::to_string(e.req_loosened) + " request(s), " + std::to_string(e.set_loosened) + " setting(s) and " +
           std::to_string(e.pc_loosened) + " patch-check path(s) loosened: run naab-gov diff on the edit";
}

// ---------------------------------------------------------------------------
// A318 (b): the closest setting to a requirement NAAb did not read. A HINT,
// never protection: the line's words resemble a setting NAAb has (word lists,
// screened; precision measured in docs/requirement-status-measurement.md), and
// what the edit would do is measured, not asserted -- `naab-gov diff` on a
// copy of govern.json and the edited copy, as for the A317 proposal. Only a
// line that reads as an instruction and is not placed with the coding
// assistant, a workflow or AI agents gets one: these settings govern the
// program a NAAb run executes. Nothing is written in the project.
// ---------------------------------------------------------------------------
struct Hint {
    std::string setting;   // the dotted key
    std::string edit;      // the edit, in words
    std::string checks;    // what NAAb checks there, in a sentence
    std::function<void(json&)> apply;   // none where the line names no entry by itself
};

json& objectAt(json& root, const std::vector<std::string>& path) {
    json* j = &root;
    for (const auto& k : path) {
        if (!j->is_object()) *j = json::object();
        if (!j->contains(k) || !(*j)[k].is_object()) {
            // the bare forms ("network": false, "shell": false) become objects
            // holding the same switch
            json prev = j->contains(k) ? (*j)[k] : json();
            (*j)[k] = json::object();
            if (prev.is_boolean()) (*j)[k]["enabled"] = prev;
            else if (prev.is_string() && k == "filesystem") (*j)[k]["mode"] = prev;
        }
        j = &(*j)[k];
    }
    return *j;
}
void appendUnique(json& obj, const std::string& key, const std::string& v) {
    if (!obj.contains(key) || !obj[key].is_array()) obj[key] = obj.contains(key) && obj[key].is_string()
        ? json::array({obj[key]}) : json::array();
    for (const auto& e : obj[key]) if (e.is_string() && e.get<std::string>() == v) return;
    obj[key].push_back(v);
}
std::string trimPathToken(std::string t) {
    while (!t.empty() && (t.back() == '.' || t.back() == ',' || t.back() == ';' || t.back() == ':' ||
                          t.back() == ')' || t.back() == '`' || t.back() == '"' || t.back() == '\'')) t.pop_back();
    size_t b = 0;
    while (b < t.size() && (t[b] == '`' || t[b] == '"' || t[b] == '\'' || t[b] == '(')) ++b;
    return t.substr(b);
}

// A file a line names: a path (a '/'), or a name with a file extension a
// project keeps data, configuration or secrets in. A dotted identifier
// (`ctx.state`, `JSON.parse`, `.Shape`) is not one -- measured on the
// 2026-12-16 corpus, reading those as paths made most hints wrong.
bool fileShaped(const std::string& p) {
    if (!pathShaped(p)) return false;
    if (p.find('/') != std::string::npos) return p.find('(') == std::string::npos;
    static const naab::rx::regex ext_re(
        R"(^\.?[a-z0-9_][a-z0-9_.-]*\.(json|jsonl|env|ya?ml|toml|txt|md|cfg|ini|conf|db|sqlite3?|csv|lock|log|pem|key|crt|p12|pfx|sh|py|js|ts)$|^\.env(\.[a-z0-9_-]+)?$)",
        naab::rx::regex::icase);
    return naab::rx::regex_search(p, ext_re);
}

Hint pathHint(const std::string& list, const std::string& path, const std::string& checks) {
    const std::string entry = entryFor(path);
    if (entry.empty()) return {"capabilities.filesystem." + list, kNameEach, checks, nullptr};
    return {"capabilities.filesystem." + list, "add " + entry, checks, [list, entry](json& j) {
                appendUnique(objectAt(j, {"capabilities", "filesystem"}), list, entry); }};
}

// Each shape asks that the forbidding word govern the setting's object in the
// same clause (no '.', ';', '!' or '?' between them), so a description that
// says "no" or "read" somewhere else in a long line draws no hint.
bool hintFor(const naab::governance::ContextExtraction& x, Hint& h) {
    const std::string& line = x.original_line;
    const std::string s = lowerCopy(line);
    const char* const kForbid = R"(\b(never|must not|mustn't|do not|don't|shall not|may not|cannot|can't|should not|shouldn't|no)\b)";
    auto forbidsNear = [&](const std::string& object, int gap) {
        const std::string pat = std::string(kForbid) + "[^.;!?]{0," + std::to_string(gap) + "}" + object;
        return hasWord(s, pat.c_str());
    };
    naab::rx::smatch m;
    // 1. secrets written into code
    if (forbidsNear(R"(\b(hard-?cod\w*|embed\w*|inline|put|store|include|write|print\w*|log\w*)\b[^.;!?]{0,30}\b(secrets?|api[ -]?keys?|credentials?|passwords?|access tokens?|private keys?)\b)", 10) ||
        forbidsNear(R"(\b(secrets?|api[ -]?keys?|credentials?|passwords?|access tokens?|private keys?)\b[^.;!?]{0,20}\b(in|into) (the )?(code|source|repo\w*)\b)", 20)) {
        h = {"code_quality.no_secrets", "enable it at hard",
             "refuses secret-shaped text in the code a run reads and in model output; it does not see a secret assembled or printed at run time",
             [](json& j) { objectAt(j, {"code_quality"})["no_secrets"] = json{{"enabled", true}, {"level", "hard"}}; }};
        return true;
    }
    // 2. the network
    if (forbidsNear(R"(\b(network (access|calls?|requests?|connections?)|the internet|internet access|outbound (calls?|requests?|connections?|traffic)|https? (calls?|requests?)|external (apis?|services?|calls?|requests?))\b)", 30)) {
        h = {"capabilities.network.enabled", "set it to false",
             "refuses connections from the standard library and in-process languages; a separate-process block is refused TCP only where Landlock confines it",
             [](json& j) { objectAt(j, {"capabilities", "network"})["enabled"] = false; }};
        return true;
    }
    // 3. starting processes
    if (forbidsNear(R"(\b(shell commands?|shell out|subprocess(es)?|child process(es)?|spawn(ing)? (a |new )?process(es)?|os\.system|system\(\))\b)", 30)) {
        h = {"capabilities.shell.enabled", "set it to false",
             "refuses shell blocks, process.run and every language that runs as a separate process",
             [](json& j) { objectAt(j, {"capabilities", "shell"})["enabled"] = false; }};
        return true;
    }
    // 4. files only in one place
    static const naab::rx::regex only_re(
        R"(\b(?:only\s+(?:read|write|access|modify|touch|open|create)\b[^.;!?]{0,30}?\b(?:in|from|under|to|inside|within)|(?:read|write|access)(?:es|s)?\s+only\s+(?:from|to|in|under|inside|within))\s+(\S+))",
        naab::rx::regex::icase);
    if (naab::rx::regex_search(line, m, only_re)) {
        const std::string p = trimPathToken(m[1].str());
        if (p.find('/') != std::string::npos || fileShaped(p)) {
            h = pathHint("allowed_paths", p,
                 "the program's file reads and writes outside the listed paths are refused (an empty list allows every path)");
            return true;
        }
    }
    // 5. a file never read: the file is the verb's object
    static const naab::rx::regex never_read_re(
        R"(\b(?:never|do not|don't|must not|mustn't|should not|shouldn't)\s+(?:read|access|open|load|print|log)\s+(?:the\s+|any\s+)?`([^`]{1,200})`)",
        naab::rx::regex::icase);
    if (naab::rx::regex_search(line, m, never_read_re) && fileShaped(m[1].str())) {
        h = pathHint("blocked_paths", m[1].str(),
             "the program's reads and writes of the path are refused (the longest matching entry decides)");
        return true;
    }
    // 6. environment variables read
    if (forbidsNear(R"(\b(read|access|print|log|expose|dump)\w*\b[^.;!?]{0,30}\b(environment variables?|env vars?|os\.environ|process\.env)\b)", 10)) {
        static const naab::rx::regex var_re(R"(\b([A-Z][A-Z0-9]*_[A-Z0-9_]+)\b)");
        if (naab::rx::regex_search(line, m, var_re)) {
            const std::string v = m[1].str();
            h = {"capabilities.env_vars.blocked_read", "add " + v,
                 "the program cannot read the variable, and child processes do not receive it",
                 [v](json& j) { appendUnique(objectAt(j, {"capabilities", "env_vars"}), "blocked_read", v); }};
        } else {
            h = {"capabilities.env_vars.read", "set it to false",
                 "env.get() and the other env functions are refused",
                 [](json& j) { objectAt(j, {"capabilities", "env_vars"})["read"] = false; }};
        }
        return true;
    }
    // 7. personal data
    if (forbidsNear(R"(\b(pii|personal (data|information)|personally identifiable|social security numbers?|credit card numbers?)\b)", 30)) {
        h = {"code_quality.no_pii", "enable it",
             "refuses PII-shaped text (an SSN, a card number, ...) in the code a run reads and in model output",
             [](json& j) { objectAt(j, {"code_quality"})["no_pii"] = json{{"enabled", true}, {"level", "soft"}}; }};
        return true;
    }
    // 8. placeholders left in code
    if (forbidsNear(R"(\b(leave|leaving|commit|ship|write|add)?\s*(todos?|placeholders?|stubs?|fixmes?|not ?implemented|dummy implementations?)\b)", 20)) {
        h = {"code_quality.no_placeholders", "enable it",
             "refuses TODO and placeholder markers in the code a run reads",
             [](json& j) { objectAt(j, {"code_quality"})["no_placeholders"] = json{{"enabled", true}, {"level", "soft"}}; }};
        return true;
    }
    return false;
}

std::string hintEffectOf(const Ctx& c, const Hint& h) {
    if (!h.apply) return "not judged: it depends on the names you write";
    const EditEffect e = diffEdit(c, h.apply, h.setting + h.edit);
    if (!e.unmeasurable.empty()) return "UNMEASURABLE: " + e.unmeasurable;
    if (e.req_loosened + e.set_loosened + e.pc_loosened > 0)
        return "LOOSENS: " + std::to_string(e.req_loosened) + " request(s), " + std::to_string(e.set_loosened) +
               " setting(s) and " + std::to_string(e.pc_loosened) + " patch-check path(s): run naab-gov diff on the edit";
    if (e.req_tightened + e.set_other == 0)
        return "changes nothing: govern.json already does this (naab-gov diff judged " + std::to_string(e.judged) +
               " requests and the settings)";
    std::string r = e.req_tightened
        ? "refuses more: " + std::to_string(e.req_tightened) + " of the " + std::to_string(e.judged) +
              " requests naab-gov diff judged"
        : "refuses none of the " + std::to_string(e.judged) + " requests naab-gov diff judges (it does not probe this check)";
    if (e.set_other) r += "; " + std::to_string(e.set_other) + " setting change(s) the reload ratchet accepts";
    return r + "; loosens nothing";
}

json sixQuestions(const Ctx& c, const naab::governance::ContextExtraction& x, size_t& diffs_run) {
    json q;
    // 1. What was written: a ban's text is a detection pattern and is not shown.
    q["written"] = x.category == "banned" ? json("(a ban: its text is not shown)") : json(plain(x.original_line, 160));
    // 2. Who is governed
    const std::string who = governsOf(x);
    q["governs"] = who;
    q["asked"] = askedStrength(x.original_line);
    const std::string enf = x.enforcement;
    auto protectedFromEnforcement = [&]() -> std::string {
        if (enf == "enforced") return "yes";
        if (enf == "partial") return "partly";
        if (enf == "advisory") return "advisory only (nothing refuses)";
        return "no";
    };
    if (x.category != "requirement") {
        // 3/4: a rule NAAb wrote (or a style NAAb reads and enforces nothing for)
        q["mechanism"] = x.category == "style" ? json("none: no check reads it") : json(plain(x.mapped_rule));
        q["protected"] = protectedFromEnforcement();
        return q;
    }
    const std::string s = lowerCopy(x.original_line);
    const bool forbids = hasWord(s, R"(\b(never|must not|mustn't|do not|don't|shall not|may not|cannot)\b)");
    const bool edit_verb = hasWord(s, R"(\b(edit|modify|change|touch|overwrite|delete|remove|rename|move|commit|bump)\b)");
    std::vector<std::string> paths;
    static const naab::rx::regex span_re("`([^`]{1,200})`");
    for (auto it = naab::rx::sregex_iterator(x.original_line.begin(), x.original_line.end(), span_re);
         it != naab::rx::sregex_iterator(); ++it) {
        const std::string span = (*it)[1].str();
        if (pathShaped(span)) paths.push_back(span);
    }
    const bool about_tests = hasWord(s, R"(\btests?\b)");
    if (who == "coding assistant" && forbids && edit_verb && (!paths.empty() || about_tests)) {
        const auto& pc = c.eng.getRules().patch_check;
        const auto tests = pc.effectiveTestPaths();
        q["mechanism"] = "naab-gov patch-check";
        if (paths.empty()) {
            q["protected"] = "yes, for tests under the test paths patch-check holds";
            return q;
        }
        auto under = [](const std::string& p, const std::vector<std::string>& list) {
            for (const auto& l : list)
                if (!l.empty() && (p == l || p.rfind(l, 0) == 0 || p.rfind(l + "/", 0) == 0)) return true;
            return false;
        };
        std::vector<std::string> unprotected;
        bool unnamed = false;
        for (const auto& path : paths) {
            const std::string p = entryFor(path);
            if (p.empty()) unnamed = true;
            else if (!under(p, pc.protected_paths) && !under(p, tests)) unprotected.push_back(p);
        }
        if (unprotected.empty() && !unnamed) {
            q["protected"] = "yes (patch-check)";
            return q;
        }
        q["protected"] = "no";
        if (unprotected.empty()) {
            q["caveat"] = std::string("patch_check.protected_paths would protect it: ") + kNameEach;
            return q;
        }
        Proposal pr;
        pr.setting = (about_tests && unprotected[0].back() == '/') ? "patch_check.test_paths" : "patch_check.protected_paths";
        pr.add = unprotected[0];
        pr.keeps = pr.setting == "patch_check.test_paths" ? pc.test_paths.size() : pc.protected_paths.size();
        q["proposal"] = {{"setting", pr.setting}, {"add", plain(pr.add)}, {"keeps", pr.keeps}};
        // patch-check judges the bytes, not who changed them: a line that
        // allows a tool's change ("by hand", "manually") is covered more
        // strictly than it asks
        if (hasWord(s, R"(\b(by hand|manually|directly)\b)"))
            q["caveat"] = "patch-check refuses every change to it, a tool's as well as a hand edit";
        if (unnamed)
            q["caveat"] = (q.contains("caveat") ? q["caveat"].get<std::string>() + "; " : std::string()) +
                          "for the rest of the line, " + kNameEach;
        if (diffs_run < 20) {
            ++diffs_run;
            q["weakens"] = weakensOf(c, pr);
        } else {
            q["weakens"] = "UNMEASURABLE: not judged (more than 20 proposals in one report)";
        }
        return q;
    }
    if (who == "coding assistant" || who == "external workflow") {
        q["mechanism"] = "outside NAAb: the coding assistant's or the workflow's own settings";
        q["protected"] = "not by NAAb";
        return q;
    }
    if (who == "AI agents") {
        q["mechanism"] = "none mapped (govern.json's agents: roles, tools, limits)";
        q["protected"] = "no";
        return q;
    }
    q["mechanism"] = "none recognised";
    q["protected"] = "no";
    // A318 (b): the closest setting, as a hint (never as protection), with
    // what the edit would do measured by naab-gov diff
    Hint h;
    if (naab::governance::ProjectContextLoader::readsAsInstruction(x.original_line) && hintFor(x, h)) {
        json hint = {{"setting", h.setting}, {"edit", plain(h.edit)}, {"checks", h.checks},
                     {"label", "a hint, not protection: the line's words resemble this setting (screened)"}};
        if (x.enforcement_reason.find("scoped to part of the project") != std::string::npos ||
            naab::governance::ProjectContextLoader::readsAsScoped(x.original_line) ||
            hasWord(lowerCopy(x.original_line),
                    R"(\b(in|inside|within|during)\s+(the\s+)?(unit\s+|integration\s+|e2e\s+)?(tests?|test suites?|specs?|scripts?|examples?|ci|workers?|browser|frontend|backend|notebooks?)\b|^\W*tests?\b)"))
            hint["scope"] = "the line names part of the project; this setting applies to the whole project";
        q["hint"] = hint;
        if (diffs_run < 20) {
            ++diffs_run;
            q["hint_effect"] = hintEffectOf(c, h);
        } else {
            q["hint_effect"] = "UNMEASURABLE: not judged (more than 20 edits in one report)";
        }
    }
    return q;
}

// project_context: what the project's files add, applied to a copy of the
// rules, so each extraction's status is the one a run would give it.
json projectContext(Ctx& c, const std::string& start_dir,
                    const std::function<bool(const naab::governance::ContextExtraction&)>& related) {
    json pc;
    const GovernanceRules& r = c.eng.getRules();
    if (!r.project_context.enabled) {
        pc["enabled"] = false;
        return pc;
    }
    pc["enabled"] = true;
    naab::governance::ProjectContextLoader loader;
    std::vector<naab::governance::ContextExtraction> ex;
    try {
        ex = loader.loadContext(start_dir, r.project_context);
        if (!r.project_context.dry_run) {
            auto level = naab::governance::EnforcementLevel::ADVISORY;
            if (r.project_context.enforcement_level == "soft") level = naab::governance::EnforcementLevel::SOFT;
            else if (r.project_context.enforcement_level == "hard") level = naab::governance::EnforcementLevel::HARD;
            // The rules as a run has them BEFORE project context is applied:
            // the loaded engine's rules already hold what the files add, so
            // applying again would read every addition as redundant.
            GovernanceEngine pre;
            GovernanceRules copy = pre.loadFromFile(c.config_path.string()) ? pre.getRules() : r;
            loader.applyToRules(copy, ex, level);
        } else {
            for (auto& x : ex) if (x.status.empty()) x.status = "dry_run";
            naab::governance::ProjectContextLoader::classifyEnforcement(r, ex);
        }
    } catch (const std::exception&) {
        pc["unmeasurable"] = "the project's files could not be read";
        return pc;
    }
    json items = json::array();
    size_t diffs_run = 0;
    for (const auto& x : ex) {
        if (related && !related(x)) continue;
        json it;
        it["source"] = plain(x.source_file);
        if (x.line_number > 0) it["line"] = x.line_number;
        it["category"] = plain(x.category);
        it["maps_to"] = plain(x.mapped_rule);
        it["status"] = plain(x.status);
        it["wrote_rule"] = x.wrote_rule;
        // What the written requirement became: enforced / partial / advisory /
        // not_enforced / not_recognised, and why.
        if (!x.enforcement.empty()) it["enforcement"] = plain(x.enforcement);
        if (!x.enforcement_reason.empty()) it["enforcement_reason"] = plain(x.enforcement_reason, 160);
        // A ban's directive names what it bans: a detection pattern, not shown.
        // A line no pattern matched names nothing NAAb matches, so its text is.
        if (x.category != "banned") it["directive"] = plain(x.directive, 160);
        if (!x.language.empty()) it["language"] = plain(x.language);
        it["questions"] = sixQuestions(c, x, diffs_run);
        items.push_back(it);
    }
    pc["extractions"] = items;
    return pc;
}

json guidanceList(const std::vector<naab::governance::GuidanceDelivery>& d, size_t withheld) {
    json g;
    json items = json::array();
    for (const auto& x : d) items.push_back({{"source", plain(x.source)}, {"heading", plain(x.heading)}});
    g["sections"] = items;
    if (withheld > 0) g["withheld"] = withheld;
    return g;
}

json historyFor(Ctx& c, const std::string& telemetry, const std::string& key,
                const std::function<bool(const std::string& rule, const std::string& file)>& keep) {
    json h;
    if (telemetry.empty()) {
        h["unmeasurable"] = "no history file: telemetry is off in govern.json, no run has kept .naab_cache/history.jsonl yet, and none was given";
        return h;
    }
    h["telemetry"] = plain(relTo(c.config_dir, telemetry));
    const auto hash = [&key](const std::string& body) {
        return key.empty() ? naab::security::CryptoUtils::sha256(body)
                           : naab::security::CryptoUtils::hmacSha256(body, key);
    };
    const hist::HistoryReport rep = hist::readHistoryReport(telemetry, hash);
    if (!rep.opened) {
        h["unmeasurable"] = "the telemetry file does not exist yet";
        return h;
    }
    if (rep.history_lines > 0 && rep.verified == 0) {
        h["unmeasurable"] = "no history event verifies (a keyed chain read without its key, or edited lines)";
        return h;
    }
    json rem = json::array(), rep_a = json::array();
    for (const auto& x : rep.history.remembered) {
        if (!keep(x.rule, x.file)) continue;
        rem.push_back({{"rule", plain(x.rule)}, {"level", plain(x.level)}, {"file", plain(x.file)},
                       {"line", x.line}, {"function", plain(x.function)},
                       {"refused_in_run", plain(x.origin_run)}});
    }
    for (const auto& x : rep.history.repairs) {
        if (!keep(x.rule, x.file)) continue;
        rep_a.push_back({{"rule", plain(x.rule)}, {"level", plain(x.level)}, {"file", plain(x.file)},
                         {"function", plain(x.function)}, {"refused_in_run", plain(x.refused_run)},
                         {"repaired_in_run", plain(x.repaired_run)}});
    }
    h["remembered"] = rem;
    h["repaired"] = rep_a;
    return h;
}

std::string languageVerdict(const GovernanceRules& r, const std::string& runtime, std::string& rule_out) {
    if (naab::lang::languageListBlocks(r.blocked_languages, runtime)) {
        rule_out = "languages.blocked";
        return "refused";
    }
    if (!r.allowed_languages.empty() && !naab::lang::languageListAdmits(r.allowed_languages, runtime)) {
        rule_out = "languages.allowed";
        return "refused";
    }
    rule_out.clear();
    return "allowed";
}

const naab::governance::AgentConfig* findRole(const GovernanceRules& r, const std::string& name) {
    for (const auto& a : r.agents)
        if (a.name == name) return &a;
    return nullptr;
}

// The polyglot block languages of a .naab file, by the run's own lexer.
std::vector<std::string> blockLanguages(const std::string& text) {
    std::vector<std::string> out;
    try {
        naab::lexer::Lexer lx(text);
        for (const auto& t : lx.tokenize()) {
            if (t.type != naab::lexer::TokenType::INLINE_CODE) continue;
            std::string lang = t.value.substr(0, t.value.find(':'));
            lang = lang.substr(0, lang.find('['));
            lang = lang.substr(0, lang.find("->"));
            if (std::find(out.begin(), out.end(), lang) == out.end()) out.push_back(lang);
        }
    } catch (...) {
    }
    return out;
}

const std::vector<std::string>& notShown() {
    static const std::vector<std::string> v = {
        "values: detection patterns and list entries, thresholds, weights and limits",
        "the names of variables that hold keys, and sanitizer lists",
        "contract clauses and golden cases, and a shape's requires/ensures clauses (counted only)",
        "guidance text (a program's governance.guidance() returns it) and stored refused code",
    };
    return v;
}

const std::vector<std::string>& notJudged() {
    static const std::vector<std::string> v = {
        "whether a check fires on a given text (naab-gov check, naab-gov lint)",
        "what a reload or another environment would change (naab-gov diff, naab-gov ratchet)",
        "a level raised during a run (advisory escalation, the governance level's HIGH promotion)",
        "guidance from https, command and MCP sources: naab-gov never fetches them",
        "who a written line governs: read from word lists, so it can be wrong (its measured "
        "precision is in docs/requirement-status-measurement.md); a line it cannot place reads "
        "undetermined",
    };
    return v;
}

void printRule(const json& e) {
    std::cout << "  " << e["rule"].get<std::string>();
    if (e["section"].is_null()) {
        std::cout << "\n    section: none -- no govern.json section governs it\n";
        return;
    }
    std::cout << "\n    section: " << e["section"].get<std::string>();
    if (e.contains("enabled")) std::cout << (e["enabled"].get<bool>() ? "  (on)" : "  (off)");
    if (e.contains("level")) std::cout << "  level " << e["level"].get<std::string>();
    if (e.contains("mode")) std::cout << "  mode " << e["mode"].get<std::string>();
    std::cout << "\n    set in: ";
    if (e["set_in"].empty()) std::cout << "no file (engine default)";
    for (size_t i = 0; i < e["set_in"].size(); ++i)
        std::cout << (i ? ", " : "") << e["set_in"][i].get<std::string>();
    std::cout << "\n";
    if (e.contains("rationale_withheld"))
        std::cout << "    why: (not shown -- it holds a value governance withholds: "
                  << e["rationale_withheld"].get<std::string>() << ")\n";
    else if (!e["rationale"].is_null())
        std::cout << "    why: " << e["rationale"].get<std::string>() << "\n";
    else
        std::cout << "    why: (no rationale written)\n";
}

void printReport(const json& out) {
    std::cout << "Context for " << out["target"]["kind"].get<std::string>() << " "
              << out["target"]["name"].get<std::string>() << "\n";
    std::cout << "govern.json: " << out["config"]["file"].get<std::string>();
    if (out["config"]["chain"].size() > 1) {
        std::cout << "  (extends";
        for (size_t i = 1; i < out["config"]["chain"].size(); ++i)
            std::cout << " " << out["config"]["chain"][i].get<std::string>();
        std::cout << ")";
    }
    std::cout << "  mode " << out["config"]["mode"].get<std::string>() << "\n";
    for (const auto& n : out["config"]["notes"]) std::cout << "  note: " << n.get<std::string>() << "\n";

    if (out.contains("language")) {
        const auto& l = out["language"];
        std::cout << "\nLanguage " << l["runtime"].get<std::string>() << ": " << l["verdict"].get<std::string>();
        if (l.contains("by")) std::cout << " (" << l["by"].get<std::string>() << ")";
        std::cout << "\n";
        if (l.contains("role")) std::cout << "  agent role " << l["role"].get<std::string>() << ": "
                                          << l["role_verdict"].get<std::string>() << "\n";
        if (l.contains("separate_process_refused") && l["separate_process_refused"].get<bool>())
            std::cout << "  shell is disabled: a language that runs as a separate process is refused at run time\n";
        for (const auto& s : l["settings"]) std::cout << "  setting: " << s.get<std::string>() << "\n";
    }
    if (out.contains("agent")) {
        const auto& a = out["agent"];
        std::cout << "\nAgent role " << a["name"].get<std::string>() << ":\n";
        for (auto it = a.begin(); it != a.end(); ++it) {
            if (it.key() == "name") continue;
            std::cout << "  " << it.key() << ": " << it.value().dump() << "\n";
        }
    }
    if (out.contains("shape")) {
        const auto& sh = out["shape"];
        const auto& st = sh["structure"];
        std::cout << "\nShape " << sh["name"].get<std::string>() << ":\n";
        std::cout << "  fingerprint: " << sh["fingerprint"].get<std::string>() << "\n";
        std::cout << "  entry: " << st["entry"].get<std::string>() << "  terminal:";
        for (const auto& t : st["terminal"]) std::cout << " " << t.get<std::string>();
        std::cout << "\n  invalidate_downstream: " << (st["invalidate_downstream"].get<bool>() ? "true" : "false")
                  << "  allow_extra_fields: " << (sh["allow_extra_fields"].get<bool>() ? "true" : "false")
                  << "  inject_prompt: " << (sh["inject_prompt"].get<bool>() ? "true" : "false")
                  << "  exclusive_actors: " << (sh["exclusive_actors"].get<bool>() ? "true" : "false") << "\n";
        for (const auto& f : st["fields"]) {
            std::cout << "  field " << f["name"].get<std::string>() << ": "
                      << (f["owner"].get<std::string>().empty() ? std::string("entry field")
                                                                 : "written by " + f["owner"].get<std::string>());
            if (f["required_at_entry"].get<bool>()) std::cout << ", required at entry";
            if (f["immutable"].get<bool>()) std::cout << ", immutable";
            std::cout << "\n";
        }
        auto list = [](const json& a) {
            std::string o;
            for (const auto& x : a) o += (o.empty() ? "" : ", ") + x.get<std::string>();
            return o.empty() ? std::string("-") : o;
        };
        for (const auto& g : st["stages"]) {
            std::cout << "  stage " << g["name"].get<std::string>() << " (" << g["actor"].get<std::string>() << ")\n"
                      << "    reads " << list(g["reads"]);
            if (!g["optional_reads"].empty()) std::cout << "; optional " << list(g["optional_reads"]);
            std::cout << "; writes " << list(g["writes"]) << "; next " << list(g["next"]) << "\n    cap "
                      << (g["max_visits"].get<int>() > 0 ? std::to_string(g["max_visits"].get<int>()) : "none")
                      << "; requires clauses " << g["requires"].get<int>() << "; ensures clauses "
                      << g["ensures"].get<int>() << "\n";
        }
    }
    if (out.contains("file")) {
        const auto& f = out["file"];
        std::cout << "\nFile " << f["path"].get<std::string>() << ":\n";
        std::cout << "  program read: " << f["read"].get<std::string>() << "\n";
        std::cout << "  program write: " << f["write"].get<std::string>() << "\n";
        for (const auto& p : f["protected_as"]) std::cout << "  protected: " << p.get<std::string>() << "\n";
        if (f.contains("blocks")) {
            for (const auto& b : f["blocks"])
                std::cout << "  block language " << b["language"].get<std::string>() << ": "
                          << b["verdict"].get<std::string>() << "\n";
        }
        if (f.contains("contracts")) {
            for (const auto& ct : f["contracts"]) {
                std::cout << "  contract on fn " << ct["function"].get<std::string>() << ":";
                for (const auto& k : ct["kinds"]) std::cout << " " << k.get<std::string>();
                std::cout << "\n";
            }
        }
        if (f.contains("manifest")) std::cout << "  capability manifest: " << f["manifest"].get<std::string>() << "\n";
    }

    std::cout << "\nRules (" << out["rules"].size() << "):\n";
    if (out["rules"].empty()) std::cout << "  none\n";
    for (const auto& e : out["rules"]) printRule(e);

    const auto& pc = out["project_context"];
    std::cout << "\nProject files (project_context): ";
    if (!pc["enabled"].get<bool>()) {
        std::cout << "off\n";
    } else if (pc.contains("unmeasurable")) {
        std::cout << "UNMEASURABLE: " << pc["unmeasurable"].get<std::string>() << "\n";
    } else {
        std::cout << pc["extractions"].size() << "\n";
        for (const auto& x : pc["extractions"]) {
            std::cout << "  " << x["source"].get<std::string>();
            if (x.contains("line")) std::cout << ":" << x["line"].get<int>();
            if (x["category"].get<std::string>() == "requirement") {
                std::cout << "  requirement -> no rule  [not recognised]";
                // A318: why no rule was written, when the reader says
                if (x.contains("enforcement_reason") &&
                    x["enforcement_reason"].get<std::string>() != "NAAb found no rule in this line")
                    std::cout << " (" << x["enforcement_reason"].get<std::string>() << ")";
            }
            else
                std::cout << "  " << x["category"].get<std::string>() << " -> " << x["maps_to"].get<std::string>()
                          << "  [" << x["status"].get<std::string>() << "]";
            if (x.contains("enforcement") && x["category"].get<std::string>() != "requirement") {
                std::string v = x["enforcement"].get<std::string>();
                for (auto& ch : v) if (ch == '_') ch = ' ';
                std::cout << "  = " << v;
                if (x.contains("enforcement_reason"))
                    std::cout << " (" << x["enforcement_reason"].get<std::string>() << ")";
            }
            if (x["wrote_rule"].get<bool>()) std::cout << "  (wrote a rule; the file is read-only to the program)";
            if (x.contains("directive")) std::cout << "\n      " << x["directive"].get<std::string>();
            std::cout << "\n";
            if (x.contains("questions")) {
                const auto& q = x["questions"];
                std::cout << "      governs: " << q["governs"].get<std::string>()
                          << "   asked: " << q["asked"].get<std::string>() << "\n";
                std::cout << "      mechanism: " << q["mechanism"].get<std::string>() << "\n";
                std::cout << "      protected now: " << q["protected"].get<std::string>() << "\n";
                if (q.contains("hint")) {
                    const auto& h = q["hint"];
                    std::cout << "      hint (not protection): looks like " << h["setting"].get<std::string>()
                              << " -- " << h["edit"].get<std::string>() << "\n";
                    std::cout << "        what NAAb checks there: " << h["checks"].get<std::string>() << "\n";
                    if (h.contains("scope")) std::cout << "        note: " << h["scope"].get<std::string>() << "\n";
                    std::cout << "        that edit, by naab-gov diff: " << q["hint_effect"].get<std::string>() << "\n";
                }
                if (q.contains("proposal")) {
                    const auto& pr = q["proposal"];
                    std::cout << "      would protect it: add " << pr["add"].get<std::string>() << " to "
                              << pr["setting"].get<std::string>() << " (keeping the "
                              << pr["keeps"].get<size_t>() << " already listed)\n";
                    std::cout << "      that edit weakens: " << q["weakens"].get<std::string>() << "\n";
                }
                if (q.contains("caveat")) std::cout << "      note: " << q["caveat"].get<std::string>() << "\n";
            }
        }
    }

    const auto& g = out["guidance"];
    std::cout << "\nGuidance: ";
    if (g.contains("off")) {
        std::cout << "off\n";
    } else {
        std::cout << g["sections"].size() << " section(s)";
        if (g.contains("withheld")) std::cout << ", " << g["withheld"].get<size_t>() << " withheld";
        if (g.contains("defaulted"))
            std::cout << " (no guidance key: the project's instruction files and the run history, "
                         "shown at refusals only)";
        std::cout << "\n";
        for (const auto& s : g["sections"])
            std::cout << "  " << s["source"].get<std::string>() << " > " << s["heading"].get<std::string>() << "\n";
    }

    if (out.contains("history")) {
        const auto& h = out["history"];
        std::cout << "\nRun history: ";
        if (h.contains("unmeasurable")) {
            std::cout << "UNMEASURABLE: " << h["unmeasurable"].get<std::string>() << "\n";
        } else {
            std::cout << h["remembered"].size() << " refusal(s) remembered, " << h["repaired"].size()
                      << " repaired\n";
            for (const auto& x : h["remembered"])
                std::cout << "  refused: " << x["rule"].get<std::string>() << " (" << x["level"].get<std::string>()
                          << ")  " << x["file"].get<std::string>() << ":" << x["line"].get<int>() << "  fn "
                          << x["function"].get<std::string>() << "  run " << x["refused_in_run"].get<std::string>()
                          << "\n";
            for (const auto& x : h["repaired"])
                std::cout << "  repaired: " << x["rule"].get<std::string>() << " (" << x["level"].get<std::string>()
                          << ")  " << x["file"].get<std::string>() << "  fn " << x["function"].get<std::string>()
                          << "  refused in run " << x["refused_in_run"].get<std::string>() << ", passed in run "
                          << x["repaired_in_run"].get<std::string>() << "\n";
        }
    }

    std::cout << "\nNot shown:\n";
    for (const auto& n : out["not_shown"]) std::cout << "  - " << n.get<std::string>() << "\n";
    std::cout << "Not judged:\n";
    for (const auto& n : out["not_judged"]) std::cout << "  - " << n.get<std::string>() << "\n";
}

int unmeasurable(bool as_json, const std::string& reason) {
    if (as_json) {
        std::cout << json{{"verdict", "UNMEASURABLE"}, {"reason", reason}}.dump(2) << "\n";
    } else {
        std::cout << "UNMEASURABLE: " << reason << "\n";
    }
    return 2;
}

void usage() {
    std::cerr <<
        "Usage: naab-gov context TARGET [--config PATH] [--telemetry FILE] [--env NAME]\n"
        "                        [--agent-id NAME] [--hmac-key VALUE] [--json]\n\n"
        "What governs TARGET, and why: the rules that apply, where in the extends\n"
        "chain each is set, their rationale, what the project's files add, the\n"
        "guidance a refusal would show, and the run history's refusals and repairs.\n"
        "Report only: it runs nothing and writes nothing.\n\n"
        "  TARGET  rule:NAME, lang:NAME, agent:NAME, shape:NAME or file:PATH; a bare\n"
        "          name is a file when one exists, else an agent role, a language or\n"
        "          a rule\n"
        "  --config PATH     the govern.json to read (else the one a run would find)\n"
        "  --telemetry FILE  the run history's file (else govern.json's telemetry file, or\n"
        "                    .naab_cache/history.jsonl when its chain is off)\n"
        "  --env NAME        the environment (else governance.default_env)\n"
        "  --agent-id NAME   the agent id a run would have (else govern.json's)\n"
        "  --hmac-key VALUE  the key the telemetry chain was sealed with\n"
        "  --json            the report as JSON on stdout\n\n"
        "Exit: 0 a report; 2 UNMEASURABLE; 4 usage, or a govern.json that does not load.\n";
}

}  // namespace

int cmdContext(const std::vector<std::string>& args, const char* argv0) {
    self_path_for_context = naab::govcli::selfPath(argv0);
    std::string target, config_path, telemetry, env_name, agent_id, key;
    bool as_json = false, key_given = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto next = [&](std::string& v) {
            if (i + 1 >= args.size()) return false;
            v = args[++i];
            return true;
        };
        if (a == "--json") as_json = true;
        else if (a == "--help" || a == "-h") { usage(); return 0; }
        else if (a == "--config") { if (!next(config_path)) { usage(); return 4; } }
        else if (a == "--telemetry") { if (!next(telemetry)) { usage(); return 4; } }
        else if (a == "--env") { if (!next(env_name)) { usage(); return 4; } }
        else if (a == "--agent-id") { if (!next(agent_id)) { usage(); return 4; } }
        else if (a == "--hmac-key") { if (!next(key)) { usage(); return 4; } key_given = true; }
        else if (!a.empty() && a[0] == '-') {
            std::cerr << "naab-gov context: unknown option\n";
            usage();
            return 4;
        } else if (target.empty()) target = a;
        else { usage(); return 4; }
    }
    if (target.empty()) { usage(); return 4; }

    // The target's kind: an explicit prefix, else the first that fits.
    std::string kind, name = target;
    for (const auto& [prefix, k] : std::vector<std::pair<std::string, std::string>>{
             {"rule:", "rule"}, {"lang:", "language"}, {"language:", "language"},
             {"agent:", "agent"}, {"shape:", "shape"}, {"file:", "file"}}) {
        if (target.rfind(prefix, 0) == 0) { kind = k; name = target.substr(prefix.size()); break; }
    }
    if (name.empty()) { usage(); return 4; }
    std::error_code ec;
    if (kind.empty() && fs::exists(name, ec)) kind = "file";

    // The policy: the govern.json a run would find (from the file's directory
    // for a file, else from here), or the one named.
    naab::govcli::detachStdin();
    const fs::path here = fs::current_path(ec);
    fs::path start = here;
    if (kind == "file") start = fs::absolute(name, ec).parent_path();
    GovernanceEngine engine;
    if (!config_path.empty()) {
        if (!fs::is_regular_file(config_path, ec)) {
            std::cerr << "naab-gov context: govern.json not found: " << config_path << "\n";
            return 4;
        }
        const std::string abs = fs::absolute(config_path, ec).lexically_normal().string();
        if (!engine.loadProjectConfig(abs, kind == "file" ? start.string() : fs::path(abs).parent_path().string())) {
            std::cerr << "naab-gov context: govern.json does not load: " << engine.getLastError() << "\n";
            return 4;
        }
    } else if (!engine.discoverAndLoad(start.string())) {
        if (engine.getLastError() == "not_found")
            return unmeasurable(as_json, "no govern.json is found from " + plain(start.generic_string(), 200) +
                                             ", so nothing governs the target");
        std::cerr << "naab-gov context: govern.json does not load: " << engine.getLastError() << "\n";
        return 4;
    }
    // As a run: the agent id is the flag, else govern.json's; the environment
    // the flag, else governance.default_env.
    if (agent_id.empty()) agent_id = "anonymous";
    if (!engine.getRules().agent_id_config.empty() && agent_id == "anonymous")
        agent_id = engine.getRules().agent_id_config;
    engine.setAgentId(agent_id);
    engine.applyAgentRole();
    if (env_name.empty()) env_name = engine.getRules().default_env;
    if (!env_name.empty()) {
        if (!engine.getRules().environments.count(env_name)) {
            std::cerr << "naab-gov context: environment '" << env_name << "' is not in govern.json\n";
            return 4;
        }
        engine.applyEnvironment(env_name);
    }
    const GovernanceRules& rules = engine.getRules();

    if (kind.empty()) {
        if (findRole(rules, name)) kind = "agent";
        else if (naab::lang::findLanguage(name)) kind = "language";
        else kind = "rule";
    }

    const fs::path loaded = fs::path(engine.getLoadedPath());
    Ctx c{engine, loaded.parent_path(), {}, loaded};
    std::vector<std::string> notes;
    c.chain = readChain(loaded, notes);
    if (!key_given) key = GovernanceEngine::telemetryChainKeyFromEnvironment();
    if (telemetry.empty()) {
        // Where a run keeps the history (Bundle 22 PR 3, loadRunHistory()): the
        // telemetry file when its chain is on, else the private log in
        // .naab_cache/. A telemetry file with its chain off is still read when no
        // private log exists yet, as before (it may hold an older history).
        const auto& tel = rules.telemetry_output;
        const bool chain_on = tel.enabled && !tel.output_file.empty() && tel.tamper_evidence.enabled;
        const fs::path priv = c.config_dir / ".naab_cache" / "history.jsonl";
        std::error_code pec;
        if (!chain_on && fs::is_regular_file(priv, pec)) {
            telemetry = priv.lexically_normal().string();
        } else if (tel.enabled && !tel.output_file.empty()) {
            fs::path t = tel.output_file;
            if (t.is_relative()) t = c.config_dir / t;
            telemetry = t.lexically_normal().string();
        }
    }

    json out;
    out["verdict"] = "REPORT";
    out["target"] = {{"kind", kind}, {"name", plain(name, 200)}};
    json chain = json::array();
    for (const auto& f : c.chain) chain.push_back(plain(relTo(c.config_dir, f.path), 200));
    out["config"] = {{"file", plain(loaded.filename().string())},
                     {"chain", chain},
                     {"mode", engine.isActive() ? (rules.mode == naab::governance::GovernanceMode::AUDIT ? "audit" : "enforce") : "off"},
                     {"notes", notes}};
    json rule_entries = json::array();
    std::set<std::string> rule_names;
    auto addRule = [&](const std::string& r) {
        if (rule_names.insert(r).second) rule_entries.push_back(ruleEntry(c, r));
    };
    json guidance;
    // A rule's or a file's guidance is what its refusals show: the terminal
    // channel, which guidance the engine defaulted reaches too (Bundle 22 PR 3).
    // A language's or a role's is the pull, which defaulted guidance does not.
    const bool refusal_channel = kind == "rule" || kind == "file";
    if (!(refusal_channel ? engine.guidanceTerminalEnabled() : engine.guidanceEnabled())) guidance["off"] = true;
    const bool guidance_defaulted = refusal_channel && rules.guidance.defaulted && !guidance.contains("off");

    if (kind == "rule") {
        const auto info = GovernanceEngine::ruleSectionInfo(rules, name);
        if (info.section.empty())
            return unmeasurable(as_json, "no section of govern.json governs a rule named " + plain(name, 200));
        addRule(name);
        if (!guidance.contains("off")) {
            size_t withheld = 0;
            auto d = engine.guidanceForRefusal(name, &withheld);
            guidance = guidanceList(d, withheld);
        }
        const std::string last = name.substr(name.rfind('.') + 1);
        out["project_context"] = projectContext(c, c.config_dir.string(), [&](const auto& x) {
            const std::string m = x.mapped_rule;
            const std::string mlast = m.substr(m.rfind('.') + 1);
            return !mlast.empty() && (mlast == last || name.find(mlast) != std::string::npos);
        });
        out["history"] = historyFor(c, telemetry, key,
                                    [&](const std::string& r, const std::string&) { return r == name; });
    } else if (kind == "language") {
        const std::string runtime = naab::lang::runtimeLanguage(name);
        std::string by;
        json l;
        l["runtime"] = plain(runtime);
        l["verdict"] = languageVerdict(rules, runtime, by);
        if (!by.empty()) { l["by"] = by; addRule(by); }
        if (const auto* role = findRole(rules, engine.getAgentId())) {
            std::string rv = "allowed";
            if (naab::lang::languageListBlocks(role->blocked_languages, runtime) ||
                (!role->allowed_languages.empty() && !naab::lang::languageListAdmits(role->allowed_languages, runtime)))
                rv = "refused";
            l["role"] = plain(role->name);
            l["role_verdict"] = rv;
        }
        l["separate_process_refused"] = !rules.capabilities.shell.enabled || !rules.shell_allowed;
        json settings = json::array();
        auto it = rules.languages.per_language.find(naab::lang::canonicalLanguage(name));
        if (it != rules.languages.per_language.end()) {
            const auto& lc = it->second;
            auto count = [&](const char* what, size_t n) {
                if (n) settings.push_back(std::string(what) + ": " + std::to_string(n) + " (not listed)");
            };
            count("banned functions", lc.banned_functions.size());
            count("banned globals", lc.banned_globals.size());
            count("banned keywords", lc.banned_keywords.size());
            count("banned imports", lc.banned_imports.size());
            count("banned namespaces", lc.banned_namespaces.size());
            count("banned includes", lc.banned_includes.size());
            count("banned commands", lc.banned_commands.size());
            if (lc.timeout > 0) settings.push_back("a time limit");
            if (lc.max_lines > 0) settings.push_back("a line limit");
            if (lc.max_output_size > 0) settings.push_back("an output size limit");
        }
        l["settings"] = settings;
        out["language"] = l;
        addRule("languages.per_language.banned_functions");
        if (!guidance.contains("off"))
            guidance = guidanceList(engine.guidancePull(name, "", 5, false), 0);
        const std::string canon = naab::lang::canonicalLanguage(name);
        out["project_context"] = projectContext(c, c.config_dir.string(), [&](const auto& x) {
            return x.language == canon || x.mapped_rule.rfind(canon + ".", 0) == 0 ||
                   x.mapped_rule.rfind("*.", 0) == 0;
        });
    } else if (kind == "agent") {
        const auto* role = findRole(rules, name);
        if (!role) return unmeasurable(as_json, "govern.json defines no agent role named " + plain(name, 200));
        json a;
        a["name"] = plain(role->name);
        json actions = json::array();
        for (const auto& x : role->allowed_actions) actions.push_back(plain(x));
        a["allowed_actions"] = actions;
        a["shell_allowed"] = role->shell_allowed;
        a["shell_content_allowed"] = role->shell_content_allowed;
        a["network_allowed"] = role->network_allowed;
        json al = json::array(), bl = json::array();
        for (const auto& x : role->allowed_languages) al.push_back(plain(x));
        for (const auto& x : role->blocked_languages) bl.push_back(plain(x));
        a["allowed_languages"] = al;
        a["blocked_languages"] = bl;
        a["allowed_paths"] = std::to_string(role->allowed_paths.size()) + " (not listed)";
        a["blocked_paths"] = std::to_string(role->blocked_paths.size()) + " (not listed)";
        a["tools_enabled"] = role->tools_enabled;
        json tools = json::array();
        for (const auto& x : role->tools) tools.push_back(plain(x));
        a["tools"] = tools;
        a["output_contract"] = role->output_contract.format.empty() ? "none" : plain(role->output_contract.format);
        json sig = json::object();
        for (const auto& [k, v] : role->context_drift_signals) sig[plain(k)] = v;
        a["drift_signal_overrides"] = sig;
        a["propose"] = role->propose_candidates_max > 0;
        a["standing_lease"] = role->standing_lease_turns > 0 || role->standing_lease_seconds > 0;
        a["context_strategy"] = plain(role->context_strategy);
        out["agent"] = a;
        for (const char* r : {"agent_role.action_matrix", "agent_role.shell", "agent_role.network", "agent_role.language"})
            addRule(r);
        if (!guidance.contains("off"))
            guidance = guidanceList(engine.guidancePull(name, "", 5, false), 0);
        out["project_context"] = projectContext(c, c.config_dir.string(),
                                                [](const auto&) { return false; });
    } else if (kind == "shape") {
        const auto* sd = rules.shapes.find(name);
        if (!sd) return unmeasurable(as_json, "govern.json declares no shape named " + plain(name, 200));
        json sh;
        sh["name"] = plain(sd->name, 200);
        sh["fingerprint"] = naab::shape::fingerprint(*sd);
        // The structure the trail records, one copy (no clause text, no type);
        // every name in it goes through plain() for the terminal.
        std::function<json(const json&)> clean = [&](const json& v) -> json {
            if (v.is_string()) return v.get_ref<const std::string&>().empty() ? json("") : json(plain(v.get<std::string>(), 200));
            if (v.is_array()) { json a = json::array(); for (const auto& x : v) a.push_back(clean(x)); return a; }
            if (v.is_object()) { json o = json::object(); for (auto it = v.begin(); it != v.end(); ++it) o[it.key()] = clean(it.value()); return o; }
            return v;
        };
        sh["structure"] = clean(json::parse(naab::shape::structureJson(*sd)));
        sh["allow_extra_fields"] = sd->allow_extra_fields;
        sh["inject_prompt"] = sd->inject_prompt;
        sh["exclusive_actors"] = rules.shapes.exclusive_actors;
        out["shape"] = sh;
        // The rules a run of the shape refuses under (refuseShape()).
        for (const char* what : {"inputs", "output", "ensures", "program", "exclusive", "separation"})
            addRule("shapes." + name + "." + what);
        if (!guidance.contains("off")) {
            json all = json::array();
            size_t withheld_total = 0;
            for (const auto& r : rule_names) {
                size_t w = 0;
                for (const auto& d : engine.guidanceForRefusal(r, &w))
                    all.push_back({{"source", plain(d.source)}, {"heading", plain(d.heading)}});
                withheld_total += w;
            }
            guidance["sections"] = all;
            if (withheld_total > 0) guidance["withheld"] = withheld_total;
        }
        out["project_context"] = projectContext(c, c.config_dir.string(),
                                                [](const auto&) { return false; });
    } else {  // file
        const fs::path abs = fs::absolute(name, ec).lexically_normal();
        json f;
        f["path"] = plain(relTo(c.config_dir, abs), 200);
        auto verdict = [&](bool write) {
            const std::string why = engine.pathPolicyDenial(abs.string(), write);
            return why.empty() ? std::string("allowed") : std::string("refused");
        };
        f["read"] = verdict(false);
        f["write"] = verdict(true);
        json prot = json::array();
        const std::string canon = engine.resolvePolicyPath(abs.string());
        if (engine.isEvidenceLogPath(canon)) prot.push_back("governance evidence (telemetry, transcript or audit trail)");
        if (engine.isEngineStatePath(canon) || engine.isEngineStateDir(canon)) prot.push_back("engine state");
        if (engine.isGuidanceSourcePath(canon)) prot.push_back("a guidance source");
        if (engine.isGovernancePluginPath(canon)) prot.push_back("a governance plugin");
        if (engine.isProjectContextPath(canon)) prot.push_back("a project file whose text became a rule");
        const std::string fname = abs.filename().string();
        if (fname == "govern.json" || fname == "govern.json.sig") prot.push_back("the governance configuration");
        f["protected_as"] = prot;
        std::string text;
        if (abs.extension() == ".naab") {
            std::ifstream in(abs, std::ios::binary);
            std::ostringstream ss;
            ss << in.rdbuf();
            text = ss.str();
        }
        if (!text.empty()) {
            json blocks = json::array();
            for (const auto& lang : blockLanguages(text)) {
                std::string by;
                const std::string v = languageVerdict(rules, naab::lang::runtimeLanguage(lang), by);
                blocks.push_back({{"language", plain(lang)}, {"verdict", v}});
                if (!by.empty()) addRule(by);
            }
            f["blocks"] = blocks;
            json contracts = json::array();
            try {
                naab::lexer::Lexer lx(text);
                auto tokens = lx.tokenize();
                naab::parser::Parser parser(tokens);
                parser.setSource(text, abs.string());
                auto program = parser.parseProgram();
                for (const auto& fn : program->getFunctions()) {
                    auto it = rules.contracts.functions.find(fn->getName());
                    if (it == rules.contracts.functions.end()) continue;
                    const auto& fc = it->second;
                    json kinds = json::array();
                    if (!fc.must_call.empty()) kinds.push_back("must_call");
                    if (!fc.must_contain.empty()) kinds.push_back("must_contain");
                    if (!fc.must_produce.empty()) kinds.push_back("must_produce");
                    if (!fc.must_derive_from.empty()) kinds.push_back("must_derive_from");
                    if (!fc.must_vary.empty()) kinds.push_back("must_vary");
                    if (!fc.must_differentiate.empty()) kinds.push_back("must_differentiate");
                    if (!fc.must_handle_case.empty()) kinds.push_back("must_handle_case");
                    if (!fc.must_satisfy.empty()) kinds.push_back("must_satisfy");
                    if (!fc.requires_clauses.empty()) kinds.push_back("requires");
                    if (!fc.ensures_clauses.empty()) kinds.push_back("ensures");
                    if (fc.min_arity >= 0 || fc.max_arity >= 0) kinds.push_back("arity");
                    if (!fc.return_type.empty()) kinds.push_back("return_type");
                    contracts.push_back({{"function", plain(fn->getName())}, {"kinds", kinds}});
                    addRule("contracts." + fn->getName());
                }
                f["contracts"] = contracts;
            } catch (const std::exception&) {
                f["parse"] = "the file does not parse; its functions are not listed";
            }
            if (rules.manifest.required) {
                fs::path m = abs;
                m.replace_extension(".manifest.json");
                f["manifest"] = fs::exists(m, ec) ? "required, present beside the program (not verified here)"
                                                   : "required, and none is beside the program";
                addRule("manifest.required");
            }
        }
        out["file"] = f;
        const std::string rel = relTo(c.config_dir, abs);
        out["history"] = historyFor(c, telemetry, key, [&](const std::string&, const std::string& file) {
            return file == rel;
        });
        for (const auto& x : out["history"].value("remembered", json::array())) addRule(x["rule"].get<std::string>());
        if (!guidance.contains("off")) {
            json all = json::array();
            size_t withheld_total = 0;
            for (const auto& r : rule_names) {
                size_t w = 0;
                for (const auto& d : engine.guidanceForRefusal(r, &w))
                    all.push_back({{"source", plain(d.source)}, {"heading", plain(d.heading)}});
                withheld_total += w;
            }
            guidance["sections"] = all;
            if (withheld_total > 0) guidance["withheld"] = withheld_total;
        }
        out["project_context"] = projectContext(c, start.string(), [&](const auto& x) {
            return engine.resolvePolicyPath(x.source_path) == canon;
        });
    }
    out["rules"] = rule_entries;
    if (guidance_defaulted) guidance["defaulted"] = true;
    out["guidance"] = guidance;
    out["not_shown"] = notShown();
    out["not_judged"] = notJudged();

    if (as_json) std::cout << out.dump(2) << "\n";
    else printReport(out);
    return 0;
}
