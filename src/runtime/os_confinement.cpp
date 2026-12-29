// OS confinement of the program's child processes (Bundle 24 PR 3,
// docs/plan-os-confinement.md): the governance side. What a child may touch is
// decided here, by the SAME functions the standard library's path check uses
// -- pathPolicyDenial() (checkPathAccessImpl run decide-only: the project's
// lists, the engine's protected paths, the agent role, the capability
// manifest) and the filesystem gate's mode, role matrix and function scope --
// and turned into a Landlock ruleset by naab/landlock.h.
//
// Landlock grants rights BENEATH a directory and cannot carve a subtree out of
// a grant. So a directory that holds a path the policy refuses gets no right
// that would reach it; each of its entries is decided on its own instead
// (decision 3, "fail closed"). Rights are decided in three classes -- read
// (read a file, run it), list (read a directory) and write (everything that
// changes the filesystem) -- because a path can be readable and not writable
// (an evidence log). For listing, a refused FILE below a directory does not
// stop the directory being listed (decision 11): listing shows names only, as
// file.list_dir already does.

#include "naab/governance.h"
#include "naab/landlock.h"
#include "naab/path_policy.h"
#include "naab/platform.h"
#include "naab/project_files.h"
#include "naab/sandbox.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace naab {
namespace governance {

namespace {

namespace ol = naab::oscage;
namespace sfs = std::filesystem;

std::string canonicalOf(const std::string& p) {
    if (p.empty()) return p;
    std::error_code ec;
    sfs::path c = sfs::weakly_canonical(sfs::absolute(sfs::path(p), ec), ec);
    std::string s = ec ? p : c.generic_string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

// p is root or lies beneath it.
bool isUnder(const std::string& p, const std::string& root) {
    if (root.empty() || p.empty()) return false;
    if (root == "/") return p[0] == '/';
    return p == root ||
           (p.size() > root.size() && p.compare(0, root.size(), root) == 0 && p[root.size()] == '/');
}
bool isStrictlyUnder(const std::string& p, const std::string& root) {
    return p != root && isUnder(p, root);
}

// What every confined child's runtime needs, measured (plan-os-confinement.md
// L10, M3): read and run the system directories, read /etc, /proc and /dev.
// A blocked_paths entry naming one of them, or something inside it, still
// refuses that part.
const std::vector<std::string>& baseReadPaths() {
    static const std::vector<std::string> v = [] {
        std::vector<std::string> out;
        for (const char* d : {"/usr", "/lib", "/lib32", "/lib64", "/libx32", "/bin", "/sbin",
                              "/opt", "/etc", "/proc", "/dev"}) {
            std::error_code ec;
            if (!sfs::exists(d, ec)) continue;
            const std::string c = canonicalOf(d);
            if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
        }
        return out;
    }();
    return v;
}
// The devices a child writes as a matter of course (a shell's 2>/dev/null, a
// terminal). Not /dev as a whole: /dev/shm holds other processes' memory.
const std::vector<std::string>& baseWritePaths() {
    static const std::vector<std::string> v = {"/dev/null", "/dev/zero", "/dev/full",
                                               "/dev/tty", "/dev/pts"};
    return v;
}

struct ClassSpec {
    uint64_t rights = 0;
    bool write = false;              // decided with pathPolicyDenial(write)
    bool policy_allows = false;      // the mode, role matrix and function scope grant it
    std::vector<std::string> allows; // canonical: allowlists, runtime and executor needs
    std::vector<std::string> blocks; // canonical: entries that can refuse beneath an allowed dir
    std::vector<std::string> needs;  // canonical: runtime and executor needs for this class
};

// Decision 31 (A272): every (role, function frames) an embedded Python block
// has run under, process-wide -- one interpreter serves every block -- and
// never removed. Frames are kept sorted and unique: the function-scope verdict
// intersects the frames' declarations, so order and repeats do not change it
// (recursion adds nothing).
using PythonScope = std::pair<std::string, std::vector<std::string>>;
std::mutex g_py_scope_mutex;
std::set<PythonScope> g_py_scopes;
std::atomic<size_t> g_py_scope_count{0};

// Puts a noted scope on this thread for one judgment and back after it.
class ScopeOnThisThread {
public:
    ScopeOnThisThread(GovernanceEngine& e, const PythonScope& scope) : e_(e) {
        stack_ = e_.swapFunctionStack(scope.second);
        role_ = e_.pushActiveToolRole(scope.first);
    }
    ~ScopeOnThisThread() {
        e_.popActiveToolRole(role_);
        e_.swapFunctionStack(std::move(stack_));
    }
    ScopeOnThisThread(const ScopeOnThisThread&) = delete;
    ScopeOnThisThread& operator=(const ScopeOnThisThread&) = delete;
private:
    GovernanceEngine& e_;
    std::vector<std::string> stack_;
    std::string role_;
};

}  // namespace

void GovernanceEngine::notePythonScope() {
    std::vector<std::string> frames = functionStack();
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    PythonScope scope(effectiveAgentId(), std::move(frames));
    std::lock_guard<std::mutex> lk(g_py_scope_mutex);
    if (g_py_scopes.insert(std::move(scope)).second)
        g_py_scope_count.store(g_py_scopes.size(), std::memory_order_release);
}

size_t GovernanceEngine::pythonScopeCount() const {
    return g_py_scope_count.load(std::memory_order_acquire);
}

std::string GovernanceEngine::underEveryPythonScope(const std::function<std::string()>& judge,
                                                    bool role_only) {
    std::string d = judge();
    if (!d.empty() || pythonScopeCount() == 0) return d;
    const auto rules_hold = rulesPtr();
    const bool roles_matter = !rules_hold->agents.empty();
    const bool frames_matter = !role_only && !rules_hold->capabilities.functions.empty();
    if (!roles_matter && !frames_matter) return d;   // every scope judges alike
    std::vector<PythonScope> scopes;
    {
        std::lock_guard<std::mutex> lk(g_py_scope_mutex);
        scopes.assign(g_py_scopes.begin(), g_py_scopes.end());
    }
    std::set<PythonScope> judged;
    for (auto& scope : scopes) {
        if (!roles_matter) scope.first = effectiveAgentId();
        if (!frames_matter) scope.second = functionStack();
        if (!judged.insert(scope).second) continue;
        ScopeOnThisThread on(*this, scope);
        // A judgment never throws (each is decide-only); if one did, refuse.
        try {
            d = judge();
        } catch (...) {
            d = "refused (the judgment under an earlier Python block's scope failed)";
        }
        if (!d.empty()) return d;
    }
    return "";
}

std::string GovernanceEngine::pythonPathDenial(const std::string& path, bool write, const std::string& op_name) {
    return underEveryPythonScope([&] { return pathPolicyDenial(path, write, /*program_access=*/true, op_name); },
                                 /*role_only=*/true);
}

std::string GovernanceEngine::pythonRuntimeReadDenial(const std::string& path, const std::string& root) {
    return underEveryPythonScope([&] { return runtimeReadDenial(path, root); }, /*role_only=*/true);
}

// Which classes the mode, the role's action matrix, the function scope, a
// lease and the manifest grant a child at all: the filesystem and network
// gates' own checks, decide-only. Function scope narrows a child only at a
// level that refuses the action in the program: an advisory one lets it
// proceed, and so does a soft one under --governance-override.
GovernanceEngine::ChildFsGrants GovernanceEngine::childFsGrants(const GovernanceRules& r) {
    ChildFsGrants g;
    for (const auto& a : r.agents)
        if (a.name == effectiveAgentId()) { g.role = &a; break; }
    auto actionGranted = [&](const std::string& action) {
        if (!leaseGrants(action) || !manifestGrants(action)) return false;
        if (g.role && !g.role->allowed_actions.empty() &&
            std::find(g.role->allowed_actions.begin(), g.role->allowed_actions.end(), action) ==
                g.role->allowed_actions.end())
            return false;
        const EnforcementLevel fl = r.capabilities.functions_level;
        const bool refusing = fl != EnforcementLevel::ADVISORY &&
                              !(fl == EnforcementLevel::SOFT && override_enabled_);
        if (refusing && functionScopeBlocker(action, nullptr, nullptr)) return false;
        return true;
    };
    g.read = r.filesystem_mode != "none" && actionGranted("FS_READ");
    g.write = r.filesystem_mode == "write" && actionGranted("FS_WRITE");
    g.net = r.network_allowed && r.capabilities.network.enabled && actionGranted("NET_CONNECT");
    if (g.role && g.role->network_allowed_set && !g.role->network_allowed) g.net = false;
    return g;
}

// Decision 31: under every scope and role an embedded Python block has run
// under, not only this thread's.
std::string GovernanceEngine::filesystemGateDenial(bool write) {
    if (!isActive()) return "";
    const auto rules_hold = rulesPtr();
    return underEveryPythonScope([&]() -> std::string {
        const ChildFsGrants g = childFsGrants(*rules_hold);
        if (write ? g.write : g.read) return "";
        return write ? "writing files is not granted here (the filesystem mode, the role's "
                       "actions or the function's capabilities)"
                     : "reading files is not granted here (the filesystem mode, the role's "
                       "actions or the function's capabilities)";
    }, /*role_only=*/false);
}

std::string GovernanceEngine::childConfinementInputs() {
    const auto rules_hold = rulesPtr();
    const ChildFsGrants g = childFsGrants(*rules_hold);
    std::string k = "agent=" + effectiveAgentId() + ";g=" + std::to_string(g.read) +
                    std::to_string(g.write) + std::to_string(g.net) + ";";
    // Decision 31: a scope noted since narrows the confined thread's plan.
    k += "ps=" + std::to_string(pythonScopeCount()) + ";";
    {
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        k += "ev=" + std::to_string(evidence_log_paths_.size()) + "," +
             std::to_string(engine_state_paths_.size()) + "," +
             std::to_string(engine_state_dirs_.size()) + "," +
             std::to_string(project_context_paths_.size()) + ";";
    }
    {
        std::lock_guard<std::mutex> lk(plugin_files_mutex_);
        k += "pl=" + std::to_string(plugin_read_files_.size()) + "," +
             std::to_string(plugin_lookup_paths_.size()) + ";";
    }
    return k;
}

bool GovernanceEngine::childMayWrite(const std::string& path) {
    const auto rules_hold = rulesPtr();
    return childFsGrants(*rules_hold).write && pathPolicyDenial(path, true).empty();
}

bool GovernanceEngine::childMayCreateIn(const std::string& dir) {
    const ChildConfinementPlan plan = childConfinementPlan(ChildConfinementNeeds{});
    if (!plan.confine || !plan.unavailable.empty()) return true;  // not confined
    const std::string d = canonicalOf(dir);
    for (const auto& rule : plan.rules)
        if (isUnder(d, rule.first) && (rule.second & ol::fs::MAKE_REG)) return true;
    return false;
}

GovernanceEngine::ChildConfinementPlan GovernanceEngine::childConfinementPlan(
    const ChildConfinementNeeds& needs) {
    ChildConfinementPlan plan;
    // Decision 13: confinement follows governance, under enforce, at every
    // sandbox level. Audit and off never refuse, so they confine nothing.
    if (!isActive()) return plan;
    const auto rules_hold = rulesPtr();
    const GovernanceRules& r = *rules_hold;
    if (r.mode != GovernanceMode::ENFORCE) return plan;
    plan.confine = true;
    const auto& sup = ol::support();
    if (sup.abi < 1) {
        plan.unavailable = sup.reason;
        return plan;
    }
    plan.abi = sup.abi;
    plan.handled_fs = ol::handledFsRights(sup.abi);
    // Every name beside a protected file is held against every rule below.
    platform::NamesOnce once;

    ChildFsGrants grants = childFsGrants(r);
    // Decision 31: the confined Python thread's grants hold only where every
    // scope and role a Python block has run under grants them, and every such
    // role's paths apply (a role narrows deny-first, so more roles only refuse
    // more; their allow entries are listed as entries, which is safe).
    std::vector<const AgentConfig*> roles;
    if (grants.role) roles.push_back(grants.role);
    if (needs.every_python_scope && pythonScopeCount() > 0) {
        std::vector<PythonScope> scopes;
        {
            std::lock_guard<std::mutex> lk(g_py_scope_mutex);
            scopes.assign(g_py_scopes.begin(), g_py_scopes.end());
        }
        for (const auto& scope : scopes) {
            ScopeOnThisThread on(*this, scope);
            const ChildFsGrants g = childFsGrants(r);
            grants.read = grants.read && g.read;
            grants.write = grants.write && g.write;
            grants.net = grants.net && g.net;
            if (g.role && std::find(roles.begin(), roles.end(), g.role) == roles.end())
                roles.push_back(g.role);
        }
    }
    const bool read_ok = grants.read;
    const bool write_ok = grants.write;

    // --- The entries: every path a decision can change at. A superset is
    // safe (it only lists more directories); a missing one is a hole, because
    // its directory would then take one rule for everything beneath it.
    std::vector<std::pair<std::string, std::string>> read_blocks;  // raw, canonical
    for (const auto& b : r.capabilities.filesystem.blocked_paths)
        read_blocks.emplace_back(b, resolvePolicyPath(b));
    for (const AgentConfig* role : roles)
        for (const auto& b : role->blocked_paths) read_blocks.emplace_back(b, resolvePolicyPath(b));

    std::vector<std::string> allowlists;  // canonical, both read and write
    for (const auto& a : r.capabilities.filesystem.allowed_paths) allowlists.push_back(resolvePolicyPath(a));
    for (const AgentConfig* role : roles)
        for (const auto& a : role->allowed_paths) allowlists.push_back(resolvePolicyPath(a));
    std::vector<std::string> manifest_read, manifest_write;
    manifestFileLists(manifest_read, manifest_write);

    std::vector<std::string> write_protected;  // the engine's write-only protections
    {
        std::lock_guard<std::mutex> lk(evidence_paths_mutex_);
        for (const auto* v : {&evidence_log_paths_, &engine_state_paths_, &engine_state_dirs_,
                              &project_context_paths_})
            for (const auto& p : *v) write_protected.push_back(canonicalOf(p));
    }
    {
        std::lock_guard<std::mutex> lk(plugin_files_mutex_);
        for (const auto* v : {&plugin_read_files_, &plugin_lookup_paths_})
            for (const auto& p : *v) write_protected.push_back(canonicalOf(p));
    }
    for (const auto& plugin : r.governance_plugins) {
        const std::string pp = canonicalOf(resolvePluginPath(plugin));
        write_protected.push_back(pp);
        // Decision 25: no new .naab file in a plugin's folder. The folder is an
        // entry, so it never takes a write right of its own.
        write_protected.push_back(canonicalOf(sfs::path(pp).parent_path().string()));
    }
    // app.files. Not in an app: there the files are inside it, and what lies
    // under those names is the person's.
    if (!project::inApp())
        for (const auto& f : r.app_files) write_protected.push_back(resolvePolicyPath(f));
    if (r.guidance.enabled) {
        for (const auto& s : r.guidance.sources) {
            if (s.type == "https" || s.type == "history") continue;
            if (s.type == "command" || s.type == "mcp") {
                for (const auto& f : guidanceSourceProgramFiles(s)) write_protected.push_back(canonicalOf(f));
                continue;
            }
            const std::string sp = resolvePolicyPath(s.path);
            write_protected.push_back(sp);
            for (const char* sfx : {"-wal", "-shm", "-journal"}) write_protected.push_back(sp + sfx);
        }
    }

    // Decision 21: paths no class may reach whatever the policy or a runtime
    // need says (the confined Python thread's /proc). Each is also an entry
    // below which every class refuses, so an ancestor is decided entry by
    // entry (decision 3) instead of taking a rule that would reach it.
    std::vector<std::string> deny;
    for (const auto& d : needs.deny) deny.push_back(canonicalOf(d));
    auto denied = [&](const std::string& p) {
        for (const auto& d : deny)
            if (isUnder(p, d)) return true;
        return false;
    };

    std::vector<std::string> need_read;
    for (const auto& p : baseReadPaths())
        if (!denied(p)) need_read.push_back(p);
    for (const auto& p : needs.read) need_read.push_back(canonicalOf(p));
    // A place a child must write it must also read: mkstemp opens O_RDWR, and
    // a compiler reads back the source and objects in its scratch directory.
    for (const auto& p : needs.write) need_read.push_back(canonicalOf(p));
    std::vector<std::string> need_write;
    for (const auto& p : baseWritePaths()) need_write.push_back(p);
    for (const auto& p : needs.write) need_write.push_back(canonicalOf(p));

    auto isDirEntry = [](const std::pair<std::string, std::string>& e) {
        std::error_code ec;
        if (sfs::exists(e.second, ec)) return sfs::is_directory(e.second, ec);
        // Absent: a directory when written as one (a trailing separator).
        return !e.first.empty() && (e.first.back() == '/' || e.first.back() == '\\');
    };

    ClassSpec rd, ls, wr;
    rd.rights = ol::kReadClass;
    ls.rights = ol::kListClass;
    wr.rights = ol::kWriteClass;
    wr.write = true;
    rd.policy_allows = ls.policy_allows = read_ok;
    wr.policy_allows = write_ok;
    for (ClassSpec* c : {&rd, &ls}) {
        c->needs = need_read;
        c->allows = need_read;
        if (read_ok) {
            c->allows.insert(c->allows.end(), allowlists.begin(), allowlists.end());
            c->allows.insert(c->allows.end(), manifest_read.begin(), manifest_read.end());
        }
    }
    for (const auto& b : read_blocks) {
        rd.blocks.push_back(b.second);
        if (isDirEntry(b)) ls.blocks.push_back(b.second);  // decision 11
    }
    wr.needs = need_write;
    wr.allows = need_write;
    if (write_ok) {
        wr.allows.insert(wr.allows.end(), allowlists.begin(), allowlists.end());
        wr.allows.insert(wr.allows.end(), manifest_write.begin(), manifest_write.end());
    }
    for (const auto& b : read_blocks) wr.blocks.push_back(b.second);
    wr.blocks.insert(wr.blocks.end(), write_protected.begin(), write_protected.end());
    for (ClassSpec* c : {&rd, &ls, &wr}) c->blocks.insert(c->blocks.end(), deny.begin(), deny.end());

    // --- The walk. decide() is the program's own verdict on the path, or a
    // runtime need the blocked entries do not override.
    std::map<std::pair<std::string, bool>, bool> policy_cache;
    std::map<std::string, std::vector<std::string>> listing_cache;
    std::map<std::string, uint64_t> rules;
    std::vector<std::string> raw_blocked;
    for (const auto& b : read_blocks) raw_blocked.push_back(b.first);
    std::set<std::string> write_expanded;  // allowed for writes, but refused beneath (decision 3)

    auto decidePolicy = [&](const std::string& p, bool write) {
        const auto key = std::make_pair(p, write);
        auto it = policy_cache.find(key);
        if (it != policy_cache.end()) return it->second;
        const bool ok = needs.every_python_scope ? pythonPathDenial(p, write).empty()
                                                 : pathPolicyDenial(p, write).empty();
        policy_cache.emplace(key, ok);
        return ok;
    };
    // A runtime need covers p unless a blocked entry at or below the need's
    // own directory covers it (longest prefix wins, ties refuse): a project
    // that blocks "/" and allows "./data" still lets a runtime read /usr, and
    // one that blocks /etc/shadow keeps it blocked.
    auto needsCover = [&](const ClassSpec& c, const std::string& p) {
        for (const auto& n : c.needs) {
            if (!isUnder(p, n)) continue;
            const auto resolve = [&](const std::string& e) { return e == n ? n : resolvePolicyPath(e); };
            if (decidePathAccess(p, {n}, raw_blocked, PathPrecedence::LongestPrefixWins, resolve).result ==
                PathVerdict::Result::Allow)
                return true;
        }
        return false;
    };
    auto decide = [&](const ClassSpec& c, const std::string& p) {
        if (denied(p)) return false;
        return (c.policy_allows && decidePolicy(p, c.write)) || needsCover(c, p);
    };
    auto listDir = [&](const std::string& d) -> const std::vector<std::string>& {
        auto it = listing_cache.find(d);
        if (it != listing_cache.end()) return it->second;
        std::vector<std::string> out;
        std::error_code ec;
        for (sfs::directory_iterator di(d, ec), end; !ec && di != end; di.increment(ec)) {
            std::error_code ec2;
            if (di->is_symlink(ec2)) continue;  // its target's own place decides
            const std::string child = (d == "/") ? "/" + di->path().filename().string()
                                                 : d + "/" + di->path().filename().string();
            out.push_back(child);
        }
        return listing_cache.emplace(d, std::move(out)).first->second;
    };

    std::function<void(const ClassSpec&, const std::string&, int)> visit =
        [&](const ClassSpec& c, const std::string& p, int depth) {
        if (depth > 128) return;  // fail closed: no rule
        const bool d = decide(c, p);
        const auto& opposite = d ? c.blocks : c.allows;
        bool any = false;
        for (const auto& e : opposite)
            if (isStrictlyUnder(e, p)) { any = true; break; }
        if (!any) {
            if (d) rules[p] |= c.rights;
            return;
        }
        if (!d) {
            // Refused here, allowed somewhere beneath: visit the outermost
            // allowed entries; nothing between gets a right.
            std::vector<std::string> under;
            for (const auto& e : c.allows)
                if (isStrictlyUnder(e, p)) under.push_back(e);
            std::sort(under.begin(), under.end());
            under.erase(std::unique(under.begin(), under.end()), under.end());
            for (size_t i = 0; i < under.size(); ++i) {
                bool nested = false;
                for (size_t k = 0; k < under.size(); ++k)
                    if (k != i && isStrictlyUnder(under[i], under[k])) { nested = true; break; }
                if (!nested) visit(c, under[i], depth + 1);
            }
            return;
        }
        // Allowed here, refused somewhere beneath: this directory gets no
        // right of this class (it would reach the refused path); each entry
        // in it is decided on its own.
        if (c.write) write_expanded.insert(p);
        std::error_code ec;
        if (!sfs::is_directory(p, ec)) return;
        for (const auto& child : listDir(p)) visit(c, child, depth + 1);
    };
    for (const ClassSpec* c : {&rd, &ls, &wr}) visit(*c, "/", 0);

    // --- Network (ABI 4): with network off, TCP connect and bind are refused;
    // with allowed_ports, only those ports may be connected to. Host lists and
    // UDP have no Landlock rule (CONTRA-013 says so).
    const bool net_on = grants.net;
    if (sup.abi >= 4) {
        if (!net_on) {
            plan.handled_net = ol::net::BIND_TCP | ol::net::CONNECT_TCP;
        } else if (!r.capabilities.network.allowed_ports.empty()) {
            plan.handled_net = ol::net::CONNECT_TCP;
            for (int port : r.capabilities.network.allowed_ports)
                if (port > 0 && port < 65536) plan.connect_ports.push_back(static_cast<uint64_t>(port));
        }
    }

    plan.rules.assign(rules.begin(), rules.end());
    for (const auto& kv : listing_cache) plan.listed.push_back(kv.first);
    // The digest a persistent child is restarted on: the policy's inputs and
    // the rules at or under the project. A rule outside the project changes
    // when an unrelated process adds a file beside a protected ancestor (a
    // shared /tmp), which must not restart a child; a file NAAb writes into
    // the project root is the case that must (Review 1).
    const std::string proj = rule_paths_dir_.empty() ? std::string() : canonicalOf(rule_paths_dir_);
    std::string dg = "abi=" + std::to_string(plan.abi) + ";net=" + std::to_string(plan.handled_net) + ";";
    for (auto port : plan.connect_ports) dg += std::to_string(port) + ",";
    dg += ";r=" + std::to_string(read_ok) + std::to_string(write_ok) + ";";
    for (const auto& d : deny) dg += "deny=" + d + ";";
    for (const auto& kv : plan.rules) {
        if (!proj.empty() && !isUnder(kv.first, proj) && !isUnder(proj, kv.first)) continue;
        dg += std::to_string(kv.first.size()) + ":" + kv.first + "=" + std::to_string(kv.second) + ";";
    }
    plan.digest = std::move(dg);
    {
        std::lock_guard<std::mutex> lk(os_confinement_mutex_);
        last_write_expanded_.assign(write_expanded.begin(), write_expanded.end());
    }
    return plan;
}

// What the confinement reports name (Bundle 24 PR 4): separate-process
// blocks, embedded Python blocks, or both -- whichever the rules let run.
// Empty when neither can, and then nothing is reported.
static std::string confinedBlocksPhrase(const GovernanceRules& r, bool plural) {
    const bool sep = separateProcessLanguageReachable(r);
    const bool py = embeddedPythonReachable(r);
    if (sep && py)
        return plural ? "polyglot blocks that run as separate processes, and embedded Python blocks"
                      : "a polyglot block that runs as a separate process, or an embedded Python block,";
    if (sep) return plural ? "polyglot blocks that run as separate processes"
                           : "a polyglot block that runs as a separate process";
    if (py) return plural ? "embedded Python blocks" : "an embedded Python block";
    return "";
}

std::string GovernanceEngine::osConfinementStatus() const {
    if (!isActive() || rules().mode != GovernanceMode::ENFORCE) return "";
    const std::string blocks = confinedBlocksPhrase(rules(), true);
    if (blocks.empty()) return "";
    const auto& sup = ol::support();
    if (sup.abi < 1) {
        // No advisory ID here: CONTRA-013 prints only for a config with path
        // rules, and this line prints whatever the rules are. Citing it named
        // a warning the run might not give, and suites that count CONTRA-013
        // lines read this line as the advisory (build-windows, 2026-12-04).
        return "OS confinement: not available (" + sup.reason + "); " + blocks + " are not confined"
#ifdef __APPLE__
               // setrlimit() refuses a data limit below what the process has mapped,
               // and between fork and exec that is all of NAAb (A405).
               ", and no memory limit holds the programs a run starts"
#endif
               ;
    }
    std::string what = "files";
    if (sup.abi >= 4) what += ", TCP";
    std::string s = "OS confinement: Landlock ABI " + std::to_string(sup.abi) + " (" + what +
                    ") confines " + blocks;
    if (sup.abi < 3) s += "; below ABI 3 a child's truncate() is not checked";
    if (sup.abi < 4 && (!rules().network_allowed || !rules().capabilities.network.enabled))
        s += "; below ABI 4 a child's TCP is not refused";
    return s;
}

std::string GovernanceEngine::osConfinementShort() const {
    if (!isActive() || rules().mode != GovernanceMode::ENFORCE) return "";
    if (confinedBlocksPhrase(rules(), true).empty()) return "";
    const auto& sup = ol::support();
    return sup.abi < 1 ? std::string("not available") : "Landlock ABI " + std::to_string(sup.abi);
}

std::string GovernanceEngine::osConfinementSideEffect() {
    if (osConfinementStatus().empty() || ol::support().abi < 1) return "";
    (void)childConfinementPlan(ChildConfinementNeeds{});
    const std::string proj = rule_paths_dir_.empty() ? std::string() : canonicalOf(rule_paths_dir_);
    // Decision 26: every directory decision 3 leaves without the right, the
    // project's first. Naming the project's only hid the others: a project
    // under /tmp also leaves /tmp, its parents, $HOME and ~/.naab so
    // (observed, PR 4's evidence for the question).
    std::vector<std::string> in_project, outside;
    {
        std::lock_guard<std::mutex> lk(os_confinement_mutex_);
        for (const auto& d : last_write_expanded_)
            (!proj.empty() && isUnder(d, proj) ? in_project : outside).push_back(d);
    }
    std::vector<std::string> dirs = in_project;
    dirs.insert(dirs.end(), outside.begin(), outside.end());
    if (dirs.empty()) return "";
    constexpr size_t kShown = 6;
    std::string list;
    for (size_t i = 0; i < dirs.size() && i < kShown; ++i) list += (i ? ", " : "") + dirs[i];
    if (dirs.size() > kShown) list += " and " + std::to_string(dirs.size() - kShown) + " more";
    return "OS confinement: " + confinedBlocksPhrase(rules(), false) + " cannot create, "
           "delete or rename files directly in " + list +
           " (a protected path is in or below each); existing files there and their other "
           "subdirectories are not affected";
}

std::string GovernanceEngine::osConfinementRequiredMessage(const std::string& reason) const {
    const GovernanceRules& r = rules();
    const bool sep = separateProcessLanguageReachable(r);
    const bool py = embeddedPythonReachable(r);
    std::string blocks = confinedBlocksPhrase(r, true);
    if (blocks.empty()) blocks = "its polyglot blocks";
    std::string remedy;
    if (sep && py)
        remedy = "list python in languages.blocked, and disable shell or list the "
                 "separate-process languages there too";
    else if (py)
        remedy = "list python in languages.blocked";
    else
        remedy = "disable shell, or list the separate-process languages in languages.blocked";
    return "Error: This project requires OS confinement for " + blocks +
           ", and this machine cannot give it: " + reason + ".\n\n"
           "  Help:\n"
           "  - Run on Linux with Landlock (kernel 6.2 or later; 6.7 or later when network is restricted)\n"
           "  - Or keep those blocks out of this project: " + remedy + "\n";
}

std::string GovernanceEngine::osConfinementRequiredRefusal() {
    const GovernanceRules& r = rules();
    if (r.os_confinement_config != "required") return "";
    if (!isActive() || r.mode != GovernanceMode::ENFORCE) return "";
    // Decision 24: embedded Python counts too -- its blocks run on a confined
    // thread (PR 4), and a Python-only project under "required" used to start,
    // refuse every block catchably and end "Governance: PASS".
    if (!separateProcessLanguageReachable(r) && !embeddedPythonReachable(r)) return "";
    const auto& sup = ol::support();
    if (sup.abi < 1) return "Landlock is not available here: " + sup.reason;
    if (sup.abi < 3)
        return "Landlock ABI " + std::to_string(sup.abi) +
               " cannot check truncate(); confinement needs ABI 3 or later";
    const bool net_off = !r.network_allowed || !r.capabilities.network.enabled;
    if (sup.abi < 4 && (net_off || !r.capabilities.network.allowed_ports.empty()))
        return "Landlock ABI " + std::to_string(sup.abi) +
               " cannot refuse TCP connections; this project's network policy needs ABI 4 or later";
    return "";
}

std::string GovernanceEngine::separatePythonGap() const {
#ifdef _WIN32
    return "";
#else
    if (!isActive() || rules().mode != GovernanceMode::ENFORCE) return "";
    // What naabPythonAuditPolicy(), naabPythonNetPolicy() and the import hook
    // (python_c_executor.cpp) ask, against what childConfinementPlan() turns
    // into Landlock rules. The sandbox is read as they read it, so a rule one
    // of them would apply is a rule listed here.
    const auto cfg = security::ScopedSandbox::effectiveConfig();
    std::vector<std::string> gaps;
    const auto& sup = ol::support();
    if (sup.abi < 3) {
        // Below ABI 3 a truncate() is not checked, so a blocked file can be emptied.
        gaps.push_back("the rules on which files it may use (" +
                       (sup.abi < 1 ? sup.reason : "Landlock ABI " + std::to_string(sup.abi) +
                                                       ", and 3 is needed") + ")");
    } else if (!cfg.allowed_read_paths.empty() || !cfg.allowed_write_paths.empty()) {
        gaps.push_back("the sandbox's limits on files outside the project");
    }
    if (!cfg.allow_exec || !cfg.hasCapability(security::Capability::SYS_EXEC) ||
        !cfg.allowed_commands.empty())
        gaps.push_back("the sandbox's limits on running commands");
    // Landlock can refuse TCP, and by port only: no host lists, no UDP.
    if (!cfg.hasCapability(security::Capability::NET_CONNECT) || !cfg.allowed_hosts.empty() ||
        !cfg.blocked_hosts.empty() || !cfg.allowed_ports.empty())
        gaps.push_back("the network rules");
    const auto* python = getLanguageConfig("python");
    if (python && !python->imports.blocked.empty()) gaps.push_back("the list of blocked imports");
    std::string out;
    for (size_t i = 0; i < gaps.size(); ++i)
        out += (i == 0 ? "" : i + 1 == gaps.size() ? " and " : ", ") + gaps[i];
    return out;
#endif
}

}  // namespace governance
}  // namespace naab
