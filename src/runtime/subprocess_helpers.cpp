// NAAb Subprocess Helpers Implementation
// Contains common utility functions for executing subprocesses
//
// Uses fork()/execve() for subprocess execution, trying each PATH candidate
// as execvp() would (execCandidates). This avoids shell interpretation
// entirely, preventing command injection vulnerabilities: arguments are passed
// directly to the kernel via the argv array.

#include "naab/subprocess_helpers.h"
#include "naab/sandbox.h"           // For ScopedSandbox::getCurrent(), SandboxConfig
#include "naab/paths.h"
#include "naab/resource_limits.h"  // V-RT-003: isTimeoutTriggered() for orphan prevention
#include "naab/governance.h"       // currentEnvScrubPolicy(): the thread's engine and its live rules
#include "naab/env_snapshot.h"     // compileStepFor(): toolchain directories from the load-time snapshot
#include "naab/scoped_temp_dir.h"   // a confined child's private TMPDIR (Bundle 24 PR 3)
#include "naab/utf8_text.h"        // throwBlockFailure(): cut on a character boundary
#include "naab/child_groups.h"     // process groups for the program's children (Bundle 24 PR 5)
#include <optional>
#include <filesystem>
#include <cctype>       // std::toupper (case-insensitive blocked_read match)
#include <cstdio>       // For FILE, fopen, fclose, fprintf
#include <fmt/core.h>   // For fmt::format
#include <sstream>      // For std::ostringstream
#include <fstream>      // For std::ifstream
#include <vector>       // For std::vector
#include <map>          // For std::map
#include <mutex>        // probeRuntimeVersion() cache
#include <cstring>      // For strerror / strsignal
#include <cstdlib>      // For mkstemp/environ (POSIX) or _putenv_s (Windows)
#include <unordered_set> // For secret env var scrubbing
#include <string_view>   // For efficient env var parsing
#include <cerrno>       // For errno

#ifndef _WIN32
#  include <unistd.h>     // For fork, execvp, dup2, unlink, getpid, _exit
#  include <sys/wait.h>   // For waitpid, WIFEXITED, WEXITSTATUS, WIFSIGNALED
#  include <sys/resource.h> // For getrlimit, RLIMIT_AS, setrlimit, RLIMIT_NPROC/FSIZE/NOFILE
#  include <signal.h>     // For kill()
#  include <fcntl.h>      // For open(/dev/null) -- ChildStdin::Null
#  ifdef __linux__
#    include <sys/prctl.h>  // For prctl(PR_SET_NO_NEW_PRIVS)
#  endif
#  ifdef __APPLE__
#    include <crt_externs.h>
#    define environ (*_NSGetEnviron())
#  else
     extern char **environ;
#  endif
#else
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

namespace naab {
namespace runtime {

// --- Environment Scrubbing Policy (V-SC-006-ext) ---
//
// The policy is read from the governance engine bound to the calling thread,
// every time a child is about to start. It used to be a thread_local copy that
// loadFromFile() set once, on the thread that loaded the config: a VM async fn
// (its own thread) got no scrubbing at all, and a mid-run reload never reached
// it. The engine is already carried to the threads that start children (VM
// async workers, agent pool workers), and its rules are the live ones, so
// reading them here needs no copy to keep in step. The async polyglot pool
// carries only the sandbox, but the only language dispatched to it is
// QuickJS JavaScript, which has no process or environment API.

static bool equalsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::toupper(static_cast<unsigned char>(a[i])) !=
            std::toupper(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

EnvScrubPolicy currentEnvScrubPolicy(EnvScrubScope scope) {
    EnvScrubPolicy policy;
    // Not gated on engine->isActive(): that is false in mode "off", and the
    // subprocess lists applied in every mode when they were copied out at load.
    // Gating here would silently stop scrubbing for a config that keeps its
    // lists while governance is off. blocked_read has its own mode test below.
    auto* engine = governance::GovernanceEngine::getCurrent();
    if (!engine) return policy;
    auto rules = engine->getRulesPtr();
    if (!rules) return policy;
    const auto& ev = rules->capabilities.env_vars;
    policy = envScrubListsFrom(ev.subprocess_scrub_mode, ev.blocked_subprocess_prefixes,
                               ev.blocked_subprocess_vars, ev.allowed_subprocess_vars);
    // blocked_read follows env.get(): enforced in enforce mode, observed (not
    // applied) in audit mode, nothing when off.
    if (scope == EnvScrubScope::Program && rules->mode == governance::GovernanceMode::ENFORCE) {
        policy.read_blocked_vars = ev.blocked_read;
    }
    policy.from_engine = true;
    return policy;
}

void refuseUnconfinedChild(governance::GovernanceEngine* engine, const std::string& why) {
    // Decision 25: through enforce() -- HARD under "required", DETECT
    // otherwise, recorded either way. The throw is for where enforce()
    // returns: the child is never started unconfined.
    if (!engine) engine = governance::GovernanceEngine::getCurrent();
    if (engine) engine->refuseConfinement("this child process", why);
    throw std::runtime_error("Subprocess error: the child could not be confined (" + why +
                             "); it was not started");
}

PreparedConfinement prepareChildConfinement(const SubprocessContainment* containment,
                                            bool build) {
    PreparedConfinement out;
    if (containment && containment->operator_child) return out;
    auto* engine = governance::GovernanceEngine::getCurrent();
    if (!engine) return out;
    governance::GovernanceEngine::ChildConfinementNeeds needs;
    if (containment) {
        needs.read = containment->confine_read;
        needs.write = containment->confine_write;
    }
    const auto plan = engine->childConfinementPlan(needs);
    if (!plan.confine) return out;
    if (!plan.unavailable.empty()) {
        // "auto" runs the child unconfined where the kernel has no Landlock;
        // CONTRA-013 says so at load. "required" refused the run before the
        // program started (osConfinementRequiredRefusal); this is the backstop.
        const auto rules = engine->getRulesPtr();
        if (rules && rules->os_confinement_config == "required") {
            const std::string why = "this project's governance requires OS confinement, "
                                    "and it is not available here: " + plan.unavailable;
            refuseUnconfinedChild(engine, why);
        }
        return out;
    }
    out.digest = plan.digest;
    if (!build) return out;
    std::string err;
    auto fail = [&](const std::string& what) { refuseUnconfinedChild(engine, what); };
    if (!out.ruleset.create(plan.abi, plan.handled_fs, plan.handled_net, err)) fail(err);
    for (const auto& rule : plan.rules)
        if (!out.ruleset.addPath(rule.first, rule.second, err)) fail(err);
    for (auto port : plan.connect_ports)
        if (!out.ruleset.addPort(port, naab::oscage::net::CONNECT_TCP, err)) fail(err);
    return out;
}

bool childConfinementApplies() {
    auto* engine = governance::GovernanceEngine::getCurrent();
    return engine && engine->isActive() &&
           engine->getMode() == governance::GovernanceMode::ENFORCE &&
           naab::oscage::support().abi >= 1;
}

namespace {
std::string realDir(const std::string& p, int up) {
    if (p.empty()) return "";
    std::error_code ec;
    std::filesystem::path r = std::filesystem::weakly_canonical(p, ec);
    if (ec) return "";
    for (int i = 0; i < up; ++i) r = r.parent_path();
    return r.string();
}
}  // namespace

CompileStep compileStepFor(const std::string& scratch, const std::string& tool) {
    CompileStep step;
    if (!childConfinementApplies()) return step;
    step.containment.confine_write.push_back(scratch);
    const std::string home = naab::snapshotEnv("HOME");
    auto addRead = [&](const std::string& d) {
        if (!d.empty()) step.containment.confine_read.push_back(d);
    };
    if (tool == "go") {
        const std::string goroot = naab::snapshotEnv("GOROOT");
        addRead(!goroot.empty() ? goroot : realDir(naab::findOnSnapshotPath("go"), 2));
        step.env["GOCACHE"] = scratch + "/gocache";  // decision 14
    } else if (tool == "rust") {
        const std::string rh = naab::snapshotEnv("RUSTUP_HOME");
        const std::string ch = naab::snapshotEnv("CARGO_HOME");
        addRead(!rh.empty() ? rh : (home.empty() ? "" : home + "/.rustup"));
        addRead(!ch.empty() ? ch : (home.empty() ? "" : home + "/.cargo"));
    } else if (tool == "nim") {
        addRead(realDir(naab::findOnSnapshotPath("nim"), 2));
    } else if (tool == "zig") {
        addRead(realDir(naab::findOnSnapshotPath("zig"), 1));
        step.env["ZIG_GLOBAL_CACHE_DIR"] = scratch + "/zig-global";
        step.env["ZIG_LOCAL_CACHE_DIR"] = scratch + "/zig-local";
    }
    step.env["TMPDIR"] = scratch;
    step.env["XDG_CACHE_HOME"] = scratch + "/cache";
    return step;
}

std::string childEnvPolicyKey(const EnvScrubPolicy& policy,
                              const SubprocessContainment* containment) {
    if (!policy.from_engine) return "";
    // Length-prefixed fields, so no list entry can be confused with a
    // separator or with the next field.
    std::string key;
    auto put = [&key](const std::string& s) {
        key += std::to_string(s.size());
        key += ':';
        key += s;
    };
    auto putList = [&](const char* tag, const std::vector<std::string>& v) {
        put(tag);
        put(std::to_string(v.size()));
        for (const auto& s : v) put(s);
    };
    put(policy.active ? "active" : "inactive");
    put(policy.mode == EnvScrubMode::ALLOWLIST ? "allowlist" : "blocklist");
    putList("blocked_vars", policy.blocked_vars);
    putList("blocked_prefixes", policy.blocked_prefixes);
    putList("allowed_vars", policy.allowed_vars);
    putList("read_blocked", policy.read_blocked_vars);
    if (containment) {
        put(containment->restrict_path ? "restrict_path" : "-");
        put(containment->restrict_path ? containment->interpreter_dir : "");
        put(containment->strip_network_env ? "strip_network" : "-");
    }
    return key;
}

bool isReadBlockedEnvVar(const EnvScrubPolicy& policy, const std::string& key) {
    for (const auto& blocked : policy.read_blocked_vars) {
        if (equalsIgnoreCase(key, blocked)) return true;
    }
    return false;
}

// Check if an env var key should be scrubbed under `policy`.
// Always scrubs NAAb internals and blocked_read; the subprocess lists apply
// when the policy is active.
bool shouldScrubEnvVar(const EnvScrubPolicy& policy, const std::string& key) {
    // Always scrub NAAb-internal secrets
    static const std::unordered_set<std::string> NAAB_SECRETS = {
        "NAAB_GOVERN_KEY", "NAAB_LOCK_KEY", "NAAB_SIGNING_KEY"
    };
    if (NAAB_SECRETS.count(key)) return true;

    // Deny wins: a blocked_read variable is withheld even when the allowlist
    // below names it.
    if (isReadBlockedEnvVar(policy, key)) return true;

    // The subprocess lists, decided where the reload ratchet decides them.
    return subprocessListsScrub(policy, key);
}

void noteWithheldEnvVar(const std::string& key) {
    static std::mutex mu;
    static std::unordered_set<std::string> noted;
    {
        std::lock_guard<std::mutex> lock(mu);
        if (!noted.insert(key).second) return;
    }
    fprintf(stderr,
            "[governance] Withheld environment variable %s from a child process: "
            "reading it is blocked by policy\n", key.c_str());
}

// Helper to read entire file contents into a string
static std::string readFileContents(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return "";
    return std::string((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
}

// --- OS-Level Subprocess Containment ---

#ifndef _WIN32
// Apply containment restrictions in the child process (post-fork, pre-exec).
// These setrlimit/prctl calls only affect the child — parent is unaffected.
static void apply_posix_containment(const SubprocessContainment& c) {
    // L4: Lock privileges — must be before exec
#ifdef __linux__
    if (c.no_new_privs) {
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0); // ignore failure (Termux may block)
    }
#endif

    // L2: Block fork — RLIMIT_NPROC=0 prevents grandchildren
    // execve() still works (replaces current process, no new PID)
    if (c.block_fork) {
        struct rlimit rl = {0, 0};
        setrlimit(RLIMIT_NPROC, &rl);
    }

    // L3: File size limit
    if (c.max_fsize_bytes > 0) {
        struct rlimit rl = {(rlim_t)c.max_fsize_bytes, (rlim_t)c.max_fsize_bytes};
        setrlimit(RLIMIT_FSIZE, &rl);
    }

    // L3: File descriptor limit
    if (c.max_nofile > 0) {
        struct rlimit rl = {(rlim_t)c.max_nofile, (rlim_t)c.max_nofile};
        setrlimit(RLIMIT_NOFILE, &rl);
    }

    // L7: Memory limit — RLIMIT_AS caps virtual address space for the child.
    // Safe post-fork: only affects this child process, not the parent.
    // (cf. buildMemoryLimitError() documents the parent-process RLIMIT_AS disaster.)
    //
    // Android/Termux: skip RLIMIT_AS entirely. The Android linker maps shared
    // libraries at high virtual addresses, consuming ~12 GB of virtual address
    // space even for trivial programs like /usr/bin/echo. RLIMIT_AS < 12 GB
    // causes every child exec to SIGABRT (dynamic linker OOM). Actual RSS
    // remains small — the virtual size is just address-space reservation.
    //
    // The memory budget is enforced on the DATA segment (private writable
    // memory: heap, anonymous mmap, thread stacks), not on address space.
    // RLIMIT_AS at the budget counted reservations that are never touched, and
    // modern runtimes reserve far more than they use: node 22 needs 512-768 MB
    // of address space just to START (V8's code range and pointer cage), so
    // under the 512 MB budget process.run("node", ...) died with "Failed to
    // reserve virtual memory" before running a line. Measured: RLIMIT_DATA at
    // 256 MB lets node start and still stops it at 192 MB of real allocation.
    // RLIMIT_DATA counts every private WRITABLE mapping, used or not: node 24
    // maps its ~512 MB JIT code range writable (node 22 maps it with no
    // access), so node 24 needs a data budget of about 560-600 MB just to
    // start (A145). The budget is the run's memory limit, 512 MB by default;
    // a project that runs node 24 sets runtime.memory_limit.
    //
    // RLIMIT_DATA does not count SHARED anonymous mappings, so an address-space
    // ceiling stays as a backstop against that route: 4x the budget, at least
    // 2 GB -- loose enough for runtime reservations, still finite.
    //
    // A Mac refuses both here (A405): a limit may not be below what the process
    // has mapped, and before exec that is all of NAAb.
#ifndef __ANDROID__
    if (c.max_memory_bytes > 0) {
        struct rlimit data = {(rlim_t)c.max_memory_bytes, (rlim_t)c.max_memory_bytes};
        setrlimit(RLIMIT_DATA, &data);
        const uint64_t kMinAsCeiling = 2048ULL * 1024ULL * 1024ULL;
        uint64_t as_ceiling = c.max_memory_bytes * 4ULL;
        if (as_ceiling < kMinAsCeiling) as_ceiling = kMinAsCeiling;
        struct rlimit as = {(rlim_t)as_ceiling, (rlim_t)as_ceiling};
        setrlimit(RLIMIT_AS, &as);
    }
#endif

    // L8: CPU time limit — RLIMIT_CPU complements wall-clock timeout.
    // Kernel sends SIGXCPU at soft limit, SIGKILL at hard limit.
    // Separate from wall-clock timeout: I/O-bound processes can exceed wall time
    // without consuming CPU time, or CPU-bound processes can burn CPU while
    // the wall-clock timeout hasn't fired yet.
    if (c.max_cpu_ms > 0) {
        rlim_t cpu_secs = (rlim_t)((c.max_cpu_ms + 999) / 1000);  // Round up
        struct rlimit rl = {cpu_secs, cpu_secs};
        setrlimit(RLIMIT_CPU, &rl);
    }

    // L1 (PATH), L6 (LD_LIBRARY_PATH) and L5 (proxy variables) edit the
    // ENVIRONMENT, so they are applied by buildChildEnvironment() in the parent
    // and reach the child through execve()'s envp. They used to be setenv()/
    // unsetenv() calls here, which execve() ignored whenever a prebuilt envp was
    // passed -- i.e. whenever any env scrub policy was active.
}

// See the declaration in subprocess_helpers.h.
std::vector<std::string> buildChildEnvironment(
    const EnvScrubPolicy& policy,
    const SubprocessContainment* c,
    const std::map<std::string, std::string>* overrides) {
    static const std::unordered_set<std::string> kProxyVars = {
        "http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY",
        "ALL_PROXY", "no_proxy", "NO_PROXY"
    };
    const bool restrict_path = c && c->restrict_path;
    const bool replace_path = restrict_path && !c->interpreter_dir.empty();
    std::vector<std::string> out;
    // A350: Mono's crash handler forks a helper for gdb and ends with
    // kill(helper, SIGKILL), unchecked: kill(-1, SIGKILL), every process the
    // user owns, wherever the fork fails -- which RLIMIT_NPROC 0 and a memory
    // limit both cause. This is the handler's own switch for not forking. Set
    // for every child under such a limit: which one runs Mono is not known here.
    const bool limited = c && (c->block_fork || c->max_memory_bytes > 0);
    std::string mono_debug = "no-gdb-backtrace";
    for (char** e = environ; *e != nullptr; ++e) {
        std::string_view entry(*e);
        auto eq = entry.find('=');
        if (eq == std::string_view::npos) { out.emplace_back(entry); continue; }
        std::string key(entry.substr(0, eq));
        if (limited && key == "MONO_DEBUG" && !shouldScrubEnvVar(policy, key)) {
            const std::string own(entry.substr(eq + 1));
            if (own.find(mono_debug) != std::string::npos) mono_debug = own;
            else if (!own.empty()) mono_debug = own + "," + mono_debug;
            continue;
        }
        if (shouldScrubEnvVar(policy, key)) {
            if (isReadBlockedEnvVar(policy, key)) noteWithheldEnvVar(key);
            continue;
        }
        if (overrides && overrides->count(key) > 0) continue;  // replaced below
        if (key == "PATH" && replace_path) continue;           // L1, added below
        if (key == "LD_LIBRARY_PATH" && restrict_path) continue;  // L6, below
        if (c && c->strip_network_env && kProxyVars.count(key)) continue;  // L5
        out.emplace_back(entry);
    }
    if (limited) out.push_back("MONO_DEBUG=" + mono_debug);
    // L1: PATH restriction -- the interpreter's own directory only.
    if (replace_path) out.push_back("PATH=" + c->interpreter_dir);
    // L6: no inherited LD_LIBRARY_PATH (loader hijack); Termux needs its own.
#ifdef __ANDROID__
    if (restrict_path) {
        if (const char* prefix = getenv("PREFIX")) {
            out.push_back("LD_LIBRARY_PATH=" + std::string(prefix) + "/lib");
        }
    }
#endif
    if (overrides) {
        for (const auto& kv : *overrides) out.push_back(kv.first + "=" + kv.second);
    }
    return out;
}

// See the declaration in subprocess_helpers.h.
std::vector<std::string> execCandidates(const std::string& command,
                                        const std::vector<std::string>& env) {
    if (command.empty() || command.find('/') != std::string::npos) return {command};
    std::string path = "/bin:/usr/bin";  // execvp's default when PATH is unset
    for (const auto& kv : env) {
        if (kv.compare(0, 5, "PATH=") == 0) { path = kv.substr(5); break; }
    }
    std::vector<std::string> out;
    size_t start = 0;
    while (true) {
        size_t colon = path.find(':', start);
        std::string dir = path.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
        out.push_back(dir.empty() ? command : dir + "/" + command);
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    return out;
}

// Child side of execCandidates(): try each candidate as execvp() would --
// moving on when a candidate is missing or not executable, and running a file
// with no recognised format through /bin/sh (execvp's ENOEXEC fallback).
// Called between fork() and exec, so it only uses what the parent prepared:
// `sh_argv` is {"/bin/sh", <slot>, args..., nullptr} with slot 1 free.
static void execFirstCandidate(const std::vector<std::string>& candidates,
                               char* const* argv, char* const* envp,
                               std::vector<const char*>& sh_argv) {
    for (const auto& cand : candidates) {
        execve(cand.c_str(), argv, envp);
        if (errno == ENOEXEC) {
            sh_argv[1] = cand.c_str();
            execve("/bin/sh", const_cast<char* const*>(sh_argv.data()), envp);
        }
    }
}
#endif // !_WIN32

// Factory: build SubprocessContainment from current thread-local ScopedSandbox
SubprocessContainment SubprocessContainment::fromCurrentSandbox(const std::string& command_path) {
    SubprocessContainment c;

    auto* sandbox = security::ScopedSandbox::getCurrent();
    if (!sandbox) return c;  // No sandbox active → no containment
    const auto& config = sandbox->getConfig();

    // Unrestricted sandbox → no containment
    if (config.hasCapability(security::Capability::UNSAFE)) return c;

    // Derive interpreter directory from command path
    auto slash = command_path.rfind('/');
#ifdef _WIN32
    if (slash == std::string::npos) slash = command_path.rfind('\\');
#endif
    if (slash != std::string::npos) c.interpreter_dir = command_path.substr(0, slash);

    c.restrict_path = !config.allow_exec;
    c.block_fork = !config.allow_fork;
    c.no_new_privs = true;  // Always for non-unrestricted
    c.strip_network_env = !config.network_enabled;

    if (config.max_file_size_mb > 0)
        c.max_fsize_bytes = config.max_file_size_mb * 1024ULL * 1024ULL;
    if (config.max_memory_mb > 0)
        c.max_memory_bytes = config.max_memory_mb * 1024ULL * 1024ULL;
    if (config.max_cpu_seconds > 0)
        c.max_cpu_ms = config.max_cpu_seconds * 1000ULL;

    c.max_nofile = config.allow_exec ? 0 : 256;  // Restrict FDs for sandboxed execution

    return c;
}

#ifndef _WIN32
// Check if a process-wide memory limit (RLIMIT_AS) is currently active.
// Returns the limit in MB if set, or 0 if unlimited.
static size_t getActiveMemoryLimitMB() {
    struct rlimit limit;
    if (getrlimit(RLIMIT_AS, &limit) == 0) {
        if (limit.rlim_cur != RLIM_INFINITY) {
            return limit.rlim_cur / (1024 * 1024);
        }
    }
    return 0;
}

// Build a helpful error message when subprocess execution fails and a
// process-wide memory limit (RLIMIT_AS) is active. This detects the exact
// scenario that caused hours of debugging: JS executor set RLIMIT_AS=512MB
// via ResourceLimiter::setMemoryLimit() which persisted and broke all
// subsequent fork/exec/system calls (child processes couldn't allocate
// memory for the dynamic linker, causing SIGABRT).
static std::string buildMemoryLimitError(
    const std::string& command,
    int signal_num,
    size_t memory_limit_mb) {

    std::ostringstream oss;
    oss << "Subprocess error: Command failed";
    if (signal_num > 0) {
        oss << " with signal " << signal_num << " (" << strsignal(signal_num) << ")";
    }
    oss << "\n\n";

    oss << "  Command: " << command << "\n\n";

    if (memory_limit_mb > 0) {
        oss << "  Process-wide memory limit detected: RLIMIT_AS = "
            << memory_limit_mb << " MB\n\n";

        oss << "  This is likely the cause of the failure.\n"
            << "  RLIMIT_AS limits the total virtual address space for the entire\n"
            << "  process AND all child processes created via fork/exec/system.\n"
            << "  When set too low, child processes cannot allocate memory for the\n"
            << "  dynamic linker, causing SIGABRT or SIGSEGV on startup.\n\n";

        oss << "  Common causes:\n"
            << "  - A polyglot executor called ResourceLimiter::setMemoryLimit()\n"
            << "    which sets RLIMIT_AS process-wide and never clears it\n"
            << "  - Sandbox configuration set max_memory_mb too low\n"
            << "  - An external tool or wrapper set RLIMIT_AS before launch\n\n";

        oss << "  How to fix:\n"
            << "  - Use language-native memory limits instead of RLIMIT_AS\n"
            << "    (e.g., JS_SetMemoryLimit for QuickJS, not setrlimit)\n"
            << "  - Clear the limit after use: ResourceLimiter::disableAll()\n"
            << "  - Check sandbox config: max_memory_mb should be 0 (unlimited)\n"
            << "    for executors that spawn subprocesses\n\n";

        oss << "  Diagnostic:\n"
            << "    Current RLIMIT_AS: " << memory_limit_mb << " MB ("
            << (memory_limit_mb * 1024 * 1024) << " bytes)\n"
            << "    Typical minimum for fork/exec: ~150-300 MB\n"
            << "    Recommendation: Use RLIM_INFINITY or language-native limits\n";
    } else {
        oss << "  No RLIMIT_AS restriction detected.\n"
            << "  The failure may be caused by:\n"
            << "  - Command not found (check PATH)\n"
            << "  - Missing shared libraries\n"
            << "  - Insufficient file descriptors (RLIMIT_NOFILE)\n"
            << "  - Sandbox or seccomp restrictions\n";
    }

    return oss.str();
}
#endif // !_WIN32

#ifdef _WIN32
// Process-lifetime Job Object with KILL_ON_JOB_CLOSE.
// Every child spawned by execute_subprocess_with_pipes() is assigned to this
// job, so when naab-lang exits (graceful OR crash OR Stop-Process), the
// Windows kernel terminates every still-running descendant. This is the
// Windows analogue of the POSIX V-RT-003 orphan-prevention work.
static HANDLE getNaabJobObject() {
    static HANDLE job = []() -> HANDLE {
        HANDLE h = ::CreateJobObjectA(nullptr, nullptr);
        if (!h) return nullptr;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {};
        info.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
            JOB_OBJECT_LIMIT_BREAKAWAY_OK;
        ::SetInformationJobObject(h, JobObjectExtendedLimitInformation,
                                  &info, sizeof(info));
        return h;
    }();
    return job;
}
// Per-child Job Object with containment limits.
// Unlike getNaabJobObject(), does NOT include BREAKAWAY_OK — contained
// children cannot escape. ACTIVE_PROCESS=1 prevents grandchild spawning.
static HANDLE createContainedJobObject(const SubprocessContainment& c) {
    HANDLE job = ::CreateJobObjectA(nullptr, nullptr);
    if (!job) return nullptr;

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION ext = {};
    ext.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;

    if (c.block_fork) {
        ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        ext.BasicLimitInformation.ActiveProcessLimit = 1;
    }
    if (c.max_memory_bytes > 0) {
        ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_JOB_MEMORY;
        ext.JobMemoryLimit = c.max_memory_bytes;
    }
    if (c.max_cpu_ms > 0) {
        ext.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_JOB_TIME;
        ext.BasicLimitInformation.PerJobUserTimeLimit.QuadPart =
            static_cast<LONGLONG>(c.max_cpu_ms) * 10000LL;
    }

    ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &ext, sizeof(ext));
    return job;
}
#endif // _WIN32

// Helper to execute a subprocess and capture its stdout/stderr.
// Returns exit code, fills stdout_str and stderr_str.
//
// On POSIX: uses fork()/execvp() with temp files for output capture.
// On Windows: uses CreateProcessA() with temp files for output capture.
//
// IMPORTANT: If this returns -1 with SIGABRT on POSIX, check stderr for
// memory limit diagnostics. Process-wide RLIMIT_AS is the #1 cause of
// mysterious subprocess failures in polyglot execution.
int execute_subprocess_with_pipes(
    const std::string& command_path,
    const std::vector<std::string>& args,
    std::string& stdout_str,
    std::string& stderr_str,
    const std::map<std::string, std::string>* env,
    const SubprocessContainment* containment,
    ChildStdin child_stdin) {

#ifdef _WIN32
    // =========================================================================
    // Windows implementation — CreateProcessA + temp files
    // =========================================================================
    std::string tmp = naab::paths::temp_dir();
    char stdout_tmp_buf[MAX_PATH];
    char stderr_tmp_buf[MAX_PATH];
    char tmp_prefix[MAX_PATH];

    // GetTempPathA may return path with or without trailing backslash
    std::string tmp_win = tmp;
    if (!tmp_win.empty() && tmp_win.back() != '\\' && tmp_win.back() != '/') {
        tmp_win += '\\';
    }
    strncpy(tmp_prefix, tmp_win.c_str(), MAX_PATH - 1);
    tmp_prefix[MAX_PATH - 1] = '\0';

    if (!::GetTempFileNameA(tmp_prefix, "nso", 0, stdout_tmp_buf) ||
        !::GetTempFileNameA(tmp_prefix, "nse", 0, stderr_tmp_buf)) {
        fprintf(stderr, "[subprocess] GetTempFileName failed (error %lu)\n", ::GetLastError());
        return -1;
    }
    std::string stdout_tmp(stdout_tmp_buf);
    std::string stderr_tmp(stderr_tmp_buf);

    // Build flat command-line string: "program" "arg1" "arg2" ...
    // Args containing spaces or quotes are double-quoted; internal quotes escaped.
    auto quoteArg = [](const std::string& s) -> std::string {
        bool needs_quote = s.empty() ||
                           s.find(' ') != std::string::npos ||
                           s.find('"') != std::string::npos ||
                           s.find('\t') != std::string::npos;
        if (!needs_quote) return s;
        std::string result = "\"";
        for (char c : s) {
            if (c == '"') result += "\\\"";
            else result += c;
        }
        result += '"';
        return result;
    };

    std::string cmdline = quoteArg(command_path);
    for (const auto& arg : args) {
        cmdline += ' ';
        cmdline += quoteArg(arg);
    }

    // V-SC-006: Always build a filtered environment block to scrub NAAb secrets.
    // Even when no custom env vars are requested, we must prevent NAAB_GOVERN_KEY
    // and NAAB_LOCK_KEY from leaking to child subprocesses.
    std::vector<char> env_block;
    LPVOID env_ptr = nullptr;
    {
        // Start with current process environment, filtering secrets
        const EnvScrubPolicy scrub_policy = currentEnvScrubPolicy(EnvScrubScope::Program);
        LPCH cur_env = ::GetEnvironmentStringsA();
        if (cur_env) {
            for (LPCH p = cur_env; *p; ) {
                std::string entry(p);
                p += entry.size() + 1;
                size_t eq = entry.find('=');
                if (eq != std::string::npos) {
                    std::string key = entry.substr(0, eq);
                    // V-SC-006-ext: Scrub based on active env scrub policy
                    if (shouldScrubEnvVar(scrub_policy, key)) {
                        if (isReadBlockedEnvVar(scrub_policy, key)) noteWithheldEnvVar(key);
                        continue;
                    }
                    // Skip keys that custom env overrides
                    if (env && !env->empty() && env->count(key) > 0) continue;
                    // Containment-aware filtering (L1/L5)
                    if (containment) {
                        // L1: Replace PATH with interpreter dir only
                        if (containment->restrict_path && key == "PATH" && !containment->interpreter_dir.empty()) {
                            std::string new_path = "PATH=" + containment->interpreter_dir;
                            for (char c2 : new_path) env_block.push_back(c2);
                            env_block.push_back('\0');
                            continue;
                        }
                        // L5: Strip proxy env vars
                        if (containment->strip_network_env) {
                            static const std::unordered_set<std::string> proxy_vars = {
                                "http_proxy","https_proxy","HTTP_PROXY","HTTPS_PROXY",
                                "ALL_PROXY","no_proxy","NO_PROXY"
                            };
                            if (proxy_vars.count(key)) continue;
                        }
                    }
                    for (char c : entry) env_block.push_back(c);
                    env_block.push_back('\0');
                }
            }
            ::FreeEnvironmentStringsA(cur_env);
        }
        // Add custom vars if any
        if (env && !env->empty()) {
            for (const auto& pair : *env) {
                std::string entry = pair.first + "=" + pair.second;
                for (char c : entry) env_block.push_back(c);
                env_block.push_back('\0');
            }
        }
        env_block.push_back('\0');  // Double-null terminator
        env_ptr = env_block.data();
    }

    // RAII cleanup — guarantees temp files, handles, and attribute list are
    // released even if readFileContents or any other call throws.
    struct WinSubprocessCleanup {
        std::string out_path, err_path;
        HANDLE proc = nullptr;
        HANDLE thread = nullptr;
        HANDLE hOut = INVALID_HANDLE_VALUE;
        HANDLE hErr = INVALID_HANDLE_VALUE;
        HANDLE hIn = INVALID_HANDLE_VALUE;   // the null device, ChildStdin::Null only
        LPPROC_THREAD_ATTRIBUTE_LIST attrs = nullptr;
        HANDLE per_child_job = nullptr;  // Per-child containment Job Object
        ~WinSubprocessCleanup() {
            if (attrs) { ::DeleteProcThreadAttributeList(attrs); std::free(attrs); }
            if (hOut != INVALID_HANDLE_VALUE) ::CloseHandle(hOut);
            if (hErr != INVALID_HANDLE_VALUE) ::CloseHandle(hErr);
            if (hIn != INVALID_HANDLE_VALUE) ::CloseHandle(hIn);
            if (thread) ::CloseHandle(thread);
            if (proc) ::CloseHandle(proc);
            // KILL_ON_JOB_CLOSE triggers on close — kills any orphaned children
            if (per_child_job) ::CloseHandle(per_child_job);
            if (!out_path.empty()) ::DeleteFileA(out_path.c_str());
            if (!err_path.empty()) ::DeleteFileA(err_path.c_str());
        }
    };
    WinSubprocessCleanup cleanup;
    cleanup.out_path = stdout_tmp;
    cleanup.err_path = stderr_tmp;

    // Open temp files as inheritable handles for stdout/stderr.
    // FILE_SHARE_DELETE: defense-in-depth against future delete races (W7).
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    cleanup.hOut = ::CreateFileA(stdout_tmp.c_str(), GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_DELETE, &sa,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    cleanup.hErr = ::CreateFileA(stderr_tmp.c_str(), GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_DELETE, &sa,
                                 CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (cleanup.hOut == INVALID_HANDLE_VALUE || cleanup.hErr == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "[subprocess] CreateFile for temp output failed (error %lu)\n",
                ::GetLastError());
        return -1;
    }

    // ChildStdin::Null: the child reads the null device, never the run's stdin
    // (A122). It must be inheritable and in the handle list below.
    if (child_stdin == ChildStdin::Null) {
        cleanup.hIn = ::CreateFileA("NUL", GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (cleanup.hIn == INVALID_HANDLE_VALUE) {
            fprintf(stderr, "[subprocess] CreateFile for the null device failed (error %lu)\n",
                    ::GetLastError());
            return -1;
        }
    }

    // Narrow handle inheritance (W3): only hOut/hErr (and hIn, when set) may
    // cross into the child. Any other inheritable handles in the parent stay put.
    SIZE_T attrSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    cleanup.attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(std::malloc(attrSize));
    if (!cleanup.attrs ||
        !::InitializeProcThreadAttributeList(cleanup.attrs, 1, 0, &attrSize)) {
        fprintf(stderr, "[subprocess] InitializeProcThreadAttributeList failed (error %lu)\n",
                ::GetLastError());
        if (cleanup.attrs) { std::free(cleanup.attrs); cleanup.attrs = nullptr; }
        return -1;
    }
    HANDLE inheritable[3] = { cleanup.hOut, cleanup.hErr, cleanup.hIn };
    const SIZE_T inheritable_size =
        (cleanup.hIn != INVALID_HANDLE_VALUE ? 3 : 2) * sizeof(HANDLE);
    if (!::UpdateProcThreadAttribute(cleanup.attrs, 0,
                                     PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inheritable, inheritable_size,
                                     nullptr, nullptr)) {
        fprintf(stderr, "[subprocess] UpdateProcThreadAttribute failed (error %lu)\n",
                ::GetLastError());
        return -1;
    }

    STARTUPINFOEXA siex = {};
    siex.StartupInfo.cb = sizeof(STARTUPINFOEXA);
    siex.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    siex.StartupInfo.hStdInput  = cleanup.hIn != INVALID_HANDLE_VALUE
                                      ? cleanup.hIn : ::GetStdHandle(STD_INPUT_HANDLE);
    siex.StartupInfo.hStdOutput = cleanup.hOut;
    siex.StartupInfo.hStdError  = cleanup.hErr;
    siex.lpAttributeList = cleanup.attrs;

    PROCESS_INFORMATION pi = {};
    std::vector<char> cmdline_buf(cmdline.begin(), cmdline.end());
    cmdline_buf.push_back('\0');

    // CREATE_SUSPENDED: required so the child cannot spawn grandchildren before
    // we assign it to the Job Object. Without this, grandchildren escape
    // KILL_ON_JOB_CLOSE. EXTENDED_STARTUPINFO_PRESENT enables STARTUPINFOEXA.
    BOOL ok = ::CreateProcessA(
        nullptr,
        cmdline_buf.data(),
        nullptr, nullptr,
        TRUE,  // bInheritHandles — required for PROC_THREAD_ATTRIBUTE_HANDLE_LIST
        CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
        env_ptr,
        nullptr,
        &siex.StartupInfo, &pi);

    if (!ok) {
        DWORD err = ::GetLastError();
        fprintf(stderr, "[subprocess] CreateProcess failed for '%s' (error %lu)\n",
                command_path.c_str(), err);
        return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) ? 127 : -1;
    }
    cleanup.proc = pi.hProcess;
    cleanup.thread = pi.hThread;

    // Assign to Job Object BEFORE resuming (W2).
    // Containment: use per-child job with resource limits.
    // No containment: use process-wide job (orphan prevention only).
    HANDLE job;
    if (containment) {
        cleanup.per_child_job = createContainedJobObject(*containment);
        job = cleanup.per_child_job;
    } else {
        job = getNaabJobObject();
    }
    if (job && !::AssignProcessToJobObject(job, pi.hProcess)) {
        DWORD err = ::GetLastError();
        fprintf(stderr, "[subprocess] AssignProcessToJobObject failed (error %lu)\n", err);
        ::TerminateProcess(pi.hProcess, 1);
        ::WaitForSingleObject(pi.hProcess, 1000);
        return -1;
    }
    ::ResumeThread(pi.hThread);

    // Polling wait with timeout check (W1 + W4). Mirrors the POSIX branch in
    // this same file — 50ms cadence, ResourceLimiter::isTimeoutTriggered().
    DWORD exit_code_raw = 1;
    for (;;) {
        DWORD waitRc = ::WaitForSingleObject(pi.hProcess, 50 /* ms */);
        if (waitRc == WAIT_OBJECT_0) {
            // Child exited — read its real status (W5).
            if (!::GetExitCodeProcess(pi.hProcess, &exit_code_raw)) {
                exit_code_raw = 1;
            }
            break;
        }
        if (waitRc == WAIT_FAILED) {
            ::TerminateProcess(pi.hProcess, 1);
            ::WaitForSingleObject(pi.hProcess, 1000);
            exit_code_raw = 1;
            break;
        }
        // waitRc == WAIT_TIMEOUT → check cancellation.
        if (naab::security::ResourceLimiter::isTimeoutTriggered()) {
            ::TerminateProcess(pi.hProcess, 124);        // GNU "timeout" convention
            ::WaitForSingleObject(pi.hProcess, 1000);    // reap
            exit_code_raw = 124;
            break;
        }
    }

    // Close the temp-file handles BEFORE reading them — ReadFile in
    // readFileContents won't see data flushed by the child otherwise on Windows.
    ::CloseHandle(cleanup.hOut); cleanup.hOut = INVALID_HANDLE_VALUE;
    ::CloseHandle(cleanup.hErr); cleanup.hErr = INVALID_HANDLE_VALUE;

    stdout_str = readFileContents(stdout_tmp);
    stderr_str = readFileContents(stderr_tmp);

    return static_cast<int>(exit_code_raw);

#else
    // =========================================================================
    // POSIX implementation — fork()/execvp() + temp files
    // =========================================================================

    // Create temp files for stdout and stderr capture
    std::string tmp = naab::paths::temp_dir();
    std::string stdout_tmp = tmp + "/naab_out_XXXXXX";
    std::string stderr_tmp = tmp + "/naab_err_XXXXXX";

    int stdout_fd = mkstemp(&stdout_tmp[0]);
    int stderr_fd = mkstemp(&stderr_tmp[0]);

    if (stdout_fd == -1 || stderr_fd == -1) {
        if (stdout_fd >= 0) close(stdout_fd);
        if (stderr_fd >= 0) close(stderr_fd);
        throw std::runtime_error("Failed to create temp files for subprocess I/O");
    }
    // Keep FDs open — child will dup2 them directly (async-signal-safe)
    // instead of calling fopen() which allocates and is NOT async-signal-safe

    // ChildStdin::Null: opened here, dup2'd in the child. A null device that
    // cannot be opened fails the call: the alternative is the run's stdin.
    int stdin_fd = -1;
    if (child_stdin == ChildStdin::Null) {
        stdin_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (stdin_fd == -1) {
            close(stdout_fd);
            close(stderr_fd);
            unlink(stdout_tmp.c_str());
            unlink(stderr_tmp.c_str());
            fprintf(stderr, "[subprocess] could not open the null device for a child's stdin\n");
            return -1;
        }
    }

    // Build argv array for execvp (no shell interpretation)
    std::vector<const char*> argv;
    argv.push_back(command_path.c_str());
    for (const auto& arg : args) {
        argv.push_back(arg.c_str());
    }
    argv.push_back(nullptr);

    // The child's whole environment is built HERE, before fork(): the scrub
    // policy (NAAb secrets, blocked_read, the subprocess lists) and the
    // containment edits (L1/L5/L6) all land in envp, and the command is looked
    // up on THAT environment's PATH. The child only execve()s. Two paths used
    // to exist -- execvp() with the inherited environment, or execve() with a
    // filtered envp whenever a scrub policy was active -- and the second did
    // no PATH search (bare names exited 127) and dropped the containment edits.
    // OS confinement (Bundle 24 PR 3): a confined child that cannot create
    // files directly in its TMPDIR -- a project inside TMPDIR leaves it so
    // (decision 3) -- gets a private one, made here by the unconfined parent,
    // granted to it, and removed when this call returns. mktemp, a compiler's
    // temporaries and tsx's cache otherwise fail.
    std::optional<ScopedTempDir> child_tmp;
    std::map<std::string, std::string> env_with_tmp;
    if (!(containment && containment->operator_child) && !(env && env->count("TMPDIR")) &&
        childConfinementApplies()) {
        auto* engine = governance::GovernanceEngine::getCurrent();
        const std::string base_tmp = naab::paths::temp_dir();
        if (engine && !engine->childMayCreateIn(base_tmp)) {
            child_tmp.emplace(std::filesystem::path(base_tmp), "naab_ctmp_");
            if (child_tmp->valid()) {
                if (env) env_with_tmp = *env;
                env_with_tmp["TMPDIR"] = child_tmp->path().string();
                env = &env_with_tmp;
            }
        }
    }

    const EnvScrubPolicy scrub_policy = currentEnvScrubPolicy(EnvScrubScope::Program);
    const std::vector<std::string> env_strings =
        buildChildEnvironment(scrub_policy, containment, env && !env->empty() ? env : nullptr);
    std::vector<const char*> envp;
    envp.reserve(env_strings.size() + 1);
    for (const auto& s : env_strings) envp.push_back(s.c_str());
    envp.push_back(nullptr);
    const std::vector<std::string> exec_candidates = execCandidates(command_path, env_strings);
    std::vector<const char*> sh_argv;  // execvp's ENOEXEC fallback: /bin/sh <file> args...
    sh_argv.push_back("/bin/sh");
    sh_argv.push_back(nullptr);  // slot filled with the candidate in the child
    for (const auto& arg : args) sh_argv.push_back(arg.c_str());
    sh_argv.push_back(nullptr);

    // OS confinement (Bundle 24 PR 3): the Landlock ruleset is built HERE, in
    // the parent (it opens files and allocates); the child only applies it.
    // The capture files are the child's stdout and stderr, which `> /dev/stderr`
    // reopens by name.
    SubprocessContainment confine_spec = containment ? *containment : SubprocessContainment{};
    confine_spec.confine_write.push_back(stdout_tmp);
    confine_spec.confine_write.push_back(stderr_tmp);
    if (child_tmp && child_tmp->valid()) confine_spec.confine_write.push_back(child_tmp->path().string());
    PreparedConfinement confinement;
    try {
        confinement = prepareChildConfinement(&confine_spec);
    } catch (...) {
        if (stdin_fd >= 0) close(stdin_fd);
        close(stdout_fd);
        close(stderr_fd);
        unlink(stdout_tmp.c_str());
        unlink(stderr_tmp.c_str());
        throw;
    }
    const int confine_fd = confinement.ruleset.fd();
    // Decision 25: a child that cannot apply its ruleset writes the errno here
    // before it exits 126; exec closes the write end (close-on-exec), so EOF
    // means the child was confined and exec'd (or exited for another reason).
    int confine_status[2] = {-1, -1};
    if (confine_fd >= 0) (void)naab::oscage::openStatusPipe(confine_status);  // else the 126 stands

    // Bundle 24 PR 5 (A251): a group of its own, decided and reserved before
    // fork(), so a timeout and naab-lang's signal handlers kill everything the
    // child starts (decisions 5, 29, 30; naab/child_groups.h).
    naab::childgroups::Spawn group;

    // Fork and exec (avoids shell interpretation — no command injection possible)
    pid_t pid = fork();
    if (pid == -1) {
        // Fork failed
        if (confine_status[0] >= 0) { close(confine_status[0]); close(confine_status[1]); }
        if (stdin_fd >= 0) close(stdin_fd);
        unlink(stdout_tmp.c_str());
        unlink(stderr_tmp.c_str());
        size_t mem_limit = getActiveMemoryLimitMB();
        std::string error_msg = buildMemoryLimitError(command_path, 0, mem_limit);
        fprintf(stderr, "%s\n", error_msg.c_str());
        return -1;
    }

    if (pid == 0) {
        // === ASYNC-SIGNAL-SAFETY ===
        // Between fork() and exec(), only async-signal-safe functions are safe.
        // dup2, close, setrlimit, prctl, execve, _exit are all safe. Nothing
        // here touches the environment: envp was built in the parent.
        group.inChild();   // setpgid, signal dispositions, the mask

        // OS-level containment (post-fork, pre-exec)
        // setrlimit/prctl only affect this child — parent is unaffected.
        if (containment) {
            apply_posix_containment(*containment);
        }

        // Redirect stdout/stderr via inherited FDs (no fopen — async-signal-safe)
        dup2(stdout_fd, STDOUT_FILENO);
        dup2(stderr_fd, STDERR_FILENO);
        close(stdout_fd);
        close(stderr_fd);
        if (stdin_fd >= 0) {
            dup2(stdin_fd, STDIN_FILENO);  // dup2 clears O_CLOEXEC on fd 0
            close(stdin_fd);
        }

        // Last before exec: a child that should be confined and cannot be is
        // not started (exit 126, with the reason on its stderr).
        if (confine_fd >= 0) {
            if (confine_status[0] >= 0) close(confine_status[0]);
            const int lerr = naab::oscage::applyInChild(confine_fd);
            if (lerr != 0) naab::oscage::exitUnconfined(lerr, confine_status[1]);
        }

        execFirstCandidate(exec_candidates,
                           const_cast<char* const*>(argv.data()),
                           const_cast<char* const*>(envp.data()), sh_argv);
        // exec failed
        _exit(127);
    }

    const bool own_group = group.ownGroup();   // read before inParent() fills the slot
    group.inParent(pid);

    // Parent: close inherited FDs — no longer needed (files read by name after child exits)
    close(stdout_fd);
    close(stderr_fd);
    if (stdin_fd >= 0) close(stdin_fd);

    // Decision 25: did the child fail to confine itself? Blocks only until the
    // child execs or exits (the window between fork and exec).
    if (confine_status[0] >= 0) {
        close(confine_status[1]);
        int child_err = 0;
        ssize_t got;
        do {
            got = ::read(confine_status[0], &child_err, sizeof(child_err));
        } while (got < 0 && errno == EINTR);
        close(confine_status[0]);
        if (got == static_cast<ssize_t>(sizeof(child_err))) {
            int ignored = 0;
            naab::childgroups::reap(pid, &ignored);
            unlink(stdout_tmp.c_str());
            unlink(stderr_tmp.c_str());
            refuseUnconfinedChild(nullptr, naab::oscage::restrictFailureReason(child_err));
        }
    }

    // Parent process: wait for child.
    // V-RT-003: use a poll loop instead of blocking waitpid(). If the execution
    // timeout fires while we're blocked here (SA_RESTART means SIGALRM is silently
    // restarted — it does NOT interrupt waitpid), we kill the child before it
    // becomes an orphan. Poll every 50ms to keep CPU overhead negligible.
    // A251: every kill here is a group kill when the child has its own group,
    // so what the child started dies with it; an exited child leaves the
    // registry before it is reaped (decision 30), its group not killed.
    int status = 0;
    while (true) {
        const int polled = naab::childgroups::pollChild(pid, &status);
        if (polled == 1) break;                 // Child exited — reaped
        if (polled == -1) {
            // Not our child any more (ECHILD: reaped elsewhere, e.g. with
            // SIGCHLD ignored). It has ended, so this is decision 30's case:
            // pollChild() has taken its group out of the registry, and it is
            // not killed -- once reaped, neither its number nor its group's is
            // ours to signal. (Before PR 5 this sent SIGKILL to the pid,
            // which by then could only be gone or reused.)
            status = -1;
            break;
        }
        // Child still running — check if timeout fired
        if (naab::security::ResourceLimiter::isTimeoutTriggered()) {
            naab::childgroups::killAndReap(pid, own_group, &status);  // before it orphans anything
            unlink(stdout_tmp.c_str());
            unlink(stderr_tmp.c_str());
            throw std::runtime_error(
                "Subprocess timeout: child process killed to prevent orphan.\n\n"
                "  The subprocess exceeded the execution time limit and was terminated.\n"
                "  Use --timeout N to set a longer limit.\n"
            );
        }
        usleep(50000);  // 50ms poll interval
    }

    // Read captured output
    stdout_str = readFileContents(stdout_tmp);
    stderr_str = readFileContents(stderr_tmp);

    // Clean up temp files
    unlink(stdout_tmp.c_str());
    unlink(stderr_tmp.c_str());

    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        int sig = WTERMSIG(status);

        // Check if this looks like a memory-limit-induced crash.
        if (sig == SIGABRT || sig == SIGSEGV || sig == SIGKILL) {
            size_t mem_limit = getActiveMemoryLimitMB();
            if (mem_limit > 0) {
                std::string error_msg = buildMemoryLimitError(command_path, sig, mem_limit);
                fprintf(stderr, "%s\n", error_msg.c_str());
                return -1;
            }
        }

        fprintf(stderr, "[subprocess] Child killed by signal %d (%s)\n",
                sig, strsignal(sig));
        return -1;
    }

    return -1;
#endif
}

namespace {
thread_local int t_version_probe_depth = 0;
thread_local std::string t_last_probe_failure;

// The first line of a failed probe's output that has a letter in it, trimmed
// and bounded: V8's fatal banner opens with blank lines and a bare "#".
std::string firstWordedLine(const std::string& text) {
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        bool has_letter = false;
        for (unsigned char ch : line) {
            if (std::isalpha(ch)) { has_letter = true; break; }
        }
        if (!has_letter) continue;
        size_t b = line.find_first_not_of(" \t#");
        if (b == std::string::npos) continue;
        return line.substr(b, 160);
    }
    return "";
}
}
std::string lastRuntimeVersionProbeFailure() { return t_last_probe_failure; }
ScopedRuntimeVersionProbe::ScopedRuntimeVersionProbe() { ++t_version_probe_depth; }
ScopedRuntimeVersionProbe::~ScopedRuntimeVersionProbe() { --t_version_probe_depth; }
bool ScopedRuntimeVersionProbe::active() { return t_version_probe_depth > 0; }

std::string probeRuntimeVersion(const std::string& binary,
                                const std::vector<std::string>& args) {
    static std::mutex mu;
    static std::map<std::string, std::string> cache;
    std::string key = binary;
    for (const auto& a : args) key += '\x1f' + a;
    t_last_probe_failure.clear();
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    if (!ScopedRuntimeVersionProbe::active()) return "";
    // A version probe is still a process: never start one the policy forbids.
    if (!security::ScopedSandbox::effectiveConfig()
             .hasCapability(security::Capability::SYS_EXEC)) {
        return "";
    }
    SubprocessContainment c = SubprocessContainment::fromCurrentSandbox(binary);
    if (c.max_cpu_ms == 0 || c.max_cpu_ms > 10000) c.max_cpu_ms = 10000;
    std::string out, err;
    int rc = -1;
    try {
        // The engine's own child: stdin from the null device (A122).
        rc = execute_subprocess_with_pipes(binary, args, out, err, nullptr, &c,
                                           ChildStdin::Null);
    } catch (const governance::GovernanceHardError&) {
        throw;  // decision 25: a HARD confinement refusal is not a failed block
    } catch (const std::exception&) {
        t_last_probe_failure = "it could not be started";
        return "";
    }
    if (rc != 0) {
        const std::string said = firstWordedLine(err.empty() ? out : err);
        t_last_probe_failure = (rc > 0 ? fmt::format("it exited with status {}", rc)
                                        : std::string("it ended abnormally")) +
                               (said.empty() ? std::string() : ": " + said);
        return "";
    }
    const std::string& text = out.find_first_not_of(" \t\r\n") != std::string::npos ? out : err;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos) continue;
        line = line.substr(b, 200);
        std::lock_guard<std::mutex> lock(mu);
        cache[key] = line;
        return line;
    }
    t_last_probe_failure = "it printed no version";
    return "";
}

void throwBlockFailure(const std::string& language, int exit_code,
                       const std::string& stderr_output, const std::string& command) {
    constexpr size_t kEnd = 8000;  // kept of each end
    std::string shown = stderr_output;
    if (stderr_output.size() > 2 * kEnd) {
        const std::string head = text::truncateUtf8(stderr_output, kEnd);
        size_t from = stderr_output.size() - kEnd;  // on a character boundary too
        while (from < stderr_output.size() &&
               (static_cast<unsigned char>(stderr_output[from]) & 0xC0) == 0x80) ++from;
        shown = head + "\n... (" + std::to_string(from - head.size()) +
                " bytes left out) ...\n" +
                stderr_output.substr(from);
    }
    std::string msg = language + " block failed (exit code " + std::to_string(exit_code) + ")";
    if (exit_code == 127 && !command.empty()) {
        msg += ": '" + command + "' could not be run\n\n"
               "  Help:\n  - Install " + command + " and make sure it is on PATH\n";
    } else {
        msg += ":\n" + shown;
    }
    throw std::runtime_error(msg);
}

} // namespace runtime
} // namespace naab
