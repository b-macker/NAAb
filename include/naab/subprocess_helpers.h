#pragma once

#include <string>
#include <vector>
#include <map>
#include "naab/landlock.h"
#if defined(_MSC_VER)
#  include <process.h>
#  ifndef _PID_T_DEFINED
#    define _PID_T_DEFINED
     typedef int pid_t;
#  endif
#else
#  include <unistd.h>     // For pid_t
#endif

namespace naab {
namespace governance { class GovernanceEngine; }
namespace runtime {

// --- Environment Scrubbing Policy (V-SC-006-ext) ---
// Controls which environment variables are passed to polyglot subprocesses.
// Default: scrub only NAAb-internal secrets (NAAB_GOVERN_KEY, etc.)
// When governance configures capabilities.env, this extends to block
// credential patterns or restrict to an explicit allowlist.
enum class EnvScrubMode { BLOCKLIST, ALLOWLIST };

struct EnvScrubPolicy {
    EnvScrubMode mode = EnvScrubMode::BLOCKLIST;
    // BLOCKLIST mode: these exact var names are scrubbed (in addition to NAAb internals)
    std::vector<std::string> blocked_vars;
    // BLOCKLIST mode: vars matching any prefix are scrubbed (e.g., "AWS_", "OPENAI_")
    std::vector<std::string> blocked_prefixes;
    // ALLOWLIST mode: only these vars are passed through (plus PATH, HOME, LANG, TERM, TMPDIR)
    std::vector<std::string> allowed_vars;
    bool active = false;  // false = the subprocess lists above are not in use
    // capabilities.env_vars.blocked_read, in enforce mode only. Withheld from
    // every child the PROGRAM starts, whatever `mode` says and even when
    // `active` is false: a variable blocked_read names, which env.get() may
    // not read, must not be readable through `<<shell>>` or
    // process.run("printenv") instead. Only blocked_read is carried here:
    // allowed_read and `read: false` also refuse env.get(), but a child still
    // receives the variables they cover unless the subprocess lists scrub them.
    // Matched case-insensitively, as checkEnvVarRead() matches it.
    std::vector<std::string> read_blocked_vars;
    // True when this policy was read from a governance engine bound to the
    // thread; false for the engine-less default (NAAb secrets only).
    bool from_engine = false;
};

// Who the child is started for. A HOOK is a command the operator configured
// in govern.json, not program code, so blocked_read does not apply to it (a
// hook may need the token a script must not read); the subprocess lists do.
enum class EnvScrubScope { Program, Hook };

// The policy for a child started from THIS thread, read live from the
// governance engine bound to the thread (GovernanceEngine::getCurrent()), so a
// mid-run reload, --env selection or role edit is seen by the next spawn. A
// thread with no engine gets the default (NAAb secrets only). It used to be a
// separate thread_local copy set once by loadFromFile(), so a VM async fn's
// children were never scrubbed and a reload never reached the policy.
EnvScrubPolicy currentEnvScrubPolicy(EnvScrubScope scope = EnvScrubScope::Program);

// The subprocess-list half of a policy, from capabilities.env_vars'
// subprocess_scrub_mode / blocked_subprocess_prefixes / blocked_subprocess_vars
// / allowed_subprocess_vars. One builder for currentEnvScrubPolicy() and the
// reload ratchet (checkRatchetViolation), which compares the policies two
// configs build rather than their raw lists.
inline EnvScrubPolicy envScrubListsFrom(const std::string& mode,
                                        const std::vector<std::string>& blocked_prefixes,
                                        const std::vector<std::string>& blocked_vars,
                                        const std::vector<std::string>& allowed_vars) {
    EnvScrubPolicy policy;
    if (!mode.empty() || !blocked_prefixes.empty() || !blocked_vars.empty() ||
        !allowed_vars.empty()) {
        policy.active = true;
        policy.mode = mode == "allowlist" ? EnvScrubMode::ALLOWLIST : EnvScrubMode::BLOCKLIST;
        if (policy.mode == EnvScrubMode::ALLOWLIST) policy.allowed_vars = allowed_vars;
        // In both modes: a blocked name stays withheld under an allowlist too.
        // Allowlist mode used to drop the blocked lists, so a config whose
        // blocklist withheld an essential name (PATH, HOME) passed it once the
        // mode was allowlist -- which is what a capability lease without
        // ENV_READ forces (applyLeaseGrantToRules), so the lease WIDENED what
        // children received (A97, found by tests/property/ratchet_property.cpp).
        policy.blocked_vars = blocked_vars;
        policy.blocked_prefixes = blocked_prefixes;
    }
    return policy;
}

// The variables allowlist mode always passes to a child, whatever
// allowed_subprocess_vars says.
inline const std::vector<std::string>& essentialChildEnvVars() {
    static const std::vector<std::string> kNames = {
        "PATH", "HOME", "LANG", "TERM", "TMPDIR", "TMP", "TEMP",
        "USER", "LOGNAME", "SHELL", "LC_ALL", "LC_CTYPE",
        "XDG_RUNTIME_DIR", "ANDROID_ROOT", "ANDROID_DATA",
        "PREFIX"
        // LD_LIBRARY_PATH intentionally excluded -- loader hijack vector.
        // L6 in buildChildEnvironment() sets the safe value where needed.
    };
    return kNames;
}

// The subprocess lists' own verdict: does `policy` scrub `key`, leaving aside
// NAAb's secrets and blocked_read (shouldScrubEnvVar adds those)? Embedded
// Python's os.environ scrub (python_c_executor.cpp) generates the same rule as
// Python code; the two must change together.
inline bool subprocessListsScrub(const EnvScrubPolicy& policy, const std::string& key) {
    if (!policy.active) return false;
    // A blocked name or prefix is scrubbed in either mode.
    for (const auto& blocked : policy.blocked_vars) if (key == blocked) return true;
    for (const auto& prefix : policy.blocked_prefixes) {
        if (key.size() >= prefix.size() && key.compare(0, prefix.size(), prefix) == 0)
            return true;
    }
    if (policy.mode == EnvScrubMode::ALLOWLIST) {
        // Scrub everything not allowed; the essential system vars pass.
        for (const auto& e : essentialChildEnvVars()) if (key == e) return false;
        for (const auto& allowed : policy.allowed_vars) if (key == allowed) return false;
        return true;
    }
    return false;
}

// Check if an env var key should be scrubbed under `policy`. NAAb's own
// secrets (NAAB_GOVERN_KEY, NAAB_LOCK_KEY, NAAB_SIGNING_KEY) always are.
bool shouldScrubEnvVar(const EnvScrubPolicy& policy, const std::string& key);

// True when `key` is withheld because of blocked_read (not the other lists).
bool isReadBlockedEnvVar(const EnvScrubPolicy& policy, const std::string& key);

// Print, once per process per variable, that a blocked_read variable was
// withheld from a child -- its NAME only, never its value. Without it, a CLI
// tool that loses a credential (aws, gh) fails with its own unrelated error.
void noteWithheldEnvVar(const std::string& key);

// --- OS-Level Subprocess Containment ---
// Applied post-fork/pre-exec (POSIX) or via per-child Job Object (Windows).
// Enforces 5 layers: PATH restriction, fork prevention, resource limits,
// privilege lock, and network env stripping. Built from current ScopedSandbox
// config via fromCurrentSandbox().
struct SubprocessContainment {
    bool restrict_path = false;       // L1: strip PATH to interpreter dir only
    std::string interpreter_dir;      // directory of the language interpreter

    bool block_fork = false;          // L2: RLIMIT_NPROC=0 / ACTIVE_PROCESS=1
    size_t max_fsize_bytes = 0;       // L3: RLIMIT_FSIZE (0 = no limit)
    size_t max_nofile = 0;            // L3: RLIMIT_NOFILE (0 = no limit)
    size_t max_memory_bytes = 0;      // L3/L7: Memory limit (RLIMIT_DATA + RLIMIT_AS ceiling / Job memory)
    size_t max_cpu_ms = 0;            // L3/L8: CPU time limit (RLIMIT_CPU / Job CPU time)

    bool no_new_privs = false;        // L4: prctl(PR_SET_NO_NEW_PRIVS)
    bool strip_network_env = false;   // L5: remove proxy env vars

    // OS confinement (Bundle 24 PR 3): what this child needs beyond what the
    // program's own policy grants, named by the EXECUTOR that starts it --
    // never taken from program input (a process.run command or argument):
    // read+execute on its script, binary, toolchain directories; every right
    // on its own scratch directory. Absolute paths.
    std::vector<std::string> confine_read;
    std::vector<std::string> confine_write;
    // An operator's command (a prerequisite check), not program code: not
    // confined, as a hook is not.
    bool operator_child = false;

    // Factory: build from current ScopedSandbox + command path
    static SubprocessContainment fromCurrentSandbox(const std::string& command_path);
};

// The Landlock ruleset for one child the program starts, built in the PARENT
// before fork() from the thread's governance engine: what the program's own
// path policy allows, plus `containment`'s needs (os_confinement.cpp decides;
// landlock.h builds). `ruleset.fd()` is -1 when the child is not confined --
// no engine, not enforce mode, an operator's child, or no Landlock here under
// "auto". Refuses (refuseUnconfinedChild, below) when the child must be confined and cannot
// be: the child is then not started. With build=false only the digest is
// computed (a persistent child compares it before each block).
struct PreparedConfinement {
    naab::oscage::Ruleset ruleset;
    std::string digest;
};
PreparedConfinement prepareChildConfinement(const SubprocessContainment* containment,
                                            bool build = true);

// Refuse a child that could not be confined (decision 25): through the
// engine's refuseConfinement() -- HARD under os_confinement "required", else
// DETECT -- then a std::runtime_error where that returns. Never returns. A null
// engine means the thread's current one.
[[noreturn]] void refuseUnconfinedChild(governance::GovernanceEngine* engine,
                                        const std::string& why);

// True when the thread's governance would confine a child started now
// (enforce mode, Landlock here). Cheap: no ruleset is compiled.
bool childConfinementApplies();

// A compile step's containment and environment (Bundle 24 PR 3, decisions 7
// and 14). No rlimit layers: a compiler starts its own back ends, as before.
// Under confinement: every right on `scratch`; read+execute on the
// toolchain's own directories, taken from the LOAD-TIME environment snapshot
// (a program's env.set() cannot point them elsewhere); and every cache the
// toolchain would write (TMPDIR, GOCACHE, XDG_CACHE_HOME, Zig's caches)
// pointed into `scratch`, so a block never writes a cache another build reads.
// `tool`: "go", "rust", "nim", "zig", "csharp", "cpp", or "".
struct CompileStep {
    SubprocessContainment containment;
    std::map<std::string, std::string> env;
};
CompileStep compileStepFor(const std::string& scratch, const std::string& tool);

// The complete environment ("KEY=value" strings) for a child, built in the
// PARENT before fork(): the inherited environment minus what `policy`
// scrubs, with the containment layers that edit the environment applied --
// L1 PATH restriction, L6 LD_LIBRARY_PATH, L5 proxy stripping -- and then
// `overrides`, which win over inherited keys. The child must be started with
// exactly this environment (execve). The containment edits used to be
// setenv()/unsetenv() calls in the child, and whenever a scrub policy was
// active the child was started with a prebuilt envp that ignored them, so
// turning env hardening ON switched proxy stripping OFF. Every withheld
// blocked_read variable is reported through noteWithheldEnvVar().
std::vector<std::string> buildChildEnvironment(
    const EnvScrubPolicy& policy,
    const SubprocessContainment* containment,
    const std::map<std::string, std::string>* overrides = nullptr);

// A fingerprint of what the PARENT decides about a child's environment: the
// scrub policy and the containment layers that edit the environment (L1 PATH,
// L5 proxies; L6 follows L1). It covers the decisions, not the inherited
// environment itself, so the program's own env.set() calls do not change it.
// A long-lived child (the persistent shell/node/ruby executors) compares the
// key it was started with against the current one before each block and is
// restarted when they differ: its environment was fixed at fork(), so a
// tightening mid-run reload never reached it. Empty when `policy` did not come
// from a governance engine: there is no policy to compare then, and reading
// "no engine on this thread" as a change would restart a scrubbed child into
// an unscrubbed one.
std::string childEnvPolicyKey(const EnvScrubPolicy& policy,
                              const SubprocessContainment* containment);

// Where execvp() would look for `command` given the child's environment `env`:
// `command` itself when it contains a '/', else each PATH entry joined with it
// (an empty entry means the current directory; no PATH means "/bin:/usr/bin").
// The child execve()s each in turn, as execvp() does. Starting a bare name
// through execve() alone does no PATH search at all -- that is how setting a
// scrub key made php, go and process.run("printenv") exit 127.
std::vector<std::string> execCandidates(const std::string& command,
                                        const std::vector<std::string>& env);

// The version line of a runtime BINARY, for runtime_versions pins: runs
// `binary args...` (e.g. "node --version") and returns the first non-empty
// output line, or "" when it cannot be read. Pass the same binary the
// executor runs, so the answer is about the runtime that runs the block.
// Honours the current sandbox: where process execution is not permitted it
// runs nothing and returns "" (the pin then reports "cannot be determined";
// the block could not run there anyway). Successful answers are cached for
// the process.
//
// It only STARTS a process inside a ScopedRuntimeVersionProbe; elsewhere it
// returns the cached answer or "". getRuntimeVersion() is also read by the
// per-block execution audit records, and a version probe on every block of
// every unpinned runtime would be a process launch in the hot path. Pins and
// the lockfile commands open the scope; everything else sees what they found.
std::string probeRuntimeVersion(const std::string& binary,
                                const std::vector<std::string>& args);

// Why the last probeRuntimeVersion() on this thread that STARTED a process
// returned "": it could not be started, it exited non-zero (with the first
// line of its stderr that has a letter in it), or it printed no version. ""
// when the last call answered, or started nothing (no probe scope, process
// execution not permitted). The pin check reads it to say why a version could
// not be read instead of calling the pin unsatisfiable: node 24 under a 512 MB
// child budget dies before printing its version (A145).
std::string lastRuntimeVersionProbeFailure();

class ScopedRuntimeVersionProbe {
public:
    ScopedRuntimeVersionProbe();
    ~ScopedRuntimeVersionProbe();
    ScopedRuntimeVersionProbe(const ScopedRuntimeVersionProbe&) = delete;
    ScopedRuntimeVersionProbe& operator=(const ScopedRuntimeVersionProbe&) = delete;
    static bool active();
};

// What a child's stdin is. A child the PROGRAM starts (process.run, a
// polyglot executor) inherits it: the program's own input, to hand on. The
// engine's own children -- prerequisite checks -- take the null device: they
// have no use for the run's input, and an inherited pipe let an interpreter
// named as a `command` prerequisite read and run whatever was piped to the
// program (A122). Hooks are started by fireHook(), which does the same.
enum class ChildStdin { Inherit, Null };

// Helper to execute a subprocess and capture its stdout/stderr separately
// Returns exit code, fills stdout_str and stderr_str. With ChildStdin::Null,
// a null device that cannot be opened fails the call (-1) rather than handing
// the child the run's stdin.
int execute_subprocess_with_pipes(
    const std::string& command_path,
    const std::vector<std::string>& args,
    std::string& stdout_str,
    std::string& stderr_str,
    const std::map<std::string, std::string>* env = nullptr,
    const SubprocessContainment* containment = nullptr,
    ChildStdin child_stdin = ChildStdin::Inherit
);

// Raises for a block whose program ended with a failure status, with what it
// wrote to stderr. An executor that runs a block as a program calls it: the
// status is the only sign that what the block printed is not its value
// (A348(a)). A very long stderr keeps its beginning and its end, because Go puts
// the reason first and a long trace after it, and Python puts it last. The text
// goes into the message only: codegen.run()'s stderr settings and the caps on
// what a block hands back read it there. `command`, when given, is named as not
// installed on status 127.
[[noreturn]] void throwBlockFailure(const std::string& language, int exit_code,
                                    const std::string& stderr_output,
                                    const std::string& command = "");

} // namespace runtime
} // namespace naab

