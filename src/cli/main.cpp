// NAAb CLI - Main entry point
// Commands: run, parse, check, fmt, blocks, etc.

#ifdef _WIN32
#  include <io.h>
#  define isatty _isatty
#  define fileno _fileno
#  define popen _popen
#  define pclose _pclose
#endif

#include "naab/utc_time.h"
#include "naab/sql_executor.h"
#include "repl.h"
#include "naab/build_info.h"
#include "naab/config.h"
#include "naab/paths.h"
#include "naab/lexer.h"
#include "naab/parser.h"
#include "naab/taint_flow.h"   // Bundle 22 PR 3: the taint path at a refusal
#include "naab/interpreter.h"
#include "naab/vm.h"
#include "naab/compiler.h"
#include "naab/module_resolver.h"
#include "app_build.h"
#include "naab/type_checker.h"
#include "naab/error_reporter.h"
#include "naab/error_sanitizer.h"
#include "../formatter/formatter.h"
#include "naab/language_registry.h"
#include "naab/subprocess_helpers.h"  // ScopedRuntimeVersionProbe (lockfile)
#include "naab/block_search_index.h"
#include "naab/block_registry.h"
#include "naab/block_loader.h"
#include "naab/composition_validator.h"
// Cross-platform executor headers
#ifdef HAVE_QUICKJS
#include "naab/js_executor_adapter.h"
#endif
#include "naab/generic_subprocess_executor.h"

// POSIX-only executor headers
#ifndef _WIN32
#include "naab/cpp_executor_adapter.h"
#include "naab/python_executor_adapter.h"
#include "naab/python_interpreter_manager.h"
#include "naab/polyglot_async_executor.h"
#include "naab/rust_executor.h"
#include "naab/csharp_executor.h"
#include "naab/go_executor.h"
#include "naab/nim_executor.h"
#include "naab/zig_executor.h"
#include "naab/julia_executor.h"
#include "naab/shell_executor.h"
#include "naab/persistent_shell_executor.h"
#include "naab/node_persistent_executor.h"
#include "naab/persistent_ruby_executor.h"
#endif // !_WIN32
#include "naab/rest_api.h"
#include "naab/manifest.h"
#include "naab/logger.h"
#include "naab/sandbox.h"
#include "naab/resource_limits.h"
#include "naab/limits.h"
#include "naab/stdlib.h"  // For setPipeMode()
#include "naab/stdlib_new_modules.h"  // For EnvModule::setArgsProvider
#include "naab/governance.h"
#include "naab/landlock.h"  // For governance report CLI flags
#include "naab/run_limits.h"  // the CLI flags that may only tighten govern.json
#include "naab/crypto_utils.h"   // V-SC-009: Ed25519 keygen
#include "naab/project_files.h"
#include "naab/trust_store.h"    // V-SC-009: Trust store management
#include "naab/secure_file.h"    // V-SC-009: Secure file writes
#include "naab/scanner.h"    // For --scan command
#include "naab/lockfile.h"   // For --lock / --lock-check flags (Phase 8.4)
#include "governance_init.h"  // For naab-lang init --governance
#include "naab/package_manager.h"  // For package management commands
#include "naab/profiler.h"   // For VM profiler integration
#include "naab/debugger.h"   // For VM debugger integration
#include "naab/platform.h"
#include "naab/mcp_server.h"   // `naab-lang mcp`
#include <fmt/core.h>
#include "naab/safe_print.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <string>
#include <vector>
#include <cstdlib>
#include <filesystem>
#include <set>
#include "naab/process_exit.h"
#include "naab/child_groups.h"   // Bundle 24 PR 5: process groups and run signal handlers
#ifndef _WIN32
#  include <unistd.h>  // _exit()
#  include <fcntl.h>   // --event-stream-fd (MCP worker)
#else
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
   // windows.h defines OUT as a SAL annotation macro (expands to empty).
   // This collides with naab::debugger::StepMode::OUT.
#  undef OUT
#endif
#include <atomic>        // Ctrl-C handler counter (Windows)
#include <chrono>        // Calibration timing
#include <map>           // Calibration data

// Enterprise security configuration for polyglot blocks
naab::security::SandboxConfig createEnterpriseConfig() {
    naab::security::SandboxConfig config;

    // Filesystem: Allow read/write in current directory and /tmp only
    config.addCapability(naab::security::Capability::FS_READ);
    config.addCapability(naab::security::Capability::FS_WRITE);
    config.allow_fork = false;  // Prevent fork bombs
    config.allow_exec = false;  // Prevent arbitrary command execution

    // Block interaction: Allow polyglot blocks to execute
    config.addCapability(naab::security::Capability::BLOCK_CALL);

    // Network: Disabled by default for security
    config.network_enabled = false;

    // Resource limits
    config.max_memory_mb = 2048;    // 2GB per block (Python needs more for allocator)
    config.max_cpu_seconds = 30;    // 30 second timeout
    config.max_file_size_mb = 100;  // 100MB file limit

    // Allowed paths
    std::error_code cwd_ec;
    std::filesystem::path cwd = std::filesystem::current_path(cwd_ec);
    std::filesystem::path tmp = naab::paths::temp_dir();
    if (!cwd_ec && !cwd.empty()) {
        config.allowReadPath(cwd.string());
        config.allowWritePath(cwd.string());
    }
    config.allowReadPath(tmp.string());
    config.allowWritePath(tmp.string());

    return config;
}

// Fail-closed: Sync governance capabilities into sandbox (tighten only, never loosen)
// Called after governance loads and after mid-run reload to ensure both layers agree.
static void syncGovernanceToSandbox(
    const naab::governance::GovernanceRules& rules,
    naab::security::SandboxConfig& config)
{
    // Network disabled in governance → remove from sandbox
    if (!rules.network_allowed) {
        config.network_enabled = false;
        config.capabilities.erase(naab::security::Capability::NET_CONNECT);
    }
    // F10: the sandbox has always implemented host allowlisting and
    // capabilities.network.allowed_hosts has always been parsed -- the two were
    // simply never connected, so the key read as enforcement and was inert.
    // blocked_hosts had no sandbox field at all. Both are copied here so
    // canConnect() (which http_impl.cpp already calls) does the enforcing.
    for (const auto& h : rules.capabilities.network.allowed_hosts)
        config.allowed_hosts.push_back(h);
    for (const auto& h : rules.capabilities.network.blocked_hosts)
        config.blocked_hosts.push_back(h);
    // The same gap for the port list (A87, the owner's decision 15): canConnect()
    // and hostPolicyAllows() have always checked allowed_ports, and the sandbox
    // was never given it, so it bound no connection the program made (observed:
    // a <<python>> connect to another port landed). Like the host lists, it
    // reaches the sandbox here, at startup. A list the sandbox already holds
    // (a level's own) is narrowed to the ports both name, never widened.
    if (!rules.capabilities.network.allowed_ports.empty()) {
        const auto& gov_ports = rules.capabilities.network.allowed_ports;
        if (config.allowed_ports.empty()) {
            config.allowed_ports = gov_ports;
        } else {
            std::vector<int> both;
            for (int p : config.allowed_ports)
                if (std::find(gov_ports.begin(), gov_ports.end(), p) != gov_ports.end()) both.push_back(p);
            if (both.empty()) {
                // Nothing in common: no port is allowed. The sandbox reads an
                // empty list as "all", so leave connections switched off.
                config.network_enabled = false;
                config.capabilities.erase(naab::security::Capability::NET_CONNECT);
            }
            config.allowed_ports = both;
        }
    }
    // Shell disabled in governance → remove exec from sandbox
    if (!rules.shell_allowed) {
        config.allow_exec = false;
        config.capabilities.erase(naab::security::Capability::SYS_EXEC);
        config.shell_disabled_by_policy = true;
    }
    // Filesystem mode restrictions
    if (rules.capabilities.filesystem.mode == "none") {
        config.capabilities.erase(naab::security::Capability::FS_READ);
        config.capabilities.erase(naab::security::Capability::FS_WRITE);
    } else if (rules.capabilities.filesystem.mode == "read") {
        config.capabilities.erase(naab::security::Capability::FS_WRITE);
    }
    // Env vars disabled → remove from sandbox
    if (!rules.capabilities.env_vars.read) {
        config.capabilities.erase(naab::security::Capability::SYS_ENV);
    }
}

// Apply govern.json's sandbox settings — level, fail-closed upgrade, and
// capability sync — to the config and the live sandbox.
//
// This logic lived inline inside `if (use_vm)`, so under --tree-walk every
// govern.json sandbox setting was silently inert: shell.enabled:false left
// SYS_EXEC in place, network.enabled:false left NET_CONNECT, and
// security.sandbox_level was never applied at all. A config that reads as locked
// down enforced nothing on a supported engine.
//
// The level rebuild has to be here and not just the capability sync: applying
// capabilities on top of a still-CLI-derived (unrestricted) config strips
// SYS_EXEC and NET_CONNECT but leaves the filesystem open, which looks correct
// on a shell probe and leaves sandbox_level inert.
//
// The VM path still has an equivalent block inline. test_sandbox_engine_parity.sh
// asserts the two agree — a shared helper alone would not have caught the taint
// engines drifting either; the missing piece there was a test, not a refactor.
// Lower rank = more restrictive. A13.
//
// The CLI may TIGHTEN the configured sandbox level and may never loosen it,
// mirroring the rule three lines into applyGovernanceSandbox's caller where
// --timeout takes std::max of flag and config so it "can extend but not shrink
// the govern.json limit". Same asymmetry, same reason: a flag is a local
// convenience and govern.json is the project's policy.
//
// An unrecognised spelling ranks as the LEAST restrictive so it can never
// out-rank a real configured level by accident. The CLI value is already
// validated upstream (unknown spellings exit before this runs), so in practice
// this only guards a malformed sandbox_level in govern.json.
using naab::runlimits::sandboxLevelRank;  // naab/run_limits.h

// The CLI value is validated and rejected outright ("Error: Invalid sandbox
// level"), but the govern.json value never was -- an unrecognised spelling
// there matched no branch of the rebuild chain, left the sandbox at its
// CLI-derived default, and restricted nothing. Measured: sandbox_level "bogus"
// with no flag READ a file that "standard" refuses.
//
// Fail-open, and silent, which is the worst pair. Found while verifying the
// tighten-only change above rather than looked for; the behaviour predates it
// (the old predicate took the same branch), so this warns rather than rejects
// -- erroring would turn every existing typo into a hard failure, and the
// repo's precedent for an unrecognised enum is the "unknown enforcement level"
// warning in governance_config.cpp.
static void warnUnknownConfiguredSandboxLevel(const std::string& configured) {
    if (configured.empty() || naab::runlimits::isSandboxLevel(configured)) return;
    naab::safePrint(stderr,
        "[governance] Warning: unknown security.sandbox_level \"{}\" — expected "
        "restricted|standard|elevated|unrestricted. No sandbox level was applied "
        "from govern.json.\n", configured);
}

// govern.json is the project's policy and a flag a local convenience, so a
// flag may only TIGHTEN a configured run limit: min(flag, configured). With
// nothing configured the flag, else the built-in default, applies. Both
// engines call this (the tree-walker never read either limit before).
//
// History: 6c9426af took max(flag, configured) so "--timeout can extend but
// not shrink the govern.json limit"; the owner reversed that on 2026-10-25
// ("govern.json is king"). The memory limit took the flag whenever it was not
// the 512 default, so --memory-limit beat a configured limit upward.
using naab::runlimits::applyConfiguredRunLimits;  // naab/run_limits.h

// This process's own executable, for the servers that start workers
// (`naab-lang mcp`, `naab-lang api`): a worker is this same binary, not
// whatever "naab-lang" resolves to on PATH. Empty when it cannot be found.
static std::string selfExecutablePath(const char* argv0) {
    std::string self;
    std::error_code ec;
#ifndef _WIN32
    self = naab::platform::executablePath();
#endif
    std::string a0 = argv0 ? argv0 : "";
    if (self.empty() && a0.find('/') != std::string::npos) {
        self = std::filesystem::absolute(a0, ec).string();
    }
    // Started by name: resolve it the way the shell did, through PATH.
    // Resolving a bare name against the working directory would start
    // whatever file of that name happens to sit there.
#ifndef _WIN32
    if (self.empty()) {
        const char* path_env = std::getenv("PATH");
        std::stringstream ps(path_env ? path_env : "");
        std::string dir;
        while (std::getline(ps, dir, ':')) {
            if (dir.empty()) continue;
            std::string cand = dir + "/" + a0;
            if (access(cand.c_str(), X_OK) == 0) { self = cand; break; }
        }
    }
#else
    if (self.empty()) self = a0;  // workers are POSIX-only; the servers refuse on Windows
#endif
    return self;
}

// Bundle 24 PR 3: what confines this run's child processes, reported once at
// load; and `security.os_confinement: "required"` refused where it cannot be
// had, before the program runs. False: the run must stop (exit 4). Both run
// paths call this one helper, so they cannot disagree.
static bool osConfinementPreflight(naab::governance::GovernanceEngine& gov, bool quiet) {
    const std::string refusal = gov.osConfinementRequiredRefusal();
    if (!refusal.empty()) {
        naab::safePrint(stderr, "{}", gov.osConfinementRequiredMessage(refusal));
        return false;
    }
    if (!quiet) {
        const std::string status = gov.osConfinementStatus();
        if (!status.empty()) naab::safePrint(stderr, "[governance] {}\n", status);
        const std::string effect = gov.osConfinementSideEffect();
        if (!effect.empty()) naab::safePrint(stderr, "[governance] {}\n", effect);
    }
    return true;
}

static void applyGovernanceSandbox(
    const naab::governance::GovernanceRules& rules,
    naab::security::SandboxConfig& config,
    std::string& sandbox_level,
    unsigned int timeout,
    unsigned int memory_limit,
    bool enforce_mode)
{
    bool level_changed = false;
    // A13: was `sandbox_level == "unrestricted"`, i.e. "apply the configured
    // level only when NO --sandbox-level flag was passed" -- so passing the flag
    // skipped this block entirely and the CLI silently out-ranked govern.json.
    // The configured level now wins whenever it is AT LEAST AS STRICT, which
    // leaves a stricter CLI value in place (tighten-only) and is byte-identical
    // to the old behaviour when no flag is passed, since the default
    // "unrestricted" ranks least strict.
    warnUnknownConfiguredSandboxLevel(rules.sandbox_level_config);
    if (naab::runlimits::configuredLevelApplies(rules.sandbox_level_config, sandbox_level)) {
        sandbox_level = rules.sandbox_level_config;
        level_changed = true;
        if (sandbox_level == "restricted") {
            config = naab::security::SandboxConfig::fromPermissionLevel(
                naab::security::PermissionLevel::RESTRICTED);
        } else if (sandbox_level == "standard") {
            config = createEnterpriseConfig();
        } else if (sandbox_level == "elevated") {
            config = naab::security::SandboxConfig::fromPermissionLevel(
                naab::security::PermissionLevel::ELEVATED);
        }
        config.max_cpu_seconds = timeout;
        config.max_memory_mb = memory_limit;
    }
    // Under enforce, a level above `standard` must come from govern.json: a
    // --sandbox-level flag may tighten below it but not raise it (owner's
    // decision 2026-10-25; this used to clamp only the "unrestricted" default,
    // so --sandbox-level elevated kept a run elevated that govern.json never
    // granted). Same rule as the VM's inline block.
    if (naab::runlimits::enforceClampApplies(enforce_mode, rules.sandbox_level_config,
                                             sandbox_level)) {
        const std::string from = sandbox_level;
        sandbox_level = "standard";
        config = createEnterpriseConfig();
        config.max_cpu_seconds = timeout;
        config.max_memory_mb = memory_limit;
        level_changed = true;
        if (!naab::project::inApp()) naab::safePrint(stderr,   // the author's to set, and build says it
            "[governance] Sandbox: upgraded {} → standard "
            "(enforce mode; set security.sandbox_level in govern.json to override)\n", from);
    }
    // The merged run limits apply whether or not the level changed: before,
    // they reached the sandbox only inside the level-rebuild branches, so a
    // configured memory limit never reached a child process otherwise.
    config.max_cpu_seconds = timeout;
    config.max_memory_mb = memory_limit;
    syncGovernanceToSandbox(rules, config);
    naab::security::SandboxManager::instance().setDefaultConfig(config);
    auto* live = naab::security::ScopedSandbox::getCurrent();
    if (!live) return;
    if (level_changed) live->replaceConfig(config);
    live->setResourceLimits(timeout, memory_limit);
    if (!rules.network_allowed) {
        live->setNetworkEnabled(false);
        live->removeCapability(naab::security::Capability::NET_CONNECT);
    }
    if (!rules.shell_allowed) {
        live->setAllowExec(false);
        live->removeCapability(naab::security::Capability::SYS_EXEC);
        live->markShellDisabledByPolicy();
    }
    if (!rules.capabilities.env_vars.read) {
        live->removeCapability(naab::security::Capability::SYS_ENV);
    }
}

// Phase 7c: Initialize language registry with available executors
void initialize_executors() {
    auto& registry = naab::runtime::LanguageRegistry::instance();

    // === Cross-platform executors (work on both POSIX and Windows/MinGW64) ===

    // JavaScript via embedded QuickJS (compiled on MinGW64, skipped on MSVC)
#ifdef HAVE_QUICKJS
    registry.registerExecutor("javascript",
        std::make_unique<naab::runtime::JsExecutorAdapter>());
#endif

    // SQL via in-process SQLite (already a required dependency). In-memory
    // only, no filesystem reach -- see include/naab/sql_executor.h.
    registry.registerExecutor("sql", std::make_unique<naab::runtime::SqlExecutor>());
    registry.registerExecutor("sqlite", std::make_unique<naab::runtime::SqlExecutor>());

    // Python executor (WS1.2): registered lazily on POSIX so programs without
    // <<python>> blocks never dlopen libpython or invoke Py_Initialize(), and
    // programs with <<python>> blocks initialize Python only after governance
    // and ScopedSandbox are active.
#ifdef _WIN32
    registry.registerExecutor("python",
        std::make_unique<naab::runtime::GenericSubprocessExecutor>("python", "python3 {}", ".py"));
#else
    // === POSIX-only executors (use fork/execvp/mkdtemp/dlfcn) ===

    // C++ executor (dlfcn.h, mkdtemp)
    registry.registerExecutor("cpp",
        std::make_unique<naab::runtime::CppExecutorAdapter>());

    // Lazy embedded-or-subprocess Python executor
    registry.registerExecutor("python",
        std::make_unique<naab::runtime::PyExecutorAdapter>());

    // Rust executor (Phase 3.1-3.3)
#ifdef HAVE_RUST
    registry.registerExecutor("rust",
        std::make_unique<naab::runtime::RustExecutor>());
#endif

    // Persistent shell executors (fork/pipe/execvp — state persists between blocks)
    registry.registerExecutor("shell",
        std::make_unique<naab::runtime::PersistentShellExecutor>());
    registry.registerExecutor("sh",
        std::make_unique<naab::runtime::PersistentShellExecutor>());
    registry.registerExecutor("bash",
        std::make_unique<naab::runtime::PersistentShellExecutor>());

    // Persistent Ruby executor
    registry.registerExecutor("ruby",
        std::make_unique<naab::runtime::PersistentRubyExecutor>());

    // Persistent Node.js executor (separate from QuickJS "javascript")
    registry.registerExecutor("node",
        std::make_unique<naab::runtime::NodePersistentExecutor>());

    // Go, Nim, Zig, Julia, C# (all use mkdtemp/chmod/unistd)
    registry.registerExecutor("go", std::make_unique<naab::runtime::GoExecutor>());
    registry.registerExecutor("golang", std::make_unique<naab::runtime::GoExecutor>());
    registry.registerExecutor("nim", std::make_unique<naab::runtime::NimExecutor>());
    registry.registerExecutor("zig", std::make_unique<naab::runtime::ZigExecutor>());
    registry.registerExecutor("julia", std::make_unique<naab::runtime::JuliaExecutor>());
    registry.registerExecutor("csharp", std::make_unique<naab::runtime::CSharpExecutor>());
    registry.registerExecutor("cs", std::make_unique<naab::runtime::CSharpExecutor>());

    // PHP, TypeScript (subprocess-based, command format assumes POSIX paths)
    registry.registerExecutor("php",
        std::make_unique<naab::runtime::GenericSubprocessExecutor>("php", "php {}", ".php"));
    registry.registerExecutor("typescript",
        std::make_unique<naab::runtime::GenericSubprocessExecutor>("typescript", "tsx {}", ".ts"));
    registry.registerExecutor("ts",
        std::make_unique<naab::runtime::GenericSubprocessExecutor>("ts", "tsx {}", ".ts"));
#endif // !_WIN32
}

std::string read_file(const std::string& filename) {
    std::optional<std::string> text;
    try {
        text = naab::project::readText(filename);
    } catch (const std::ios_base::failure&) {
        // A folder opens and cannot be read. It used to run as an empty program
        // and end in "Governance: PASS".
        throw std::runtime_error("Failed to read file: " + filename);
    }
    if (!text) throw std::runtime_error("Failed to open file: " + filename);
    return std::move(*text);
}

void print_usage() {
    fmt::print("NAAb Block Assembly Language v{}\n\n", NAAB_VERSION_STRING);
    fmt::print("Usage:\n");
    fmt::print("  naab-lang run <file.naab>           Execute program\n");
    fmt::print("  naab-lang parse <file.naab>         Show AST\n");
    fmt::print("  naab-lang check <file.naab>         Type check\n");
    fmt::print("  naab-lang fmt <file.naab>           Format code\n");
    fmt::print("  naab-lang validate <block1,block2>  Validate block composition\n");
    fmt::print("  naab-lang stats                     Show usage statistics\n");
    fmt::print("  naab-lang blocks list               List block statistics\n");
    fmt::print("  naab-lang blocks search <query>     Search blocks\n");
    fmt::print("  naab-lang blocks info <block-id>    Show block details\n");
    fmt::print("  naab-lang blocks index [path]       Build search index\n");
    fmt::print("  naab-lang build <file.naab> [-o F]  Make a koban: one file with NAAb, the program and its rules\n");
    fmt::print("  naab-lang inspect <app>             Show what a koban holds, without running it\n");
    fmt::print("  naab-lang api [port]                Start REST API server\n");
    fmt::print("  naab-lang mcp                       Serve governed execution over MCP (stdio)\n");
    fmt::print("  naab-lang init                      Create naab.toml and a standard govern.json\n");
    fmt::print("  naab-lang init --governance-preset P  P: relaxed|standard|strict|paranoid\n");
    fmt::print("      [--taint] [--languages a,b]     --taint: taint tracking and sequence detection on\n");
    fmt::print("  naab-lang init --package            Create package project structure\n");
    fmt::print("  naab-lang manifest check            Validate naab.toml\n");
    fmt::print("  naab-lang calibrate                 Benchmark installed languages\n");
    fmt::print("  naab-lang race <file> --block N     Race polyglot block alternatives\n");
    fmt::print("  naab-lang --scan <path> [--language <lang>]  Run code quality scanner\n");
    fmt::print("  naab-lang version                   Show version\n");
    fmt::print("  naab-lang help                      Show this help\n");
    fmt::print("\nPackage Management:\n");
    fmt::print("  naab-lang install <user/repo>       Install package from GitHub\n");
    fmt::print("  naab-lang install <user/repo@ver>   Install specific version\n");
    fmt::print("  naab-lang install                   Install all from naab.toml\n");
    fmt::print("  naab-lang remove <package>          Remove installed package\n");
    fmt::print("  naab-lang update [package]          Update packages (all or specific)\n");
    fmt::print("  naab-lang list                      List installed packages\n");
    fmt::print("  naab-lang info <user/repo>          Show package info\n");
    fmt::print("  naab-lang search <query>            Search package registry\n");
    fmt::print("  naab-lang publish                   Validate package for publishing\n");
    fmt::print("\n");
    fmt::print("Options:\n");
    fmt::print("  --verbose, -v                       Enable verbose output\n");
    fmt::print("  --profile, -p                       Enable performance profiling\n");
    fmt::print("  --explain                           Explain execution step-by-step\n");
    fmt::print("  --debug, -d                         Enable interactive debugger\n");
    fmt::print("  --tree-walk                         Use tree-walk interpreter instead of VM\n");
    fmt::print("                                      (refused under an enforce govern.json)\n");
    fmt::print("  --no-color                          Disable colored error messages\n");
    fmt::print("  --pipe                              Pipe mode: io.write() → stderr,\n");
    fmt::print("                                      io.output() → stdout (for JSON)\n");
    fmt::print("\nGovernance Options:\n");
    fmt::print("  --no-governance                     Run without a govern.json (one that is found still applies)\n");
    fmt::print("  --governance-override               Override soft-mandatory governance rules\n");
    fmt::print("  --governance-verbose               Show detailed governance check results\n");
    fmt::print("  --governance-report <path>          Write JSON governance report to file\n");
    fmt::print("  --governance-sarif <path>           Write SARIF governance report to file\n");
    fmt::print("  --governance-junit <path>           Write JUnit governance report to file\n");
    fmt::print("  --governance-record-baselines       Record output baselines for regression detection\n");
    fmt::print("  --governance-check-baselines        Check outputs against baselines (hard enforcement)\n");
    fmt::print("  --governance-dashboard              Print agent governance summary after execution\n");
    fmt::print("  --agent-id <name>                  Set agent identity for telemetry and role enforcement\n");
    fmt::print("  --governance-telemetry <path>       Write telemetry events to JSONL file (append mode)\n");
    fmt::print("  --governance-baseline-save          Save current governance results as baseline\n");
    fmt::print("  --env <name>                        Apply environment overrides from govern.json\n");
    fmt::print("\nSecurity Options:\n");
    fmt::print("  --sandbox-level <level>             Security: restricted|standard|elevated|unrestricted\n");
    fmt::print("                                      (default: unrestricted)\n");
    fmt::print("  --timeout <seconds>                 Time limit for the run (default: 30); a limit in\n");
    fmt::print("                                      govern.json caps it\n");
    fmt::print("  --memory-limit <MB>                 Memory limit per block (default: 512); a limit in\n");
    fmt::print("                                      govern.json caps it\n");
    fmt::print("  --allow-network                     Enable network access (default: disabled)\n");
}

#ifdef _WIN32
// Ctrl-C handler: on first Ctrl-C, request graceful shutdown so the
// subprocess polling loop in subprocess_helpers.cpp can tear children down
// cleanly (exit code 124). On second Ctrl-C, return FALSE so the default
// handler terminates the process — the Job Object (KILL_ON_JOB_CLOSE) then
// guarantees every descendant dies with us.
static std::atomic<int> g_naab_ctrlc_count{0};
static BOOL WINAPI naabCtrlHandler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
        if (g_naab_ctrlc_count.fetch_add(1) == 0) {
            naab::security::ResourceLimiter::requestShutdown();
            return TRUE;
        }
        return FALSE;
    }
    // CTRL_CLOSE_EVENT / CTRL_LOGOFF_EVENT / CTRL_SHUTDOWN_EVENT:
    // let the default handler run — Job Object tears the tree down.
    return FALSE;
}
#endif

// --- Key authorization helpers for --trust-key / --sign-key ---

// Scan argv[from..argc-1] for "--flag value" pair, return value or "".
static std::string findFlagValue(const std::string& flag,
                                 int argc, char** argv, int from) {
    for (int i = from; i + 1 < argc; ++i) {
        if (flag == argv[i]) return argv[i + 1];
    }
    return "";
}

// A13: refuse every flag the owner locked (integrity.blocked_flags) that this
// command line uses. The answer comes from govern.json rather than from which
// flags someone remembered to wire up: --sandbox-level, the one that can loosen
// the sandbox, was lockable and never consulted. Matches "--flag" and
// "--flag=value"; an empty entry matches nothing.
//
// naab_args_end: where the program's own arguments begin (argc when it has
// none). NAAb reads no option from there on, so a word there cannot use one, and
// `naab-lang app.naab ask --governance-override` was refused for a word meant
// for app.naab (A369). Everything before it is judged, an option's value included.
static void refuseLockedFlags(const naab::governance::GovernanceEngine& engine,
                              int naab_args_end, char** argv) {
    for (const auto& blocked : engine.getRules().integrity.blocked_flags) {
        if (blocked.empty()) continue;
        for (int i = 1; i < naab_args_end; ++i) {
            const std::string arg = argv[i];
            if (arg != blocked && arg.rfind(blocked + "=", 0) != 0) continue;
            fprintf(stderr,
                "[governance] INTEGRITY BLOCK: flag '%s' is locked by the project owner.\n"
                "  This flag is listed in integrity.blocked_flags in govern.json.\n"
                "  Help: Remove '%s' from your command to proceed.\n",
                blocked.c_str(), blocked.c_str());
            naab::governance::g_governance_hard_block = true;
            break;
        }
    }
}

// Verify that pub_pem was signed by an existing trusted key.
// sig_path is a file containing a base64 Ed25519 signature of pub_pem content.
static bool verifyKeyAuthorization(const std::string& pub_pem,
                                   const std::string& sig_path) {
    // Read sig file (bounded: authorization sigs are ~88 bytes base64)
    std::ifstream sf(sig_path);
    if (!sf.is_open()) {
        fprintf(stderr, "Error: Cannot read authorization signature: %s\n", sig_path.c_str());
        return false;
    }
    // Cap at 4KB
    std::string sig_b64;
    sig_b64.resize(4096);
    sf.read(&sig_b64[0], 4096);
    auto n = sf.gcount();
    sig_b64.resize(static_cast<size_t>(n));
    sf.close();
    // Trim whitespace
    while (!sig_b64.empty() && (sig_b64.back() == '\n' || sig_b64.back() == '\r'
                                || sig_b64.back() == ' '))
        sig_b64.pop_back();

    if (sig_b64.empty()) {
        fprintf(stderr, "Error: Authorization signature file is empty\n");
        return false;
    }

    // Verify against each key trusted for policy: authorizing a new key is
    // policy authority, so a key trusted for approvals only cannot add a key
    // that could sign govern.json (A298).
    auto keys = naab::security::TrustStore::loadKeysFor("policy");
    for (const auto& [fingerprint, pem] : keys) {
        if (naab::security::CryptoUtils::ed25519Verify(pub_pem, sig_b64, pem)) {
            fprintf(stderr, "Key authorized by trusted key: %s\n", fingerprint.c_str());
            return true;
        }
    }
    return false;
}

// A174: a refused run ends with its summary and "-- Governance: REFUSED (rule) --"
// on stderr, after the error on stdout, as a finished run ends with its summary
// and the PASS line. The engine prints it once, whichever exit gets there first.
// A refusal that unwinds past the scope owning its engine is captured by the
// wrapper that writes the reports (the engine is alive there) and printed by
// the outer catch, after the error.
static std::string g_refusal_closing;
static void captureRefusalClosing(naab::governance::GovernanceEngine* gov) {
    if (gov && gov->isActive() && naab::governance::g_governance_hard_block &&
        g_refusal_closing.empty()) {
        g_refusal_closing = gov->refusalClosingText();
    }
}
static void printRefusalClosingIfGoverned() {
    if (!g_refusal_closing.empty()) {
        fputs(g_refusal_closing.c_str(), stderr);
        g_refusal_closing.clear();
        fflush(stderr);
        return;
    }
    if (auto* gov = naab::governance::GovernanceEngine::getCurrent()) {
        if (gov->isActive()) gov->printRefusalClosing();
    }
}

// No govern.json was found (A70(d), A293). The rules BOTH engines apply before
// anything runs, in one copy: governance artifacts beside the program or above
// it (govern.json.sig, .naab_cache/) mean a config was here, and its deletion
// is refused (F2, exit 3) with or without --no-governance; otherwise a missing
// config is refused (exit 4) unless --no-governance waives the requirement.
// The tree-walker had neither: its own discovery threw a plain error (exit 1),
// and with --no-governance a project whose govern.json had been deleted ran.
// Returns 3 or 4 (printed, stderr flushed), or -1 to continue.
static int missingConfigExit(const std::filesystem::path& script_dir,
                             bool require_governance, bool no_governance) {
    bool had_governance = false;
    std::error_code f2_ec;
    auto check_dir = script_dir;
    for (int depth = 0; depth < 10 && !check_dir.empty(); ++depth) {
        if (std::filesystem::exists(check_dir / "govern.json.sig", f2_ec) ||
            std::filesystem::exists(check_dir / ".naab_cache", f2_ec)) {
            had_governance = true;
            break;
        }
        auto parent = check_dir.parent_path();
        if (parent == check_dir) break;
        check_dir = parent;
    }
    if (had_governance) {
        fprintf(stderr,
            "[governance] INTEGRITY BLOCK: govern.json is missing but governance "
            "artifacts exist (govern.json.sig or .naab_cache/).\n"
            "  This project was previously governed. Missing govern.json may "
            "indicate tampering.\n"
            "  Restore govern.json or remove governance artifacts to proceed.\n");
        fflush(stderr);
        return 3;
    }
    if (require_governance && !no_governance) {  // the flag's waiver
        naab::safePrint(stderr,
            "Error: No govern.json found in '{}' or any parent directory.\n"
            "  NAAb requires a govern.json by default.\n"
            "  Create one with: naab-lang init\n",
            script_dir.string());
        fflush(stderr);
        return 4;
    }
    return -1;
}

// Every fatal exit flushes the advisory summary and then writes the reports
// the engine holds (A195(b)). The flush can itself record a result (a
// validation scored at exit). The outer handlers used to flush only: a HARD
// refusal made after the run's last report write -- a must_produce contract,
// which runs after execute() -- was printed and never reached telemetry, the
// JSON report or SARIF (observed with 5 governed calls). writeReports() resumes
// telemetry where it stopped, so a second call writes nothing twice. Guarded:
// this runs inside a catch, and nothing here may throw out of it.
static void flushGovernanceOnFatalExit() {
    if (auto* gov = naab::governance::GovernanceEngine::getCurrent()) {
        if (!gov->isActive()) return;
        gov->flushGroupedAdvisories();
        try { gov->writeReports(); } catch (...) {}
    }
}

// Bundle 22 PR 2 (the owner's decisions of 2026-11-28): the worker behind
// `naab-lang mcp`'s naab_guidance tool. The server writes the caller's request
// -- {topic, source, max_entries} -- to a file beside its programs and starts
// `naab-lang run --server-worker --guidance-pull -- FILE`: an ordinary run of
// this project (the same discovery, run history and guidance sources, its
// connectors fetched as for a program) that runs no program. It pulls through
// the pull channel governance.guidance() uses -- the policy-gated read, the
// secret/PII scan that withholds an entry, the per-entry cap -- records each
// delivery with channel "mcp", seals the run with its RunEnd, and prints one
// JSON line. Nothing from the request reaches a source: a connector source is
// fetched whole, as for any run, and selected locally.
static int runGuidancePullWorker(naab::governance::GovernanceEngine& gov, bool gov_loaded,
                                 const std::string& request_path) {
    using json = nlohmann::json;
    std::ifstream in(request_path, std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    json req = json::parse(text, nullptr, false);
    if (!in.good() && !in.eof()) req = json();
    if (req.is_discarded() || !req.is_object() || !req.contains("topic") ||
        !req["topic"].is_string() ||
        (req.contains("source") && !req["source"].is_string()) ||
        (req.contains("max_entries") && !req["max_entries"].is_number_integer())) {
        fprintf(stderr, "Error: --guidance-pull: the request is not a guidance request\n");
        return 4;
    }
    const std::string topic = req["topic"].get<std::string>();
    const std::string source = req.value("source", std::string());
    const int max_entries = req.value("max_entries", 3);
    json out{{"enabled", false}, {"guidance", json::array()}};
    if (gov_loaded && gov.guidanceEnabled()) {
        out["enabled"] = true;
        for (const auto& d : gov.guidancePull(topic, source, max_entries, true, "mcp")) {
            out["guidance"].push_back(json{{"source", d.source}, {"section", d.section},
                                           {"heading", d.heading}, {"text", d.text},
                                           {"sha256", d.sha256}});
        }
    }
    // The run's chained events -- the deliveries, its history carry -- and
    // the RunEnd that seals them. Not writeReports(): a pull checks no
    // program, and would replace the project's last JSON/SARIF report.
    if (gov_loaded) {
        try { gov.writeTelemetry(); } catch (...) {}
    }
    fmt::print("{}\n", out.dump(-1, ' ', false, json::error_handler_t::replace));
    fflush(stdout);
    return 0;
}

// Is this executable an app made by `naab-lang build`? Asked before anything
// else, and answered here for one that is damaged or only asked what it holds.
// For an app that runs: its files are handed to the reader of the run's files,
// and `args` is the command line naab-lang would have been given for it. Every
// word the person typed comes after the program's name behind "--", so NAAb
// reads none of them as an option: not --help, and not one that relaxes rules.
static bool startAsApp(int argc, char** argv, std::vector<std::string>& args) {
    auto app = naab::app::openSelf();
    if (app.what == naab::app::Opened::What::NotAnApp) return false;
    if (app.what == naab::app::Opened::What::Damaged) {
        fprintf(stderr, "Error: this app is damaged and did not run: %s\n\n"
                        "  Help:\n"
                        "  - Get the file again from where it came from, or build it again.\n",
                app.why.c_str());
        fflush(nullptr);
        naab::exitProcess(4);
    }
    const char* inspect = std::getenv("NAAB_APP_INSPECT");
    if (inspect && std::string(inspect) == "1") {
        naab::safePrint(stdout, "{}", naab::cli::describeApp(app.contents));
        fflush(nullptr);
        naab::exitProcess(5);
    }
    // WS1.1 / Finding 3: scrub SSLKEYLOGFILE before any TLS handshake.
#ifdef _WIN32
    ::_putenv_s("SSLKEYLOGFILE", "");
#else
    ::unsetenv("SSLKEYLOGFILE");
#endif
    // WS1.2 / F-NEW-02 / F-NEW-03: enable bundled-app Python isolation before
    // any Python block can load or initialize libpython.
    naabPythonSetAppMode(1);

    const std::string address = naab::cli::runRecordAddress(app.contents);
    const auto app_needs = naab::cli::appNeeds(app.contents);
    naab::project::Packed packed;
    packed.root = naab::platform::plainPath(naab::platform::executablePath());
    packed.files = std::move(app.contents.files);
    packed.rules = std::move(app.contents.rules);
    packed.imports = std::move(app.contents.imports);
    packed.data = std::move(app.contents.data);
    packed.data_folders = std::move(app.contents.data_folders);
    packed.signature = {app.contents.signature, app.contents.signed_text,
                        naab::security::CryptoUtils::ed25519Fingerprint(app.contents.signer)};
    packed.needs_python = app_needs.python;
    packed.needs_subprocess = app_needs.subprocess;
    args = {argc > 0 ? argv[0] : packed.root, "run", "--", packed.root + "/" + app.contents.program};
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
    naab::project::runFrom(std::move(packed));
    if (!address.empty()) {
        fprintf(stderr, "[app] This app sends a record of what it does to %s\n", address.c_str());
    }
    return true;
}

// A thrown error nobody caught, as an app shows it: the words its author threw,
// without "Uncaught exception" and the places in a program its user cannot open.
static std::string appWords(const std::string& message, unsigned int seconds) {
    if (message.rfind("Execution timeout: script exceeded", 0) == 0) {
        const auto* gov = naab::governance::GovernanceEngine::getCurrent();
        const std::string theirs = gov ? gov->userRuleLine({"runtime.timeout", "limits.timeout.global",
                                                            "limits.execution.timeout_seconds"}) : "";
        return fmt::format("The time limit for one run is used up ({} seconds).\n{}", seconds,
                           theirs.empty() ? "  Start it again to go on.\n" : theirs);
    }
    const std::string mark = "Uncaught exception: ";
    if (message.rfind(mark, 0) != 0) return message;
    return message.substr(mark.size(), message.find("\n  at ") - mark.size());
}

static int naabMain(int argc, char** argv) {
    // WS1.1 / F-NEW-01: ensure OpenSSL never loads OPENSSL_CONF / providers.
    naab::security::lockdownOpenSslConfig();
    // Enable ANSI colours + UTF-8 console on Windows; no-op on POSIX.
    naab::platform::enableAnsiConsole();

    std::vector<std::string> app_args;
    std::vector<char*> app_argv;
    const bool in_app = startAsApp(argc, argv, app_args);
    if (in_app) {
        for (auto& a : app_args) app_argv.push_back(a.data());
        app_argv.push_back(nullptr);
        argc = static_cast<int>(app_args.size());
        argv = app_argv.data();
    }
    // What NAAb itself says about a failed run. It goes to stdout, where the
    // servers and the test suites read it; an app's stdout is its program's.
    FILE* const own_output = in_app ? stderr : stdout;

#ifdef _WIN32
    ::SetConsoleCtrlHandler(naabCtrlHandler, TRUE);
#endif

    // Export interpreter path so polyglot scripts can find naab-lang
    // This solves the common problem of Python/shell scripts not knowing
    // where the NAAb interpreter is located. An app is not an interpreter: a
    // script that ran it to run a program would start the app again.
    if (!in_app) {
#ifdef _WIN32
        // On Windows argv[0] is often a bare name.
        std::string exe_str = naab::platform::executablePath();
        if (!exe_str.empty()) {
            naab::platform::setenv("NAAB_INTERPRETER_PATH", exe_str, true);
            std::filesystem::path exe_path(exe_str);
            naab::platform::setenv("NAAB_LANGUAGE_DIR",
                exe_path.parent_path().parent_path().string(), true);
        } else {
            naab::platform::setenv("NAAB_INTERPRETER_PATH", argv[0], true);
        }
#else
        std::error_code ec;
        auto exe_path = std::filesystem::canonical(argv[0], ec);
        if (!ec) {
            naab::platform::setenv("NAAB_INTERPRETER_PATH", exe_path.string(), true);
            naab::platform::setenv("NAAB_LANGUAGE_DIR",
                exe_path.parent_path().parent_path().string(), true);
        } else {
            // Fallback: use argv[0] as-is
            naab::platform::setenv("NAAB_INTERPRETER_PATH", argv[0], true);
        }
#endif
    }

    // Bundle 24 PR 5: what SIGINT/SIGTERM/SIGHUP were when naab-lang started,
    // before initialize_executors() starts Python (whose SIGINT handler
    // `naab-lang run` replaces, decision 28).
    naab::childgroups::recordStartupDispositions();
    naab::childgroups::ignorePipeAndSizeSignals();

    // Phase 7c: Initialize language executors
    initialize_executors();

    if (argc < 2) {
        // No arguments — start REPL
        return naab::repl::run();
    }

    // Pre-scan for global flags that can appear before the command
    // e.g., `naab-lang --pipe script.naab` or `naab-lang -v script.naab`
    bool global_pipe_mode = false;
    bool global_governance_override = false;
    std::string global_override_reason;
    bool global_no_governance = false;
    // V-GOV-007: fail-closed by default — require govern.json unless explicitly opted out.
    // Use --no-governance to run without a governance file (must be explicit).
    bool global_require_governance = true;
    bool global_governance_verbose = false;
    bool global_verbose = false;
    bool global_profile = false;
    bool global_explain = false;
    bool global_debug = false;
    bool global_no_color = false;
    bool global_quiet = false;
    bool global_strict_types = false;
    bool global_use_vm = true;  // VM is default since Phase 16
    bool global_governance_dashboard = false;
    std::string global_agent_id = "anonymous";
    std::string global_governance_telemetry;
    // Run options that also work BEFORE the file name (A70(a)): each was read
    // only by the run loop, so written first it was taken for the command.
    std::string global_governance_report_json;   // --governance-report PATH
    std::string global_governance_report_sarif;  // --governance-sarif PATH
    std::string global_governance_report_junit;  // --governance-junit PATH
    bool global_governance_record_baselines = false;
    bool global_governance_check_baselines = false;
    size_t global_memory_limit = 0;              // --memory-limit MB (0 = default)
    bool global_allow_network = false;
    bool global_governance_baseline_save = false;
    bool global_drift_baseline_save = false;
    std::string global_governance_env;
    std::string global_sandbox_level = "unrestricted";  // Default: full language power
    int command_arg_index = 1;  // Index of the actual command/file in argv
    static size_t global_gc_threshold = 5000;
    static bool   global_gc_stats     = false;
    bool global_lock_update    = false;   // --lock: write/update naab.lock
    bool global_lock_check     = false;   // --lock-check: fail on runtime drift
    std::string global_lock_path;         // --lock-path: override lockfile location
    bool global_lint_only      = false;   // --lint-only: parse+governance, skip execution (V-LSP-005)
    // `naab-lang mcp` worker plumbing (docs/plan-mcp-service.md). Passed only by
    // the MCP server to the worker it spawns; each can only tighten, and
    // govern.json stays the policy. Not user features.
    bool global_lease_grant_set = false;  // --lease-grant A,B: capability actions this run may use
    std::string global_lease_grant;
    std::string global_event_seed;        // --event-seed FILE: replay a caller's earlier events
    int global_event_stream_fd = -1;      // --event-stream-fd N: write recorded events to fd N
    // Server worker plumbing (Bundle 24 PR 5, decision 29): passed by
    // runWorker() to every worker. The server kills the worker's whole group,
    // so the program's children stay in it rather than in groups of their own.
    // Passed by hand it keeps the children in naab-lang's group, where a block
    // time limit stops only the direct child (the behaviour before PR 5).
    bool global_server_worker = false;    // --server-worker
    // `naab-gov contracts` worker plumbing (Bundle 11): call the program's
    // contracted functions with generated inputs instead of running main.
    std::string global_contract_search;   // --contract-search FILE: the cases
    // `naab-lang mcp` worker plumbing (Bundle 22 PR 2): the file is the
    // naab_guidance tool's request, not a program (runGuidancePullWorker()).
    bool global_guidance_pull = false;    // --guidance-pull
    unsigned int global_timeout = 0;       // --timeout: override default 30s (0 = use default)

    while (command_arg_index < argc) {
        std::string arg(argv[command_arg_index]);
        if (arg == "--vm") {
            global_use_vm = true;
            command_arg_index++;
        } else if (arg == "--tree-walk") {
            global_use_vm = false;
            command_arg_index++;
        } else if (arg == "--pipe") {
            global_pipe_mode = true;
            command_arg_index++;
        } else if (arg == "--governance-override") {
            global_governance_override = true;
            command_arg_index++;
        } else if (arg == "--override-reason" && command_arg_index + 1 < argc) {
            global_override_reason = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--no-governance") {
            global_no_governance = true;
            command_arg_index++;
        } else if (arg == "--require-governance") {
            global_require_governance = true;
            command_arg_index++;
        } else if (arg == "--governance-verbose") {
            global_governance_verbose = true;
            command_arg_index++;
        } else if (arg == "--governance-dashboard") {
            global_governance_dashboard = true;
            command_arg_index++;
        } else if (arg == "--verbose" || arg == "-v") {
            global_verbose = true;
            command_arg_index++;
        } else if (arg == "--profile" || arg == "-p") {
            global_profile = true;
            command_arg_index++;
        } else if (arg == "--explain") {
            global_explain = true;
            command_arg_index++;
        } else if (arg == "--debug" || arg == "-d") {
            global_debug = true;
            command_arg_index++;
        } else if (arg == "--no-color") {
            global_no_color = true;
            command_arg_index++;
        } else if (arg == "--quiet" || arg == "-q") {
            global_quiet = true;
            command_arg_index++;
        } else if (arg == "--strict-types" || arg == "--strict") {
            global_strict_types = true;
            command_arg_index++;
        } else if (arg == "--agent-id" && command_arg_index + 1 < argc) {
            global_agent_id = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--governance-telemetry" && command_arg_index + 1 < argc) {
            global_governance_telemetry = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--governance-report" && command_arg_index + 1 < argc) {
            global_governance_report_json = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--governance-sarif" && command_arg_index + 1 < argc) {
            global_governance_report_sarif = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--governance-junit" && command_arg_index + 1 < argc) {
            global_governance_report_junit = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--governance-record-baselines") {
            global_governance_record_baselines = true;
            command_arg_index++;
        } else if (arg == "--governance-check-baselines") {
            global_governance_check_baselines = true;
            command_arg_index++;
        } else if (arg == "--memory-limit" && command_arg_index + 1 < argc) {
            try { global_memory_limit = std::stoull(argv[++command_arg_index]); } catch (const std::exception&) {
                fprintf(stderr, "Error: --memory-limit requires a numeric value\n"); return 1;
            }
            command_arg_index++;
        } else if (arg == "--allow-network") {
            global_allow_network = true;
            command_arg_index++;
        } else if (arg == "--governance-baseline-save") {
            global_governance_baseline_save = true;
            command_arg_index++;
        } else if (arg == "--drift-baseline-save") {
            global_drift_baseline_save = true;
            command_arg_index++;
        } else if (arg == "--env" && command_arg_index + 1 < argc) {
            global_governance_env = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--gc-threshold" && command_arg_index + 1 < argc) {
            try { global_gc_threshold = std::stoul(argv[command_arg_index + 1]); }
            catch (...) { global_gc_threshold = 5000; }
            command_arg_index += 2;
        } else if (arg == "--gc-stats") {
            global_gc_stats = true;
            command_arg_index++;
        } else if (arg == "--lock") {
            global_lock_update = true;
            command_arg_index++;
        } else if (arg == "--lock-check") {
            global_lock_check = true;
            command_arg_index++;
        } else if (arg == "--lock-path" && command_arg_index + 1 < argc) {
            global_lock_path = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--sandbox-level" && command_arg_index + 1 < argc) {
            global_sandbox_level = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--timeout" && command_arg_index + 1 < argc) {
            try { int t = std::stoi(argv[++command_arg_index]); global_timeout = t > 0 ? static_cast<unsigned int>(t) : 0; }
            catch (...) { global_timeout = 0; }
            command_arg_index++;
        } else if (arg == "--lint-only") {
            // V-LSP-005: parse + governance pre-flight without executing user code
            global_lint_only = true;
            command_arg_index++;
        } else if (arg == "--lease-grant" && command_arg_index + 1 < argc) {
            global_lease_grant_set = true;
            global_lease_grant = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--event-seed" && command_arg_index + 1 < argc) {
            global_event_seed = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--event-stream-fd" && command_arg_index + 1 < argc) {
            try { global_event_stream_fd = std::stoi(argv[++command_arg_index]); }
            catch (...) { global_event_stream_fd = -2; }  // invalid: refused at use
            command_arg_index++;
        } else if (arg == "--server-worker") {
            global_server_worker = true;
            command_arg_index++;
        } else if (arg == "--contract-search" && command_arg_index + 1 < argc) {
            global_contract_search = argv[++command_arg_index];
            command_arg_index++;
        } else if (arg == "--guidance-pull") {
            global_guidance_pull = true;
            command_arg_index++;
        } else if (arg == "--signing-key" && command_arg_index + 1 < argc) {
            // V-SC-009: Override NAAB_SIGNING_KEY for this invocation
            naab::platform::setenv("NAAB_SIGNING_KEY", argv[++command_arg_index], true);
            command_arg_index++;
        } else if (arg == "--keygen") {
            // V-SC-009: Generate Ed25519 keypair — does NOT auto-install to trust store.
            // The operator must explicitly run --trust-key to authorize the public key.
            std::string private_pem, public_pem;
            if (!naab::security::CryptoUtils::ed25519Keygen(private_pem, public_pem)) {
                fprintf(stderr, "Error: Ed25519 key generation failed\n");
                return 1;
            }
            // Determine output path for private key
            std::string priv_path = "naab-signing-key.pem";
            if (command_arg_index + 1 < argc && argv[command_arg_index + 1][0] != '-') {
                priv_path = argv[++command_arg_index];
            }
            std::string pub_path = priv_path + ".pub";

            // Write private key — born with 0600 permissions (no world-readable window)
            if (!naab::security::writeFileSecure(priv_path, private_pem, 0600)) {
                fprintf(stderr, "Error: Failed to write private key to %s\n", priv_path.c_str());
                return 1;
            }
            // Write public key to separate file
            if (!naab::security::writeFileSecure(pub_path, public_pem, 0644)) {
                fprintf(stderr, "Error: Failed to write public key to %s\n", pub_path.c_str());
                return 1;
            }

            std::string fp = naab::security::CryptoUtils::ed25519Fingerprint(public_pem);
            fprintf(stderr, "Ed25519 keypair generated:\n"
                            "  Private key: %s (keep secret — never commit!)\n"
                            "  Public key:  %s\n"
                            "  Fingerprint: %s\n\n"
                            "Key is NOT yet trusted. To install:\n"
                            "  naab-lang --trust-key %s\n\n"
                            "To sign governance files after installing:\n"
                            "  export NAAB_SIGNING_KEY=%s\n"
                            "  naab-lang --sign-governance\n",
                    priv_path.c_str(), pub_path.c_str(),
                    fp.c_str(), pub_path.c_str(), priv_path.c_str());
            return 0;
        } else if (arg == "--trust-key" && command_arg_index + 1 < argc) {
            // V-SC-009: Install a public key PEM into the trust store.
            // When the trust store is non-empty (non-bootstrap), requires --authorized-by
            // with a signature from an existing trusted key (countersigning).
            std::string pub_path = argv[++command_arg_index];
            std::ifstream pf(pub_path);
            if (!pf.is_open()) {
                fprintf(stderr, "Error: Cannot read public key file: %s\n", pub_path.c_str());
                return 1;
            }
            std::string pub_pem((std::istreambuf_iterator<char>(pf)),
                                 std::istreambuf_iterator<char>());
            pf.close();

            // What the key is trusted to sign (A298): policy (the default)
            // and/or approval. Kept in the trust store, which the operator
            // writes and no project can, so a key cannot widen its own role.
            std::vector<std::string> purposes;
            {
                std::string purpose_arg = findFlagValue(
                    "--purpose", argc, argv, command_arg_index + 1);
                if (purpose_arg.empty()) purpose_arg = "policy";
                std::string item;
                std::stringstream ps(purpose_arg);
                while (std::getline(ps, item, ',')) {
                    if (item != "policy" && item != "approval") {
                        fprintf(stderr,
                            "Error: --purpose takes policy, approval, or policy,approval (got \"%s\")\n",
                            item.c_str());
                        return 1;
                    }
                    if (std::find(purposes.begin(), purposes.end(), item) == purposes.end())
                        purposes.push_back(item);
                }
                if (purposes.empty()) {
                    fprintf(stderr, "Error: --purpose names no purpose\n");
                    return 1;
                }
            }

            // Countersigning gate: non-empty trust store requires authorization
            if (naab::security::TrustStore::hasKeys()) {
                std::string sig_path = findFlagValue(
                    "--authorized-by", argc, argv, command_arg_index + 1);
                if (sig_path.empty()) {
                    fprintf(stderr,
                        "Error: Trust store is non-empty — new key requires authorization.\n"
                        "  An existing key holder must authorize this key first.\n\n"
                        "  Then install with:\n"
                        "    naab-lang --trust-key %s --authorized-by <sig-file>\n",
                        pub_path.c_str());
                    return 1;
                }
                if (!verifyKeyAuthorization(pub_pem, sig_path)) {
                    fprintf(stderr,
                        "Error: Key authorization signature invalid or not from a trusted key.\n");
                    return 1;
                }
            }

            // Bootstrap (empty store) or verified — install
            if (!naab::security::TrustStore::installKey(pub_pem, purposes)) {
                fprintf(stderr, "Error: Failed to install key (invalid PEM or I/O error)\n");
                return 1;
            }
            std::string fp = naab::security::CryptoUtils::ed25519Fingerprint(pub_pem);
            std::string joined;
            for (const auto& p : purposes) joined += (joined.empty() ? "" : ",") + p;
            fprintf(stderr, "Trusted key installed: %s (fingerprint: %s, purpose: %s)\n",
                    pub_path.c_str(), fp.c_str(), joined.c_str());
            return 0;
        } else if (arg == "--sign-key" && command_arg_index + 1 < argc) {
            // Authorize a new public key by signing it with an existing trusted private key.
            // Creates a .sig file that can be passed to --trust-key --authorized-by.
            std::string pub_path = argv[++command_arg_index];
            std::ifstream pkf(pub_path);
            if (!pkf.is_open()) {
                fprintf(stderr, "Error: Cannot read public key file: %s\n", pub_path.c_str());
                return 1;
            }
            std::string pub_pem((std::istreambuf_iterator<char>(pkf)),
                                 std::istreambuf_iterator<char>());
            pkf.close();

            // Read private key from NAAB_SIGNING_KEY
            std::string private_pem =
                naab::governance::GovernanceEngine::readSigningKeyForCLI();
            if (private_pem.empty()) {
                fprintf(stderr,
                    "Error: No signing key configured.\n"
                    "  Set NAAB_SIGNING_KEY to an existing trusted private key.\n");
                return 1;
            }

            // Sign the public key content
            std::string sig_b64 =
                naab::security::CryptoUtils::ed25519Sign(pub_pem, private_pem);
            if (sig_b64.empty()) {
                fprintf(stderr, "Error: Failed to sign public key\n");
                return 1;
            }

            // Write sig to pub_path + ".sig"
            std::string sig_path = pub_path + ".sig";
            if (!naab::security::writeFileSecure(sig_path, sig_b64 + "\n", 0644)) {
                fprintf(stderr, "Error: Failed to write authorization signature to %s\n",
                        sig_path.c_str());
                return 1;
            }

            // Get signer fingerprint for display
            std::string signer_fp =
                naab::governance::GovernanceEngine::getKeyFingerprint();
            fprintf(stderr, "Authorization signature written: %s\n"
                            "  Signed by: %s\n\n"
                            "  Install with:\n"
                            "    naab-lang --trust-key %s --authorized-by %s\n",
                    sig_path.c_str(), signer_fp.c_str(),
                    pub_path.c_str(), sig_path.c_str());
            return 0;
        } else if (arg == "--list-keys") {
            // V-SC-009: List installed trusted keys
            auto fingerprints = naab::security::TrustStore::listKeyFingerprints();
            if (fingerprints.empty()) {
                fprintf(stderr, "No trusted keys installed. Trust store: %s\n",
                        naab::security::TrustStore::getStorePath().c_str());
            } else {
                fprintf(stdout, "Trusted keys in %s:\n",
                        naab::security::TrustStore::getStorePath().c_str());
                for (const auto& fp : fingerprints) {
                    auto meta = naab::security::TrustStore::loadKeyMetadata(fp);
                    std::string joined;
                    if (meta.purposes.empty()) joined = "policy";
                    for (const auto& p : meta.purposes) joined += (joined.empty() ? "" : ",") + p;
                    fprintf(stdout, "  %s  (%s)\n", fp.c_str(), joined.c_str());
                }
            }
            return 0;
        } else if (arg == "--key-info") {
            // Authority Decay: show key metadata
            if (command_arg_index + 1 >= argc) {
                fprintf(stderr, "Error: --key-info requires a fingerprint argument\n");
                return 1;
            }
            std::string fp = argv[++command_arg_index];
            auto meta = naab::security::TrustStore::loadKeyMetadata(fp);
            fprintf(stdout, "Key: %s\n", fp.c_str());
            if (!meta.label.empty())
                fprintf(stdout, "  Label:      %s\n", meta.label.c_str());
            {
                std::string joined;
                if (meta.purposes.empty()) joined = "policy (installed before purposes were recorded)";
                for (const auto& p : meta.purposes) joined += (joined.empty() ? "" : ",") + p;
                fprintf(stdout, "  Purpose:    %s\n", joined.c_str());
            }
            if (meta.created_at > 0) {
                char buf[64];
                time_t t = static_cast<time_t>(meta.created_at);
                const std::tm utc_t = naab::utcTime(t);
                strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S UTC", &utc_t);
                fprintf(stdout, "  Created:    %s\n", buf);
            }
            if (meta.expires_at > 0) {
                char buf[64];
                time_t t = static_cast<time_t>(meta.expires_at);
                const std::tm utc_t = naab::utcTime(t);
                strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S UTC", &utc_t);
                fprintf(stdout, "  Expires:    %s%s\n", buf,
                        naab::security::TrustStore::isKeyExpired(meta) ? " (EXPIRED)" : "");
            } else {
                fprintf(stdout, "  Expires:    never\n");
            }
            fprintf(stdout, "  Revoked:    %s\n", meta.revoked ? "YES" : "no");
            if (meta.revoked && !meta.revoked_reason.empty())
                fprintf(stdout, "  Reason:     %s\n", meta.revoked_reason.c_str());
            return 0;
        } else if (arg == "--revoke-key") {
            // Authority Decay: revoke a trusted key
            if (command_arg_index + 1 >= argc) {
                fprintf(stderr, "Error: --revoke-key requires a fingerprint argument\n");
                return 1;
            }
            std::string fp = argv[++command_arg_index];
            std::string reason = "revoked via CLI";
            if (command_arg_index + 1 < argc && argv[command_arg_index + 1][0] != '-') {
                reason = argv[++command_arg_index];
            }
            if (!naab::security::TrustStore::revokeKey(fp, reason)) {
                fprintf(stderr, "Error: Failed to revoke key %s\n", fp.c_str());
                return 1;
            }
            fprintf(stderr, "Key revoked: %s (reason: %s)\n", fp.c_str(), reason.c_str());
            return 0;
        } else if (arg == "--verify-telemetry-chain" && command_arg_index + 1 < argc) {
            std::string chain_file = argv[++command_arg_index];
            std::string hmac_key;
            if (command_arg_index + 2 < argc &&
                std::string(argv[command_arg_index + 1]) == "--hmac-key") {
                hmac_key = argv[command_arg_index + 2];
                command_arg_index += 2;
            } else {
                hmac_key = naab::governance::GovernanceEngine::
                    telemetryChainKeyFromEnvironment();
            }
            return naab::governance::GovernanceEngine::verifyTelemetryChain(
                chain_file, hmac_key);
        } else if (arg == "--approve" && command_arg_index + 1 < argc) {
            // Generate a signed approval token for a governance rule
            std::string rule_name = argv[++command_arg_index];
            std::string reason = "manual approval";
            int expiry_hours = 24;
            bool expiry_from_flag = false;
            // Parse optional --reason and --expiry
            for (int j = command_arg_index + 1; j < argc; ++j) {
                std::string jarg = argv[j];
                if (jarg == "--reason" && j + 1 < argc) {
                    reason = argv[++j]; command_arg_index = j;
                } else if (jarg == "--expiry" && j + 1 < argc) {
                    try { expiry_hours = std::stoi(argv[++j]); } catch (const std::exception&) {
                        fprintf(stderr, "Error: --expiry requires a numeric value\n"); return 1;
                    }
                    expiry_from_flag = true;
                    command_arg_index = j;
                }
            }
            // approval.default_expiry_hours: how long an approval this command
            // grants stays valid. It was parsed and read by nothing -- this
            // command hardcoded 24 and never loaded govern.json (A175). The
            // project's config is loaded as a run loads it (extends included);
            // its value is the lifetime, and --expiry may shorten it but not
            // extend it (a flag tightens govern.json, never loosens it). A
            // config found but not loadable refuses, as a run does (A84); with
            // no config, nothing changes.
            {
                naab::governance::GovernanceEngine approve_gov;
                const bool approve_loaded = approve_gov.discoverAndLoad(".");
                if (!approve_loaded && naab::governance::g_governance_hard_block) {
                    fprintf(stderr, "Error: govern.json did not pass its integrity check; "
                                    "no approval was granted\n");
                    return 3;
                }
                if (!approve_loaded && approve_gov.getLastError() == "cwd_unavailable") {
                    fprintf(stderr,
                        "Error: current working directory is unavailable (deleted or inaccessible). "
                        "No approval was granted.\n");
                    return 4;
                }
                if (!approve_loaded && approve_gov.getLastError() != "not_found") {
                    fprintf(stderr,
                        "Error: govern.json was found but could not be loaded\n\n"
                        "  Help:\n"
                        "  - Fix the configuration error above. No approval was granted.\n");
                    return 4;
                }
                // Only a value the config sets, or inherits through extends
                // (the merge's own test: it differs from the default), binds
                // the flag -- as a run limit binds only when configured; the
                // struct's 24 alone leaves --expiry as it always was.
                const auto& approve_rules = approve_gov.getRules();
                const bool expiry_configured = approve_loaded &&
                    (approve_rules.explicitly_set.count("approval.default_expiry_hours") ||
                     approve_rules.approval.default_expiry_hours !=
                         naab::governance::ApprovalConfig{}.default_expiry_hours);
                // Applied as written: a lifetime of 0 or less grants an
                // approval that has already expired, never the 24-hour default.
                const int configured = approve_rules.approval.default_expiry_hours;
                if (expiry_configured) {
                    if (!expiry_from_flag) {
                        expiry_hours = configured;
                    } else if (expiry_hours > configured) {
                        fprintf(stderr,
                            "[governance] --expiry %d is longer than this project allows "
                            "(%d hours); the approval expires after %d hours\n",
                            expiry_hours, configured, configured);
                        expiry_hours = configured;
                    }
                }
            }
            // Load signing key
            const char* key_env = std::getenv("NAAB_SIGNING_KEY");
            if (!key_env) {
                fprintf(stderr, "Error: NAAB_SIGNING_KEY not set\n"
                    "  Set it to your Ed25519 private key path:\n"
                    "  export NAAB_SIGNING_KEY=~/.naab/keys/signing.pem\n");
                return 1;
            }
            std::ifstream kf(key_env);
            if (!kf.is_open()) {
                fprintf(stderr, "Error: Cannot read signing key: %s\n", key_env);
                return 1;
            }
            std::string pem((std::istreambuf_iterator<char>(kf)),
                             std::istreambuf_iterator<char>());
            kf.close();
            // Compute fields. The approver is the fingerprint of the signing
            // key's PUBLIC half: ed25519Fingerprint() accepts only a public
            // key, and handed the private PEM it returned "", so every grant
            // named no approver (A296; the attestation writers had the same
            // defect, campaign finding 7). A grant that cannot name its
            // approver is not issued.
            std::string approver_id = naab::security::CryptoUtils::ed25519Fingerprint(
                naab::security::CryptoUtils::ed25519PublicFromPrivate(pem));
            if (approver_id.empty()) {
                fprintf(stderr, "Error: cannot identify the signing key in %s\n"
                    "  It must be an Ed25519 private key (naab-lang --keygen writes one).\n"
                    "  No approval was issued.\n", key_env);
                return 1;
            }
            int64_t expiry = static_cast<int64_t>(time(nullptr)) +
                static_cast<int64_t>(expiry_hours) * 3600;
            // Canonical encoding — must match hasValidApproval() format exactly
            auto lpEncode = [](const std::string& s) -> std::string {
                return std::to_string(s.size()) + ":" + s;
            };
            std::string canonical = lpEncode(rule_name) + lpEncode(approver_id)
                + lpEncode(reason) + std::to_string(expiry);
            std::string signature = naab::security::CryptoUtils::ed25519Sign(canonical, pem);
            // Build token
            nlohmann::json token;
            token["approver_id"] = approver_id;
            token["reason"] = reason;
            token["expiry_timestamp"] = expiry;
            token["signature"] = signature;
            // Read or create approvals store
            std::string store_path = ".naab/approvals.json";
            nlohmann::json store = nlohmann::json::object();
            {
                std::ifstream sf(store_path);
                if (sf.is_open()) {
                    try { sf >> store; } catch (...) {
                        fprintf(stderr, "Error: Invalid approvals file: %s\n"
                            "  Aborting to prevent data loss. Back up and delete the file to recover.\n",
                            store_path.c_str());
                        return 1;
                    }
                }
            }
            store[rule_name] = token;
            // Ensure .naab directory exists and write securely
            std::filesystem::create_directories(".naab");
            naab::security::writeFileSecure(store_path, store.dump(2), 0600);
            fprintf(stderr, "Approval granted:\n"
                "  Rule:     %s\n"
                "  Approver: %s\n"
                "  Reason:   %s\n"
                "  Expires:  %d hours\n",
                rule_name.c_str(), approver_id.c_str(),
                reason.c_str(), expiry_hours);
            return 0;
        } else if (arg == "--list-approvals") {
            // List current approval tokens
            std::string store_path = ".naab/approvals.json";
            std::ifstream sf(store_path);
            if (!sf.is_open()) {
                fprintf(stderr, "No approvals found (%s does not exist).\n",
                    store_path.c_str());
                return 0;
            }
            nlohmann::json store;
            try { sf >> store; } catch (...) {
                fprintf(stderr, "Error: Invalid approvals file: %s\n",
                    store_path.c_str());
                return 1;
            }
            sf.close();
            if (store.empty()) {
                fprintf(stderr, "No approvals stored.\n");
                return 0;
            }
            int64_t now = static_cast<int64_t>(time(nullptr));
            fprintf(stdout, "Approval tokens in %s:\n", store_path.c_str());
            for (auto& [rule, tok] : store.items()) {
                int64_t exp = tok.value("expiry_timestamp", int64_t(0));
                bool expired = (exp > 0 && now > exp);
                fprintf(stdout, "  %s %s\n"
                    "    approver: %s\n"
                    "    reason:   %s\n",
                    expired ? "[EXPIRED]" : "[VALID]  ", rule.c_str(),
                    tok.value("approver_id", std::string("unknown")).c_str(),
                    tok.value("reason", std::string("")).c_str());
                if (exp > 0) {
                    char buf[64];
                    time_t t = static_cast<time_t>(exp);
                    const std::tm utc_t = naab::utcTime(t);
                    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S UTC", &utc_t);
                    fprintf(stdout, "    expires:  %s%s\n", buf,
                        expired ? " (EXPIRED)" : "");
                } else {
                    fprintf(stdout, "    expires:  never\n");
                }
            }
            return 0;
        } else if (arg == "--revoke-approval" && command_arg_index + 1 < argc) {
            // Remove an approval token
            std::string rule_name = argv[++command_arg_index];
            std::string store_path = ".naab/approvals.json";
            std::ifstream sf(store_path);
            if (!sf.is_open()) {
                fprintf(stderr, "No approvals file found: %s\n", store_path.c_str());
                return 1;
            }
            nlohmann::json store;
            try { sf >> store; } catch (...) {
                fprintf(stderr, "Error: Invalid approvals file\n");
                return 1;
            }
            sf.close();
            if (!store.contains(rule_name)) {
                fprintf(stderr, "No approval for rule: %s\n", rule_name.c_str());
                return 1;
            }
            store.erase(rule_name);
            naab::security::writeFileSecure(store_path, store.dump(2), 0600);
            fprintf(stderr, "Approval revoked: %s\n", rule_name.c_str());
            return 0;
        } else if (arg == "--attest") {
            // Environment Attestation: verify prerequisites from govern.json.
            // This command exists to run them (A122(c)): the load runs them
            // once, and this prints what it found. It used to run them a
            // second time here, so every command started twice.
            naab::governance::GovernanceEngine::allowPrerequisites(true);
            naab::governance::GovernanceEngine gov;
            gov.discoverAndLoad(".");
            if (!gov.isActive()) {
                fprintf(stderr, "No govern.json found or governance is disabled\n");
                return 4;
            }
            const auto& results = gov.attestationResults();
            if (results.empty()) {
                fprintf(stdout, "No prerequisites configured\n");
                return 0;
            }
            bool all_passed = true;
            for (const auto& r : results) {
                const char* status = r.passed ? "PASS" : "FAIL";
                fprintf(stdout, "  [%s] %s:%s — required: %s, observed: %s\n",
                        status, r.check_type.c_str(), r.check_name.c_str(),
                        r.required.c_str(), r.observed.c_str());
                if (!r.passed) all_passed = false;
            }
            fprintf(stdout, "\nAttestation: %s (%zu checks)\n",
                    all_passed ? "PASSED" : "FAILED", results.size());
            return all_passed ? 0 : 3;
        } else if (arg == "--sign-governance") {
            // Sign govern.json (Ed25519 via NAAB_SIGNING_KEY, or legacy HMAC via NAAB_GOVERN_KEY)
            naab::governance::GovernanceEngine gov;
            std::string gov_path;
            if (command_arg_index + 1 < argc && argv[command_arg_index + 1][0] != '-') {
                gov_path = argv[++command_arg_index];
            } else {
                // Discover govern.json from CWD
                gov.discoverAndLoad(".");
                gov_path = gov.getLoadedPath();
            }
            if (gov_path.empty()) {
                fprintf(stderr, "Error: No govern.json found to sign\n");
                return 4;
            }
            return naab::governance::GovernanceEngine::signFile(
                gov_path, naab::security::SignedKind::Rules) ? 0 : 1;
        } else if (arg == "--sign-baseline") {
            // Sign drift baseline (Ed25519 via NAAB_SIGNING_KEY, or legacy HMAC via NAAB_GOVERN_KEY)
            naab::governance::GovernanceEngine gov;
            gov.discoverAndLoad(".");
            std::string bp = gov.resolveDriftBaselinePath();
            if (bp.empty()) {
                fprintf(stderr, "Error: No drift baseline path configured\n");
                return 4;
            }
            return naab::governance::GovernanceEngine::signFile(
                bp, naab::security::SignedKind::DriftBaseline) ? 0 : 1;
        } else if (arg == "--") {
            // V-LSP-004: end-of-flags sentinel — everything after is positional
            command_arg_index++;
            break;
        } else if (arg == "--repl") {
            return naab::repl::run(global_no_governance);
        } else {
            break;  // Found the command or file
        }
    }

    if (command_arg_index >= argc) {
        print_usage();
        fflush(stdout);
        return 1;
    }

    std::string command = argv[command_arg_index];

    // Handle --help and -h flags (common user expectation)
    if (command == "--help" || command == "-h") {
        print_usage();
        fflush(stdout);
        naab::exitProcess(0);
    }

    // Handle --version and -V flags
    if (command == "--version" || command == "-V") {
        fmt::print("naab-lang {}\n", NAAB_VERSION_STRING);
        fflush(stdout);
        naab::exitProcess(0);
    }

    // Handle --scan command
    if (command == "--scan" || command == "scan") {
        std::string target_path;
        std::string scan_language = "auto";

        for (int i = command_arg_index + 1; i < argc; ++i) {
            std::string arg(argv[i]);
            if (arg == "--language" && i + 1 < argc) {
                scan_language = argv[++i];
            } else if (target_path.empty()) {
                target_path = arg;
            } else if (scan_language == "auto") {
                // Allow: naab-lang --scan <path> <language>
                scan_language = arg;
            }
        }

        if (target_path.empty()) {
            fmt::print("Usage: naab-lang --scan <path> [language|auto]\n");
            fmt::print("Languages: python, javascript, cpp, go, rust, naab, auto\n");
            fflush(stdout);
            return 1;
        }

        naab::scanner::ScannerEngine engine;
        engine.loadConfig(target_path);
        auto result = engine.scan(target_path, scan_language);
        auto report = engine.formatTextReport(result);
        fmt::print("{}\n", report);
        engine.saveReports(result);

        // Exit code: fail on hard violations
        int hard_count = 0;
        for (const auto& issue : result.issues) {
            if (issue.level == "hard") hard_count++;
        }
        if (hard_count > 0) {
            fmt::print("\nRESULT: FAIL ({} hard violations)\n", hard_count);
            fflush(stdout);
            return 1;
        }
        fmt::print("\nRESULT: PASS (no hard violations)\n");
        fflush(stdout);
        return 0;
    }

    // Auto-detect .naab files: `naab-lang file.naab` → `naab-lang run file.naab`
    // This is the #1 source of confusion for new users and LLMs
    bool auto_run = false;
    if (command.size() > 5 && command.substr(command.size() - 5) == ".naab") {
        auto_run = true;
        command = "run";
    }

    if (command == "run") {
        if (!auto_run && command_arg_index + 1 >= argc) {
            fmt::print("Error: Missing file argument. Usage: naab-lang run <file.naab>\n");
            return 1;
        }

        // Parse flags first, then find filename (ISS-028)
        // Where the program's own arguments begin: argv from here on is the
        // program's, and NAAb reads no option there (refuseLockedFlags()).
        int naab_args_end = argc;
        bool verbose = global_verbose;
        bool profile = global_profile;
        bool explain = global_explain;
        bool no_color = global_no_color;
        bool debug = global_debug;
        bool pipe_mode = global_pipe_mode;  // Inherit from global pre-scan
        bool governance_override = global_governance_override;
        std::string override_reason = global_override_reason;
        bool no_governance = global_no_governance;
        bool require_governance = global_require_governance;
        bool governance_verbose = global_governance_verbose;
        bool strict_types = global_strict_types;
        bool use_vm = global_use_vm;
        bool governance_dashboard = global_governance_dashboard;
        std::string agent_id = global_agent_id;
        std::string governance_telemetry_path = global_governance_telemetry;
        bool governance_record_baselines = global_governance_record_baselines;
        bool governance_check_baselines = global_governance_check_baselines;
        bool governance_baseline_save = global_governance_baseline_save;
        bool drift_baseline_save = global_drift_baseline_save;
        std::string governance_env = global_governance_env;
        size_t gc_threshold = global_gc_threshold;
        bool   gc_stats     = global_gc_stats;
        bool lock_update    = global_lock_update;
        bool lock_check     = global_lock_check;
        std::string lock_path = global_lock_path;
        bool lint_only      = global_lint_only;
        bool lease_grant_set = global_lease_grant_set;
        std::string lease_grant = global_lease_grant;
        std::string event_seed = global_event_seed;
        int event_stream_fd = global_event_stream_fd;
        bool server_worker = global_server_worker;
        std::string contract_search = global_contract_search;
        bool guidance_pull = global_guidance_pull;
        std::string governance_report_json = global_governance_report_json;
        std::string governance_report_sarif = global_governance_report_sarif;
        std::string governance_report_junit = global_governance_report_junit;
        std::string sandbox_level = global_sandbox_level;  // Inherit from global pre-scan
        unsigned int timeout = global_timeout > 0 ? global_timeout : 30;
        bool timeout_from_flag = global_timeout > 0;  // --timeout before the file
        size_t memory_limit = global_memory_limit > 0 ? global_memory_limit : 512;
        bool memory_from_flag = global_memory_limit > 0;  // --memory-limit before the file
        bool network_enabled = global_allow_network;
        std::string filename;
        std::vector<std::string> script_args;

        // When auto-detected, command_arg_index points to the .naab file
        // Otherwise, command_arg_index points to "run", so start at +1
        int arg_start = auto_run ? command_arg_index : command_arg_index + 1;
        for (int i = arg_start; i < argc; ++i) {
            std::string arg(argv[i]);
            if (arg == "--verbose" || arg == "-v") {
                verbose = true;
            } else if (arg == "--profile" || arg == "-p") {
                profile = true;
            } else if (arg == "--explain") {
                explain = true;
            } else if (arg == "--no-color") {
                no_color = true;
            } else if (arg == "--debug" || arg == "-d") {
                debug = true;
            } else if (arg == "--pipe") {
                pipe_mode = true;
            } else if (arg == "--sandbox-level" && i + 1 < argc) {
                sandbox_level = argv[++i];
            } else if (arg == "--timeout" && i + 1 < argc) {
                try { int t = std::stoi(argv[++i]); timeout = t > 0 ? static_cast<unsigned int>(t) : 0; timeout_from_flag = t > 0; } catch (const std::exception&) {
                    fprintf(stderr, "Error: --timeout requires a numeric value\n"); return 1;
                }
            } else if (arg == "--memory-limit" && i + 1 < argc) {
                try { memory_limit = std::stoull(argv[++i]); memory_from_flag = true; } catch (const std::exception&) {
                    fprintf(stderr, "Error: --memory-limit requires a numeric value\n"); return 1;
                }
            } else if (arg == "--allow-network") {
                network_enabled = true;
            } else if (arg == "--no-governance") {
                no_governance = true;
            } else if (arg == "--require-governance") {
                require_governance = true;
            } else if (arg == "--governance-override") {
                governance_override = true;
            } else if (arg == "--override-reason" && i + 1 < argc) {
                override_reason = argv[++i];
            } else if (arg == "--governance-report" && i + 1 < argc) {
                governance_report_json = argv[++i];
            } else if (arg == "--governance-sarif" && i + 1 < argc) {
                governance_report_sarif = argv[++i];
            } else if (arg == "--governance-junit" && i + 1 < argc) {
                governance_report_junit = argv[++i];
            } else if (arg == "--agent-id" && i + 1 < argc) {
                agent_id = argv[++i];
            } else if (arg == "--governance-telemetry" && i + 1 < argc) {
                governance_telemetry_path = argv[++i];
            } else if (arg == "--governance-verbose") {
                governance_verbose = true;
            } else if (arg == "--governance-dashboard") {
                governance_dashboard = true;
            } else if (arg == "--governance-record-baselines") {
                // Will be applied after governance loads
                governance_record_baselines = true;
            } else if (arg == "--governance-check-baselines") {
                governance_check_baselines = true;
            } else if (arg == "--governance-baseline-save") {
                governance_baseline_save = true;
            } else if (arg == "--drift-baseline-save") {
                drift_baseline_save = true;
            } else if (arg == "--env" && i + 1 < argc) {
                governance_env = argv[++i];
            } else if (arg == "--strict-types" || arg == "--strict") {
                strict_types = true;
            } else if (arg == "--vm") {
                use_vm = true;
            } else if (arg == "--tree-walk") {
                use_vm = false;
            } else if (arg == "--gc-threshold" && i + 1 < argc) {
                try { gc_threshold = std::stoul(argv[++i]); }
                catch (const std::exception&) {
                    fprintf(stderr, "Error: --gc-threshold requires a numeric value\n");
                    return 1;
                }
            } else if (arg == "--gc-stats") {
                gc_stats = true;
            } else if (arg == "--lock") {
                lock_update = true;
            } else if (arg == "--lock-check") {
                lock_check = true;
            } else if (arg == "--lock-path" && i + 1 < argc) {
                lock_path = argv[++i];
            } else if (arg == "--lint-only") {
                // V-LSP-005: parse + governance pre-flight without executing user code
                lint_only = true;
            } else if (arg == "--lease-grant" && i + 1 < argc) {
                lease_grant_set = true;
                lease_grant = argv[++i];
            } else if (arg == "--event-seed" && i + 1 < argc) {
                event_seed = argv[++i];
            } else if (arg == "--event-stream-fd" && i + 1 < argc) {
                try { event_stream_fd = std::stoi(argv[++i]); }
                catch (...) { event_stream_fd = -2; }
            } else if (arg == "--server-worker") {
                server_worker = true;
            } else if (arg == "--contract-search" && i + 1 < argc) {
                contract_search = argv[++i];
            } else if (arg == "--guidance-pull") {
                guidance_pull = true;
            } else if (arg == "--") {
                // V-LSP-004: end-of-flags — remaining args are positional
                while (++i < argc) {
                    if (filename.empty()) { filename = argv[i]; continue; }
                    if (script_args.empty()) naab_args_end = i;
                    script_args.push_back(argv[i]);
                }
                break;
            } else if (arg == "--help" || arg == "-h") {
                print_usage();
                fflush(stdout);
                return 0;
            } else if (arg.substr(0, 2) == "--") {
                // Unknown flag — give helpful error instead of treating as filename
                // The governance-relaxing options are not listed here: this
                // error reaches whoever typed the flag, a coding model
                // included, unasked (A119, 2026-12-12); --help lists every
                // option for the one who asks.
                fmt::print("Error: Unknown flag '{}'\n\n"
                           "  naab-lang --help lists every option. Common ones:\n"
                           "    --verbose, -v         Enable verbose output\n"
                           "    --profile, -p         Enable performance profiling\n"
                           "    --explain             Explain execution step-by-step\n"
                           "    --debug, -d           Enable interactive debugger\n"
                           "    --no-color            Disable colored error messages\n"
                           "    --pipe                Pipe mode (io.write→stderr, io.output→stdout)\n"
                           "    --timeout <seconds>   Time limit for the run\n"
                           "    --memory-limit <MB>   Memory limit per block\n"
                           "    --governance-verbose Show detailed governance check results\n"
                           "    --governance-report <path>  Write JSON governance report\n"
                           "    --governance-sarif <path>   Write SARIF governance report\n"
                           "    --governance-junit <path>   Write JUnit governance report\n"
                           "    --governance-record-baselines  Record output baselines\n"
                           "    --governance-check-baselines   Check baselines (hard enforcement)\n"
                           "    --governance-dashboard Print agent governance summary after run\n"
                           "    --agent-id <name>     Set agent identity for telemetry/roles\n"
                           "    --governance-telemetry <path>  Write telemetry JSONL\n"
                           "    --governance-baseline-save  Save governance baseline\n"
                           "    --env <name>          Apply environment overrides\n"
                           "    --strict-types        Abort on type errors (pre-execution check)\n"
                           "    --vm                  Use bytecode VM (default)\n"
                           "    --tree-walk           Use tree-walk interpreter instead of VM\n"
                           "                          (refused under an enforce govern.json)\n"
                           "    --gc-threshold <N>    GC collection threshold (default: 5000)\n"
                           "    --gc-stats            Print GC statistics after execution\n\n"
                           "  Note: There is no --path flag. NAAb resolves modules relative to\n"
                           "  the script's directory. To use modules from another location,\n"
                           "  place the script in or near the modules directory, or use\n"
                           "  absolute paths in 'use' statements.\n", arg);
                fflush(stdout);
                return 4;  // Config error exit code
            } else {
                // Non-flag argument
                if (filename.empty()) {
                    // First non-flag is the filename
                    filename = arg;
                } else {
                    // First script positional arg — from here, ALL remaining
                    // args belong to the script. This prevents NAAb flags
                    // (--profile, --verbose, etc.) from colliding with
                    // identically-named script flags.
                    naab_args_end = i;
                    script_args.push_back(arg);
                    for (++i; i < argc; ++i) {
                        script_args.push_back(argv[i]);
                    }
                    break;
                }
            }
        }

        // Validate filename was provided
        if (filename.empty()) {
            fmt::print("Error: Missing file argument. Usage: naab-lang run <file.naab>\n");
            return 1;
        }

        // Bundle 24 PR 5: a server's worker keeps the program's children in
        // its own group, which the server kills (decision 29); otherwise
        // SIGINT, SIGTERM and SIGHUP kill the children's groups and then end
        // the run by the signal (decisions 5, 28). Before anything runs.
        naab::childgroups::setWorkerMode(server_worker);
        naab::childgroups::installRunHandlers();

        // FIX 22: Helpful error for common flags from other languages (-e, -c, --eval)
        if (!filename.empty() && filename[0] == '-' && filename != "--") {
            if (filename == "-e" || filename == "--eval" || filename == "--exec" ||
                filename == "-c" || filename == "--command") {
                naab::safePrint(stderr,
                    "Error: NAAb doesn't support inline code execution with '{}'.\n\n"
                    "  Help: Write your code to a file and run it:\n"
                    "    echo 'main {{ io.write(\"hello\") }}' > /tmp/eval.naab\n"
                    "    naab-lang /tmp/eval.naab\n\n"
                    "  Or use a process substitution:\n"
                    "    naab-lang <(echo 'main {{ io.write(\"hello\") }}')\n",
                    filename);
                fflush(stderr);
                return 1;
            }
        }

        // Configure logger based on verbosity
        naab::logging::Logger::instance().setVerbose(verbose);

        // Set global color preference for diagnostics (Phase 4.1.32)
        naab::error::Diagnostic::setGlobalColorEnabled(!no_color);

        // Initialize security sandbox (enterprise hardening)
        naab::security::SandboxConfig security_config;
        if (sandbox_level == "restricted") {
            security_config = naab::security::SandboxConfig::fromPermissionLevel(
                naab::security::PermissionLevel::RESTRICTED
            );
        } else if (sandbox_level == "standard") {
            security_config = createEnterpriseConfig();  // Safe default
        } else if (sandbox_level == "elevated") {
            security_config = naab::security::SandboxConfig::fromPermissionLevel(
                naab::security::PermissionLevel::ELEVATED
            );
        } else if (sandbox_level == "unrestricted") {
            security_config = naab::security::SandboxConfig::fromPermissionLevel(
                naab::security::PermissionLevel::UNRESTRICTED
            );
        } else {
            fmt::print("Error: Invalid sandbox level '{}'. Use: restricted|standard|elevated|unrestricted\n", sandbox_level);
            return 4;  // Config error exit code
        }

        // Apply CLI overrides to security config
        security_config.max_cpu_seconds = timeout;
        security_config.max_memory_mb = memory_limit;
        security_config.network_enabled = network_enabled;

        // Set default config for SandboxManager
        naab::security::SandboxManager::instance().setDefaultConfig(security_config);

        // Python import blocking: enforced at runtime in PythonCExecutor::executeWithReturn()
        // via __import__ hook that checks govern.json languages.python.imports.blocked

        if (verbose) {
            fmt::print("[Security] Sandbox level: {}, timeout: {}s, memory: {}MB, network: {}\n",
                       sandbox_level, timeout, memory_limit, network_enabled ? "enabled" : "disabled");
        }

        // Activate sandbox for entire script execution (not just polyglot blocks)
        // This makes ScopedSandbox::getCurrent() return non-null during stdlib calls
        naab::security::ScopedSandbox script_sandbox(security_config);

        // Load manifest if available. Not in an app: a naab.toml in the folder
        // it runs in belongs to something else.
        auto manifest = in_app ? decltype(naab::manifest::ManifestLoader::findAndLoad("."))()
                               : naab::manifest::ManifestLoader::findAndLoad(".");
        if (manifest.has_value()) {
            // The manifest is package metadata; nothing in it reaches the
            // interpreter, VM or governance (A28). Say so for each value that
            // reads as a security setting.
            for (const auto& w : naab::manifest::unappliedSecurityKeys(*manifest))
                fprintf(stderr, "[manifest] Warning: %s\n", w.c_str());
            if (verbose) {
                fmt::print("[Manifest] Using project: {} v{}\n",
                           manifest->package.name, manifest->package.version);
            }
        } else {
            // No manifest - use defaults
            if (verbose) {
                fmt::print("[Manifest] No naab.toml found, using defaults\n");
            }
        }

        // Activate pipe mode: io.write() → stderr, io.output() → stdout
        // Use --pipe when calling NAAb as a subprocess and parsing stdout as JSON
        if (pipe_mode) {
            naab::stdlib::setPipeMode(true);
        }

        // FIX 25: Resolve filename to absolute path for correct module resolution
        // When launched as background process, CWD may differ from script location
        {
            std::error_code ec;
            auto abs = std::filesystem::absolute(filename, ec);
            if (!ec) filename = abs.string();
        }

        // Load governance once — reused for both preflight and VM/tree-walker paths.
        // Loading once eliminates the TOCTOU window where govern.json could be swapped
        // between preflight validation and actual execution.
        // `naab-lang mcp` worker plumbing (docs/plan-mcp-service.md). The lease
        // is set BEFORE the config loads: enforceMinimumLevels() applies it on
        // every load and reload path. A malformed value refuses the run (exit 4)
        // rather than running with less narrowing than the server asked for.
        if (lease_grant_set) {
            const auto& kLeaseActions = naab::governance::GovernanceEngine::leaseActions();
            std::vector<std::string> actions;
            std::stringstream ss(lease_grant);
            std::string a;
            while (std::getline(ss, a, ',')) {
                if (a.empty()) continue;
                if (std::find(kLeaseActions.begin(), kLeaseActions.end(), a) == kLeaseActions.end()) {
                    fprintf(stderr, "Error: unknown lease action '%s'\n", a.c_str());
                    fflush(nullptr);
                    naab::exitProcess(4);
                }
                actions.push_back(a);
            }
            naab::governance::GovernanceEngine::setLeaseGrant(actions);
        }
        if (event_stream_fd != -1) {
#ifndef _WIN32
            int fl = (event_stream_fd >= 0) ? fcntl(event_stream_fd, F_GETFD) : -1;
            if (fl < 0) {
                fprintf(stderr, "Error: event stream descriptor is not open\n");
                fflush(nullptr);
                naab::exitProcess(4);
            }
            // Polyglot children must not inherit the stream.
            fcntl(event_stream_fd, F_SETFD, fl | FD_CLOEXEC);
            naab::governance::GovernanceEngine::setEventStreamFd(event_stream_fd);
#else
            fprintf(stderr, "Error: the event stream is not supported on this platform\n");
            fflush(nullptr);
            naab::exitProcess(4);
#endif
        }
        // --contract-search (Bundle 11): the cases `naab-gov contracts`
        // generated. It reports on the event stream, runs on the VM only, and
        // is refused rather than half-applied when anything is missing.
        std::vector<naab::vm::VM::ContractSearchCase> contract_search_cases;
        if (!contract_search.empty()) {
            auto refuseSearch = [&](const char* why) {
                fprintf(stderr, "Error: --contract-search: %s\n", why);
                fflush(nullptr);
                naab::exitProcess(4);
            };
            if (event_stream_fd < 0) refuseSearch("it reports on --event-stream-fd, which is not set");
            if (!use_vm) refuseSearch("the search runs on the VM; drop --tree-walk");
            std::ifstream cf(contract_search);
            if (!cf) refuseSearch("the cases file cannot be read");
            try {
                nlohmann::json cj = nlohmann::json::parse(cf);
                if (!cj.contains("cases") || !cj["cases"].is_array()) refuseSearch("the cases file has no cases list");
                for (const auto& c : cj["cases"]) {
                    if (!c.is_object() || !c.contains("function") || !c["function"].is_string() ||
                        !c.contains("args") || !c["args"].is_array()) {
                        refuseSearch("a case needs a function name and an args list");
                    }
                    naab::vm::VM::ContractSearchCase sc;
                    sc.function = c["function"].get<std::string>();
                    for (const auto& a : c["args"]) sc.args_json.push_back(a.dump());
                    contract_search_cases.push_back(std::move(sc));
                }
            } catch (const nlohmann::json::exception&) {
                refuseSearch("the cases file is not valid JSON");
            }
        }

        // Where the trusted keys are is settled here, before any program code
        // can change the environment that says so (A339).
        naab::security::TrustStore::pinStorePath();

        // Guidance connectors (https / command sources) are fetched only by a
        // process that runs a program: this is that process, and this is
        // before any program code -- so the environment snapshot taken here is
        // the operator's, not one the program's env.set changed. A lint-only
        // run executes nothing and fetches nothing.
        if (!lint_only) naab::governance::GovernanceEngine::allowExternalGuidance(true);
        // Prerequisite checks start commands, so they run only where a program
        // runs, on the same terms as the guidance connectors (A122(c)).
        if (!lint_only) naab::governance::GovernanceEngine::allowPrerequisites(true);
        // Run history (Bundle 20) is read only where a program runs: not by
        // lint, and not by the contract-search worker naab-gov patch-check
        // starts (a patched tree must not inherit refusals or write history).
        if (!lint_only && contract_search.empty())
            naab::governance::GovernanceEngine::allowRunHistory(true);

        naab::governance::GovernanceEngine shared_governance;
        // Bundle 22 PR 4: the engine-limit notices the load raises wait for
        // the run history, which says whether this project has seen them
        // (flushHeldLimitNotices() below, and on every exit path).
        if (!lint_only && contract_search.empty()) shared_governance.holdEngineLimitNotices(true);
        {
            std::error_code cwd_ec;
            (void)std::filesystem::current_path(cwd_ec);
            if (cwd_ec) {
                fprintf(stderr,
                    "Error: current working directory is unavailable (deleted or inaccessible). "
                    "Nothing was run.\n");
                fflush(nullptr);
                naab::exitProcess(4);
            }
        }
        std::error_code abs_ec;
        auto gov_abs_file = std::filesystem::absolute(filename, abs_ec);
        if (abs_ec) {
            fprintf(stderr,
                "Error: current working directory is unavailable (deleted or inaccessible). "
                "Nothing was run.\n");
            fflush(nullptr);
            naab::exitProcess(4);
        }
        auto gov_script_dir = gov_abs_file.parent_path();
        // A297: until the program starts, a refusal stopped it before anything ran.
        shared_governance.markBeforeProgram();
        bool gov_loaded = shared_governance.discoverAndLoad(gov_script_dir.string());

        // A govern.json that is FOUND and does not load (a parse error, an empty
        // file, an unresolvable extends, an array over the cap) refuses the run
        // on either engine, whatever the flags (A84). --no-governance waives only
        // a config that is not found (A78). A load failure used to read as "not
        // found" -- b998cf26 turned the parse error's throw into `return false`
        // to stop a crash -- so the refusal named no govern.json at all, and
        // --no-governance ran the program with none of the policy beside it.
        // discoverAndLoad() has printed what failed; an integrity failure keeps
        // its own exit 3 below.
        if (!gov_loaded && !naab::governance::g_governance_hard_block &&
            shared_governance.getLastError() == "cwd_unavailable") {
            fprintf(stderr,
                "Error: current working directory is unavailable (deleted or inaccessible). "
                "Nothing was run.\n");
            shared_governance.flushHeldLimitNotices();
            fflush(nullptr);
            naab::exitProcess(4);
        }
        // Only an app reads it. Somebody who set it here thinks otherwise.
        if (!in_app && std::getenv("NAAB_APP_RULES")) {
            fprintf(stderr, "[governance] NAAB_APP_RULES has no effect here: it is for one-file apps "
                            "(naab-lang build). This run has the rules of its govern.json.\n");
        }
        if (shared_governance.getLastError() == "app_rules") {
            fflush(nullptr);
            naab::exitProcess(4);   // layUserRules() has said what is wrong with the person's file
        }
        if (!gov_loaded && !naab::governance::g_governance_hard_block &&
            shared_governance.getLastError() != "not_found") {
            fprintf(stderr,
                "Error: govern.json was found but could not be loaded\n\n"
                "  Help:\n"
                "  - Fix the configuration error above. Nothing was run.\n");
            shared_governance.flushHeldLimitNotices();
            fflush(nullptr);
            naab::exitProcess(4);
        }

        // A239 (the owner's decision of 2026-11-28): govern.json asks for keyed
        // evidence -- a keyed telemetry or audit chain, signed attestations --
        // through a variable that is not set. The key would be empty, and the
        // evidence written unkeyed or unsigned without a word. Under enforce
        // the run is refused before anything runs or is written (exit 4); in
        // audit and off, one warning. "Under enforce" is judged as for
        // --tree-walk below: with --env, and with governance.default_env.
        // The setting is named, never the variable's name or value.
        // X10 (the owner's decision of 2026-12-22): the verifier reads
        // NAAB_TELEMETRY_HMAC_KEY and a run does not, so an operator who set it
        // had an unkeyed chain and nothing said so. A keyless chain without the
        // variable is `naab-lang init`'s own setup and stays quiet here; the
        // verifier says what it does not show.
        if (gov_loaded) {
            const auto& to = shared_governance.getRules().telemetry_output;
            const char* verifier_key = std::getenv("NAAB_TELEMETRY_HMAC_KEY");
            if (to.enabled && to.tamper_evidence.enabled && to.tamper_evidence.hmac_key.empty() &&
                !to.tamper_evidence.key_variable_unset && verifier_key && *verifier_key)
                fprintf(stderr,
                    "[governance] Warning: NAAB_TELEMETRY_HMAC_KEY is set, but only the verifier reads it:\n"
                    "  this run's telemetry chain is written unkeyed. To key it, name the variable in\n"
                    "  telemetry.tamper_evidence.hmac_key_env.\n");
        }
        if (gov_loaded) {
            const auto unset = shared_governance.unsetKeyVariableSettings();
            if (!unset.empty()) {
                using naab::governance::GovernanceMode;
                const std::string& default_env = shared_governance.getRules().default_env;
                const bool enforced =
                    shared_governance.modeUnderEnvironment(governance_env) == GovernanceMode::ENFORCE ||
                    shared_governance.modeUnderEnvironment(
                        governance_env.empty() ? default_env : governance_env) == GovernanceMode::ENFORCE;
                std::string names;
                for (const auto& u : unset) names += "    " + u + "\n";
                if (enforced) {
                    fprintf(stderr,
                        "Error: govern.json asks for keyed evidence, and the key is not set\n\n"
                        "  Got: a key setting whose variable is not set:\n%s"
                        "  Expected: the variable set to the key before the run\n\n"
                        "  Help:\n"
                        "  - Without the key the evidence would be written unkeyed or\n"
                        "    unsigned, or posted to the webhook without its credential.\n"
                        "    Nothing was run.\n"
                        "  - Set the variable the setting names (for signing, to the path\n"
                        "    of the key file), or remove the setting from govern.json.\n",
                        names.c_str());
                    shared_governance.flushHeldLimitNotices();
                    fflush(nullptr);
                    naab::exitProcess(4);
                }
                fprintf(stderr,
                    "[governance] Warning: a key setting names a variable that is not set,\n"
                    "  so its evidence is written unkeyed or unsigned, or posted without\n"
                    "  its credential, in this run:\n%s",
                    names.c_str());
            }
        }

        // Replay the caller's earlier events before anything runs. Unreadable
        // history refuses the run: running without it would under-detect.
        if (!event_seed.empty() && gov_loaded &&
            !shared_governance.seedSequenceEvents(event_seed)) {
            fprintf(stderr, "Error: event history could not be read\n");
            shared_governance.flushHeldLimitNotices();
            fflush(nullptr);
            naab::exitProcess(4);
        }

        // Run history (Bundle 20): what earlier runs refused, before compile.
        // Reads nothing unless it was allowed above and telemetry's chain is on.
        if (gov_loaded) shared_governance.loadRunHistory();
        shared_governance.flushHeldLimitNotices();

        // naab-lang mcp's naab_guidance worker: everything above is the run's
        // own startup (the config and every refusal of it, the history the
        // `history` source is built from, the guidance connectors); it pulls
        // guidance instead of running a program.
        if (guidance_pull) {
            if (lint_only || !contract_search.empty()) {
                fprintf(stderr, "Error: --guidance-pull runs no program; it takes no other worker mode\n");
                fflush(nullptr);
                naab::exitProcess(4);
            }
            if (!gov_loaded && naab::governance::g_governance_hard_block) {
                fprintf(stderr,
                    "[governance] INTEGRITY BLOCK: Governance configuration is tamper-protected.\n"
                    "  Execution is blocked. Only the project owner can authorize changes.\n");
                fflush(nullptr);
                naab::exitProcess(3);
            }
            // Read the history, never write it: a carry from this run would
            // age every remembered refusal by one unseen run.
            shared_governance.keepRunHistoryReadOnly();
            const int rc = runGuidancePullWorker(shared_governance, gov_loaded, filename);
            fflush(nullptr);
            naab::exitProcess(rc);
        }

        // Pre-flight authority — persists to VM-path check below
        bool _has_authority = false;

        // Pre-flight: blocked_flags enforcement for BOTH execution paths
        // Must run before interpreter.disableGovernance() which skips tree-walker governance entirely
        {

            if (!gov_loaded && naab::governance::g_governance_hard_block) {
                // The person who runs an app has no project and no owner to ask. What
                // refused it has said why, and what they can do.
                fprintf(stderr, "%s", in_app
                    ? "[app] It was not started.\n"
                    : "[governance] INTEGRITY BLOCK: Governance configuration is tamper-protected.\n"
                      "  Execution is blocked. Only the project owner can authorize changes.\n");
                fflush(stderr);
                naab::exitProcess(3);
            }

            if (gov_loaded && shared_governance.isActive()) {
                const char* _govern_key = std::getenv("NAAB_GOVERN_KEY");
                const char* _signing_key = std::getenv("NAAB_SIGNING_KEY");
                // F1: Validate key against project's signature — not just existence
                // _has_authority declared in outer scope for VM-path reuse
                {
                    std::string gov_dir = shared_governance.getGovernDir();
                    std::string gov_path = gov_dir + "/govern.json";
                    if (!gov_dir.empty() && naab::project::isSigned(gov_path)) {
                        const auto gov_text = naab::project::readText(gov_path);
                        const auto sig_text = naab::project::readText(gov_path + ".sig");
                        if (gov_text && sig_text) {
                            const std::string& content = *gov_text;
                            std::string stored_sig = *sig_text;
                            // Trim trailing newlines from sig
                            while (!stored_sig.empty() && (stored_sig.back() == '\n' || stored_sig.back() == '\r'))
                                stored_sig.pop_back();

                            if (_signing_key && *_signing_key) {
                                // Ed25519: authority is holding the trusted PRIVATE key
                                // that signed this file. This used to hand the key file to
                                // ed25519Verify(), which reads only a public key, and to
                                // take "<sig>:<ts>" as the signature -- so the owner's key
                                // never worked and the public key unlocked a file signed
                                // without a timestamp (tests/security/test_flag_authority.sh).
                                _has_authority = naab::governance::GovernanceEngine::
                                    signingKeySignedContent(content, stored_sig);
                            } else if (_govern_key && *_govern_key) {
                                // Legacy HMAC: verify key produces matching sig
                                std::string expected_hmac = naab::security::CryptoUtils::hmacSha256(
                                    content, std::string(_govern_key));
                                // Sig format: "hmac:<hex>" or raw hex (legacy)
                                std::string sig_value = stored_sig;
                                if (sig_value.rfind("hmac:", 0) == 0)
                                    sig_value = sig_value.substr(5);
                                _has_authority = naab::security::CryptoUtils::constantTimeCompare(
                                    expected_hmac, sig_value);
                            }
                        }
                    }
                    // No .sig file = unsigned project — key has nothing to validate against
                }
                if (!_has_authority) {
                    auto checkBlocked = [&](const std::string& flag, bool was_used) {
                        if (was_used && shared_governance.isBlockedFlag(flag)) {
                            fprintf(stderr,
                                "[governance] INTEGRITY BLOCK: flag '%s' is locked by the project owner.\n"
                                "  This flag is listed in integrity.blocked_flags in govern.json.\n"
                                "  Help: Remove '%s' from your command to proceed.\n"
                                "  The project owner has restricted this flag to prevent governance bypass.\n"
                                "  To modify governance settings, contact the project owner.\n",
                                flag.c_str(), flag.c_str());
                            naab::governance::g_governance_hard_block = true;
                        }
                    };
                    checkBlocked("--no-governance", no_governance);
                    checkBlocked("--tree-walk", !use_vm);
                    checkBlocked("--drift-baseline-save", drift_baseline_save);
                    checkBlocked("--governance-override", governance_override);
                    checkBlocked("--governance-baseline-save", governance_baseline_save);

                    // The five calls above cover the flags with a parsed bool; the
                    // rest of the owner's list is judged here (A13).
                    refuseLockedFlags(shared_governance, naab_args_end, argv);

                    // Gap 13/16: In enforce mode with a signed govern.json,
                    // --no-governance and --governance-override are implicitly blocked
                    // even without blocked_flags. This prevents LLMs from bypassing
                    // governance on projects that forgot to configure blocked_flags.
                    // Only applies when govern.json.sig exists (signed = project owner
                    // cares about integrity). Unsigned configs remain permissive for dev/test.
                    if (shared_governance.getMode() == naab::governance::GovernanceMode::ENFORCE) {
                        std::string gov_dir = shared_governance.getGovernDir();
                        bool config_is_signed = !gov_dir.empty() &&
                            naab::project::isSigned(gov_dir + "/govern.json");
                        if (config_is_signed) {
                            auto implicitBlock = [&](const std::string& flag, bool was_used) {
                                if (was_used && !shared_governance.isBlockedFlag(flag)) {
                                    fprintf(stderr,
                                        "[governance] INTEGRITY BLOCK: flag '%s' is not allowed.\n"
                                        "  This project's govern.json is signed — bypass flags are\n"
                                        "  implicitly blocked to prevent governance evasion.\n"
                                        "  Help: Remove '%s' from your command.\n",
                                        flag.c_str(), flag.c_str());
                                    naab::governance::g_governance_hard_block = true;
                                }
                            };
                            implicitBlock("--no-governance", no_governance);
                            implicitBlock("--governance-override", governance_override);
                        }
                    }
                    if (naab::governance::g_governance_hard_block) {
                        fflush(stdout); fflush(stderr);
                        naab::exitProcess(3);
                    }
                }
            }
            // Reset for actual governance loading in VM/tree-walker path
            naab::governance::g_governance_hard_block = false;
        }

        // Under enforce the program runs on the VM (owner's decision
        // 2026-10-25). The tree-walker is a second implementation of the same
        // rules and has fallen behind more than once (B11, A55, A57, A43(a)),
        // so a run's governance must not depend on which engine a command line
        // picked. "Under enforce" is judged with --env laid over the config,
        // and with governance.default_env too: the VM applies default_env and
        // the tree-walker does not, so if either resolution is enforce, one
        // engine would have enforced. Exit 4, before anything runs.
        // A70(d), A293: no govern.json found -- the same refusals as the VM.
        if (!use_vm && !gov_loaded && !naab::governance::g_governance_hard_block) {
            const int missing_rc = missingConfigExit(gov_script_dir, require_governance, no_governance);
            if (missing_rc != -1) {
                shared_governance.flushHeldLimitNotices();
                fflush(nullptr);
                naab::exitProcess(missing_rc);
            }
        }
        if (!use_vm && gov_loaded) {
            using naab::governance::GovernanceMode;
            const std::string& default_env = shared_governance.getRules().default_env;
            const bool enforced =
                shared_governance.modeUnderEnvironment(governance_env) == GovernanceMode::ENFORCE ||
                shared_governance.modeUnderEnvironment(
                    governance_env.empty() ? default_env : governance_env) == GovernanceMode::ENFORCE;
            if (enforced) {
                fprintf(stderr,
                    "Error: --tree-walk cannot run under this project's governance\n\n"
                    "  Got: --tree-walk, with govern.json in mode enforce\n"
                    "  Expected: the default engine\n\n"
                    "  Help:\n"
                    "  - Under enforce, programs run on the default engine, which applies\n"
                    "    the whole policy. Nothing was run.\n"
                    "  - Remove --tree-walk from the command.\n");
                fflush(nullptr);
                naab::exitProcess(4);
            }
            // requires/ensures are compiled into the VM's code (Bundle 11);
            // the tree-walker evaluates none, so say so rather than let an
            // audit run read as checked.
            for (const auto& [fname, fc] : shared_governance.getRules().contracts.functions) {
                if (!fc.requires_clauses.empty() || !fc.ensures_clauses.empty()) {
                    fprintf(stderr,
                        "[governance] Note: contract clauses (requires/ensures) are checked by the\n"
                        "  default engine only; --tree-walk does not evaluate them in this run.\n");
                    break;
                }
            }
        }

        try {
            // Read source file
            std::string source = read_file(filename);

            // Bundle 22 PR 3, item 3: at a taint refusal, the static value flow
            // ending at the refused line, from the analysis `naab-gov taint`
            // runs over exactly this text (never a re-read of the file, A45).
            // Display only; "" where the report finds no value flow there.
            naab::governance::GovernanceEngine::setTaintPathProvider(
                [prog_text = source, prog_path = filename](
                    const naab::governance::GovernanceEngine& eng, const std::string& file,
                    int line, const std::string& sink) -> std::string {
                    namespace fs = std::filesystem;
                    if (!file.empty() && fs::path(file).filename() != fs::path(prog_path).filename())
                        return "";
                    naab::lexer::Lexer lex(prog_text);
                    auto toks = lex.tokenize();
                    naab::parser::Parser parser(toks);
                    parser.setSource(prog_text, prog_path);
                    auto program = parser.parseProgram();
                    if (!program) return "";
                    naab::taint::FlowPolicy policy;
                    policy.is_source = [&eng](const std::string& n) { return eng.isTaintSource(n); };
                    policy.is_sanitizer = [&eng](const std::string& n) { return eng.isSanitizer(n); };
                    policy.is_sink = [&eng](const std::string& n) { return eng.isTaintSink(n); };
                    naab::stdlib::StdLib lib;
                    policy.is_stdlib_module = [&lib](const std::string& n) { return lib.hasModule(n); };
                    const auto report = naab::taint::analyzeProgram(*program, policy);
                    for (const auto& f : report.findings) {
                        if (f.kind != naab::taint::FlowFinding::Kind::Value || f.line != line) continue;
                        if (!sink.empty() && sink.rfind(f.sink, 0) != 0 && f.sink.rfind(sink, 0) != 0)
                            continue;
                        std::string out = "  Where the untrusted data comes from (NAAb's static report of this "
                                          "program, not a trace of the run):\n    " +
                                          f.origin + " reaches '" + f.sink + "' at line " +
                                          std::to_string(f.line);
                        if (!f.function.empty() && f.function != "main") out += ", in function " + f.function;
                        if (!f.via.empty()) out += ", " + f.via;
                        return out + "\n";
                    }
                    return "";
                });

            // The signed capability manifest (Bundle 11 PR 2): judged against
            // this text, before anything of the program runs and before the
            // sandbox is synced from the rules it narrows. --lint-only runs
            // nothing, so it is not asked for one.
            if (gov_loaded && !lint_only && !shared_governance.getRules().lint_only_config) {
                try {
                    shared_governance.requireCapabilityManifest(filename, source);
                } catch (const naab::governance::GovernanceHardError&) {
                    shared_governance.writeReports();
                    captureRefusalClosing(&shared_governance);   // A174
                    throw;
                }
            }

            // Lex
            naab::lexer::Lexer lexer(source);
            auto tokens = lexer.tokenize();

            // Interpret
            naab::interpreter::Interpreter interpreter;
            interpreter.setVerboseMode(verbose);
            interpreter.setProfileMode(profile);
            interpreter.setExplainMode(explain);
            interpreter.setScriptArgs(script_args);  // ISS-028: Pass script arguments
            // govern.json is the source of truth; a CLI flag may tighten, never
            // loosen -- the same rule --sandbox-level and --timeout already follow.
            // So --no-governance does NOT disable the engine here. It keeps the one
            // job nothing else can do: waiving the "no govern.json found" hard error,
            // since require_governance defaults TRUE (see global_require_governance
            // above), so a program with no config cannot run without it.
            //
            // This mirrors the VM path, which has never honoured the flag as an off
            // switch -- the tree-walker was the last place a CLI flag could disable
            // governance wholesale, which made the VM's hardening one flag deep:
            // `--tree-walk --no-governance` walked past a HARD block that
            // `--no-governance` alone was refused.
            //
            // Note disableGovernance() reset governance_, and setSourceCode()'s
            // config-load block is gated on `if (governance_ && ...)`, so it also
            // suppressed that block's stderr banners as a side effect. With the
            // engine alive those banners now appear on tree-walk runs. That is
            // cosmetic, not enforcement.
            if (!no_governance && governance_override) {
                interpreter.setGovernanceOverride(true);
            }
            if (require_governance && !no_governance) {
                interpreter.setRequireGovernance(true);
            }
            interpreter.setGovernanceVerbose(governance_verbose);
            interpreter.setGCThreshold(gc_threshold);

            // Phase 4.2: Enable interactive debugger
            if (debug) {
                auto debugger = std::make_shared<naab::debugger::Debugger>();
                debugger->setActive(true);
                interpreter.setDebugger(debugger);

                // Set breakpoint callback with interactive command loop
                // Bug 5: Capture debugger by value (copy shared_ptr) instead of by reference
                debugger->setBreakpointCallback([&interpreter, debugger](
                    const naab::debugger::Breakpoint& bp,
                    const naab::debugger::CallFrame& frame) {

                    fprintf(stderr, "\n[naab-debug] Hit breakpoint #%d at %s\n",
                            bp.id, bp.location.c_str());
                    if (!frame.function_name.empty()) {
                        fprintf(stderr, "  in function: %s\n", frame.function_name.c_str());
                    }

                    // Interactive command loop
                    while (true) {
                        fprintf(stderr, "(naab-debug) ");
                        fflush(stderr);

                        std::string cmd;
                        if (!std::getline(std::cin, cmd)) {
                            // EOF — quit
                            fprintf(stderr, "[naab-debug] EOF, quitting.\n");
                            std::exit(0);
                        }

                        // Trim whitespace
                        size_t start = cmd.find_first_not_of(" \t");
                        if (start == std::string::npos) continue;
                        cmd = cmd.substr(start);

                        if (cmd == "c" || cmd == "continue") {
                            debugger->resume();
                            break;
                        } else if (cmd == "s" || cmd == "step") {
                            debugger->step(naab::debugger::StepMode::INTO);
                            break;
                        } else if (cmd == "n" || cmd == "next") {
                            debugger->step(naab::debugger::StepMode::OVER);
                            break;
                        } else if (cmd == "o" || cmd == "out") {
                            debugger->step(naab::debugger::StepMode::OUT);
                            break;
                        } else if (cmd == "q" || cmd == "quit") {
                            fprintf(stderr, "[naab-debug] Quitting.\n");
                            std::exit(0);
                        } else if (cmd == "v" || cmd == "vars") {
                            auto vars = interpreter.getCurrentScopeVariables();
                            if (vars.empty()) {
                                fprintf(stderr, "  (no variables in scope)\n");
                            } else {
                                for (const auto& [name, val] : vars) {
                                    if (val.isNull()) continue;
                                    // Skip module markers (both types)
                                    if (val.isString()) {
                                        const auto& s = val.asString();
                                        if (s.size() >= 18 && s.substr(0, 18) == "__stdlib_module__:") continue;
                                        if (s.size() >= 10 && s.substr(0, 10) == "__module__:") continue;
                                    }
                                    // Skip functions
                                    if (val.isFunction()) continue;
                                    fprintf(stderr, "  %s = %s\n", name.c_str(), val.toString().c_str());
                                }
                            }
                        } else if (cmd == "bt" || cmd == "backtrace") {
                            auto stack = debugger->getCallStack();
                            if (stack.empty()) {
                                fprintf(stderr, "  (empty call stack)\n");
                            } else {
                                for (int i = static_cast<int>(stack.size()) - 1; i >= 0; --i) {
                                    size_t si = static_cast<size_t>(i);
                                    fprintf(stderr, "  #%d %s at %s\n",
                                            static_cast<int>(stack.size()) - 1 - i,
                                            stack[si].function_name.c_str(),
                                            stack[si].source_location.c_str());
                                }
                            }
                        } else if (cmd.size() > 2 && cmd[0] == 'p' && cmd[1] == ' ') {
                            // p <variable> — print variable value
                            std::string var_name = cmd.substr(2);
                            size_t vs = var_name.find_first_not_of(" \t");
                            if (vs != std::string::npos) var_name = var_name.substr(vs);
                            auto vars = interpreter.getCurrentScopeVariables();
                            auto it = vars.find(var_name);
                            if (it != vars.end() && !it->second.isNull()) {
                                fprintf(stderr, "  %s = %s\n", var_name.c_str(), it->second.toString().c_str());
                            } else {
                                fprintf(stderr, "  Variable '%s' not found in scope\n", var_name.c_str());
                            }
                        } else if (cmd.size() > 2 && cmd[0] == 'b' && cmd[1] == ' ') {
                            // b <file>:<line> — set breakpoint
                            std::string loc = cmd.substr(2);
                            size_t ls = loc.find_first_not_of(" \t");
                            if (ls != std::string::npos) loc = loc.substr(ls);
                            int bp_id = debugger->setBreakpoint(loc);
                            fprintf(stderr, "  Breakpoint #%d set at %s\n", bp_id, loc.c_str());
                        } else if (cmd.size() > 2 && cmd[0] == 'w' && cmd[1] == ' ') {
                            // w <expr> — add watch
                            std::string expr = cmd.substr(2);
                            size_t es = expr.find_first_not_of(" \t");
                            if (es != std::string::npos) expr = expr.substr(es);
                            int w_id = debugger->addWatch(expr);
                            fprintf(stderr, "  Watch #%d added: %s\n", w_id, expr.c_str());
                        } else if (cmd == "h" || cmd == "help") {
                            fprintf(stderr,
                                "  c(ontinue)     Continue to next breakpoint\n"
                                "  s(tep)         Step into\n"
                                "  n(ext)         Step over\n"
                                "  o(ut)          Step out\n"
                                "  p <var>        Print variable\n"
                                "  v(ars)         Show all variables\n"
                                "  bt             Backtrace\n"
                                "  b <file>:<ln>  Set breakpoint\n"
                                "  w <expr>       Add watch\n"
                                "  q(uit)         Quit\n"
                            );
                        } else {
                            fprintf(stderr, "  Unknown command: %s (type 'h' for help)\n", cmd.c_str());
                        }
                    }
                });

                // Bug 13: Push initial frame so step-INTO has a frame for the callback
                naab::debugger::CallFrame main_frame("main", filename + ":1", 0);
                debugger->pushFrame(main_frame);

                // Start in step mode so we break at first statement
                debugger->step(naab::debugger::StepMode::INTO);

                fprintf(stderr, "[naab-debug] Debugger attached. Will break at first statement.\n"
                                "  Commands: c(ontinue) s(tep) n(ext) o(ut) p <var> v(ars) bt q(uit)\n"
                                "  Set breakpoints: b <file>:<line>\n");
            }

            // Parse
            interpreter.profileStart("Parsing");
            naab::parser::Parser parser(tokens);
            parser.setSource(source, filename);  // Phase 3.1: Set source for AST location tracking
            auto program = parser.parseProgram();
            interpreter.profileEnd("Parsing");

            // Type checking pass (advisory by default, strict with --strict-types)
            if (strict_types || verbose) {
                naab::typecheck::TypeChecker type_checker;
                // Non-owning shared_ptr — type checker only reads the AST
                auto program_ptr = std::shared_ptr<naab::ast::Program>(program.get(), [](naab::ast::Program*){});
                auto type_errors = type_checker.check(program_ptr);
                if (!type_errors.empty()) {
                    if (strict_types) {
                        naab::safePrint(stderr, "Type check failed ({} error{}):\n",
                            type_errors.size(), type_errors.size() == 1 ? "" : "s");
                        for (const auto& err : type_errors) {
                            naab::safePrint(stderr, "  {}\n", err.toString());
                        }
                        fflush(stderr);
                        naab::exitProcess(1);
                    } else if (verbose) {
                        naab::safePrint(stderr, "[typecheck] {} warning{}:\n",
                            type_errors.size(), type_errors.size() == 1 ? "" : "s");
                        for (const auto& err : type_errors) {
                            naab::safePrint(stderr, "  {}\n", err.toString());
                        }
                    }
                }
            }

            // Phase 3.1: Set source code for enhanced error messages
            // Skip for VM path — VM has its own governance setup
            if (!use_vm) {
                interpreter.setSourceCode(source, filename);
            }

            // CLI governance overrides (after govern.json is loaded)
            // VM mode handles its own governance setup
            if (!use_vm) {
                auto* gov = interpreter.getGovernance();
                if (gov) {
                    // Agent identity
                    gov->setAgentId(agent_id);
                    gov->applyAgentRole();
                    // Feature 5: Apply environment overrides
                    if (!governance_env.empty()) {
                        gov->applyEnvironment(governance_env);
                    }
                    // Output destinations: a CLI flag first, else govern.json's
                    // governance.telemetry / governance.report_* (only the CLI
                    // reads those; this branch used to skip them, so they did
                    // nothing under --tree-walk). After the environment
                    // overlay, which may set report paths, so these win as
                    // before. Recorded, so a reload keeps them.
                    const auto& gr = gov->getRules();
                    naab::governance::StartupOutputs outs;
                    outs.telemetry_path = !governance_telemetry_path.empty() ? governance_telemetry_path : gr.telemetry_path;
                    outs.report_json = !governance_report_json.empty() ? governance_report_json : gr.report_json;
                    outs.report_sarif = !governance_report_sarif.empty() ? governance_report_sarif : gr.report_sarif;
                    outs.report_junit = !governance_report_junit.empty() ? governance_report_junit : gr.report_junit;
                    if (!outs.empty()) gov->setStartupOutputs(outs);
                    // Baselines flags, or govern.json's governance.record_/
                    // check_baselines as on the VM. Applied whether or not a
                    // report flag is given: they used to share an `if` with the
                    // report flags, from when that block also set the report
                    // paths. Recorded, so a reload keeps them (A37).
                    const bool rec_bl = governance_record_baselines || gr.record_baselines;
                    const bool chk_bl = governance_check_baselines || gr.check_baselines;
                    if (rec_bl || chk_bl) gov->setStartupBaselineFlags(rec_bl, chk_bl);
                }
            }

            // V-SC-004: lock-check is a pre-execution security gate, not a post-run report.
            // Must halt before any user code runs if the lockfile is invalid or runtime has drifted.
            if (lock_check) {
                std::string lf_path_precheck = lock_path;
                if (lf_path_precheck.empty()) {
                    auto script_dir_pc = std::filesystem::absolute(filename).parent_path().string();
                    lf_path_precheck = naab::discoverLockfilePath(script_dir_pc);
                    if (lf_path_precheck.empty()) {
                        lf_path_precheck = std::filesystem::absolute(filename).parent_path().string()
                                          + "/.naab/naab.lock";
                    }
                }
                if (!naab::Lockfile::verifySignature(lf_path_precheck)) {
                    fprintf(stderr, "[lock] TAMPER DETECTED: lockfile signature mismatch.\n"
                                    "  The lockfile may have been modified by an attacker.\n"
                                    "  Re-run with --lock to regenerate: naab-lang --lock %s\n",
                                    filename.c_str());
                    fflush(stderr);
                    naab::exitProcess(1);
                }
                // Only the runtimes the lockfile records: checkDrift() ignores
                // the rest, and a subprocess runtime answers by running its
                // binary -- probing every installed toolchain on every run of
                // a locked project would cost a process each.
                auto& lang_registry_pc = naab::runtime::LanguageRegistry::instance();
                naab::Lockfile lf_pc = naab::Lockfile::load(lf_path_precheck);
                std::unordered_map<std::string, std::string> observed_pc;
                naab::runtime::ScopedRuntimeVersionProbe probing;  // a lockfile records real versions
                for (const auto& e : lf_pc.runtimes) {
                    std::string ver = lang_registry_pc.runtimeVersion(e.language);
                    if (!ver.empty()) observed_pc[e.language] = ver;
                }
                auto drifts_pc = lf_pc.checkDrift(observed_pc);
                if (!drifts_pc.empty()) {
                    for (const auto& d : drifts_pc) {
                        fprintf(stderr, "[lock] DRIFT: %s\n", d.c_str());
                    }
                    fprintf(stderr, "[lock] Runtime versions differ from lockfile.\n"
                                    "  Run with --lock to update: naab-lang --lock %s\n",
                                    filename.c_str());
                    fflush(stdout); fflush(stderr);
                    naab::exitProcess(1);
                } else if (verbose) {
                    fprintf(stderr, "[lock] All runtime versions match lockfile.\n");
                }
            }

            size_t vm_allocation_count = 0;  // S7: capture VM alloc count for --gc-stats
            // --gc-stats on the VM reports the VM's collector. It printed the
            // idle tree-walker's count, which is 0 on the default engine, and
            // printed cleared values under "Collections run".
            size_t vm_gc_runs = 0, vm_gc_deferred = 0, vm_gc_collected = 0;
            if (use_vm) {
                // Governance: reuse shared_governance loaded before preflight (no TOCTOU)
                auto& vm_governance = shared_governance;
                // A116: the run's engine is the current one from here, before
                // the static phase and compile. It used to become current only
                // just before execute(), so every check reached through
                // getCurrent() while the VM compiled -- the module loader's read
                // gates, a plugin's stdlib calls, agent review's dispatch
                // settings -- asked the tree-walker Interpreter's own engine,
                // which never loaded the config (its constructor, above, makes
                // it current). Governance plugin files are exempted explicitly
                // instead (GovernanceEngine::loadPlugins()).
                if (gov_loaded) naab::governance::GovernanceEngine::setCurrent(&vm_governance);
                auto script_dir = std::filesystem::absolute(filename).parent_path();
                // Integrity: if signature verification failed, hard block immediately
                if (!gov_loaded && naab::governance::g_governance_hard_block) {
                    fprintf(stderr,
                        "[governance] INTEGRITY BLOCK: Governance configuration is tamper-protected and\n"
                        "  cannot be loaded without the correct signing key. Execution is blocked.\n"
                        "  This is by design — do not attempt to modify, delete, or recreate govern.json\n"
                        "  or its .sig file. Only the project owner can authorize changes.\n");
                    fflush(stderr);
                    naab::exitProcess(3);
                }
                // --no-governance waives the "no govern.json found" requirement
                // below; it does not waive this check. Governance artifacts mean
                // a config was here, and deleting it then passing the flag is the
                // route F2 exists to close (.naab_cache/ is written only beside a
                // loaded govern.json).
                if (!gov_loaded) {
                    const int missing_rc = missingConfigExit(script_dir, require_governance, no_governance);
                    if (missing_rc == 3) naab::exitProcess(3);
                    if (missing_rc == 4) return 4;
                    if (!global_quiet && !no_governance) {
                        fprintf(stderr,
                            "[governance] Warning: No govern.json found in '%s' or any parent directory.\n"
                            "  Running WITHOUT governance restrictions.\n"
                            "  To enforce governance, create a govern.json or use --require-governance.\n",
                            script_dir.string().c_str());
                    }
                }
                if (gov_loaded) {
                    // Schema validation warnings (only when governance is active)
                    if (!no_governance) {
                        for (const auto& w : vm_governance.unknownKeyWarnings()) {
                            fprintf(stderr, "%s\n", w.c_str());
                        }
                    }
                    // Apply govern.json behavior settings, then let CLI flags override
                    const auto& rules = vm_governance.getRules();
                    // Check quiet early so it suppresses the "Loaded" message
                    if (rules.quiet_config && !global_quiet) global_quiet = true;
                    auto mode = vm_governance.getMode();
                    std::string mode_str = (mode == naab::governance::GovernanceMode::ENFORCE) ? "enforce"
                                         : (mode == naab::governance::GovernanceMode::AUDIT)   ? "audit"
                                         : "off";
                    if (!global_quiet && in_app) {
                        fprintf(stderr, "[governance] Loaded: the rules inside this app (mode: %s)\n",
                                mode_str.c_str());
                    } else if (!global_quiet) {
                        fprintf(stderr, "[governance] Loaded: %s (mode: %s)\n",
                                vm_governance.getLoadedPath().c_str(), mode_str.c_str());
                    }
                    if (rules.verbose && !governance_verbose) governance_verbose = true;
                    if (rules.dashboard && !governance_dashboard) governance_dashboard = true;
                    if (rules.baseline_save && !governance_baseline_save) governance_baseline_save = true;
                    if (rules.allow_override && !governance_override) governance_override = true;
                    if (rules.lint_only_config && !lint_only) lint_only = true;
                    // Category A: remaining governance behavior
                    if (rules.record_baselines && !governance_record_baselines) governance_record_baselines = true;
                    if (rules.check_baselines && !governance_check_baselines) governance_check_baselines = true;
                    // quiet already applied above (before Loaded message)
                    if (rules.no_color_config && !no_color) no_color = true;
                    if (!rules.report_json.empty() && governance_report_json.empty()) governance_report_json = rules.report_json;
                    if (!rules.report_sarif.empty() && governance_report_sarif.empty()) governance_report_sarif = rules.report_sarif;
                    if (!rules.report_junit.empty() && governance_report_junit.empty()) governance_report_junit = rules.report_junit;
                    if (!rules.default_env.empty() && governance_env.empty()) governance_env = rules.default_env;
                    // Category B: runtime limits -- a flag may only lower a configured one
                    applyConfiguredRunLimits(rules, timeout, timeout_from_flag,
                                             memory_limit, memory_from_flag);
                    if (rules.runtime.gc_threshold != 5000 && gc_threshold == 5000) gc_threshold = rules.runtime.gc_threshold;
                    if (rules.runtime.gc_stats && !gc_stats) gc_stats = true;
                    // Category C: security
                    bool sandbox_level_changed = false;
                    // A13, same change as applyGovernanceSandbox -- the two must
                    // agree or test_sandbox_engine_parity.sh fails.
                    warnUnknownConfiguredSandboxLevel(rules.sandbox_level_config);
                    if (naab::runlimits::configuredLevelApplies(rules.sandbox_level_config,
                                                                sandbox_level)) {
                        sandbox_level = rules.sandbox_level_config;
                        sandbox_level_changed = true;
                        // Rebuild security_config from govern.json-specified level
                        if (sandbox_level == "restricted") {
                            security_config = naab::security::SandboxConfig::fromPermissionLevel(
                                naab::security::PermissionLevel::RESTRICTED);
                        } else if (sandbox_level == "standard") {
                            security_config = createEnterpriseConfig();
                        } else if (sandbox_level == "elevated") {
                            security_config = naab::security::SandboxConfig::fromPermissionLevel(
                                naab::security::PermissionLevel::ELEVATED);
                        }
                        security_config.max_cpu_seconds = timeout;
                        security_config.max_memory_mb = memory_limit;
                    }
                    // Fail-closed: enforce mode defaults to standard sandbox (not unrestricted).
                    // A discovered govern.json applies whatever the flags say: --no-governance
                    // only waives the requirement when none is found (#244).
                    bool upgraded_to_standard = sandbox_level_changed;
                    // A level above `standard` must come from govern.json (see
                    // applyGovernanceSandbox()).
                    if (naab::runlimits::enforceClampApplies(
                            vm_governance.getMode() == naab::governance::GovernanceMode::ENFORCE,
                            rules.sandbox_level_config, sandbox_level)) {
                        const std::string clamped_from = sandbox_level;
                        sandbox_level = "standard";
                        security_config = createEnterpriseConfig();
                        security_config.max_cpu_seconds = timeout;
                        security_config.max_memory_mb = memory_limit;
                        upgraded_to_standard = true;
                        if (!in_app) naab::safePrint(stderr,   // the author's to set, and build says it
                            "[governance] Sandbox: upgraded {} → standard "
                            "(enforce mode; set security.sandbox_level in govern.json to override)\n",
                            clamped_from);
                    }
                    // The merged run limits, whether or not the level changed (they
                    // used to reach the sandbox only inside the rebuild branches above).
                    security_config.max_cpu_seconds = timeout;
                    security_config.max_memory_mb = memory_limit;
                    // Sync governance capabilities into sandbox (tighten only). This used
                    // to be skipped under --no-governance, so with a discovered config the
                    // flag still dropped shell/network/env restrictions from the sandbox.
                    {
                        syncGovernanceToSandbox(rules, security_config);
                        naab::security::SandboxManager::instance().setDefaultConfig(security_config);
                        // Update the live sandbox with governance-driven restrictions
                        auto* live_sb = naab::security::ScopedSandbox::getCurrent();
                        if (live_sb) {
                            // When governance changes sandbox level, replace the live
                            // sandbox config with the governance-specified one
                            if (upgraded_to_standard) {
                                live_sb->replaceConfig(security_config);
                            }
                            live_sb->setResourceLimits(timeout, memory_limit);
                            if (!rules.network_allowed) {
                                live_sb->setNetworkEnabled(false);
                                live_sb->removeCapability(naab::security::Capability::NET_CONNECT);
                            }
                            if (!rules.shell_allowed) {
                                live_sb->setAllowExec(false);
                                live_sb->removeCapability(naab::security::Capability::SYS_EXEC);
                                live_sb->markShellDisabledByPolicy();
                            }
                            if (!rules.capabilities.env_vars.read) {
                                live_sb->removeCapability(naab::security::Capability::SYS_ENV);
                            }
                        }
                    }
                    // Only let governance override sandbox network settings when mode != off.
                    // network_allowed defaults to true, so mode=off (no capabilities section)
                    // would otherwise always enable network — defeating --sandbox-level standard.
                    if (mode != naab::governance::GovernanceMode::OFF &&
                        (rules.allow_network_config || rules.network_allowed)) {
                        network_enabled = true;
                        // Update the active sandbox — it was created before governance loaded
                        // Must set BOTH the bool AND the NET_CONNECT capability;
                        // canConnect() checks both conditions.
                        auto* current_sandbox = naab::security::ScopedSandbox::getCurrent();
                        if (current_sandbox) {
                            current_sandbox->setNetworkEnabled(true);
                            current_sandbox->addCapability(naab::security::Capability::NET_CONNECT);
                        }
                        security_config.network_enabled = true;
                        security_config.addCapability(naab::security::Capability::NET_CONNECT);
                        naab::security::SandboxManager::instance().setDefaultConfig(security_config);
                    }
                    if (rules.strict_types_config && !strict_types) strict_types = true;
                    if (governance_override) vm_governance.setOverrideEnabled(true);
                    if (!override_reason.empty()) vm_governance.setOverrideReason(override_reason);
                    // Agent identity and telemetry
                    if (!rules.agent_id_config.empty() && agent_id == "anonymous") agent_id = rules.agent_id_config;
                    vm_governance.setAgentId(agent_id);
                    if (!rules.telemetry_path.empty() && governance_telemetry_path.empty()) governance_telemetry_path = rules.telemetry_path;
                    vm_governance.applyAgentRole();
                    // Feature 5: Apply environment overrides
                    if (!governance_env.empty()) {
                        vm_governance.applyEnvironment(governance_env);
                    }
                    // Output destinations (CLI flag, else governance.telemetry /
                    // governance.report_*, copied above), after the environment
                    // overlay as before. Recorded, so a reload keeps them.
                    {
                        naab::governance::StartupOutputs outs;
                        outs.telemetry_path = governance_telemetry_path;
                        outs.report_json = governance_report_json;
                        outs.report_sarif = governance_report_sarif;
                        outs.report_junit = governance_report_junit;
                        if (!outs.empty()) vm_governance.setStartupOutputs(outs);
                    }
                    // The baselines flags (CLI, else governance.record_/
                    // check_baselines, merged above), recorded so a reload
                    // keeps them (A37). The VM checks output baselines since
                    // A56; the check flag also turns auto_record off (A143).
                    if (governance_record_baselines || governance_check_baselines) {
                        vm_governance.setStartupBaselineFlags(governance_record_baselines,
                                                              governance_check_baselines);
                    }
                }

                // Bundle 24 PR 3: after every startup overlay (an environment
                // can raise the mode to enforce), before any program code runs.
                if (gov_loaded && !lint_only && !osConfinementPreflight(vm_governance, global_quiet)) {
                    naab::exitProcess(4);
                }

                // Integrity: check for blocked CLI flags
                // C4 fix: reuse pre-flight _has_authority (Ed25519/HMAC verified)
                // instead of bare env var presence check
                if (gov_loaded && vm_governance.isActive() && !_has_authority) {
                    // Gap 4/13/16: Implicit blocks in enforce mode (mirrors pre-flight check)
                    auto checkBlocked = [&](const std::string& flag, bool was_used) {
                        if (was_used && vm_governance.isBlockedFlag(flag)) {
                            fprintf(stderr,
                                "[governance] INTEGRITY BLOCK: flag '%s' is locked by the project owner.\n"
                                "  This flag is listed in integrity.blocked_flags in govern.json.\n"
                                "  Help: Remove '%s' from your command to proceed.\n"
                                "  The project owner has restricted this flag to prevent governance bypass.\n"
                                "  To modify governance settings, contact the project owner.\n",
                                flag.c_str(), flag.c_str());
                            naab::governance::g_governance_hard_block = true;
                        }
                    };
                    checkBlocked("--drift-baseline-save", drift_baseline_save);
                    checkBlocked("--governance-override", governance_override);
                    checkBlocked("--governance-baseline-save", governance_baseline_save);
                    checkBlocked("--no-governance", no_governance);

                    // The five calls above cover the flags with a parsed bool; the
                    // rest of the owner's list is judged here (A13).
                    refuseLockedFlags(vm_governance, naab_args_end, argv);

                    // Gap 13/16: In enforce mode with a signed govern.json,
                    // --no-governance and --governance-override are implicitly blocked
                    // even without blocked_flags. Only applies when govern.json.sig exists.
                    if (vm_governance.getMode() == naab::governance::GovernanceMode::ENFORCE) {
                        std::string gov_dir = vm_governance.getGovernDir();
                        bool config_is_signed = !gov_dir.empty() &&
                            naab::project::isSigned(gov_dir + "/govern.json");
                        if (config_is_signed) {
                            auto implicitBlock = [&](const std::string& flag, bool was_used) {
                                if (was_used && !vm_governance.isBlockedFlag(flag)) {
                                    fprintf(stderr,
                                        "[governance] INTEGRITY BLOCK: flag '%s' is not allowed.\n"
                                        "  This project's govern.json is signed — bypass flags are\n"
                                        "  implicitly blocked to prevent governance evasion.\n"
                                        "  Help: Remove '%s' from your command.\n",
                                        flag.c_str(), flag.c_str());
                                    naab::governance::g_governance_hard_block = true;
                                }
                            };
                            implicitBlock("--no-governance", no_governance);
                            implicitBlock("--governance-override", governance_override);
                        }
                    }

                    if (naab::governance::g_governance_hard_block) {
                        if (vm_governance.isActive()) {
                            vm_governance.writeReports();
                            vm_governance.printRefusalClosing();   // A174
                        }
                        fflush(stdout); fflush(stderr);
                        naab::exitProcess(3);
                    }
                }

                // Decision 26 (A192(b), Bundle 19, the owner's decision of
                // 2026-11-21): under enforce every governance plugin govern.json
                // names is loaded before anything runs, and one that is missing
                // or does not load refuses the run (exit 4), naming it. They
                // loaded lazily, at the first plugin check, and one that could
                // not load was skipped with a warning while its rules did not
                // run. Loading first also means every file a plugin reads is
                // known, and protected from the program, before the program
                // starts (decision 25). Audit and off keep the lazy load and the
                // warning.
                if (gov_loaded && vm_governance.isActive() &&
                    vm_governance.getMode() == naab::governance::GovernanceMode::ENFORCE &&
                    !vm_governance.getRules().governance_plugins.empty()) {
                    vm_governance.loadPlugins();
                    const auto plugin_failures = vm_governance.pluginLoadFailures();
                    if (!plugin_failures.empty()) {
                        fprintf(stderr, "[governance] Governance config error: %zu governance plugin%s "
                                        "could not be loaded:\n",
                                plugin_failures.size(), plugin_failures.size() == 1 ? "" : "s");
                        for (const auto& f : plugin_failures) fprintf(stderr, "  - %s\n", f.c_str());
                        fprintf(stderr, "\n  Help:\n  - A plugin's rules cannot run, so the run is refused. "
                                        "Fix or restore the plugin file. Nothing was run.\n");
                        fflush(stdout); fflush(stderr);
                        naab::exitProcess(4);
                    }
                }

                // Every static block on the VM -- the whole-source checks, the
                // intent preflight and agent review here, the per-function
                // checks inside compile() -- leaves through this one
                // write-reports-then-rethrow. It used to wrap compile() only, so
                // a whole-source block (a PII or secret literal anywhere in the
                // file) wrote no SARIF or report: the CI code-scanning channel
                // missed exactly the static blocks (A43(e)). execute() keeps its
                // own wrapper below.
                naab::vm::Compiler bc_compiler;
                naab::vm::CompiledFunction* main_fn = nullptr;
                try {
                    // VM path: whole-source checks on the entry file (secrets, PII,
                    // incomplete logic). The tree-walker runs the same helper from
                    // visit(Program), and both engines run it on every imported
                    // module -- the per-function checks never see a top-level
                    // `export let` (A31).
                    if (gov_loaded && vm_governance.isActive()) {
                        std::string sec_err = vm_governance.checkNaabSourceText(source, filename);
                        if (!sec_err.empty()) throw std::runtime_error(sec_err);
                    }

                    // Gap 15: Detect empty/comment-only main{} blocks
                    if (gov_loaded && vm_governance.isActive() && program->getMainBlock()) {
                        std::string empty_err = vm_governance.checkEmptyMain(source);
                        if (!empty_err.empty()) {
                            fprintf(stderr, "%s\n", empty_err.c_str());
                        }
                    }

                    // Preflight intent gate — verify all functions match owner-defined intent
                    // before any compilation or execution. Pattern-based (fast, no API).
                    if (gov_loaded && vm_governance.isActive()) {
                        std::string intent_err = vm_governance.preflightIntentCheck(*program, source);
                        if (!intent_err.empty()) {
                            throw std::runtime_error(intent_err);
                        }
                    }

                    // Drift detection: check structural metrics against baseline
                    if (gov_loaded && vm_governance.getRules().code_quality.drift_detection.enabled) {
                        auto drift_metrics = naab::governance::GovernanceEngine::collectDriftMetrics(
                            *program, source, filename);
                        std::string drift_err = vm_governance.checkDriftDetection(filename, drift_metrics);
                        if (!drift_err.empty()) {
                            fprintf(stderr, "%s", drift_err.c_str());
                        }
                        if (drift_baseline_save || vm_governance.getRules().code_quality.drift_detection.auto_save) {
                            vm_governance.saveDriftBaseline(filename, drift_metrics);
                        }
                    } else if (drift_baseline_save && gov_loaded) {
                        // Save baseline even if drift_detection not enabled in config
                        auto drift_metrics = naab::governance::GovernanceEngine::collectDriftMetrics(
                            *program, source, filename);
                        vm_governance.saveDriftBaseline(filename, drift_metrics);
                    }

                    // Preflight scanner: run before execution so advisories are visible
                    // even if governance blocks execution later (exit 3). It is for
                    // the author: naab-lang build runs it, an app does not.
                    if (gov_loaded && vm_governance.isActive() && !in_app) {
                        naab::scanner::ScannerEngine preflight_scanner;
                        preflight_scanner.loadConfigFromPath(vm_governance.getLoadedPath(), true);
                        if (preflight_scanner.hasConfig()) {
                            // Collect all files to scan: main file + imported modules
                            std::vector<std::string> scan_files = {filename};
                            std::filesystem::path main_dir = std::filesystem::path(filename).parent_path();
                            for (const auto& imp : program->getModuleImports()) {
                                const std::string& mp = imp->getModulePath();
                                // Skip stdlib imports (bare names without .naab extension)
                                if (mp.find('/') == std::string::npos &&
                                    mp.find('\\') == std::string::npos &&
                                    (mp.size() < 5 || mp.substr(mp.size() - 5) != ".naab")) {
                                    continue;
                                }
                                auto resolved = main_dir / mp;
                                if (std::filesystem::exists(resolved)) {
                                    scan_files.push_back(resolved.string());
                                }
                            }

                            // Every finding is shown, hard first (A322): this
                            // printed advisory ones only, so on the VM -- every
                            // enforce run -- a scanner finding at "hard" or
                            // "soft" was silent while `naab-lang --scan` failed
                            // on it. Display only: the scanner refuses nothing
                            // when a program runs (the tree-walker printed hard
                            // and soft findings the same way).
                            int counts[3] = {0, 0, 0};  // hard, soft, advisory
                            std::vector<std::pair<int, std::string>> notes;
                            for (const auto& scan_file : scan_files) {
                                auto scan_result = preflight_scanner.scan(scan_file, "auto");
                                for (const auto& issue : scan_result.issues) {
                                    const int rank = issue.level == "hard" ? 0
                                                   : issue.level == "advisory" ? 2 : 1;
                                    counts[rank]++;
                                    std::string where = fmt::format("Line {}", issue.line);
                                    if (scan_file != filename) {
                                        // Show relative path for imported files
                                        where = fmt::format("{} Line {}",
                                            std::filesystem::path(scan_file).filename().string(),
                                            issue.line);
                                    }
                                    std::string line_str = fmt::format("  - [{}] {}: {}.{} -- {}",
                                        rank == 0 ? "hard" : rank == 2 ? "advisory" : "soft",
                                        where, issue.category, issue.rule, issue.message);
                                    if (!issue.fix.empty()) {
                                        line_str += fmt::format("\n    Fix: {}", issue.fix);
                                    }
                                    notes.emplace_back(rank, std::move(line_str));
                                }
                            }
                            const int total = counts[0] + counts[1] + counts[2];
                            if (total > 0) {
                                std::stable_sort(notes.begin(), notes.end(),
                                    [](const auto& x, const auto& y) { return x.first < y.first; });
                                fprintf(stderr, "\n[scanner] Pre-flight notes (%d hard, %d soft, %d advisory):\n",
                                        counts[0], counts[1], counts[2]);
                                const size_t shown = std::min<size_t>(notes.size(), 10);
                                for (size_t k = 0; k < shown; ++k) {
                                    fprintf(stderr, "%s\n", notes[k].second.c_str());
                                }
                                if (notes.size() > shown) {
                                    fprintf(stderr, "  ... and %zu more\n", notes.size() - shown);
                                }
                                if (counts[0] > 0) {
                                    fprintf(stderr, "  The scanner refuses nothing when a program runs; "
                                                    "naab-lang --scan fails on a hard finding.\n");
                                }
                                fprintf(stderr, "\n");
                            }
                        }
                    }

                    // Store source for governance voice synthesis
                    if (gov_loaded && vm_governance.isActive()) {
                        vm_governance.setSource(source, filename);
                    }

                    // Agent review: LLM-based governance phase (if enabled in govern.json)
                    if (gov_loaded && vm_governance.isActive()) {
                        vm_governance.runAgentReview(source);
                        // Intent-specific agent findings block execution immediately
                        if (vm_governance.hasIntentBlock()) {
                            vm_governance.writeReports();
                            fflush(stdout); fflush(stderr);
                            naab::exitProcess(2);  // quality gate failure
                        }
                    }

                    // Drift detection / agent review hard block — skip execution
                    if (naab::governance::g_governance_hard_block) {
                        if (vm_governance.isActive()) {
                            vm_governance.runGovernanceVoice();
                            vm_governance.writeReports();
                            vm_governance.printRefusalClosing();   // A174
                        }
                        fflush(stdout); fflush(stderr);
                        naab::exitProcess(3);
                    }

                    // Bytecode VM path — compiler gets governance for pre-flight taint analysis
                    if (gov_loaded) bc_compiler.setGovernance(&vm_governance);
                    bc_compiler.setSourceText(source);  // the checks read what was parsed (A45)
                    if (!contract_search.empty()) bc_compiler.setOmitMainBody(true);
                    main_fn = bc_compiler.compile(*program, filename);
                } catch (...) {
                    if (vm_governance.isActive()) {
                        vm_governance.runGovernanceVoice();
                        vm_governance.writeReports();
                        captureRefusalClosing(&vm_governance);   // A174
                    }
                    throw;
                }
                if (!main_fn) {
                    throw std::runtime_error("Compilation failed: " + bc_compiler.getLastError());
                }
                if (verbose) {
                    naab::vm::disassembleChunk(main_fn->chunk, filename);
                }
                naab::vm::VM bytecode_vm;
                naab::stdlib::StdLib vm_stdlib;
                naab::modules::ModuleResolver vm_module_resolver;
                bytecode_vm.setStdlib(&vm_stdlib);
                bytecode_vm.setModuleResolver(&vm_module_resolver);
                bytecode_vm.setCurrentFile(filename);

                // ISS-028: Pass CLI args to VM env module
                bytecode_vm.setScriptArgs(script_args);
                auto env_module = vm_stdlib.getModule("env");
                if (env_module) {
                    auto* env_mod = dynamic_cast<naab::stdlib::EnvModule*>(env_module.get());
                    if (env_mod) {
                        env_mod->setArgsProvider(
                            [&script_args]() -> std::vector<std::string> {
                                return script_args;
                            }
                        );
                    }
                }

                if (gov_loaded) {
                    if (governance_verbose) bytecode_vm.setGovernanceVerbose(true);
                    bytecode_vm.setGovernance(&vm_governance);
                    naab::governance::GovernanceEngine::setCurrent(&vm_governance);
                }
                bytecode_vm.setGCThreshold(gc_threshold);  // V-RT-008

                // Profiler
                bytecode_vm.setProfileMode(profile);
                if (profile) {
                    naab::profiling::Profiler::instance().enable();
                }

                // Debugger
                std::shared_ptr<naab::debugger::Debugger> vm_debugger;
                if (debug) {
                    vm_debugger = std::make_shared<naab::debugger::Debugger>();
                    vm_debugger->setActive(true);
                    bytecode_vm.setDebugger(vm_debugger.get());

                    // Interactive command loop (same as tree-walker)
                    vm_debugger->setBreakpointCallback([&bytecode_vm, vm_debugger](
                        const naab::debugger::Breakpoint& bp,
                        const naab::debugger::CallFrame& dbg_frame) {

                        fprintf(stderr, "\n[naab-debug] Hit breakpoint #%d at %s\n",
                                bp.id, bp.location.c_str());
                        if (!dbg_frame.function_name.empty()) {
                            fprintf(stderr, "  in function: %s\n", dbg_frame.function_name.c_str());
                        }

                        while (true) {
                            fprintf(stderr, "(naab-debug) ");
                            fflush(stderr);

                            std::string cmd;
                            if (!std::getline(std::cin, cmd)) {
                                fprintf(stderr, "[naab-debug] EOF, quitting.\n");
                                std::exit(0);
                            }

                            size_t start = cmd.find_first_not_of(" \t");
                            if (start == std::string::npos) continue;
                            cmd = cmd.substr(start);

                            if (cmd == "c" || cmd == "continue") {
                                vm_debugger->resume();
                                break;
                            } else if (cmd == "s" || cmd == "step") {
                                vm_debugger->step(naab::debugger::StepMode::INTO);
                                break;
                            } else if (cmd == "n" || cmd == "next") {
                                vm_debugger->step(naab::debugger::StepMode::OVER);
                                break;
                            } else if (cmd == "o" || cmd == "out") {
                                vm_debugger->step(naab::debugger::StepMode::OUT);
                                break;
                            } else if (cmd == "q" || cmd == "quit") {
                                fprintf(stderr, "[naab-debug] Quitting.\n");
                                std::exit(0);
                            } else if (cmd == "v" || cmd == "vars") {
                                auto vars = bytecode_vm.getCurrentScopeVariables();
                                if (vars.empty()) {
                                    fprintf(stderr, "  (no variables in scope)\n");
                                } else {
                                    for (const auto& [name, val] : vars) {
                                        if (val.isNull()) continue;
                                        if (val.isString()) {
                                            const auto& s = val.asString();
                                            if (s.size() >= 18 && s.substr(0, 18) == "__stdlib_module__:") continue;
                                            if (s.size() >= 10 && s.substr(0, 10) == "__module__:") continue;
                                        }
                                        if (val.isFunction() || val.isVMClosure()) continue;
                                        fprintf(stderr, "  %s = %s\n", name.c_str(), val.toString().c_str());
                                    }
                                }
                            } else if (cmd == "bt" || cmd == "backtrace") {
                                auto stack = vm_debugger->getCallStack();
                                if (stack.empty()) {
                                    fprintf(stderr, "  (empty call stack)\n");
                                } else {
                                    for (int i = static_cast<int>(stack.size()) - 1; i >= 0; --i) {
                                        size_t si = static_cast<size_t>(i);
                                        fprintf(stderr, "  #%d %s at %s\n",
                                                static_cast<int>(stack.size()) - 1 - i,
                                                stack[si].function_name.c_str(),
                                                stack[si].source_location.c_str());
                                    }
                                }
                            } else if (cmd.size() > 2 && cmd[0] == 'p' && cmd[1] == ' ') {
                                std::string var_name = cmd.substr(2);
                                size_t vs = var_name.find_first_not_of(" \t");
                                if (vs != std::string::npos) var_name = var_name.substr(vs);
                                auto vars = bytecode_vm.getCurrentScopeVariables();
                                auto it = vars.find(var_name);
                                if (it != vars.end() && !it->second.isNull()) {
                                    fprintf(stderr, "  %s = %s\n", var_name.c_str(), it->second.toString().c_str());
                                } else {
                                    fprintf(stderr, "  Variable '%s' not found in scope\n", var_name.c_str());
                                }
                            } else if (cmd.size() > 2 && cmd[0] == 'b' && cmd[1] == ' ') {
                                std::string loc = cmd.substr(2);
                                size_t ls = loc.find_first_not_of(" \t");
                                if (ls != std::string::npos) loc = loc.substr(ls);
                                int bp_id = vm_debugger->setBreakpoint(loc);
                                fprintf(stderr, "  Breakpoint #%d set at %s\n", bp_id, loc.c_str());
                            } else if (cmd.size() > 2 && cmd[0] == 'w' && cmd[1] == ' ') {
                                std::string expr = cmd.substr(2);
                                size_t es = expr.find_first_not_of(" \t");
                                if (es != std::string::npos) expr = expr.substr(es);
                                int w_id = vm_debugger->addWatch(expr);
                                fprintf(stderr, "  Watch #%d added: %s\n", w_id, expr.c_str());
                            } else if (cmd == "h" || cmd == "help") {
                                fprintf(stderr,
                                    "  c(ontinue)     Continue to next breakpoint\n"
                                    "  s(tep)         Step into\n"
                                    "  n(ext)         Step over\n"
                                    "  o(ut)          Step out\n"
                                    "  p <var>        Print variable\n"
                                    "  v(ars)         Show all variables\n"
                                    "  bt             Backtrace\n"
                                    "  b <file>:<ln>  Set breakpoint\n"
                                    "  w <expr>       Add watch\n"
                                    "  q(uit)         Quit\n"
                                );
                            } else {
                                fprintf(stderr, "  Unknown command: %s (type 'h' for help)\n", cmd.c_str());
                            }
                        }
                    });

                    // Push initial main frame and start in step mode
                    naab::debugger::CallFrame main_frame("main", filename + ":1", 0);
                    vm_debugger->pushFrame(main_frame);
                    vm_debugger->step(naab::debugger::StepMode::INTO);

                    fprintf(stderr, "[naab-debug] Debugger attached (VM mode). Will break at first statement.\n"
                                    "  Commands: c(ontinue) s(tep) n(ext) o(ut) p <var> v(ars) bt q(uit)\n"
                                    "  Set breakpoints: b <file>:<line>\n");
                }

                // VM block imports: load blocks from UseStatements and inject into globals
                for (auto& import : program->getImports()) {
                    auto& block_registry = naab::runtime::BlockRegistry::instance();
                    if (!block_registry.isInitialized()) {
                        std::string home_dir = naab::paths::home();
                        std::string blocks_path = home_dir + "/.naab/language/blocks/library/";
                        block_registry.initialize(blocks_path);
                    }
                    auto metadata_opt = block_registry.getBlock(import->getBlockId());
                    if (metadata_opt.has_value()) {
                        auto metadata = *metadata_opt;
                        auto code = block_registry.getBlockSource(import->getBlockId());
                        auto& lang_registry = naab::runtime::LanguageRegistry::instance();
                        auto* executor = lang_registry.getExecutor(metadata.language);
                        if (executor) {
                            // Execute block code to define functions in executor context
#ifdef HAVE_QUICKJS
                            if (metadata.language == "javascript") {
                                auto* js_exec = dynamic_cast<naab::runtime::JsExecutorAdapter*>(executor);
                                if (js_exec) js_exec->execute(code, naab::runtime::JsExecutionMode::BLOCK_LIBRARY);
                            } else
#endif
#ifndef _WIN32
                            if (metadata.language == "cpp" || metadata.language == "c++") {
                                auto* cpp_exec = dynamic_cast<naab::runtime::CppExecutorAdapter*>(executor);
                                if (cpp_exec) cpp_exec->execute(code, naab::runtime::CppExecutionMode::BLOCK_LIBRARY);
                            } else
#endif
                            {
                                executor->execute(code);
                            }
                            auto block_value = std::make_shared<naab::interpreter::BlockValue>(
                                metadata, code, executor);
#ifndef _WIN32
                            // Store C++ block ID for multi-block executor sharing
                            if (metadata.language == "cpp" || metadata.language == "c++") {
                                auto* cpp_exec = dynamic_cast<naab::runtime::CppExecutorAdapter*>(executor);
                                if (cpp_exec) block_value->cpp_block_id = cpp_exec->getCurrentBlockId();
                            }
#endif
                            bytecode_vm.setGlobal(import->getAlias(),
                                naab::interpreter::NaabVal::makeBlock(block_value));
                        }
                    }
                }

                // V-LSP-005: lint-only — compile + pre-flight governance; skip execution.
                if (lint_only) {
                    if (vm_governance.isActive()) {
                        vm_governance.writeReports();
                        std::string gate = vm_governance.evaluateQualityGate();
                        if (!gate.empty()) {
                            fprintf(stderr, "%s", gate.c_str());
                            fflush(stdout); fflush(stderr);
                            naab::exitProcess(2);
                        }
                    }
                    fflush(stdout); fflush(stderr);
                    naab::exitProcess(naab::governance::g_governance_hard_block ? 3 : 0);
                }

                // CPython belongs to the thread that starts it, so it starts
                // here and not in the first block, which may be an async fn's.
                // A program that uses none never loads it.
                if (bc_compiler.usesPython()) bytecode_vm.startPython();

                // Finding A fix: arm SIGALRM for NAAb VM execution itself.
                // Previously timeout only guarded polyglot subprocesses (security_config).
                // ScopedTimeout disarms the alarm automatically on any exit path.
                naab::security::ScopedTimeout vm_timeout(timeout);

                // Set VM callbacks for tool execution during agent.send()
                // (must be set before execute so callVMFunction works in tool loops).
                // A tool runs on the VM the agent call came from -- this one, an
                // async fn's, or the one an agent.batch lent its workers -- never
                // on this one from another thread (A93, naab/thread_vm.h).
                if (vm_governance.isActive()) {
                    vm_governance.setVMCallbacks(
                        [](naab::interpreter::NaabVal fn, const std::vector<naab::interpreter::NaabVal>& args, bool taint) {
                            return naab::vm::VM::callToolOnThreadVM(std::move(fn), args, taint);
                        },
                        [&bytecode_vm]() { return bytecode_vm.getGlobals(); }
                    );
                }

                if (!contract_search.empty()) {
                    bytecode_vm.setContractSearch(std::move(contract_search_cases), event_stream_fd);
                }
                // A297: a refusal with no phase of its own is "before" until
                // the program starts and "after" once it has finished.
                vm_governance.markProgramStarted();
                try {
                    auto result = bytecode_vm.execute(main_fn);
                    (void)result;
                    // writeReports() already called inside execute() on success
                } catch (...) {
                    if (vm_governance.isActive()) {
                        vm_governance.runGovernanceVoice();
                        vm_governance.writeReports();
                        captureRefusalClosing(&vm_governance);   // A174
                    }
                    throw;
                }
                vm_governance.markProgramFinished();

                // Print profile report
                if (profile) {
                    auto report = naab::profiling::Profiler::instance().generateReport();
                    naab::safePrint(stderr, "{}", report.toString());
                }

                // Pass 2: Post-execution validation audit (VM path)
                if (vm_governance.isActive()) {
                    vm_governance.runPostExecutionAudit();
                }

                // Pass 3: Execution-based contract tests (must_produce, must_vary, etc.)
                if (vm_governance.isActive()) {
                    vm_governance.setVMCallbacks(
                        [&bytecode_vm](naab::interpreter::NaabVal fn, const std::vector<naab::interpreter::NaabVal>& args, bool taint) {
                            return bytecode_vm.callNaabFunction(fn, args, taint);
                        },
                        [&bytecode_vm]() { return bytecode_vm.getGlobals(); }
                    );
                    std::string contract_err = vm_governance.runExecutionContracts();
                    vm_governance.clearVMCallbacks();
                    if (!contract_err.empty()) {
                        fprintf(stderr, "Error: %s\n", contract_err.c_str());
                        vm_governance.writeReports();
                        vm_governance.printRefusalClosing();   // A174
                        fflush(stdout); fflush(stderr);
                        naab::exitProcess(3);
                    }
                }

                // Print governance dashboard summary
                if (governance_dashboard && vm_governance.isActive()) {
                    vm_governance.printDashboard();
                }

                // Feature 2: Quality gate check (VM path)
                if (vm_governance.isActive()) {
                    std::string gate = vm_governance.evaluateQualityGate();
                    if (!gate.empty()) {
                        fprintf(stderr, "%s", gate.c_str());
                        vm_governance.writeReports();
                        fflush(stdout); fflush(stderr);
                        naab::exitProcess(2);
                    }
                }

                // Feature 4: Baseline regression check (VM path)
                if (vm_governance.isActive()) {
                    std::string regression = vm_governance.checkGovernanceBaseline();
                    if (!regression.empty()) {
                        fprintf(stderr, "%s", regression.c_str());
                        if (vm_governance.getRules().governance_baseline.fail_on_regression) {
                            vm_governance.writeReports();
                            fflush(stdout); fflush(stderr);
                            naab::exitProcess(2);
                        }
                    }
                    if (governance_baseline_save) {
                        vm_governance.saveGovernanceBaseline();
                    }
                }

                // A195(c): write once more at the end of a clean run. execute()
                // wrote the reports when the program finished; everything
                // recorded after that -- the after-run audit, the execution
                // contracts' passes, the baseline check -- was never written to
                // telemetry or the reports. Resumes where the last write
                // stopped, so nothing is written twice.
                if (vm_governance.isActive()) {
                    vm_governance.writeReports();
                }
                vm_allocation_count = bytecode_vm.getAllocationCount();
                vm_gc_runs = bytecode_vm.gcCollectionsRun();
                vm_gc_deferred = bytecode_vm.gcCollectionsDeferred();
                vm_gc_collected = bytecode_vm.gcValuesCollected();

                // Clear dangling governance pointer before vm_governance goes out of scope
                naab::governance::GovernanceEngine::setCurrent(nullptr);
            } else {
                // govern.json sandbox settings reached only the VM path; this is
                // the tree-walker's equivalent of the block in `if (use_vm)`.
                if (gov_loaded) {
                    applyConfiguredRunLimits(shared_governance.getRules(), timeout,
                                             timeout_from_flag, memory_limit, memory_from_flag);
                }
                if (gov_loaded && shared_governance.isActive()) {
                    applyGovernanceSandbox(
                        shared_governance.getRules(), security_config, sandbox_level,
                        timeout, memory_limit,
                        shared_governance.getMode() ==
                            naab::governance::GovernanceMode::ENFORCE);
                }
                if (gov_loaded && !lint_only && !osConfinementPreflight(shared_governance, global_quiet)) {
                    naab::exitProcess(4);
                }
                // V-LSP-005: lint-only gate for tree-walker path.
                if (lint_only) {
                    auto* gov = interpreter.getGovernance();
                    if (gov) {
                        gov->writeReports();
                        std::string gate = gov->evaluateQualityGate();
                        if (!gate.empty()) {
                            fprintf(stderr, "%s", gate.c_str());
                            fflush(stdout); fflush(stderr);
                            naab::exitProcess(2);
                        }
                    }
                    fflush(stdout); fflush(stderr);
                    naab::exitProcess(naab::governance::g_governance_hard_block ? 3 : 0);
                }

                // Preflight intent gate (tree-walker path)
                // F5: Use shared_governance (loaded at startup) — interpreter's engine
                // hasn't called discoverAndLoad() yet (happens inside execute()).
                if (gov_loaded && shared_governance.isActive()) {
                    std::string intent_err = shared_governance.preflightIntentCheck(*program, source);
                    if (!intent_err.empty()) {
                        throw std::runtime_error(intent_err);
                    }
                }

                // Drift detection (tree-walker path — pre-execute)
                {
                    auto* gov = interpreter.getGovernance();
                    if (gov && gov->getRules().code_quality.drift_detection.enabled) {
                        auto drift_metrics = naab::governance::GovernanceEngine::collectDriftMetrics(
                            *program, source, filename);
                        std::string drift_err = gov->checkDriftDetection(filename, drift_metrics);
                        if (!drift_err.empty()) {
                            fprintf(stderr, "%s", drift_err.c_str());
                        }
                        if (drift_baseline_save || gov->getRules().code_quality.drift_detection.auto_save) {
                            gov->saveDriftBaseline(filename, drift_metrics);
                        }
                    } else if (drift_baseline_save) {
                        auto* gov2 = interpreter.getGovernance();
                        if (gov2) {
                            auto drift_metrics = naab::governance::GovernanceEngine::collectDriftMetrics(
                                *program, source, filename);
                            gov2->saveDriftBaseline(filename, drift_metrics);
                        }
                    }
                }

                // Store source for governance voice synthesis (tree-walker path)
                if (gov_loaded && shared_governance.isActive()) {
                    shared_governance.setSource(source, filename);
                }

                // Agent review: LLM-based governance phase (tree-walker path)
                // F5: Use shared_governance — same rationale as preflight gate above
                if (gov_loaded && shared_governance.isActive()) {
                    shared_governance.runAgentReview(source);
                    if (shared_governance.hasIntentBlock()) {
                        shared_governance.writeReports();
                        fflush(stdout); fflush(stderr);
                        naab::exitProcess(2);
                    }
                }

                // Drift detection / agent review hard block — skip execution
                if (naab::governance::g_governance_hard_block) {
                    auto* gov = interpreter.getGovernance();
                    if (gov) {
                        gov->runGovernanceVoice();
                        gov->writeReports();
                        gov->printRefusalClosing();   // A174
                    }
                    fflush(stdout); fflush(stderr);
                    naab::exitProcess(3);
                }

                // Inner try-catch: write governance reports before re-throwing.
                // The interpreter is alive here, so we can safely access it.
                // Finding A fix: arm SIGALRM for tree-walker execution (mirrors VM path above).
                naab::security::ScopedTimeout tw_timeout(timeout);

                // On success, writeReports() is already called inside execute().
                if (auto* g = interpreter.getGovernance()) g->markProgramStarted();   // A297
                try {
                    interpreter.execute(*program);
                    if (auto* g = interpreter.getGovernance()) g->markProgramFinished();
                } catch (...) {
                    // Write reports before the interpreter is destroyed
                    auto* gov = interpreter.getGovernance();
                    if (gov) {
                        // A43(a): the grouped advisory summary too. The outer
                        // catch sites flush through getCurrent(), which the
                        // interpreter's destructor has cleared by then, so on the
                        // tree-walker a fatal error dropped the summary. Flushed
                        // before writeReports(), as flushGovernanceOnFatalExit()
                        // does (the flush can record a result).
                        if (gov->isActive()) gov->flushGroupedAdvisories();
                        gov->runGovernanceVoice();
                        gov->writeReports();
                        captureRefusalClosing(gov);   // A174
                    }
                    throw;  // Re-throw to outer catch
                }

                // Apply govern.json behavior settings for tree-walker
                // (governance loads during execute(), so settings available now)
                {
                    auto* gov = interpreter.getGovernance();
                    if (gov && gov->isActive()) {
                        const auto& r = gov->getRules();
                        if (r.verbose && !governance_verbose) governance_verbose = true;
                        if (r.dashboard && !governance_dashboard) governance_dashboard = true;
                        if (r.baseline_save && !governance_baseline_save) governance_baseline_save = true;
                    }
                }

                // Pass 2: Post-execution validation audit (tree-walker path)
                {
                    auto* gov = interpreter.getGovernance();
                    if (gov && gov->isActive()) gov->runPostExecutionAudit();
                }

                // Pass 3: Execution-based contract tests (must_produce, must_vary, etc.)
                {
                    auto* gov = interpreter.getGovernance();
                    if (gov && gov->isActive()) {
                        std::string contract_err = gov->runExecutionContracts();
                        if (!contract_err.empty()) {
                            fprintf(stderr, "Error: %s\n", contract_err.c_str());
                            gov->writeReports();
                            gov->printRefusalClosing();   // A174
                            fflush(stdout); fflush(stderr);
                            naab::exitProcess(3);
                        }
                    }
                }

                // Print governance dashboard summary
                if (governance_dashboard) {
                    auto* gov = interpreter.getGovernance();
                    if (gov) gov->printDashboard();
                }

                // Feature 2: Quality gate check (tree-walker path)
                {
                    auto* gov = interpreter.getGovernance();
                    if (gov) {
                        std::string gate = gov->evaluateQualityGate();
                        if (!gate.empty()) {
                            fprintf(stderr, "%s", gate.c_str());
                            gov->writeReports();
                            fflush(stdout); fflush(stderr);
                            naab::exitProcess(2);
                        }
                    }
                }

                // Feature 4: Baseline regression check (tree-walker path)
                {
                    auto* gov = interpreter.getGovernance();
                    if (gov) {
                        std::string regression = gov->checkGovernanceBaseline();
                        if (!regression.empty()) {
                            fprintf(stderr, "%s", regression.c_str());
                            if (gov->getRules().governance_baseline.fail_on_regression) {
                                gov->writeReports();
                                fflush(stdout); fflush(stderr);
                                naab::exitProcess(2);
                            }
                        }
                        if (governance_baseline_save) {
                            gov->saveGovernanceBaseline();
                        }
                        // A195(c): as on the VM path, everything recorded after
                        // the program finished reaches the reports.
                        gov->writeReports();
                    }
                }

            }

            if (gc_stats) {
                size_t alloc_count = use_vm ? vm_allocation_count : interpreter.getAllocationCount();
                naab::safePrint(own_output, "[GC] Allocations tracked: {}, Collections run: {}, deferred: {}, "
                           "values collected: {}\n",
                           alloc_count,
                           use_vm ? vm_gc_runs : interpreter.getGCCollectionsRun(),
                           use_vm ? vm_gc_deferred : interpreter.getGCCollectionsDeferred(),
                           use_vm ? vm_gc_collected : interpreter.getGCCollectionCount());
            }

            if (profile) {
                interpreter.printProfile();
            }

            // Phase 8.4: Lockfile support — record observed runtime versions post-execution.
            // NOTE: lock_check (V-SC-004) was moved to a pre-execution gate above.
            if (lock_update) {
                // Discover lockfile path if not explicitly provided
                std::string lf_path = lock_path;
                if (lf_path.empty()) {
                    auto script_dir = std::filesystem::absolute(filename).parent_path().string();
                    lf_path = naab::discoverLockfilePath(script_dir);
                    if (lf_path.empty()) {
                        // Default: .naab/naab.lock next to the script
                        lf_path = std::filesystem::absolute(filename).parent_path().string()
                                  + "/.naab/naab.lock";
                    }
                }

                // Collect observed runtime versions from all registered executors
                auto& lang_registry = naab::runtime::LanguageRegistry::instance();
                naab::runtime::ScopedRuntimeVersionProbe probing;  // a lockfile records real versions
                std::unordered_map<std::string, std::string> observed;
                // runtimeVersion(), as --lock-check uses, not getExecutor(): this
                // asks what is installed, it does not execute, and getExecutor()
                // is the execution gate -- it refuses a language the project's
                // policy forbids, which aborted --lock for the whole project.
                // The version probe itself still requires exec permission.
                for (const auto& lang : lang_registry.supportedLanguages()) {
                    std::string ver = lang_registry.runtimeVersion(lang);
                    if (!ver.empty()) observed[lang] = ver;
                }

                naab::Lockfile lf = naab::Lockfile::load(lf_path);
                for (const auto& [lang, ver] : observed) {
                    lf.update(lang, ver);
                }
                lf.save(lf_path);
                if (verbose) {
                    fprintf(stderr, "[lock] Lockfile updated: %s\n", lf_path.c_str());
                }
            }

            // Use _exit() after interpreter runs - thread pool workers and
            // Python thread states trigger bionic CFI crashes during static
            // destruction on Android. _exit() is safe: the OS cleans up all
            // process resources, and we've already flushed all output.
            fflush(stdout);
            fflush(stderr);
            naab::exitProcess(0);

        } catch (const naab::governance::GovernanceHardError& e) {
            // Uncatchable governance violation — NAAb try/catch cannot swallow this
            // The accumulated advisory summary lives in the engine until
            // flushGroupedAdvisories() runs, and both engines only call it
            // after a CLEAN run. So any fatal error discarded the whole
            // summary -- F4's "one run reports every undeclared effect"
            // silently became zero exactly when the operator most needs the
            // list. Idempotent: it clears its own buffers, so the normal-exit
            // call and this one cannot double-print.
            flushGovernanceOnFatalExit();
            std::string msg = naab::error::ErrorSanitizer::sanitize(e.what());
            naab::safePrint(own_output, "Error: {}\n", msg);
            fflush(stdout);
            printRefusalClosingIfGoverned();   // A174
            fflush(stderr);
            naab::exitProcess(3);
        } catch (const naab::limits::ExitException& e) {
            // V-DOS-014: process.exit() throws ExitException instead of std::exit()
            // The accumulated advisory summary lives in the engine until
            // flushGroupedAdvisories() runs, and both engines only call it
            // after a CLEAN run. So any fatal error discarded the whole
            // summary -- F4's "one run reports every undeclared effect"
            // silently became zero exactly when the operator most needs the
            // list. Idempotent: it clears its own buffers, so the normal-exit
            // call and this one cannot double-print.
            flushGovernanceOnFatalExit();
            fflush(stdout);
            fflush(stderr);
            // naab-29 L-02: governance hard block overrides process.exit()
            if (naab::governance::g_governance_hard_block) {
                printRefusalClosingIfGoverned();   // A174
                naab::exitProcess(3);
            }
            naab::exitProcess(e.exit_code);
        } catch (const naab::interpreter::NaabError& e) {
            // NaabError has full stack trace - print it
            // The accumulated advisory summary lives in the engine until
            // flushGroupedAdvisories() runs, and both engines only call it
            // after a CLEAN run. So any fatal error discarded the whole
            // summary -- F4's "one run reports every undeclared effect"
            // silently became zero exactly when the operator most needs the
            // list. Idempotent: it clears its own buffers, so the normal-exit
            // call and this one cannot double-print.
            flushGovernanceOnFatalExit();
            // V-ERR-002: sanitize before displaying to prevent sensitive data leakage
            naab::safePrint(own_output, "{}\n", naab::error::ErrorSanitizer::sanitize(e.formatError()));
            fflush(stdout);
            fflush(stderr);
            if (naab::governance::g_governance_hard_block) {
                printRefusalClosingIfGoverned();   // A174
                naab::exitProcess(3);
            }
            naab::exitProcess(1);
        } catch (const std::exception& e) {
            // V-ERR-002: keep raw_msg for exit-code detection; display sanitized version
            // The accumulated advisory summary lives in the engine until
            // flushGroupedAdvisories() runs, and both engines only call it
            // after a CLEAN run. So any fatal error discarded the whole
            // summary -- F4's "one run reports every undeclared effect"
            // silently became zero exactly when the operator most needs the
            // list. Idempotent: it clears its own buffers, so the normal-exit
            // call and this one cannot double-print.
            flushGovernanceOnFatalExit();
            std::string raw_msg = e.what();
            std::string msg = naab::error::ErrorSanitizer::sanitize(raw_msg);
            naab::safePrint(own_output, "Error: {}\n", in_app ? appWords(msg, timeout) : msg);
            fflush(stdout);
            fflush(stderr);
            if (naab::governance::g_governance_hard_block) {
                printRefusalClosingIfGoverned();   // A174
                naab::exitProcess(3);
            }
            if (raw_msg.find("Governance config error:") == 0) naab::exitProcess(4);
            naab::exitProcess(1);
        }

    } else if (command == "build" || command == "inspect") {
        const std::vector<std::string> rest(argv + command_arg_index + 1, argv + argc);
        const int rc = command == "build" ? naab::cli::buildApp(rest) : naab::cli::inspectApp(rest);
        fflush(nullptr);
        naab::exitProcess(rc);

    } else if (command == "parse") {
        if (argc < 3) {
            fmt::print("Usage: naab-lang parse <file.naab>\n");
            fmt::print("  Parse a .naab file and display AST summary.\n");
            return 0;
        }
        std::string filename = argv[2];
        if (filename == "--help" || filename == "-h") {
            fmt::print("Usage: naab-lang parse <file.naab>\n");
            fmt::print("  Parse a .naab file and display AST summary.\n");
            return 0;
        }

        try {
            std::string source = read_file(filename);
            naab::lexer::Lexer lexer(source);
            auto tokens = lexer.tokenize();

            naab::parser::Parser parser(tokens);
            parser.setSource(source, filename);  // Phase 3.1: Set source for AST location tracking
            auto program = parser.parseProgram();

            fmt::print("Parsed successfully!\n");
            fmt::print("  Imports: {}\n", program->getImports().size());
            fmt::print("  Functions: {}\n", program->getFunctions().size());
            fmt::print("  Has main: {}\n", program->getMainBlock() ? "yes" : "no");

        } catch (const std::exception& e) {
            fmt::print("Parse error: {}\n", e.what());
            return 1;
        }

    } else if (command == "check") {
        if (argc < 3) {
            fmt::print("Usage: naab-lang check <file.naab>\n");
            fmt::print("  Type-check a .naab file without executing it.\n");
            return 0;
        }
        std::string filename = argv[2];
        if (filename == "--help" || filename == "-h") {
            fmt::print("Usage: naab-lang check <file.naab>\n");
            fmt::print("  Type-check a .naab file without executing it.\n");
            return 0;
        }

        try {
            // Read and parse
            std::string source = read_file(filename);
            naab::lexer::Lexer lexer(source);
            auto tokens = lexer.tokenize();

            naab::parser::Parser parser(tokens);
            parser.setSource(source, filename);  // Phase 3.1: Set source for AST location tracking
            auto program = parser.parseProgram();

            // Type check
            naab::typecheck::TypeChecker type_checker;
            auto errors = type_checker.check(std::shared_ptr<naab::ast::Program>(std::move(program)));

            if (errors.empty()) {
                fmt::print("✓ Type check passed: {}\n", filename);
                fmt::print("  No type errors found\n");
                return 0;
            } else {
                fmt::print("✗ Type check failed: {}\n", filename);
                fmt::print("  Found {} type error(s):\n\n", errors.size());
                for (const auto& error : errors) {
                    fmt::print("  {}\n", error.toString());
                }
                return 1;
            }

        } catch (const std::exception& e) {
            fmt::print("Error: {}\n", e.what());
            return 1;
        }

    } else if (command == "fmt") {
        // Phase 4.2: Auto-formatter command
        if (argc < 3) {
            fmt::print("Usage: naab-lang fmt [--check] [--diff] [--config=path] <file.naab>\n");
            return 0;
        }

        // Parse flags
        bool check_only = false;
        bool show_diff = false;
        std::string config_file;
        // A262: every file named is formatted (or checked). The loop kept only
        // the last name, so `fmt --check src/*.naab` checked one file and
        // exited 0 whatever the others held.
        std::vector<std::string> filenames;

        for (int i = 2; i < argc; ++i) {
            std::string arg(argv[i]);
            if (arg == "--help" || arg == "-h") {
                fmt::print("Usage: naab-lang fmt [--check] [--diff] [--config=path] <file.naab>\n");
                fmt::print("  Format a .naab file in-place.\n");
                fmt::print("  --check   Check formatting without modifying\n");
                fmt::print("  --diff    Show diff without modifying\n");
                return 0;
            } else if (arg == "--check") {
                check_only = true;
            } else if (arg == "--diff") {
                show_diff = true;
            } else if (arg.substr(0, 9) == "--config=") {
                config_file = arg.substr(9);
            } else {
                filenames.push_back(arg);
            }
        }

        // --diff implies --check (show diff without modifying file)
        if (show_diff) {
            check_only = true;
        }

        if (filenames.empty()) {
            fmt::print("Error: No file specified\n");
            return 1;
        }

        auto formatOne = [&](const std::string& filename) -> int {
        try {
            // Read source file
            std::string source = read_file(filename);

            // Load formatter options
            naab::formatter::FormatterOptions options;
            if (!config_file.empty()) {
                options = naab::formatter::FormatterOptions::fromFile(config_file);
            } else {
                // Try to load .naabfmt.toml from current directory or parent
                std::ifstream config_check(".naabfmt.toml");
                if (config_check.good()) {
                    options = naab::formatter::FormatterOptions::fromFile(".naabfmt.toml");
                } else {
                    options = naab::formatter::FormatterOptions::defaults();
                }
            }

            // Create formatter
            naab::formatter::Formatter formatter(options);

            // Format the source
            std::string formatted = formatter.format(source, filename);

            if (formatter.hasError()) {
                fmt::print("Error: {}\n", formatter.getLastError());
                return 1;
            }

            if (check_only) {
                // Check mode: verify if file is already formatted
                if (source == formatted) {
                    fmt::print("✓ {} is already formatted\n", filename);
                    return 0;
                } else {
                    fmt::print("✗ {} needs formatting\n", filename);
                    if (show_diff) {
                        // Generate unified diff between source and formatted
                        std::istringstream src_stream(source);
                        std::istringstream fmt_stream(formatted);
                        std::vector<std::string> src_lines, fmt_lines;
                        std::string line;
                        while (std::getline(src_stream, line)) src_lines.push_back(line);
                        while (std::getline(fmt_stream, line)) fmt_lines.push_back(line);
                        fmt::print("\n--- {}\n+++ {} (formatted)\n", filename, filename);
                        size_t si = 0, fi = 0;
                        while (si < src_lines.size() || fi < fmt_lines.size()) {
                            if (si < src_lines.size() && fi < fmt_lines.size() &&
                                src_lines[si] == fmt_lines[fi]) {
                                fmt::print(" {}\n", src_lines[si]);
                                si++; fi++;
                            } else {
                                // Find next matching line
                                size_t match_s = si, match_f = fi;
                                bool found = false;
                                for (size_t d = 1; d < 10 && !found; d++) {
                                    for (size_t ds = 0; ds <= d && !found; ds++) {
                                        size_t df = d - ds;
                                        if (si + ds < src_lines.size() && fi + df < fmt_lines.size() &&
                                            src_lines[si + ds] == fmt_lines[fi + df]) {
                                            match_s = si + ds; match_f = fi + df; found = true;
                                        }
                                    }
                                }
                                while (si < match_s) { fmt::print("-{}\n", src_lines[si++]); }
                                while (fi < match_f) { fmt::print("+{}\n", fmt_lines[fi++]); }
                                if (!found) {
                                    if (si < src_lines.size()) fmt::print("-{}\n", src_lines[si++]);
                                    if (fi < fmt_lines.size()) fmt::print("+{}\n", fmt_lines[fi++]);
                                }
                            }
                        }
                    }
                    return 1;
                }
            } else {
                // Format in-place
                std::ofstream out_file(filename);
                if (!out_file.is_open()) {
                    fmt::print("Error: Cannot write to file: {}\n", filename);
                    return 1;
                }
                out_file << formatted;
                out_file.close();

                fmt::print("✓ Formatted: {}\n", filename);
                return 0;
            }

        } catch (const std::exception& e) {
            fmt::print("Error: {}\n", e.what());
            return 1;
        }
        };
        int fmt_rc = 0;
        for (const auto& f : filenames) {
            if (formatOne(f) != 0) fmt_rc = 1;
        }
        return fmt_rc;

    } else if (command == "validate") {
        if (argc < 3) {
            fmt::print("Error: Missing block composition argument\n");
            fmt::print("Usage: naab-lang validate <block1,block2,block3>\n");
            fmt::print("Example: naab-lang validate BLOCK-PY-00123,BLOCK-JS-00456\n");
            return 1;
        }

        std::string composition = argv[2];

        try {
            // Parse comma-separated block IDs
            std::vector<std::string> block_ids;
            size_t start = 0;
            size_t end = composition.find(',');

            while (end != std::string::npos) {
                block_ids.push_back(composition.substr(start, end - start));
                start = end + 1;
                end = composition.find(',', start);
            }
            block_ids.push_back(composition.substr(start));

            if (block_ids.size() < 2) {
                fmt::print("Error: Need at least 2 blocks to validate composition\n");
                fmt::print("Example: naab-lang validate BLOCK-PY-00123,BLOCK-JS-00456\n");
                return 1;
            }

            // Initialize block loader
            std::string db_path = naab::paths::home() + "/.naab/blocks.db";
            auto loader = std::make_shared<naab::runtime::BlockLoader>(db_path);

            // Create validator
            naab::validator::CompositionValidator validator(loader);

            fmt::print("Validating block composition...\n");
            fmt::print("  Blocks: ");
            for (size_t i = 0; i < block_ids.size(); i++) {
                if (i > 0) fmt::print(" -> ");
                fmt::print("{}", block_ids[i]);
            }
            fmt::print("\n\n");

            // Validate composition
            auto validation = validator.validate(block_ids);

            if (validation.is_valid) {
                fmt::print("✓ Composition is valid!\n\n");

                // Show type flow
                fmt::print("Type flow:\n");
                for (size_t i = 0; i < validation.type_flow.size(); i++) {
                    fmt::print("  Step {}: {}\n", i, validation.type_flow[i].toString());
                }

                return 0;
            } else {
                fmt::print("✗ Composition has {} type error(s):\n\n", validation.errors.size());

                // Show errors
                for (const auto& error : validation.errors) {
                    fmt::print("Error at position {}:\n", error.position);
                    fmt::print("  {}\n", error.message);

                    if (!error.suggested_adapters.empty()) {
                        fmt::print("  Suggested adapters:\n");
                        for (const auto& adapter : error.suggested_adapters) {
                            fmt::print("    - {}\n", adapter);
                        }
                    }
                    fmt::print("\n");
                }

                // Show suggested fix
                auto suggested_fix = validation.getSuggestedFix();
                if (suggested_fix) {
                    fmt::print("Suggested fix:\n");
                    fmt::print("  {}\n", *suggested_fix);
                }

                return 1;
            }

        } catch (const std::exception& e) {
            fmt::print("Error validating composition: {}\n", e.what());
            fmt::print("Hint: Run 'naab-lang blocks index' to build the block registry\n");
            return 1;
        }

    } else if (command == "stats") {
        try {
            // Initialize block loader
            std::string db_path = naab::paths::home() + "/.naab/blocks.db";
            auto loader = std::make_shared<naab::runtime::BlockLoader>(db_path);

            fmt::print("NAAb Block Usage Statistics\n");
            fmt::print("===========================\n\n");

            // Total blocks
            int total_blocks = loader->getTotalBlocks();
            fmt::print("Total blocks in registry: {}\n\n", total_blocks);

            // Language breakdown
            auto lang_stats = loader->getLanguageStats();
            if (!lang_stats.empty()) {
                fmt::print("Blocks by language:\n");
                for (const auto& [lang, count] : lang_stats) {
                    double percentage = (total_blocks > 0) ? (100.0 * count / total_blocks) : 0.0;
                    fmt::print("  {:12s}: {:6d} blocks ({:5.1f}%)\n", lang, count, percentage);
                }
                fmt::print("\n");
            }

            // Total tokens saved
            long long total_tokens = loader->getTotalTokensSaved();
            fmt::print("Total tokens saved: {:L}\n\n", total_tokens);

            // Top blocks by usage
            auto top_blocks = loader->getTopBlocksByUsage(10);
            if (!top_blocks.empty()) {
                fmt::print("Top 10 most used blocks:\n");
                fmt::print("  Rank  Block ID                    Language      Times Used\n");
                fmt::print("  ----  --------------------------  ------------  ----------\n");
                for (size_t i = 0; i < top_blocks.size(); i++) {
                    const auto& block = top_blocks[i];
                    fmt::print("  {:4d}  {:26s}  {:12s}  {:10d}\n",
                              i + 1,
                              block.block_id.substr(0, 26),
                              block.language.substr(0, 12),
                              block.times_used);
                }
            } else {
                fmt::print("No usage data available yet.\n");
                fmt::print("Blocks will appear here after they are used in programs.\n");
            }

            // Phase 4.4: Show top block combinations
            auto top_combos = loader->getTopCombinations(10);
            if (!top_combos.empty()) {
                fmt::print("\nTop 10 block combinations:\n");
                fmt::print("  Rank  Block 1                     Block 2\n");
                fmt::print("  ----  --------------------------  --------------------------\n");
                for (size_t i = 0; i < top_combos.size(); i++) {
                    const auto& [block1, block2] = top_combos[i];
                    fmt::print("  {:4d}  {:26s}  {:26s}\n",
                              i + 1,
                              block1.substr(0, 26),
                              block2.substr(0, 26));
                }
            }

            return 0;

        } catch (const std::exception& e) {
            fmt::print("Error loading statistics: {}\n", e.what());
            fmt::print("Hint: Run 'naab-lang blocks index' to build the block registry\n");
            return 1;
        }

    } else if (command == "blocks") {
        if (argc < 3) {
            fmt::print("Error: Missing blocks subcommand\n");
            fmt::print("Usage:\n");
            fmt::print("  naab-lang blocks list [--language <lang>] [--category <cat>]\n");
            fmt::print("  naab-lang blocks search <query> [--language <lang>] [--category <cat>]\n");
            fmt::print("  naab-lang blocks info <block-id>\n");
            fmt::print("  naab-lang blocks similar <block-id>\n");
            fmt::print("  naab-lang blocks index [path]\n");
            fmt::print("  naab-lang blocks stats\n");
            fmt::print("  naab-lang blocks export <block-id>\n");
            fmt::print("  naab-lang blocks import <file.json>\n");
            fmt::print("  naab-lang blocks backup / restore\n");
            return 1;
        }
        std::string subcmd = argv[2];

        if (subcmd == "list") {
            // Parse optional --language and --category flags
            std::string language_filter;
            std::string category_filter;
            for (int i = 3; i < argc; i++) {
                std::string arg(argv[i]);
                if (arg == "--language" && i + 1 < argc) {
                    language_filter = argv[++i];
                } else if (arg == "--category" && i + 1 < argc) {
                    category_filter = argv[++i];
                }
            }

            try {
                // Use default blocks database location
                std::string db_path = naab::paths::home() + "/.naab/blocks.db";
                naab::runtime::BlockSearchIndex search_index(db_path);

                if (!language_filter.empty() || !category_filter.empty()) {
                    // Filtered list via search
                    naab::runtime::SearchQuery query;
                    query.query = "*";
                    query.limit = 100;
                    if (!language_filter.empty()) query.language = language_filter;
                    if (!category_filter.empty()) query.category = category_filter;
                    auto results = search_index.search(query);

                    fmt::print("NAAb Blocks");
                    if (!language_filter.empty()) fmt::print(" [language: {}]", language_filter);
                    if (!category_filter.empty()) fmt::print(" [category: {}]", category_filter);
                    fmt::print("\n{}\n\n", std::string(40, '='));

                    for (const auto& result : results) {
                        fmt::print("  {} - {}\n", result.metadata.block_id, result.metadata.description);
                    }
                    fmt::print("\n{} blocks found\n", results.size());
                } else {
                    int total_blocks = search_index.getBlockCount();
                    auto stats = search_index.getStatistics();

                    fmt::print("NAAb Block Registry Statistics\n");
                    fmt::print("==============================\n\n");
                    fmt::print("Total blocks indexed: {}\n", total_blocks);

                    if (!stats.empty()) {
                        fmt::print("\nBreakdown by language:\n");
                        for (const auto& [lang, count] : stats) {
                            fmt::print("  {}: {} blocks\n", lang, count);
                        }
                    }

                    fmt::print("\nUse 'naab-lang blocks search <query>' to search blocks\n");
                    fmt::print("Filter: 'naab-lang blocks list --language <lang>'\n");
                }
                return 0;

            } catch (const std::exception& e) {
                fmt::print("Error accessing block registry: {}\n", e.what());
                fmt::print("Hint: Run 'naab-lang blocks index' to build the search index\n");
                return 1;
            }

        } else if (subcmd == "search") {
            if (argc < 4) {
                fmt::print("Error: Missing search query\n");
                fmt::print("Usage: naab-lang blocks search <query> [--language <lang>] [--category <cat>]\n");
                return 1;
            }

            // Parse search arguments with optional --language and --category flags
            std::string query_str;
            std::string language_filter;
            std::string category_filter;
            for (int i = 3; i < argc; i++) {
                std::string arg(argv[i]);
                if (arg == "--language" && i + 1 < argc) {
                    language_filter = argv[++i];
                } else if (arg == "--category" && i + 1 < argc) {
                    category_filter = argv[++i];
                } else if (query_str.empty()) {
                    query_str = arg;
                }
            }

            if (query_str.empty()) {
                fmt::print("Error: Missing search query\n");
                return 1;
            }

            try {
                // Use default blocks database location
                std::string db_path = naab::paths::home() + "/.naab/blocks.db";
                naab::runtime::BlockSearchIndex search_index(db_path);

                // Build search query
                naab::runtime::SearchQuery query;
                query.query = query_str;
                query.limit = 10;  // Show top 10 results
                if (!language_filter.empty()) {
                    query.language = language_filter;
                }
                if (!category_filter.empty()) {
                    query.category = category_filter;
                }

                // Execute search
                auto results = search_index.search(query);

                if (results.empty()) {
                    fmt::print("No blocks found matching '{}'\n", query_str);
                    return 0;
                }

                fmt::print("Search results for '{}' ({} found)\n", query_str, results.size());
                fmt::print("=================================================\n\n");

                for (size_t i = 0; i < results.size(); i++) {
                    const auto& result = results[i];
                    const auto& meta = result.metadata;

                    fmt::print("{}. {} (score: {:.2f})\n",
                              i + 1, meta.block_id, result.final_score);
                    fmt::print("   Language: {}\n", meta.language);
                    fmt::print("   Description: {}\n", meta.description);

                    if (!meta.input_types.empty() || !meta.output_type.empty()) {
                        fmt::print("   Types: {} -> {}\n",
                                  meta.input_types.empty() ? "void" : meta.input_types,
                                  meta.output_type.empty() ? "void" : meta.output_type);
                    }

                    fmt::print("\n");
                }

                return 0;

            } catch (const std::exception& e) {
                fmt::print("Error searching blocks: {}\n", e.what());
                fmt::print("Hint: Run 'naab-lang blocks index' to build the search index\n");
                return 1;
            }

        } else if (subcmd == "index") {
            // Build search index from blocks directory
            std::string blocks_path;
            if (argc >= 4) {
                blocks_path = argv[3];
            } else {
                // Default to ~/.naab/language/blocks/library
                blocks_path = naab::paths::home() + "/.naab/language/blocks/library";
            }

            try {
                std::string db_path = naab::paths::home() + "/.naab/blocks.db";

                fmt::print("Building search index...\n");
                fmt::print("  Source: {}\n", blocks_path);
                fmt::print("  Database: {}\n\n", db_path);

                naab::runtime::BlockSearchIndex search_index(db_path);
                int count = search_index.buildIndex(blocks_path);

                fmt::print("✓ Indexed {} blocks successfully!\n", count);
                fmt::print("\nYou can now use:\n");
                fmt::print("  naab-lang blocks list\n");
                fmt::print("  naab-lang blocks search <query>\n");

                return 0;

            } catch (const std::exception& e) {
                fmt::print("Error building index: {}\n", e.what());
                return 1;
            }

        } else if (subcmd == "info") {
            // ISS-013 Fix: Implement 'blocks info' command
            if (argc < 4) {
                fmt::print("Error: Missing block ID\n");
                fmt::print("Usage: naab-lang blocks info <block-id>\n");
                return 1;
            }

            std::string block_id = argv[3];

            try {
                // Use default blocks database location
                std::string db_path = naab::paths::home() + "/.naab/blocks.db";
                naab::runtime::BlockSearchIndex search_index(db_path);

                // Get block metadata
                auto block_opt = search_index.getBlock(block_id);

                if (!block_opt.has_value()) {
                    fmt::print("Block not found: {}\n", block_id);
                    fmt::print("Use 'naab-lang blocks search <query>' to find blocks\n");
                    return 1;
                }

                const auto& block = block_opt.value();

                // Display block information
                fmt::print("Block Information\n");
                fmt::print("=================\n\n");
                fmt::print("ID:           {}\n", block.block_id);
                fmt::print("Language:     {}\n", block.language);
                fmt::print("Description:  {}\n", block.description);

                if (!block.input_types.empty() || !block.output_type.empty()) {
                    fmt::print("Input Types:  {}\n", block.input_types.empty() ? "void" : block.input_types);
                    fmt::print("Output Type:  {}\n", block.output_type.empty() ? "void" : block.output_type);
                }

                if (!block.category.empty()) {
                    fmt::print("Category:     {}\n", block.category);
                }

                if (!block.tags.empty()) {
                    fmt::print("Tags:         ");
                    for (size_t i = 0; i < block.tags.size(); i++) {
                        if (i > 0) fmt::print(", ");
                        fmt::print("{}", block.tags[i]);
                    }
                    fmt::print("\n");
                }

                if (!block.performance_tier.empty()) {
                    fmt::print("Performance:  {}\n", block.performance_tier);
                }

                if (block.success_rate_percent >= 0) {
                    fmt::print("Success Rate: {}%\n", block.success_rate_percent);
                }

                if (block.avg_tokens_saved > 0) {
                    fmt::print("Tokens Saved: {}\n", block.avg_tokens_saved);
                }

                if (block.times_used > 0) {
                    fmt::print("Times Used:   {}\n", block.times_used);
                }

                return 0;

            } catch (const std::exception& e) {
                fmt::print("Error getting block info: {}\n", e.what());
                fmt::print("Hint: Run 'naab-lang blocks index' to build the search index\n");
                return 1;
            }

        } else if (subcmd == "similar") {
            if (argc < 4) {
                fmt::print("Error: Missing block ID\n");
                fmt::print("Usage: naab-lang blocks similar <block-id>\n");
                return 1;
            }
            std::string block_id = argv[3];
            try {
                std::string db_path = naab::paths::home() + "/.naab/blocks.db";
                naab::runtime::BlockSearchIndex search_index(db_path);

                // Get block metadata to use as search query
                auto block_opt = search_index.getBlock(block_id);
                if (!block_opt.has_value()) {
                    fmt::print("Block not found: {}\n", block_id);
                    return 1;
                }

                // Search using the block's description: its words, each quoted,
                // any of them (FTS5 syntax). The raw description is not a
                // query -- its punctuation is FTS5 syntax, and since A170 a
                // query that fails is reported rather than read as "none".
                naab::runtime::SearchQuery query;
                {
                    std::string words, w;
                    auto flush = [&] {
                        if (w.size() >= 3) words += (words.empty() ? "" : " OR ") + ("\"" + w + "\"");
                        w.clear();
                    };
                    for (unsigned char c : block_opt->description) {
                        if (std::isalnum(c)) w += static_cast<char>(std::tolower(c)); else flush();
                    }
                    flush();
                    query.query = words;   // empty: every block in the language
                }
                if (!block_opt->language.empty()) {
                    query.language = block_opt->language;
                }
                query.limit = 11;  // Extra one to skip self

                auto results = search_index.search(query);

                fmt::print("Blocks similar to {}\n", block_id);
                fmt::print("{}\n\n", std::string(40, '='));

                int shown = 0;
                for (const auto& result : results) {
                    if (result.metadata.block_id == block_id) continue;  // Skip self
                    fmt::print("  {} (score: {:.2f})\n", result.metadata.block_id, result.final_score);
                    fmt::print("    {}\n\n", result.metadata.description);
                    if (++shown >= 10) break;
                }

                if (shown == 0) {
                    fmt::print("  No similar blocks found\n");
                }
                return 0;
            } catch (const std::exception& e) {
                fmt::print("Error: {}\n", e.what());
                fmt::print("Hint: Run 'naab-lang blocks index' first\n");
                return 1;
            }

        } else if (subcmd == "stats") {
            // Alias to top-level stats command
            try {
                std::string db_path = naab::paths::home() + "/.naab/blocks.db";
                naab::runtime::BlockSearchIndex search_index(db_path);

                int total_blocks = search_index.getBlockCount();
                auto stats = search_index.getStatistics();

                fmt::print("NAAb Block Registry Statistics\n");
                fmt::print("==============================\n\n");
                fmt::print("Total blocks indexed: {}\n", total_blocks);

                if (!stats.empty()) {
                    fmt::print("\nBreakdown by language:\n");
                    for (const auto& [lang, count] : stats) {
                        fmt::print("  {}: {} blocks\n", lang, count);
                    }
                }
                return 0;
            } catch (const std::exception& e) {
                fmt::print("Error: {}\n", e.what());
                fmt::print("Hint: Run 'naab-lang blocks index' first\n");
                return 1;
            }

        } else if (subcmd == "export") {
            if (argc < 4) {
                fmt::print("Error: Missing block ID\n");
                fmt::print("Usage: naab-lang blocks export <block-id>\n");
                return 1;
            }
            std::string block_id = argv[3];

            // Use BlockRegistry to find the block's JSON file
            std::string blocks_dir = naab::paths::home() + "/.naab/language/blocks/library";
            naab::runtime::BlockRegistry::instance().initialize(blocks_dir);
            auto block_opt = naab::runtime::BlockRegistry::instance().getBlock(block_id);

            if (!block_opt.has_value()) {
                fmt::print("Block not found: {}\n", block_id);
                return 1;
            }

            // Read and print the raw JSON file
            std::ifstream file(block_opt->file_path);
            if (!file.is_open()) {
                fmt::print("Error: Cannot read block file: {}\n", block_opt->file_path);
                return 1;
            }
            std::string content((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
            fmt::print("{}\n", content);
            return 0;

        } else if (subcmd == "import") {
            if (argc < 4) {
                fmt::print("Error: Missing file path\n");
                fmt::print("Usage: naab-lang blocks import <file.json>\n");
                return 1;
            }
            std::string file_path = argv[3];

            // Read and parse the JSON file
            std::ifstream file(file_path);
            if (!file.is_open()) {
                fmt::print("Error: Cannot open file: {}\n", file_path);
                return 1;
            }
            std::string content((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());

            // Extract "id" and "language" fields with simple string search
            auto extractField = [&](const std::string& field) -> std::string {
                std::string key = "\"" + field + "\"";
                auto pos = content.find(key);
                if (pos == std::string::npos) return "";
                pos = content.find("\"", pos + key.size() + 1);  // skip past colon
                if (pos == std::string::npos) return "";
                auto end = content.find("\"", pos + 1);
                if (end == std::string::npos) return "";
                return content.substr(pos + 1, end - pos - 1);
            };

            std::string block_id = extractField("id");
            std::string language = extractField("language");

            if (language.empty() || block_id.empty()) {
                fmt::print("Error: JSON must contain 'id' and 'language' fields\n");
                return 1;
            }

            // Copy to appropriate language directory
            std::string dest_dir = naab::paths::home() +
                "/.naab/language/blocks/library/" + language;
            std::string dest_path = dest_dir + "/" + block_id + ".json";

            std::ofstream out(dest_path);
            if (!out.is_open()) {
                fmt::print("Error: Cannot write to {}\n", dest_path);
                return 1;
            }
            out << content;
            out.close();

            fmt::print("Imported {} to {}\n", block_id, dest_path);
            fmt::print("Run 'naab-lang blocks index' to update the search index\n");
            return 0;

        } else if (subcmd == "create" || subcmd == "test" || subcmd == "submit") {
            fmt::print("'blocks {}' is not yet implemented.\n\n", subcmd);
            if (subcmd == "create") {
                fmt::print("To create a block manually:\n");
                fmt::print("  1. Create a JSON file with id, language, code, and description fields\n");
                fmt::print("  2. Place it in ~/.naab/language/blocks/library/<language>/\n");
                fmt::print("  3. Run 'naab-lang blocks index' to update the registry\n");
            } else if (subcmd == "test") {
                fmt::print("To test a block, create a .naab file:\n");
                fmt::print("  use BLOCK-ID as alias\n");
                fmt::print("  main {{ let result = alias.function_name(args) }}\n");
            } else {
                fmt::print("Block submission to public registry is planned for a future release.\n");
            }
            return 1;

        } else if (subcmd == "update") {
            fmt::print("Blocks are currently local-only.\n");
            fmt::print("Use 'naab-lang blocks index' to rebuild the search index from local files.\n");
            return 0;

        } else if (subcmd == "backup") {
            std::string db_path = naab::paths::home() + "/.naab/blocks.db";
            std::string backup_path = db_path + ".backup";
            std::ifstream src(db_path, std::ios::binary);
            if (!src.is_open()) {
                fmt::print("Error: Cannot open blocks.db for backup\n");
                return 1;
            }
            std::ofstream dst(backup_path, std::ios::binary);
            dst << src.rdbuf();
            fmt::print("Backed up blocks.db to {}\n", backup_path);
            return 0;

        } else if (subcmd == "restore") {
            std::string db_path = naab::paths::home() + "/.naab/blocks.db";
            std::string backup_path = db_path + ".backup";
            std::ifstream src(backup_path, std::ios::binary);
            if (!src.is_open()) {
                fmt::print("Error: No backup found at {}\n", backup_path);
                return 1;
            }
            std::ofstream dst(db_path, std::ios::binary);
            dst << src.rdbuf();
            fmt::print("Restored blocks.db from backup\n");
            return 0;

        } else if (subcmd == "report") {
            if (argc < 4) {
                fmt::print("Error: Missing block ID\n");
                fmt::print("Usage: naab-lang blocks report <block-id>\n");
                return 1;
            }
            fmt::print("Block issue reporting is planned for a future release.\n");
            fmt::print("For now, please file issues at the NAAb project repository.\n");
            return 0;

        } else {
            fmt::print("Unknown blocks subcommand: {}\n", subcmd);
            fmt::print("Available: list, search, index, info, similar, stats, export, import,\n");
            fmt::print("           create, test, submit, update, backup, restore, report\n");
            return 1;
        }

    } else if (command == "mcp") {
        // Governed execution over MCP (stdio): docs/plan-mcp-service.md.
        std::string self = selfExecutablePath(argv[0]);
        if (self.empty()) {
            fprintf(stderr, "Error: naab-lang mcp could not locate its own executable\n");
            fflush(nullptr);
            naab::exitProcess(1);
        }
        int rc = naab::api::runMcpServer(self);
        fflush(nullptr);
        naab::exitProcess(rc);

    } else if (command == "api") {
        // Start REST API server (Phase 4.7)
        int port = 8080; // Default port
        std::string api_key;
        size_t max_body = 1048576; // 1 MiB default
        unsigned int api_timeout = 10; // V-API-004 (R24): default 10s
        unsigned int api_rate_limit = 0; // V-DOS-005 (R25): 0 = disabled
        bool api_no_governance = global_no_governance;

        // Load govern.json API defaults from CWD
        std::vector<naab::governance::GovernanceRules::ApiKeyEntry> api_keys;
        naab::api::TlsFiles api_tls;
        {
            naab::governance::GovernanceEngine api_gov;
            std::error_code api_cwd_ec;
            const auto api_cwd = std::filesystem::current_path(api_cwd_ec);
            if (api_cwd_ec) {
                fprintf(stderr,
                    "Error: current working directory is unavailable (deleted or inaccessible). "
                    "The server was not started.\n");
                fflush(nullptr);
                naab::exitProcess(4);
            }
            const bool api_loaded = api_gov.discoverAndLoad(api_cwd.string());
            // A govern.json that is FOUND and does not load refuses to start the
            // server, with or without --no-governance, as it refuses a run (A84).
            // Before this (A235) the server started with none of the file's
            // settings: its API keys were never applied, so every endpoint but
            // /execute answered without a key (observed), and a config asking
            // for HTTPS would have been served as plain HTTP.
            // discoverAndLoad() has printed what failed.
            if (!api_loaded && api_gov.getLastError() == "cwd_unavailable") {
                fprintf(stderr,
                    "Error: current working directory is unavailable (deleted or inaccessible). "
                    "The server was not started.\n");
                fflush(nullptr);
                naab::exitProcess(4);
            }
            if (!api_loaded && api_gov.getLastError() != "not_found") {
                fprintf(stderr,
                    "Error: govern.json was found but could not be loaded\n\n"
                    "  Help:\n"
                    "  - Fix the configuration error above. The server was not started.\n");
                fflush(nullptr);
                naab::exitProcess(naab::governance::g_governance_hard_block ? 3 : 4);
            }
            if (api_loaded) {
                const auto& rules = api_gov.getRules();
                // A relative path is relative to the project, like every path in
                // govern.json (resolvePolicyPath), not to where the server started.
                if (!rules.api.tls_cert_path.empty())
                    api_tls.cert_path = api_gov.resolvePolicyPath(rules.api.tls_cert_path);
                if (!rules.api.tls_key_path.empty())
                    api_tls.key_path = api_gov.resolvePolicyPath(rules.api.tls_key_path);
                if (!rules.api.tls_client_ca_path.empty())
                    api_tls.client_ca_path = api_gov.resolvePolicyPath(rules.api.tls_client_ca_path);
                if (!rules.api.key.empty() && api_key.empty()) api_key = rules.api.key;
                if (rules.api.timeout != 10 && api_timeout == 10) api_timeout = static_cast<unsigned int>(rules.api.timeout);
                if (rules.api.rate_limit > 0 && api_rate_limit == 0) api_rate_limit = static_cast<unsigned int>(rules.api.rate_limit);
                if (rules.api.max_body != 1048576 && max_body == 1048576) max_body = rules.api.max_body;
                api_keys = rules.api.keys;

                // Establish the PROCESS sandbox policy from govern.json, the
                // way the `run` branch does at line ~1357. Without this the
                // server never calls setDefaultConfig, so every request
                // resolved to the deny-all fallback and security.sandbox_level
                // was ignored -- permissively before that fallback existed,
                // restrictively after. Either way the config did not govern
                // this door.
                //
                // Seeded "unrestricted" so govern.json decides, matching the
                // CLI default. applyGovernanceSandbox() handles the level
                // mapping, the enforce-mode upgrade, and setDefaultConfig();
                // it returns early when no live ScopedSandbox exists, which is
                // the case on this thread.
                std::string api_sandbox_level = "unrestricted";
                auto api_sandbox_config = naab::security::SandboxConfig::fromPermissionLevel(
                    naab::security::PermissionLevel::UNRESTRICTED);
                applyGovernanceSandbox(
                    rules, api_sandbox_config, api_sandbox_level,
                    api_timeout, 512,
                    api_gov.getMode() == naab::governance::GovernanceMode::ENFORCE);
            }
        }

        // Scan all argv for api flags — CLI overrides govern.json. They start
        // after the command, which global flags may precede (`naab-lang
        // --no-governance api 8080`): the port is the first argument there.
        for (int i = command_arg_index + 1; i < argc; ++i) {
            std::string arg = argv[i];
            if (arg == "--api-key" && i + 1 < argc) {
                api_key = argv[++i];
            } else if (arg == "--max-body" && i + 1 < argc) {
                try { max_body = static_cast<size_t>(std::stoull(argv[++i])); }
                catch (...) { fmt::print("Error: Invalid --max-body value\n"); return 1; }
            } else if (arg == "--api-timeout" && i + 1 < argc) {
                try { api_timeout = static_cast<unsigned int>(std::stoul(argv[++i])); }
                catch (...) { fmt::print("Error: Invalid --api-timeout value\n"); return 1; }
            } else if (arg == "--no-governance") {
                api_no_governance = true;
            } else if (arg == "--api-rate-limit" && i + 1 < argc) {
                try { api_rate_limit = static_cast<unsigned int>(std::stoul(argv[++i])); }
                catch (...) { fmt::print("Error: Invalid --api-rate-limit value\n"); return 1; }
            } else if (i == command_arg_index + 1 && arg[0] != '-') {
                try { port = std::stoi(arg); }
                catch (...) { fmt::print("Error: Invalid port number\n"); return 1; }
            }
        }

        // HTTPS from api.tls_cert / api.tls_key, or plain HTTP when neither is
        // set (decision 28). Checked before anything listens: a server asked
        // for TLS that cannot serve it is not started at all, never served as
        // plain HTTP.
        if (std::string tls_err = naab::api::checkTlsFiles(api_tls); !tls_err.empty()) {
            fprintf(stderr,
                "Error: naab-lang api cannot serve HTTPS: %s\n\n"
                "  Help:\n"
                "  - Set api.tls_cert to a PEM certificate chain and api.tls_key to its\n"
                "    unencrypted PEM private key, or neither for plain HTTP.\n"
                "  - api.tls_client_ca, when set, must name a PEM file of CA certificates\n"
                "    and needs both of them.\n"
                "  - The server was not started.\n",
                tls_err.c_str());
            fflush(nullptr);
            naab::exitProcess(4);
        }

        try {
            // Create REST API server
            naab::api::RestApiServer server(port, "0.0.0.0", api_tls);

            // V-API-001: apply body size cap and optional API key auth
            server.setMaxBodySize(max_body);
            if (!api_key.empty()) server.setApiKey(api_key);
            // Multi-key with scoped permissions (from govern.json api.keys[])
            if (!api_keys.empty()) server.setApiKeys(api_keys);
            // V-API-004 (R24): per-request execution timeout
            server.setApiTimeout(api_timeout);
            // V-DOS-005 (R25): per-client rate limiting
            if (api_rate_limit > 0) server.setApiRateLimit(api_rate_limit);

            // Set up block loader for API endpoints
            std::string db_path = NAAB_DATABASE_PATH;
            auto loader = std::make_shared<naab::runtime::BlockLoader>(db_path);
            server.setBlockLoader(loader);

            // Each /execute request runs in a `naab-lang run` worker started
            // from this same binary (rest_api.h, setWorkerExecutable).
            server.setWorkerExecutable(selfExecutablePath(argv[0]));
            server.setWaiveMissingConfig(api_no_governance);

            // V-SC-005: apply lockfile verification before starting the server.
            // The run command has this gate; the api command was missing it.
            if (global_lock_check) {
                std::string lf_path_api = global_lock_path;
                if (lf_path_api.empty()) {
                    auto cwd_api = std::filesystem::current_path().string();
                    lf_path_api = naab::discoverLockfilePath(cwd_api);
                    if (lf_path_api.empty()) {
                        lf_path_api = cwd_api + "/.naab/naab.lock";
                    }
                }
                if (!naab::Lockfile::verifySignature(lf_path_api)) {
                    fprintf(stderr, "[lock] TAMPER DETECTED: lockfile signature mismatch.\n"
                                    "  The lockfile may have been modified by an attacker.\n"
                                    "  Re-run with --lock to regenerate.\n");
                    fflush(stderr);
                    naab::exitProcess(1);
                }
                // Only the runtimes the lockfile records (see the run-path check).
                auto& lang_registry_api = naab::runtime::LanguageRegistry::instance();
                naab::Lockfile loaded_lf_api = naab::Lockfile::load(lf_path_api);
                std::unordered_map<std::string, std::string> observed_api;
                naab::runtime::ScopedRuntimeVersionProbe probing;  // a lockfile records real versions
                for (const auto& e : loaded_lf_api.runtimes) {
                    std::string ver = lang_registry_api.runtimeVersion(e.language);
                    if (!ver.empty()) observed_api[e.language] = ver;
                }
                auto drift_api = loaded_lf_api.checkDrift(observed_api);
                if (!drift_api.empty()) {
                    fprintf(stderr, "[lock] RUNTIME DRIFT DETECTED:\n");
                    for (const auto& d : drift_api) fprintf(stderr, "  %s\n", d.c_str());
                    fprintf(stderr, "  Re-run with --lock to update: naab-lang --lock api\n");
                    fflush(stderr);
                    naab::exitProcess(1);
                }
            }

            fmt::print("\n");
            fmt::print("╔════════════════════════════════════════════════════╗\n");
            fmt::print("║  NAAb REST API Server v{}                      ║\n", NAAB_VERSION_STRING);
            fmt::print("╚════════════════════════════════════════════════════╝\n");
            fmt::print("\n");
            if (server.usesTls()) {
                fmt::print("Serving HTTPS on port {}\n", port);
                if (!api_tls.client_ca_path.empty())
                    fmt::print("  Client certificates required: signed by a CA in {}\n", api_tls.client_ca_path);
                fmt::print("\n");
            } else {
                fmt::print("Serving plain HTTP on port {}: requests and API keys travel unencrypted.\n"
                           "  For HTTPS, set api.tls_cert and api.tls_key in govern.json.\n\n", port);
            }
            fflush(stdout);

            // Start server (blocking)
            if (!server.start()) {
                fmt::print("Failed to start server\n");
                return 1;
            }

        } catch (const std::exception& e) {
            fmt::print("Error starting API server: {}\n", e.what());
            return 1;
        }

    } else if (command == "version") {
        auto& registry = naab::runtime::LanguageRegistry::instance();
        auto languages = registry.supportedLanguages();

        fmt::print("NAAb Block Assembly Language v{}\n", NAAB_VERSION_STRING);
        fmt::print("Git: {}\n", naab::buildCommit());
        fmt::print("Built: {}\n", naab::buildTime());
        fmt::print("API Version: {}\n", NAAB_API_VERSION);
        fmt::print("Supported languages: ");
        for (size_t i = 0; i < languages.size(); i++) {
            if (i > 0) fmt::print(", ");
            fmt::print("{}", languages[i]);
        }
        fmt::print("\n");
        // Where a <<python>> block runs, and why not in this process. The
        // checks of a download and the test suites read this line.
        if (naabPythonLoad()) {
            fmt::print("Python blocks: inside NAAb ({}, {})\n",
                       registry.runtimeVersion("python"), naabPythonLibrary());
        } else {
            fmt::print("Python blocks: through python3 ({})\n", naabPythonLoadError());
        }
        // CI asserts this on every platform's build (decision 28).
        fmt::print("HTTPS for naab-lang api: {}\n",
                   naab::api::tlsSupported() ? "available" : "not built (needs OpenSSL 3)");
        // Bundle 24 PR 3: what this machine offers for OS confinement.
        {
            const auto& ll = naab::oscage::support();
            fmt::print("OS confinement: {}\n",
                       ll.abi >= 1 ? "Landlock ABI " + std::to_string(ll.abi) : "not available (" + ll.reason + ")");
        }

    } else if (command == "init") {
        // Parse init subflags
        bool no_governance = false;
        bool governance_only = false;
        bool force = false;
        bool taint_flag = false;
        bool package_mode = false;
        std::string preset;
        std::string languages_override;

        // A176: init writes files, so an argument it does not understand
        // must stop it before anything is written. It used to ignore one:
        // `init --help` wrote naab.toml and govern.json, and a misspelt
        // preset (`--preset strict`, `--governance-preset Strickt`) wrote a
        // standard config -- weaker than the one asked for -- with at most
        // a warning.
        auto print_init_usage = []() {
            fmt::print("Usage: naab-lang init [options]\n"
                       "  Create naab.toml and govern.json in the current directory.\n"
                       "  An existing file is kept unless --force is given.\n\n"
                       "  --governance-preset P  P: relaxed | standard | strict | paranoid\n"
                       "                         (standard when --languages or --taint is given)\n"
                       "  --languages a,b        the languages govern.json allows\n"
                       "  --taint                taint tracking and sequence detection on\n"
                       "  --governance           write govern.json only\n"
                       "  --no-governance        write naab.toml only\n"
                       "  --package              create a package project structure\n"
                       "  --force                replace existing files\n"
                       "  --help, -h             show this help and write nothing\n");
        };
        for (int i = 2; i < argc; i++) {
            std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                print_init_usage();
                return 0;
            }
            if (arg == "--package") package_mode = true;
            else if (arg == "--no-governance") no_governance = true;
            else if (arg == "--governance") governance_only = true;
            else if (arg == "--force") force = true;
            else if (arg == "--taint") taint_flag = true;
            else if (arg == "--governance-preset" || arg == "--languages") {
                if (i + 1 >= argc) {
                    naab::safePrint(stderr, "Error: {} needs a value. Nothing was written.\n\n", arg);
                    print_init_usage();
                    return 1;
                }
                (arg == "--languages" ? languages_override : preset) = argv[++i];
            } else {
                naab::safePrint(stderr, "Error: init does not know the argument '{}'. "
                                   "Nothing was written.\n\n", arg);
                print_init_usage();
                return 1;
            }
        }
        if (!preset.empty()) {
            std::string p = preset;
            for (auto& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (p != "relaxed" && p != "standard" && p != "strict" && p != "paranoid") {
                naab::safePrint(stderr, "Error: unknown governance preset '{}' (relaxed, standard, "
                                   "strict or paranoid). Nothing was written.\n", preset);
                return 1;
            }
            preset = p;
        } else if (!languages_override.empty() || taint_flag) {
            // A345: both were read only with a preset. `init --languages go`
            // wrote a file that allows Python and refuses Go, and said nothing.
            // The questions init asks at a terminal are what they answer.
            preset = "standard";
        }

        fmt::print("\n");
        fmt::print("───────────────────────────────────────\n");
        fmt::print("  NAAb {} Initializer\n", package_mode ? "Package" : "Project");
        fmt::print("───────────────────────────────────────\n\n");

        // Package mode: create a full package project structure
        if (package_mode) {
            namespace fs = std::filesystem;
            std::string pkg_name = fs::current_path().filename().string();

            // naab.toml with package metadata
            if (!fs::exists("naab.toml") || force) {
                std::ofstream f("naab.toml");
                f << "[package]\n"
                  << "name = \"" << pkg_name << "\"\n"
                  << "version = \"0.1.0\"\n"
                  << "description = \"A NAAb package\"\n"
                  << "license = \"MIT\"\n"
                  << "keywords = []\n\n"
                  << "[exports]\n"
                  << "main = \"src/lib.naab\"\n\n"
                  << "[package.governance]\n"
                  << "plugin_file = \"governance/checks.naab\"\n"
                  << "rules_file = \"governance/rules.json\"\n\n"
                  << "[dependencies]\n";
                f.close();
                fmt::print("✓ Created naab.toml (package manifest)\n");
            } else {
                fmt::print("  naab.toml already exists (skipped)\n");
            }

            // Source directory
            fs::create_directories("src");
            if (!fs::exists("src/lib.naab") || force) {
                std::ofstream f("src/lib.naab");
                f << "// " << pkg_name << " - Main entry point\n"
                  << "// Exported functions are available to importers\n\n"
                  << "function hello(name) {\n"
                  << "    return \"Hello from " << pkg_name << ", \" + name + \"!\"\n"
                  << "}\n";
                f.close();
                fmt::print("✓ Created src/lib.naab (entry point)\n");
            }

            // Governance directory
            fs::create_directories("governance");
            if (!fs::exists("governance/checks.naab") || force) {
                std::ofstream f("governance/checks.naab");
                f << "// Governance plugin checks for " << pkg_name << "\n"
                  << "// These run automatically when your package is installed\n\n"
                  << "function check_example(context) {\n"
                  << "    // context is a dict with: code, language, function_name, file\n"
                  << "    // Return: { \"passed\": true/false, \"message\": \"...\" }\n"
                  << "    return { \"passed\": true, \"message\": \"Check passed\" }\n"
                  << "}\n";
                f.close();
                fmt::print("✓ Created governance/checks.naab (governance plugin)\n");
            }
            if (!fs::exists("governance/rules.json") || force) {
                std::ofstream f("governance/rules.json");
                f << "[\n"
                  << "  {\n"
                  << "    \"id\": \"" << pkg_name << ".EXAMPLE-001\",\n"
                  << "    \"function\": \"check_example\",\n"
                  << "    \"description\": \"Example governance check\",\n"
                  << "    \"level\": \"advisory\",\n"
                  << "    \"trigger\": \"polyglot_block\"\n"
                  << "  }\n"
                  << "]\n";
                f.close();
                fmt::print("✓ Created governance/rules.json (rule definitions)\n");
            }

            // Tests directory
            fs::create_directories("tests");
            if (!fs::exists("tests/test_lib.naab") || force) {
                std::ofstream f("tests/test_lib.naab");
                f << "// Tests for " << pkg_name << "\n"
                  << "import \"../src/lib.naab\" as lib\n\n"
                  << "function test_hello() {\n"
                  << "    let result = lib.hello(\"Test\")\n"
                  << "    let expected = \"Hello from " << pkg_name << ", Test!\"\n"
                  << "    if result == expected {\n"
                  << "        return [1, 1]\n"
                  << "    } else {\n"
                  << "        io.write(\"FAIL: Expected '\" + expected + \"' got '\" + result + \"'\")\n"
                  << "        return [0, 1]\n"
                  << "    }\n"
                  << "}\n\n"
                  << "main {\n"
                  << "    let r = test_hello()\n"
                  << "    io.write(r[0] + \"/\" + r[1] + \" tests passed\")\n"
                  << "}\n";
                f.close();
                fmt::print("✓ Created tests/test_lib.naab\n");
            }

            // Examples directory
            fs::create_directories("examples");
            if (!fs::exists("examples/basic.naab") || force) {
                std::ofstream f("examples/basic.naab");
                f << "// Example: Using " << pkg_name << "\n"
                  << "import \"../src/lib.naab\" as lib\n\n"
                  << "main {\n"
                  << "    let msg = lib.hello(\"World\")\n"
                  << "    io.write(msg)\n"
                  << "}\n";
                f.close();
                fmt::print("✓ Created examples/basic.naab\n");
            }

            // CLAUDE.md
            if (!fs::exists("CLAUDE.md") || force) {
                std::ofstream f("CLAUDE.md");
                f << "# " << pkg_name << "\n\n"
                  << "## What this package does\n\n"
                  << "[Describe what this package does in one paragraph]\n\n"
                  << "## Key functions\n\n"
                  << "- `hello(name)` - Returns a greeting string\n\n"
                  << "## Usage\n\n"
                  << "```naab\n"
                  << "import \"" << pkg_name << "\" as pkg\n\n"
                  << "main {\n"
                  << "    let result = pkg.hello(\"World\")\n"
                  << "    io.write(result)\n"
                  << "}\n"
                  << "```\n\n"
                  << "## Governance rules\n\n"
                  << "This package ships governance rules that auto-apply on install.\n"
                  << "See `governance/rules.json` for details.\n";
                f.close();
                fmt::print("✓ Created CLAUDE.md (AI instructions)\n");
            }

            fmt::print("\n  Package '{}' initialized!\n\n", pkg_name);
            fmt::print("  Next steps:\n");
            fmt::print("    1. Edit src/lib.naab with your package code\n");
            fmt::print("    2. Add governance checks in governance/checks.naab\n");
            fmt::print("    3. Update CLAUDE.md for AI users\n");
            fmt::print("    4. Push to GitHub and create a release\n");
            fmt::print("    5. Run: naab-lang publish\n\n");
            return 0;
        }

        // Step 1: Create naab.toml (unless --governance only)
        // A176: an existing naab.toml is kept unless --force, as govern.json
        // is (writeGovernJson). 7d5cf24c wrote the "already exists" message,
        // but createDefaultManifest() opens the file for writing whether or
        // not it exists, so the message printed only when the WRITE failed
        // and an existing manifest was replaced every time.
        if (!governance_only) {
            std::error_code toml_ec;
            if (std::filesystem::exists("naab.toml", toml_ec) && !force) {
                fmt::print("  naab.toml already exists (kept; --force replaces it)\n");
            } else if (naab::manifest::createDefaultManifest("naab.toml")) {
                fmt::print("✓ Created naab.toml\n");
            } else {
                naab::safePrint(stderr, "✗ Failed to create naab.toml\n");
                return 1;
            }
        }

        // Step 2: Governance setup
        if (!no_governance) {
            if (!preset.empty()) {
                // Non-interactive preset mode
                auto config = naab::cli::presetToConfig(preset, languages_override, taint_flag);
                fmt::print("\n");
                if (!naab::cli::writeGovernJson("govern.json", config, force)) {
                    return 1;
                }
            } else {
                // Interactive mode
                bool is_tty = isatty(fileno(stdin));
                if (is_tty && !governance_only) {
                    fmt::print("\nSet up governance? (govern.json catches AI code mistakes at runtime)\n");
                    fmt::print("[Y/n]: ");
                    std::string line;
                    std::getline(std::cin, line);
                    if (!line.empty() && (line[0] == 'n' || line[0] == 'N')) {
                        fmt::print("\n  Skipping governance setup.\n");
                        fmt::print("  Run 'naab-lang init --governance' later to add it.\n\n");
                        return 0;
                    }
                }
                auto config = naab::cli::runInteractiveSetup(is_tty);
                if (!naab::cli::writeGovernJson("govern.json", config, force)) {
                    return 1;
                }
            }

            // Bundle 22 PR 3: every run keeps its history in .naab_cache/
            // (engine state, written with or without telemetry), so a new
            // project gets a .gitignore that keeps it out of version control.
            // An existing .gitignore is never edited, as naab.toml is kept (A176).
            {
                namespace fs = std::filesystem;
                std::error_code gi_ec;
                if (!fs::exists(".gitignore", gi_ec)) {
                    std::ofstream gi(".gitignore");
                    gi << "# NAAb engine state: the run history and caches\n.naab_cache/\n";
                    if (gi) fmt::print("✓ Created .gitignore (keeps .naab_cache/ out of version control)\n");
                } else {
                    std::ifstream gin(".gitignore", std::ios::binary);
                    std::stringstream gss; gss << gin.rdbuf();
                    if (gss.str().find(".naab_cache") == std::string::npos)
                        fmt::print("  .gitignore exists (kept): add .naab_cache/ to it to keep "
                                   "NAAb's engine state out of version control\n");
                }
            }

            fmt::print("\n  Next steps:\n");
            fmt::print("    naab-lang your_file.naab          Run with governance\n");
            fmt::print("    naab-lang --governance-verbose    See all check results\n");
            fmt::print("    Edit govern.json to customize     Full reference: govern-template.json\n\n");
        }

        return 0;

    } else if (command == "manifest") {
        // Handle manifest subcommands
        if (argc < 3) {
            fmt::print("Error: Missing manifest subcommand\n");
            fmt::print("Usage: naab-lang manifest check\n");
            return 1;
        }

        std::string subcommand = argv[2];
        if (subcommand == "check") {
            auto manifest = naab::manifest::ManifestLoader::load("naab.toml");
            if (manifest.has_value()) {
                for (const auto& w : naab::manifest::unappliedSecurityKeys(*manifest))
                    fmt::print("  Warning: {}\n", w);
                fmt::print("✓ naab.toml is valid\n");
                fmt::print("  Package: {} v{}\n", manifest->package.name, manifest->package.version);
                if (!manifest->package.description.empty()) {
                    fmt::print("  Description: {}\n", manifest->package.description);
                }
                fmt::print("  Build target: {}\n", manifest->build.target);
                fmt::print("  Optimize: {}\n", manifest->build.optimize ? "true" : "false");
                return 0;
            } else {
                fmt::print("✗ Error: {}\n", naab::manifest::ManifestLoader::getLastError());
                return 1;
            }
        } else {
            fmt::print("Unknown manifest subcommand: {}\n", subcommand);
            return 1;
        }

    } else if (command == "calibrate") {
        // ================================================================
        // naab-lang calibrate — Benchmark installed languages
        // ================================================================
        namespace fs = std::filesystem;

        // Parse options
        std::vector<std::string> filter_languages;
        std::vector<std::string> filter_tasks;
        int iterations = 3;
        std::string output_path;

        for (int i = command_arg_index + 1; i < argc; ++i) {
            std::string arg(argv[i]);
            if (arg == "--languages" && i + 1 < argc) {
                std::string langs = argv[++i];
                std::istringstream iss(langs);
                std::string lang;
                while (std::getline(iss, lang, ',')) filter_languages.push_back(lang);
            } else if (arg == "--tasks" && i + 1 < argc) {
                std::string tasks = argv[++i];
                std::istringstream iss(tasks);
                std::string task;
                while (std::getline(iss, task, ',')) filter_tasks.push_back(task);
            } else if (arg == "--iterations" && i + 1 < argc) {
                try { iterations = std::stoi(argv[++i]); } catch (const std::exception&) {
                    fprintf(stderr, "Error: --iterations requires a numeric value\n"); return 1;
                }
            } else if (arg == "--output" && i + 1 < argc) {
                output_path = argv[++i];
            }
        }

        // Find benchmark directory
        std::string exe_dir;
        {
            std::error_code ec;
            auto exe = fs::canonical(argv[0], ec);
            exe_dir = exe.parent_path().parent_path().string(); // up from build/
        }
        std::string bench_dir = exe_dir + "/benchmarks";
        if (!fs::exists(bench_dir)) {
            naab::safePrint(stderr, "Error: Benchmark directory not found: {}\n", bench_dir);
            naab::safePrint(stderr, "  Expected at: {}\n", bench_dir);
            naab::exitProcess(1);
        }

        // Detect installed languages
        struct LangInfo {
            std::string name;
            std::string ext;
            std::string runner;  // empty = compiled
        };
        std::vector<LangInfo> languages = {
            {"python", ".py", "python3"},
            {"javascript", ".js", "node"},
            {"ruby", ".rb", "ruby"},
            {"go", ".go", ""},
            {"rust", ".rs", ""},
            {"nim", ".nim", ""},
            {"shell", ".sh", "bash"},
        };

        // Check if a binary exists on PATH without using system()
        auto binaryExists = [](const std::string& name) -> bool {
#ifdef _WIN32
            // Windows: use _searchenv or check common extensions
            std::string cmd = "where " + name + " >NUL 2>&1";
            return system(cmd.c_str()) == 0;
#else
            const char* path_env = std::getenv("PATH");
            if (!path_env) return false;
            std::istringstream iss(path_env);
            std::string dir;
            while (std::getline(iss, dir, ':')) {
                std::string full = dir + "/" + name;
                if (access(full.c_str(), X_OK) == 0) return true;
            }
            return false;
#endif
        };

        // Check which languages are available
        std::vector<LangInfo> available;
        for (auto& lang : languages) {
            if (!filter_languages.empty()) {
                bool found = false;
                for (auto& fl : filter_languages)
                    if (fl == lang.name) found = true;
                if (!found) continue;
            }
            // Check if runner/compiler exists
            std::string binary_name;
            if (!lang.runner.empty())
                binary_name = lang.runner;
            else if (lang.name == "go")
                binary_name = "go";
            else if (lang.name == "rust")
                binary_name = "rustc";
            else if (lang.name == "nim")
                binary_name = "nim";
            else
                continue;
            if (binaryExists(binary_name)) {
                available.push_back(lang);
            }
        }

        if (available.empty()) {
            fmt::print("No supported languages found. Install python3, node, go, rustc, nim, or ruby.\n");
            naab::exitProcess(1);
        }

        fmt::print("NAAb Calibration\n");
        fmt::print("================\n");
        fmt::print("Languages: ");
        for (size_t i = 0; i < available.size(); ++i) {
            if (i > 0) fmt::print(", ");
            fmt::print("{}", available[i].name);
        }
        fmt::print("\nIterations: {}\n\n", iterations);

        // Task categories = subdirectories in benchmarks/
        std::vector<std::string> task_categories;
        for (auto& entry : fs::directory_iterator(bench_dir)) {
            if (entry.is_directory()) {
                std::string name = entry.path().filename().string();
                if (!filter_tasks.empty()) {
                    bool found = false;
                    for (auto& ft : filter_tasks)
                        if (ft == name) found = true;
                    if (!found) continue;
                }
                task_categories.push_back(name);
            }
        }
        std::sort(task_categories.begin(), task_categories.end());

        // Results structure: results[task/bench][lang] = median_us
        struct BenchResult { int64_t us; };
        std::map<std::string, std::map<std::string, BenchResult>> results;

        for (auto& task : task_categories) {
            fmt::print("Task: {}\n", task);
            std::string task_dir = bench_dir + "/" + task;

            for (auto& lang : available) {
                for (auto& bench_entry : fs::directory_iterator(task_dir)) {
                    std::string bench_file = bench_entry.path().string();
                    if (bench_file.size() < lang.ext.size()) continue;
                    if (bench_file.substr(bench_file.size() - lang.ext.size()) != lang.ext) continue;

                    std::string bench_name = bench_entry.path().stem().string();

                    // Reject filenames with non-safe characters (whitelist approach)
                    bool unsafe = false;
                    for (char c : bench_file) {
                        if (!std::isalnum(static_cast<unsigned char>(c)) &&
                            c != '.' && c != '-' && c != '_' && c != '/') {
                            unsafe = true;
                            break;
                        }
                    }
                    if (unsafe) {
                        naab::safePrint(stderr, "  Skipping unsafe filename: {}\n", bench_file);
                        continue;
                    }

                    // Shell-quote the filename for use in popen() commands
                    std::string quoted = "'" + bench_file + "'";

                    std::vector<int64_t> times;
                    for (int iter = 0; iter < iterations; ++iter) {
                        std::string cmd;
                        std::string tmp_bin;

                        if (!lang.runner.empty()) {
                            cmd = lang.runner + " " + quoted + " 2>/dev/null";
                        } else if (lang.name == "go") {
                            cmd = "go run " + quoted + " 2>/dev/null";
                        } else if (lang.name == "rust") {
                            // Was the author's Termux path, hardcoded for every
                            // platform: `naab-lang bench` could not compile a rust
                            // or nim benchmark on Linux, macOS or Windows.
                            tmp_bin = naab::paths::temp_dir() + "/naab_bench_" +
                                      std::to_string(getpid());
                            cmd = "rustc -o " + tmp_bin + " " + quoted +
                                  " 2>/dev/null && " + tmp_bin;
                        } else if (lang.name == "nim") {
                            // Was the author's Termux path, hardcoded for every
                            // platform: `naab-lang bench` could not compile a rust
                            // or nim benchmark on Linux, macOS or Windows.
                            tmp_bin = naab::paths::temp_dir() + "/naab_bench_" +
                                      std::to_string(getpid());
                            cmd = "nim c --hints:off -o:" + tmp_bin + " " + quoted +
                                  " 2>/dev/null && " + tmp_bin;
                        }

                        std::unique_ptr<FILE, decltype(&pclose)> pipe(
                            popen(cmd.c_str(), "r"), pclose);
                        if (!pipe) continue;
                        char buf[256];
                        std::string output;
                        while (fgets(buf, sizeof(buf), pipe.get()))
                            output += buf;
                        int status = pclose(pipe.release());

                        if (!tmp_bin.empty()) std::remove(tmp_bin.c_str());

                        if (status == 0 && !output.empty()) {
                            try {
                                output.erase(output.find_last_not_of(" \t\n\r") + 1);
                                int64_t us = std::stoll(output);
                                if (us > 0) times.push_back(us);
                            } catch (...) {}
                        }
                    }

                    if (times.empty()) {
                        fmt::print("  {} / {} — FAILED\n", lang.name, bench_name);
                        continue;
                    }

                    std::sort(times.begin(), times.end());
                    int64_t median = times[times.size() / 2];
                    fmt::print("  {} / {} — {} us\n", lang.name, bench_name, median);

                    std::string key = task + "/" + bench_name;
                    results[key][lang.name] = {median};
                }
            }
            fmt::print("\n");
        }

        // Aggregate results by task category
        struct CatScore { int64_t us; int score; };
        std::map<std::string, std::map<std::string, CatScore>> cat_results;

        for (auto& task : task_categories) {
            std::map<std::string, std::vector<int64_t>> lang_times;
            for (auto& [key, lang_map] : results) {
                if (key.substr(0, task.size() + 1) == task + "/") {
                    for (auto& [lang, br] : lang_map) {
                        lang_times[lang].push_back(br.us);
                    }
                }
            }

            std::map<std::string, int64_t> avg_times;
            int64_t fastest = INT64_MAX;
            for (auto& [lang, tvec] : lang_times) {
                int64_t sum = 0;
                for (auto t : tvec) sum += t;
                avg_times[lang] = sum / (int64_t)tvec.size();
                if (avg_times[lang] < fastest) fastest = avg_times[lang];
            }

            for (auto& [lang, avg] : avg_times) {
                int score = (fastest > 0) ? (int)(100.0 * (double)fastest / (double)avg) : 0;
                cat_results[task][lang] = {avg, score};
            }
        }

        // Build machine string
        std::string machine_str =
#ifdef __aarch64__
            "aarch64"
#elif defined(__x86_64__)
            "x86_64"
#else
            "unknown"
#endif
#ifdef __ANDROID__
            "-android"
#elif defined(__linux__)
            "-linux"
#elif defined(__APPLE__)
            "-macos"
#endif
        ;

        auto now = std::chrono::system_clock::now();
        auto ts = std::chrono::duration_cast<std::chrono::seconds>(
            now.time_since_epoch()).count();

        // Write calibration file as JSON manually
        if (output_path.empty()) {
            output_path = naab::paths::home() + "/.naab/calibration.json";
        }

        {
            auto parent = fs::path(output_path).parent_path();
            if (!parent.empty()) fs::create_directories(parent);
        }

        std::ofstream out(output_path);
        if (!out.is_open()) {
            naab::safePrint(stderr, "Error: Could not write to {}\n", output_path);
            naab::exitProcess(1);
        }

        out << "{\n";
        out << "  \"machine\": \"" << machine_str << "\",\n";
        out << "  \"timestamp\": " << ts << ",\n";
        out << "  \"languages_tested\": [";
        for (size_t i = 0; i < available.size(); ++i) {
            if (i > 0) out << ", ";
            out << "\"" << available[i].name << "\"";
        }
        out << "],\n";
        out << "  \"results\": {\n";
        bool first_task = true;
        for (auto& [task, lang_map] : cat_results) {
            if (!first_task) out << ",\n";
            first_task = false;
            out << "    \"" << task << "\": {\n";
            bool first_lang = true;
            for (auto& [lang, cs] : lang_map) {
                if (!first_lang) out << ",\n";
                first_lang = false;
                out << "      \"" << lang << "\": {\"us\": " << cs.us
                    << ", \"score\": " << cs.score << "}";
            }
            out << "\n    }";
        }
        out << "\n  }\n}\n";
        out.close();

        fmt::print("Calibration saved to: {}\n", output_path);

        // Print summary
        fmt::print("\nCalibration Summary\n");
        fmt::print("===================\n");
        for (auto& [task, lang_map] : cat_results) {
            fmt::print("\n{}:\n", task);
            std::vector<std::pair<std::string, int>> scored;
            for (auto& [lang, cs] : lang_map) {
                scored.push_back({lang, cs.score});
            }
            std::sort(scored.begin(), scored.end(),
                [](auto& a, auto& b) { return a.second > b.second; });

            int rank = 1;
            for (auto& [lang, score] : scored) {
                int64_t us = cat_results[task][lang].us;
                size_t bar_len = (size_t)(score / 5);
                std::string bar(bar_len, '#');
                std::string pad(20 - bar_len, ' ');
                fmt::print("  #{} {:>12} {:>8} us  {}{}  {}\n",
                    rank++, lang, us, bar, pad, score);
            }
        }

    } else if (command == "race") {
        // ================================================================
        // naab-lang race — Race languages against each other
        // ================================================================

        // Parse options
        std::vector<std::string> race_languages;
        int block_index = -1;
        std::string race_file;

        for (int i = command_arg_index + 1; i < argc; ++i) {
            std::string arg(argv[i]);
            if (arg == "--languages" && i + 1 < argc) {
                std::string langs = argv[++i];
                std::istringstream iss(langs);
                std::string lang;
                while (std::getline(iss, lang, ',')) race_languages.push_back(lang);
            } else if (arg == "--block" && i + 1 < argc) {
                try { block_index = std::stoi(argv[++i]); } catch (const std::exception&) {
                    fprintf(stderr, "Error: --block requires a numeric value\n"); return 1;
                }
            } else if (arg.size() > 5 && arg.substr(arg.size()-5) == ".naab") {
                race_file = arg;
            }
        }

        if (race_file.empty()) {
            fmt::print("Usage: naab-lang race <file.naab> --block N [--languages python,go,rust]\n\n");
            fmt::print("  Races a specific polyglot block from your script against alternative languages.\n");
            fmt::print("  Uses calibration data from ~/.naab/calibration.json if available.\n\n");
            fmt::print("  Options:\n");
            fmt::print("    --block N        Block index (0-based) to race\n");
            fmt::print("    --languages L    Comma-separated list of languages to race\n\n");
            fmt::print("  Example:\n");
            fmt::print("    naab-lang race my_script.naab --block 0 --languages python,go,nim\n");
            naab::exitProcess(0);
        }

        // Load calibration data using GovernanceEngine's loader
        naab::governance::GovernanceEngine cal_engine;
        // Temporarily set calibration config to load from default path
        cal_engine.getMutableRules().polyglot_optimization.calibration.enabled = true;
        bool has_cal = cal_engine.loadCalibration();

        const std::string home = naab::paths::home();
        std::string cal_path = home != "." ? home + "/.naab/calibration.json" : "calibration.json";

        if (!has_cal) {
            fmt::print("No calibration data found at {}\n", cal_path);
            fmt::print("Run 'naab-lang calibrate' first to benchmark your machine.\n\n");
            fmt::print("This will measure actual performance of installed languages\n");
            fmt::print("so race results are based on your hardware, not estimates.\n");
            naab::exitProcess(1);
        }

        // Parse the .naab file to find polyglot blocks
        try {
            std::string source = read_file(race_file);
            naab::lexer::Lexer lexer(source);
            auto tokens = lexer.tokenize();

            struct PolyglotBlock {
                std::string language;
                std::string code;
                int line;
            };
            std::vector<PolyglotBlock> blocks;
            for (size_t i = 0; i < tokens.size(); ++i) {
                if (tokens[i].type == naab::lexer::TokenType::INLINE_CODE) {
                    std::string val = tokens[i].value;
                    // Token format is "language[vars]->TYPE:code" or "language:code"
                    // Find the first ':' that separates language header from code
                    auto colon = val.find(':');
                    std::string lang, code;
                    if (colon != std::string::npos) {
                        std::string header = val.substr(0, colon);
                        code = val.substr(colon + 1);
                        // Extract just the language name (before [ or ->)
                        auto bracket = header.find('[');
                        auto arrow = header.find("->");
                        size_t end = header.size();
                        if (bracket != std::string::npos && bracket < end) end = bracket;
                        if (arrow != std::string::npos && arrow < end) end = arrow;
                        lang = header.substr(0, end);
                    } else {
                        lang = val;
                        code = "";
                    }
                    // Strip leading/trailing whitespace from code
                    while (!code.empty() && (code[0] == ' ' || code[0] == '\n' || code[0] == '\r'))
                        code.erase(code.begin());
                    while (!code.empty() && (code.back() == ' ' || code.back() == '\n' || code.back() == '\r'))
                        code.pop_back();
                    blocks.push_back({lang, code, tokens[i].line});
                }
            }

            if (blocks.empty()) {
                fmt::print("No polyglot blocks found in {}\n", race_file);
                naab::exitProcess(1);
            }

            if (block_index < 0) {
                fmt::print("Polyglot blocks in {}:\n\n", race_file);
                for (size_t i = 0; i < blocks.size(); ++i) {
                    std::string preview = blocks[i].code.substr(0, 60);
                    if (preview.find('\n') != std::string::npos)
                        preview = preview.substr(0, preview.find('\n'));
                    fmt::print("  [{}] <<{}>> line {} — {}\n",
                        i, blocks[i].language, blocks[i].line, preview);
                }
                fmt::print("\nUse --block N to race a specific block.\n");
                naab::exitProcess(0);
            }

            if (block_index >= (int)blocks.size()) {
                fmt::print("Block index {} out of range (0-{})\n",
                    block_index, blocks.size() - 1);
                naab::exitProcess(1);
            }

            auto& block = blocks[(size_t)block_index];
            fmt::print("Racing block [{}]: <<{}>> at line {}\n", block_index,
                block.language, block.line);
            std::string code_preview = block.code.substr(0, 80);
            // Show first line only for preview
            if (code_preview.find('\n') != std::string::npos)
                code_preview = code_preview.substr(0, code_preview.find('\n')) + "...";
            fmt::print("Code: {}\n\n", code_preview);

            // Detect task category from code content
            std::string code_lower = block.code;
            for (auto& c : code_lower) c = (char)tolower(c);
            std::string detected_task;
            // Numerical detection
            if (code_lower.find("sort") != std::string::npos ||
                code_lower.find("matrix") != std::string::npos ||
                code_lower.find("sum(") != std::string::npos ||
                code_lower.find("range(") != std::string::npos ||
                code_lower.find("math.") != std::string::npos ||
                code_lower.find("sqrt") != std::string::npos ||
                code_lower.find("float") != std::string::npos)
                detected_task = "numerical";
            else if (code_lower.find("regex") != std::string::npos ||
                code_lower.find("split") != std::string::npos ||
                code_lower.find("concat") != std::string::npos ||
                code_lower.find("replace") != std::string::npos ||
                code_lower.find("strip") != std::string::npos ||
                code_lower.find("upper") != std::string::npos ||
                code_lower.find("lower") != std::string::npos ||
                code_lower.find("string") != std::string::npos)
                detected_task = "string";
            else if (code_lower.find("open(") != std::string::npos ||
                code_lower.find("readfile") != std::string::npos ||
                code_lower.find("writefile") != std::string::npos ||
                code_lower.find("fs.") != std::string::npos ||
                code_lower.find("os.walk") != std::string::npos ||
                code_lower.find("readdir") != std::string::npos)
                detected_task = "file_io";
            else if (code_lower.find("json") != std::string::npos ||
                code_lower.find("parse") != std::string::npos ||
                code_lower.find("stringify") != std::string::npos)
                detected_task = "json";
            else if (code_lower.find("thread") != std::string::npos ||
                code_lower.find("worker") != std::string::npos ||
                code_lower.find("async") != std::string::npos ||
                code_lower.find("goroutine") != std::string::npos ||
                code_lower.find("channel") != std::string::npos)
                detected_task = "concurrency";
            else if (code_lower.find("http") != std::string::npos ||
                code_lower.find("fetch") != std::string::npos ||
                code_lower.find("socket") != std::string::npos ||
                code_lower.find("request") != std::string::npos)
                detected_task = "web_apis";
            else if (code_lower.find("echo") != std::string::npos ||
                code_lower.find("pipe") != std::string::npos ||
                code_lower.find("stdin") != std::string::npos ||
                code_lower.find("argv") != std::string::npos ||
                code_lower.find("csv") != std::string::npos)
                detected_task = "cli";
            else if (code_lower.find("alloc") != std::string::npos ||
                code_lower.find("malloc") != std::string::npos ||
                code_lower.find("subprocess") != std::string::npos ||
                code_lower.find("spawn") != std::string::npos)
                detected_task = "systems";

            auto& cal_data = cal_engine.getCalibrationData();

            // Helper to print a task category
            auto print_task = [&](const std::string& task, bool is_primary) {
                auto it = cal_data.find(task);
                if (it == cal_data.end()) return;
                auto& lang_entries = it->second;

                std::vector<std::pair<std::string, int>> scored;
                for (auto& [lang, entry] : lang_entries) {
                    if (!race_languages.empty()) {
                        bool found = (lang == block.language);
                        for (auto& rl : race_languages) if (rl == lang) found = true;
                        if (!found) continue;
                    }
                    scored.push_back({lang, entry.score});
                }
                std::sort(scored.begin(), scored.end(),
                    [](auto& a, auto& b) { return a.second > b.second; });

                if (is_primary) {
                    fmt::print("  RACE RESULTS: {} (calibrated on this machine)\n", task);
                    fmt::print("  {}\n\n", std::string(50, '='));
                } else {
                    fmt::print("  {}:\n", task);
                }

                int rank = 1;
                int current_rank = 0;
                int current_score = 0;
                std::string best_lang;
                int64_t best_us = 0;
                int64_t current_us = 0;

                for (auto& [lang, score] : scored) {
                    int64_t us = lang_entries.at(lang).us;
                    size_t bar_len = (size_t)(score / 5);
                    std::string bar(bar_len, '#');
                    std::string pad(20 - bar_len, ' ');
                    bool is_current = (lang == block.language);
                    std::string marker = is_current ? "  <-- YOU" : "";
                    if (is_current) {
                        current_rank = rank;
                        current_score = score;
                        current_us = us;
                    }
                    if (rank == 1) { best_lang = lang; best_us = us; }
                    fmt::print("  #{} {:>12} {:>8} us  {}{}  {}{}\n",
                        rank++, lang, us, bar, pad, score, marker);
                }

                if (is_primary && current_rank > 0) {
                    fmt::print("\n");
                    if (current_rank == 1) {
                        fmt::print("  You're using the fastest language for this task!\n");
                    } else {
                        double speedup = (current_us > 0 && best_us > 0) ?
                            (double)current_us / (double)best_us : 0;
                        fmt::print("  Your block uses: {} (score: {}/100, rank: #{})\n",
                            block.language, current_score, current_rank);
                        fmt::print("  Fastest option:  {} ({:.1f}x faster)\n",
                            best_lang, speedup);
                    }
                }
                fmt::print("\n");
            };

            // Show primary detected task first
            if (!detected_task.empty()) {
                fmt::print("Detected task type: {}\n\n", detected_task);
                print_task(detected_task, true);

                // Show other categories briefly
                fmt::print("Other categories (for reference):\n\n");
                for (auto& [task, _] : cal_data) {
                    if (task != detected_task) print_task(task, false);
                }
            } else {
                fmt::print("Could not auto-detect task type. Showing all categories:\n\n");
                for (auto& [task, _] : cal_data) {
                    print_task(task, false);
                }
            }

        } catch (const std::exception& e) {
            fmt::print("Error: {}\n", e.what());
            naab::exitProcess(1);
        }

    } else if (command == "install") {
        // ================================================================
        // naab-lang install [spec] — Install packages
        // ================================================================
        naab::packages::PackageManager pm(".");

        // Collect positional args (package specs), skip flags
        std::vector<std::string> specs;
        for (int i = 2; i < argc; i++) {
            std::string a = argv[i];
            if (a.rfind("--", 0) == 0 || a.rfind("-", 0) == 0) {
                // Skip known flags silently; warn on unknown
                if (a != "--verbose" && a != "-v" && a != "--governance-verbose") {
                    naab::safePrint(stderr, "Warning: Unknown flag '{}' ignored\n", a);
                }
                continue;
            }
            specs.push_back(a);
        }

        if (specs.empty()) {
            // No positional args → install all from naab.toml
            if (pm.installAll()) {
                // installAll prints its own output
            } else {
                naab::safePrint(stderr, "Error: {}\n", pm.getLastError());
                fflush(nullptr);  // stdout too: _exit skips the flush
                naab::exitProcess(1);
            }
        } else {
            for (const auto& spec : specs) {
                if (pm.install(spec)) {
                    // install prints its own output
                } else {
                    naab::safePrint(stderr, "Error: {}\n", pm.getLastError());
                    fflush(nullptr);  // stdout too: _exit skips the flush
                    naab::exitProcess(1);
                }
            }
        }

    } else if (command == "remove") {
        // ================================================================
        // naab-lang remove <package> — Remove installed package
        // ================================================================
        if (argc < 3) {
            naab::safePrint(stderr, "Error: Missing package name\n");
            naab::safePrint(stderr, "Usage: naab-lang remove <package-name>\n");
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }
        naab::packages::PackageManager pm(".");
        std::string name = argv[2];
        if (pm.remove(name)) {
            // remove prints its own output
        } else {
            naab::safePrint(stderr, "Error: {}\n", pm.getLastError());
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }

    } else if (command == "update") {
        // ================================================================
        // naab-lang update [package] — Update packages
        // ================================================================
        naab::packages::PackageManager pm(".");
        std::string name = (argc >= 3) ? argv[2] : "";
        if (pm.update(name)) {
            // update prints its own output
        } else {
            naab::safePrint(stderr, "Error: {}\n", pm.getLastError());
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }

    } else if (command == "list") {
        // ================================================================
        // naab-lang list — List installed packages
        // ================================================================
        naab::packages::PackageManager pm(".");
        auto packages = pm.list();
        if (packages.empty()) {
            fmt::print("No packages installed.\n");
            fmt::print("  Install one with: naab-lang install user/repo\n");
        } else {
            fmt::print("Installed packages:\n\n");
            for (const auto& pkg : packages) {
                fmt::print("  {} {}", pkg.name, pkg.version);
                if (pkg.has_governance) fmt::print(" [governance]");
                if (pkg.has_claude_md) fmt::print(" [CLAUDE.md]");
                fmt::print("\n");
                if (!pkg.description.empty()) {
                    fmt::print("    {}\n", pkg.description);
                }
                fmt::print("    → naab_modules/{}/\n\n", pkg.name);
            }
            fmt::print("{} package(s) installed.\n", packages.size());
        }

    } else if (command == "info") {
        // ================================================================
        // naab-lang info <user/repo> — Show package info
        // ================================================================
        if (argc < 3) {
            naab::safePrint(stderr, "Error: Missing package spec\n");
            naab::safePrint(stderr, "Usage: naab-lang info <user/repo>\n");
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }
        naab::packages::PackageManager pm(".");
        std::string spec = argv[2];
        auto pkg = pm.info(spec);
        if (pkg.name.empty()) {
            naab::safePrint(stderr, "Error: {}\n", pm.getLastError());
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }
        fmt::print("{} v{}\n", pkg.name, pkg.version);
        if (!pkg.description.empty()) fmt::print("  {}\n", pkg.description);
        if (!pkg.github.empty()) fmt::print("  GitHub: {}\n", pkg.github);
        if (!pkg.license.empty()) fmt::print("  License: {}\n", pkg.license);
        if (!pkg.keywords.empty()) {
            fmt::print("  Keywords: ");
            for (size_t i = 0; i < pkg.keywords.size(); i++) {
                if (i > 0) fmt::print(", ");
                fmt::print("{}", pkg.keywords[i]);
            }
            fmt::print("\n");
        }
        if (pkg.has_governance) fmt::print("  Governance: ships governance rules\n");
        if (pkg.has_claude_md) fmt::print("  AI-ready: includes CLAUDE.md\n");
        if (!pkg.main_file.empty()) fmt::print("  Entry point: {}\n", pkg.main_file);
        if (!pkg.dependencies.empty()) {
            fmt::print("  Dependencies:\n");
            for (const auto& dep : pkg.dependencies) {
                fmt::print("    - {} ({})\n", dep.name,
                           dep.is_path_dep ? dep.path : dep.github + "@" + dep.version_spec);
            }
        }

    } else if (command == "search") {
        // ================================================================
        // naab-lang search <query> — Search package registry
        // ================================================================
        if (argc < 3) {
            naab::safePrint(stderr, "Error: Missing search query\n");
            naab::safePrint(stderr, "Usage: naab-lang search <query>\n");
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }
        naab::packages::PackageManager pm(".");
        // Join all remaining args as query
        std::string query;
        for (int i = 2; i < argc; i++) {
            if (i > 2) query += " ";
            query += argv[i];
        }
        auto results = pm.search(query);
        if (results.empty()) {
            fmt::print("No packages found matching '{}'.\n", query);
        } else {
            fmt::print("Search results for '{}':\n\n", query);
            for (const auto& pkg : results) {
                fmt::print("  {} v{}\n", pkg.github, pkg.version);
                if (!pkg.description.empty()) {
                    fmt::print("    {}\n", pkg.description);
                }
                if (pkg.has_governance) fmt::print("    [ships governance rules]\n");
                fmt::print("\n");
            }
            fmt::print("{} package(s) found. Install with: naab-lang install <user/repo>\n", results.size());
        }

    } else if (command == "publish") {
        // ================================================================
        // naab-lang publish — Validate package for publishing
        // ================================================================
        naab::packages::PackageManager pm(".");
        if (!pm.publish()) {
            // publish() prints its own errors
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }

    } else if (command == "help") {
        print_usage();

    } else {
        // FIX 22: Helpful error for -e/-c/--eval flags from other languages
        if (command == "-e" || command == "--eval" || command == "--exec" ||
            command == "-c" || command == "--command") {
            naab::safePrint(stderr,
                "Error: NAAb doesn't support inline code execution with '{}'.\n\n"
                "  Help: Write your code to a file and run it:\n"
                "    echo 'main {{ io.write(\"hello\") }}' > /tmp/eval.naab\n"
                "    naab-lang /tmp/eval.naab\n\n"
                "  Or use process substitution:\n"
                "    naab-lang <(echo 'main {{ io.write(\"hello\") }}')\n",
                command);
            fflush(nullptr);  // stdout too: _exit skips the flush
            naab::exitProcess(1);
        }
        fmt::print("Unknown command: {}\n\n", command);
        print_usage();
        fflush(stdout);
        fflush(nullptr);  // stdout too: _exit skips the flush
        naab::exitProcess(1);
    }

    // Use _exit() to skip static destructors on Android.
    // Thread pool workers and Python thread states trigger bionic CFI
    // crashes during static destruction (mmap fails for shadow memory
    // late in process lifetime).
    //
    // _exit() skips the C runtime's flush of stdio buffers, so anything still
    // sitting in stdout is DISCARDED. That is invisible on a terminal, where
    // stdout is line-buffered, and total through a pipe or into a file, where
    // it is fully buffered: `naab-lang install | cat` printed nothing at all,
    // including the notice that a package had modified govern.json. Flush
    // every stream first -- the comment above already claimed this was done.
    fflush(nullptr);
    naab::exitProcess(0);
}

int main(int argc, char** argv) {
    try {
        return naabMain(argc, argv);
    } catch (const naab::governance::GovernanceHardError& e) {
        naab::safePrint(stderr, "Error: {}\n", e.what());
        fflush(nullptr);
        naab::exitProcess(3);
    } catch (const std::exception& e) {
        naab::safePrint(stderr, "Error: {}\n", e.what());
        fflush(nullptr);
        naab::exitProcess(1);
    } catch (...) {
        naab::safePrint(stderr, "Error: unexpected internal error\n");
        fflush(nullptr);
        naab::exitProcess(1);
    }
}
