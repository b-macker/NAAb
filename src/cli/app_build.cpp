// naab-lang build PROGRAM [-o FILE] [--unsigned]
//     One file that holds NAAb, the program, the NAAb modules it imports and its
//     rules, signed when NAAB_SIGNING_KEY names a key. Exit 0 written; 3 the
//     project's own rules refuse it; 4 anything else that stops the build. Nothing
//     is written unless it is 0.
//
// naab-lang inspect FILE [--show NAME]
//     What such a file holds and runs under, without running it. Exit 0 shown;
//     1 not an app; 4 a damaged app, or usage.
//
// A project must pass as a folder before it is packed: `run --lint-only` over the
// program, then every module through the loader and the compiler a run uses. So an
// app never runs something its folder would refuse, and the app may skip the path
// rules for its own modules (ModuleResolver::parseModuleFile()).
//
// What one file cannot carry is refused by name, never left out: an app without
// the hook or the baseline its rules name would run under weaker rules than its
// author wrote. notCarried() is that list; tests/cli/app_settings.tsv holds every
// setting that names a file or a program, and test_build_app.sh fails on one it
// does not list.

#include "app_build.h"
#include "gov_self.h"

#include "naab/compiler.h"
#include "naab/config.h"
#include "naab/governance.h"
#include "naab/language_descriptors.h"
#include "naab/lexer.h"
#include "naab/module_resolver.h"
#include "naab/parser.h"
#include "naab/paths.h"
#include "naab/project_files.h"
#include "naab/signed_text.h"
#include "naab/stdlib.h"
#include "naab/trust_store.h"
#include "naab/utf8_text.h"

#include <fmt/core.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <set>

namespace fs = std::filesystem;
using nlohmann::json;

namespace naab::cli {
namespace {

#ifdef _WIN32
#define APP_ENDING_NOTE ", with .exe at the end"
#else
#define APP_ENDING_NOTE ""
#endif

// Beside naab-lang in every download, and in an app that one of them built.
constexpr const char* kLicences = "naab-licenses.txt";

// Text from an app or a project, for the terminal: an app's author chose it, and
// must not be able to move the cursor, or turn or hide a line of what inspect
// prints. Characters beyond ASCII can do both (U+202E, U+009B), so none pass.
std::string plain(const std::string& text) {
    std::string out;
    for (const char c : text) out += (c < 0x20 || c > 0x7E) ? '?' : c;   // where char is signed, a byte past 0x7F is negative
    return out.size() > 200 ? out.substr(0, 200) + "..." : out;
}

std::string size(std::size_t bytes) {
    if (bytes < 1000) return std::to_string(bytes) + " B";
    return bytes < 1000000 ? fmt::format("{:.1f} KB", static_cast<double>(bytes) / 1e3)
                           : fmt::format("{:.1f} MB", static_cast<double>(bytes) / 1e6);
}

std::string list(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& i : items) out += (out.empty() ? "" : ", ") + plain(i);
    return out;
}

// ---- Reading the rules as written -------------------------------------------

std::vector<json> rulesAsWritten(const app::Contents& c) {
    std::vector<json> chain;
    for (const auto& name : c.rules) {
        const auto& text = c.files.at(name);
        json j;
        if (text.size() <= project::kMaxRulesBytes) j = json::parse(text, nullptr, false);
        chain.push_back(j.is_object() ? std::move(j) : json::object());
    }
    return chain;
}

const json* at(const json& j, const std::vector<std::string>& path) {
    const json* here = &j;
    for (const auto& key : path) {
        if (!here->is_object() || !here->contains(key)) return nullptr;
        here = &(*here)[key];
    }
    return here->is_null() ? nullptr : here;
}

const json* first(const std::vector<json>& chain, const std::vector<std::string>& path) {
    for (const auto& j : chain)
        if (const json* v = at(j, path)) return v;
    return nullptr;
}

std::string text(const json* v) { return v && v->is_string() ? v->get<std::string>() : ""; }

std::vector<std::string> strings(const json* v) {
    std::vector<std::string> out;
    if (v && v->is_string() && !v->get<std::string>().empty()) out.push_back(v->get<std::string>());
    if (v && v->is_array())
        for (const auto& i : *v)
            if (i.is_string()) out.push_back(i.get<std::string>());
    return out;
}

// `"shell": false` and `"shell": {"enabled": false}` say the same.
bool switchedOff(const std::vector<json>& chain, const std::string& capability) {
    const json* v = first(chain, {"capabilities", capability});
    if (v && v->is_boolean()) return !v->get<bool>();
    const json* e = first(chain, {"capabilities", capability, "enabled"});
    return e && e->is_boolean() && !e->get<bool>();
}

// Every value the files give a setting, for one a file it extends can switch on.
std::vector<std::string> every(const std::vector<json>& chain, const std::vector<std::string>& path) {
    std::vector<std::string> out;
    for (const auto& j : chain) {
        const std::string value = text(at(j, path));
        if (!value.empty() && std::find(out.begin(), out.end(), value) == out.end()) out.push_back(value);
    }
    return out;
}

bool switchedOn(const std::vector<json>& chain, const std::vector<std::string>& path) {
    return std::any_of(chain.begin(), chain.end(), [&](const json& j) {
        const json* v = at(j, path);
        return v && v->is_boolean() && v->get<bool>();
    });
}

// The run record's files. Naming one under `governance` switches it on.
std::vector<std::string> runRecords(const std::vector<json>& chain) {
    auto out = every(chain, {"governance", "telemetry"});
    if (out.empty() && !switchedOn(chain, {"telemetry", "enabled"})) return {};
    for (const auto& f : every(chain, {"telemetry", "output_file"})) out.push_back(f);
    return out;
}

// Every file NAAb itself writes in a run under these rules.
std::vector<std::string> filesWritten(const std::vector<json>& chain) {
    auto out = runRecords(chain);
    const auto add = [&](const std::vector<std::string>& files) { out.insert(out.end(), files.begin(), files.end()); };
    if (switchedOn(chain, {"telemetry", "transcript", "enabled"})) add(every(chain, {"telemetry", "transcript", "output_file"}));
    const auto audit = every(chain, {"audit", "level"});
    if (std::any_of(audit.begin(), audit.end(), [](const std::string& l) { return l != "none"; })) {
        const auto files = every(chain, {"audit", "output_file"});
        add(files.empty() ? std::vector<std::string>{governance::AuditConfig{}.output_file} : files);
    }
    for (const char* report : {"report_json", "report_sarif", "report_junit"}) {
        add(every(chain, {"governance", report}));
        add(every(chain, {"output", "file_output", report}));
    }
    return out;
}

// ---- What the program needs from the machine ---------------------------------

struct Needs {
    std::set<std::string> languages, programs;
    bool computed = false;   // starts a program or a language named only when it runs
};

Needs needsOf(const app::Contents& c) {
    using T = lexer::TokenType;
    Needs n;
    for (const auto& [name, source] : c.files) {
        if (name == kLicences || std::find(c.rules.begin(), c.rules.end(), name) != c.rules.end()) continue;
        std::vector<lexer::Token> t;
        try {
            t = lexer::Lexer(source).tokenize();
        } catch (const std::exception&) {
            n.computed = true;
            continue;
        }
        for (std::size_t i = 0; i < t.size(); ++i) {
            if (t[i].type == T::USE && i + 2 < t.size() && t[i + 2].type == T::AS &&
                (t[i + 1].value == "process" || t[i + 1].value == "codegen")) {
                n.computed = true;   // called by another name from here on
            } else if (t[i].type == T::INLINE_CODE) {
                const auto tag = t[i].value.substr(0, t[i].value.find_first_of("[:-"));
                n.languages.insert(lang::runtimeLanguage(tag));
            } else if (t[i].type == T::RUNTIME && i + 3 < t.size() && t[i + 2].type == T::EQ) {
                n.languages.insert(lang::runtimeLanguage(t[i + 3].value));
            } else if (i + 4 < t.size() && t[i + 1].type == T::DOT && t[i + 3].type == T::LPAREN &&
                       (t[i].value == "process" || t[i].value == "codegen") &&
                       t[i + 2].value.rfind("run", 0) == 0) {
                if (t[i + 4].type != T::STRING) n.computed = true;
                else if (t[i].value == "process") n.programs.insert(t[i + 4].value);
                else n.languages.insert(lang::runtimeLanguage(t[i + 4].value));
            }
        }
    }
    return n;
}

// Languages NAAb runs without starting another program.
bool builtIn(const std::string& language) {
    return language == "javascript" || language == "sql" || language == "sqlite";
}

// ---- What an app cannot carry ------------------------------------------------

struct NotCarried { std::string setting, why; };

std::vector<NotCarried> notCarried(const governance::GovernanceRules& r) {
    std::vector<NotCarried> out;
    const auto no = [&](bool used, const char* setting, const char* why) {
        if (used) out.push_back({setting, why});
    };
    const char* program = "it starts a program of yours that the app does not hold";
    const char* file = "it reads a file beside the rules that the app does not hold";
    const char* kept = "it keeps a file between runs, and an app keeps nothing";
    no(!r.hooks.on_violation.command.empty(), "hooks.on_violation", program);
    no(!r.hooks.on_override.command.empty(), "hooks.on_override", program);
    no(!r.hooks.on_complete.command.empty(), "hooks.on_complete", program);
    no(!r.hooks.pre_check.command.empty(), "hooks.pre_check", program);
    no(!r.hooks.post_check.command.empty(), "hooks.post_check", program);
    no(r.prerequisites.enabled, "prerequisites", "it runs commands to check your machine");
    no(!r.governance_plugins.empty(), "governance_plugins", file);
    // The history source names what earlier runs refused; an app has no earlier runs.
    no(r.guidance.enabled && !r.guidance.defaulted &&
           std::any_of(r.guidance.sources.begin(), r.guidance.sources.end(),
                       [](const auto& s) { return s.type != "history"; }),
       "guidance", file);
    no(r.project_context.enabled, "project_context", "it reads instruction files around the program");
    no(r.manifest.required, "manifest.required", file);
    no(!r.approval.approver_keys.empty(), "approval", file);
    no(r.audit.provenance.sign_records, "audit.provenance.sign_records",
       "it signs with a key file that must not leave your machine");
    no(r.agent_review.enabled, "agent_review", "it reviews the program, which is your check and not its user's");
    no(!r.output.voice.empty(), "output.voice", "it explains the program's mistakes to its author");
    no(r.lint_only_config, "governance.lint_only", "the app would check itself and run nothing");
    no(r.baselines.enabled || r.record_baselines || r.check_baselines, "baselines", kept);
    no(r.governance_baseline.enabled || r.baseline_save, "governance_baseline", kept);
    no(r.code_quality.drift_detection.enabled || r.drift_baseline_save, "code_quality.drift_detection", kept);
    no(r.scoring_calibration.enabled, "scoring_calibration", kept);
    no(r.polyglot_optimization.verification.drift_tracking.enabled,
       "polyglot_optimization.verification.drift_tracking", kept);
    return out;
}

// A key written into the rules themselves. Read from the text: once loaded, a key
// read from a variable sits in the same field.
std::vector<std::string> keysWritten(const std::vector<json>& chain) {
    static const std::vector<std::vector<std::string>> kKeys = {
        {"telemetry", "tamper_evidence", "hmac_key"}, {"audit", "tamper_evidence", "hmac_key"},
        {"telemetry", "webhook_auth_header"}, {"api", "key"},
    };
    std::vector<std::string> out;
    for (const auto& j : chain) {
        for (const auto& path : kKeys) {
            if (text(at(j, path)).empty()) continue;
            std::string name;
            for (const auto& p : path) name += (name.empty() ? "" : ".") + p;
            out.push_back(name);
        }
        if (const json* keys = at(j, {"api", "keys"}); keys && keys->is_array())
            for (const auto& k : *keys)
                if (!text(at(k, {"key"})).empty()) { out.push_back("api.keys"); break; }
    }
    return out;
}

// ---- Collecting the files ----------------------------------------------------

struct Refused : std::runtime_error { using std::runtime_error::runtime_error; };

class Collector {
public:
    Collector(governance::GovernanceEngine& gov, app::Contents& c, const fs::path& rules_dir)
        : gov_(gov), c_(c), rules_dir_(fs::canonical(rules_dir)) {}

    // The program that starts. The checks of its own text ran in the child
    // (`run --lint-only`); this compile is for its imports.
    void program(const fs::path& file) {
        const fs::path path = fs::canonical(file.parent_path()) / file.filename();
        const auto source = project::readText(path.string());
        if (!source) throw Refused("cannot read " + path.string());
        c_.program = add(path, *source);
        lexer::Lexer lexer(*source);
        const auto tokens = lexer.tokenize();
        parser::Parser parser(tokens);
        parser.setSource(*source, path.string());
        const auto ast = parser.parseProgram();
        vm::Compiler compiler;
        compiler.setSourceText(*source);
        if (!compiler.compile(*ast, path.string()))
            throw Refused(path.string() + " does not compile: " + compiler.getLastError());
        imports(path, compiler.getImportSpecs());
    }

private:
    governance::GovernanceEngine& gov_;
    app::Contents& c_;
    fs::path rules_dir_;
    stdlib::StdLib lib_;
    modules::ModuleResolver resolver_;
    std::map<std::string, std::string> names_;   // name in the app -> path here
    std::vector<std::string> open_;              // modules being loaded, for a cycle

    // A name that says nothing about this machine: from the rules' folder, or
    // from the folder of shared modules it was found in.
    std::string nameOf(const fs::path& path) const {
        const fs::path home = fs::path(paths::home()) / ".naab" / "modules";
        for (const auto& [base, prefix] : std::vector<std::pair<fs::path, std::string>>{
                 {rules_dir_, ""}, {fs::weakly_canonical(home), "_shared/"},
                 {"/usr/local/naab/modules", "_system/"}}) {
            const auto rel = path.lexically_relative(base);
            if (!rel.empty() && *rel.begin() != "..") return prefix + rel.generic_string();
        }
        std::string name;
        for (const auto& part : path.lexically_relative(rules_dir_))
            name += (name.empty() ? "" : "/") + (part == ".." ? std::string("_up") : part.generic_string());
        // On Windows no path leads from one drive to another.
        if (name.empty()) throw Refused(path.string() + " is on another drive than the rules. Keep them on one.");
        return name;
    }

    std::string add(const fs::path& path, const std::string& source) {
        const std::string name = nameOf(path);
        const auto [it, fresh] = names_.emplace(name, path.string());
        if (!fresh && it->second != path.string())
            throw Refused(it->second + " and " + path.string() + " would have one name in the app, " + name);
        c_.files[name] = source;
        return name;
    }

    void imports(const fs::path& from, const std::vector<std::string>& specs) {
        const auto slash = nameOf(from).rfind('/');
        const std::string folder = slash == std::string::npos ? "" : nameOf(from).substr(0, slash);
        for (const auto& spec : specs) {
            std::string bare = spec.substr(spec.rfind('/') + 1);   // as the VM's import decides
            if (bare.size() > 5 && bare.compare(bare.size() - 5, 5, ".naab") == 0) bare.resize(bare.size() - 5);
            if (lib_.hasModule(bare)) continue;
            if (spec.rfind("http://", 0) == 0 || spec.rfind("https://", 0) == 0)
                throw Refused(from.string() + " imports " + spec + ". An app cannot hold a module that is "
                              "fetched when it runs: save it in the project and import the file.");
            const auto found = resolver_.resolve(spec, from.parent_path());
            if (!found) throw Refused("Module not found: " + spec + " (imported by " + from.string() + ")");
            std::error_code ec;
            if (!gov_.getRules().capabilities.filesystem.allow_symlinks && fs::is_symlink(*found, ec))
                throw Refused("Import error: symlink imports are blocked by governance policy: " + found->string());
            c_.imports[{folder, spec}] = module(modules::ModuleResolver::canonicalizePath(*found));
        }
    }

    std::string module(const std::string& path) {
        if (std::find(open_.begin(), open_.end(), path) != open_.end())
            throw Refused("Import error: circular import detected\n\n  Module: " + path +
                          "\n  is already being loaded.\n\n  Help:\n"
                          "  - Break the cycle by extracting shared code into a third module");
        const std::string name = nameOf(path);
        if (c_.files.count(name) && names_[name] == path && c_.program != name) return name;
        const auto loaded = resolver_.loadModule(path);   // the path rules, as in a run
        if (!loaded || !loaded->ast) throw Refused("Failed to load module: " + path);
        add(path, loaded->source);
        vm::Compiler compiler;
        compiler.setGovernance(&gov_);
        compiler.setSourceText(loaded->source);
        if (!compiler.compileModule(*loaded->ast, path))
            throw Refused("Failed to compile module: " + path + " (" + compiler.getLastError() + ")");
        open_.push_back(path);
        imports(path, compiler.getImportSpecs());
        open_.pop_back();
        return name;
    }
};

// ---- The files the program reads (app.files) ----------------------------------

// An app reads and checks itself whole each time it starts, so its files cost
// every start: 0.8 to 1.2 s and 300 MB of memory with 96 MB of them, 0.09 s with
// none (measured on a 4-core cloud machine, A395).
constexpr std::uintmax_t kMostData = 100ULL * 1024 * 1024;

class DataCollector {
public:
    DataCollector(governance::GovernanceEngine& gov, app::Contents& c, const fs::path& rules_dir)
        : gov_(gov), c_(c), dir_(rules_dir) {}

    std::vector<std::string> left_out;   // hidden names in a listed folder

    void collect(const std::vector<json>& chain) {
        for (std::size_t i = 1; i < chain.size(); ++i)
            if (at(chain[i], {"app", "files"}))
                throw Refused("app.files is written in " + gov_.configChainFiles()[i] + ". List what goes into "
                              "the app in the project's own govern.json, so that nothing comes from elsewhere.");
        const auto listed = strings(at(chain[0], {"app", "files"}));
        if (listed.empty()) return;
        if (const auto why = gov_.filesystemGateDenial(/*write=*/false); !why.empty())
            throw Refused("app.files lists files, and the rules let the program read none (" + why + ")");
        for (const auto& entry : listed) {
            std::string name = fs::path(entry).lexically_normal().generic_string();
            while (!name.empty() && name.back() == '/') name.pop_back();
            noLinkTo(name);
            std::error_code ec;
            const auto st = fs::status(dir_ / name, ec);
            if (fs::is_directory(st)) folder(name);
            else if (fs::exists(st)) file(name);
            else throw Refused("app.files lists " + entry + ", and there is no such file or folder");
        }
        left_out.erase(std::remove_if(left_out.begin(), left_out.end(),
                                      [&](const std::string& n) { return c_.data.count(n) > 0; }), left_out.end());
        std::sort(left_out.begin(), left_out.end());   // the disk's order differs from machine to machine
        for (const auto& written : filesWritten(chain)) {
            const std::string name = project::oneCase(fs::path(written).lexically_normal().generic_string());
            const bool inside =
                std::any_of(c_.data.begin(), c_.data.end(), [&](const auto& d) { return project::oneCase(d.first) == name; }) ||
                std::any_of(c_.data_folders.begin(), c_.data_folders.end(),
                            [&](const std::string& f) { return name.rfind(project::oneCase(f) + "/", 0) == 0; });
            if (inside) throw Refused("NAAb writes its record to " + written + ", which app.files lists as read only");
        }
    }

private:
    governance::GovernanceEngine& gov_;
    app::Contents& c_;
    fs::path dir_;
    std::uintmax_t size_ = 0;

    // A link can lead anywhere, and to somewhere else tomorrow.
    void noLinkTo(const std::string& name) const {
        std::error_code ec;
        fs::path way = dir_;
        for (const auto& part : fs::path(name)) {
            way /= part;
            if (fs::is_symlink(fs::symlink_status(way, ec)))
                throw Refused(way.lexically_relative(dir_).generic_string() + " is a link. An app holds files, "
                              "not links: list the file it leads to, or put a copy there.");
        }
    }

    void folder(const std::string& name) {
        c_.data_folders.push_back(name);
        const std::size_t before = c_.data.size(), hidden = left_out.size();
        std::vector<fs::path> found;
        for (fs::recursive_directory_iterator it(dir_ / name), end; it != end; ++it) {
            const std::string own = it->path().filename().string();
            if (own[0] == '.') {
                left_out.push_back(it->path().lexically_relative(dir_).generic_string());
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_symlink() || !it->is_directory()) found.push_back(it->path());
        }
        std::sort(found.begin(), found.end());
        for (const auto& path : found) {
            const std::string below = path.lexically_relative(dir_).generic_string();
            noLinkTo(below);
            file(below);
        }
        if (c_.data.size() == before && std::none_of(c_.data.begin(), c_.data.end(),
                [&](const auto& d) { return d.first.rfind(name + "/", 0) == 0; }))
            throw Refused("app.files lists " + name + "/, which holds no file" +
                          (left_out.size() > hidden ? " but hidden ones. Name one to pack it." : ""));
    }

    void file(const std::string& name) {
        const fs::path path = dir_ / name;
        std::error_code ec;
        if (!fs::is_regular_file(path, ec)) throw Refused(name + " is not a file that can be packed");
        if (text::validUtf8(name) != name ||
            std::any_of(name.begin(), name.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x20 || ch == 0x7F; }))
            throw Refused(plain(name) + ": an app cannot hold a file of that name. Rename it in plain letters.");
        for (const auto& rules : gov_.configChainFiles())
            if (fs::equivalent(path, rules, ec) || path == fs::path(rules + ".sig"))
                throw Refused("app.files lists " + name + ", which belongs to the rules. The app holds them already.");
        if (const auto why = gov_.pathPolicyDenial(path.string(), /*write=*/false); !why.empty())
            throw Refused("app.files lists " + name + ", which the rules do not let the program read");
        size_ += fs::file_size(path, ec);
        if (size_ > kMostData)
            throw Refused("app.files lists more than " + std::to_string(kMostData / (1024 * 1024)) + " MB, up to " + name +
                          ". An app reads itself whole each time it starts. Let the program read large files from the "
                          "folder it is run in.");
        const auto bytes = project::readBytes(path.string());
        if (!bytes) throw Refused("cannot read " + name);
        for (const auto& [other, _] : c_.data)   // on a disk that tells letters apart
            if (other != name && project::oneCase(other) == project::oneCase(name))
                throw Refused("app.files lists " + other + " and " + name + ", which are one name on most machines of this kind");
        c_.data[name] = *bytes;
    }
};

std::string signedOn(const app::Contents& c) {
    if (c.signature.empty()) return "no";
    const auto signature = security::parseTextSignature(c.signature);
    const std::time_t when = signature ? static_cast<std::time_t>(signature->signed_at) : 0;
    char day[16] = "";
    std::tm utc{};
#ifdef _WIN32
    ::gmtime_s(&utc, &when);
#else
    ::gmtime_r(&when, &utc);
#endif
    std::strftime(day, sizeof day, "%Y-%m-%d", &utc);
    return std::string(day) + ", with key " + security::CryptoUtils::ed25519Fingerprint(c.signer);
}

// What this machine makes of the key: "" when it trusts it for rules, as a run
// decides it in GovernanceEngine::verifySignatureImpl().
std::string whyNotTrusted(const app::Contents& c) {
    if (c.signature.empty()) return "It is not signed.";
    if (!security::TrustStore::systemStoreProblem().empty())
        return "This machine's key store cannot be used, so its signature cannot be checked.";
    const auto signature = security::parseTextSignature(c.signature);
    for (const auto& [fingerprint, pem] : security::TrustStore::loadKeys()) {
        if (!signature || !security::signatureHolds(c.signed_text, *signature, pem)) continue;
        if (security::TrustStore::keyAllows(security::TrustStore::loadKeyMetadata(fingerprint), "policy")) return "";
        return "This machine does not trust the key it is signed with for rules.";
    }
    return "This machine does not know the key it is signed with, so the signature does not\nsay who made it.";
}

// stderr to the null device while this lives: the child has already printed what
// loading these rules says.
class Quiet {
public:
    Quiet() {
        fflush(stderr);
#ifdef _WIN32
        saved_ = ::_dup(2);
        const int null = ::_open("NUL", _O_WRONLY);
        if (null >= 0) { ::_dup2(null, 2); ::_close(null); }
#else
        saved_ = ::dup(2);
        const int null = ::open("/dev/null", O_WRONLY);
        if (null >= 0) { ::dup2(null, 2); ::close(null); }
#endif
    }
    ~Quiet() {
        fflush(stderr);
        if (saved_ < 0) return;
#ifdef _WIN32
        ::_dup2(saved_, 2);
        ::_close(saved_);
#else
        ::dup2(saved_, 2);
        ::close(saved_);
#endif
    }
private:
    int saved_ = -1;
};

int stop(int rc, const std::string& why) {
    fprintf(stderr, "naab-lang build: %s\n", why.c_str());
    return rc;
}

int build(const fs::path& program, const fs::path& out, bool leave_unsigned) {
    std::error_code ec;
    // Asked first: a key that cannot sign must not end in an app without a signature.
    std::string signing_key;
    if (const char* path = std::getenv("NAAB_SIGNING_KEY"); path && *path && !leave_unsigned) {
        signing_key = governance::GovernanceEngine::readSigningKeyForCLI();
        if (security::CryptoUtils::ed25519PublicFromPrivate(signing_key).empty())
            return stop(4, "NAAB_SIGNING_KEY names " + std::string(path) + ", which is not a private key made "
                           "by naab-lang --keygen. Correct it, or build with --unsigned.");
    }
    const std::string self = govcli::selfPath(nullptr);
    if (!fs::path(platform::plainPath(self)).is_absolute())
        return stop(4, "NAAb cannot find its own file. Move it to a folder with a plainer name.");

    // 1. The project's own check, by the run's own code: everything a run
    //    decides before it starts the program.
    {
        std::string child_out, child_err;
        const int rc = govcli::runSelf(self, {"run", "--lint-only", "--", program.string()}, child_out, child_err);
        fputs(child_err.c_str(), stderr);
        if (rc != 0) {
            fputs(child_out.c_str(), stderr);
            return stop(rc == 3 ? 3 : 4, "this project does not pass its own check, so no app was made");
        }
    }

    // 2. The rules, as a run of this program finds them. Each file is read once:
    //    what is checked here is what is packed.
    const project::ReadOnce read_once;
    governance::GovernanceEngine gov;
    bool loaded;
    {
        const Quiet quiet;
        gov.holdEngineLimitNotices(true);
        loaded = gov.discoverAndLoad(program.parent_path().string());
    }
    if (!loaded)
        return stop(4, gov.getLastError() == "not_found"
            ? "there is no govern.json for " + program.string() + ". An app carries its rules, so it needs one."
            : "the rules could not be loaded");
    app::Contents c;
    c.naab_version = NAAB_VERSION_STRING;
    const auto& chain_files = gov.configChainFiles();
    const std::string public_key = security::CryptoUtils::ed25519PublicFromPrivate(signing_key);
    const bool keys_here = security::TrustStore::hasKeys();   // then the check above verified the rules
    bool is_signed = false;
    for (std::size_t i = 0; i < chain_files.size(); ++i) {
        const auto rules = project::readBytes(chain_files[i]);
        if (!rules) return stop(4, "cannot read " + chain_files[i]);
        if (project::isSigned(chain_files[i])) {
            is_signed = true;
            // Rules changed after they were signed must not leave here signed again.
            const auto beside = project::readText(chain_files[i] + ".sig", 4096);
            const auto text = project::readText(chain_files[i]);
            std::string stored = beside.value_or("");
            while (!stored.empty() && (stored.back() == '\n' || stored.back() == '\r')) stored.pop_back();
            const auto signature = security::parseTextSignature(stored);
            if (!signing_key.empty() && !keys_here &&
                !(text && signature && security::signatureHolds(*text, *signature, public_key)))
                return stop(4, chain_files[i] + " was changed after it was signed, or signed with another key, "
                               "and this machine has no trusted key to check it with. No app was made.");
        }
        // Numbered, not named by their path: one can be at ~/ or anywhere else.
        const std::string name = i == 0 ? "govern.json"
            : ".rules/" + std::to_string(i) + "/" + fs::path(chain_files[i]).filename().string();
        c.rules.push_back(name);
        c.files[name] = *rules;
    }
    const auto chain = rulesAsWritten(c);
    const json* mode = first(chain, {"mode"});
    std::string mode_name = mode ? text(mode) : "enforce";
    std::transform(mode_name.begin(), mode_name.end(), mode_name.begin(), ::tolower);
    if (mode_name != "enforce" || gov.getMode() != governance::GovernanceMode::ENFORCE)
        return stop(4, "the rules are in mode \"" + plain(mode_name) + "\", which refuses nothing. "
                       "An app's rules must be in mode \"enforce\".");
    if (is_signed && signing_key.empty() && !leave_unsigned)
        return stop(4, "these rules are signed, so the app should be too. Name your private key in "
                       "NAAB_SIGNING_KEY, or build with --unsigned to make one that is not signed.");

    // 3. What one file cannot carry.
    std::string all;
    for (const auto& n : notCarried(gov.getRules()))
        all += "\n  - " + n.setting + ": " + n.why;
    if (!all.empty())
        return stop(4, "the rules use settings an app cannot carry yet:" + all +
                       "\n  Leaving one out would ship weaker rules than you wrote, so no app was made.");

    // 4. The program and every module it imports, judged as a run judges them:
    //    the role and the environment laid over the rules, loading from main.
    governance::GovernanceEngine::setCurrent(&gov);
    struct Uncurrent { ~Uncurrent() { governance::GovernanceEngine::setCurrent(nullptr); } } uncurrent;
    gov.setAgentId(gov.getRules().agent_id_config.empty() ? "anonymous" : gov.getRules().agent_id_config);
    gov.setOverrideEnabled(gov.getRules().allow_override);
    gov.applyAgentRole();
    if (!gov.getRules().default_env.empty()) gov.applyEnvironment(gov.getRules().default_env);
    std::vector<std::string> left_out;
    try {
        const governance::ScopedFunctionContext in_main(&gov, "main");
        Collector(gov, c, gov.getGovernDir()).program(program);
        DataCollector data(gov, c, gov.getGovernDir());
        data.collect(chain);
        left_out = std::move(data.left_out);
    } catch (const governance::GovernanceHardError& e) {
        return stop(3, std::string("the project's rules refuse one of its modules, so no app was made\n") + e.what());
    } catch (const std::exception& e) {
        return stop(4, e.what());
    }

    // 5. Anyone who gets the file can read it.
    for (const auto& key : keysWritten(chain))
        return stop(4, "the rules hold a key in " + key + ". Anyone can read what is in an app: name a "
                       "variable instead, and whoever runs it sets the variable.");
    std::vector<std::pair<std::string, const std::string*>> readable;
    for (const auto* files : {&c.files, &c.data})
        for (const auto& [name, bytes] : *files) readable.emplace_back(name, &bytes);
    // In pieces that overlap by more than any key is long: the search gives up on
    // one text of many megabytes.
    const auto holdsKey = [&](std::string_view text) {
        constexpr std::size_t kPiece = 64 * 1024, kShared = 4 * 1024;
        for (std::size_t from = 0;; from += kPiece - kShared) {
            if (!gov.firstSecretPattern(std::string(text.substr(from, kPiece))).empty()) return true;
            if (from + kPiece >= text.size()) return false;
        }
    };
    for (const auto& [name, bytes] : readable) {
        const std::string_view source = *bytes;
        std::size_t line = 1, from = 0;
        while (from <= source.size()) {
            const std::size_t end = std::min(source.find('\n', from), source.size());
            if (holdsKey(source.substr(from, end - from)))
                return stop(4, name + ":" + std::to_string(line) + " looks like a key or a password. Anyone "
                               "can read what is in an app: read it from a variable instead.");
            from = end + 1;
            ++line;
        }
        if (holdsKey(source))
            return stop(4, name + " holds what looks like a key or a password. Anyone can read what is in an app.");
    }

    // 6. The licence texts of what is in every copy of NAAb. The downloads hold
    //    them beside naab-lang; a NAAb built from source has none.
    const auto licences = project::readBytes((fs::path(self).parent_path() / kLicences).string());
    if (licences) c.files[kLicences] = *licences;

    // 7. Written, then opened again as an app opens itself.
    std::string error;
    c.naab_sha256 = app::openFile(self).engine_sha256;
    if (!app::write(self, app::pack(c, signing_key), out.string(), error)) return stop(4, error);
    const auto again = app::openFile(out.string());
    if (again.what != app::Opened::What::App) {
        fs::remove(out, ec);
        return stop(4, "the app did not read back whole (" + again.why + "), so it was removed");
    }
    fmt::print("{}: {:.1f} MB\n\n{}", plain(out.filename().string()),
               static_cast<double>(fs::file_size(out, ec)) / 1e6, describeApp(again.contents, /*most_files=*/20));
    if (keys_here && !whyNotTrusted(again.contents).empty())
        fmt::print("\nIt does not run on this machine. {}\n", whyNotTrusted(again.contents));
    if (!left_out.empty())
        fmt::print("\nNot in it, because hidden files are left out of a folder: {}\n"
                   "To pack one, name it in app.files.\n", list(left_out));
    if (!licences)
        fmt::print("\nIt holds no licence texts, because there is no {} beside {}.\n"
                   "Whoever you give an app to is owed them: the downloads of NAAb have that file.\n",
                   kLicences, self);
    return 0;
}

}  // namespace

std::string runRecordAddress(const app::Contents& c) {
    const auto chain = rulesAsWritten(c);
    return runRecords(chain).empty() ? "" : plain(text(first(chain, {"telemetry", "webhook_url"})));
}

AppNeeds appNeeds(const app::Contents& c) {
    const Needs n = needsOf(c);
    AppNeeds out;
    out.python = n.computed || n.languages.count("python") > 0;
    out.subprocess = n.computed || !n.programs.empty();
    if (!out.subprocess) {
        for (const auto& l : n.languages) {
            if (!builtIn(l) && l != "python") {
                out.subprocess = true;
                break;
            }
        }
    }
    return out;
}

std::string describeApp(const app::Contents& c, std::size_t most_files) {
    const auto chain = rulesAsWritten(c);
    std::string out;
    const auto row = [&](const std::string& what, const std::string& value) {
        out += fmt::format("  {:<11} {}\n", what, value);
    };
    std::vector<std::string> modules, rules;
    for (const auto& [name, source] : c.files)
        if (name != c.program && name != kLicences &&
            std::find(c.rules.begin(), c.rules.end(), name) == c.rules.end())
            modules.push_back(name);
    out += "Inside it\n";
    row("NAAb", plain(c.naab_version));
    row("program", plain(c.program));
    if (!modules.empty()) row("modules", list(modules));
    row("rules", list(c.rules));
    row("signed", signedOn(c));
    if (c.files.count(kLicences)) row("licences", std::string("of NAAb and what is in it, in ") + kLicences);

    if (!c.data.empty()) {
        out += "\nFiles its program reads, inside it and read only\n";
        std::size_t shown = 0, all = 0;
        for (const auto& [name, bytes] : c.data) {
            all += bytes.size();
            if (shown < most_files) { row(size(bytes.size()), plain(name)); ++shown; }
        }
        if (c.data.size() > shown)
            row(size(all), "in all, in " + std::to_string(c.data.size()) + " files. naab-lang inspect names them all");
        out += "  A file of that name in your folder is left alone, and not read. A program or\n"
               "  a Python block that it starts does not see the ones inside.\n";
    }

    out += "\nIts rules, as its author wrote them\n";
    const std::string mode = text(first(chain, {"mode"}));
    row("mode", mode.empty() ? "enforce" : plain(mode));
    const std::string level = text(first(chain, {"security", "sandbox_level"}));
    row("sandbox", level.empty() ? "standard" : plain(level));
    {
        const json* v = first(chain, {"capabilities", "filesystem"});
        std::string m = v && v->is_string() ? v->get<std::string>()
                                            : text(first(chain, {"capabilities", "filesystem", "mode"}));
        if (v && v->is_boolean()) m = v->get<bool>() ? "write" : "none";
        const auto allowed = strings(first(chain, {"capabilities", "filesystem", "allowed_paths"}));
        const json* rh = first(chain, {"capabilities", "filesystem", "reject_hardlinks"});
        const bool reject_hl = rh && rh->is_boolean() && rh->get<bool>();
        std::string what = m == "none" ? "none" : m == "read" ? "reads" : "reads and writes";
        if (m != "none") {
            what += allowed.empty() ? ", in any folder" : " in " + list(allowed);
            what += reject_hl ? ", rejects hard links" : " (hard links follow OS permissions)";
        }
        row("files", what);
    }
    std::set<std::string> seen, keys;
    std::vector<std::string> agents;
    for (const auto& j : chain) {
        const json* roles = at(j, {"agents"});
        if (!roles || !roles->is_object()) continue;
        for (const auto& [name, a] : roles->items()) {
            if (name.rfind("_", 0) == 0 || !a.is_object() || !seen.insert(name).second) continue;
            const auto models = strings(at(a, {"model"}));
            const std::string base = text(at(a, {"api_base"}));
            agents.push_back(plain(name) + (models.empty() ? "" : " asks " + list(models)) +
                             (base.empty() ? "" : " at " + plain(base)));
            for (const auto& v : strings(at(a, {"api_key_env"}))) keys.insert(v);
        }
    }
    {
        const auto hosts = strings(first(chain, {"capabilities", "network", "allowed_hosts"}));
        const json* iop = first(chain, {"capabilities", "network", "ignore_operator_proxy"});
        const bool ignore_proxy = iop && iop->is_boolean() && iop->get<bool>();
        std::string what = switchedOff(chain, "network") ? "off" : hosts.empty() ? "any address" : list(hosts);
        // The network switch is about what the program does itself.
        if (!agents.empty() && what != "any address") what += ", and the model provider of each agent below";
        if (what != "off") {
            what += ignore_proxy ? " (direct; ignores launch-time proxy/CA)"
                                 : " (honors launch-time proxy/CA env)";
        }
        row("network", what);
    }
    row("shell", switchedOff(chain, "shell") ? "off" : "on: it can start other programs");
    {
        const json* read = first(chain, {"capabilities", "env_vars", "read"});
        const auto only = strings(first(chain, {"capabilities", "env_vars", "allowed_read"}));
        const auto never = strings(first(chain, {"capabilities", "env_vars", "blocked_read"}));
        row("variables", read && read->is_boolean() && !read->get<bool>() ? "reads none"
                         : !only.empty() ? "reads " + list(only)
                         : "reads any" + (never.empty() ? "" : " but " + list(never)));
    }
    for (const auto& a : agents) row("agent", a);

    out += "\nWhoever runs it\n";
    row("folder", "a path in the rules means the folder it is started in");
    if (!keys.empty()) row("keys", "read from " + list({keys.begin(), keys.end()}) + " (env var only; ignores ~/.naab/keys)");
    const Needs needs = needsOf(c);
    std::vector<std::string> programs(needs.programs.begin(), needs.programs.end());
    std::vector<std::string> languages;
    for (const auto& l : needs.languages) if (!builtIn(l)) languages.push_back(l);
    if (!languages.empty()) row("needs", list(languages) + " installed");
    if (!programs.empty()) row("starts", list(programs));
    if (needs.computed) row("starts", "a program or language it names only when it runs");
    if (const auto files = filesWritten(chain); !files.empty()) row("record", "writes what it did to " + list(files));
    const std::string address = runRecordAddress(c);
    if (!address.empty()) row("sends", "a record of each run to " + address);
    return out;
}

// `--help` is an answer and goes to stdout; anything else wrong with the words
// typed is an error.
static int usage(const std::vector<std::string>& args, const char* text) {
    const bool asked = std::find(args.begin(), args.end(), "--help") != args.end() ||
                       std::find(args.begin(), args.end(), "-h") != args.end();
    fputs(text, asked ? stdout : stderr);
    return asked ? 0 : 4;
}

int buildApp(const std::vector<std::string>& args) {
    std::string program, out;
    bool leave_unsigned = false, wrong = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) out = args[++i];
        else if (args[i] == "--unsigned") leave_unsigned = true;
        else if (!args[i].empty() && args[i][0] == '-') wrong = true;
        else if (program.empty()) program = args[i];
        else wrong = true;
    }
    if (wrong || program.empty())
        return usage(args, "Usage: naab-lang build PROGRAM [-o FILE] [--unsigned]\n"
                           "  Makes a koban: one file that holds NAAb, the program, its modules and its rules.\n"
                           "  It is signed when NAAB_SIGNING_KEY names your private key.\n"
                           "  -o FILE      the file to make (the program's name without .naab)" APP_ENDING_NOTE "\n"
                           "  --unsigned   do not sign it\n");
#if !defined(__linux__) && !defined(_WIN32) && !defined(__APPLE__)
    return stop(4, "making an app works on Linux, Windows and macOS only");
#endif
    std::error_code ec;
    const fs::path path = fs::absolute(program, ec).lexically_normal();
    if (!fs::is_regular_file(path, ec)) return stop(4, "there is no file " + program);
    fs::path target = fs::absolute(out.empty() ? path.stem() : fs::path(out), ec);
#ifdef _WIN32
    // Windows starts a file by its ending. Without it there is an app nobody can open.
    std::string ending = target.extension().string();
    std::transform(ending.begin(), ending.end(), ending.begin(), ::tolower);
    if (ending != ".exe") target += ".exe";
#endif
    // A mistyped -o must not cost a file: only an app is replaced.
    if (fs::exists(target, ec) && app::openFile(target.string()).what == app::Opened::What::NotAnApp)
        return stop(4, target.string() + " exists and is not an app, so it was left alone. "
                                         "Choose another name with -o.");
    return build(path, target, leave_unsigned);
}

int inspectApp(const std::vector<std::string>& args) {
    std::string file, show;
    bool wrong = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--show" && i + 1 < args.size()) show = args[++i];
        else if (!args[i].empty() && args[i][0] == '-') wrong = true;
        else if (file.empty()) file = args[i];
        else wrong = true;
    }
    if (wrong || file.empty())
        return usage(args, "Usage: naab-lang inspect FILE [--show NAME]\n"
                           "  What a koban (a one-file app) holds, without running it; --show prints one of its files.\n");
    const auto o = app::openFile(file);
    if (o.what != app::Opened::What::App) {
        const bool damaged = o.what == app::Opened::What::Damaged;
        fprintf(stderr, "%s is %s: %s\n", plain(file).c_str(), damaged ? "a damaged app" : "not an app",
                o.why.c_str());
        return damaged ? 4 : 1;
    }
    if (!show.empty()) {
        const std::string* bytes = nullptr;
        for (const auto* files : {&o.contents.files, &o.contents.data})
            if (const auto it = files->find(show); !bytes && it != files->end()) bytes = &it->second;
        if (!bytes) {
            fprintf(stderr, "%s holds no file named %s\n", plain(file).c_str(), plain(show).c_str());
            return 4;
        }
#ifdef _WIN32
        fflush(stdout);
        ::_setmode(::_fileno(stdout), _O_BINARY);   // the bytes, not "\r\r\n"
#endif
        fwrite(bytes->data(), 1, bytes->size(), stdout);
        return 0;
    }
    fmt::print("{}", describeApp(o.contents));
    const std::string not_trusted = whyNotTrusted(o.contents);
    fmt::print("\n{}\n", not_trusted.empty() ? "This machine trusts the key it is signed with." : not_trusted);
    // The rules above are only as good as the NAAb that applies them.
    if (o.engine_sha256 == app::openFile(govcli::selfPath(nullptr)).engine_sha256)
        fmt::print("The NAAb inside is the same as this one, so it applies these rules as this one would.\n");
    else if (not_trusted.empty())
        fmt::print("The NAAb inside is not the same file as this one. It is the one its signer put there.\n");
    else
        fmt::print("The NAAb inside is not the same file as this one. Whether it applies these rules\n"
                   "cannot be told from here: run it only if you trust whoever gave it to you.\n");
    return 0;
}

}  // namespace naab::cli
